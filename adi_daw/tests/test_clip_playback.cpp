// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_groups.hpp"
#include "wait_for_event.hpp"
#include "temp_directory.hpp"
#include "clip_ram_fixture.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/late_blocks.hpp"
#include "adi/engine/audio_recording.hpp"
#include "adi/engine/clip_fade.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/clip_commands.hpp"
#include "adi/fade_commands.hpp"
#include "adi/clip_fade_shapes.hpp"
#include "adi/digest.hpp"
#include "adi/clip_volume.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/history.hpp"
#include "adi/edit_plan.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/progressive_decode.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/auto_fades.hpp"
#include "adi/smooth_comp_edges.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/freeze_capture.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/ops.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/ui/clip_edits.hpp"
#include "adi/ui/fade_edits.hpp"
#include "adi/ui/tempo_edits.hpp"
#include "adi/ui/loop_edits.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/transport_settings.hpp"
#include "adi/textproj.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <numbers>
#include <thread>
#include <cstdlib>
#include <filesystem>
#include <new>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif
#if defined(__linux__)
#include <unistd.h>
#endif
using namespace adi;
using namespace adi::engine;
namespace fs = std::filesystem;
namespace { std::atomic<std::uint32_t> callbackAllocations{0}; }
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if(audio::onAudioThread) callbackAllocations.fetch_add(1,std::memory_order_relaxed);
}
namespace {
int checks=0, failures=0;
void check(bool ok,const char* name) { ++checks;if(!ok){++failures;std::printf("FAIL %s\n",name);} }
std::int64_t ns(std::int64_t frames) { return static_cast<std::int64_t>(std::llround(static_cast<double>(frames)*1e9/48000)); }
struct Fixture {
    test::TempDirectory dir{"clip_playback","project"};
    std::unique_ptr<Store> store;
    Session session;
    std::vector<float> media;
    explicit Fixture(std::uint32_t rate=48000,std::uint16_t channels=2,std::uint32_t frames=100000,double hz=0) {
        StoreError error{};store=Store::createEmpty(dir.path()/"session.adi",error);
        if(!store)throw std::runtime_error("create project");
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Audio',0),(9,'master','Master',1)");
        media.resize(static_cast<std::size_t>(frames)*channels);
        for(std::uint32_t i=0;i<frames;++i)for(std::uint16_t c=0;c<channels;++c)
            media[static_cast<std::size_t>(i)*channels+c]=hz>0?static_cast<float>(0.5*std::sin(2*std::numbers::pi*hz*i/rate)):(hz<0?0.5f:static_cast<float>((i%997)+1)/1024.0f*(c==0?1.0f:0.5f));
        audio::WavWriter w(dir.path()/"audio.wav",rate,channels,audio::WavFormat::Float32);w.write(media.data(),frames);w.close();
        store->db().exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav')");
    }
    void add(int id,std::int64_t start,std::int64_t length,std::int64_t source=0,std::int64_t sourceLength=80000) {
        SQLite::Statement q(store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(?,1,'audio',1,?,?)");
        q.bind(1,id);q.bind(2,ns(start));q.bind(3,ns(length));q.exec();
        SQLite::Statement a(store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(?,1,?,?)");
        a.bind(1,id);a.bind(2,source);a.bind(3,sourceLength);a.exec();
    }
    void load(int block, double rate = 48000.0) { session.graph().setFadeFrames(0);if(!session.load(*store,{}, {2,rate,block}))throw std::runtime_error(session.error());session.transport().play(); }
    std::vector<float> render(int frames,bool prime=true,std::chrono::milliseconds timeout=std::chrono::seconds(300)) {
        if(prime && !session.clips()->prime(timeout))throw std::runtime_error("prime timeout");
        std::vector<float> result(static_cast<std::size_t>(frames)*2);
        float* out[2]={result.data(),result.data()+frames};
        session.process({out,nullptr,2,0,frames,0});return result;
    }
};
void liveInputMonitoring() {
    for (const auto precision : {Precision::Float32, Precision::Float64}) {
        Fixture f;
        f.add(1, 17, 32);
        f.store->db().exec("UPDATE tracks SET monitor_mode=2 WHERE id=1");
        f.load(64);
        if (!f.session.setPrecision(precision)) throw std::runtime_error(f.session.error());
        const std::array stereo{RecordingTarget{1, {2, 0}}};
        check(f.session.setAudioMonitorInputs(stereo), "bind a resolved stereo input pair to the audio track");
        auto change = [&](const char* opType, const Payload& payload) {
            OpRequest r;
            r.opType=opType;
            r.payload=payload;
            if(!OpJournal(*f.store).commit(r).ok || !f.session.refresh(*f.store))
                throw std::runtime_error("refreshing the track monitor controls failed");
        };
        std::int64_t stream = 0;
        auto renderBlock = [&](bool haveRight = true) {
            std::array<float,64> a{}, b{}, c{};
            a.fill(0.125f); b.fill(0.25f); c.fill(0.5f);
            const float* in[]{haveRight ? a.data() : nullptr, b.data(), c.data()};
            std::array<float,128> pcm{};
            std::array<double,128> wide{};
            float* out[]{pcm.data(),pcm.data()+64};
            double* out64[]{wide.data(),wide.data()+64};
            AudioIo io{precision == Precision::Float32 ? out : nullptr, in, 2, 3, 64, stream};
            if (precision == Precision::Float64) io.out64 = out64;
            { const audio::CallbackScope callback; f.session.process(io); }
            stream += io.frames;
            if (precision == Precision::Float32) std::copy(pcm.begin(),pcm.end(),wide.begin());
            return wide;
        };
        auto render = [&](bool playing, bool haveRight = true, std::int64_t start = 0) {
            f.session.transport().locate(start);
            f.session.transport().play(playing);
            if (playing && !f.session.clips()->prime())
                throw std::runtime_error("could not prime the Arrangement clip");
            return renderBlock(haveRight);
        };
        auto& recorder = f.session.recording();
        auto startCapture = [&](std::int64_t offset = 0) {
            AudioRecordingSpec spec;
            spec.workFolder = f.dir.path();
            spec.sampleRate = 48000;
            spec.maxFrames = 64;
            spec.ringFrames = 4096;
            spec.placementOffsetSamples = offset;
            spec.targets = {{1, {2, 0}}};
            std::string error;
            if (!f.session.startRecording(spec, error))
                throw std::runtime_error(error);
        };
        auto checkCapture = [&](std::uint64_t frames, std::int64_t start) {
            const bool closed = test::waitForEvent("the recording writer to publish its closed take", [&] {
                auto result = recorder.poll();
                if (!result) return false;
                check(result->failure == RecordingFailure::None && result->hasAttachableAudio() &&
                          result->frames == frames && result->startSample == start,
                      "the take has the expected recorded interval");
                check(!result->discard(), "remove the test take after the writer closed it");
                return true;
            });
            if (!closed)
                throw std::runtime_error("recording writer did not finish, queued frames " +
                                         std::to_string(recorder.queuedFrames()));
        };
        // SC-738: record the delayed input after Punch Out while monitoring
        // switches back at sample 39, exactly as it does with zero latency.
        const auto checkTail = [&](const auto& reference, const char* message) {
            startCapture(16);
            check(render(true) == reference && f.session.transport().position() == 64, message);
            (void)renderBlock();
            (void)recorder.poll();
            (void)renderBlock();
            checkCapture(41, 23); // whole final driver slice, [23,64)
        };
        const auto unarmed = render(false);
        check(std::all_of(unarmed.begin(),unarmed.end(),[](double sample){return sample==0;}),
              "Auto monitoring is silent when the track is unarmed");
        change("track.setArm", {{"id",1},{"armed",true}});
        auto stopped = render(false);
        check(stopped[0]==0.5 && stopped[63]==0.5 && stopped[64]==0.125 && stopped[127]==0.125,
              "Auto monitors the selected stereo channels when stopped");
        const auto playing = render(true);
        bool exact = true;
        for (std::size_t channel = 0; channel < 2; ++channel)
            for (std::size_t frame = 0; frame < 64; ++frame) {
                const double input = channel == 0 ? 0.5 : 0.125;
                const double wanted = frame >= 17 && frame < 49 ? f.media[(frame - 17) * 2 + channel] : input;
                exact = exact && playing[channel*64+frame] == wanted;
            }
        check(exact, "Auto returns to the live input at the exact Arrangement clip end");

        // Start in an existing clip. The callback crosses the end of the count-in,
        // so only its suffix is recorded and must play the armed track's input.
        startCapture();
        auto& transport = f.session.transport();
        transport.locate(17);
        transport.play();
        if (!f.session.clips()->prime())
            throw std::runtime_error("could not prime the clip under the recording start");
        transport.countIn(7);
        const auto recorded = renderBlock();
        check(std::all_of(recorded.begin() + 7, recorded.begin() + 64,
                          [](double sample) { return sample == 0.5; }) &&
                  std::all_of(recorded.begin() + 71, recorded.end(),
                              [](double sample) { return sample == 0.125; }),
              "SC-245: armed Auto plays only the input over the existing clip once capture starts");
        recorder.stop();
        check(render(true) == playing, "stopping capture while playing restores Auto clip playback");
        checkCapture(57, 17);

        const auto punchTicks = [&] {
            auto clock = f.session.beginRender();
            return std::pair{clock.tickAtSample(23), clock.tickAtSample(39)};
        }();
        change("transport.setLoop", {{"on",false},{"start",punchTicks.first},{"end",punchTicks.second}});
        change("transport.setPunch", {{"in",true},{"out",true}});
        startCapture();
        const auto punched = render(true);
        bool punchExact = true;
        for (std::size_t channel = 0; channel < 2; ++channel)
            for (std::size_t frame = 0; frame < 64; ++frame) {
                const double input = channel == 0 ? 0.5 : 0.125;
                const auto expected = frame >= 23 && frame < 39 ? input : playing[channel * 64 + frame];
                punchExact = punchExact && punched[channel * 64 + frame] == expected;
            }
        check(punchExact && transport.playing() && transport.position() == 64,
              "Auto hears the old clip before Punch-In and after Punch-Out while playback keeps advancing");
        (void)recorder.poll(); // publish the automatic punch-out stop
        (void)renderBlock(); // the next callback acknowledges it
        checkCapture(16, 23);
        checkTail(punched, "SC-738: Auto restores the old clip at Punch Out during compensated capture");
        change("transport.setPunch", {{"in",false},{"out",false}});

        f.session.transport().loop(5,41,true);
        const auto looped = render(true,true,35);
        bool loopExact = true;
        for (std::size_t frame = 0; frame < 64; ++frame) {
            const auto sample = frame < 6 ? 35 + frame : 5 + (frame - 6) % 36;
            const double wanted = sample >= 17 ? f.media[(sample - 17) * 2] : 0.5;
            loopExact = loopExact && looped[frame] == wanted;
        }
        check(loopExact, "Auto reopens hardware monitoring at each loop wrap inside the callback");
        f.session.transport().loop(0,64,false);
        change("track.setMonitorMode", {{"id",1},{"mode",1}});
        change("track.setArm", {{"id",1},{"armed",false}});
        const auto inputOnly = render(true, false);
        check(inputOnly[0]==0.5 && inputOnly[17]==0.5 && inputOnly[48]==0.5 &&
              inputOnly[64]==0 && inputOnly[64+17]==0 && inputOnly[127]==0,
              "In monitors without Arm, suppresses clips and silences a missing channel");
        const std::array bad{RecordingTarget{1, {0, 1, 2}}};
        check(!f.session.setAudioMonitorInputs(bad) && render(false)[0]==0.5,
              "refusing an invalid input preserves the current hardware binding");
        const std::array mono{RecordingTarget{1, {1}}};
        check(f.session.setAudioMonitorInputs(mono), "replace the pair with one driver channel");
        const auto doubled = render(true);
        check(doubled[0]==0.25 && doubled[64]==0.25 && doubled[64+17]==0.25,
              "mono input reaches both outputs");
        change("track.setMonitorMode", {{"id",1},{"mode",0}});
        change("track.setArm", {{"id",1},{"armed",true}});
        const auto off = render(true);
        check(off[0]==0 && off[16]==0 && off[17]==f.media[0] && off[48]==f.media[62] &&
              off[49]==0 && off[63]==0, "Off keeps Arrangement PCM and discards hardware even when armed");
        startCapture();
        const auto capturedOff = render(true);
        check(std::all_of(capturedOff.begin(), capturedOff.end(), [](double sample) { return sample == 0.; }),
              "SC-245: Monitor Off silences the old clip and the live input throughout an unpunched take");
        recorder.stop();
        check(render(true) == off, "SC-245: stopping the take restores the old clip with Monitor Off");
        checkCapture(64, 0);

        // The old clip spans [17,49). Cross both punch edges inside one callback.
        change("transport.setPunch", {{"in",true},{"out",true}});
        startCapture();
        const auto punchedOff = render(true);
        bool offExact = true;
        for (std::size_t channel = 0; channel < 2; ++channel)
            for (std::size_t frame = 0; frame < 64; ++frame) {
                const auto i = channel * 64 + frame;
                const double wanted = frame >= 23 && frame < 39 ? 0. : off[i];
                offExact = offExact && punchedOff[i] == wanted;
            }
        check(offExact && transport.playing() && transport.position() == 64,
              "SC-245: Monitor Off plays the old clip up to Punch-In and again from Punch-Out, with exact silence between");
        (void)recorder.poll();
        (void)renderBlock();
        checkCapture(16, 23);
        checkTail(punchedOff, "SC-738: Off restores the old clip at Punch Out during compensated capture");
        change("transport.setPunch", {{"in",false},{"out",false}});
        check(f.session.setAudioMonitorInputs({}), "disconnect all runtime inputs");
        change("track.setArm", {{"id",1},{"armed",false}});
        change("track.setInput", {{"id",1},{"input","resampling"}});
        change("track.setMonitorMode", {{"id",1},{"mode",1}});
        const auto resamplingIn = render(true);
        check(std::all_of(resamplingIn.begin(), resamplingIn.end(), [](double sample) { return sample == 0.; }),
              "Monitor In with Resampling suppresses Arrangement clips during playback");
        change("track.setInput", {{"id",1},{"input",nullptr}});
        const auto noInputIn = render(true);
        check(std::all_of(noInputIn.begin(), noInputIn.end(), [](double sample) { return sample == 0.; }),
              "Monitor In with No Input suppresses Arrangement clips during playback");
        change("track.setInput", {{"id",1},{"input","ext:stereo:1"}});
        const auto unboundExtIn = render(true);
        check(std::all_of(unboundExtIn.begin(), unboundExtIn.end(), [](double sample) { return sample == 0.; }),
              "Monitor In with an unbound external input suppresses Arrangement clips");
        change("track.setMonitorMode", {{"id",1},{"mode",0}});
        check(render(true) == off, "leaving Monitor In restores Arrangement clip playback");
    }
}
void placement() {
    for(const int block:{64,128,256,512,1024,2048,4096,257}) {
        Fixture f;f.add(1,73,21001,11,25000);f.load(block);
        bool exact=true;int at=0;
        while(at<24000) {
            const int n=std::min(block,24000-at);const auto out=f.render(n);
            for(int c=0;c<2;++c)for(int i=0;i<n;++i) {
                const int t=at+i;const float want=t>=73 && t<21074?f.media[static_cast<std::size_t>(t-73+11)*2+static_cast<std::size_t>(c)]:0;
                exact=exact && out[static_cast<std::size_t>(c*n+i)]==want;
            }
            at+=n;
        }
        check(exact,"sample-exact placement and source window across block sizes/pages");
        check(f.session.transport().position()==24000,"transport advances once per callback");
        check(f.session.clips()->underrunSamples()==0,"primed rendering has no underruns");
    }
    Fixture f;f.add(1,0,2000,0,3000);
    f.store->db().exec("UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=576576,length_ticks=1153152; DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(576576,60,0)");
    f.load(4096);f.session.transport().locate(2300);const auto out=f.render(4096);
    check(out[99]==0 && out[100]==f.media[0] && out[101]==f.media[2],"tick placement integrates tempo map");
}
void dropAudioPastSessionSlotClip() {
    Fixture f(48000, 2, 1000);
    f.store->db().exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
                       "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'midi','Notes',2);"
                       "INSERT INTO scenes(id,ord,name) VALUES(1,0,'Scene 1');"
                       "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(1,1,'audio',0,576576);"
                       "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,1000);"
                       "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,1,1)");
    const auto snapshot = SnapshotBuilder::fromStore(*f.store);
    // Both commands start from the same song, with no Arrangement clip
    // yet to reveal the highest ID in the Session grid.
    const auto midi = ui::insertMidiClips(*snapshot, {2}, 0, textproj::kPPQ);
    check(midi.refusal.empty() && midi.clip > 1 && !midi.ops.empty(),
          "SC-880: Insert Empty MIDI Clip reserves the Session clip ID");
    const auto drop = ui::dropAudio(*snapshot, 1, 0, "Dropped", ui::AudioImport{1, 48000, 1000, {}, 0});
    const auto committed = OpJournal(*f.store).commit(drop.ops);
    check(drop.refusal.empty() && drop.clip > 1 && committed.ok &&
              f.store->db().execAndGet("SELECT count(*) FROM clips").getInt() == 2,
          "SC-880: dropping audio on the Arrangement allocates a clip ID past existing Session slot clips");
    check(f.store->db().execAndGet("SELECT clip_id FROM clip_slots WHERE track_id=1 AND scene_id=1").getInt64() == 1,
          "SC-880: dropping on the Arrangement preserves the original slot");
    f.store->db().exec("INSERT INTO scenes(id,ord,name) VALUES(2,1,'Scene 2');"
                       "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks)"
                       " VALUES(9223372036854775807,2,'midi',0,576576);"
                       "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(2,2,9223372036854775807)");
    const auto full = SnapshotBuilder::fromStore(*f.store);
    const auto noMidi = ui::insertMidiClips(*full, {2}, 0, textproj::kPPQ);
    const auto noDrop = ui::dropAudio(*full, 1, 0, "Dropped", ui::AudioImport{1, 48000, 1000, {}, 0});
    check(!noMidi.refusal.empty() && noMidi.ops.empty() && !noDrop.refusal.empty() && noDrop.ops.empty(),
          "SC-880: both commands refuse an exhausted clip ID range without writing a partial batch");
}
void unwarpedTempoRamps() {
    constexpr auto beat = textproj::kPPQ;
    for (const double tension : {-.8, .8}) {
        Fixture f;
        auto& db = f.store->db();
        SQLite::Statement points(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(0,90,2,?),(?,210,0,0)");
        points.bind(1, tension);
        points.bind(2, 4 * beat);
        points.exec();
        SQLite::Statement place(db, "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks)"
                                    " VALUES(1,1,'audio',0,?,?)");
        place.bind(1, beat);
        place.bind(2, 2 * beat);
        place.exec();
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,100000)");
        const auto snapshot = [&] { return SnapshotBuilder::fromStore(*f.store); };
        const auto duration = [&] {
            const auto current = snapshot();
            const auto& clip = *current->findTrack(1)->clips.front();
            return current->tempo->ticksToSeconds(clip.posTicks + clip.lengthTicks) -
                   current->tempo->ticksToSeconds(clip.posTicks);
        };
        const auto before = duration();
        const auto change = ui::setTempoAt(snapshot()->tempo->events, 2 * beat, "135", true);
        check(OpJournal(*f.store).commit(change.ops).ok, "SC-734: commit an edit inside a Bezier ramp");
        const auto after = snapshot();
        const auto& events = after->tempo->events;
        check(events.size() == 3 && events.front().bpm == 90 && events.front().tension == tension &&
                  events[1].posTicks == 2 * beat && events[1].bpm == 135 && events[1].tension == tension &&
                  events.back().posTicks == 4 * beat && events.back().bpm == 210,
              "SC-734: the new tempo lands at the playhead with the same curve and both anchors intact");
        check(std::abs(duration() - before) * 48000 < .5,
              "SC-734: the unwarped clip retains its audible duration across the split ramp");
        check(History(*f.store).undo().ok && duration() == before &&
                  History(*f.store).redo().ok && std::abs(duration() - before) * 48000 < .5,
              "SC-734: undo and redo recover the original and edited unwarped endpoints");
    }
}
void unwarpedTempoChanges() {
    unwarpedTempoRamps();
    constexpr auto start = textproj::kPPQ;
    constexpr int sourceFrames = 800;
    for (const bool trimmed : {false, true}) {
        Fixture f(48000, 2, sourceFrames);
        f.store->db().exec("INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120)");
        const auto drop = ui::dropAudio(*SnapshotBuilder::fromStore(*f.store), 1, start,
            "Source", ui::AudioImport{1, 48000, sourceFrames, {}, 0});
        if (!OpJournal(*f.store).commit(drop.ops).ok)
            throw std::runtime_error("could not place the unwarped test clip");
        const int audible = trimmed ? 600 : sourceFrames;
        if (trimmed) {
            OpRequest resize;
            resize.opType = "clip.resize";
            resize.payload = {{"id", drop.clip}, {"pos", start}, {"length", 144144}};
            if (!OpJournal(*f.store).commit(resize).ok)
                throw std::runtime_error("could not trim the unwarped test clip");
        }
        f.load(1024);
        const auto atTempo = [&](int bpm, const char* checkName) {
            const auto snapshot = SnapshotBuilder::fromStore(*f.store);
            const auto* track = snapshot->findTrack(1);
            const auto& clip = *track->clips.front();
            const auto first = 48000 * 60 / bpm;
            f.session.transport().locate(first - 1);
            const auto out = f.render(1024);
            const auto end = std::llround(snapshot->tempo->ticksToSeconds(clip.posTicks + clip.lengthTicks) * 48000);
            bool exact = clip.posTicks == start && end == first + audible;
            for (std::size_t channel = 0; channel < 2; ++channel) {
                for (std::size_t frame = 0; frame < 1024; ++frame) {
                    const auto expected = frame > 0 && frame <= static_cast<std::size_t>(audible)
                        ? f.media[(frame - 1) * 2 + channel] : 0.0f;
                    exact = exact && out[channel * 1024 + frame] == expected;
                }
            }
            check(exact, checkName);
        };
        atTempo(120, "unwarped clip starts on its beat and plays its authored span");
        for (const int bpm : {240, 60}) {
            const auto edit = ui::setTempoAt(SnapshotBuilder::fromStore(*f.store)->tempo->events, 0, std::to_string(bpm), true);
            if (!OpJournal(*f.store).commit(edit.ops).ok || !f.session.refresh(*f.store))
                throw std::runtime_error("could not change the tempo for unwarped playback");
            atTempo(bpm, bpm == 240
                ? "raising the tempo preserves unwarped PCM and its full projected duration"
                : "lowering the tempo preserves unwarped PCM and leaves no silent arrangement tail");
        }
        check(History(*f.store).undo().ok && f.session.refresh(*f.store), "undo the slower tempo");
        atTempo(240, "tempo undo restores the exact unwarped endpoint");
        check(History(*f.store).redo().ok && f.session.refresh(*f.store), "redo the slower tempo");
        atTempo(60, "tempo redo restores the exact unwarped endpoint");
    }
}
void reversedSource() {
    constexpr int start=73, source=37, length=21001, block=317;
    const auto addReversed = [](Fixture& fixture) {
        fixture.add(1,start,length,source,length);
        fixture.store->db().exec("UPDATE audio_clips SET reverse=1");
    };
    Fixture f(48000,2,30000);
    addReversed(f);
    f.load(block);
    bool exact=true;
    for(int at=0;at<start+length+block;at+=block) {
        const auto out=f.render(block);
        for(int channel=0;channel<2;++channel)for(int frame=0;frame<block;++frame) {
            const auto local=at+frame-start;
            const auto expected=local<0 || local>=length ? 0.0f :
                f.media[static_cast<std::size_t>(2*(source+length-1-local)+channel)];
            exact=exact && out[static_cast<std::size_t>(channel*block+frame)]==expected;
        }
    }
    check(exact && f.session.problems().empty() && f.session.clips()->underrunSamples()==0,
          "native reverse plays the source window frame-exactly with intact channels across disk pages");

    Fixture forward(48000,2,30000);
    forward.add(1,start,length,source,length);
    for(int i=0;i<length/2;++i)for(int c=0;c<2;++c)
        std::swap(forward.media[static_cast<std::size_t>(2*(source+i)+c)],
                  forward.media[static_cast<std::size_t>(2*(source+length-1-i)+c)]);
    {
        audio::WavWriter writer(forward.dir.path()/"audio.wav",48000,2,audio::WavFormat::Float32);
        writer.write(forward.media.data(),30000);
        writer.close();
    }
    Fixture reversed(48000,2,30000);
    addReversed(reversed);
    reversed.load(block,44100);
    forward.load(block,44100);
    bool resampled=true;
    for(const auto at:{13000,200,7500}) {
        reversed.session.transport().locate(at);
        forward.session.transport().locate(at);
        resampled=resampled && reversed.render(block)==forward.render(block);
    }
    check(resampled,"reverse seeks and resampling match a physically reversed source window");
}
void reverseSelectedRange() {
    constexpr int source=37, block=512;
    constexpr auto quarter=textproj::kPPQ;
    Fixture f(48000,2,40000);
    f.add(1,0,24000,source,30000);
    const auto hash = media::blake3File(f.dir.path() / "audio.wav");
    if (!hash) {
        check(false,"hash the Reverse selection's source file");
        return;
    }
    {
        SQLite::Statement media(f.store->db(),"UPDATE media_files SET hash_blake3=? WHERE id=1");
        media.bind(1,hash.hex);
        media.exec();
    }
    const std::array clips{std::int64_t{1}};
    const auto edit=clip_edit::prepareReverse(*f.store,clips,std::pair{quarter/4,quarter/2},48000);
    if (!edit.ok) {
        check(false,edit.error.c_str());
        return;
    }
    const auto rowsBefore = digestProject(*f.store).text;
    const auto committed = clip_edit::commitPrepared(*f.store,edit);
    if (!committed.ok) {
        check(false,committed.error.c_str());
        return;
    }
    const auto rowsAfter = digestProject(*f.store).text;
    check(edit.requests.size()==1,"Reverse captures both cuts and the selected audio in one edit");
    f.load(block);
    const auto matches=[&](bool reversed) {
        bool exact=true;
        f.session.transport().locate(0);
        for(int at=0;at<24000;at+=block) {
            const auto out=f.render(block);
            for(int i=0;i<block && at+i<24000;++i) {
                const auto t=at+i;
                const auto material=reversed && t>=6000 && t<12000?17999-t:t;
                exact=exact && out[static_cast<std::size_t>(i)]==f.media[static_cast<std::size_t>(2*(source+material))];
            }
        }
        return exact;
    };
    check(matches(true),"the reversed middle plays only the selected audio with forward material on both sides");
    check(History(*f.store).undo().ok && f.session.refresh(*f.store) && matches(false),
          "one undo restores the original uninterrupted playback");
    // The sound is not the whole project: every stored row too, both ways.
    check(digestProject(*f.store).text==rowsBefore,"one Undo of Reverse restores every project row");
    check(History(*f.store).redo().ok && digestProject(*f.store).text==rowsAfter,
          "Redo of Reverse repeats every project row");
}
void reverseSelectedRepeats() {
    constexpr int block=256, loopSource=7, nextSource=500;
    const auto at=[](std::int64_t frame) {return frame*textproj::kPPQ/24000;};
    Fixture f(48000,2,2000);
    f.add(1,0,1200,loopSource,300);
    f.add(2,1200,120,nextSource,120);
    const auto hash=media::blake3File(f.dir.path()/"audio.wav");
    if(!hash){check(false,"hash the looping Reverse selection source");return;}
    {
        SQLite::Statement media(f.store->db(),"UPDATE media_files SET hash_blake3=? WHERE id=1");
        media.bind(1,hash.hex);
        media.exec();
    }
    f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=24024 WHERE id=1;"
                       "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,48048);"
                       "INSERT INTO clip_playback_details(clip_id,source_end_ns,loop_begin_ns,loop_end_ns,in_begin_ns,in_end_ns) "
                       "VALUES(1,4166667,2083333,4166667,0,520833);");
    const std::array both{std::int64_t{1},std::int64_t{2}};
    const std::array loop{std::int64_t{1}};
    const auto head=OpJournal(*f.store).headSeq();
    const auto mixed=clip_edit::prepareReverse(*f.store,loop,std::pair{at(50),at(250)},48000);
    check(!mixed.ok && mixed.error.find("intro")!=std::string::npos && OpJournal(*f.store).headSeq()==head,
          "an intro followed by loop wraps refuses without changing any clip");

