#include "midi_destinations_fixture.hpp"
#include "adi/digest.hpp"
#include "adi/bounce_commands.hpp"
#include "adi/clip_commands.hpp"
#include "adi/clip_volume.hpp"
#include "adi/engine/snapshot.hpp"
#include <algorithm>
#include "adi/freeze_commands.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/freeze_state.hpp"
#include "adi/row_capture.hpp"
#include "adi/history.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/media/blake3.hpp"
#include "freeze_fixture.hpp"
#include "replace_operator_new.hpp"
#include <cstdlib>
#include <new>
#include <tuple>
namespace {
std::atomic<std::uint32_t> callbackAllocations{0};
}
void adi::test::countReplacedNew() noexcept {
    if (adi::audio::onAudioThread)
        callbackAllocations.fetch_add(1, std::memory_order_relaxed);
}
namespace {
OpRequest op(const char *type, Payload payload) {
    OpRequest q;
    q.opType = type;
    q.payload = std::move(payload);
    return q;
}
render::FreezeAudioCapture capture(Project &p, Counts &counts,
                                   engine::Precision precision = engine::Precision::Float32) {
    auto spec = p.spec(precision);
    spec.endSample = 3000;
    return render::captureFreezeAudio(*p.store, spec, p.loader(counts));
}
bool heard(engine::Session &session, float gain, float dryGain = 1.0f) {
    session.transport().locate(0);
    session.transport().play();
    if (!session.clips() || !session.clips()->prime())
        return false;
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    const auto before = audio::callbackFileIo.load();
    const auto beforeAlloc = callbackAllocations.load();
    {
        audio::CallbackScope mark;
        session.process(io);
    }
    if (audio::callbackFileIo.load() != before || callbackAllocations.load() != beforeAlloc)
        return false;
    const auto wet = session.offlineTapOutput(1, engine::Tap::PostFx),
               dry = session.offlineTapOutput(1, engine::Tap::PreFx);
    if (!wet || !dry)
        return false;
    std::array<double, 128> pcm{};
    double *copied[]{pcm.data(), pcm.data() + 64};
    engine::AudioIo copy;
    copy.out64 = copied;
    copy.numOut = 2;
    copy.frames = 64;
    if (!session.graph().currentGraph()->copyNodeOutput(wet->node, copy))
        return false;
    for (unsigned f = 0; f < 64; ++f)
        for (unsigned c = 0; c < 2; ++c)
            if (std::abs(pcm[c * 64 + f] - gain * signal(f, c)) > 1e-6)
                return false;
    if (!session.graph().currentGraph()->copyNodeOutput(dry->node, copy))
        return false;
    for (unsigned f = 0; f < 64; ++f)
        for (unsigned c = 0; c < 2; ++c)
            if (std::abs(pcm[c * 64 + f] - dryGain * signal(f, c)) > 1e-6)
                return false;
    return true;
}
void mainLaneExtentMatrix() {
    constexpr std::int64_t rate = 48000, mainFrames = 6 * rate;
    const auto exactPcm = [](const fs::path &path, std::int64_t expectedFrames) {
        audio::WavReader reader(path);
        if (reader.channels() != 2 || reader.sampleRate() != 48000 ||
            reader.format() != audio::WavFormat::Float32 ||
            reader.frames() != static_cast<std::uint64_t>(expectedFrames))
            return false;
        std::array<float, 8192> samples{};
        std::uint64_t first = 0;
        for (;;) {
            const auto count = reader.read(samples.data(), 4096);
            if (!count)
                break;
            for (std::uint32_t frame = 0; frame < count; ++frame)
                for (unsigned channel = 0; channel < 2; ++channel) {
                    const auto expected = first + frame < 6u * 48000u
                                              ? (channel == 0 ? 0.25f : -0.125f)
                                              : 0.0f;
                    if (samples[static_cast<std::size_t>(frame) * 2 + channel] != expected)
                        return false;
                }
            first += count;
        }
        return first == static_cast<std::uint64_t>(expectedFrames);
    };
    // Eight independent cases: both time bases, standalone/group hierarchy,
    // and main-only/with a later unmuted take containing nonzero source audio.
    for (const bool ticks : {false, true})
        for (const bool group : {false, true})
            for (const bool take : {false, true}) {
                test::TempDirectory directory{"freeze_commands", "main_lane_extent"};
                StoreError error{};
                auto store = Store::create(directory.path() / "source.adi", error);
                if (!store)
                    throw std::runtime_error(toString(error));
                const std::string label = std::string(ticks ? "ticks/" : "ns/") +
                                          (group ? "group/" : "track/") + (take ? "take" : "main");
                const auto expect = [&label](bool ok, const char *message) {
                    const auto text = label + ": " + message;
                    check(ok, text.c_str());
                };
                auto &db = store->db();
                db.exec("UPDATE project SET sample_rate=48000;DELETE FROM tempo_map;"
                        "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                        "INSERT INTO tracks(id,kind,name,index_in_parent) "
                        "VALUES(1,'audio','Source',0),(9,'master','Main',1);"
                        "INSERT INTO mixer_strip(track_id) VALUES(1),(9);");
                if (group)
                    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(10,'group','Parent',2);"
                            "INSERT INTO mixer_strip(track_id) VALUES(10);UPDATE tracks SET parent_id=10 WHERE id=1;");
                const auto source = directory.path() / "input.wav";
                {
                    audio::WavWriter writer(source, 48000, 2, audio::WavFormat::Float32);
                    std::array<float, 2048> samples{};
                    for (std::size_t frame = 0; frame < samples.size() / 2; ++frame) {
                        samples[frame * 2] = 0.25f;
                        samples[frame * 2 + 1] = -0.125f;
                    }
                    for (std::int64_t first = 0; first < mainFrames; first += 1024)
                        writer.write(samples.data(), static_cast<std::uint32_t>(
                                                         std::min<std::int64_t>(1024, mainFrames - first)));
                    writer.close();
                }
                OpRequest importRequest;
                const auto imported = media::prepareImport(*store, source, 1, 0, importRequest);
                if (!imported.ok || !OpJournal(*store).commit(importRequest).ok)
                    throw std::runtime_error("main-lane extent media import");
                engine::TempoMap tempo;
                tempo.events.push_back({0, 120, 0});
                const auto addClip = [&](int id, int seconds, bool inTake) {
                    const auto position = ticks ? tempo.secondsToTicks(seconds)
                                                : static_cast<std::int64_t>(seconds) * 1000000000;
                    const auto length = ticks ? tempo.secondsToTicks(6) : std::int64_t{6000000000};
                    db.exec("INSERT INTO clips(id,track_id,lane_id,kind,time_base," +
                            std::string(ticks ? "pos_ticks,length_ticks" : "pos_ns,length_ns") +
                            ") VALUES(" + std::to_string(id) + ",1," + (inTake ? "7" : "NULL") +
                            ",'audio'," + (ticks ? "0" : "1") + "," + std::to_string(position) + "," +
                            std::to_string(length) + ");INSERT INTO "
                            "audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(" +
                            std::to_string(id) + ",1,0,288000);");
                };
                addClip(1, 0, false);
                if (take) {
                    db.exec("INSERT INTO lanes(id,track_id,kind,name) VALUES(7,1,'take','Later take');");
                    addClip(2, 8, true);
                }
                const auto verifyRange = [&](std::int64_t seconds) {
                    const auto before = digestProject(*store).text;
                    render::FreezeCaptureSpec spec;
                    spec.tracks = {group ? 10 : 1};
                    spec.wholeGroups = group;
                    spec.endSample = seconds * rate;
                    spec.session = {2, 48000, 256};
                    auto captured = render::captureFreezeAudio(*store, spec);
                    expect(captured.ready(), "actual native capture is ready");
                    if (captured.ready()) {
                        expect(captured.streams().size() == 1, "one selected freeze endpoint is captured");
                        if (captured.streams().size() == 1) {
                            const auto &stream = captured.streams().front();
                            expect(exactPcm(stream.preFx, spec.endSample),
                                   "pre-FX PCM contains six exact source seconds then silence");
                            expect(exactPcm(stream.postFx, spec.endSample),
                                   "post-FX PCM contains six exact source seconds then silence");
                        }
                        const auto frozen = freeze::prepareFreeze(*store, captured, 0, 100);
                        expect(frozen.ready(), "Freeze extent covers audible main clips without requiring later takes");
                    }
                    // Bounce tests the regular source track in both hierarchies;
                    // whole-group Bounce is not part of this command's contract.
                    clip_edit::InPlaceBounceOptions options;
                    options.sourceTrack = 1;
                    options.clipId = 50;
                    options.mediaId = 60;
                    options.job.beginSample = 0;
                    options.job.endSample = spec.endSample;
                    options.job.session = spec.session;
                    options.job.encoding.format = audio::WavFormat::Float32;
                    options.job.encoding.dither = audio::WavDither::None;
                    const auto bounced = clip_edit::prepareBounceInPlace(*store, options);
                    expect(bounced.ready(), "Bounce in Place extent covers audible main clips without requiring later takes");
                    expect(digestProject(*store).text == before, "both preparations leave original project rows unchanged");
                };
                verifyRange(7); // Main at 0..6 s; later take at 8..14 s must not extend it.
                if (!ticks && !group && take)
                    verifyRange(14); // Prove the nonzero later take is inaudible even inside the captured range.
            }
}

