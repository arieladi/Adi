#include "adi/digest.hpp"
#include "adi/bounce_commands.hpp"
#include "adi/engine/snapshot.hpp"
#include <algorithm>
#include "adi/freeze_commands.hpp"
#include "adi/freeze_fingerprint.hpp"
#include "adi/freeze_state.hpp"
#include "adi/history.hpp"
#include "adi/audio/decode.hpp"
#include "adi/media/analysis_cache.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/retirement_ledger.hpp"
#include "freeze_fixture.hpp"
#include "replace_operator_new.hpp"
#include <sqlite3.h>
#include <cstdlib>
#include <fstream>
#include <new>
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
        auto independent = p.spec(precision);
        independent.endSample = 3001;
        auto captured = render::captureFreezeAudio(*p.store, independent, p.loader(counts));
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
void keptAudioSurvivesCleanupAndReopen() {
    Project project;
    auto spec = project.spec();
    spec.tracks = {1};
    spec.endSample = 3000;
    {
        // Make the bounced output distinct from either tap and the source.
        project.store->db().exec("UPDATE clips SET gain_db=-6 WHERE id=2");
        clip_edit::InPlaceBounceOptions options;
        options.sourceTrack = 2;
        options.clipId = 20;
        options.mediaId = 40;
        options.replaceDevices = true;
        options.job.endSample = spec.endSample;
        options.job.session = spec.session;
        options.job.encoding.format = audio::WavFormat::Float32;
        options.job.encoding.dither = audio::WavDither::None;
        auto bounce = clip_edit::prepareBounceInPlace(*project.store, options);
        check(bounce.ready(), bounce.error().c_str());
        if (!bounce.ready()) return;
        const auto committed = clip_edit::commitTrackBounce(*project.store, bounce, 0);
        check(committed.ok, committed.error.c_str());
        if (!committed.ok) return;

        Counts counts;
        // Give the kept taps their own bytes even after the authored source is moved away.
        spec.endSample = 3001;
        const auto captured = render::captureFreezeAudio(*project.store, spec, project.loader(counts));
        check(captured.ready() && counts.frames[2] >= 3000, captured.error().c_str());
        if (!captured.ready()) return;
        auto edit = freeze::prepareFreeze(*project.store, captured, 0, 100);
        const auto frozen = freeze::commitFreeze(*project.store, edit, 0);
        check(frozen.ok, edit.ready() ? frozen.error.c_str() : edit.error().c_str());
        if (!frozen.ok) return;
    }

    const auto rows = freeze::renders(project.store->db());
    check(rows.size() == 1 && rows.front().at("track_id") == 1,
          "only the track with the unavailable plug-in is frozen");
    if (rows.size() != 1) return;
    const auto bounced = project.store->db().execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=20").getInt64();
    const std::array ids{rows.front().at("pre_media_id").get<std::int64_t>(),
                         rows.front().at("post_media_id").get<std::int64_t>(), bounced};
    const auto locateKept = [](Store& store, std::int64_t mediaId) {
        std::string error;
        return media::resolveMedia(media::projectFolder(store), media::mediaRow(store.db(), mediaId), error);
    };
    std::array<fs::path, 3> paths;
    std::array<std::string, 3> hashes;
    for (std::size_t index = 0; index < paths.size(); ++index) {
        paths[index] = locateKept(*project.store, ids[index]);
        const auto digest = media::blake3File(paths[index]);
        check(static_cast<bool>(digest), "each kept freeze tap or bounce resolves to verified audio");
        if (!digest) return;
        hashes[index] = digest.hex;
    }
    check(std::set(hashes.begin(), hashes.end()).size() == paths.size(),
          "the kept files represent three different PCM streams");
    const auto collected = project.store->collectAllAndSave();
    check(collected.ok, collected.ok ? "ordinary Collect keeps the active frozen song" : collected.error.c_str());
    for (std::size_t index = 0; index < paths.size(); ++index)
        check(locateKept(*project.store, ids[index]) == paths[index] &&
              media::blake3File(paths[index]).hex == hashes[index],
              "ordinary Collect preserves each kept render's location and bytes");

    const auto source = project.root.path() / "source.wav";
    const auto other = project.root.path() / "original-unavailable.wav";
    const auto projectPath = project.store->path();
    project.store.reset();
    fs::rename(source, other);

    const auto cacheRoot = project.root.path() / "derived";
    media::AnalysisCache analysis(cacheRoot / "analysed");
    audio::DecodeCache decoder(cacheRoot / "decoded", {1024 * 1024, 0});
    const auto encoded = project.root.path() / "decode-input.wav";
    {
        // A 48 kHz mono, 8-bit RIFF PCM file: it requires a real cached decode.
        constexpr std::array<unsigned char, 48> bytes{
            'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,
            1,0,1,0,0x80,0xbb,0,0,0x80,0xbb,0,0,1,0,8,0,
            'd','a','t','a',4,0,0,0,0,64,128,255};
        std::ofstream output(encoded, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        output.close();
        if (!output) throw std::runtime_error("cannot create the decode fixture");
    }
    const auto decoded = decoder.playable(encoded);
    check(decoded != encoded && fs::exists(decoded), "a real decoded cache file exists before Cleanup");
    decoder.release(decoded);
    std::string error;
    const media::AnalysisIdentity analysed{hashes.front(), 48000, 2, static_cast<std::uint64_t>(spec.endSample)};
    check(analysis.update(analysed, "TEST", {1, 0, {std::byte{0x42}}}, error) == media::AnalysisCacheProblem::None &&
              static_cast<bool>(analysis.read(analysed)),
          "a derived analysis for the kept audio hash exists before Cleanup");
    const auto cleared = media::cleanupMediaCache(analysis, decoder, {}, error);
    check(cleared && cleared.filesRemoved == 2 && !fs::exists(decoded) &&
              analysis.read(analysed).problem == media::AnalysisCacheProblem::Missing,
          "the production Cleanup actually clears both derived files");
    for (std::size_t index = 0; index < paths.size(); ++index)
        check(media::blake3File(paths[index]).hex == hashes[index],
              "Cleanup leaves every authoritative freeze or bounce byte unchanged");

    StoreError openError{};
    auto reopened = Store::open(projectPath, openError);
    check(static_cast<bool>(reopened), toString(openError));
    if (!reopened) return;
    for (std::size_t index = 0; index < paths.size(); ++index)
        check(locateKept(*reopened, ids[index]) == paths[index],
              "the new Store resolves the same kept render bytes");
    engine::Session session;
    int requested = 0;
    const auto missing = [&](const engine::DeviceRequest&, std::string& why) {
        ++requested;
        why = "test plug-in unavailable";
        return std::unique_ptr<device::DeviceInstance>{};
    };
    const auto loaded = session.load(*reopened, missing, spec.session);
    check(loaded && requested == 0 && session.entryCount() == 0 && session.problems().empty(),
          "a fresh Store and Session play the frozen track without its plug-in or original WAV");
    check(loaded && heard(session, 0.25f), "the reopened frozen track produces its original wet and dry PCM");
}

clip_edit::TrackBounce prepareDistinctTrackBounce(Project& project) {
    project.store->db().exec("UPDATE clips SET gain_db=-6 WHERE id=2");
    clip_edit::InPlaceBounceOptions options;
    options.sourceTrack = 2;
    options.clipId = 20;
    options.mediaId = 40;
    options.replaceDevices = true;
    options.job.endSample = 3000;
    options.job.session = project.spec().session;
    options.job.encoding.format = audio::WavFormat::Float32;
    options.job.encoding.dither = audio::WavDither::None;
    auto bounce = clip_edit::prepareBounceInPlace(*project.store, options);
    if (!bounce.ready()) throw std::runtime_error(bounce.error());
    return bounce;
}

void bounceDoesNotPublishThroughRedirectedAudioDirectory() {
    Project project;
    auto bounce = prepareDistinctTrackBounce(project);
    const auto ledger = media::MediaRetirementLedger::forStore("test.bounce.redirected_audio", *project.store);
    const auto record = [&](SQLite::Database& db, const clip_edit::MaterialPublication& publication) {
        if (!ledger.recordPublication(db, {{publication.relativePath, publication.blake3}, publication.revision},
                                      publication.delivery))
            throw std::runtime_error("bounce publisher receipt mismatch");
    };
    const auto projectFolder = media::projectFolder(*project.store);
    const auto audioFolder = projectFolder / "audio";
    const auto safekeeping = projectFolder / "original-audio";
    test::TempDirectory outside{"freeze_capture", "different-song"};
    const auto head = OpJournal(*project.store).headSeq();
    fs::rename(audioFolder, safekeeping);
    std::error_code symlinkError;
    fs::create_directory_symlink(outside.path(), audioFolder, symlinkError);
    if (symlinkError) {
        fs::rename(safekeeping, audioFolder);
        return;
    }
    const auto refused = clip_edit::commitTrackBounce(*project.store, bounce, 0, Actor::User, record);
    check(!refused.ok && OpJournal(*project.store).headSeq() == head &&
              fs::is_empty(outside.path()) && ledger.load(project.store->db()).owned.empty(),
          "Bounce refuses a replaced audio directory before saving or enrolling bytes outside the song");
    fs::remove(audioFolder);
    fs::rename(safekeeping, audioFolder);
    const auto retried = clip_edit::commitTrackBounce(*project.store, bounce, 0, Actor::User, record);
    const std::size_t expectedClaims = media::syncPublishedDirectory(audioFolder) ? 0U : 1U;
    check(retried.ok && fs::is_regular_file(audioFolder / "bounce.wav") &&
              ledger.load(project.store->db()).owned.size() == expectedClaims,
          "the same Bounce can commit its verified kept audio after the directory is restored");
}

void recipeReuseProcessesZeroFrames() {
    Project project;
    auto spec = project.spec();
    spec.tracks = {1};
    spec.endSample = 3000;
    auto memo = std::make_shared<render::FreezeRecipeMemo>();
    Counts firstCounts;
    std::string postHash;
    fs::path keptPost;
    std::error_code identityError;
    std::optional<media::FileIdentity> postIdentity;
    {
        const auto first = render::captureFreezeAudio(*project.store, spec, project.loader(firstCounts), {}, memo);
        check(first.ready() && !first.reusedKeptWavs() && firstCounts.frames[2] != 0,
              "fresh capture processes plug-in DSP");
        if (!first.ready()) return;
        const auto key = render::freezeRecipeKey(spec, first.streams());
        auto otherSpec = spec;
        ++otherSpec.endSample;
        check(render::freezeRecipeKey(otherSpec, first.streams()) != key,
              "the requested range changes the typed recipe key");
        otherSpec = spec;
        otherSpec.format = audio::WavFormat::Pcm24;
        check(render::freezeRecipeKey(otherSpec, first.streams()) != key,
              "the output encoding changes the typed recipe key");
        auto otherStreams = first.streams();
        otherStreams.front().source.devices.back().identity.version = "different installed plug-in";
        check(render::freezeRecipeKey(spec, otherStreams) != key,
              "the loaded plug-in identity changes the typed recipe key");
        auto edit = freeze::prepareFreeze(*project.store, first, 0, 100);
        const auto committed = freeze::commitFreeze(*project.store, edit, 0);
        check(committed.ok, committed.error.c_str());
        if (!committed.ok) return;
        const auto row = freeze::renders(project.store->db()).front();
        const auto mediaRow = media::mediaRow(project.store->db(), row.at("post_media_id").get<std::int64_t>());
        std::string why;
        keptPost = media::resolveMedia(media::projectFolder(*project.store), mediaRow, why);
        postHash = mediaRow.at("hash_blake3").get<std::string>();
        postIdentity = media::readFileIdentity(keptPost, identityError);
        check(postIdentity.has_value(), "the first successful commit publishes its wet render");
    }
    const std::array<std::int64_t, 1> tracks{1};
    check(freeze::unfreeze(*project.store, tracks).ok, "one exact same recipe can be captured after unfreeze");
    project.store->db().exec("UPDATE tracks SET name='Renamed' WHERE id=1;"
                             "UPDATE mixer_strip SET volume_db=-3 WHERE track_id=1;");
    Counts secondCounts;
    const auto second = render::captureFreezeAudio(*project.store, spec, project.loader(secondCounts), {}, memo);
    std::printf("Audio FX processed %llu frames on first capture and %llu on identical second capture\n",
                static_cast<unsigned long long>(firstCounts.frames[2]),
                static_cast<unsigned long long>(secondCounts.frames[2]));
    check(second.ready() && second.reusedKeptWavs() && secondCounts.frames == Counts{}.frames,
          "the same recipe after a rename/root fader change processes zero DSP frames");
    if (!second.ready()) return;
    auto refreeze = freeze::prepareFreeze(*project.store, second, 0, 200);
    const auto committed = freeze::commitFreeze(*project.store, refreeze, 0);
    check(committed.ok && media::readFileIdentity(keptPost, identityError) == postIdentity &&
              media::blake3File(keptPost).hex == postHash,
          "committing a hit preserves the first publication's file identity and bytes");
    if (!committed.ok || !postIdentity) return;
    check(freeze::unfreeze(*project.store, tracks).ok, "the reused render can be unfrozen again");
    {
        std::ofstream corrupt(keptPost, std::ios::binary | std::ios::trunc);
        corrupt << "test changed the kept file";
    }
    const auto changedHash = media::blake3File(keptPost).hex;
    Counts afterChange;
    const auto replacement = render::captureFreezeAudio(*project.store, spec, project.loader(afterChange), {}, memo);
    check(replacement.ready() && !replacement.reusedKeptWavs() && afterChange.frames[2] > 0 &&
              changedHash != postHash && media::blake3File(keptPost).hex == changedHash,
          "a corrupt kept tap causes a new capture without changing or deleting that tap");
}

void flattenFrozenTrack() {
    Project p;
    auto &db = p.store->db();
    db.exec("UPDATE clips SET name='Original Clip' WHERE id=1;"
            "UPDATE mixer_strip SET input_gain_db=6,volume_db=-9,pan=0.25 WHERE track_id=1;"
            "INSERT INTO lanes(id,track_id,name) VALUES(20,1,'Earlier Take');"
            "INSERT INTO clips(id,track_id,lane_id,kind,time_base,pos_ns,length_ns) "
            "VALUES(20,1,20,'audio',1,0,62500000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(20,1,0,3000)");
    const auto route = OpJournal(*p.store).commit(op("routing.connect", {{"id", 30}, {"srcKind", "track"},
        {"src", 1}, {"dstKind", "track"}, {"dst", 9}, {"kind", "main"}}));
    if (!route.ok)
        throw std::runtime_error(route.error);
    check(!freeze::flatten(*p.store, 1, 40).ok, "SC-86: Flatten refuses an unfrozen track");
    Counts counts;
    auto prepared = freeze::prepareFreeze(*p.store, capture(p, counts), 0, 100);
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
    check(db.execAndGet("SELECT kind FROM tracks WHERE id=1").getString() == "audio" &&
              freeze::state(db, 1).at("frozen") == 0 &&
              db.execAndGet("SELECT count(*) FROM devices").getInt() == 0,
          "SC-86: the frozen MIDI track becomes audio and its devices are removed");
    check(db.execAndGet("SELECT (input_gain_db=0 AND volume_db=-9 AND pan=0.25) "
                       "FROM mixer_strip WHERE track_id=1").getInt() == 1 &&
              db.execAndGet("SELECT monitor_mode FROM tracks WHERE id=1").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM routing WHERE id=30 AND src_id=1 AND dst_id=9").getInt() == 1,
          "SC-86: Flatten keeps the mixer and routing while clearing baked input gain and input-only monitoring");
    check(db.execAndGet("SELECT count(*) FROM clips WHERE track_id=1 AND lane_id IS NULL").getInt() == 1 &&
              db.execAndGet("SELECT name FROM clips WHERE id=40").getString() == "Original Clip" &&
              db.execAndGet("SELECT (time_base=1 AND pos_ns=0 AND length_ns=62500000) "
                            "FROM clips WHERE id=40").getInt() == 1 &&
              db.execAndGet("SELECT (src_start_frames=0 AND src_len_frames=3000 AND warp_enabled=0) "
                            "FROM audio_clips WHERE clip_id=40").getInt() == 1 &&
              db.execAndGet("SELECT media_id FROM audio_clips WHERE clip_id=40").getInt64() == cached &&
              db.execAndGet("SELECT lane_id FROM clips WHERE id=20").getInt() == 20,
          "SC-86: the wet cache becomes an absolute, unwarped clip and earlier takes survive");
    engine::Session session;
    const auto expected = static_cast<float>(0.25 * std::pow(10.0, 6.0 / 20.0));
    check(session.load(*p.store, {}, p.spec().session) && session.entryCount() == 0 &&
              heard(session, expected, expected),
          "SC-86: the flattened clip plays the cached samples without loading or reapplying the old chain");
    const auto after = digestProject(*p.store).text;
    History history(*p.store);
    check(history.undo().ok && digestProject(*p.store).text == before,
          "SC-86: one Undo restores the previous frozen instrument, media and track state");
    check(history.redo().ok && digestProject(*p.store).text == after,
          "SC-86: one Redo reapplies the flatten without rendering");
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
    const auto refused = freeze::commitFreeze(*p.store, prepared, 0, options);
    check(!refused.ok && freeze::renders(p.store->db()).empty(),
          "late deferred SQL failure rolls back all native rows");
    bool noPublic = true;
    for (const auto &file : fs::directory_iterator(p.root.path()))
        if (file.path().filename().string().starts_with("freeze-"))
            noPublic = false;
    const bool reported = refused.error.find("rollback retained or changed public media") != std::string::npos;
#if defined(_WIN32)
    check(noPublic && !reported, "late failure removes the original publication by native identity");
#else
    check(!noPublic && reported, "late failure reports retained files where conditional removal is unavailable");
#endif
    check(fs::exists(raw.streams()[0].postFx), "late failure preserves the private render for a retry");
    check(freeze::commitFreeze(*p.store, prepared, 0).ok, "same prepared job retries after late SQL failure");
    check(History(*p.store).undo().ok, "undo leaves successful published assets pooled");
    auto reused = freeze::prepareFreeze(*p.store, raw, 0, 200);
    check(reused.ready() && freeze::commitFreeze(*p.store, reused, 0).ok,
          "identical cache safely reuses prior immutable files after undo");
}
void freezeEnrollsOwnedAudio() {
    Project project;
    Counts counts;
    const media::MediaRetirementLedger ledger{"test.freeze.ownership"};
    auto independent = project.spec();
    independent.endSample = 3001;
    auto raw = render::captureFreezeAudio(*project.store, independent, project.loader(counts));
    auto prepared = freeze::prepareFreeze(*project.store, raw, 0, 100);
    check(prepared.ready(), prepared.error().c_str());
    auto& db = project.store->db();
    db.exec("CREATE TABLE late_freeze_receipt(id INTEGER REFERENCES tracks(id) DEFERRABLE INITIALLY DEFERRED)");
    CommitOptions veto;
    veto.beforeCommit = [](SQLite::Database& writer, std::int64_t, std::string&) {
        writer.exec("INSERT INTO late_freeze_receipt VALUES(999)");
        return true;
    };
    const auto refused = freeze::commitFreeze(*project.store, prepared, 0, veto, &ledger);
    check(!refused.ok && ledger.load(db).owned.empty(), "late freeze rollback leaves no media ownership receipt");
#if !defined(_WIN32)
    const auto retry = freeze::commitFreeze(*project.store, prepared, 0, {}, &ledger);
    check(retry.ok && ledger.load(db).owned.empty(), "a retry reuses matching residuals without claiming ownership");
    check(History(*project.store).undo().ok, "undo the reused freeze before testing a fresh publication");
    independent.endSample = 3002;
    raw = render::captureFreezeAudio(*project.store, independent, project.loader(counts));
    prepared = freeze::prepareFreeze(*project.store, raw, 0, 100);
#endif
    const auto committed = freeze::commitFreeze(*project.store, prepared, 0, {}, &ledger);
    const auto saved = ledger.load(db);
    check(committed.ok && saved.owned.size() == 2, "both freshly published freeze streams enter the owner's ledger");
    for (const auto& claim : saved.owned) {
        const auto location = project.root.path() / claim.source.relativePath;
        const auto proof = media::blake3FileWithRevision(location, {});
        check(proof.hash && proof.hash.hex == claim.source.blake3 && proof.revision == claim.revision,
              "ownership records the verified post-rename stream revision");
    }
    check(History(*project.store).undo().ok, "undo keeps the previously published freeze streams");
    auto again = freeze::prepareFreeze(*project.store, raw, 0, 200);
    const auto reused = freeze::commitFreeze(*project.store, again, 0, {}, &ledger);
    check(reused.ok && ledger.load(db).owned.size() == 2, "reusing kept streams adds no publication receipt");
}

struct FreezeReplacementVeto {
    fs::path target, displaced, replacement;
    bool replaced = false;
    bool copyPublished = false;
    std::optional<media::FileIdentity> replacementIdentity{};

    static void invoke(sqlite3_context* sql, int, sqlite3_value**) noexcept {
        auto& fixture = *static_cast<FreezeReplacementVeto*>(sqlite3_user_data(sql));
        try {
            if (fixture.copyPublished) fs::copy_file(fixture.target, fixture.replacement);
            fs::rename(fixture.target, fixture.displaced);
            fs::rename(fixture.replacement, fixture.target);
            std::error_code error;
            fixture.replacementIdentity = media::readFileIdentity(fixture.target, error);
            fixture.replaced = true;
            sqlite3_result_error(sql, "fixture veto after replacing published audio", -1);
        } catch (const std::exception& error) {
            sqlite3_result_error(sql, error.what(), -1);
        }
    }
};

void freezeRollbackPreservesAReplacement() {
    Project project;
    Counts counts;
    auto independent = project.spec();
    independent.endSample = 3001;
    const auto raw = render::captureFreezeAudio(*project.store, independent, project.loader(counts));
    auto prepared = freeze::prepareFreeze(*project.store, raw, 0, 100);
    if (!prepared.ready()) throw std::runtime_error(prepared.error());
    const auto captured = media::blake3File(raw.streams().front().preFx);
    if (!captured) throw std::runtime_error("cannot hash the prepared freeze stream");
    const auto root = media::projectFolder(*project.store);
    FreezeReplacementVeto fixture{root / ("freeze-" + captured.hex + ".wav"), root / "earlier-owner.wav",
                                  root / "replacement-stage.wav"};
    std::ofstream(fixture.replacement, std::ios::binary) << "replacement arrived after freeze publication";
    const auto replacement = media::blake3FileWithRevision(fixture.replacement, {});
    if (!replacement.hash || !replacement.revision) throw std::runtime_error("cannot verify the replacement fixture");

    auto& db = project.store->db();
    const auto before = digestProject(*project.store).text;
    const media::MediaRetirementLedger ledger{"test.freeze.rollback-replacement"};
    const auto installed = sqlite3_create_function_v2(db.getHandle(), "replace_freeze_and_veto", 0, SQLITE_UTF8,
        &fixture, &FreezeReplacementVeto::invoke, nullptr, nullptr, nullptr);
    if (installed != SQLITE_OK) throw std::runtime_error("cannot install the freeze replacement fixture");
    db.exec("CREATE TEMP TRIGGER freeze_replacement_veto BEFORE INSERT ON main.adi_meta "
            "WHEN NEW.key='test.freeze.rollback-replacement' BEGIN SELECT replace_freeze_and_veto(); END");
    const auto refused = freeze::commitFreeze(*project.store, prepared, 0, {}, &ledger);
    db.exec("DROP TRIGGER freeze_replacement_veto");
    const auto removed = sqlite3_create_function_v2(db.getHandle(), "replace_freeze_and_veto", 0, SQLITE_UTF8,
        nullptr, nullptr, nullptr, nullptr, nullptr);
    check(removed == SQLITE_OK && !refused.ok && fixture.replaced &&
              refused.error.find("fixture veto after replacing published audio") != std::string::npos,
          "Freeze publishes then a real SQL veto follows a native replacement");
    check(digestProject(*project.store).text == before && ledger.load(db).owned.empty() &&
              freeze::renders(db).empty() && prepared.ready(), "Freeze veto rolls back SQL and keeps the prepared capture");
    const auto retained = media::blake3FileWithRevision(fixture.target, {});
    check(retained.hash && retained.hash.hex == replacement.hash.hex && retained.revision &&
              retained.revision->identity == replacement.revision->identity &&
              media::blake3File(fixture.displaced).hex == captured.hex,
          "Freeze rollback preserves both the replacement and the original moved by its new owner");
    check(refused.error.find("rollback retained or changed public media") != std::string::npos &&
              refused.error.find(media::pathUtf8(fixture.target)) != std::string::npos,
          "Freeze reports which public path remains after rollback");
}

void bounceRollbackPreservesSameByteReplacement() {
    Project project;
    auto bounce = prepareDistinctTrackBounce(project);
    const auto root = media::projectFolder(*project.store);
    FreezeReplacementVeto fixture{root / "audio" / "bounce.wav", root / "displaced-bounce.wav",
                                  root / "replacement-stage.wav"};
    fixture.copyPublished = true;
    auto& db = project.store->db();
    const auto before = digestProject(*project.store).text;
    const auto ledger = media::MediaRetirementLedger::forStore("test.bounce.rollback-replacement", *project.store);
    const auto installed = sqlite3_create_function_v2(db.getHandle(), "replace_bounce_and_veto", 0, SQLITE_UTF8,
        &fixture, &FreezeReplacementVeto::invoke, nullptr, nullptr, nullptr);
    if (installed != SQLITE_OK) throw std::runtime_error("cannot install the Bounce replacement fixture");
    db.exec("CREATE TEMP TRIGGER bounce_replacement_veto BEFORE INSERT ON main.adi_meta "
            "WHEN NEW.key='test.bounce.rollback-replacement' BEGIN SELECT replace_bounce_and_veto(); END");
    const auto refused = clip_edit::commitTrackBounce(*project.store, bounce, 0, Actor::User,
        [&](SQLite::Database& writer, const clip_edit::MaterialPublication& publication) {
            if (!ledger.recordPublication(writer, {{publication.relativePath, publication.blake3}, publication.revision},
                                          publication.delivery))
                throw std::runtime_error("bounce publisher receipt mismatch");
        });
    db.exec("DROP TRIGGER bounce_replacement_veto");
    const auto removed = sqlite3_create_function_v2(db.getHandle(), "replace_bounce_and_veto", 0, SQLITE_UTF8,
        nullptr, nullptr, nullptr, nullptr, nullptr);
    check(removed == SQLITE_OK && !refused.ok && fixture.replaced && bounce.ready() &&
              digestProject(*project.store).text == before && ledger.load(db).owned.empty() &&
              refused.error.find("fixture veto after replacing published audio") != std::string::npos,
          "Bounce veto rolls back SQL and keeps its private render for retry");
    bounce = {};
    const auto retained = media::blake3FileWithRevision(fixture.target, {});
    const auto displaced = media::blake3FileWithRevision(fixture.displaced, {});
    check(retained.hash && displaced.hash && retained.hash.hex == displaced.hash.hex &&
              retained.revision && displaced.revision && fixture.replacementIdentity &&
              retained.revision->identity == *fixture.replacementIdentity &&
              retained.revision->identity != displaced.revision->identity,
          "Bounce rollback and destruction preserve a same-byte replacement inode and displaced render");
    check(refused.error.find("rollback retained or changed public media") != std::string::npos &&
              refused.error.find(media::pathUtf8(fixture.target)) != std::string::npos,
          "Bounce reports the public path retained after the SQL veto");
}

render::FreezeAudioCapture captureDedupTrack(Project& project, std::int64_t track) {
    Counts counts;
    auto spec = project.spec();
    spec.tracks = {track};
    spec.endSample = 3000;
    auto result = render::captureFreezeAudio(*project.store, spec, project.loader(counts));
    if (!result.ready()) throw std::runtime_error(result.error());
    return result;
}

void freezeReusesRetainedPath(bool replaceBeforeCommit) {
    Project project;
    auto& store = *project.store;
    const auto root = media::projectFolder(store);
    fs::create_directory(root / "audio");
    const auto relative = fs::path("audio") / "Already owned.wav";
    const auto path = root / relative;
    const auto delivered = media::publishFile(root / "source.wav", path, {}, media::PublishPolicy::AtomicOnly);
    if (delivered.status != media::PublishStatus::published || !media::relinkMedia(store, 1, path).ok)
        throw std::runtime_error("relocate owned source inside the song");
    const auto original = media::blake3FileWithRevision(path, {});
    if (!original.hash || !original.revision) throw std::runtime_error("capture native fixture identity");
    const media::MediaRetirementLedger ledger{"test.freeze.retained-dedup"};
    {
        SQLite::Transaction own(store.db());
        if (!ledger.recordPublication(store.db(), {{relative, original.hash.hex}, *original.revision}, delivered))
            throw std::runtime_error("record fixture ownership");
        own.commit();
    }
    auto capture = captureDedupTrack(project, 2);
    const auto& stream = capture.streams().front();
    if (media::blake3File(stream.preFx).hex != original.hash.hex ||
        media::blake3File(stream.postFx).hex != original.hash.hex)
        throw std::runtime_error("the independent Freeze capture must produce the exact existing WAV bytes");
    const auto head = OpJournal(store).headSeq();
    const auto rowBefore = media::mediaRow(store.db(), 1);
    auto pending = freeze::prepareFreeze(store, std::move(capture), 0, 100);
    if (!pending.ready()) throw std::runtime_error(pending.error());
    if (replaceBeforeCommit) {
        const auto old = root / "displaced.wav";
        fs::rename(path, old);
        fs::copy_file(old, path);
        const auto replacement = media::blake3FileWithRevision(path, {});
        if (!replacement.hash || replacement.hash.hex != original.hash.hex || replacement.revision == original.revision)
            throw std::runtime_error("construct byte-identical but natively changed source");
    }
    const auto result = freeze::commitFreeze(store, pending, 0, {}, &ledger);
    const auto duplicate = root / ("freeze-" + original.hash.hex + ".wav");
    if (replaceBeforeCommit) {
        check(!result.ok && result.error.find("retained freeze") != std::string::npos &&
                  OpJournal(store).headSeq() == head && media::mediaRow(store.db(), 1) == rowBefore &&
                  freeze::state(store.db(), 2).at("render").is_null() && !fs::exists(duplicate) &&
                  ledger.load(store.db()).owned.size() == 1,
              "replacing retained WAV after prepare refuses atomically even when its bytes are identical");
        return;
    }
    check(result.ok && media::mediaRow(store.db(), 1) == rowBefore && !fs::exists(duplicate) &&
              ledger.load(store.db()).owned.size() == 1 &&
              freeze::state(store.db(), 2).at("render").at("pre_media_id") == 1 &&
              freeze::state(store.db(), 2).at("render").at("post_media_id") == 1,
          "Freeze reuses the current song-owned row and path without publishing another copy");
    History history(store);
    const auto unchanged = [&] {
        const auto proof = media::blake3FileWithRevision(path, {});
        return proof.hash && proof.hash.hex == original.hash.hex && proof.revision == original.revision &&
               media::mediaRow(store.db(), 1) == rowBefore && !fs::exists(duplicate);
    };
    check(history.undo().ok && history.head() == head && unchanged() &&
              freeze::state(store.db(), 2).at("render").is_null(), "one Undo keeps the identical song-owned WAV and row");
    check(history.redo().ok && unchanged() && !freeze::state(store.db(), 2).at("render").is_null(),
          "Redo restores the verified Freeze while retaining the original pathname and native revision");
}

void freezeReusesHistoricalOwnedPath() {
    Project project;
    auto& store = *project.store;
    const auto root = media::projectFolder(store);
    fs::create_directory(root / "audio");
    const auto relative = fs::path("audio") / "Earlier wet.wav";
    const auto path = root / relative;
    {
        const auto first = captureDedupTrack(project, 1);
        fs::copy_file(first.streams().front().postFx, path);
    }
    const auto prior = media::blake3FileWithRevision(path, {});
    if (!prior.hash || !prior.revision || !media::importMedia(store, path, 20, 0).ok ||
        !OpJournal(store).commit(op("media.unlink", {{"id", 20}})).ok)
        throw std::runtime_error("leave the owned wet stream in reachable Undo history only");
    auto capture = captureDedupTrack(project, 1);
    if (media::blake3File(capture.streams().front().postFx).hex != prior.hash.hex)
        throw std::runtime_error("fresh effect render must equal the historical WAV");
    auto edit = freeze::prepareFreeze(store, std::move(capture), 0, 100);
    const auto committed = freeze::commitFreeze(store, edit, 0);
    if (!committed.ok) throw std::runtime_error(committed.error + " " + edit.error());
    const auto cached = freeze::state(store.db(), 1).at("render");
    const auto row = media::mediaRow(store.db(), cached.at("post_media_id").get<std::int64_t>());
    check(row.at("rel_path").get<std::string>() == media::pathUtf8(relative) &&
              !fs::exists(root / ("freeze-" + prior.hash.hex + ".wav")) &&
              media::blake3FileWithRevision(path, {}).revision == prior.revision,
          "Freeze relinks the exact historical song-owned WAV without a second physical copy");
}

void freezeKeepsExternalOriginal() {
    Project project;
    auto& store = *project.store;
    test::TempDirectory external{"freeze_commands", "external"};
    const auto path = external.path() / "In Place.wav";
    fs::copy_file(media::projectFolder(store) / "source.wav", path);
    fs::remove(media::projectFolder(store) / "source.wav");
    if (!media::relinkMedia(store, 1, path).ok)
        throw std::runtime_error("bind the sole source to an external original");
    const auto rowBefore = media::mediaRow(store.db(), 1);
    const auto externalProof = media::blake3FileWithRevision(path, {});
    auto capture = captureDedupTrack(project, 2);
    auto edit = freeze::prepareFreeze(store, std::move(capture), 0, 100);
    const auto result = freeze::commitFreeze(store, edit, 0);
    check(result.ok && externalProof.hash &&
              media::blake3FileWithRevision(path, {}).revision == externalProof.revision &&
              fs::exists(media::projectFolder(store) / ("freeze-" + externalProof.hash.hex + ".wav")),
          "an external-only match still creates kept song audio and leaves the original file in place");
    check(History(store).undo().ok && media::mediaRow(store.db(), 1) == rowBefore &&
              media::blake3FileWithRevision(path, {}).revision == externalProof.revision,
          "Undo restores the external reference and preserves the external file");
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
        keptAudioSurvivesCleanupAndReopen();
        bounceDoesNotPublishThroughRedirectedAudioDirectory();
        recipeReuseProcessesZeroFrames();
        flattenFrozenTrack();
        recovery();
        freezeEnrollsOwnedAudio();
        freezeRollbackPreservesAReplacement();
        bounceRollbackPreservesSameByteReplacement();
        freezeReusesRetainedPath(false);
        freezeReusesRetainedPath(true);
        freezeReusesHistoricalOwnedPath();
        freezeKeepsExternalOriginal();
        refusals();
        mutedMidiDoesNotForward();
        warmSession();
        integrity();
        schemaInvalidation();
    } catch (const std::exception &e) {
        check(false, e.what());
    }
    std::printf("freeze commands: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