    const auto read=[&] {
        std::array<float,1320> pcm{};
        f.session.transport().locate(0);
        for(int start=0;start<1320;start+=block) {
            const auto out=f.render(block);
            std::copy_n(out.begin(),std::min(block,1320-start),pcm.data()+start);
        }
        return pcm;
    };
    f.load(block);
    const auto original=read();
    const auto matches=[&](auto&& originalIndex) {
        const auto pcm=read();
        for(int i=0;i<1320;++i)
            if(pcm[static_cast<std::size_t>(i)]!=original[static_cast<std::size_t>(originalIndex(i))])return false;
        return true;
    };
    const auto reversed=clip_edit::prepareReverse(*f.store,both,std::pair{at(900),at(1250)},48000);
    check(reversed.ok && reversed.requests.size()==1,"a late repeat and its neighbor can be reversed in one prepared edit");
    if(reversed.ok && clip_edit::commitPrepared(*f.store,reversed).ok && f.session.refresh(*f.store)) {
        check(matches([](int frame) {
            if(frame>=900 && frame<1200)return 2099-frame;
            if(frame>=1200 && frame<1250)return 2449-frame;
            return frame;
        }),"Reverse changes only the selected later repeats and the covered portion of the neighboring clip");
        if(!History(*f.store).undo().ok || !f.session.refresh(*f.store)) {
            check(false,"one Undo restores both selected clips");
            return;
        }
        check(read()==original,"one Undo restores the initial loop phase and neighboring PCM");
    } else if(reversed.ok) {
        check(false,"commit the single captured Reverse edit for both clips");
        return;
    }

    const auto firstPass=clip_edit::prepareReverse(*f.store,loop,std::pair{at(50),at(175)},48000);
    const bool committed=firstPass.ok && clip_edit::commitPrepared(*f.store,firstPass).ok && f.session.refresh(*f.store);
    check(committed && matches([](int frame) {
        return frame>=50 && frame<175?224-frame:frame;
    }),"the intro and uninterrupted first pass reverse as a one-shot, keeping the surrounding loop intact");
}
void takeLanePlayback() {
    Fixture f;
    f.add(1, 0, 500, 11, 1000);
    f.add(2, 0, 500, 51, 1000);
    f.store->db().exec("INSERT INTO lanes(id,track_id,name) VALUES(7,1,'Lane');"
                       "UPDATE clips SET lane_id=7 WHERE id=2");
    f.load(512);
    const auto out = f.render(512);
    bool exact = f.session.model().clips.size() == 2;
    for (std::size_t channel = 0; channel < 2; ++channel) {
        for (std::size_t frame = 0; frame < 512; ++frame) {
            const auto expected = frame < 500 ? f.media[(frame + 11) * 2 + channel] : 0.0f;
            exact = exact && out[channel * 512 + frame] == expected;
        }
    }
    check(exact, "main comp plays sample-exactly while a stored take overlaps it");
    const auto history = OpJournal(*f.store).headSeq();
    check(f.session.auditionTakeLane(*f.store, 1, 7), "SC-253: auditioning a lane rebuilds the live timeline");
    f.session.transport().locate(0);
    const auto audition = f.render(512);
    bool takeExact = true;
    for (std::size_t channel = 0; channel < 2; ++channel)
        for (std::size_t frame = 0; frame < 512; ++frame) {
            const auto expected = frame < 500 ? f.media[(frame + 51) * 2 + channel] : 0.0f;
            takeExact = takeExact && audition[channel * 512 + frame] == expected;
        }
    check(takeExact && OpJournal(*f.store).headSeq() == history,
          "SC-253: the take replaces the main playback during audition without an Undo entry");
    check(f.session.auditionTakeLane(*f.store, 1, 0), "SC-253: turning off audition restores the main lane");
    f.session.transport().locate(0);
    check(f.render(512) == out, "SC-253: turning audition off restores the sample-exact comp");
    f.store->db().exec("DELETE FROM clips WHERE id=1");
    if (!f.session.refresh(*f.store)) throw std::runtime_error(f.session.error());
    f.session.transport().locate(0);
    const auto takeOnly = f.render(512);
    check(f.session.model().clips.size() == 1 &&
          std::ranges::all_of(takeOnly, [](float sample) { return sample == 0; }),
          "refresh with only a stored take delivers silence");
    {
        Fixture g;
        g.add(1, 0, 500, 11, 1000);
        g.add(2, 0, 500, 51, 1000);
        g.store->db().exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(2,'missing','missing-take.wav','wav');"
                           "INSERT INTO lanes(id,track_id,name) VALUES(7,1,'Offline Take');"
                           "UPDATE clips SET lane_id=7 WHERE id=2;"
                           "UPDATE audio_clips SET media_id=2 WHERE clip_id=2");
        g.load(512);
        const auto* playback = g.session.clips();
        check(playback && !playback->mediaUnavailable(1) && playback->mediaUnavailable(2) &&
                  !playback->clipUnavailable(2) && playback->problems().empty() && playback->fatalProblems().empty(),
              "an unplayed take clip with a missing file reports mediaUnavailable without adding playback problems");
        g.store->db().exec("UPDATE audio_clips SET media_id=2 WHERE clip_id=1;"
                           "UPDATE audio_clips SET media_id=1 WHERE clip_id=2");
        check(g.session.auditionTakeLane(*g.store, 1, 7), "audition the healthy take lane while the main clip is offline");
        const auto* auditioning = g.session.clips();
        check(auditioning && auditioning->mediaUnavailable(1) && !auditioning->mediaUnavailable(2) &&
                  !auditioning->clipUnavailable(1) && auditioning->problems().empty() && auditioning->fatalProblems().empty(),
              "a main-lane clip with a missing file stays mediaUnavailable while a healthy take lane is auditioned");
    }
}
void takeAuditionWhilePlaying() {
    constexpr int block = 64;
    Fixture f;
    f.add(1, 0, 800, 0, 800);
    f.add(2, 0, 800, 100, 800);
    f.add(3, 0, 800, 200, 800);
    f.add(4, 0, 800, 300, 800);
    f.store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Other',2);"
                       "INSERT INTO mixer_strip(track_id,volume_db) VALUES(1,-6.020599913279624);"
                       "INSERT INTO lanes(id,track_id,name) VALUES(7,1,'Pass 1'),(8,1,'Pass 2'),"
                       "(9,1,'Empty'),(10,2,'Other Take');"
                       "UPDATE clips SET lane_id=7 WHERE id=2;"
                       "UPDATE clips SET lane_id=8 WHERE id=3;"
                       "UPDATE clips SET track_id=2 WHERE id=4;");
    f.load(block);
    const auto original = History(*f.store).head();
    using Pcm = std::array<float, 2 * block>;
    const auto hasPcm = [&](const Pcm& pcm, int from, std::optional<int> source) {
        for (std::size_t channel = 0; channel < 2; ++channel)
            for (int index = 0; index < block; ++index) {
                const auto frame = from + index;
                const auto other = f.media[static_cast<std::size_t>(frame + 300) * 2 + channel];
                const auto selected = source ? f.media[static_cast<std::size_t>(frame + *source) * 2 + channel] * 0.5f : 0.0f;
                if (pcm[channel * block + static_cast<std::size_t>(index)] != other + selected) return false;
            }
        return true;
    };
    const auto expect = [&](Session& session, int from, std::optional<int> source) {
        if (!session.clips()->prime()) throw std::runtime_error("could not prime audition source");
        Pcm pcm{};
        float* out[]{pcm.data(), pcm.data() + block};
        const auto allocations = callbackAllocations.load(std::memory_order_relaxed);
        session.process({out, nullptr, 2, 0, block, from});
        return session.transport().position() == from + block && hasPcm(pcm, from, source) &&
               callbackAllocations.load(std::memory_order_relaxed) == allocations;
    };
    check(expect(f.session, 0, 0), "the main comp starts at the live playhead through its track fader");

    // Keep the comp graph pinned until the owner publishes the audition.
    std::atomic_bool acquired{false}, published{false};
    const auto waitFor = [](const std::atomic_bool& flag) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!flag.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::yield();
        }
        return true;
    };
    Pcm pinnedPcm{};
    bool pinnedRendered = false, switched = false;
    {
        const std::jthread driver([&] {
            auto pinned = f.session.beginRender();
            acquired.store(true, std::memory_order_release);
            float* out[]{pinnedPcm.data(), pinnedPcm.data() + block};
            if (waitFor(published)) pinnedRendered = pinned.process({out, nullptr, 2, 0, block, block});
        });
        switched = waitFor(acquired) && f.session.auditionTakeLane(*f.store, 1, 7);
        published.store(true, std::memory_order_release);
    }
    check(switched && pinnedRendered && hasPcm(pinnedPcm, block, 0),
          "a callback pinned before audition finishes rendering the original comp");
    check(switched && f.session.auditionedTakeLane(1) == 7 && expect(f.session, 2 * block, 100),
          "the next callback replaces only its own comp at the rolling playhead without allocation");
    check(!f.session.auditionTakeLane(*f.store, 1, 10) && !f.session.auditionTakeLane(*f.store, 999, 0) &&
              f.session.auditionedTakeLane(1) == 7,
          "a foreign lane and a missing track leave the current audition intact");
    check(f.session.auditionTakeLane(*f.store, 1, 8) && f.session.auditionedTakeLane(1) == 8 &&
              expect(f.session, 3 * block, 200),
          "the most recently auditioned pass replaces the former pass without seeking");
    check(f.session.auditionTakeLane(*f.store, 1, 9) && expect(f.session, 4 * block, std::nullopt),
          "an empty lane silences its track during audition while the other track remains audible");
    check(f.session.auditionTakeLane(*f.store, 1, 0) && !f.session.auditionedTakeLane(1) &&
              expect(f.session, 5 * block, 0),
          "comp audition restores the ordinary main lane while the transport keeps rolling");
    check(f.session.auditionTakeLane(*f.store, 1, 8) && History(*f.store).head() == original,
          "all live audition changes leave the journal head untouched");

    StoreError opened{};
    const auto isolatedStore = Store::open(f.store->path(), opened, true);
    if (!isolatedStore) throw std::runtime_error(toString(opened));
    Session exportSession;
    SessionSpec spec{2, 48000.0, block};
    spec.performanceState = false;
    spec.exporting = true;
    spec.offline = true;
    exportSession.graph().setFadeFrames(0);
    if (!exportSession.load(*isolatedStore, {}, spec)) throw std::runtime_error(exportSession.error());
    check(!f.session.auditionTakeLane(*isolatedStore, 1, 7) && f.session.auditionedTakeLane(1) == 8,
          "a Store from another session cannot retarget a live audition");
    check(!exportSession.auditionedTakeLane(1) && !exportSession.auditionTakeLane(*isolatedStore, 1, 7),
          "an isolated export ignores the live take selection and refuses a performance audition");
    exportSession.transport().play();
    check(expect(exportSession, 0, 0), "the exported Arrangement uses the persisted comp PCM");

    const auto* previousClips = f.session.clips();
    f.session.setSourcesFor([](std::int64_t) -> std::vector<Node*> {
        throw std::runtime_error("refused test source preparation");
    });
    const bool refused = !f.session.auditionTakeLane(*f.store, 1, 7);
    check(refused && f.session.auditionedTakeLane(1) == 8 && f.session.clips() == previousClips,
          "failed graph preparation restores the prior audition and its owner-side source");
    f.session.setSourcesFor({});
    check(f.session.rebuild() && expect(f.session, 6 * block, 200),
          "an ordinary rebuild after refusal still plays the prior audition's PCM");

    OpRequest remove;
    remove.opType = "lane.delete";
    remove.payload = {{"id", 8}};
    check(OpJournal(*f.store).commit(remove).ok && f.session.refresh(*f.store) &&
              !f.session.auditionedTakeLane(1) && expect(f.session, 7 * block, 0),
          "deleting the auditioned lane returns live playback to the comp on refresh");
    check(History(*f.store).undo().ok && f.session.refresh(*f.store) &&
              !f.session.auditionedTakeLane(1) && expect(f.session, 8 * block, 0),
          "undo restores the lane without restoring the old audition");
}
void existingFadeJoin() {
    Fixture f(48000, 2, 1200, -1);
    f.add(1, 0, 600, 0, 1200);
    f.add(2, 600, 600, 0, 1200);
    f.store->db().exec("UPDATE media_files SET sample_rate=48000,frames=1200;"
                       "UPDATE clips SET fade_out_ticks=24024 WHERE id=1;"
                       "UPDATE clips SET fade_in_ticks=24024,content_offset_ticks=144144 WHERE id=2");
    f.store.reset();
    StoreError error{};
    f.store = Store::open(f.dir.path() / "session.adi", error);
    if (!f.store) throw std::runtime_error("reopen touching edge fades");
    f.load(1200);
    const auto pcm = f.render(1200);
    bool exact = true;
    for (std::size_t i = 0; i < 1200; ++i) {
        const auto distance = i < 600 ? 599 - i : i - 600;
        const float expected = .5f * static_cast<float>(std::min<std::size_t>(distance, 100)) / 100.f;
        exact = exact && pcm[i] == expected && pcm[1200 + i] == expected;
    }
    check(exact, "SC-196: reopening existing touching fades preserves every sample, including the two zeros");
}
void threeClipJoin() {
    using namespace adi::clip_edit;
    for (const bool head : {false, true}) {
        Fixture f(48000, 2, 3600, -1);
        f.add(1, 0, head ? 3600 : 2400, 0, 3600);
        auto& db = f.store->db();
        db.exec("UPDATE media_files SET sample_rate=48000,frames=3600");
        check(commitPrepared(*f.store, prepareSplit(*f.store, 1, 2, {1, ns(1200)}, 48000)).ok, "cut A and B");
        if (head)
            check(commitPrepared(*f.store, prepareSplit(*f.store, 2, 3, {1, ns(2400)}, 48000)).ok, "cut B and C");
        else
            f.add(3, 2400, 1200, 0, 3600);
        const std::array<std::int64_t, 3> ids{1, 2, 3};
        const auto plan = prepareCrossfade(*f.store, ids, TimePoint{1, ns(480)}, 1, {}, 48000);
        check(plan.opened.size() == 2 && commitPrepared(*f.store, plan).ok &&
              db.execAndGet("SELECT out_end_ns-out_begin_ns FROM clip_playback_details WHERE clip_id=2").getInt64() == ns(480) &&
              db.execAndGet("SELECT in_end_ns-in_begin_ns FROM clip_playback_details WHERE clip_id=3").getInt64() == ns(480),
              "SC-196: the middle clip and its neighbour both fade for the full second overlap");
        f.load(3600);
        const auto pcm = f.render(3600);
        // Same bound as steadyToneJoin: one ramp step on a 480-frame fade.
        check(std::all_of(pcm.begin(), pcm.end(), [](float sample) { return std::abs(sample - .5f) < .0011f; }),
              "SC-196: no doubled samples at the second join, even with no head audio");
    }
}
void steadyToneJoin() {
    using namespace adi::clip_edit;
    Fixture f(48000, 2, 2400, 440);
    f.add(1, 0, 2400, 0, 2400);
    f.store->db().exec("UPDATE media_files SET sample_rate=48000,frames=2400");
    check(commitPrepared(*f.store, prepareSplit(*f.store, 1, 2, {1, ns(1200)}, 48000)).ok,
          "cut a steady tone in two");
    const auto before = digestProject(*f.store).text;
    const std::array<std::int64_t, 2> pair{1, 2};
    const auto join = prepareCrossfade(*f.store, pair, TimePoint{1, ns(480)});
    const auto made = commitPrepared(*f.store, join);
    check(made.ok, "SC-196: a touching cut with audio on both sides accepts Create Crossfade");
    if (!made.ok) return;
    f.load(2400);
    const auto pcm = f.render(2400);
    bool steady = true;
    for (std::size_t i = 0; i < 2400; ++i)
        steady = steady && std::abs(pcm[i] - f.media[2 * i]) < .0011f;
    check(steady, "SC-196: the crossfaded tone stays within 0.22 percent of peak through the join");
    check(f.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=1").getInt64() == ns(1440) &&
          f.store->db().execAndGet("SELECT pos_ns FROM clips WHERE id=2").getInt64() == ns(960),
          "both clips extend equally with the sound anchored");
    check(History(*f.store).undo().ok && digestProject(*f.store).text == before,
          "one Undo restores both edges and both fades exactly");
    f.store->db().exec("UPDATE audio_clips SET src_len_frames=1296 WHERE clip_id=1");
    const auto limited = prepareCrossfade(*f.store, pair, {}, 3, CrossfadeRange{288288, 576576});
    check(commitPrepared(*f.store, limited).ok &&
          f.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=1").getInt64() == ns(1296) &&
          f.store->db().execAndGet("SELECT pos_ns FROM clips WHERE id=2").getInt64() == ns(1200) &&
          f.store->db().execAndGet("SELECT fade_out_curve FROM clips WHERE id=1").getInt() == 3,
          "a one-sided drag stops at the last source sample and respects Equal Power");
}
// A mono file's ordinary channel mapping must equal an explicit left-only
// selection. The latter uses the general sample loop, including for overlaps.
void monoChannelMapping() {
    const auto play = [](Precision width, bool overlap, bool leftOnly) {
        Fixture song(48000, 1);
        song.add(1, 0, 20000, 13);
        if (overlap) song.add(2, 0, 20000, 37);
        song.store->db().exec("UPDATE clips SET gain_db=-3.7 WHERE id=1");
        if (leftOnly) song.store->db().exec("UPDATE audio_clips SET channel_mode=1");
        constexpr int frames = 257;
        song.session.graph().setFadeFrames(0);
        if (!song.session.load(*song.store, {}, SessionSpec{2, 48000, frames, width}))
            throw std::runtime_error(song.session.error());
        song.session.transport().play();
        std::vector<double> result;
        std::array<float, frames * 2> narrow{};
        std::array<double, frames * 2> wide{};
        float* out[]{narrow.data(), narrow.data() + frames};
        double* out64[]{wide.data(), wide.data() + frames};
        AudioIo io;
        io.frames = frames;
        io.numOut = 2;
        if (width == Precision::Float64) io.out64 = out64;
        else io.out = out;
        // Cross the first reader page, then take the contiguous path again.
        for (int n = 0; n < 34; ++n) {
            if (!song.session.clips()->prime()) throw std::runtime_error("prime mono clip");
            {
                const audio::CallbackScope callback;
                song.session.process(io);
            }
            if (width == Precision::Float32) std::copy(narrow.begin(), narrow.end(), wide.begin());
            check(std::equal(wide.begin(), wide.begin() + frames, wide.begin() + frames),
                  "mono is identical on both output channels");
            result.insert(result.end(), wide.begin(), wide.end());
        }
        return result;
    };
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        for (const bool overlap : {false, true}) {
            const auto normal = play(width, overlap, false);
            const auto left = play(width, overlap, true);
            check(normal.front() != 0 && normal.size() == left.size() &&
                  std::memcmp(normal.data(), left.data(), left.size() * sizeof(double)) == 0,
                  "mono page output equals the general loop byte for byte");
        }
    }
}