void lifecycle() {
    for (const auto precision : {engine::Precision::Float32, engine::Precision::Float64}) {
        Project p;
        Counts counts;
        p.store->db().exec("UPDATE tracks SET record_armed=1 WHERE id=1");
        const auto original = digestProject(*p.store).text;
        auto captured = capture(p, counts, precision);
        check(captured.ready(), "native capture completed");
        auto prepared = freeze::prepareFreeze(*p.store, captured, 0, 100);
        check(prepared.ready(), prepared.error().c_str());
        check(!freeze::commitFreeze(*p.store, prepared, 1).ok,
              "replaced document generation refuses a prepared freeze");
        auto committed = freeze::commitFreeze(*p.store, prepared, 0);
        check(committed.ok, committed.error.c_str());
        check(freeze::renders(p.store->db()).size() == 2 && freeze::state(p.store->db(), 1).at("armed") == 0,
              "one native batch freezes/disarms both tracks and retains provenance");
        check(!freeze::commitFreeze(*p.store, prepared, 0).ok, "committed capture cannot be committed twice");
        History history(*p.store);
        check(history.undo().ok && freeze::renders(p.store->db()).empty(),
              "one undo removes the entire multi-track freeze");
        check(digestProject(*p.store).text == original,
              "undo restores original material, state, metadata and armed switch exactly");
        check(history.redo().ok && freeze::renders(p.store->db()).size() == 2,
              "redo restores both immutable caches");
        CommitOptions injected;
        injected.beforeCommit = [](SQLite::Database &db, std::int64_t, std::string &) {
            db.exec("UPDATE clips SET gain_db=8 WHERE id=1");
            return true;
        };
        const auto injectedFader = op("mixer.setVolume", {{"id", 1}, {"db", -3.0}});
        check(!OpJournal(*p.store).commit(std::span<const OpRequest>(&injectedFader, 1), injected).ok,
              "an opaque commit hook cannot bypass source guards through a live-control batch");
        p.store->db().exec("UPDATE clips SET gain_db=8 WHERE id=1");
        check(!OpJournal(*p.store).commit(op("mixer.setVolume", {{"id", 1}, {"db", -3.0}})).ok,
              "direct SQL invalidates the fast live-control validation token");
        p.store->db().exec("UPDATE clips SET gain_db=0 WHERE id=1");
        const auto frozenHead = OpJournal(*p.store).headSeq();
        check(!OpJournal(*p.store).commit(op("clip.setGain", {{"id", 1}, {"gain", 6.0}})).ok &&
                  OpJournal(*p.store).headSeq() == frozenHead,
              "baked clip edits roll back without moving history");
        check(!OpJournal(*p.store).commit(op("mixer.setInputGain", {{"id", 1}, {"db", 6.0}})).ok,
              "baked input gain stays locked");
        check(!OpJournal(*p.store).commit(op("track.setArm", {{"id", 1}, {"armed", true}})).ok,
              "native arm cannot record into a parked source");
        check(OpJournal(*p.store).commit(op("mixer.setVolume", {{"id", 1}, {"db", -6.0}})).ok,
              "post-effect frozen fader stays live");
        check(history.undo().ok, "undo of a live fader preserves cache validity");
        auto renamed = p.root.path() / "temporarily-unavailable.wav";
        fs::rename(p.root.path() / "source.wav", renamed);
        engine::Session session;
        int loads = 0;
        auto noPlugins = [&](const engine::DeviceRequest &, std::string &) {
            ++loads;
            return std::unique_ptr<device::DeviceInstance>{};
        };
        auto spec = p.spec(precision).session;
        const bool loaded = session.load(*p.store, noPlugins, spec);
        check(loaded, session.error().c_str());
        check(loads == 0 && session.entryCount() == 0 && session.problems().empty(),
              "cached open never loads missing parked plug-ins or original media");
        check(heard(session, 0.25f),
              "actual frozen dry and wet samples play at both graph widths without callback I/O");
        const auto path = p.store->path();
        p.store.reset();
        StoreError error{};
        p.store = Store::open(path, error);
        check(p.store && freeze::renders(p.store->db()).size() == 2, "freeze survives close/reopen");
        fs::rename(renamed, p.root.path() / "source.wav");
        const std::array<std::int64_t, 2> ids{1, 2};
        check(!freeze::unfreeze(*p.store, ids, false,
                                [](std::int64_t, const Payload &, std::string &errorText) {
                                    errorText = "installed plug-in version changed";
                                    return false;
                                })
                   .ok,
              "unfreeze reports changed installed identities before touching state");
        check(freeze::unfreeze(*p.store, ids).ok && freeze::state(p.store->db(), 1).at("armed") == 1,
              "unfreeze restores original armed state and leaves pooled state intact");
        check(History(*p.store).undo().ok && freeze::renders(p.store->db()).size() == 2,
              "unfreeze is itself one undo step");
        const auto frozenBefore = digestProject(*p.store).text;
        check(OpJournal(*p.store).commit(op("track.delete", {{"id", 1}})).ok,
              "frozen track delete captures new dependent metadata");
        check(History(*p.store).undo().ok && digestProject(*p.store).text == frozenBefore,
              "native track-delete undo restores a frozen cache and all original state");
    }
}
void flattenFrozenTrack(int tailFrames) {
    Project p;
    auto &db = p.store->db();
    if (tailFrames) {
        test::installMidiTrackOutputs(*p.store);
        db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(81,'midi','Sender',3);"
                "INSERT INTO midi_track_outputs VALUES(81,1,3)");
    }
    db.exec("UPDATE clips SET name='Original Clip' WHERE id=1;"
            "UPDATE mixer_strip SET input_gain_db=6,volume_db=-9,pan=0.25 WHERE track_id=1;"
            "INSERT INTO lanes(id,track_id,name) VALUES(20,1,'Earlier Take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) "
            "VALUES(20,1,20,'audio',1,0,62500000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(20,1,0,3000)");
    if (tailFrames > 0) {
        // An eighth of a beat at 120 BPM spans the same 3,000 frames as the absolute fixture.
        db.exec("DELETE FROM tempo_map; INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120)");
        SQLite::Statement musical(db, "UPDATE clips SET time_base=0,pos_ticks=0,length_ticks=?,pos_ns=NULL,"
                                      "length_ns=NULL WHERE id=1");
        musical.bind(1, textproj::kPPQ / 8);
        musical.exec();
    }
    const auto route = OpJournal(*p.store).commit(op("routing.connect", {{"id", 30}, {"srcKind", "track"},
        {"src", 1}, {"dstKind", "track"}, {"dst", 9}, {"kind", "main"}}));
    if (!route.ok)
        throw std::runtime_error(route.error);
    check(!freeze::flatten(*p.store, 1, 40).ok, "SC-86: Flatten refuses an unfrozen track");
    Counts counts;
    auto spec = p.spec();
    spec.endSample = 3000 + tailFrames;
    auto prepared = freeze::prepareFreeze(*p.store, render::captureFreezeAudio(*p.store, spec, p.loader(counts)), 0, 100);
    const auto frozen = freeze::commitFreeze(*p.store, prepared, 0);
    if (!frozen.ok)
        throw std::runtime_error(frozen.error);
    // Simulate a pre-existing cache made while Monitor In was allowed.
    {
        db.exec("UPDATE tracks SET monitor_mode=1 WHERE id=1");
        freeze::FingerprintSpec fingerprint;
        fingerprint.root = 1;
        SQLite::Statement saved(db, "UPDATE frozen_renders SET fingerprint=? WHERE track_id=1");
        saved.bind(1, freeze::fingerprint(*p.store, fingerprint).hash);
        saved.exec();
    }
    const auto before = digestProject(*p.store).text;
    const auto cached = freeze::state(db, 1).at("render").at("post_media_id").get<std::int64_t>();
    std::string error;
    const auto wet = media::resolveMedia(media::projectFolder(*p.store), media::mediaRow(db, cached), error);
    if (wet.empty())
        throw std::runtime_error(error);
    const auto away = p.root.path() / "unavailable.wav";
    const auto head = OpJournal(*p.store).headSeq();
    fs::rename(wet, away);
    const auto refused = freeze::flatten(*p.store, 1, 40);
    check(!refused.ok && OpJournal(*p.store).headSeq() == head && digestProject(*p.store).text == before,
          "SC-86: unavailable frozen cache refuses Flatten atomically");
    fs::rename(away, wet);
    const auto flattened = freeze::flatten(*p.store, 1, 40);
    check(flattened.ok, flattened.error.c_str());
    if (!flattened.ok)
        return;
    if (tailFrames)
        check(db.execAndGet("SELECT count(*) FROM midi_track_outputs").getInt() == 0,
              "SC-277: Flatten removes MIDI To routes targeting the converted track");
    check(db.execAndGet("SELECT kind FROM tracks WHERE id=1").getString() == "audio" &&
              freeze::state(db, 1).at("frozen") == 0 &&
              db.execAndGet("SELECT count(*) FROM devices").getInt() == 0,
          "SC-86: the frozen MIDI track becomes audio and its devices are removed");
    check(db.execAndGet("SELECT (input_gain_db=0 AND volume_db=-9 AND pan=0.25) "
                       "FROM mixer_strip WHERE track_id=1").getInt() == 1 &&
              db.execAndGet("SELECT monitor_mode FROM tracks WHERE id=1").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM routing WHERE id=30 AND src_id=1 AND dst_id=9").getInt() == 1,
          "SC-86: Flatten keeps the mixer and routing while clearing baked input gain and input-only monitoring");
    check(db.execAndGet("SELECT count(*) FROM clips WHERE track_id=1 AND lane_id IS NULL").getInt() == (tailFrames ? 2 : 1) &&
              db.execAndGet("SELECT name FROM clips WHERE id=40").getString() == "Original Clip (Bounce)" &&
              db.execAndGet("SELECT (time_base=1 AND pos_ns=0 AND length_ns=62500000) "
                            "FROM clips WHERE id=40").getInt() == 1 &&
              db.execAndGet("SELECT (src_start_frames=0 AND src_len_frames=3000 AND warp_enabled=0) "
                            "FROM audio_clips WHERE clip_id=40").getInt() == 1 &&
              db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=40").getInt64() == cached &&
              db.execAndGet("SELECT lane_id FROM clips WHERE id=20").getInt() == 20,
          "SC-534: the named Bounce clip covers the content, shares the wet cache, and keeps the earlier take");
    const auto tailCount = [&](SQLite::Database &database) {
        return database.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
            "WHERE c.name='Original Clip (Bounce tail)' AND c.lane_id IS NULL AND c.track_id=1 AND c.time_base=1 "
            "AND c.pos_ns=62500000 AND c.length_ns=15625000 AND a.src_start_frames=3000 AND a.src_len_frames=750 "
            "AND a.warp_enabled=0 AND a.media_id=(SELECT media_id FROM audio_clips WHERE clip_id=40)").getInt();
    };
    check(tailCount(db) == (tailFrames ? 1 : 0),
          "SC-534: the editable tail covers its own source frames only when the frozen render has a tail");
    StoreError reopenError{};
    auto reopened = Store::open(p.store->path(), reopenError, true);
    check(reopened && tailCount(reopened->db()) == (tailFrames ? 1 : 0) &&
              reopened->db().execAndGet("SELECT name FROM clips WHERE id=40").getString() == "Original Clip (Bounce)",
          "SC-534: reopening retains the name and the separate frozen render source ranges");
    reopened.reset();
    engine::Session session;
    const auto expected = static_cast<float>(0.25 * std::pow(10.0, 6.0 / 20.0));
    check(session.load(*p.store, {}, p.spec().session) && session.entryCount() == 0 &&
              heard(session, expected, expected),
          "SC-86: the flattened clip plays the cached samples without loading or reapplying the old chain");
    const auto after = digestProject(*p.store).text;
    History history(*p.store);
    check(history.undo().ok && digestProject(*p.store).text == before,
          "SC-86: one Undo restores the previous frozen instrument, media and track state");
    if (tailFrames)
        check(db.execAndGet("SELECT count(*) FROM midi_track_outputs WHERE track_id=81 AND destination_track_id=1 AND channel=3").getInt() == 1,
              "SC-277: Undo Flatten restores the exact incoming channel");
    check(history.redo().ok && digestProject(*p.store).text == after,
          "SC-86: one Redo reapplies the flatten without rendering");
}
// Flatten bakes the post-FX audio. A track that hears its Pre FX through
// Audio From would hear something else afterwards, so Flatten refuses.
void flattenRefusesPreFxAudioFrom() {
    Project p;
    auto &db = p.store->db();
    Counts counts;
    auto spec = p.spec();
    spec.tracks = {1};
    spec.endSample = 3000;
    auto prepared = freeze::prepareFreeze(*p.store, render::captureFreezeAudio(*p.store, spec, p.loader(counts)), 0, 100);
    const auto frozen = freeze::commitFreeze(*p.store, prepared, 0);
    if (!frozen.ok)
        throw std::runtime_error(frozen.error);
    const auto render = freeze::state(db, 1).at("render");
    check(render.at("pre_media_id") != render.at("post_media_id"),
          "the frozen instrument has its own Pre FX audio");
    const auto route = [&](const char *tap) {
        return OpJournal(*p.store).commit(op("routing.setTrackAudioInput", {{"id", 2}, {"source", 1}, {"tap", tap}})).ok;
    };
    check(route("pre_fx"), "SC-277: a track hears the frozen track's Pre FX");
    const auto head = OpJournal(*p.store).headSeq();
    const auto refused = freeze::flatten(*p.store, 1, 40);
    check(!refused.ok && refused.error.find("Audio From") != std::string::npos &&
              OpJournal(*p.store).headSeq() == head,
          "SC-277: Flatten refuses while an Audio From hears the Pre FX");
    check(route("post_fx"), "SC-277: the listener changes its tap to Post FX");
    const auto flattened = freeze::flatten(*p.store, 1, 40);
    check(flattened.ok && db.execAndGet("SELECT count(*) FROM track_inputs WHERE track_id=2 AND source_track_id=1 "
                                        "AND tap='post_fx'").getInt() == 1,
          flattened.error.empty() ? "SC-277: Flatten keeps a Post FX Audio From" : flattened.error.c_str());
}
// SC-331, ADR-0292: Flatten removes every device, the instrument too. A track that hears one of the
// instrument's plug-in outputs would fall silent, and the route would go with the device without a
// word, so Flatten refuses.
void flattenRefusesPluginOutputAudioFrom() {
    Project p;
    auto &db = p.store->db();
    Counts counts;
    auto spec = p.spec();
    spec.tracks = {1};
    spec.endSample = 3000;
    auto prepared = freeze::prepareFreeze(*p.store, render::captureFreezeAudio(*p.store, spec, p.loader(counts)), 0, 100);
    const auto frozen = freeze::commitFreeze(*p.store, prepared, 0);
    if (!frozen.ok)
        throw std::runtime_error(frozen.error);
    const auto routed = OpJournal(*p.store).commit(op("routing.setTrackAudioInput",
        {{"id", 2}, {"source", 1}, {"tap", "plugin_output"}, {"device", 2}, {"output", 1}}));
    check(routed.ok, ("SC-331: a track hears the frozen track's plug-in output: " + routed.error).c_str());
    const auto state = digestProject(*p.store).text;
    const auto refused = freeze::flatten(*p.store, 1, 40);
    check(!refused.ok && refused.error.find("plug-in output") != std::string::npos &&
              digestProject(*p.store).text == state &&
              db.execAndGet("SELECT count(*) FROM track_inputs WHERE track_id=2 AND source_device_id=2").getInt() == 1,
          "SC-331: Flatten refuses while another track hears a plug-in output, and keeps the route");
    const auto cleared = OpJournal(*p.store).commit(op("routing.setTrackAudioInput", {{"id", 2}}));
    check(cleared.ok, ("SC-331: the listener clears its Audio From: " + cleared.error).c_str());
    const auto flattened = freeze::flatten(*p.store, 1, 40);
    check(flattened.ok, flattened.error.empty() ? "SC-331: Flatten goes on once nothing hears the plug-in output"
                                                : flattened.error.c_str());
}
// SC-628, SC-277: where a frozen track's sound goes after its mixer is not in its render, and a
// frozen track hears no Audio From but a plug-in output. Live 12 leaves this routing editable.
void frozenRoutingStaysLive() {
    Project p;
    auto &db = p.store->db();
    Counts counts;
    auto prepared = freeze::prepareFreeze(*p.store, capture(p, counts), 0, 100);
    const auto frozen = freeze::commitFreeze(*p.store, prepared, 0);
    if (!frozen.ok)
        throw std::runtime_error(frozen.error);
    const auto current = [&] {
        for (const std::int64_t track : {1, 2}) {
            freeze::FingerprintSpec spec;
            spec.root = track;
            const auto row = detail::captureRow(db, "frozen_renders", "track_id", track);
            if (!row || freeze::state(db, track).at("frozen") != 1 ||
                freeze::cacheMatch(*row, freeze::fingerprint(*p.store, spec)) != freeze::CacheMatch::Current)
                return false;
        }
        return freeze::staleVolumeTracks(*p.store).empty();
    };
    const auto mode = [&] {
        return db.execAndGet("SELECT coalesce((SELECT mode||coalesce(':'||output_ref,'') FROM track_outputs "
                             "WHERE track_id=1),'normal')").getString();
    };
    const auto input = [&] {
        return db.execAndGet("SELECT coalesce((SELECT source_track_id||':'||tap FROM track_inputs "
                             "WHERE track_id=2),'none')").getString();
    };
    check(current(), "both tracks start frozen and current");
    History history(*p.store);
    const auto edit = [&](const char *type, Payload payload, const std::string &after, bool output,
                          const char *message) {
        const auto before = output ? mode() : input();
        const auto result = OpJournal(*p.store).commit(op(type, std::move(payload)));
        const auto now = [&] { return output ? mode() : input(); };
        check(result.ok && now() == after && current(), (std::string(message) + ": " + result.error).c_str());
        check(history.undo().ok && now() == before && current(),
              (std::string(message) + ", and Undo keeps the track frozen").c_str());
        check(history.redo().ok && now() == after && current(),
              (std::string(message) + ", and Redo keeps the track frozen").c_str());
    };
    edit("routing.setTrackAudioOutputMode", {{"id", 1}, {"mode", "sends_only"}}, "sends_only", true,
         "Audio To Sends Only on a frozen track");
    edit("routing.setTrackAudioOutputMode", {{"id", 1}, {"mode", "ext_out"}, {"ref", "ext:stereo:3"}},
         "ext_out:ext:stereo:3", true, "Audio To Ext. Out on a frozen track");
    edit("routing.setTrackAudioOutputMode", {{"id", 1}, {"mode", "ext_out"}, {"ref", "ext:stereo:2"}},
         "ext_out:ext:stereo:2", true, "a frozen track's Ext. Out channel");
    edit("routing.setTrackAudioOutputMode", {{"id", 1}, {"mode", "normal"}}, "normal", true,
         "a frozen track's Audio To back to Normal");
    edit("routing.setTrackAudioInput", {{"id", 2}, {"source", 1}, {"tap", "post_fx"}}, "1:post_fx", false,
         "Audio From on a frozen audio track");
    // A plug-in output feed is rendered into the freeze (ADR-0292), so it still changes the cache.
    freeze::FingerprintSpec heard;
    heard.root = 2;
    const auto before = freeze::fingerprint(*p.store, heard).hash;
    db.exec("SAVEPOINT plugin_feed;DELETE FROM track_inputs WHERE track_id=2;"
            "INSERT INTO track_inputs VALUES(2,1,'plugin_output',2,1)");
    check(freeze::fingerprint(*p.store, heard).hash != before,
          "an Audio From plug-in output still changes what the freeze holds");
    db.exec("ROLLBACK TO plugin_feed;RELEASE plugin_feed");
}
// ADR-0292, SC-331: a frozen track that hears another track's plug-in output holds that output, which
// leaves the plug-in before the source's fader, pan and Audio To. Those stay live on the source, and a
// fader move there leaves the song editable. The source's devices are still in the freeze.
void pluginSourceStaysLive() {
    Project p;
    auto &db = p.store->db();
    Counts counts;
    // Track 3 plays into the source track after its own mixer, so its fader is in what the freeze holds.
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(3,'audio','Into Source',3);"
            "INSERT INTO mixer_strip(track_id) VALUES(3);"
            "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES(40,'track',3,'track',1,'main')");
    if (!OpJournal(*p.store).commit(op("routing.setTrackAudioInput",
                                       {{"id", 2}, {"source", 1}, {"tap", "plugin_output"}, {"device", 2}, {"output", 1}}))
             .ok)
        throw std::runtime_error("plug-in output Audio From fixture");
    auto spec = p.spec();
    spec.tracks = {2};
    spec.endSample = 3000;
    auto captured = render::captureFreezeAudio(*p.store, spec, p.loader(counts));
    if (!captured.ready())
        throw std::runtime_error("plug-in output capture: " + captured.error());
    auto prepared = freeze::prepareFreeze(*p.store, captured, 0, 100);
    if (!prepared.ready())
        throw std::runtime_error("plug-in output freeze: " + prepared.error());
    const auto frozen = freeze::commitFreeze(*p.store, prepared, 0);
    if (!frozen.ok)
        throw std::runtime_error(frozen.error);
    check(freeze::state(db, 1).at("frozen") == 0 && freeze::state(db, 2).at("frozen") == 1,
          "ADR-0292: only the listening track is frozen");
    freeze::FingerprintSpec heard;
    heard.root = 2;
    const auto current = [&] {
        const auto row = detail::captureRow(db, "frozen_renders", "track_id", 2);
        return row && freeze::cacheMatch(*row, freeze::fingerprint(*p.store, heard)) == freeze::CacheMatch::Current;
    };
    check(current(), "the listening track starts frozen and current");
    History history(*p.store);
    const auto mode = [&] {
        return db.execAndGet("SELECT coalesce((SELECT mode||coalesce(':'||output_ref,'') FROM track_outputs "
                             "WHERE track_id=1),'normal')").getString();
    };
    for (const auto &[payload, after, message] :
         {std::tuple{Payload{{"id", 1}, {"mode", "sends_only"}}, std::string("sends_only"),
                     "Audio To Sends Only on a plug-in output source"},
          std::tuple{Payload{{"id", 1}, {"mode", "ext_out"}, {"ref", "ext:stereo:3"}}, std::string("ext_out:ext:stereo:3"),
                     "Audio To Ext. Out on a plug-in output source"}}) {
        const auto result = OpJournal(*p.store).commit(op("routing.setTrackAudioOutputMode", payload));
        check(result.ok && mode() == after && current(), (std::string(message) + ": " + result.error).c_str());
        check(history.undo().ok && mode() == "normal" && current(),
              (std::string(message) + ", and Undo keeps the freeze current").c_str());
        check(history.redo().ok && mode() == after && current(),
              (std::string(message) + ", and Redo keeps the freeze current").c_str());
        const auto normal = OpJournal(*p.store).commit(op("routing.setTrackAudioOutputMode", {{"id", 1}, {"mode", "normal"}}));
        check(normal.ok && mode() == "normal" && current(),
              ("the source's Audio To back to Normal: " + normal.error).c_str());
    }
    // The source's fader, pan, mute and split pan are after the plug-in.
    for (const auto &request : {op("mixer.setVolume", {{"id", 1}, {"db", -12.0}}), op("mixer.setPan", {{"id", 1}, {"pan", 0.5}}),
                                op("track.setMute", {{"id", 1}, {"muted", true}}),
                                op("mixer.setPanMode", {{"id", 1}, {"mode", "split"}})}) {
        const auto moved = OpJournal(*p.store).commit(request);
        check(moved.ok && current(), (request.opType + " on a plug-in output source keeps the freeze current: " +
                                      moved.error).c_str());
    }
    const auto later = OpJournal(*p.store).commit(op("routing.setTrackAudioOutputMode", {{"id", 2}, {"mode", "sends_only"}}));
    check(later.ok && current(), ("after a fader move on the source, the song stays editable: " + later.error).c_str());
    check(history.undo().ok, "Undo of the later edit");
    // A fader the freeze hears through the source's devices is refused with a sentence, and the
    // song stays editable after it.
    const auto key = OpJournal(*p.store).commit(op("mixer.setVolume", {{"id", 3}, {"db", -12.0}}));
    check(!key.ok && key.error.find("frozen source changed") != std::string::npos && current(),
          "a fader the freeze hears through the source's devices is refused");
    const auto after = OpJournal(*p.store).commit(op("routing.setTrackAudioOutputMode", {{"id", 2}, {"mode", "ext_out"}, {"ref", "ext:stereo:1"}}));
    check(after.ok && current(), ("after a refused fader, the song stays editable: " + after.error).c_str());
    check(history.undo().ok, "Undo of the frozen track's Ext. Out");
    db.exec("SAVEPOINT vca;INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(5,'vca','VCA',4);"
            "INSERT INTO mixer_strip(track_id,volume_db) VALUES(5,-6);UPDATE mixer_strip SET vca_group_id=5 WHERE track_id=1");
    check(current(), "a VCA on the plug-in output source moves only its fader");
    db.exec("ROLLBACK TO vca;RELEASE vca");
    db.exec("SAVEPOINT into_source;INSERT INTO track_outputs VALUES(3,'sends_only',NULL)");
    check(!current(),
          "Sends Only on a track that plays into the source changes what the freeze holds");
    db.exec("ROLLBACK TO into_source;RELEASE into_source");
    // The plug-in itself is in the freeze.
    const auto device = OpJournal(*p.store).commit(op("device.setEnabled", {{"id", 2}, {"enabled", false}}));
    check(!device.ok && device.error.find("frozen source changed") != std::string::npos,
          "a change to the source's plug-in is refused while the freeze holds its output");
    const auto before = freeze::fingerprint(*p.store, heard).hash;
    db.exec("SAVEPOINT plugin_state;UPDATE devices SET name='Renamed' WHERE id=2;");
    check(freeze::fingerprint(*p.store, heard).hash == before, "a device name is not in the freeze");
    db.exec("INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES('other',x'02',1);"
            "UPDATE plugin_state SET state_hash='other' WHERE device_id=2");
    check(freeze::fingerprint(*p.store, heard).hash != before, "the source plug-in's state is in the freeze");
    db.exec("ROLLBACK TO plugin_state;RELEASE plugin_state");
}
void flattenMidiTrackDropsMidiTakes(bool bounce) {
    Project p;
    auto &db = p.store->db();
    db.exec("INSERT INTO lanes(id,track_id,ord,name,kind) VALUES"
            "(20,1,0,'Audio Take','take'),(21,1,1,'MIDI Take','take'),(24,1,2,'Spare','take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) "
            "VALUES(20,1,20,'audio',1,0,62500000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(20,1,0,3000);"
            "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ticks,length_ticks,name) "
            "VALUES(21,1,21,'midi',0,0,5765760,'MIDI Take Clip'),"
            "(25,1,20,'midi',0,0,5765760,'Mixed Lane');"
            "INSERT INTO scenes(id,ord,name) VALUES(50,0,'Scene 1');"
            "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ticks,length_ticks,name) "
            "VALUES(23,1,NULL,'midi',0,0,5765760,'Slot MIDI Clip');"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(1,50,23,1);"
            "INSERT INTO clip_launch(clip_id,launch_mode) VALUES(23,1);");
    if (!OpJournal(*p.store).commit(op("note.insert",
            {{"clip", 21}, {"note", 1}, {"start", 0}, {"dur", 120120}, {"key", 60}})).ok)
        throw std::runtime_error("seed MIDI take clip note");

    Counts counts;
    auto spec = p.spec();
    spec.tracks = {1};
    spec.endSample = 3000;
    if (!bounce) {
        const auto capture = render::captureFreezeAudio(*p.store, spec, p.loader(counts));
        auto prepared = freeze::prepareFreeze(*p.store, capture, 0, 100);
        const bool frozen = prepared.ready() && freeze::commitFreeze(*p.store, prepared, 0).ok;
        check(frozen, prepared.ready() ? "freeze track with takes and Session clips" : prepared.error().c_str());
        if (!frozen)
            return;
    }
    const auto before = digestProject(*p.store).text;
    CommitResult conversion;
    if (bounce) {
        clip_edit::InPlaceBounceOptions options;
        options.sourceTrack = 1;
        options.clipId = 40;
        options.mediaId = 60;
        options.replaceDevices = true;
        options.job.beginSample = 0;
        options.job.endSample = spec.endSample;
        options.job.session = spec.session;
        options.job.encoding.format = audio::WavFormat::Float32;
        auto prepared = clip_edit::prepareBounceInPlace(*p.store, options, p.loader(counts));
        if (!prepared.ready()) {
            check(false, prepared.error().c_str());
            return;
        }
        conversion = clip_edit::commitTrackBounce(*p.store, prepared, 0);
    } else {
        conversion = freeze::flatten(*p.store, 1, 40);
    }
    check(conversion.ok, conversion.ok ? "convert the MIDI track to audio" : conversion.error.c_str());
    if (!conversion.ok)
        return;
    check(db.execAndGet("SELECT kind FROM tracks WHERE id=1").getString() == "audio" &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=1 AND kind='midi'").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM lanes WHERE id IN(20,24)").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM lanes WHERE id=21").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM clip_slots WHERE track_id=1 AND scene_id=50 AND clip_id IS NULL").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clip_launch WHERE clip_id=23").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=20 AND lane_id=20 AND kind='audio'").getInt() == 1,
          "conversion removes MIDI takes and slots, retaining audio takes and unrelated empty lanes");

    auto refreeze = render::captureFreezeAudio(*p.store, spec, p.loader(counts));
    auto preparedAgain = freeze::prepareFreeze(*p.store, std::move(refreeze), 0, 200);
    check(preparedAgain.ready(), preparedAgain.ready() ? "flattened audio track can still be frozen again"
                                                       : preparedAgain.error().c_str());

    const auto after = digestProject(*p.store).text;
    History history(*p.store);
    check(history.undo().ok && digestProject(*p.store).text == before &&
              db.execAndGet("SELECT count(*) FROM clips WHERE id=21 AND lane_id=21 AND kind='midi'").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clip_slots WHERE track_id=1 AND scene_id=50 AND clip_id=23").getInt() == 1,
          "one Undo restores the original MIDI track, MIDI take lane, clip and Session slot");
    check(history.redo().ok && digestProject(*p.store).text == after,
          "one Redo reapplies the audio conversion cleanly");

    if (bounce)
        return;
    // Guard prepareTakeToMain directly against a mismatched-kind take clip on an audio track.
    db.exec("INSERT INTO lanes(id,track_id,ord,name,kind) VALUES(22,2,0,'Foreign MIDI Take','take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ticks,length_ticks) "
            "VALUES(22,2,22,'midi',0,0,5765760)");
    const auto compRefused = clip_edit::prepareTakeToMain(*p.store, 2, 22, {0, 0}, {0, 5765760}, 48000);
    check(!compRefused.ok && compRefused.error.find("track kind") != std::string::npos,
          compRefused.ok ? "refuse a MIDI take on an audio track" : compRefused.error.c_str());
    const auto comp = clip_edit::prepareTakeToMain(*p.store, 1, 20, {1, 0}, {1, 62500000}, 48000);
    check(comp.ok, comp.ok ? "the preserved audio take can be copied to Main" : comp.error.c_str());
}
void recovery() {
    Project p;
    Counts counts;
    const auto raw = capture(p, counts);
    auto prepared = freeze::prepareFreeze(*p.store, raw, 0, 100);
    check(prepared.ready(), prepared.error().c_str());
    p.store->db().exec(
        "CREATE TABLE late_failure(id INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED)");
    CommitOptions options;
    options.beforeCommit = [](SQLite::Database &db, std::int64_t, std::string &) {
        db.exec("INSERT INTO late_failure VALUES(999)");
        return true;
    };
    check(!freeze::commitFreeze(*p.store, prepared, 0, options).ok && freeze::renders(p.store->db()).empty(),
          "late deferred SQL failure rolls back all native rows");
    bool noPublic = true;
    for (const auto &file : fs::directory_iterator(p.root.path()))
        if (file.path().filename().string().starts_with("freeze-"))
            noPublic = false;
    check(noPublic && fs::exists(raw.streams()[0].postFx),
          "late failure removes only newly published files and keeps private renders");
    check(freeze::commitFreeze(*p.store, prepared, 0).ok, "same prepared job retries after late SQL failure");
    check(History(*p.store).undo().ok, "undo leaves successful published assets pooled");
    auto reused = freeze::prepareFreeze(*p.store, raw, 0, 200);
    check(reused.ready() && freeze::commitFreeze(*p.store, reused, 0).ok,
          "identical cache safely reuses prior immutable files after undo");
}
void warmSession() {
    Project p;
    p.store->db().exec("INSERT INTO lanes(id,track_id,name) VALUES(20,1,'Earlier Take');"
                       "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) "
                       "VALUES(20,1,20,'audio',1,0,50000000);"
                       "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
                       "VALUES(20,1,600,2400)");
    Counts live, rendered;
    engine::Session session;
    check(session.load(*p.store, p.loader(live), p.spec().session), "original live devices load");
    auto *original = session.instanceFor(2);
    session.transport().play();
    session.clips()->prime();
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    session.process({outputs, nullptr, 2, 0, 64, 0});
    check(session.auditionTakeLane(*p.store, 1, 20) && session.auditionedTakeLane(1) == 20,
          "the live source can audition an earlier take before its track is frozen");
    auto raw = capture(p, rendered);
    auto prepared = freeze::prepareFreeze(*p.store, raw, 0, 100);
    check(prepared.ready() && freeze::commitFreeze(*p.store, prepared, 0).ok,
          "freeze is captured independently of a live session");
    check(!session.refresh(*p.store) && session.error().find("stop playback") != std::string::npos,
          "cache topology refuses a running transport before changing source generations");
    session.transport().play(false);
    session.process({outputs, nullptr, 2, 0, 64, 0});
    check(session.refresh(*p.store) && session.problems().empty(),
          "stopped refresh parks devices without missing-device diagnostics");
    check(!session.auditionedTakeLane(1) && !session.auditionTakeLane(*p.store, 1, 20) &&
              session.auditionTakeLane(*p.store, 1, 0),
          "freeze clears live audition and keeps the rendered comp as its main source");
    const auto frames = live.frames;
    check(heard(session, 0.25f) && live.frames == frames,
          "the frozen PCM comes from the comp and parked devices process zero frames");
    session.transport().play(false);
    session.process({outputs, nullptr, 2, 0, 64, 0});
    check(OpJournal(*p.store).commit(op("mixer.setVolume", {{"id", 1}, {"db", -6.0}})).ok &&
              session.refresh(*p.store),
          "live frozen fader rebuild succeeds");
    // Let the existing mixer smoothing settle during stopped callbacks.
    for (unsigned i = 0; i < 8; ++i)
        session.process({outputs, nullptr, 2, 0, 64, 0});
    session.transport().locate(0);
    session.transport().play();
    session.clips()->prime();
    session.process({outputs, nullptr, 2, 0, 64, 0});
    auto endpoint = session.offlineTapOutput(1, engine::Tap::PostFader);
    engine::AudioIo copy;
    copy.out = outputs;
    copy.numOut = 2;
    copy.frames = 64;
    bool scaled = endpoint && session.graph().currentGraph()->copyNodeOutput(endpoint->node, copy);
    const auto gain = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
    for (unsigned i = 0; i < 64; ++i)
        scaled = scaled && std::abs(left[i] - 0.25f * gain * signal(i, 0)) < 1e-6f;
    check(scaled && live.frames == frames,
          "actual cached wet fader output changes without waking parked DSP");
    const std::array<std::int64_t, 2> ids{1, 2};
    check(freeze::unfreeze(*p.store, ids).ok, "warm original state unfreezes");
    check(!session.refresh(*p.store), "unfreeze topology also requires stopped playback");
    session.transport().play(false);
    session.process({outputs, nullptr, 2, 0, 64, 0});
    check(session.refresh(*p.store) && live.loads == 6 && session.instanceFor(2) != original,
          "unfreeze restores fresh instances from preserved state instead of resuming stale voices/history");
    check(!session.auditionedTakeLane(1) && session.auditionTakeLane(*p.store, 1, 20),
          "the preserved take is auditionable again after unfreeze");
}
void finalizingProgress() {
    Project p;
    Counts counts;
    auto spec = p.spec();
    spec.endSample = 24000;
    render::Control control;
    control.heavyJob = render::tryStartHeavyJob("Freeze Track", render::HeavyJobPlayback::unrestricted);
    const auto raw = render::captureFreezeAudio(*p.store, spec, p.loader(counts), control);
    check(raw.ready() && control.heavyJob && control.heavyJob->status().phase == render::HeavyJobPhase::finalizing,
          "DF-E132: the capture enters finalizing");
    if (!raw.ready() || !control.heavyJob) return;
    // Fail the second tap deterministically. A single update at completion cannot pass.
    fs::remove(raw.streams().front().postFx);
    const auto partial = freeze::prepareFreeze(*p.store, raw, 0, 100);
    const auto fraction = control.heavyJob->status().fraction;
    check(!partial.ready() && fraction > 0 && fraction < 1,
          "DF-E132: finishing the first private WAV advances progress before the second tap");
    const auto &first = raw.streams().front().preFx;
    std::uintmax_t hashed = 0;
    const auto stopped = media::blake3File(first, raw.stopToken(), [&](std::uintmax_t bytes) {
        hashed = bytes;
        control.heavyJob->requestStop();
    });
    check(stopped.error == media::HashError::cancelled && hashed > 0 && hashed < fs::file_size(first),
          "DF-E132: Stop during a hash prevents reading the rest of the WAV");
}
void integrity() {
    Project p;
    Counts counts;
    std::stop_source stop;
    auto spec = p.spec();
    spec.endSample = 3000;
    spec.documentGeneration = 42;
    render::Control control;
    control.stop = stop.get_token();
    auto raw = render::captureFreezeAudio(*p.store, spec, p.loader(counts), control);
    check(raw.ready() && !freeze::prepareFreeze(*p.store, raw, 41, 100).ready(),
          "generation is checked before native preparation as well as commit");
    auto prepared = freeze::prepareFreeze(*p.store, raw, 42, 100);
    stop.request_stop();
    check(!raw.ready() && raw.cancelled() && !freeze::commitFreeze(*p.store, prepared, 42).ok,
          "cancellation after rendering still prevents publication and native mutation");
    p.store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(-1,'audio','Negative legacy ID',3)");
    Counts next;
    raw = capture(p, next);
    prepared = freeze::prepareFreeze(*p.store, raw, 0, 100);
    check(prepared.ready() && freeze::commitFreeze(*p.store, prepared, 0).ok, "integrity fixture freezes");
    SQLite::Statement media(p.store->db(), "SELECT m.rel_path FROM frozen_renders f JOIN media_files m ON "
                                           "m.id=f.post_media_id WHERE f.track_id=1");
    if (!media.executeStep())
        throw std::runtime_error("missing cache fixture");
    const auto target = p.root.path() / media::pathFromUtf8(media.getColumn(0).getString());
    engine::Session valid;
    check(valid.load(*p.store, {}, p.spec().session) && valid.problems().empty(),
          "synthetic cache IDs do not collide with real negative track IDs");
    {
        std::vector<float> zeros(6000);
        audio::WavWriter corrupt(target, 48000, 2, audio::WavFormat::Float32);
        corrupt.write(zeros.data(), 3000);
        corrupt.close();
    }
    engine::Session bad;
    check(!bad.load(*p.store, {}, p.spec().session) && bad.error().find("hash mismatch") != std::string::npos,
          "changed cache bytes refuse loading instead of playing a different sound");
    check(History(*p.store).undo().ok,
          "undo retains a previously published target even after external corruption");
    auto retry = freeze::prepareFreeze(*p.store, raw, 0, 200);
    const auto corrupted = media::blake3File(target);
    check(retry.ready() && !freeze::commitFreeze(*p.store, retry, 0).ok &&
              media::blake3File(target).hex == corrupted.hex && fs::exists(raw.streams()[0].postFx),
          "colliding public bytes remain untouched and private render survives for recovery");
}
void schemaInvalidation() {
    Project p;
    Counts counts;
    p.store->db().exec("CREATE TABLE future_source(id INTEGER PRIMARY KEY,track_id INTEGER REFERENCES "
                       "tracks(id) ON DELETE RESTRICT) STRICT;INSERT INTO future_source VALUES(1,1)");
    auto raw = capture(p, counts);
    auto prepared = freeze::prepareFreeze(*p.store, raw, 0, 100);
    check(prepared.ready() && freeze::commitFreeze(*p.store, prepared, 0).ok,
          "future-source schema fixture freezes");
    p.store->db().exec("ALTER TABLE future_source ADD COLUMN tone REAL NOT NULL DEFAULT 1.25");
    check(!OpJournal(*p.store).commit(op("mixer.setVolume", {{"id", 1}, {"db", -6.0}})).ok,
          "DDL without total_changes invalidates the live-control memo through schema_version");
    const std::array<std::int64_t, 1> ids{1};
    check(freeze::unfreeze(*p.store, ids, true).ok,
          "explicit acknowledgement can unfreeze externally changed source metadata");
}

void clipVolumeFreezeStaleness() {
    for (const bool authoredAtCapture : {false, true}) {
        Project project;
        const std::array<clip_volume::Point, 1> points{{{0, -6, 0, {}}}};
        if (authoredAtCapture) {
            const auto initial = OpJournal(*project.store).commit(clip_volume::set(1, points));
            if (!initial.ok) throw std::runtime_error(initial.error);
        }
        Counts counts;
        auto captureSpec = project.spec();
        captureSpec.tracks = {1};
        captureSpec.endSample = 3000;
        const auto captured = render::captureFreezeAudio(*project.store, captureSpec, project.loader(counts));
        auto prepared = freeze::prepareFreeze(*project.store, captured, 0, 100);
        if (!prepared.ready()) throw std::runtime_error(prepared.error());
        const auto frozen = freeze::commitFreeze(*project.store, prepared, 0);
        if (!frozen.ok) throw std::runtime_error(frozen.error);
        const auto prior = engine::SnapshotBuilder::fromStore(*project.store);
        check(prior->findTrack(1) && !prior->findTrack(1)->freezeStale,
              "a fresh clip volume freeze starts with the current fingerprint");

        const auto changed = OpJournal(*project.store).commit(clip_volume::set(1,
            authoredAtCapture ? std::span<const clip_volume::Point>{} : std::span<const clip_volume::Point>(points)));
        if (!changed.ok) throw std::runtime_error(changed.error);
        auto stale = engine::SnapshotBuilder::fromStore(*project.store, *prior);
        check(stale->findTrack(1) && stale->findTrack(1)->frozen && stale->findTrack(1)->freezeStale &&
                  stale->findTrack(1) != prior->findTrack(1),
              authoredAtCapture ? "removing a captured curve makes the versioned freeze stale" :
                                  "adding a curve to a legacy freeze makes it stale");
        const auto header = [](const engine::TrackNode &track) {
            return ui::trackHeaderName(track, 1);
        };
        const auto *freshTrack = prior->findTrack(1);
        const auto *staleTrack = stale->findTrack(1);
        check(freshTrack && staleTrack && header(*freshTrack) == ui::displayName(freshTrack->name, 1) &&
                  header(*staleTrack) == header(*freshTrack) + " stale" && staleTrack->name == freshTrack->name,
              "DF-E96(b): a changed volume curve appends stale to the frozen title without renaming the track");
        const auto guarded = OpJournal(*project.store).commit(op("clip.setGain", {{"id", 1}, {"gain", 6.0}}));
        check(!guarded.ok && OpJournal(*project.store).headSeq() == changed.seqs.back(),
              "a stale freeze still refuses changes to other baked properties");
        check(History(*project.store).undo().ok && freeze::staleVolumeTracks(*project.store).empty(),
              "one undo of the envelope makes the freeze current again");
        check(History(*project.store).redo().ok &&
                  freeze::staleVolumeTracks(*project.store) == std::vector<std::int64_t>{1},
              "one redo reclassifies the same cache as stale without rewriting its metadata");

        const auto projectFile = project.store->path();
        project.store.reset();
        StoreError openError{};
        project.store = Store::open(projectFile, openError);
        if (!project.store) throw std::runtime_error(toString(openError));
        const auto reopened = engine::SnapshotBuilder::fromStore(*project.store);
        check(reopened->findTrack(1) && reopened->findTrack(1)->freezeStale,
              "freeze staleness is derived consistently after reopening the document");

        engine::Session session;
        session.graph().setFadeFrames(0);
        const auto loaded = session.load(*project.store, project.loader(counts), captureSpec.session);
        const auto originalGain = authoredAtCapture ? static_cast<float>(std::pow(10.0, -6.0 / 20)) : 1.0f;
        check(loaded && heard(session, 0.25f * originalGain, originalGain),
              "interactive playback still hears the original frozen cache while the volume edit is stale");
        const std::array<render::Source, 1> unrelated{{{2, engine::OfflineTap::PreFader}}};
        check(loaded && render::offlineAdmissionError(session.model(), unrelated).empty(),
              "an unrelated stem remains eligible to render with a stale freeze elsewhere");
        render::Job exportJob;
        exportJob.project = projectFile;
        exportJob.directory = project.root.path();
        exportJob.endSample = 64;
        exportJob.session = captureSpec.session;
        exportJob.source = {1, engine::OfflineTap::PreFader};
        const auto rejected = render::renderWav(exportJob, project.loader(counts));
        check(rejected.state == render::JobState::Failed && rejected.admissionError.find("stale freeze") != std::string::npos,
              "the actual export runner refuses to emit stale cached PCM");
        check(!freeze::flatten(*project.store, 1, 40).ok, "Flatten refuses a stale freeze cache");

        bool provenanceVerified = false;
        const std::array<std::int64_t, 1> tracks{1};
        const auto unfrozen = freeze::unfreeze(*project.store, tracks, false,
            [&](std::int64_t track, const Payload& identities, std::string&) {
                provenanceVerified = track == 1 && identities.is_array() && identities.size() == 3;
                return provenanceVerified;
            });
        check(unfrozen.ok && provenanceVerified && freeze::staleVolumeTracks(*project.store).empty(),
              "ordinary Unfreeze accepts volume-only changes and still checks the captured device identities");
        check(unfrozen.ok && History(*project.store).undo().ok &&
                  freeze::staleVolumeTracks(*project.store) == std::vector<std::int64_t>{1},
              "one undo of Unfreeze restores the same stale cache");
    }
}