void properties() {
    monoChannelMapping();
    Fixture f;f.add(1,0,500,10,1000);f.add(2,0,500,10,1000);f.add(3,0,500,10,1000);
    f.store->db().exec("UPDATE clips SET gain_db=-6.020599913279624 WHERE id=1; UPDATE clips SET muted=1 WHERE id=3; UPDATE audio_clips SET channel_mode=2 WHERE clip_id=2");
    f.load(512);auto o=f.render(512);
    check(std::abs(o[30]-(f.media[80]*0.5f+f.media[81]))<1e-6f,"overlapping clips gain mute right mode");
    check(std::abs(o[512+30]-(f.media[81]*0.5f+f.media[81]))<1e-6f,"stereo channel routing");
    check(o[500]==0 && o[499]!=0,"clip length ends exactly without default fade");
    Fixture fades;fades.add(1,0,800,0,1000);
    // At 120 BPM 240.24 ticks per sample: 100 samples = 24024 ticks.
    fades.store->db().exec("UPDATE clips SET fade_in_ticks=24024,fade_out_ticks=24024");fades.load(1024);o=fades.render(1024);
    check(o[0]==0 && std::abs(o[50]-fades.media[100]*0.5f)<1e-6f,"linear fade in is per sample");
    check(o[799]==0 && std::abs(o[749]-fades.media[1498]*0.5f)<1e-6f,"linear fade out reaches zero on final sample");
    Fixture loop;loop.add(1,0,2000,7,1000);
    loop.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048,content_offset_ticks=12012");loop.load(2048);o=loop.render(2048);
    bool exact=true;
    for(int i=0;i<2000;++i){auto s=i+50;if(s>=100)s=100+(s-100)%200;exact=exact && o[static_cast<std::size_t>(i)]==loop.media[static_cast<std::size_t>(s+7)*2];}
    check(exact,"clip loop and content offset use source window");
    for(int mode:{1,3}) {
        Fixture m;m.add(1,0,100,0,100);m.store->db().exec("UPDATE audio_clips SET channel_mode="+std::to_string(mode));m.load(128);o=m.render(128);
        const float want=mode==1?m.media[20]:(m.media[20]+m.media[21])*0.5f;
        check(o[10]==want && o[138]==want,"left and mono-sum channel modes");
    }
}
void legacyUnwarpedLoopPastSource() {
    for (const auto offset : {0, 96096}) {
        Fixture f;
        f.add(1, 0, 2000, 7, 300);
        f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,60);"
                           "UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048,"
                           "content_offset_ticks=" + std::to_string(offset));
        f.load(512);
        const auto audio = f.render(512);
        check(audio.front() == f.media[14] && audio[299] == f.media[612] && audio[300] == 0,
              "an old unwarped loop that outgrows the source plays the file once instead of silencing it");
    }
}
void legacyUnwarpedLoopRetainsEnd() {
    for (const bool physicalEnd : {false, true}) {
        for (const auto &[offsetTicks, firstFrame] : {std::pair{0, 0}, std::pair{6006, 50},
                                                        std::pair{24024, 0}, std::pair{96096, 0}}) {
            Fixture f;
            f.add(1, 0, 2000, 7, 300);
            f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,60);"
                               "UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048,"
                               "content_offset_ticks=" + std::to_string(offsetTicks));
            if (physicalEnd)
                f.store->db().exec("INSERT INTO clip_playback_details(clip_id,source_end_ns) VALUES(1,2500000)");
            else
                f.store->db().exec("INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,15015)");
            f.load(512);
            const auto pcm = f.render(512);
            const auto endFrame = physicalEnd ? 120 : 125;
            const auto played = static_cast<std::size_t>(endFrame - firstFrame);
            check(pcm.front() == f.media[static_cast<std::size_t>(7 + firstFrame) * 2] &&
                      pcm[played - 1] == f.media[static_cast<std::size_t>(7 + endFrame - 1) * 2] &&
                      std::all_of(pcm.begin() + static_cast<std::ptrdiff_t>(played), pcm.begin() + 512,
                                  [](float sample) { return sample == 0.f; }),
                  "the nonloop fallback respects End and resets only offsets outside that interval");
        }
    }
}
void editedFades() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f(48000,2,4000,-1);f.add(1,0,800,0,1000);
        f.store->db().exec("UPDATE clips SET fade_in_ticks=24024,fade_in_curve=2");
        OpRequest edit;edit.opType="clip.setFades";
        edit.payload={{"id",1},{"in",{{"tension",0.0}}},{"out",{{"ticks",24024},{"curve",5},{"tension",0.3}}}};
        check(OpJournal(*f.store).commit(edit).ok,"fade gesture commits both sides as one step");
        SessionSpec spec;spec.channels=2;spec.sampleRate=48000;spec.maxFrames=1024;spec.precision=width;
        f.session.graph().setFadeFrames(0);
        check(f.session.load(*f.store,{},spec),"load edited fade at native width");
        f.session.transport().play();
        std::array<std::array<float,1024>,2> narrow{};std::array<std::array<double,1024>,2> wide{};
        float* output[]={narrow[0].data(),narrow[1].data()};double* output64[]={wide[0].data(),wide[1].data()};
        auto render=[&] {
            f.session.transport().locate(0);
            if(!f.session.clips()->prime(std::chrono::seconds(2)))throw std::runtime_error("edited fade prime");
            AudioIo io;io.numOut=2;io.frames=1024;
            if(width==Precision::Float64)io.out64=output64;else io.out=output;
            audio::CallbackScope callback;f.session.process(io);
        };
        auto sample=[&](std::size_t i){return width==Precision::Float64?wide[0][i]:static_cast<double>(narrow[0][i]);};
        render();
        check(std::abs(sample(50)-0.25)<1e-7,"explicit zero tension changes old square to continuous linear exponent");
        const double shaped=0.5*clipFadeShape(0.5,5,0.3);
        check(std::abs(sample(749)-shaped)<(width==Precision::Float64?1e-12:1e-7),"rendered fade-out matches the window's shared continuous evaluator");
        check(sample(0)==0 && sample(799)==0 && sample(800)==0,"edited fade endpoints and placement are exact");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store),"undo rebuilds legacy envelope and absent shape row");
        render();
        check(std::abs(sample(50)-0.125)<1e-7 && sample(799)==0.5,"undo restores old square arithmetic and no automatic end fade");

        const Payload offset={{"ticks",24024},{"startTicks",12012},{"curve",1}};
        edit.payload={{"id",1},{"in",offset},{"out",offset}};
        const auto setOffsets=OpJournal(*f.store).commit(edit);
        check(setOffsets.ok && f.session.refresh(*f.store),"offset fade handles rebuild in the playing session");
        render();
        check(sample(49)==0 && sample(50)==0 && sample(75)==0.25 && sample(100)==0.5,
              "fade-in stays silent until its lower handle and reaches the same peak");
        check(sample(699)==0.5 && sample(724)==0.25 && sample(749)==0 && sample(750)==0 && sample(799)==0,
              "fade-out reaches its independent lower handle and leaves the rest silent");

        edit.payload={{"id",1},{"in",{{"ticks",12013},{"startTicks",12012}}}};
        const auto shortFade=OpJournal(*f.store).commit(edit);
        check(shortFade.ok && f.session.refresh(*f.store),"handle span below one output sample keeps the clip playable");
        render();
        check(sample(49)==0 && sample(50)==0.5 && sample(724)==0.25 && sample(750)==0,
              "sub-sample handle span becomes a step and keeps the opposite fade");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store),"undo restores the authored fade domain");
        render();
        check(sample(50)==0 && sample(75)==0.25 && sample(724)==0.25 && sample(750)==0,
              "undo restores both offset fade envelopes sample exactly");
    }
}
void manualShapePlayback() {
    Fixture fixture(48000, 2, 1024, -1);
    auto& store=*fixture.store;
    fixture.add(1,0,480,0,480);
    const engine::FadeShape incoming{{0,0,0}, {0.25,0.1,0.72}, {0.5,0.2,-0.5}, {1,1,0}};
    const engine::FadeShape outgoing{{0,0,0}, {0.5,0.75,0}, {1,1,0}};
    const auto authoredSide = [](const engine::FadeShape& points,std::int64_t begin,std::int64_t end) {
        return Payload{{"source",{{"base",1},{"begin",ns(begin)},{"end",ns(end)}}},
                       {"shape",clip_fade_shapes::payload(points)}};
    };
    OpRequest request;
    request.opType="clip.setFades";
    request.payload={{"id",1},{"in",authoredSide(incoming,0,120)},{"out",authoredSide(outgoing,360,480)}};
    const auto changed=OpJournal(store).commit(request);
    if(!changed.ok)throw std::runtime_error(changed.error);
    fixture.load(512);
    const auto heard=fixture.render(480);
    check(std::abs(heard[60]-0.1f)<1e-6f && heard[240]==0.5f &&
          std::abs(heard[419]-0.375f)<1e-6f && heard[479]==0.0f,
          "manual fade-in and fade-out use their independent custom points while playing");

    const auto material=rows::readModel(store);
    const auto output=fixture.dir.path()/"written-fades.wav";
    writeClipFadesIntoSource(material.clips.front(),material.audioClips.front(),
                             TempoMap::fromRows(material.tempo),fixture.dir.path()/"audio.wav",output);
    audio::WavReader rendered(output);
    std::array<float,960> pcm{};
    const bool loaded=rendered.read(pcm.data(),480)==480;
    bool same=loaded;
    for(std::size_t frame=0;same && frame<480;++frame)
        same=std::abs(pcm[frame*2]-heard[frame])<1e-6f;
    check(same,"Write Fades renders exactly the custom ramp heard during playback");
}

void shortenedFade() {
    for (const int start : {0, 400}) {
        Fixture f(48000, 2, 4000, -1);
        f.add(1, start, 800, 0, 1000);
        const auto ticks = static_cast<std::int64_t>(start) * 24024 / 100;
        SQLite::Statement placement(f.store->db(), "UPDATE clips SET time_base=0,pos_ticks=?,"
            "length_ticks=192192,pos_ns=NULL,length_ns=NULL WHERE id=1");
        placement.bind(1, ticks);
        placement.exec();
        OpJournal journal(*f.store);
        OpRequest fade;
        fade.opType = "clip.setFades";
        fade.payload = {{"id",1},{"out",{{"ticks",192192}}}};
        check(journal.commit(fade).ok, "set a fade over the entire clip");
        f.load(1024);
        const auto render = [&] {
            f.session.transport().locate(start);
            return f.render(1024);
        };
        const auto before = render();
        OpRequest resize;
        resize.opType = "clip.resize";
        resize.payload = {{"id",1},{"pos",ticks},{"length",96096}};
        check(journal.commit(resize).ok && f.session.refresh(*f.store), "right edge resizes under its fade");
        const auto shorter = render();
        check(std::abs(shorter[0] - 0.5f * 399.0f / 400.0f) < 1e-7f &&
              std::abs(shorter[200] - 0.5f * 199.0f / 400.0f) < 1e-7f &&
              shorter[399] == 0.0f && shorter[400] == 0.0f,
              "shortening clamps the fallback fade to the audible clip span");
        const auto split = clip_edit::prepareSplit(*f.store, 1, 2, {0, ticks + 48048}, 48000);
        const bool splitCommitted = split.ok && clip_edit::commitPrepared(*f.store, split).ok;
        check(splitCommitted && f.session.refresh(*f.store) && render() == shorter,
              "splitting a shortened clip retains the clamped fade exactly");
        if (splitCommitted)
            check(History(*f.store).undo().ok && f.session.refresh(*f.store) && render() == shorter,
                  "Undo of Split restores the shortened clip and its audible fade");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store) && render() == before,
              "Undo of a shorter placement restores the entire original fade exactly");
    }

    Fixture warped(48000, 2, 4000, -1);
    warped.add(1, 0, 400, 0, 1000);
    auto& db = warped.store->db();
    db.exec("UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=96096,pos_ns=NULL,length_ns=NULL,"
        "fade_out_ticks=192192; UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch'");
    const std::array<WarpMarker, 2> markers{{{0, 0}, {1000, 240240}}};
    const auto map = audio::writeWarpMap(markers, 1000);
    if (!map) throw std::runtime_error("prepare shortened fade Warp map");
    SQLite::Statement setMap(db, "UPDATE audio_clips SET warp_markers=? WHERE clip_id=1");
    setMap.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
    setMap.exec();
    warped.load(1024);
    const auto before = warped.render(1024);
    const auto split = clip_edit::prepareSplit(*warped.store, 1, 2, {0, 48048}, 48000);
    check(before[100] > 0.1f && split.ok && clip_edit::commitPrepared(*warped.store, split).ok &&
              warped.session.refresh(*warped.store),
          "a shortened Warp clip can split inside its clamped fade");
    warped.session.transport().locate(0);
    check(warped.render(1024) == before, "the split Warp fade keeps the exact audible envelope");
}
// clip.resize stores fades that fit the new span; Undo restores the authored
// ones and entries journalled before the clamp replay as they were recorded.
void resizeClampsFades() {
    const auto fades = [](Store& store) {
        SQLite::Statement row(store.db(), "SELECT fade_in_ticks,fade_out_ticks,length_ticks FROM clips WHERE id=1");
        if (!row.executeStep()) throw std::runtime_error("resized clip is missing");
        return std::array<std::int64_t, 3>{row.getColumn(0).getInt64(), row.getColumn(1).getInt64(),
                                           row.getColumn(2).getInt64()};
    };
    const auto commit = [](Store& store, const char* type, const Payload& payload) {
        OpRequest request;
        request.opType = type;
        request.payload = payload;
        return OpJournal(store).commit(request);
    };
    Fixture warped(48000, 2, 4000, -1);
    warped.add(1, 0, 800, 0, 1000);
    auto& db = warped.store->db();
    db.exec("UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=192192,pos_ns=NULL,length_ns=NULL;"
            "UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch'");
    const std::array<WarpMarker, 2> markers{{{0, 0}, {1000, 240240}}};
    const auto map = audio::writeWarpMap(markers, 1000);
    if (!map) throw std::runtime_error("prepare resized fade Warp map");
    SQLite::Statement setMap(db, "UPDATE audio_clips SET warp_markers=? WHERE clip_id=1");
    setMap.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
    setMap.exec();
    History history(*warped.store);
    check(commit(*warped.store, "clip.setFades", {{"id",1},{"in",{{"ticks",96096}}},{"out",{{"ticks",144144}}}}).ok,
          "author a Warp fade-in over half the clip and a fade-out over three quarters");
    const auto resized = commit(*warped.store, "clip.resize", {{"id",1},{"pos",0},{"length",48048}});
    check(resized.ok && fades(*warped.store) == std::array<std::int64_t, 3>{48048, 48048, 48048},
          "a raw resize to a quarter clamps both stored fades to the new span");
    const auto copy = clip_edit::copyClip(*warped.store, 1, 48000);
    check(copy.ok, "a Warp clip resized under its fade-in copies");
    if (!copy.ok) std::printf("copy: %s\n", copy.error.c_str());
    check(history.undo().ok && fades(*warped.store) == std::array<std::int64_t, 3>{96096, 144144, 192192},
          "Undo of the resize restores the authored fades and length exactly");
    check(history.redo().ok && fades(*warped.store) == std::array<std::int64_t, 3>{48048, 48048, 48048},
          "Redo of the resize clamps the fades again");
    const auto split = clip_edit::prepareSplit(*warped.store, 1, 2, {0, 24024}, 48000);
    if (!split.ok) std::printf("split: %s\n", split.error.c_str());
    check(split.ok && clip_edit::commitPrepared(*warped.store, split).ok,
          "a Warp clip resized under its fade-in splits");
    check(history.undo().ok && history.undo().ok &&
              fades(*warped.store) == std::array<std::int64_t, 3>{96096, 144144, 192192},
          "Undo of Split and resize returns to the authored fades");

    // An entry journalled before the clamp has a placement image without fade
    // columns. Its Undo and Redo keep the row effects the old build recorded.
    const auto legacy = commit(*warped.store, "clip.resize", {{"id",1},{"pos",0},{"length",48048}});
    if (!legacy.ok) throw std::runtime_error(legacy.error);
    const auto inverse = encodePayload(Payload{{"id",1},{"_placement",{{"id",1},{"track_id",1},{"lane_id",nullptr},
        {"time_base",0},{"pos_ticks",0},{"pos_ns",nullptr},{"length_ticks",192192},{"length_ns",nullptr}}}});
    SQLite::Statement replace(db, "UPDATE ops SET inverse=? WHERE seq=?");
    replace.bind(1, inverse.data(), static_cast<int>(inverse.size()));
    replace.bind(2, legacy.seqs.back());
    replace.exec();
    db.exec("UPDATE clips SET fade_in_ticks=96096,fade_out_ticks=144144 WHERE id=1");
    check(history.undo().ok && fades(*warped.store) == std::array<std::int64_t, 3>{96096, 144144, 192192} &&
              history.redo().ok && fades(*warped.store) == std::array<std::int64_t, 3>{96096, 144144, 48048},
          "a resize journalled before the clamp replays its recorded row effects");

    // An unwarped resize under a long fade-in now ramps fully inside the span.
    Fixture plain(48000, 2, 4000, -1);
    plain.add(1, 0, 800, 0, 1000);
    plain.store->db().exec("UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=192192,pos_ns=NULL,length_ns=NULL");
    check(commit(*plain.store, "clip.setFades", {{"id",1},{"in",{{"ticks",192192}}}}).ok,
          "author a fade-in over the entire unwarped clip");
    plain.load(1024);
    const auto render = [&] {
        plain.session.transport().locate(0);
        return plain.render(1024);
    };
    const auto before = render();
    check(commit(*plain.store, "clip.resize", {{"id",1},{"pos",0},{"length",96096}}).ok &&
              plain.session.refresh(*plain.store), "resize the unwarped clip to half under its fade-in");
    const auto shorter = render();
    check(std::abs(shorter[399] - 0.5f * 399.0f / 400.0f) < 1e-6f && shorter[400] == 0.0f &&
              fades(*plain.store) == std::array<std::int64_t, 3>{96096, 0, 96096},
          "the clamped fade-in ramps over the whole remaining span");
    check(History(*plain.store).undo().ok && plain.session.refresh(*plain.store) && render() == before,
          "Undo of the unwarped resize restores the entire authored fade-in exactly");

    // A fade-out clamped to the span renders exactly as the wider one it
    // replaced, also when the clip edges fall between samples (here at 0.4
    // and 400.6 frames, so the rounded span and the rounded edges differ).
    Fixture tail(48000, 2, 4000, -1);
    tail.add(1, 0, 800, 0, 1000);
    tail.store->db().exec("UPDATE clips SET time_base=0,pos_ticks=96,length_ticks=192192,pos_ns=NULL,length_ns=NULL");
    check(commit(*tail.store, "clip.setFades", {{"id",1},{"out",{{"ticks",192192}}}}).ok,
          "author a fade-out over the entire unaligned clip");
    tail.load(1024);
    check(commit(*tail.store, "clip.resize", {{"id",1},{"pos",96},{"length",96144}}).ok &&
              tail.session.refresh(*tail.store) && fades(*tail.store) == std::array<std::int64_t, 3>{0, 96144, 96144},
          "resize the unaligned clip under its fade-out clamps the fade-out to the span");
    const auto renderTail = [&] {
        tail.session.transport().locate(0);
        return tail.render(1024);
    };
    const auto clamped = renderTail();
    tail.store->db().exec("UPDATE clips SET fade_out_ticks=192192 WHERE id=1");
    check(tail.session.refresh(*tail.store), "reload the unclamped fade-out");
    const auto wider = renderTail();
    check(clamped == wider && clamped[0] > 0.0f && clamped[0] < 0.5f && clamped[399] > 0.0f && clamped[401] == 0.0f,
          "the clamped fade-out renders bit-exact as the wider one over the whole span");
}
void splitSourceClocks() {
    for(const auto sourceRate:{44100u,48000u})for(const bool loop:{false,true}) {
        Fixture f(sourceRate,2,4000);f.add(1,0,800,0,1000);
        f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(24024,60,0)");
        f.store->db().exec("UPDATE clips SET content_offset_ticks=24024");
        if(loop)f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048");
        f.load(1024);const auto original=f.render(1024);
        const auto prepared=clip_edit::prepareSplit(*f.store,1,2,{1,ns(300)},48000);
        check(prepared.ok,"split captures unwarped source clocks across a tempo change");
        if(!prepared.ok){std::printf("split prepare: %s\\n",prepared.error.c_str());continue;}
        const auto committed=clip_edit::commitPrepared(*f.store,prepared);
        check(committed.ok,"prepared split commits as one journal transaction");
        if(!committed.ok){std::printf("split commit: %s\\n",committed.error.c_str());continue;}
        check(f.session.refresh(*f.store),"split refreshes playing session");
        f.session.transport().locate(0);const auto split=f.render(1024);
        check(split==original,"split preserves exact resampled PCM and loop phase on both sides");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store),"split undo rejoins original clip and removes source-clock rows");
        f.session.transport().locate(0);const auto restored=f.render(1024);
        check(restored==original,"split undo restores original rendered bytes");
        check(History(*f.store).redo().ok && f.session.refresh(*f.store),"split redo restores captured rows and clocks");
        f.session.transport().locate(0);const auto redone=f.render(1024);
        check(redone==original,"split redo remains sample exact");
    }
}
void splitInsideFades() {
    for(const auto width:{Precision::Float32,Precision::Float64})for(const std::int64_t cut:{50,750}) {
        Fixture f(48000,2,4000,-1);f.add(1,0,800,0,1000);
        f.store->db().exec("UPDATE clips SET fade_in_ticks=24024,fade_out_ticks=24024,fade_in_curve=2,fade_out_curve=5");
        f.store->db().exec("INSERT INTO clip_playback_details(clip_id,in_tension,out_tension) VALUES(1,0.4,-0.3)");
        SessionSpec spec{2,48000,1024};spec.precision=width;f.session.graph().setFadeFrames(0);
        check(f.session.load(*f.store,{},spec),"load original continuous fades at native width");
        std::vector<double> before(2048),after(2048);
        auto render=[&](std::vector<double>& result) {
            f.session.transport().locate(0);f.session.transport().play();
            if(!f.session.clips()->prime(std::chrono::seconds(2)))throw std::runtime_error("split fade prime");
            std::array<std::array<float,1024>,2> narrow{};std::array<std::array<double,1024>,2> wide{};
            float* out[]={narrow[0].data(),narrow[1].data()};double* out64[]={wide[0].data(),wide[1].data()};
            AudioIo io;io.numOut=2;io.frames=1024;
            if(width==Precision::Float64)io.out64=out64;else io.out=out;
            {audio::CallbackScope callback;f.session.process(io);}
            for(std::size_t c=0;c<2;++c)for(std::size_t i=0;i<1024;++i)
                result[c*1024+i]=width==Precision::Float64?wide[c][i]:static_cast<double>(narrow[c][i]);
        };
        render(before);
        const auto prepared=clip_edit::prepareSplit(*f.store,1,2,{1,ns(cut)},48000);
        check(prepared.ok && clip_edit::commitPrepared(*f.store,prepared).ok && f.session.refresh(*f.store),"split inside an active fade commits and rebuilds");
        render(after);check(before==after,"split preserves exact original fade gain on both sides of its cut");
        OpRequest reset;reset.opType="clip.setFades";reset.payload={{"id",2},{"in",{{"ticks",0}}},{"out",{{"ticks",0}}}};
        check(OpJournal(*f.store).commit(reset).ok && History(*f.store).undo().ok && f.session.refresh(*f.store),"fade handle edit and undo restore retained envelope clocks");
        render(after);check(before==after,"undo of fade handle restores the split envelope exactly");
    }
}