void refusals() {
    Project p;
    Counts counts;
    auto shortCapture = render::captureFreezeAudio(*p.store, p.spec(), p.loader(counts));
    check(shortCapture.ready() && !freeze::prepareFreeze(*p.store, shortCapture, 0, 100).ready(),
          "partial-track range cannot masquerade as whole-track freeze");
    const auto captured = capture(p, counts);
    p.store->db().exec("UPDATE clips SET gain_db=3 WHERE id=1");
    check(!freeze::prepareFreeze(*p.store, captured, 0, 100).ready(),
          "direct source SQL edit without history movement still invalidates captured source");
    p.store->db().exec("UPDATE clips SET gain_db=0 WHERE id=1");
    check(OpJournal(*p.store).commit(op("track.rename", {{"id", 1}, {"name", "New name"}})).ok &&
              !freeze::prepareFreeze(*p.store, captured, 0, 100).ready(),
          "changed history head refuses old document capture");
}

void freezeAfterFolderMove() {
#if !defined(_WIN32)
    Project p;
    const auto old = p.root.path() / "Song", moved = p.root.path() / "Moved";
    fs::create_directory(old);
    if (!p.store->saveAs(old / "Song.adi").ok) throw std::runtime_error("save freeze fixture");
    Counts counts;
    fs::rename(old, moved);
    check(!capture(p, counts).ready() && !fs::exists(old), "freeze refuses a missing project folder");
    fs::create_directory(old);
    {
        const auto late = capture(p, counts);
        if (late.ready()) {
            auto edit = freeze::prepareFreeze(*p.store, late, 0, 100);
            check(!edit.ready() || !freeze::commitFreeze(*p.store, edit, 0).ok,
                  "a new Freeze cannot attach to an unrelated replacement folder");
        }
    }
    if (!fs::is_empty(old)) return;
    fs::remove(old);
    fs::rename(moved, old);
    const auto audio = capture(p, counts);
    auto prepared = freeze::prepareFreeze(*p.store, audio, 0, 100);
    check(prepared.ready(), "a freeze prepares before the folder moves");
    if (!prepared.ready()) return;
    fs::rename(old, moved);
    fs::create_directory(old);
    check(!freeze::commitFreeze(*p.store, prepared, 0).ok && fs::is_empty(old),
          "Freeze cannot publish to a replacement folder after a move");
    if (fs::is_empty(old)) {
        fs::remove(old);
        fs::rename(moved, old);
    }
#endif
}