std::vector<double> renderSplitPcm(Fixture& f,Precision width,std::int32_t frames) {
    if(frames<=0)return {};
    f.session.transport().locate(0);f.session.transport().play();
    // The edit ranges below are in timeline frames. Render through the
    // graph's physical latency and compare the same audible timeline range.
    const auto* graph=f.session.graph().currentGraph();
    const auto latency=graph ? graph->latencySamples() : 0;
    const auto renderFrames=static_cast<std::int64_t>(frames)+latency;
    const auto total=static_cast<std::size_t>(frames);
    std::vector<double> result(total*2);
    std::array<float,2048> narrow{};std::array<double,2048> wide{};
    float* out[]={narrow.data(),narrow.data()+1024};double* out64[]={wide.data(),wide.data()+1024};
    for(std::int64_t first=0;first<renderFrames;) {
        const auto count=static_cast<std::int32_t>(std::min<std::int64_t>(1024,renderFrames-first));
        if(!f.session.clips() || !f.session.clips()->prime(std::chrono::seconds(5)))return {};
        AudioIo io;io.numOut=2;io.frames=count;
        if(width==Precision::Float64)io.out64=out64;else io.out=out;
        {audio::CallbackScope callback;f.session.process(io);}
        for(std::size_t c=0;c<2;++c)for(std::int32_t i=0;i<count;++i) {
            const auto timeline=first+i-latency;
            if(timeline<0)continue;
            const auto offset=static_cast<std::size_t>(i);
            result[c*total+static_cast<std::size_t>(timeline)]=width==Precision::Float64?
                wide[c*1024+offset]:static_cast<double>(narrow[c*1024+offset]);
        }
        first+=count;
    }
    return result;
}

// Every project has the fade tables since schema 1.24; a fixture without them is broken.
void installVolumeEnvelopeTable(Store& store) {
    if (!store.db().tableExists(clip_volume::kTable))
        throw std::runtime_error("the fixture project lacks the clip volume table");
}

void volumeEnvelopePlayback() {
    constexpr auto placementFrames = 800;
    for (const auto width : {Precision::Float32, Precision::Float64}) {
        Fixture fixture(48000, 2, 4000, -1);
        installVolumeEnvelopeTable(*fixture.store);
        fixture.add(1, 0, placementFrames, 17, 300);
        fixture.store->db().exec(
            "UPDATE clips SET gain_db=-6,fade_in_ticks=24024,fade_out_ticks=24024,loop_enabled=1,"
            "loop_start_ticks=24024,loop_len_ticks=48048,content_offset_ticks=12012");
        SessionSpec format{2, 48000, 1024};
        format.precision = width;
        fixture.session.graph().setFadeFrames(0);
        if (!fixture.session.load(*fixture.store, {}, format))
            throw std::runtime_error(fixture.session.error());

        const auto plain = renderSplitPcm(fixture, width, placementFrames);
        const std::array<clip_volume::Point, 4> points{{
            {17, -12, 0, {}}, {117, 0, 0, {}}, {217, 12, 0, {}}, {316, -6, 0, {}}}};
        const auto committed = OpJournal(*fixture.store).commit(clip_volume::set(1, points));
        if (!committed.ok || !fixture.session.refresh(*fixture.store))
            throw std::runtime_error(committed.ok ? fixture.session.error() : committed.error);
        const auto shaped = renderSplitPcm(fixture, width, placementFrames);
        if (plain.empty() || shaped.empty()) throw std::runtime_error("prime clip volume envelope");
        const auto tolerance = width == Precision::Float64 ? 1e-12 : 1e-6;
        const auto same = [tolerance](double firstValue, double secondValue) {
            return std::abs(firstValue - secondValue) < tolerance;
        };
        const auto plainGain = std::pow(10.0, -6.0 / 20);
        const auto boost = std::pow(10.0, 12.0 / 20);
        check(same(shaped[50], 0.25 * plainGain) && same(shaped[150], 0.5 * plainGain * boost) &&
                  same(shaped[250], 0.5 * plainGain) && same(shaped[350], shaped[150]),
              "source-window knots repeat inside the clip loop and keep plain gain and fades independent");
        check(same(shaped[750], 0.5 * plainGain * boost * 0.49) && shaped[0] == 0 && shaped[799] == 0,
              "the +12 dB peak multiplies the authored fade-out with exact silent endpoints");
        check(History(*fixture.store).undo().ok && fixture.session.refresh(*fixture.store) &&
                  renderSplitPcm(fixture, width, placementFrames) == plain,
              "one Undo removes the volume envelope and restores bit-exact dry rendering");
        check(History(*fixture.store).redo().ok && fixture.session.refresh(*fixture.store) &&
                  renderSplitPcm(fixture, width, placementFrames) == shaped,
              "one Redo restores the exact rendered volume envelope");

        fixture.store->db().exec("UPDATE audio_clips SET reverse=1");
        if (!fixture.session.refresh(*fixture.store)) throw std::runtime_error(fixture.session.error());
        const auto reversed = renderSplitPcm(fixture, width, placementFrames);
        check(!reversed.empty() && same(reversed[49], 0.5 * plainGain * boost * 0.49) &&
                  same(reversed[149], 0.5 * plainGain),
              "a reversed window keeps every volume knot attached to its original source frame");
    }
}

void croppedVolumeEnvelopePlayback() {
    constexpr auto placementFrames = 300;
    constexpr auto cropFrames = 100;
    Fixture fixture;
    installVolumeEnvelopeTable(*fixture.store);
    fixture.add(1, 0, placementFrames, 17, placementFrames);
    const std::array<clip_volume::Point, 4> points{{
        {17, -12, 0, {}}, {117, 0, 0, {}}, {217, 12, 0, {}}, {316, -6, 0, {}}}};
    const auto committed = OpJournal(*fixture.store).commit(clip_volume::set(1, points));
    if (!committed.ok) throw std::runtime_error(committed.error);
    fixture.load(1024);
    const auto before = renderSplitPcm(fixture, Precision::Float32, placementFrames);
    fixture.store->db().exec("UPDATE audio_clips SET src_start_frames=117,src_len_frames=200");
    if (!fixture.session.refresh(*fixture.store)) throw std::runtime_error(fixture.session.error());
    const auto cropped = renderSplitPcm(fixture, Precision::Float32, placementFrames);
    bool exact = !before.empty() && !cropped.empty();
    for (std::size_t channel = 0; exact && channel < 2; ++channel) {
        const auto* original = before.data() + channel * placementFrames + cropFrames;
        const auto* retained = cropped.data() + channel * placementFrames;
        exact = std::equal(original, original + placementFrames - cropFrames, retained);
    }
    check(exact, "advancing the source-window offset keeps the retained envelope samples bit-exact");
}

void warpedVolumeEnvelopePlayback() {
    constexpr auto lapFrames = 14400;
    struct WarpCase { const char* mode; bool reversed; const char* witness; };
    const std::array<WarpCase, 3> cases{{
        {"re-pitch", false, "native Warp projects source volume knots through nonuniform markers and repeated loop laps"},
        {"complex", false, "R3 Warp multiplies output PCM at source volume knots after compensation and loop wrapping"},
        {"complex", true, "prepared reverse Warp retains original file-frame volume knots through every lap"}}};
    for (const auto& item : cases) {
        Fixture fixture(48000, 2, 16000, -1);
        installVolumeEnvelopeTable(*fixture.store);
        fixture.add(1, 0, 2 * lapFrames, 19, 12000);
        auto& db = fixture.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
                "UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=6918912,pos_ns=NULL,length_ns=NULL,"
                "loop_enabled=1,loop_len_ticks=3459456");
        const std::array<WarpMarker, 3> markers{{{0, 0}, {6000, 1153152}, {12000, 3459456}}};
        const auto markerMap = audio::writeWarpMap(markers, 12000);
        if (!markerMap) throw std::runtime_error("prepare clip volume Warp map");
        SQLite::Statement setMap(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode=?,warp_markers=?,reverse=? WHERE clip_id=1");
        setMap.bind(1, item.mode);
        setMap.bind(2, markerMap.bytes.data(), static_cast<int>(markerMap.bytes.size()));
        setMap.bind(3, item.reversed ? 1 : 0);
        setMap.exec();
        fixture.load(1024);
        const auto plain = renderSplitPcm(fixture, Precision::Float32, 2 * lapFrames);
        const std::array<clip_volume::Point, 2> points{{{3019, -6, 0, {}}, {9019, 12, 0, {}}}};
        const auto committed = OpJournal(*fixture.store).commit(clip_volume::set(1, points));
        if (!committed.ok || !fixture.session.refresh(*fixture.store))
            throw std::runtime_error(committed.ok ? fixture.session.error() : committed.error);
        const auto shaped = renderSplitPcm(fixture, Precision::Float32, 2 * lapFrames);
        const auto followsSource = [&](std::size_t frame, double decibels) {
            const auto factor = std::pow(10.0, decibels / 20);
            return !plain.empty() && !shaped.empty() && std::abs(plain[frame]) > 0.1 &&
                std::abs(shaped[frame] - plain[frame] * factor) < 2e-6;
        };
        const std::size_t firstKnot = item.reversed ? lapFrames - 1 - 2400 : 2400;
        const std::size_t lastKnot = item.reversed ? lapFrames - 1 - 9600 : 9600;
        check(followsSource(firstKnot, -6) && followsSource(lastKnot, 12) &&
                  followsSource(lapFrames + firstKnot, -6) && followsSource(lapFrames + lastKnot, 12),
              item.witness);
    }
}

class VolumeSquareDevice final : public device::DeviceInstance {
public:
    const device::DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    void process(const NodeIo& io) noexcept override {
        for (std::int32_t channel = 0; channel < io.channels; ++channel) {
            for (std::int32_t frame = io.blockOffset; frame < io.blockOffset + io.frames; ++frame) {
                const auto input = io.in[channel][frame];
                io.out[channel][frame] = input * input;
            }
        }
    }

private:
    device::DeviceIdentity identity_{"vst3", "volume-square", "Square", "", "1"};
};

void offlineVolumeEnvelopePlayback() {
    Fixture fixture(48000, 2, 1024, -1);
    installVolumeEnvelopeTable(*fixture.store);
    fixture.add(1, 0, 256, 0, 1024);
    const auto mediaHash = media::blake3File(fixture.dir.path() / "audio.wav");
    if (!mediaHash) throw std::runtime_error("hash clip volume render source");
    auto& db = fixture.store->db();
    SQLite::Statement sourceHash(db, "UPDATE media_files SET hash_blake3=? WHERE id=1");
    sourceHash.bind(1, mediaHash.hex);
    sourceHash.exec();
    db.exec("INSERT INTO plugin_refs(id,format,uid,name,version,subtype) "
            "VALUES(1,'vst3','volume-square','Square','1','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(1,1);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'Square')");
    const std::array<clip_volume::Point, 1> points{{{0, -6, 0, {}}}};
    const auto committed = OpJournal(*fixture.store).commit(clip_volume::set(1, points));
    if (!committed.ok) throw std::runtime_error(committed.error);

    render::FreezeCaptureSpec format;
    format.tracks = {1};
    format.endSample = 256;
    format.session = {2, 48000, 64};
    const auto capture = render::captureFreezeAudio(*fixture.store, format,
        [](const DeviceRequest&, std::string&) { return std::make_unique<VolumeSquareDevice>(); });
    if (!capture.ready()) throw std::runtime_error(capture.error());
    const auto& streams = capture.streams().front();
    audio::WavReader pre(streams.preFx), post(streams.postFx);
    std::array<float, 512> dry{}, wet{};
    const auto expected = 0.5 * std::pow(10.0, -6.0 / 20);
    check(pre.read(dry.data(), 256) == 256 && post.read(wet.data(), 256) == 256 &&
              std::abs(dry[200] - expected) < 1e-6 && std::abs(wet[200] - expected * expected) < 1e-6,
          "offline freeze PCM applies clip volume before the track's nonlinear device");
}

bool twoSplitAudioRoundTrip(Fixture& f,Precision width,std::int32_t frames,
                           std::int32_t clipBegin,std::int32_t clipEnd,
                           std::int32_t firstCut,std::int32_t lastCut,
                           clip_edit::TimePoint begin,clip_edit::TimePoint end) {
    SessionSpec spec{2,48000,1024};spec.precision=width;f.session.graph().setFadeFrames(0);
    const bool loaded=f.session.load(*f.store,{},spec);
    check(loaded,"load native audio for one two-point split");if(!loaded)return false;
    const auto original=renderSplitPcm(f,width,frames);
    const auto total=static_cast<std::size_t>(frames);
    bool baseline=original.size()==total*2;
    if(baseline)for(std::size_t c=0;c<2;++c) {
        for(const auto cut:{firstCut,lastCut})for(const auto offset:{-16,0}) {
            const auto at=static_cast<std::size_t>(cut+offset);
            baseline=baseline && std::any_of(original.begin()+static_cast<std::ptrdiff_t>(c*total+at),
                original.begin()+static_cast<std::ptrdiff_t>(c*total+at+16),[](double value){return std::abs(value)>1e-9;});
        }
        for(std::int32_t i=0;i<frames;++i)
            if(i<clipBegin || i>=clipEnd)baseline=baseline && original[c*total+static_cast<std::size_t>(i)]==0;
    }
    check(baseline && f.session.clips()->underrunSamples()==0,
          "two-point baseline is audible on both sides of both cuts and silent outside its placement");
    if(!baseline)return false;
    const auto prepared=clip_edit::prepareSplit(*f.store,1,2,3,begin,end,48000);
    check(prepared.ok,"prepare both audio cuts from one original image");if(!prepared.ok)return false;
    const bool committed=clip_edit::commitPrepared(*f.store,prepared).ok && f.session.refresh(*f.store);
    check(committed,"commit and refresh both audio cuts as one edit");if(!committed)return false;
    check(f.store->db().execAndGet("SELECT count(*) FROM clips WHERE id IN (1,2,3)").getInt()==3,
          "two-point audio split creates both caller-identified pieces");
    const auto split=renderSplitPcm(f,width,frames);
    check(split.size()==original.size() && split==original,
          "two cuts preserve every native PCM sample, source phase and original fade envelope");
    const bool undone=History(*f.store).undo().ok && f.session.refresh(*f.store);
    check(undone && f.store->db().execAndGet("SELECT count(*) FROM clips").getInt()==1,
          "one audio undo removes both created pieces");if(!undone)return false;
    const auto restored=renderSplitPcm(f,width,frames);
    check(restored.size()==original.size() && restored==original,"one audio undo restores all original PCM exactly");
    const bool redone=History(*f.store).redo().ok && f.session.refresh(*f.store);
    check(redone && f.store->db().execAndGet("SELECT count(*) FROM clips WHERE id IN (1,2,3)").getInt()==3,
          "one audio redo restores both captured pieces");if(!redone)return false;
    const auto replayed=renderSplitPcm(f,width,frames);
    check(replayed.size()==original.size() && replayed==original,"one audio redo restores all split PCM exactly");
    return true;
}
void twoPointSplitSourceClocks() {
    for(const auto sourceRate:{44100u,48000u})for(const auto width:{Precision::Float32,Precision::Float64})for(const bool loop:{false,true}) {
        Fixture f(sourceRate,2,4000);f.add(1,73,800,11,2000);
        f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(72072,60,0);"
            "UPDATE clips SET content_offset_ticks=12012,fade_in_ticks=96096,fade_out_ticks=24024,fade_in_curve=2,fade_out_curve=5;"
            "INSERT INTO clip_playback_details(clip_id,in_tension,out_tension) VALUES(1,0.4,-0.3)");
        if(loop)f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048");
        (void)twoSplitAudioRoundTrip(f,width,1024,73,873,130,816,{1,ns(130)},{1,ns(816)});
    }
}
// SC-685: a Complex-warped clip plays on through the window's Loop switch and brace edits
// (ui::setLoop, committed and synchronised as the document does): Loop switched on, switched off
// just after a wrap, and the brace moved before and after a wrap. The playing position does not
// move, so every sample matches a run without the edit; before the fix the stretcher's delayed
// reader started its lead-in again and the track fell silent.
void loopEditKeepsWarpReader() {
    constexpr auto quarter=textproj::kPPQ; // 24,000 samples at 120 BPM and 48 kHz
    constexpr int block=512;
    enum class Change{None,On,OffAfterWrap,Moved,MovedAfterWrap};
    const auto setLoop=[](Fixture& f,bool on,ui::LoopRange range){
        const auto edit=ui::setLoop(readTransportSettings(*f.store),on,range);
        if(!edit.refusal.empty() || edit.ops.empty() || !OpJournal(*f.store).commit(edit.ops).ok)
            throw std::runtime_error("commit the loop edit");
    };
    // `wraps`: the song loop is one quarter long and the edit comes 576 samples after its first wrap.
    const auto run=[&](bool wraps,Change change,std::int32_t& delay){
        Fixture f(48000,2,12000,440);f.add(1,0,48000,0,12000);
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
            "UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=46126080,pos_ns=NULL,length_ns=NULL,"
            "loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760;"
            "UPDATE audio_clips SET warp_enabled=1,warp_mode='complex'");
        const std::array<WarpMarker,2> markers{{{0,0},{12000,quarter}}};
        const auto map=audio::writeWarpMap(markers,12000);
        if(!map)throw std::runtime_error("prepare the Warp marker map");
        SQLite::Statement setMap(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=1");
        setMap.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));setMap.exec();
        if(change!=Change::On)setLoop(f,true,{0,wraps?quarter:2*quarter});
        f.load(block);
        delay=f.session.clips()->warpLatencyFor(1);
        const std::int64_t editAt=wraps?48*block:20*block; // 576 samples after the wrap at 24,000
        std::vector<float> left;
        for(std::int64_t at=0;at<editAt+8192;at+=block) {
            if(at==editAt)switch(change){
            case Change::None:break;
            case Change::On:setLoop(f,true,{0,4*quarter});break;
            case Change::OffAfterWrap:setLoop(f,false,{0,quarter});break;
            case Change::Moved:setLoop(f,true,{quarter/4,3*quarter});break;
            case Change::MovedAfterWrap:setLoop(f,true,{0,2*quarter});break;
            }
            if(at==editAt && change!=Change::None && !f.session.refresh(*f.store))throw std::runtime_error(f.session.error());
            const auto out=f.render(block);
            left.insert(left.end(),out.begin(),out.begin()+block);
        }
        return left;
    };
    for(const bool wraps:{false,true}) {
        std::int32_t delay=0;
        const auto reference=run(wraps,Change::None,delay);
        const auto loud=std::count_if(reference.begin(),reference.end(),[](float v){return std::abs(v)>1e-3f;});
        check(delay>block && loud>static_cast<std::ptrdiff_t>(reference.size()*3/4),
              "SC-685: the Complex clip has a stretcher delay and sounds through the reference run");
        const std::array changes=wraps?std::array{Change::OffAfterWrap,Change::MovedAfterWrap}:std::array{Change::On,Change::Moved};
        for(const auto change:changes) {
            const auto edited=run(wraps,change,delay);
            const char* name[]={"","Loop switched on","Loop switched off just after a wrap","the brace moved","the brace moved after a wrap"};
            const auto label=std::string("SC-685: ")+name[static_cast<int>(change)]+
                             " plays the Complex clip on, sample for sample, with no gap for the stretcher's delay";
            if(edited!=reference) {
                std::size_t first=0;while(first<edited.size() && edited[first]==reference[first])++first;
                std::printf("  first difference at %zu of %zu (delay %d)\n",first,edited.size(),delay);
            }
            check(edited==reference,label.c_str());
        }
    }
    // SC-685: two loop edits that each follow a wrap within one stretcher delay keep the earlier
    // laps readable so the Complex-warped clip never falls silent during the stretcher's delay.
    {
        Fixture f(48000,2,12000,440);f.add(1,0,48000,0,12000);
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
            "UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=46126080,pos_ns=NULL,length_ns=NULL,"
            "loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760;"
            "UPDATE audio_clips SET warp_enabled=1,warp_mode='complex'");
        const std::array<WarpMarker,2> markers{{{0,0},{12000,quarter}}};
        const auto map=audio::writeWarpMap(markers,12000);
        if(!map)throw std::runtime_error("prepare the Warp marker map");
        SQLite::Statement setMap(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=1");
        setMap.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));setMap.exec();
        // Loop 1: 750 samples (quarter/32) wraps at 750 -> edit 1 at 1,024 (2*block) to 1,000 samples
        // (quarter/24) -> wraps at 1,750 -> edit 2 at 2,048 (4*block) to Loop off (gap 1,024 < delay).
        // Let the stretcher warm up across 8 blocks before edit 1 so output is already sounding.
        setLoop(f,true,{0,quarter/32}); // 750 samples
        f.load(block);
        const std::int32_t delay=f.session.clips()->warpLatencyFor(1);
        std::vector<float> left;
        const std::int64_t edit1=10*block; // 5,120 (after 6 wraps in [0, 750), pos = 620)
        const std::int64_t edit2=12*block; // 6,144 (after wrap in [0, 1,000) at 5,500, gap 1,024 < delay)
        for(std::int64_t at=0;at<22*block;at+=block) {
            if(at==edit1) {
                setLoop(f,true,{0,quarter/24}); // 1,000 samples
                if(!f.session.refresh(*f.store))throw std::runtime_error(f.session.error());
            } else if(at==edit2) {
                setLoop(f,false,{0,quarter/24});
                if(!f.session.refresh(*f.store))throw std::runtime_error(f.session.error());
            }
            const auto out=f.render(block);
            left.insert(left.end(),out.begin(),out.begin()+block);
        }
        bool anySilentBlock=false;
        for(std::int64_t at=edit2;at<22*block;at+=block) {
            float peak=0.f;
            for(int i=0;i<block;++i) peak=std::max(peak,std::abs(left[static_cast<std::size_t>(at+i)]));
            if(peak<1e-3f) anySilentBlock=true;
        }
        check(delay>edit2-edit1 && !anySilentBlock,
              "SC-685: two post-wrap loop edits within one stretcher delay keep the Complex clip sounding without a gap");
    }
}
void twoPointSplitWarpFades() {
    constexpr auto quarter=textproj::kPPQ;
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f(48000,2,12000,440);f.add(1,0,48000,0,12000);
        auto& db=f.store->db();
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
            "UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=11531520,pos_ns=NULL,length_ns=NULL,"
            "loop_enabled=1,loop_start_ticks=0,loop_len_ticks=5765760,fade_in_ticks=8648640,fade_out_ticks=8648640,fade_in_curve=2,fade_out_curve=4;"
            "UPDATE audio_clips SET warp_enabled=1,warp_mode='complex';"
            "INSERT INTO clip_playback_details(clip_id,in_tension,out_tension) VALUES(1,0.35,-0.4)");
        const std::array<WarpMarker,2> markers{{{0,0},{12000,quarter}}};
        const auto map=audio::writeWarpMap(markers,12000);
        check(static_cast<bool>(map),"prepare the original two-point Warp marker map");if(!map)continue;
        SQLite::Statement setMap(db,"UPDATE audio_clips SET warp_markers=? WHERE clip_id=1");
        setMap.bind(1,map.bytes.data(),static_cast<int>(map.bytes.size()));setMap.exec();
        const auto originalMap=db.execAndGet("SELECT hex(warp_markers) FROM audio_clips WHERE clip_id=1").getString();
        if(!twoSplitAudioRoundTrip(f,width,50000,0,48000,12000,18000,{0,quarter/2},{0,3*quarter/4}))continue;
        check(db.execAndGet("SELECT count(*) FROM clip_warp_fade_domains WHERE clip_id IN (1,2,3) AND "
            "in_begin_ticks=0 AND in_end_ticks=8648640 AND out_begin_ticks=2882880 AND out_end_ticks=11531520").getInt()==3,
            "both Warp cuts retain the first image's complete original fade domains");
        bool sameMap=true;
        SQLite::Statement maps(db,"SELECT hex(warp_markers) FROM audio_clips ORDER BY clip_id");
        while(maps.executeStep())sameMap=sameMap && maps.getColumn(0).getString()==originalMap;
        check(sameMap,"two-point Warp split and one redo retain the original marker bytes");
    }
}

void rangeSurvivorPcm(std::uint32_t sourceRate,Precision width,bool loop,bool wholeTime) {
    Fixture f(sourceRate,2,4000);f.add(1,100,800,11,2000);
    auto& db=f.store->db();
    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(24024,60,0);"
        "UPDATE clips SET content_offset_ticks=24024,fade_in_ticks=96096,fade_out_ticks=24024,fade_in_curve=2,fade_out_curve=5;"
        "INSERT INTO clip_playback_details(clip_id,in_tension,out_tension) VALUES(1,0.4,-0.3)");
    if(loop)db.exec("UPDATE clips SET time_base=0,pos_ticks=24024,length_ticks=96096,pos_ns=NULL,length_ns=NULL,"
        "loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048");
    SessionSpec spec{2,48000,2048};spec.precision=width;f.session.graph().setFadeFrames(0);
    const bool loaded=f.session.load(*f.store,{},spec);
    check(loaded,"load a faded source whose only range survivor will be its tail");if(!loaded)return;
    auto render=[&](std::int32_t frames) {
        f.session.transport().locate(0);f.session.transport().play();
        if(!f.session.clips()->prime(std::chrono::seconds(2)))return std::vector<double>{};
        const auto count=static_cast<std::size_t>(frames);
        std::vector<double> result(count*2);std::vector<float> narrow(count*2);
        float* out[]={narrow.data(),narrow.data()+frames};double* out64[]={result.data(),result.data()+frames};
        AudioIo io;io.numOut=2;io.frames=frames;if(width==Precision::Float64)io.out64=out64;else io.out=out;
        {audio::CallbackScope callback;f.session.process(io);}
        if(width==Precision::Float32)std::copy(narrow.begin(),narrow.end(),result.begin());
        return result;
    };
    const auto original=render(1200);
    bool audible=original.size()==2400;
    if(audible)for(std::size_t channel=0;channel<2;++channel) {
        const auto base=channel*1200;
        audible=audible && original[base+299]!=0 && original[base+300]!=0 && original[base+750]!=0;
        for(std::size_t frame=0;frame<1200;++frame)
            if(frame<100 || frame>=900)audible=audible && original[base+frame]==0;
    }
    check(audible && f.session.clips()->underrunSamples()==0,
          "sole-tail baseline has real audio at the retained edge and original fade-out, with exact placement silence");
    if(!audible)return;
    const clip_edit::RangeSelection selection{{1},{1,ns(50)},{1,ns(300)}};
    clip_edit::PreparedEdit edit;
    if(wholeTime)edit=clip_edit::prepareDeleteTime(*f.store,12012,48048,48000);
    else if(loop) {
        auto cut=clip_edit::prepareCutRange(*f.store,selection,48000);
        check(cut.copy.ok && cut.copy.images.size()==1,"Cut captures only the removed material before preserving its original-ID tail");
        if(!cut.copy.ok || cut.copy.images.size()!=1)return;
        edit=std::move(cut.edit);
    } else edit=clip_edit::prepareDeleteRange(*f.store,selection,48000);
    check(edit.ok,"prepare a sole-tail material or whole-Time removal");if(!edit.ok)return;
    const bool committed=clip_edit::commitPrepared(*f.store,edit).ok && f.session.refresh(*f.store);
    check(committed,"commit and refresh one sole-tail removal");if(!committed)return;
    auto sameIdentity=[&] {
        return db.execAndGet("SELECT count(*) FROM clips").getInt()==1 &&
            db.execAndGet("SELECT count(*) FROM clips WHERE id=1").getInt()==1 &&
            db.execAndGet("SELECT count(*) FROM audio_clips WHERE clip_id=1 AND media_id=1 AND src_start_frames=11 AND src_len_frames=2000").getInt()==1;
    };
    check(sameIdentity(),"the sole audible tail keeps its original clip and audio-source row identity");
    const std::int32_t frames=wholeTime?950:1200;
    std::vector<double> expected(static_cast<std::size_t>(frames)*2);
    for(std::size_t channel=0;channel<2;++channel)for(std::int32_t frame=0;frame<frames;++frame) {
        const auto source=wholeTime && frame>=50?frame+250:frame;
        expected[channel*static_cast<std::size_t>(frames)+static_cast<std::size_t>(frame)]=
            !wholeTime && frame>=50 && frame<300?0:original[channel*1200+static_cast<std::size_t>(source)];
    }
    const auto after=render(frames);
    check(after.size()==expected.size() && after==expected,wholeTime?
        "Delete Time shifts the original suffix by exactly the removed duration, preserving source phase, loop and fades":
        "material Delete/Cut silences only the selected interval and keeps the original suffix at its exact timeline samples");
    const bool undone=History(*f.store).undo().ok && f.session.refresh(*f.store);
    check(undone && sameIdentity(),"one sole-tail undo restores the original clip and source identities");if(!undone)return;
    const auto restored=render(1200);
    check(restored.size()==original.size() && restored==original,"one sole-tail undo restores every original native PCM sample");
    const bool redone=History(*f.store).redo().ok && f.session.refresh(*f.store);
    check(redone && sameIdentity(),"one sole-tail redo retains the captured original identities");if(!redone)return;
    const auto replayed=render(frames);
    check(replayed.size()==expected.size() && replayed==expected,"one sole-tail redo restores the exact retained PCM and original envelope");
}
void rangeSurvivorSourceClocks() {
    for(const auto sourceRate:{44100u,48000u})for(const auto width:{Precision::Float32,Precision::Float64}) {
        // Delete a linear prefix; Cut a musical, looped prefix. Their shared
        // trim receives both clocks without duplicating the full audio matrix.
        for(const bool loop:{false,true})rangeSurvivorPcm(sourceRate,width,loop,false);
        rangeSurvivorPcm(sourceRate,width,true,true); // whole-Time removal also relocates the surviving tail
    }
}
void silenceSourceClocks() {
    for(const auto sourceRate:{44100u,48000u}) {
        Fixture f(sourceRate,2,4000);f.add(1,0,800,0,1000);
        f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(24024,60)");
        f.store->db().exec("UPDATE clips SET content_offset_ticks=24024,fade_in_ticks=96096,fade_out_ticks=24024");
        f.load(2048);const auto original=f.render(1200);
        const auto prepared=clip_edit::prepareInsertSilence(*f.store,48048,12012,48000);
        check(prepared.ok && clip_edit::commitPrepared(*f.store,prepared).ok && f.session.refresh(*f.store),"Insert Silence splits and moves a faded resampled source");
        f.session.transport().locate(0);const auto shifted=f.render(1300);
        bool exact=true;
        for(std::size_t c=0;c<2;++c)for(std::size_t i=0;i<1300;++i) {
            const float expected=i>=300 && i<400?0:original[c*1200+(i<300?i:i-100)];
            exact=exact && shifted[c*1300+i]==expected;
        }
        check(exact,"Insert Silence preserves source samples and fade envelopes exactly around the silent gap");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store),"undo Insert Silence refreshes original source");
        f.session.transport().locate(0);check(f.render(1200)==original,"Insert Silence undo restores original PCM bytes");
    }
}

void deleteTimeSourceClocks() {
    for(const auto sourceRate:{44100u,48000u})for(const auto width:{Precision::Float32,Precision::Float64})for(const bool loop:{false,true}) {
        Fixture f(sourceRate,2,4000);f.add(1,0,800,0,2000);
        f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(24024,60)");
        f.store->db().exec("UPDATE clips SET content_offset_ticks=24024,fade_in_ticks=96096,fade_out_ticks=24024");
        if(loop)f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048");
        SessionSpec spec{2,48000,2048};spec.precision=width;f.session.graph().setFadeFrames(0);
        check(f.session.load(*f.store,{},spec),"load Delete Time source at native precision");
        auto render=[&](int frames) {
            f.session.transport().locate(0);f.session.transport().play();
            if(!f.session.clips()->prime(std::chrono::seconds(2)))throw std::runtime_error("Delete Time prime");
            std::vector<double> result(static_cast<std::size_t>(frames)*2);
            std::vector<float> narrow(static_cast<std::size_t>(frames)*2);
            float* out[]={narrow.data(),narrow.data()+frames};double* out64[]={result.data(),result.data()+frames};
            AudioIo io;io.numOut=2;io.frames=frames;
            if(width==Precision::Float64)io.out64=out64;else io.out=out;
            {audio::CallbackScope callback;f.session.process(io);}
            if(width==Precision::Float32)std::copy(narrow.begin(),narrow.end(),result.begin());
            return result;
        };
        const auto original=render(1200);
        const auto prepared=clip_edit::prepareDeleteTime(*f.store,48048,72072,48000);
        check(prepared.ok && clip_edit::commitPrepared(*f.store,prepared).ok && f.session.refresh(*f.store),"Delete Time trims a resampled source and retained fade domains");
        const auto after=render(1000);bool exact=true;
        for(std::size_t channel=0;channel<2;++channel)for(std::size_t position=0;position<1000;++position)
            exact=exact && after[channel*1000+position]==original[channel*1200+(position<300?position:position+200)];
        check(exact,"heard samples equal the original with only the selected time removed, both precisions and looping sources");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store) && render(1200)==original,"Delete Time undo restores the exact rendered PCM");
        check(History(*f.store).redo().ok && f.session.refresh(*f.store) && render(1000)==after,"Delete Time redo restores the exact captured source clocks");
    }
}

void timeClipboardSourceClocks() {
    for(const auto sourceRate:{44100u,48000u})for(const auto width:{Precision::Float32,Precision::Float64})for(const bool loop:{false,true}) {
        Fixture f(sourceRate,2,4000);f.add(1,0,800,0,2000);f.add(2,1100,200,2000,500);
        f.store->db().exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(24024,60),(96096,240)");
        f.store->db().exec("UPDATE clips SET fade_in_ticks=48048,fade_out_ticks=12012 WHERE id=1");
        if(loop)f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048 WHERE id=1");
        SessionSpec spec{2,48000,2048};spec.precision=width;f.session.graph().setFadeFrames(0);
        check(f.session.load(*f.store,{},spec),"load whole-Time clipboard sources at native precision");
        auto render=[&](int frames) {
            f.session.transport().locate(0);f.session.transport().play();
            if(!f.session.clips()->prime(std::chrono::seconds(2)))throw std::runtime_error("Time clipboard prime");
            std::vector<double> result(static_cast<std::size_t>(frames)*2);std::vector<float> narrow(static_cast<std::size_t>(frames)*2);
            float* out[]={narrow.data(),narrow.data()+frames};double* out64[]={result.data(),result.data()+frames};
            AudioIo io;io.numOut=2;io.frames=frames;if(width==Precision::Float64)io.out64=out64;else io.out=out;
            {audio::CallbackScope callback;f.session.process(io);}
            if(width==Precision::Float32)std::copy(narrow.begin(),narrow.end(),result.begin());
            return result;
        };
        const auto original=render(1600);const auto copy=clip_edit::copyTime(*f.store,24024,72072,48000);
        check(copy.ok && copy.nanos==8333334,"copy physical duration at source tempo");
        const auto paste=clip_edit::preparePasteTime(*f.store,copy,144144,48000);
        const auto committed=clip_edit::commitPrepared(*f.store,paste);
        const bool refreshed=committed.ok && f.session.refresh(*f.store);
        if(!paste.ok)std::printf("Time clipboard prepare: %s\n",paste.error.c_str());
        if(!committed.ok)std::printf("Time clipboard commit: %s\n",committed.error.c_str());
        if(committed.ok && !refreshed)std::printf("Time clipboard refresh: %s\n",f.session.error().c_str());
        check(paste.ok && committed.ok && refreshed,"paste source tempo, faded material and global context as one step");
        const auto after=render(2000);bool exact=true;
        for(std::size_t channel=0;channel<2;++channel)for(std::size_t position=0;position<2000;++position) {
            const auto source=position<800?position:position<1200?position-800+100:position-400;
            exact=exact && after[channel*2000+position]==original[channel*1600+source];
        }
        check(exact,"heard Paste Time uses 400 copied frames rather than 100 target-tempo frames, with exact faded/resampled/looped PCM");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store) && render(1600)==original,"Time paste undo restores original heard bytes");
        check(History(*f.store).redo().ok && f.session.refresh(*f.store) && render(2000)==after,"Time paste redo restores captured source clocks and map context");
    }
}

void sourceMarkers() {
    auto set = [](Store& store, const char* name, Payload payload) {
        OpRequest op; op.opType=name;op.payload=std::move(payload);
        if (!OpJournal(store).commit(op).ok) throw std::runtime_error("clip property op failed");
    };
    Fixture plain;plain.add(1,0,500,7,1000);
    set(*plain.store,"clip.setStartMarker",{{"id",1},{"ticks",12012}}); // source sample 50
    set(*plain.store,"clip.setEndMarker",{{"id",1},{"ticks",48048}}); // source sample 200
    plain.load(512);const auto out=plain.render(512);
    check(out[0]==plain.media[114] && out[149]==plain.media[412] && out[150]==0 && out[499]==0,
          "clip Start/End ops gate audio at exact source samples without moving placement");
    check(plain.session.setPrecision(Precision::Float64),"source markers switch to native double graph");
    plain.session.transport().locate(0);const auto wide=plain.render(512);
    check(wide[0]==plain.media[114] && wide[149]==plain.media[412] && wide[150]==0,
          "source End also gates a native double graph at the exact sample");
    Fixture loop;loop.add(1,0,500,7,1000);
    set(*loop.store,"clip.setStartMarker",{{"id",1},{"ticks",12012}});
    set(*loop.store,"clip.setEndMarker",{{"id",1},{"ticks",48048}});
    // Earlier projects can still contain a physical loop on unwarped audio.
    loop.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048 WHERE id=1");
    loop.load(512);const auto repeated=loop.render(512);
    check(repeated[150]==loop.media[414] && repeated[250]==loop.media[214] && repeated[500]==0,
          "Loop uses its own source window while the End marker is inactive");
}
void editPinnedSourceMarkers() {
    Fixture f(48000, 2, 4000);
    f.add(1, 600, 1000, 0, 2500);
    auto& db = f.store->db();
    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,240);"
            "UPDATE clips SET content_offset_ticks=24024 WHERE id=1;"
            "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,120120);"
            "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns)"
            " VALUES(1,2083333,10416667)");
    const auto markers = [&] {
        SQLite::Statement q(db, "SELECT content_offset_ticks,end_marker_ticks,"
            " COALESCE(content_offset_ns,-1),COALESCE(source_end_ns,-1) FROM clips"
            " JOIN clip_properties ON clip_properties.clip_id=clips.id"
            " JOIN clip_playback_details ON clip_playback_details.clip_id=clips.id WHERE clips.id=1");
        if (!q.executeStep()) throw std::runtime_error("no clip marker state");
        return std::array{q.getColumn(0).getInt64(), q.getColumn(1).getInt64(),
                          q.getColumn(2).getInt64(), q.getColumn(3).getInt64()};
    };
    OpJournal journal(*f.store);
    History history(*f.store);
    const auto move = [&](const char* type, std::int64_t tick) {
        OpRequest op;
        op.opType = type;
        op.payload = {{"id", 1}, {"ticks", tick}};
        return journal.commit(op).ok;
    };
    const auto original = markers();
    const bool movedStart = move("clip.setStartMarker", 96096);
    const auto start = markers();
    check(movedStart && start == std::array<std::int64_t, 4>{96096,240240,4166667,10416667},
          "a Start edit projects both displayed markers and preserves the audible End pin");
    const bool movedEnd = move("clip.setEndMarker", 192192);
    const auto end = markers();
    check(movedEnd && end == std::array<std::int64_t, 4>{96096,192192,4166667,8333333},
          "an End edit pins its own source time and keeps the physical Start");
    check(history.undo().ok && markers() == start && history.undo().ok && markers() == original,
          "Undo restores both captured source-marker clocks and the earlier display values");
    check(history.redo().ok && markers() == start && history.redo().ok && markers() == end,
          "Redo rebuilds the synchronized markers through the journal");

    db.exec("UPDATE tempo_map SET bpm=120 WHERE pos_ticks=0");
    f.load(1024);
    f.session.transport().locate(600);
    const auto audio = f.render(1024);
    check(audio[0] == f.media[400] && audio[199] == f.media[798] && audio[200] == 0,
          "an edited Start and End stay sample-exact when the placement tempo changes again");
}
void endSourceClocks() {
    Fixture plain(48000, 2, 4000, -1);
    plain.add(1, 600, 800, 0, 1000);
    plain.store->db().exec("INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0);"
        "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,120120);"
        "INSERT INTO clip_playback_details(clip_id,source_end_ns) VALUES(1,10416667);"
        "UPDATE tempo_map SET bpm=240 WHERE pos_ticks=0");
    plain.load(1024);
    plain.session.transport().locate(600);
    const auto pinned = plain.render(1024);
    check(pinned[249] == 0.5f && pinned[499] == 0.5f && pinned[500] == 0.0f,
          "a physical End pin keeps 500 samples when the placement tempo doubles");

    Fixture warped(48000, 2, 4000, -1);
    warped.add(1, 600, 800, 0, 2000);
    auto& db = warped.store->db();
    db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0),(144144,240,0);"
        "UPDATE clips SET time_base=0,pos_ticks=144144,length_ticks=384384,pos_ns=NULL,length_ns=NULL,"
        "content_offset_ticks=72072;"
        "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,144144);"
        "UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch'");
    const std::array<WarpMarker, 2> markers{{{0, 0}, {2000, 480480}}};
    const auto map = audio::writeWarpMap(markers, 2000);
    if (!map) throw std::runtime_error("prepare End clock test Warp map");
    SQLite::Statement setMap(db, "UPDATE audio_clips SET warp_markers=? WHERE clip_id=1");
    setMap.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
    setMap.exec();
    warped.load(1024);
    warped.session.transport().locate(600);
    const auto retimed = warped.render(1024);
    check(std::abs(retimed[0]) > 0.1f && std::abs(retimed[149]) > 0.1f && retimed[150] == 0.0f,
          "Warp End retains the 150-frame tail projected across its source tempo boundary");
}

void absoluteLinearEndSamples() {
    const auto checkEnd = [](std::int64_t lengthNs, std::int64_t startTicks, std::int64_t endTicks,
                            std::optional<std::int64_t> physicalEnd, int offset, int frames,
                            const char* message) {
        Fixture fixture(48000, 2, 4000);
        fixture.add(1, 0, 1000, 0, 2000);
        auto& db = fixture.store->db();
        SQLite::Statement placement(db,
            "UPDATE clips SET pos_ns=108333,length_ns=?,content_offset_ticks=? WHERE id=1");
        placement.bind(1, lengthNs);
        placement.bind(2, startTicks);
        placement.exec();
        SQLite::Statement marker(db, "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,?)");
        marker.bind(1, endTicks);
        marker.exec();
        if (physicalEnd) {
            SQLite::Statement pin(db, "INSERT INTO clip_playback_details(clip_id,source_end_ns) VALUES(1,?)");
            pin.bind(1, *physicalEnd);
            pin.exec();
        }
        fixture.load(1024);
        if (!fixture.session.setPrecision(Precision::Float64)) throw std::runtime_error("wide End fixture");
        const auto heard = fixture.render(1024);
        const auto begin = std::size_t{5};
        const auto count = static_cast<std::size_t>(frames);
        const auto source = static_cast<std::size_t>(offset);
        check(heard[begin - 1] == 0 && heard[begin] == fixture.media[source * 2] &&
                  heard[begin + count - 1] == fixture.media[(source + count - 1) * 2] &&
                  heard[begin + count] == 0,
              message);
    };
    checkEnd(6250000, 0, 48144, std::nullopt, 0, 201,
             "an early linear End marker counts from the two absolute sample positions");
    checkEnd(10360417, 24024, 143495, std::nullopt, 100, 498,
             "a marker mirroring a linear clip's stored End keeps its exact half-sample endpoint");
    checkEnd(6250000, 0, 48144, 4175000, 0, 200,
             "a physical source End keeps its source sample count at a fractional placement");
}