void frozenPreFxSidechain() {
    Project p;
    auto &db = p.store->db();
    db.exec("UPDATE clips SET muted=1 WHERE track_id=2;"
            "INSERT INTO plugin_refs(id,format,uid,name,version,subtype) "
            "VALUES(4,'vst3','test.key','Key Target','stored-version','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(2,2);"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(4,2,0,4,'Key Target');");
    const auto route = OpJournal(*p.store).commit(op("routing.connect",
        {{"id", 31}, {"srcKind", "track"}, {"src", 1}, {"dstKind", "device"}, {"dst", 4},
         {"kind", "sidechain"}, {"keyTap", "pre_fx"}}));
    check(route.ok, "connect a Pre FX sidechain from Track 1 to Track 2's device");
    if (!route.ok)
        return;

    struct Observation {
        std::array<std::array<float, 64>, 2> key{};
        int frames = 0;
    } observation;
    struct KeyProbe final : device::DeviceInstance {
        device::DeviceIdentity id_{"vst3", "test.key", "Key Target", "ADI", "runtime-4"};
        Observation &observed;
        explicit KeyProbe(Observation &state) : observed(state) {}
        const device::DeviceIdentity &identity() const noexcept override { return id_; }
        bool loaded() const noexcept override { return true; }
        std::int32_t sidechainInputChannels() const noexcept override { return 2; }
        void process(const engine::NodeIo &io) noexcept override {
            if (io.sidechain && io.channels == 2 && io.frames > 0 && io.blockOffset >= 0 &&
                io.frames <= 64 && io.blockOffset <= 64 - io.frames && io.sidechain[0] && io.sidechain[1]) {
                for (std::size_t channel = 0; channel < observed.key.size(); ++channel)
                    std::copy_n(io.sidechain[channel] + io.blockOffset, io.frames,
                                observed.key[channel].data() + io.blockOffset);
                observed.frames += io.frames;
            }
            for (int c = 0; c < io.channels; ++c)
                if (io.in && io.in[c] && io.out && io.out[c])
                    std::copy_n(io.in[c] + io.blockOffset, io.frames, io.out[c] + io.blockOffset);
        }
    };

    Counts counts;
    auto loader = [&](const engine::DeviceRequest &request, std::string &error) -> std::unique_ptr<device::DeviceInstance> {
        if (request.device && request.device->id == 4) {
            return std::make_unique<KeyProbe>(observation);
        }
        return p.loader(counts)(request, error);
    };

    auto spec = p.spec();
    spec.tracks = {1};
    spec.endSample = 3000;
    auto captured = render::captureFreezeAudio(*p.store, spec, loader);
    auto prepared = freeze::prepareFreeze(*p.store, std::move(captured), 0, 100);
    check(prepared.ready(), prepared.ready() ? "prepare Track 1 freeze with outgoing Pre FX sidechain"
                                             : prepared.error().c_str());
    if (!prepared.ready())
        return;
    const auto frozen = freeze::commitFreeze(*p.store, prepared, 0);
    check(frozen.ok, frozen.ok ? "commit Track 1 freeze with outgoing Pre FX sidechain" : frozen.error.c_str());
    if (!frozen.ok)
        return;

    engine::Session session;
    session.graph().setFadeFrames(0);
    const bool loaded = session.load(*p.store, loader, spec.session);
    check(loaded, "load frozen track feeding Pre FX sidechain");
    if (!loaded)
        return;
    std::string routingError;
    check(session.problems().empty() && session.exportBlockingProblems().empty(),
          "frozen Pre FX sidechain leaves zero graph or export-blocking problems");
    const bool valid = session.validateRouting(rows::readModel(*p.store), routingError);
    check(valid,
          routingError.empty() ? "validateRouting accepts frozen Pre FX sidechain" : routingError.c_str());

    session.transport().locate(0);
    session.transport().play();
    check(session.clips() && session.clips()->prime(), "prime frozen Pre FX sidechain playback");
    observation = {};
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    const auto beforeIo = audio::callbackFileIo.load();
    const auto beforeAlloc = callbackAllocations.load();
    {
        audio::CallbackScope mark;
        session.process(io);
    }
    check(audio::callbackFileIo.load() == beforeIo && callbackAllocations.load() == beforeAlloc,
          "frozen Pre FX sidechain playback has no callback file I/O or allocations");
    bool exact = observation.frames == 64;
    for (unsigned c = 0; c < 2; ++c)
        for (unsigned f = 0; f < 64; ++f)
            exact = exact && std::abs(observation.key[c][f] - signal(f, c)) < 1e-5f;
    check(exact, "target receives the complete dry stereo Pre FX block from the frozen track");
}

void mutedMidiDoesNotForward() {
    Project p;
    auto& db=p.store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(3,'midi','Muted MIDI');"
            "INSERT INTO mixer_strip(track_id) VALUES(3);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,muted) "
            "VALUES(3,3,'midi',0,240240,1)");
    if(!OpJournal(*p.store).commit(op("note.insert",
          {{"clip",3},{"note",1},{"start",0},{"dur",120120},{"key",60}})).ok)
        throw std::runtime_error("write forwarded MIDI fixture note");
    auto spec=p.spec();
    spec.tracks.assign(1,3);
    Counts counts;
    const auto muted=render::captureFreezeAudio(*p.store,spec,p.loader(counts));
    const auto prepared=freeze::prepareFreeze(*p.store,muted,0,100);
    check(muted.ready() && prepared.ready(),
          "single-track Freeze accepts muted MIDI without an instrument");

    db.exec("UPDATE clips SET muted=0 WHERE id=3");
    const auto audible=render::captureFreezeAudio(*p.store,spec,p.loader(counts));
    const auto refused=freeze::prepareFreeze(*p.store,audible,0,100);
    check(audible.ready() && !refused.ready() &&
          refused.error().find("forwarded MIDI stream")!=std::string::npos,
          "a playable forwarded note still refuses single-track Freeze");
}
} // namespace
int main() {
    try {
        mainLaneExtentMatrix();
        lifecycle();
        flattenFrozenTrack(0);
        flattenFrozenTrack(750);
        flattenRefusesPreFxAudioFrom();
        flattenRefusesPluginOutputAudioFrom();
        frozenRoutingStaysLive();
        pluginSourceStaysLive();
        flattenMidiTrackDropsMidiTakes(false);
        flattenMidiTrackDropsMidiTakes(true);
        recovery();
        refusals();
        mutedMidiDoesNotForward();
        freezeAfterFolderMove();
        warmSession();
        finalizingProgress();
        integrity();
        schemaInvalidation();
        clipVolumeFreezeStaleness();
        frozenPreFxSidechain();
    } catch (const std::exception &e) {
        check(false, e.what());
    }
    std::printf("freeze commands: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