void arrangementRamMode() {
    Fixture f;
    f.add(1,0,90000,7,90000);
    // Exercise the staged table without changing the default project format.
    auto& db=f.store->db();
    test::applyClipRamSchema(*f.store);
    db.exec("INSERT INTO clip_ram(clip_id) VALUES(1)");
    const auto copies=[&] { return db.execAndGet("SELECT count(*) FROM clip_ram").getInt(); };
    const auto duplicate=clip_edit::prepareDuplicate(*f.store,1,2,1,{1,ns(96000)},48000);
    check(duplicate.ok && clip_edit::commitPrepared(*f.store,duplicate).ok && copies()==2,
          "SC-219: Duplicate keeps the RAM row on both clips");
    OpRequest erase;
    erase.opType="clip.delete";
    erase.payload={{"id",2}};
    check(OpJournal(*f.store).commit(erase).ok && copies()==1 && History(*f.store).undo().ok && copies()==2,
          "SC-219: Delete and Undo move the RAM row with its clip");
    check(History(*f.store).undo().ok && copies()==1,"SC-219: undo the duplicate independently");
    f.load(4096);
    (void)f.render(4096);
    f.session.clips()->stallForTest(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    f.session.transport().locate(70003);
    const auto before=f.session.clips()->underrunSamples();
    const auto pcm=f.render(4096,false);
    f.session.clips()->stallForTest(false);
    check(pcm.front()==f.media[140020] && pcm[4095]==f.media[148210] &&
          f.session.clips()->underrunSamples()==before,
          "SC-219: Arrangement RAM mode plays a distant source window with the disk worker stalled");
}

void seeksAndStalls() {
    Fixture f;f.add(1,0,90000,0,90000);f.load(4096);(void)f.render(4096);
    f.session.transport().locate(70003);
    const bool refilled=f.session.clips()->prime(std::chrono::seconds(2));
    check(refilled,"locate requests a refill before rendering");
    if(!refilled)return;
    auto o=f.render(4096);
    check(o[0]==f.media[140006] && o[4095]==f.media[148196],"locate refills distant uncached page");
    f.session.transport().loop(17003,72003);f.session.transport().locate(71900);o=f.render(4096);
    check(o[102]==f.media[144004] && o[103]==f.media[34006] && f.session.transport().position()==20996,"transport loop wraps sample-exactly mid block");
    f.session.transport().play(false);const auto pos=f.session.transport().position();o=f.render(64);
    check(std::all_of(o.begin(),o.end(),[](float x){return x==0;}) && f.session.transport().position()==pos,"stopped transport is silent and stationary");
    f.session.clips()->stallForTest(true);std::this_thread::sleep_for(std::chrono::milliseconds(20));
    f.session.transport().loop(0,0,false);f.session.transport().locate(55000);f.session.transport().play();
    BlockWork work;
    const auto before=f.session.clips()->underrunSamples();const auto start=std::chrono::steady_clock::now();o=f.render(64,false);
    const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    check(std::all_of(o.begin(),o.end(),[](float x){return x==0;}) && f.session.clips()->underrunSamples()==before+64,"stalled stream emits silence and counts missing samples");
    check(work.disk, "SC-676: the stalled stream marks this physical block as short of disk data");
    check(ms<50,"underrun callback never waits for worker");
    f.session.clips()->stallForTest(false);o=f.render(64);
    check(o[0]==f.media[110128],"stream resumes after stall at current playhead");
}
void conversion() {
    for(const auto rate:{44100u,96000u}) {
        Fixture f(rate,1,rate*2,997);f.add(1,0,96000,0,rate*2);f.load(4096);
        double squared=0,peak=0;std::size_t count=0;
        for(int at=0;at<90000;at+=4096) {
            auto o=f.render(4096);
            for(int i=0;i<4096;++i) {
                if(at+i<512)continue;
                const double want=0.5*std::sin(2*std::numbers::pi*997*(at+i)/48000);
                const double error=static_cast<double>(o[static_cast<std::size_t>(i)])-want;
                squared+=error*error;peak=std::max(peak,std::abs(error));++count;
            }
        }
        const double rms=std::sqrt(squared/static_cast<double>(count));
        std::printf("SRC %u->48000 997Hz RMS %.9g peak %.9g SNR %.3f dB\n",rate,rms,peak,20*std::log10((0.5/std::sqrt(2.0))/rms));
        check(rms<1e-5 && peak<1e-4,"sine conversion accurate including page seams");
        f.session.transport().locate(37001);const auto o=f.render(64);
        check(std::abs(o[0]-0.5*std::sin(2*std::numbers::pi*997*37001/48000))<1e-4,"resampler seek preserves absolute phase");
    }
    Fixture alias(96000,1,192000,30000);alias.add(1,0,96000,0,192000);alias.load(4096);alias.session.transport().locate(10000);auto o=alias.render(4096);
    double energy=0;for(int i=0;i<4096;++i)energy+=static_cast<double>(o[static_cast<std::size_t>(i)])*o[static_cast<std::size_t>(i)];
    const double rms=std::sqrt(energy/4096);std::printf("SRC 96000->48000 30kHz rejection %.3f dB\n",20*std::log10((0.5/std::sqrt(2.0))/rms));
    check(rms<1e-5,"downsampling rejects above-Nyquist sine");
}

void stereoConversionMatchesSinc() {
    constexpr std::uint32_t frames = 62000;
    Fixture stereo(44100, 2, frames);
    Fixture left(44100, 1, frames);
    Fixture right(44100, 1, frames, 19999);
    std::uint32_t random = 1234;
    for (std::size_t i = 0; i < frames; ++i) {
        random = random * 1664525u + 1013904223u;
        left.media[i] = static_cast<float>(random >> 16) / 65536.0f - 0.5f;
        stereo.media[2 * i] = left.media[i];
        stereo.media[2 * i + 1] = right.media[i];
    }
    for (auto* f : {&stereo, &left, &right}) {
        const auto channels = static_cast<std::uint16_t>(f == &stereo ? 2 : 1);
        audio::WavWriter wav(f->dir.path() / "audio.wav", 44100, channels, audio::WavFormat::Float32);
        wav.write(f->media.data(), frames);
        wav.close();
        f->add(1, 0, 65000, 17, 60000);
        f->load(1024);
    }
    float peak = 0;
    for (const int start : {0, 8191, 37123, 64900}) {
        for (auto* f : {&stereo, &left, &right}) f->session.transport().locate(start);
        const auto combined = stereo.render(1024);
        const auto monoLeft = left.render(1024);
        const auto monoRight = right.render(1024);
        for (std::size_t i = 0; i < 1024; ++i)
            peak = std::max({peak, std::abs(combined[i] - monoLeft[i]), std::abs(combined[1024 + i] - monoRight[i])});
    }
    std::printf("SRC 44100->48000 stereo vs mono sinc-best peak %.9g\n", static_cast<double>(peak));
    check(peak < 5e-7f, "stereo conversion matches sinc-best at the start, seams, seeks, and tail");
}

void coprimeTransposedResampling() {
    const auto nsAt = [](std::int64_t frames, double rate) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(frames) * 1e9 / rate));
    };
    const auto addTransposed = [&](Fixture& f, std::int64_t lengthFrames, double outputRate,
                                   std::uint32_t sourceFrames, double semitones) {
        SQLite::Statement clip(f.store->db(),
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,?)");
        clip.bind(1, nsAt(lengthFrames, outputRate));
        clip.exec();
        SQLite::Statement audio(f.store->db(),
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,transpose_semis) "
            "VALUES(1,1,0,?,0,?)");
        audio.bind(1, static_cast<std::int64_t>(sourceFrames));
        audio.bind(2, semitones);
        audio.exec();
    };

    struct Case {
        std::uint32_t source, output, frames;
        int semitones;
        std::int64_t length, seek;
        int block;
        double hz, rmsLimit, peakLimit;
        bool reject = false;
    };
    constexpr Case cases[]{
        // Coprime periods. Cross a page boundary, then seek into a different page.
        {192000, 192000, 384000, 1, 345600, 32700, 4096, 997., 1e-4, 5e-4},
        {192000, 192000, 384000, 1, 345600, 100000, 4096, 997., 1e-4, 5e-4},
        {384000, 384000, 384000, 43, 30000, 4096, 4096, 440., 1e-2, 2e-2},
        {768000, 44100, 768000, 47, 2800, 512, 512, 50., 2e-2, 5e-2},
        // Small periods with large input spans, both direct and cascaded conversion.
        {768000, 48000, 768000, 48, 2800, 512, 512, 50., 2e-2, 5e-2},
        {768000, 44100, 768000, 48, 2500, 512, 512, 50., 2e-2, 5e-2},
        // A short filter must not turn an above-Nyquist tone into an audible alias.
        {768000, 48000, 768000, 48, 2800, 512, 512, 1200., 1e-4, 5e-4},
        {768000, 48000, 768000, 48, 2800, 512, 512, 2100., 1e-5, 1e-4, true},
        {768000, 48000, 768000, 0, 48000, 8150, 512, 30000., 1e-5, 1e-4, true},
        {384000, 48000, 384000, 0, 48000, 8150, 512, 19999., 1e-4, 5e-4},
    };
    for (const auto& c : cases) {
        Fixture f(c.source, 1, c.frames, c.hz);
        addTransposed(f, c.length, c.output, c.frames, c.semitones);
        f.load(c.block, c.output);
        const double pitched = audio::pitchedSampleRate(c.source, c.semitones);
        f.session.transport().locate(c.seek);
        const auto out = f.render(c.block);
        double squared = 0., peak = 0.;
        for (int i = 0; i < c.block; ++i) {
            const double t = static_cast<double>(c.seek + i) * pitched / (static_cast<double>(c.output) * c.source);
            const double want = c.reject ? 0. : 0.5 * std::sin(2. * std::numbers::pi * c.hz * t);
            const double err = static_cast<double>(out[static_cast<std::size_t>(i)]) - want;
            squared += err * err;
            peak = std::max(peak, std::abs(err));
        }
        const double rms = std::sqrt(squared / c.block);
        const auto* playback = f.session.clips();
        const auto frames = playback->peakResampleFramesForTest();
        std::printf("SC-1240 %u %+d -> %u %.0f Hz input %llu rms %.8g peak %.8g\n",
                    c.source, c.semitones, c.output, c.hz, static_cast<unsigned long long>(frames), rms, peak);
        check(rms < c.rmsLimit && peak < c.peakLimit, c.reject ? "reject above-Nyquist tone" : "keep sine phase and level");
        check(playback->underrunSamples() == 0 && playback->readErrors() == 0, "transposed page arrives intact");
        check(frames > 0 && frames <= 65536, "SC-1240: resampler input stays within 65536 frames");
    }
}

// Run explicitly in a Release build. A shared CI runner cannot guarantee the
// callback cadence of a device, so keep wall-clock deadlines out of the suite.
void realtimeConversion() {
    constexpr int tracks = 32, block = 256, callbacks = 480;
    for (const auto sourceRate : {48000u, 44100u}) {
        Fixture f(sourceRate, 2, 4 * sourceRate, 997);
        auto& db = f.store->db();
        SQLite::Statement track(db, "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(?,'audio','Audio',?)");
        SQLite::Statement media(db, "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(?,?,?,'wav')");
        SQLite::Statement assign(db, "UPDATE clips SET track_id=? WHERE id=?");
        SQLite::Statement source(db, "UPDATE audio_clips SET media_id=? WHERE clip_id=?");
        for (int i = 0; i < tracks; ++i) {
            const int clipId = i + 1;
            const int trackId = i + 100;
            const auto path = "track-" + std::to_string(clipId) + ".wav";
            fs::copy_file(f.dir.path() / "audio.wav", f.dir.path() / path);
            track.bind(1, trackId); track.bind(2, trackId); track.exec(); track.reset();
            media.bind(1, trackId); media.bind(2, "test-" + std::to_string(clipId));
            media.bind(3, path); media.exec(); media.reset();
            f.add(clipId, 0, 4 * 48000, 0, 4 * sourceRate);
            assign.bind(1, trackId); assign.bind(2, clipId); assign.exec(); assign.reset();
            source.bind(1, trackId); source.bind(2, clipId); source.exec(); source.reset();
        }
        f.load(block);
        const auto primeStart = std::chrono::steady_clock::now();
        if (!f.session.clips()->prime(std::chrono::seconds(5))) throw std::runtime_error("could not prime 32-track project");
        const double primeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - primeStart).count();
        std::array<float, block * 2> pcm{};
        float* out[] = {pcm.data(), pcm.data() + block};
        const auto process = [&] {
            const audio::CallbackScope callback;
            f.session.process({out, nullptr, 2, 0, block, 0});
        };
        // A running device reads ahead at the stopped playhead. Start at a
        // different, cold position and give it 250 ms before pressing Play.
        f.session.transport().play(false);
        f.session.transport().locate(48000);
        const auto stopped = std::chrono::steady_clock::now();
        for (int i = 0; i < 47; ++i) {
            std::this_thread::sleep_until(stopped + std::chrono::duration<double>(static_cast<double>(i * block) / 48000));
            process();
        }
        std::this_thread::sleep_until(stopped + std::chrono::milliseconds(250));
        f.session.transport().play();
        int gaps = 0, firstSecondGaps = 0;
        bool heardAudio = false;
        auto underruns = f.session.clips()->underrunSamples();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < callbacks; ++i) {
            std::this_thread::sleep_until(start + std::chrono::duration<double>(static_cast<double>(i * block) / 48000));
            process();
            heardAudio = heardAudio || std::abs(pcm[block - 1]) > 0.01f;
            const auto next = f.session.clips()->underrunSamples();
            if (next != underruns) {
                ++gaps;
                if (i * block < 48000) ++firstSecondGaps;
            }
            underruns = next;
        }
        std::printf("SC-407 %u->48000, %d tracks: initial prime %.1f ms, %d/%d callbacks with gaps (%d in first second), %u missing clip frames\n",
                    sourceRate, tracks, primeMs, gaps, callbacks, firstSecondGaps, underruns);
        check(heardAudio && f.session.transport().position() == 48000 + callbacks * block,
              "the benchmark drives the playing graph at the requested device cadence");
        check(gaps == 0 && f.session.clips()->readErrors() == 0, "32 tracks sustain the device callback rate without gaps");
    }
}
void refreshAndVariableBlocks() {
    Fixture f;f.add(1,31,70000,0,70000);f.load(4096);
    bool exact=true;int at=0;
    for(int round=0;round<5;++round)for(const int n:{64,137,1024,4096}) {
        const auto out=f.render(n);
        for(int i=0;i<n;++i) {
            const float want=at+i>=31?f.media[static_cast<std::size_t>(at+i-31)*2]:0;
            exact=exact && out[static_cast<std::size_t>(i)]==want;
        }
        at+=n;
    }
    check(exact,"variable callback sizes preserve exact positions");
    f.store->db().exec("UPDATE clips SET gain_db=-6.020599913279624");
    check(f.session.refresh(*f.store),"refresh publishes new clip sources");
    auto out=f.render(64);
    check(std::abs(out[0]-f.media[static_cast<std::size_t>(at-31)*2]*0.5f)<1e-6f,"refreshed clip gain reaches published graph");
    f.session.tick(1000); // reclaim old graph and its worker on this thread
    f.session.prepare(48000,128);out=f.render(128);
    check(std::abs(out[0]-f.media[static_cast<std::size_t>(at+64-31)*2]*0.5f)<1e-6f,"block reprepare preserves playhead and clip source");
    // Producer (message thread) publishes while driver consumes. Do not touch
    // Transport or prime from this thread while that driver is running.
    std::atomic<bool> stop{false};
    std::thread driver([&]{
        std::array<float,256> samples{};float* ptrs[]={samples.data(),samples.data()+128};
        while(!stop.load()) f.session.process({ptrs,nullptr,2,0,128,0});
    });
    bool refreshed=true;
    for(int i=0;i<4;++i){refreshed=f.session.refresh(*f.store)&&refreshed;f.session.tick(2000+i);}
    stop.store(true);driver.join();f.session.tick(3000);
    check(refreshed,"concurrent publication and graph reclamation keep sources alive");
}
void anchoredTrimPlayback() {
    for(const auto width:{Precision::Float32,Precision::Float64})for(const bool loop:{false,true}) {
        Fixture f(44100,2,44100);f.add(1,100,1000,11,20000);
        f.store->db().exec("UPDATE clips SET content_offset_ticks=12012");
        if(loop)f.store->db().exec("UPDATE clips SET loop_enabled=1,loop_start_ticks=24024,loop_len_ticks=48048");
        SessionSpec spec{2,48000,2048};spec.precision=width;f.session.graph().setFadeFrames(0);
        check(f.session.load(*f.store,{},spec),"load native-width audio before an anchored trim");
        auto render=[&] {
            f.session.transport().locate(0);f.session.transport().play();
            if(!f.session.clips()->prime())throw std::runtime_error("trim prime timeout");
            std::vector<double> result(4096);std::array<float,4096> narrow{};
            float* out[]={narrow.data(),narrow.data()+2048};double* wide[]={result.data(),result.data()+2048};
            AudioIo io;io.frames=2048;io.numOut=2;
            if(width==Precision::Float64)io.out64=wide;else io.out=out;
            f.session.process(io);
            if(width==Precision::Float32)std::copy(narrow.begin(),narrow.end(),result.begin());
            return result;
        };
        const auto original=render();
        const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
        const auto trim=edit_plan::prepareTrim(*f.store,
            edit_plan::materialScope(tracks,edit_plan::PlacementClock::Nanoseconds,{0,ns(3000)}),{1,{1,ns(300)}},options);
        check(trim.ok && clip_edit::commitPrepared(*f.store,trim).ok && f.session.refresh(*f.store),
              "trim resampled audio through the captured planner and refresh at either precision");
        const auto actual=render();bool exact=actual.size()==4096 && original.size()==4096;
        if(exact)for(std::size_t channel=0;channel<2;++channel)for(std::size_t frame=0;frame<2048;++frame)
            exact=exact && actual[channel*2048+frame]==(frame<300?0:original[channel*2048+frame]);
        check(f.session.problems().empty() && exact,"anchored trim preserves resampled PCM and loop phase sample for sample");
        check(History(*f.store).undo().ok && f.session.refresh(*f.store) && render()==original,
              "audio trim undo restores the complete original native-width render");
    }
}
void trimAcrossTempoWithSourceEnd() {
    for(const auto width:{Precision::Float32,Precision::Float64}) {
        Fixture f;f.add(1,0,2000,0,10000);
        f.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(96096,240);"
            "UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=48048,length_ticks=192192;"
            "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,96096)");
        SessionSpec spec{2,48000,1024};spec.precision=width;f.session.graph().setFadeFrames(0);
        check(f.session.load(*f.store,{},spec),"load audio with an explicit End across a tempo junction");
        auto render=[&] {
            f.session.transport().locate(0);f.session.transport().play();
            if(!f.session.clips()->prime())throw std::runtime_error("tempo trim prime timeout");
            std::vector<double> result(2048);std::array<float,2048> narrow{};
            float* out[]={narrow.data(),narrow.data()+1024};double* wide[]={result.data(),result.data()+1024};
            AudioIo io;io.frames=1024;io.numOut=2;if(width==Precision::Float64)io.out64=wide;else io.out=out;
            f.session.process(io);if(width==Precision::Float32)std::copy(narrow.begin(),narrow.end(),result.begin());return result;
        };
        const auto original=render();const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
        const auto trim=edit_plan::prepareTrim(*f.store,
            edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,240240}),{1,{0,96096}},options);
        check(trim.ok && clip_edit::commitPrepared(*f.store,trim).ok && f.session.refresh(*f.store),
              "trim into a faster tempo freezes the original source End");
        const auto actual=render();bool exact=actual.size()==2048 && original.size()==2048;
        if(exact)for(std::size_t channel=0;channel<2;++channel)for(std::size_t frame=0;frame<1024;++frame)
            exact=exact && actual[channel*1024+frame]==(frame<400?0:original[channel*1024+frame]);
        check(f.session.problems().empty() && exact && original.size()==2048 && original[499]!=0 && original[500]==0,
              "anchored trim retains source End audio across tempo instead of applying a second tick clamp");
    }
}
void signedPhysicalAudioOffset() {
    Fixture f(48000,2,100000,-1);f.add(1,0,2000,0,10000);
    f.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(96096,240);"
        "UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=144144,length_ticks=96096,content_offset_ticks=24024;"
        "INSERT INTO clip_playback_details(clip_id,content_offset_ns) VALUES(1,2083333)");
    const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
    const auto trim=edit_plan::prepareTrim(*f.store,
        edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,288288}),{1,{0,96096}},options);
    check(trim.ok && clip_edit::commitPrepared(*f.store,trim).ok &&
              f.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=1").getInt64()==-24024 &&
              f.store->db().execAndGet("SELECT content_offset_ns FROM clip_playback_details WHERE clip_id=1").getInt64()==0,
          "source-zero extension after a tempo relocation preserves physical zero with a signed tick projection");
    f.load(1024);const auto rendered=f.render(1024);
    check(f.session.problems().empty() && rendered.size()==2048 && rendered[399]==0 &&
              rendered[400]==0.5f && rendered[699]==0.5f && rendered[700]==0,
          "unwarped reader accepts the authoritative nonnegative source pin despite a negative derived tick offset");
}
void pinnedMarkerOrderWitness() {
    Fixture f(48000,2,100000,-1);f.add(1,0,2000,0,10000);
    f.store->db().exec("DELETE FROM tempo_map;INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(48048,240);"
        "UPDATE clips SET time_base=0,pos_ns=NULL,length_ns=NULL,pos_ticks=96096,length_ticks=96096,content_offset_ticks=24024;"
        "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns) VALUES(1,2083333,4166667);"
        "INSERT INTO clip_properties(clip_id,end_marker_ticks) VALUES(1,48048)");
    const std::array<std::int64_t,1> tracks{1};edit_plan::Options options;options.policy.automationFollowsClips=false;
    const auto trim=edit_plan::prepareTrim(*f.store,
        edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,288288}),{1,{0,132132}},options);
    check(trim.ok && clip_edit::commitPrepared(*f.store,trim).ok &&
              f.store->db().execAndGet("SELECT content_offset_ticks FROM clips WHERE id=1").getInt64()==60060,
          "pinned End witness trims into a valid physical span with display Start beyond display End");
    f.load(1024);const auto rendered=f.render(1024);
    check(f.session.problems().empty() && rendered.size()==2048 && rendered[374]==0 &&
              rendered[375]==0.5f && rendered[399]==0.5f && rendered[400]==0,
          "pinned source clocks, rather than stale tick ordering, admit the retained PCM tail");
}
void fractionalEndpoint() {
    Fixture f;f.add(1,0,1000,0,1000);
    f.store->db().exec("UPDATE clips SET pos_ns=10000,length_ns=10000");
    f.load(64);const auto out=f.render(64);
    check(out[0]==f.media[0] && out[1]==0,"absolute clip endpoints round once");
    // Both rows have the same exact 35ms endpoint. Converting the two
    // operands separately puts the second just below the half-sample tie.
    for (const auto begin : {0, 5}) {
        Fixture anchored(44100, 2, 44100, -1);
        anchored.add(1, 0, 1000, 0, 44100);
        SQLite::Statement placement(anchored.store->db(),
            "UPDATE clips SET pos_ns=?,length_ns=?");
        placement.bind(1, begin);
        placement.bind(2, 35000000 - begin);
        placement.exec();
        anchored.load(2048, 44100);
        const auto rendered = anchored.render(2048);
        check(rendered.size() == 4096 && rendered[1542] == 0.5f &&
                  rendered[1543] == 0.5f && rendered[1544] == 0,
              "linear audio retains its exact native end when its left edge changes");
    }
}
void relativeProject() {
    Fixture f;f.add(1,0,1000,0,1000);f.store.reset();
    const auto previous=std::filesystem::current_path();
    std::filesystem::current_path(f.dir.path());
    StoreError error{};f.store=Store::open("session.adi",error);
    std::filesystem::current_path(previous);
    if(!f.store)throw std::runtime_error("reopen relative project");
    f.load(64);const auto out=f.render(64);
    check(out[0]==f.media[0],"media stays relative to opened project after working directory changes");
}
void readAhead() {
    Fixture f;f.add(1,12000,4000,0,4000);f.load(64);
    if(!f.session.clips()->prime())throw std::runtime_error("ahead prime");
    f.session.clips()->stallForTest(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    f.session.transport().locate(12000);
    const auto out=f.render(64,false);
    check(out[0]==f.media[0],"fixed horizon prefetches future clip at 64 samples");
}
void segmentsAndCrop() {
    Fixture f;f.add(1,63,12000,9,20000);f.load(4096);
    if(!f.session.clips()->prime())throw std::runtime_error("segment prime");
    auto sources=f.session.clips()->sourcesFor(1);
    std::array<float,8192> output{};float* ptrs[]={output.data(),output.data()+4096};
    for(int offset=0;offset<4096;offset+=128) {
        NodeIo io;io.out=ptrs;io.channels=2;io.frames=128;io.blockOffset=offset;io.sampleRate=48000;
        audio::CallbackScope callback;sources.at(0)->process(io);
    }
    bool exact=true;
    for(int i=0;i<4096;++i)exact=exact && output[static_cast<std::size_t>(i)]==(i>=63?f.media[static_cast<std::size_t>(i-63+9)*2]:0);
    check(exact,"sub-block offsets address the original block buffers and clock");

    Fixture looped;
    looped.add(1,12,5,100,5);
    looped.add(2,24,4,200,4);
    looped.add(3,38,4,300,4);
    looped.add(4,60,10,400,10);
    looped.load(96);
    looped.session.transport().loop(10,40);
    looped.session.transport().locate(30);
    if(!looped.session.clips()->prime())throw std::runtime_error("looped segment prime");
    auto loopSources=looped.session.clips()->sourcesFor(1);
    std::array<float,192> loopPcm{};
    float* loopOut[]{loopPcm.data(),loopPcm.data()+96};
    constexpr std::array slices{std::pair{0,8},std::pair{8,64},std::pair{72,24}};
    for(const auto& [offset,frames]:slices) {
        NodeIo io;io.out=loopOut;io.channels=2;io.frames=frames;io.blockOffset=offset;io.sampleRate=48000;
        audio::CallbackScope callback;loopSources.at(0)->process(io);
    }
    bool exactLoop=true;
    for(int frame=0;frame<96;++frame) {
        const auto time=frame<10?30+frame:10+(frame-10)%30;
        int sourceFrame=-1;
        if(time>=12 && time<17)sourceFrame=100+time-12;
        if(time>=24 && time<28)sourceFrame=200+time-24;
        if(time>=38)sourceFrame=300+time-38;
        for(std::size_t channel=0;channel<2;++channel) {
            const auto wanted=sourceFrame<0?0.0f:looped.media[static_cast<std::size_t>(sourceFrame)*2+channel];
            exactLoop=exactLoop && loopPcm[channel*96+static_cast<std::size_t>(frame)]==wanted;
        }
    }
    check(exactLoop,"nonzero-offset slices include clips before, after and across repeated loop wraps");

    Fixture crop(44100,1,88200,997);crop.add(1,0,48000,123,44100);crop.load(4096);crop.session.transport().locate(8100);
    const auto out=crop.render(4096);double peak=0;
    for(int i=0;i<4096;++i)peak=std::max(peak,std::abs(static_cast<double>(out[static_cast<std::size_t>(i)])-0.5*std::sin(2*std::numbers::pi*997*(123.0/44100+(8100.0+i)/48000))));
    check(peak<1e-4,"converted cropped window keeps phase across page boundary");
    Transport t;t.loop(10,110);t.locate(100);t.play();
    check(t.sampleAt(250)==50,"multiple loop wraps inside one callback");
    check(t.sampleAt(std::numeric_limits<std::int64_t>::max())>=10 && t.sampleAt(std::numeric_limits<std::int64_t>::max())<110,"large transport offsets avoid signed overflow");
    // At or past the brace's End playback runs on and never loops, as Live's does: the largest
    // offset then stops at the largest sample instead of folding back into the brace.
    t.locate(std::numeric_limits<std::int64_t>::max());
    check(!t.looping() && t.sampleAt(std::numeric_limits<std::int64_t>::max())==std::numeric_limits<std::int64_t>::max(),
          "a transport past the loop runs on, and its large offsets avoid signed overflow");
}
// Tests set ADI_HOME, so a decoded clip's cache is a temporary folder and not
// the user's (ADR-0149). The one place this suite writes an environment variable.
void setHome(const fs::path& p) {
#if defined(_WIN32)
    _wputenv_s(L"ADI_HOME", p.wstring().c_str());
#else
    setenv("ADI_HOME", p.string().c_str(), 1);
#endif
}
void externalSourceSnapshots() {
    Fixture f;f.add(1,0,12000);f.add(2,0,12000);
    f.store->db().exec("UPDATE clips SET muted=1 WHERE id=2");
    f.load(64);
    const auto sources=f.session.clips()->externalSources();
    check(sources.size()==1 && sources[0].clipId==1 && sources[0].mediaId==1 &&
          sources[0].storedBlake3=="test" && fs::equivalent(sources[0].path,f.dir.path()/"audio.wav"),
          "off-callback source snapshot names only opened production clip inputs");
    f.store->db().exec("UPDATE media_files SET rel_path='not-the-open-file.wav' WHERE id=1");
    const auto unchanged=f.session.clips()->externalSources();
    check(unchanged.size()==1 && unchanged[0].path==sources[0].path,
          "source snapshot belongs to the loaded generation, not mutable Store rows");
    bool refused=false;
    {audio::CallbackScope callback;refused=f.session.clips()->externalSources().empty();}
    check(refused,"source descriptor copy refuses callback use without allocation or I/O");
}

#if defined(__linux__)
struct ResidentMemory {
    double currentMiB = 0, peakMiB = 0;
};
ResidentMemory residentMemory() {
    constexpr double bytesPerMiB = 1024.0 * 1024.0;
    std::ifstream stat("/proc/self/statm");
    std::uint64_t totalPages = 0, residentPages = 0;
    const auto pageSize = sysconf(_SC_PAGESIZE);
    struct rusage usage{};
    if (!(stat >> totalPages >> residentPages) || pageSize <= 0 || getrusage(RUSAGE_SELF, &usage) != 0)
        throw std::runtime_error("read clip benchmark resident memory");
    return {static_cast<double>(residentPages) * static_cast<double>(pageSize) / bytesPerMiB,
            static_cast<double>(usage.ru_maxrss) / 1024.0};
}
#endif

void largeClipMemory() {
    constexpr int clipCount = 1200, sampleRate = 48000, block = 64;
    constexpr int clipFrames = 2 * 8192 + 128, pageBoundaryOffset = 8192 - block / 2;
    const auto sourceStart = [](int index) { return (index % 23) * 37; };
    const auto placement = [](int index) { return std::int64_t{index} * sampleRate; };
    Fixture f(sampleRate, 2, clipFrames + 1024);
    {
        SQLite::Transaction addClips(f.store->db());
        for (int index = 0; index < clipCount; ++index)
            f.add(index + 1, placement(index), clipFrames, sourceStart(index), clipFrames);
        addClips.commit();
    }
#if defined(__linux__)
    const auto beforeOpen = residentMemory();
#endif
    const auto beforeAllocations = callbackAllocations.load();
    const auto beforeFileIo = audio::callbackFileIo.load();
    f.load(block, sampleRate);
    auto *clips = f.session.clips();
    check(clips && clips->externalSources().size() == clipCount, "the open generation admits every unmuted WAV clip");
    if (!clips) return;
#if defined(__linux__)
    const auto opened = residentMemory();
#endif
    const auto visit = [&](int index) {
        f.session.transport().locate(placement(index) + pageBoundaryOffset);
        const auto output = f.render(block, true, std::chrono::seconds(3));
        const auto first = static_cast<std::size_t>(sourceStart(index) + pageBoundaryOffset);
        for (std::size_t frame = 0; frame < block; ++frame) {
            if (output[frame] != f.media[(first + frame) * 2] || output[block + frame] != f.media[(first + frame) * 2 + 1])
                return false;
        }
        return true;
    };
    check(visit(0), "the first primed callback matches stereo PCM across a page boundary");
#if defined(__linux__)
    const auto started = residentMemory();
#endif
    // Consecutive placements are a second apart, beyond the worker's lookahead.
    bool allExact = true;
    for (int index = 1; index < clipCount; ++index) allExact = visit(index) && allExact;
    check(allExact && clips->underrunSamples() == 0 && clips->readErrors() == 0,
          "all 1,200 cold seeks reproduce exact PCM without underruns or source failures");
#if defined(__linux__)
    const auto visited = residentMemory();
#endif
    f.session.transport().locate(placement(clipCount + 1));
    const auto silence = f.render(block, true, std::chrono::seconds(3));
    check(std::all_of(silence.begin(), silence.end(), [](float sample) { return sample == 0; }),
          "moving outside the placements plays silence");
#if defined(__linux__)
    const auto movedAway = residentMemory();
#endif
    check(visit(0), "revisiting the first clip after the sweep reproduces exact stereo PCM");
    check(callbackAllocations.load() == beforeAllocations && audio::callbackFileIo.load() == beforeFileIo,
          "the large song's callbacks do not allocate or perform file I/O");
#if defined(__linux__)
    const auto finish = residentMemory();
    std::printf("SC-418 %d stereo clips, RSS / peak MiB: before %.1f / %.1f, open %.1f / %.1f, playback %.1f / %.1f, "
                "after all cold seeks %.1f / %.1f, outside clips %.1f / %.1f, revisit %.1f / %.1f\n",
                clipCount, beforeOpen.currentMiB, beforeOpen.peakMiB, opened.currentMiB, opened.peakMiB,
                started.currentMiB, started.peakMiB, visited.currentMiB, visited.peakMiB,
                movedAway.currentMiB, movedAway.peakMiB, finish.currentMiB, finish.peakMiB);
    check(opened.currentMiB - beforeOpen.currentMiB < 120.0, "opening the large song keeps resident growth below 120 MiB");
    check(finish.peakMiB - beforeOpen.currentMiB < 160.0, "visiting all clips keeps peak resident growth below 160 MiB");
#endif
}

// Reproduce the descriptor budget of the Windows CRT on hosts that normally
// run the suite with a higher limit. Leave any lower host limit in effect.
struct ClipFileLimit {
#if defined(_WIN32)
    int previous = _getmaxstdio();
    ClipFileLimit() {
        if (_setmaxstdio(std::min(previous, 512)) < 0)
            throw std::runtime_error("could not set the clip test file limit");
    }
    ~ClipFileLimit() { (void)_setmaxstdio(previous); }
#else
    struct rlimit previous{};
    ClipFileLimit() {
        if (getrlimit(RLIMIT_NOFILE, &previous) != 0)
            throw std::runtime_error("could not get the clip test file limit");
        auto limit = previous;
        limit.rlim_cur = std::min(limit.rlim_cur, rlim_t{512});
        if (setrlimit(RLIMIT_NOFILE, &limit) != 0)
            throw std::runtime_error("could not set the clip test file limit");
    }
    ~ClipFileLimit() { (void)setrlimit(RLIMIT_NOFILE, &previous); }
#endif
};
void sharedWavReaders() {
    constexpr int clipCount = 600;
    constexpr int frames = 64;
    constexpr int sampleRate = 48000;
    Fixture f(sampleRate, 1, clipCount * frames);
    const auto sourceStart = [](int i, int edit) {
        return ((i * 37 + edit) % clipCount) * frames;
    };
    for (int i = 0; i < clipCount; ++i)
        f.add(i + 1, i * frames, frames, sourceStart(i, 0), frames);

    const ClipFileLimit limit;
    f.load(frames);
    const auto keepFirstGeneration = f.session.clips()->readiness();
    for (int edit = 0; edit < 2; ++edit) {
        if (edit != 0) {
            f.store->db().exec("UPDATE audio_clips SET src_start_frames=(src_start_frames + 64) % 38400");
            if (!f.session.refresh(*f.store)) throw std::runtime_error(f.session.error());
            f.session.graph().collect();
        }

        const auto* playback = f.session.clips();
        const auto admitted = playback->externalSources().size();
        bool independentOpen = false;
        try {
            audio::WavReader waveformReader(f.dir.path() / "audio.wav");
            independentOpen = waveformReader.frames() == f.media.size();
        } catch (const std::exception&) {}

        f.session.transport().locate(0);
        int heard = 0;
        for (int i = 0; i < clipCount; ++i) {
            const auto block = f.render(frames);
            const auto expected = f.media.begin() + sourceStart(i, edit);
            if (std::equal(block.begin(), block.begin() + frames, expected) &&
                std::equal(block.begin() + frames, block.end(), expected)) ++heard;
        }
        std::printf("SC-408 generation %d: %zu/%d admitted, %d/%d exact, %zu errors, independent WAV open %s\n",
                    edit + 1, admitted, clipCount, heard, clipCount, playback->problems().size(),
                    independentOpen ? "yes" : "no");
        check(keepFirstGeneration && admitted == clipCount && heard == clipCount &&
              playback->problems().empty() && independentOpen,
              "600 clips share a source under the file limit across an edit with the old generation alive");
    }
}
void truncatedCompressedClip() {
    // SC-391: a cut-short compressed download imported via plain drop must play both
    // immediately (warm cache) and after cache eviction (cold cache).
    Fixture f;
    const auto source = f.dir.path() / "truncated.flac";
    fs::copy_file(fs::path(ADI_DECODE_FIXTURES) / "truncated.flac", source);
    OpRequest mediaOp;
    const auto prepared = media::prepareImport(*f.store, source, 2, 1, mediaOp);
    check(prepared.ok && prepared.audio && prepared.audio->frames > 0,
          "SC-391: plain import captures decoded frames of a truncated FLAC");
    if (!prepared.ok || !prepared.audio)
        return;
    const auto drop = ui::dropAudio(*SnapshotBuilder::fromStore(*f.store), 1, 0, "Cut",
        ui::AudioImport{prepared.mediaId, prepared.audio->sampleRate, prepared.audio->frames, std::move(mediaOp), 0});
    check(drop.refusal.empty() && OpJournal(*f.store).commit(drop.ops).ok,
          "SC-391: drop commits the truncated FLAC clip");
    const auto play = [&](bool evictAfter, const char* message) {
        bool loaded = false, primed = false, noProblems = false, available = false, audible = false;
        {
            Session live;
            live.graph().setFadeFrames(0);
            loaded = live.load(*f.store, {}, {2, 48000.0, 512});
            if (loaded)
                live.transport().play();
            primed = loaded && live.clips()->prime(std::chrono::seconds(10));
            std::vector<float> pcm(1024, 0.f);
            float *out[2] = {pcm.data(), pcm.data() + 512};
            if (primed)
                live.process({out, nullptr, 2, 0, 512, 0});
            noProblems = live.problems().empty();
            available = !live.clipPlaybackUnavailable(drop.clip);
            audible = std::any_of(pcm.begin(), pcm.end(), [](float v) { return v != 0.f; });
        }
        check(loaded && primed && noProblems && available && audible, message);
        if (evictAfter) {
            const auto saved = audio::defaultDecodeCache().limits();
            audio::defaultDecodeCache().setLimits({0, 0});
            audio::defaultDecodeCache().trim();
            audio::defaultDecodeCache().setLimits(saved);
        }
    };
    play(true, "SC-391: truncated FLAC clip plays with warm decode cache");
    play(false, "SC-391: truncated FLAC clip plays after decode cache eviction");
    const auto duration = f.store->db().execAndGet("SELECT length_ticks FROM clips").getInt64();
    const std::array<WarpMarker, 2> markers{{{0, 0}, {prepared.audio->frames, duration}}};
    const auto map = audio::writeWarpMap(markers, static_cast<std::uint64_t>(prepared.audio->frames));
    if (!map) throw std::runtime_error("prepare the truncated clip Warp map");
    SQLite::Statement setMap(f.store->db(), "UPDATE audio_clips SET warp_enabled=1,warp_mode='re-pitch',warp_markers=?");
    setMap.bind(1, map.bytes.data(), static_cast<int>(map.bytes.size()));
    setMap.exec();
    play(true, "SC-391: streaming Re-Pitch plays the decoded FLAC prefix with a warm cache");
    play(false, "SC-391: streaming Re-Pitch plays the decoded FLAC prefix after eviction");
}
void decodedPins() {
    // ADR-0156: a decoded clip pins its cache copy while a generation reads
    // it, and the pin goes back with the generation. Every edit rebuilds, and
    // each rebuild used to pin the copy again, for good.
    auto pins=[]{int n=0;for(const auto& e:audio::defaultDecodeCache().entries())n+=e.pins;return n;};
    {
        Fixture f;
        fs::copy_file(fs::path(ADI_DECODE_FIXTURES)/"tone16.flac",f.dir.path()/"tone.flac");
        f.store->db().exec("INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(2,'flac','tone.flac','flac');"
                           "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,100000000);"
                           "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,2,0,4800)");
        f.load(512);
        const auto external=f.session.clips()->externalSources();
        check(external.size()==1 && external[0].mediaId==2 &&
              fs::equivalent(external[0].path,f.dir.path()/"tone.flac"),
              "compressed source descriptor retains actual external input, not a growing decoded prefix");
        // Loading no longer waits for complete compressed conversion. The
        // private prefix has no LRU entry; assert this pin after publication.
        auto decoded=audio::defaultProgressiveDecoder().open(f.dir.path()/"tone.flac");
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(decoded->snapshot().status==audio::ProgressiveStatus::Pending && std::chrono::steady_clock::now()<until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(decoded->snapshot().status==audio::ProgressiveStatus::Complete && pins()==1,"a completed decoded clip pins its cache copy while it plays");
        for(int i=0;i<5;++i) {
            f.store->db().exec("UPDATE clips SET gain_db=gain_db-1");
            if(!f.session.refresh(*f.store))throw std::runtime_error(f.session.error());
            f.render(512);f.session.graph().collect();
        }
        check(pins()==1,"five rebuilds later it is still one pin, not six");
    }
    check(pins()==0,"closing the session gives every pin back");
}
void unsupported() {
    for(int kind=0;kind<4;++kind) {
        Fixture f;f.add(1,0,500,0,1000);
        f.add(2,0,500,0,1000);
        f.store->db().exec("UPDATE clips SET muted=1 WHERE id=2");
        if(kind==0)f.store->db().exec("UPDATE audio_clips SET warp_enabled=1");
        if(kind==1)f.store->db().exec("UPDATE audio_clips SET formant_shift=1 WHERE clip_id=1");
        if(kind==2){std::ofstream file(f.dir.path()/"audio.wav",std::ios::binary|std::ios::trunc);file<<"not WAV";}
        if(kind==3)f.store->db().exec("UPDATE audio_clips SET transpose_semis=49 WHERE clip_id=1");
        f.load(512);const auto o=f.render(512);
        check(!f.session.problems().empty() && std::all_of(o.begin(),o.end(),[](float x){return x==0;}),"unsupported clip is silent with named session problem");
        check(f.session.clipPlaybackUnavailable(1) && !f.session.clipPlaybackUnavailable(2),
              "a dropped audio clip is tagged by ID, and an intentionally muted clip is not");
    }
}
void missingMediaOnUnplayedClips() {
    for (const bool missing : {false, true}) {
        Fixture f;
        f.add(1, 0, 500, 0, 1000);
        f.add(2, 0, 500, 0, 1000);
        f.store->db().exec("UPDATE clips SET muted=1 WHERE id=1;"
                           "UPDATE audio_clips SET formant_shift=1 WHERE clip_id=2");
        if (missing) fs::rename(f.dir.path() / "audio.wav", f.dir.path() / "moved.wav");
        f.load(64);
        const auto* playback = f.session.clips();
        check(playback->mediaUnavailable(1) == missing, "a muted clip reports whether its source file is missing");
        check(playback->mediaUnavailable(2) == missing, "an unsupported clip reports whether its source file is missing");
        const auto& problems = playback->problems();
        check(problems.size() == 1 && problems.front().find("unwarped formant shift unsupported") != std::string::npos,
              "the unsupported clip reports its playback problem even when the source file is missing");
        const auto pcm = f.render(64);
        check(playback->externalSources().empty() && std::all_of(pcm.begin(), pcm.end(), [](float value) { return value == 0.f; }),
              "checking skipped clip media leaves both clips out of playback");
    }
}

void highRates() {
    auto nsHigh = [](std::int64_t frames, double rate) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(frames)*1e9/rate));
    };

    try { Fixture f; f.load(1024, 44099.0); check(false, "session below 44.1kHz must reject"); } catch(const std::exception& e) { check(std::string(e.what()).find("44.1-768")!=std::string::npos, "session floor rejection names the valid range"); }
    try { Fixture f; f.load(1024, 768000.0); check(true, "768k boundary acceptance"); } catch(const std::exception&) { check(false, "768k boundary acceptance failed"); }

        // Cascaded huge upsample: 1Hz source constant 4096 frames, away from the zero-extended edges
        {
            Fixture f(1, 1, 4096, -1.0); // constant 0.5
            SQLite::Statement q(f.store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,?)");
            q.bind(1, nsHigh(768000LL * 4096, 768000.0)); q.exec(); // length = 4096 seconds
            SQLite::Statement a(f.store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,4096)");
            a.exec();

            f.load(4096, 768000.0);
            f.session.transport().locate(2000LL * 768000); // interior, beyond the sinc support
            const auto out = f.render(4096,true,std::chrono::seconds(300));
            double peak = 0;
            for(int i = 0; i < 4096; ++i) {
                peak = std::max(peak, std::abs(static_cast<double>(out[static_cast<std::size_t>(i)]) - 0.5));
            }
            std::printf("SRC cascaded 1->768000 DC peak %.9g\n",peak);
            check(peak < 1e-4, "cascaded huge upsample 1Hz->768kHz constant");
        }

        // Cascaded large upsample: 5Hz sine 100Hz converted to 48k quality interior
        {
            Fixture f(100, 1, 100 * 60, 5.0); // 100Hz rate, 60s length, 5Hz sine
            SQLite::Statement q(f.store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,?)");
            q.bind(1, nsHigh(48000LL * 60, 48000.0)); q.exec();
            SQLite::Statement a(f.store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,6000)");
            a.exec();

            f.load(4096, 48000.0);

            // interior seek, e.g. 10 seconds
            f.session.transport().locate(10 * 48000);
            const auto out = f.render(4096,true,std::chrono::seconds(300));
            double peak = 0, squared = 0;
            for(int i = 0; i < 4096; ++i) {
                const double t = (10 * 48000.0 + i) / 48000.0;
                const double want = 0.5 * std::sin(2 * std::numbers::pi * 5.0 * t);
                const double error = static_cast<double>(out[static_cast<std::size_t>(i)]) - want;
                squared += error * error;
                peak = std::max(peak, std::abs(error));
            }
            const double rms = std::sqrt(squared / 4096);
            std::printf("SRC cascaded 100->48000 5Hz RMS %.9g peak %.9g\n", rms, peak);
            check(rms < 1e-3 && peak < 1e-2, "cascaded 100Hz->48kHz sine quality interior");
        }

    for(const auto rate : {192000u, 384000u}) {
        // exact placement
        {
            Fixture f(rate, 2, rate);
            SQLite::Statement q(f.store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,?,?)");
            q.bind(1, nsHigh(73, rate)); q.bind(2, nsHigh(21001, rate)); q.exec();
            SQLite::Statement a(f.store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,11,25000)");
            a.exec();

            f.load(256, rate);

            bool exact = true; int at = 0;
            while(at < 24000) {
                const int n = std::min(256, 24000 - at);
                const auto out = f.render(n);
                for(int c=0; c<2; ++c) for(int i=0; i<n; ++i) {
                    const int t = at + i;
                    const float want = t >= 73 && t < 21074 ? f.media[static_cast<std::size_t>(t-73+11)*2+static_cast<std::size_t>(c)] : 0;
                    exact = exact && out[static_cast<std::size_t>(c*n+i)] == want;
                }
                at += n;
            }
            check(exact, "high rate exact placement");
        }

        // conversion 22.05/44.1/96k sine accuracy
        for (const auto sourceRate : {22050u, 44100u, 96000u}) {
            Fixture f(sourceRate, 1, sourceRate * 2, 997);
            SQLite::Statement q(f.store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,?)");
            q.bind(1, nsHigh(rate * 2, rate)); q.exec();
            SQLite::Statement a(f.store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,?)");
            a.bind(1, sourceRate * 2); a.exec();

            f.load(4096, rate);

            double squared = 0, peak = 0; std::size_t count = 0;
            for(int at = 0; at < 90000; at += 4096) {
                auto out = f.render(4096);
                for(int i = 0; i < 4096; ++i) {
                    if(at + i < 512) continue;
                    const double want = 0.5 * std::sin(2 * std::numbers::pi * 997 * (at + i) / static_cast<double>(rate));
                    const double error = static_cast<double>(out[static_cast<std::size_t>(i)]) - want;
                    squared += error * error; peak = std::max(peak, std::abs(error)); ++count;
                }
            }
            const double rms = std::sqrt(squared / static_cast<double>(count));
            std::printf("SRC %u->%u 997Hz RMS %.9g peak %.9g SNR %.3f dB\n", sourceRate, rate, rms, peak, 20 * std::log10((0.5 / std::sqrt(2.0)) / rms));
            check(rms < 1e-4 && peak < 1e-3, "high rate sine conversion accurate");
        }

        // duration-based readahead stalled worker (locate)
        {
            Fixture f(rate, 2, rate * 2);
            SQLite::Statement q(f.store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,?)");
            q.bind(1, nsHigh(rate * 2, rate)); q.exec();
            SQLite::Statement a(f.store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,?)");
            a.bind(1, rate * 2); a.exec();

            f.load(64, rate);

            std::int64_t horizonSamples = 16384LL * rate / 48000LL;
            f.session.transport().locate(0);
            f.session.transport().play();
            if(!f.session.clips()->prime()) throw std::runtime_error("prime timeout");
            f.session.clips()->stallForTest(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));

            // Primed at zero, then no worker progress. The last promised
            // sample must already be cached, not newly requested by prime().
            f.session.transport().locate(horizonSamples - 64);
            const auto out = f.render(64, false);
            bool exact=true;for(std::size_t i=0;i<64;++i)
                exact=exact && out[i]==f.media[(static_cast<std::size_t>(horizonSamples-64)+i)*2];
            check(exact && f.session.clips()->underrunSamples()==0, "high rate duration-based readahead prefetch");
            f.session.clips()->stallForTest(false);
            f.session.transport().locate(static_cast<std::int64_t>(rate));
            const auto located=f.render(64);
            check(located[0]==f.media[static_cast<std::size_t>(rate)*2],"high rate cold locate refills");
            f.session.transport().loop(static_cast<std::int64_t>(rate),static_cast<std::int64_t>(rate)+100);
            f.session.transport().locate(static_cast<std::int64_t>(rate)+80);
            const auto wrapped=f.render(64);
            bool wrap=true;for(std::size_t i=0;i<64;++i)
                wrap=wrap && wrapped[i]==f.media[(static_cast<std::size_t>(rate)+(80+i)%100)*2];
            check(wrap,"high rate transport loop wraps mid-block");
        }

        // loop
        {
            Fixture f(rate, 2, rate * 2);
            SQLite::Statement q(f.store->db(),"INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled,loop_start_ticks,loop_len_ticks,content_offset_ticks) VALUES(1,1,'audio',1,0,?,1,24024,48048,12012)");
            q.bind(1, nsHigh(rate * 2, rate)); q.exec();
            SQLite::Statement a(f.store->db(),"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,?)");
            a.bind(1, rate * 2); a.exec();

            f.load(2048, rate);

            auto out = f.render(2048);
            bool exact = true;
            std::int64_t loopBegin = 100LL * rate / 48000LL;
            std::int64_t loopLen = 200LL * rate / 48000LL;
            std::int64_t offset = 50LL * rate / 48000LL;
            for(int i = 0; i < 2000; ++i) {
                auto s = i + offset;
                if(s >= loopBegin) s = loopBegin + (s - loopBegin) % loopLen;
                exact = exact && out[static_cast<std::size_t>(i)] == f.media[static_cast<std::size_t>(s) * 2];
            }
            check(exact, "high rate clip loop and content offset");
        }
    }
}


void automaticFades() {
    Fixture f(48000, 2, 100000, -1.0);
    f.add(1, 0, 600);
    f.add(2, 400, 600);
    f.add(3, 1000, 600);
    check(f.store->db().tableExists("auto_fade_settings") && !readAutoFades(*f.store).project.enabled(),
          "a project with no Auto Fades row has all three switches off");

    OpJournal journal(*f.store);
    History history(*f.store);
    freeze::FingerprintSpec source;
    source.root = 1;
    const auto originalFingerprint = freeze::fingerprint(*f.store, source).hash;
    AutoFadeSettings project;
    project.crossfade = true;
    check(journal.commit(setAutoFades({}, project)).ok, "enable the project's crossfade");
    check(freeze::fingerprint(*f.store, source).hash != originalFingerprint,
          "F11: Auto Fades are rendered, so a frozen track's fingerprint follows the settings it inherits");
    check(journal.commit(setAutoFades(1, AutoFadeSettings{})).ok &&
              !readAutoFades(*f.store).forTrack(1).enabled(), "an explicit Off track overrides project settings");
    check(freeze::fingerprint(*f.store, source).hash == originalFingerprint,
          "F11: Auto Fades that fade nothing leave the freeze fingerprint as without them");
    check(history.undo().ok && readAutoFades(*f.store).forTrack(1) == project && history.redo().ok &&
              !readAutoFades(*f.store).forTrack(1).enabled(), "Undo and Redo keep absence distinct from an Off override");
    check(journal.commit(setAutoFades(1, {})).ok && readAutoFades(*f.store).forTrack(1) == project,
          "clearing the track override restores inheritance");

    f.load(2048);
    const auto crossfaded = f.render(1600);
    check(crossfaded[399] == 0.5f && crossfaded[400] == 0.5f && crossfaded[499] > 0.70f &&
              crossfaded[499] < 0.71f && crossfaded[599] == 0.5f && crossfaded[600] == 0.5f &&
              crossfaded[999] == 0.5f && crossfaded[1000] == 0.5f,
          "equal-power playback crosses only the real overlap and leaves touching clips unchanged");
    check(f.store->db().execAndGet("SELECT SUM(fade_in_ticks+fade_out_ticks) FROM clips").getInt64() == 0,
          "automatic playback writes no authored clip fades");

    Session offline;
    offline.graph().setFadeFrames(0);
    SessionSpec offlineSpec;
    offlineSpec.maxFrames = 2048;
    offlineSpec.performanceState = false;
    offlineSpec.offline = true;
    offlineSpec.synchronousClipReads = true;
    if (!offline.load(*f.store, {}, offlineSpec)) throw std::runtime_error(offline.error());
    offline.transport().play();
    if (!offline.clips()->prime()) throw std::runtime_error("cannot prime offline Auto Fades witness");
    std::array<float, 1600> left{}, right{};
    float *output[]{left.data(), right.data()};
    offline.process({output, nullptr, 2, 0, 1600, 0});
    const auto half = [&](std::size_t i) { return std::abs(left[i] - 0.5f) < 1e-6f; };
    check(half(399) && half(400) && left[499] > 0.70f && left[499] < 0.71f && half(599) && half(600),
          "F11: offline rendering crosses the overlap as playback does");

    project.fadeIn = project.fadeOut = true;
    project.law = AutoFadeLaw::EqualGain;
    check(journal.commit(setAutoFades({}, project)).ok && f.session.refresh(*f.store),
          "publish revised settings without reopening the project");
    f.session.transport().locate(0);
    const auto shaded = f.render(1600);
    check(shaded[0] == 0.0f && shaded[239] == 0.5f && std::abs(shaded[499] - 0.5f) < 1e-6f &&
              shaded[999] == 0.0f && shaded[1000] == 0.0f && shaded[1239] == 0.5f && shaded[1599] == 0.0f,
          "equal-gain crossfade and independent 5 ms edge ramps follow refreshed settings");

    f.store->db().exec("UPDATE audio_clips SET src_len_frames=300 WHERE clip_id=1");
    project.fadeIn = project.fadeOut = false;
    project.law = AutoFadeLaw::EqualPower;
    check(journal.commit(setAutoFades({}, project)).ok && f.session.refresh(*f.store),
          "publish a clip whose playable source ends before its visible edge");
    f.session.transport().locate(0);
    const auto sourceLimited = f.render(1600);
    check(sourceLimited[299] == 0.5f && sourceLimited[300] == 0.0f && sourceLimited[400] == 0.5f,
          "a visual overlap with a silent source tail cannot trigger an automatic crossfade");

    project.fadeIn = true;
    OpRequest authored;
    authored.opType = "clip.setFades";
    authored.payload = {{"id", 3}, {"in", {{"ticks", textproj::kPPQ / 50}}}};
    check(journal.commit(setAutoFades({}, project)).ok && journal.commit(authored).ok && f.session.refresh(*f.store),
          "publish an authored fade alongside the fallback policy");
    f.session.transport().locate(0);
    const auto withAuthored = f.render(1600);
    check(std::abs(withAuthored[1239] - 0.5f * (239.0f / 480.0f)) < 1e-6f,
          "an authored fade takes precedence over automatic fade-in");
}

void smoothCompEdges() {
    Fixture f(48000, 2, 100000, -1.0);
    f.add(1, 0, 600, 0, 2000);
    f.add(2, 400, 600, 2000, 2000);
    f.add(3, 1000, 600, 4000, 2000);
    f.add(4, 2000, 600, 6000, 2000);
    f.store->db().exec("UPDATE media_files SET sample_rate=48000,frames=100000 WHERE id=1;"
                       "INSERT INTO lanes(id,track_id,ord,kind,name) VALUES(71,1,0,'take','Take');"
                       "UPDATE clips SET lane_id=71 WHERE id=4");
    const auto verifiedMedia = media::blake3File(f.dir.path() / "audio.wav");
    if (!verifiedMedia) throw std::runtime_error("cannot hash comp fixture media");
    SQLite::Statement rememberMedia(f.store->db(), "UPDATE media_files SET hash_blake3=? WHERE id=1");
    rememberMedia.bind(1, verifiedMedia.hex);
    rememberMedia.exec();
    const auto selected = std::array<std::int64_t, 3>{3, 1, 2};
    const auto withoutVolume = clip_edit::prepareSmoothCompEdges(*f.store, selected);
    check(withoutVolume.edit.ok && withoutVolume.edit.requests.size() == 3,
          "Smooth Comp Edges prepares stored fades when no clip has a volume curve");

    const auto copy = clip_edit::prepareTakeToMain(*f.store, 1, 71, {1, ns(2000)}, {1, ns(2600)}, 48000);
    check(copy.ok && clip_edit::commitPrepared(*f.store, copy).ok &&
              f.store->db().execAndGet("SELECT SUM(fade_in_ticks+fade_out_ticks) FROM clips").getInt64() == 0 &&
              f.store->db().execAndGet("SELECT count(*) FROM clip_volume_envelopes").getInt() == 0,
          "copying a take to the comp authors no fades by default");

    const clip_volume::Envelope authored{{4000, 0.0}, {4300, 1.0, 0.4}, {4500, -2.0}, {4700, 0.0}};
    check(OpJournal(*f.store).commit(clip_volume::set(3, authored)).ok, "author a pre-existing comp volume curve");
    const auto smooth = clip_edit::prepareSmoothCompEdges(*f.store, selected);
    check(smooth.edit.ok && smooth.crossfades == 1 && smooth.cutsWithoutOverlap == 1 && smooth.edit.requests.size() == 3 &&
              clip_edit::commitPrepared(*f.store, smooth.edit).ok,
          "one Smooth Comp Edges submission handles a true overlap and reports a touching cut separately");
    auto &db = f.store->db();
    check(db.execAndGet("SELECT out_begin_ns FROM clip_playback_details WHERE clip_id=1").getInt64() == ns(400) &&
              db.execAndGet("SELECT out_end_ns FROM clip_playback_details WHERE clip_id=1").getInt64() == ns(600) &&
              db.execAndGet("SELECT in_begin_ns FROM clip_playback_details WHERE clip_id=2").getInt64() == 0 &&
              db.execAndGet("SELECT in_end_ns FROM clip_playback_details WHERE clip_id=2").getInt64() == ns(600) - ns(400),
          "the equal-power fade sides pin the same overlap at each clip's own source origin");
    check(clip_volume::read(*f.store, 1).empty() && clip_volume::read(*f.store, 2).empty() &&
              clip_volume::read(*f.store, 3) == authored,
          "comp smoothing preserves the independent authored Bezier curve exactly");
    f.load(2048);
    const auto rendered = f.render(1600);
    check(rendered[499] > 0.70f && rendered[499] < 0.71f && rendered[999] == 0.0f && rendered[1000] == 0.0f,
          "playback blends the overlap and applies short edge ramps at the touching cut");
    check(f.store->db().execAndGet("SELECT pos_ns FROM clips WHERE id=2").getInt64() == ns(400) &&
              f.store->db().execAndGet("SELECT length_ns FROM clips WHERE id=2").getInt64() == ns(600),
          "smoothing leaves clip geometry unchanged");
    const auto repeated = clip_edit::prepareSmoothCompEdges(*f.store, selected);
    check(repeated.edit.ok && repeated.edit.requests.empty(), "repeating Smooth Comp Edges makes no new step");
    const auto smoothed = digestProject(*f.store).text;
    History history(*f.store);
    const auto step = history.nextUndo();
    check(step && step->label == "Smooth Comp Edges" && step->opCount == 3 && history.undo().ok &&
              db.execAndGet("SELECT SUM(fade_in_ticks+fade_out_ticks) FROM clips WHERE id IN (1,2,3)").getInt64() == 0 &&
              clip_volume::read(*f.store, 3) == authored && history.redo().ok && digestProject(*f.store).text == smoothed,
          "one Undo restores all prior fade sides and Redo restores the exact smoothed state");
    check(history.undo().ok, "restore the unsmoothed comp before adding an explicit fade");
    OpRequest protectedFade;
    protectedFade.opType = "clip.setFades";
    protectedFade.payload = {{"id", 1}, {"out", {{"ticks", textproj::kPPQ / 250}, {"curve", 2}}}};
    check(OpJournal(*f.store).commit(protectedFade).ok, "author a protected fade in the overlap");
    const std::array<std::int64_t, 2> join{1, 2};
    const auto protectedJoin = clip_edit::prepareSmoothCompEdges(*f.store, join);
    check(protectedJoin.edit.ok && protectedJoin.cutsWithProtectedFades == 1 && protectedJoin.crossfades == 0 &&
              protectedJoin.edit.requests.size() == 1 && clip_edit::commitPrepared(*f.store, protectedJoin.edit).ok &&
              db.execAndGet("SELECT fade_in_ticks FROM clips WHERE id=2").getInt64() > 0 &&
              db.execAndGet("SELECT fade_out_curve FROM clips WHERE id=1").getInt() == 2,
          "Smooth Comp Edges keeps an authored fade and smooths just the available side of the join");
    check(history.undo().ok && history.undo().ok, "restore the cut before testing an occupied opposite fade");
    protectedFade.payload = {{"id", 1}, {"in", {{"ticks", textproj::kPPQ / 40}, {"curve", 2}}}};
    check(OpJournal(*f.store).commit(protectedFade).ok, "a fade in can occupy the first clip's whole span");
    const auto noRoom = clip_edit::prepareSmoothCompEdges(*f.store, join);
    check(!noRoom.edit.ok && noRoom.edit.requests.empty() && noRoom.edit.error.find("no shared fade room") != std::string::npos,
          "smoothing refuses a crossfade that would alter the other fade side");
}

void splitRetainedAndExpiredFadeDomains() {
    // A pinned offset can leave the clock row unchanged after pruning.
    {
        Fixture f(48000, 2, 48000, -1.0);
        f.add(1, 0, 2000, 0, 4000);
        auto& db = f.store->db();
        db.exec("UPDATE clips SET fade_out_ticks=48048 WHERE id=1");
        db.exec("INSERT INTO clip_playback_details(clip_id,content_offset_ns) VALUES(1,0)");
        const engine::FadeShape manual{{0.,0.,0.},{.5,.75,0.},{1.,1.,0.}};
        clip_fade_shapes::write(db, 1, {engine::FadeShape{},manual});
        const auto onlyOut = clip_edit::prepareSplit(*f.store, 1, 2, {1, ns(1000)}, 48000);
        check(onlyOut.ok && clip_edit::commitPrepared(*f.store,onlyOut).ok &&
              db.execAndGet("SELECT COUNT(*) FROM clip_fade_shapes WHERE clip_id=1").getInt()==0 &&
              History(*f.store).undo().ok &&
              clip_fade_shapes::read(db,1)==engine::FadeShapes{engine::FadeShape{},manual},
              "split and undo remove and restore an outgoing-only manual shape on a pinned clip");
    }
    // Part 1: splitting strictly outside authored fades prunes non-overlapping domains on the cut
    // side, while splitting inside a fade keeps continuity and stays deletable by ui::deleteFades.
    {
        Fixture f(48000, 2, 48000, -1.0);
        f.add(1, 0, 2000, 0, 4000);
        auto& db = f.store->db();
        OpRequest setFades;
        setFades.opType = "clip.setFades";
        setFades.payload = {{"id", 1}, {"in", {{"ticks", textproj::kPPQ / 120}}}, {"out", {{"ticks", textproj::kPPQ / 120}}}};
        check(OpJournal(*f.store).commit(setFades).ok, "author outer fades before splitting outside them");
        const engine::FadeShape manual{{0.,0.,0.},{.5,.75,0.},{1.,1.,0.}};
        clip_fade_shapes::write(db, 1, {manual,manual});
        const auto splitOutside = clip_edit::prepareSplit(*f.store, 1, 2, {1, ns(1000)}, 48000);
        auto damaged = splitOutside;
        bool changed = false;
        for (auto& request : damaged.requests) {
            if (request.opType != "clip.split") continue;
            for (auto& change : request.payload.at("changes")) {
                if (change.at("table") == "clip_fade_shapes" && change.at("id") == 1) {
                    change["after"] = nullptr;
                    changed = true;
                }
            }
        }
        check(changed && !clip_edit::commitPrepared(*f.store, damaged).ok,
              "split cannot discard the original clip's outer fade-in shape");
        check(splitOutside.ok && clip_edit::commitPrepared(*f.store, splitOutside).ok,
              "split outside authored fades commits");
        check(db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=1 AND in_begin_ns IS NOT NULL AND out_begin_ns IS NULL").getInt() == 1 &&
                  db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=2 AND in_begin_ns IS NULL AND out_begin_ns IS NOT NULL").getInt() == 1,
              "splitting strictly outside authored fades prunes non-overlapping domains on the cut sides");
        check(clip_fade_shapes::read(db,1) == engine::FadeShapes{manual,engine::FadeShape{}} &&
              clip_fade_shapes::read(db,2) == engine::FadeShapes{engine::FadeShape{},manual},
              "split clears only the manual shapes of the expired sides");
        const std::array<std::int64_t, 1> track1{1};
        edit_plan::Options opts;
        opts.policy.automationFollowsClips = false;
        const auto extend = edit_plan::prepareResizeEnd(
            *f.store, edit_plan::materialScope(track1, edit_plan::PlacementClock::Nanoseconds, {0, ns(2500)}),
            {1, {1, ns(2000)}}, opts);
        check(extend.ok && clip_edit::commitPrepared(*f.store, extend).ok, "extend left split half past original end");
        f.load(2048);
        const auto extended = f.render(2000);
        check(std::abs(extended[1950] - 0.5f) < 1e-5f,
              "extending the left split half past the old fade-out does not resurrect a ghost fade");
        check(History(*f.store).undo().ok && History(*f.store).undo().ok, "undo extend and outside split");

        // Now split inside a longer fade-in and verify ui::deleteFades deletes the retained fade.
        OpRequest longIn;
        longIn.opType = "clip.setFades";
        longIn.payload = {{"id", 1}, {"in", {{"ticks", textproj::kPPQ / 24}}}, {"out", {{"ticks", 0}}}};
        check(OpJournal(*f.store).commit(longIn).ok, "author a 1000-sample fade-in for mid-fade split");
        const auto splitInside = clip_edit::prepareSplit(*f.store, 1, 3, {1, ns(500)}, 48000);
        check(splitInside.ok && clip_edit::commitPrepared(*f.store, splitInside).ok,
              "split inside fade-in commits");
        const auto snap = SnapshotBuilder::fromStore(*f.store);
        const auto del = ui::deleteFades(snap->tracks, {3});
        check(del.refusal.empty() && del.ops.size() == 1 && OpJournal(*f.store).commit(del.ops).ok &&
                  db.execAndGet("SELECT count(*) FROM clip_playback_details WHERE clip_id=3 AND in_begin_ns IS NULL").getInt() == 1,
              "Delete Fades removes a split-retained fade even when fade_in_ticks is 0");
    }

    // Part 2: expired non-overlapping fade domains (e.g., boundary splits or older saved rows)
    // must not suppress Auto Fades/Crossfades, Smooth Comp Edges, onlyWithoutFades, or right extend.
    {
        Fixture f(48000, 2, 100000, -1.0);
        f.add(1, 0, 600, 0, 2000);
        f.add(2, 400, 600, 2000, 2000);
        auto& db = f.store->db();
        const auto verifiedMedia = media::blake3File(f.dir.path() / "audio.wav");
        if (!verifiedMedia) throw std::runtime_error("hash expired-domain fixture media");
        SQLite::Statement updateMedia(db, "UPDATE media_files SET sample_rate=48000,frames=100000,hash_blake3=? WHERE id=1");
        updateMedia.bind(1, verifiedMedia.hex);
        updateMedia.exec();
        SQLite::Statement dom1(db, "INSERT INTO clip_playback_details(clip_id,content_offset_ns,out_begin_ns,out_end_ns) VALUES(1,0,?,?)");
        dom1.bind(1, ns(600));
        dom1.bind(2, ns(800));
        dom1.exec();
        SQLite::Statement dom2(db, "INSERT INTO clip_playback_details(clip_id,content_offset_ns,in_begin_ns,in_end_ns) VALUES(2,?,0,?)");
        dom2.bind(1, ns(400));
        dom2.bind(2, ns(400));
        dom2.exec();

        AutoFadeSettings autoSettings;
        autoSettings.fadeIn = autoSettings.fadeOut = autoSettings.crossfade = true;
        autoSettings.inMilliseconds = autoSettings.outMilliseconds = 5.0;
        autoSettings.law = AutoFadeLaw::EqualPower;
        check(OpJournal(*f.store).commit(setAutoFades({}, autoSettings)).ok, "enable Auto Fades with expired domains");
        f.load(2048);
        const auto rendered = f.render(1100);
        check(rendered[0] < 0.05f && rendered[499] > 0.65f && rendered[499] < 0.75f && rendered[999] < 0.05f,
              "Auto Fades and Auto Crossfades apply across expired non-overlapping fade domains");

        const std::array<std::int64_t, 2> both{1, 2};
        const auto smooth = clip_edit::prepareSmoothCompEdges(*f.store, both);
        check(smooth.edit.ok && smooth.crossfades == 1 && smooth.edit.requests.size() == 2,
              "Smooth Comp Edges crossfades clips whose only stored fade domains are expired");

        clip_edit::FadeChange onlyEmpty;
        onlyEmpty.onlyWithoutFades = true;
        onlyEmpty.in.emplace().length = clip_edit::TimePoint{0, textproj::kPPQ / 100};
        const auto applied = clip_edit::prepareSetFades(*f.store, both, onlyEmpty);
        check(applied.ok && applied.requests.size() == 2,
              "onlyWithoutFades applies to clips carrying only expired non-overlapping fade domains");

        db.exec("DELETE FROM clips WHERE id=2");
        const std::array<std::int64_t, 1> track1{1};
        edit_plan::Options opts;
        opts.policy.automationFollowsClips = false;
        const auto extend = edit_plan::prepareResizeEnd(
            *f.store, edit_plan::materialScope(track1, edit_plan::PlacementClock::Nanoseconds, {0, ns(1200)}),
            {1, {1, ns(800)}}, opts);
        check(extend.ok && clip_edit::commitPrepared(*f.store, extend).ok &&
                  db.execAndGet("SELECT out_begin_ns IS NULL FROM clip_playback_details WHERE clip_id=1").getInt() == 1,
              "extending past an expired dormant boundary fade-out clears it instead of resurrecting a ghost fade");
    }
}
}
int main(int argc,char** argv) {
    std::setvbuf(stdout,nullptr,_IONBF,0);
    const std::string only=argc>1?argv[1]:"all";
    test::Groups groups(argc, argv, checks, only);
    test::TempDirectory home{"clip_playback","home"};setHome(home.path());
    try {
        if (groups.begin("edits", "placement")) {placement();dropAudioPastSessionSlotClip();}
        if (groups.begin("media", "loop-edit-warp")) loopEditKeepsWarpReader();
        if (groups.begin("edits", "unwarped-tempo")) unwarpedTempoChanges();
        if (groups.begin("edits", "reverse")) {reversedSource();reverseSelectedRange();reverseSelectedRepeats();}
        if (groups.begin("edits", "monitor-input")) liveInputMonitoring();
        if (groups.begin("edits", "take-lanes")) {takeLanePlayback();takeAuditionWhilePlaying();}
        if (groups.begin("edits", "join")) {existingFadeJoin();threeClipJoin();}
        if (groups.begin("edits", "tone")) steadyToneJoin();
        if (groups.begin("edits", "properties")) {properties();legacyUnwarpedLoopPastSource();legacyUnwarpedLoopRetainsEnd();}
        if (groups.begin("edits", "volume-envelope")) {
            volumeEnvelopePlayback();croppedVolumeEnvelopePlayback();warpedVolumeEnvelopePlayback();
            offlineVolumeEnvelopePlayback();
        }
        if (groups.begin("edits", "fades")) {editedFades();manualShapePlayback();shortenedFade();resizeClampsFades();splitRetainedAndExpiredFadeDomains();}
        if (groups.begin("edits", "auto-fades")) automaticFades();
        if (groups.begin("edits", "smooth-comp-edges")) smoothCompEdges();
        if (groups.begin("split", "split")) {splitSourceClocks();splitInsideFades();twoPointSplitSourceClocks();twoPointSplitWarpFades();rangeSurvivorSourceClocks();silenceSourceClocks();deleteTimeSourceClocks();timeClipboardSourceClocks();}
        if (groups.begin("media", "seeks")) {seeksAndStalls();arrangementRamMode();}
        if (groups.begin("edits", "conversion")) {conversion();stereoConversionMatchesSinc();coprimeTransposedResampling();}
        if(only=="realtime-conversion")realtimeConversion();
        if (groups.begin("media", "markers")) {sourceMarkers();editPinnedSourceMarkers();endSourceClocks();absoluteLinearEndSamples();}
        if (groups.begin("media", "refresh")) refreshAndVariableBlocks();
        if (groups.begin("media", "unsupported")) unsupported();
        if (groups.begin("media", "unplayed-media")) missingMediaOnUnplayedClips();
        if (groups.begin("media", "segments")) segmentsAndCrop();
        if (groups.begin("media", "ahead")) readAhead();
        if (groups.begin("edits", "relative")) relativeProject();
        if (groups.begin("edits", "endpoint")) {fractionalEndpoint();anchoredTrimPlayback();trimAcrossTempoWithSourceEnd();signedPhysicalAudioOffset();pinnedMarkerOrderWitness();}
        if (groups.begin("rates", "highRates")) highRates();
        if (groups.begin("media", "shared-wav")) sharedWavReaders();
        if(only=="--large-clip-memory-only")largeClipMemory();
        if (groups.begin("media", "pins")) {truncatedCompressedClip();decodedPins();}
        if (groups.begin("media", "inputs")) externalSourceSnapshots();
    }
    catch(const std::exception& e){check(false,e.what());}
    if (!groups.complete()) return 2;
    check(callbackAllocations.load()==0,"callback allocates nothing");
    check(audio::callbackFileIo.load()==0,"no file I/O on the audio thread");
    std::printf("%s -- %d checks, %d failure(s)\n",failures?"FAIL":"PASS",checks,failures);
    return failures?1:0;
}
