// SPDX-License-Identifier: AGPL-3.0-or-later
#include "midi_destinations_fixture.hpp"
#include "chain_mix_fixture.hpp"
#include "adi/store_rows.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/bounce_commands.hpp"
#include "adi/blob.hpp"
#include "adi/digest.hpp"
#include "adi/engine/snapshot.hpp"
#include "adi/freeze_commands.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/export_choices.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
namespace {
using namespace adi;
namespace fs = std::filesystem;
int checks = 0, failures = 0;
unsigned processed = 0;
void check(bool value, const char *message) {
    ++checks;
    if (!value) {
        ++failures;
        std::printf("FAIL: %s\n", message);
    }
}
struct Multiply : device::DeviceInstance {
    device::DeviceIdentity identity_;
    const device::DeviceIdentity &identity() const noexcept override {
        return identity_;
    }
    bool loaded() const noexcept override {
        return true;
    }
    std::int32_t sidechainInputChannels() const noexcept override { return 2; }
    bool processesDouble() const noexcept override {
        return true;
    }
    void process(const engine::NodeIo &io) noexcept override {
        ++processed;
        for (int c = 0; c < io.channels; ++c)
            for (int f = 0; f < io.frames; ++f) {
                const auto i = io.blockOffset + f;
                if (io.wide())
                    io.out64[c][i] = io.in64[c][i] * 0.25;
                else
                    io.out[c][i] = io.in[c][i] * 0.25f;
            }
    }
};
struct Tone final : Multiply {
    bool playing = false;
    engine::EventFlow eventFlow() const noexcept override { return engine::EventFlow::Consume; }
    void process(const engine::NodeIo &io) noexcept override {
        for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i) {
            for (const auto &event : io.events) {
                if (event.frame != i) continue;
                if (event.type == engine::EventType::NoteOn) playing = true;
                if (event.type == engine::EventType::NoteOff) playing = false;
            }
            for (int c = 0; c < io.channels; ++c) {
                if (io.wide()) io.out64[c][i] = playing ? 0.125 : 0.0;
                else io.out[c][i] = playing ? 0.125f : 0.0f;
            }
        }
    }
};
engine::DeviceLoader loader() {
    return [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && request.ref->subtype == "instrument") return std::make_unique<Tone>();
        return std::make_unique<Multiply>();
    };
}
struct Project {
    test::TempDirectory directory{"track_bounce", "project"};
    fs::path projectDirectory;
    std::unique_ptr<Store> store;
    explicit Project(std::vector<float> data = {})
        : projectDirectory(directory.path() /
                           media::pathFromUtf8("Set-\xE6\x9B\xB2-\xD7\xA9\xD7\x99\xD7\xA8")) {
        fs::create_directory(projectDirectory);
        StoreError error{};
        store = Store::create(projectDirectory / "song.adi", error);
        if (!store)
            throw std::runtime_error(toString(error));
        store->db().exec(
            "INSERT INTO tracks(id,kind,name,parent_id,index_in_parent,color) "
            "VALUES(10,'group','Parent',NULL,0,NULL),(21,'audio','Source',10,0,6),(22,'audio','Sibling',10,1,"
            "NULL),(29,'master','Main',NULL,1,NULL),(41,'group','Actual Output',NULL,2,NULL);INSERT INTO "
            "mixer_strip(track_id,volume_db,pan) VALUES(10,6,0),(21,-6,0.25),(41,-3,0);INSERT INTO "
            "routing(id,src_kind,src_id,dst_kind,dst_id,kind,origin) "
            "VALUES(80,'track',21,'track',41,'main','user');INSERT INTO "
            "plugin_refs(id,format,uid,name,subtype) "
            "VALUES(1,'vst3','test.multiply','Multiply','effect');INSERT INTO device_chains(id,track_id) "
            "VALUES(1,21);INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) "
            "VALUES(1,1,0,1,'Multiply');");
        const auto path = projectDirectory / "input.wav";
        if (data.empty()) {
            data.resize(2048);
            for (std::size_t i = 0; i < data.size(); ++i)
                data[i] = static_cast<float>(static_cast<int>(i % 37) - 18) / 64;
        }
        {
            audio::WavWriter writer(path, 48000, 2, audio::WavFormat::Float32);
            writer.write(data.data(), static_cast<std::uint32_t>(data.size() / 2));
            writer.close();
        }
        clip_edit::ImportOptions options;
        options.source = path;
        options.track = 21;
        options.clipId = 7;
        options.mediaId = 8;
        options.at = {1, 0};
        options.copyIn = true;
        auto imported = clip_edit::prepareImportAudio(*store, options, 48000);
        const auto committed = clip_edit::commitMaterial(*store, imported);
        if (!committed.ok)
            throw std::runtime_error(committed.error);
    }
    clip_edit::TrackBounceOptions options() const {
        clip_edit::TrackBounceOptions options;
        options.sourceTrack = 21;
        options.newTrack = 30;
        options.clipId = 31;
        options.mediaId = 32;
        options.routingId = 81;
        options.documentGeneration = 7;
        options.job.beginSample = 137;
        options.job.endSample = 777;
        options.job.session = {2, 48000, 64};
        options.job.encoding.format = audio::WavFormat::Float32;
        return options;
    }
    std::set<fs::path> assets() const {
        std::set<fs::path> result;
        for (const auto &item : fs::directory_iterator(projectDirectory / "audio"))
            result.insert(item.path());
        return result;
    }
};
std::vector<float> hear(Project &p, const std::string &name, engine::Precision precision,
                        const render::Job *capturedRange = nullptr) {
    auto job = capturedRange ? *capturedRange : p.options().job;
    job.project = p.store->path();
    job.directory = p.directory.path();
    job.nameTemplate = name;
    job.source = {};
    job.session.precision = precision;
    const auto result = render::renderWav(job, loader());
    check(result.state == render::JobState::Completed,
          result.error.empty() ? "native master render completes" : result.error.c_str());
    if (result.state != render::JobState::Completed)
        return {};
    audio::WavReader reader(result.output);
    const auto frames = static_cast<std::uint32_t>(job.endSample - job.beginSample);
    std::vector<float> data(static_cast<std::size_t>(frames) * 2);
    check(reader.frames() == frames && reader.read(data.data(), frames) == frames,
          "audition reads exact bounced range");
    return data;
}
void selectionBounce() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    auto insert = [&](std::int64_t track, std::int64_t clipId, std::int64_t start) {
        clip_edit::ImportOptions options;
        options.source = p.projectDirectory / "input.wav";
        options.track = track;
        options.clipId = clipId;
        options.mediaId = clipId + 100;
        options.at = {1,start};
        auto imported = clip_edit::prepareImportAudio(store, options, 48000);
        if (!clip_edit::commitMaterial(store, imported).ok) throw std::runtime_error("selection bounce fixture");
    };
    insert(21,9,32000000);
    insert(21,10,64000000);
    insert(22,11,0);
    db.exec("UPDATE clips SET muted=1 WHERE id=9; UPDATE clips SET name='Last' WHERE id=10;"
            "UPDATE tracks SET muted=1 WHERE id=21");
    const auto prepare = [&](const clip_edit::RangeSelection &range, std::vector<std::int64_t> picked = {}) {
        auto options = p.options();
        return clip_edit::prepareBounceSelection(store,options,range,picked,loader());
    };
    const auto before = digestProject(store).text;
    auto bounced = prepare({{21,22},{1,4000000},{1,74000000}});
    const auto committed = clip_edit::commitTrackBounce(store,bounced,7);
    check(committed.ok, bounced.ready() || bounced.error().empty() ? "SC-532: commit a partial two-track bounce"
                                                                   : bounced.error().c_str());
    if (!committed.ok) std::printf("selection bounce: %s\n",committed.error.c_str());
    if (committed.ok) {
        check(db.execAndGet("SELECT group_concat(name,'|') FROM (SELECT name FROM tracks WHERE parent_id=10 "
                            "ORDER BY index_in_parent)").getString()=="Source|Source (Bounce)|Sibling|Sibling (Bounce)",
              "SC-532: each new track is directly under its source");
        check(db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND muted=1").getInt()==3 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND muted=0").getInt()==2 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22 AND muted=0").getInt()==1,
              "SC-532: mute only the covered pieces and keep both outside tails");
        check(db.execAndGet("SELECT count(*) FROM clips JOIN tracks ON tracks.id=track_id WHERE tracks.name='Source (Bounce)' "
                            "AND tracks.muted=1 AND clips.muted=0").getInt()==2 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE name='Last' AND pos_ns=64000000 AND length_ns=10000000 "
                            "AND muted=0").getInt()==1,
              "SC-532: keep source names and gaps, skip disabled clips, copy the disabled mixer switch");
        SQLite::Statement file(db, "SELECT rel_path,count(*) FROM media_files JOIN audio_clips ON media_id=media_files.id "
                                   "JOIN clips ON clip_id=clips.id JOIN tracks ON track_id=tracks.id "
                                   "WHERE tracks.name='Source (Bounce)' GROUP BY media_id");
        if (!file.executeStep()) throw std::runtime_error("missing bounced file");
        audio::WavReader wav(p.projectDirectory / media::pathFromUtf8(file.getColumn(0).getString()));
        std::vector<float> pcm(3360*2);
        check(file.getColumn(1).getInt()==2 && wav.frames()==3360 && wav.read(pcm.data(),3360)==3360 &&
              std::abs(pcm[0] - static_cast<float>(384%37-18)/256.f)<.00001f && pcm[3200]==0.f,
              "SC-532: both clips share one wet, pre-mixer file with sound and the disabled middle silent");
        file.reset();
        check(History(store).undo().ok && digestProject(store).text==before,"SC-532: one Undo restores all sources");
    }
    auto disabled = prepare({{21},{1,32000000},{1,53000000}},{9});
    check(!disabled.ready(), "SC-532: disabled clips alone do not bounce");
    auto picked = prepare({{21},{1,0},{1,85333333}},{7,9,10});
    check(clip_edit::commitTrackBounce(store,picked,7).ok &&
          db.execAndGet("SELECT count(*) FROM clips WHERE track_id NOT IN (21,22)").getInt()==2,
          "SC-532: picked clips leave the switched-off clip out");
    if (digestProject(store).text!=before && !History(store).undo().ok) throw std::runtime_error("undo picked");
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(51,'midi','1-MIDI',5);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(52,51,'midi',0,100000)");
    const auto initial = digestProject(store).text;
    auto rejected = prepare({{21,51},{1,0},{1,85333333}});
    check(!rejected.ready() && rejected.error()=="Track \"1-MIDI\" cannot be bounced because it has no audio output." &&
          digestProject(store).text==initial, "SC-532: a MIDI track with no instrument blocks the whole bounce");
    // Inferred Instrument Rack (rack_kind IS NULL) holding an instrument must bounce cleanly.
    db.exec("INSERT OR IGNORE INTO mixer_strip(track_id) VALUES(51);"
            "INSERT INTO device_chains(id,track_id) VALUES(50,51);"
            "INSERT INTO devices(id,chain_id,ord,is_rack,rack_kind,name) VALUES(50,50,0,1,NULL,'Inferred');"
            "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(51,50,0);"
            "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(50,'vst3','test.tone','Tone','instrument');"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(51,51,0,50,'Tone')");
    NoteRecord rackNote{};
    rackNote.note_id = 1;
    rackNote.start_ticks = 0;
    rackNote.dur_ticks = 80000;
    rackNote.key = 60;
    rackNote.vel_on = 100;
    rackNote.probability = 10000;
    const std::array<NoteRecord, 1> rackNotes{rackNote};
    if (!store.putEventStream(52, "notes", writeStream<NoteRecord>(FourCC::Notes, rackNotes)))
        throw std::runtime_error("cannot write inferred rack note");
    auto inferredRack = prepare({{51}, {1, 0}, {1, 21333333}});
    check(inferredRack.ready() && clip_edit::commitTrackBounce(store, inferredRack, 7).ok,
          inferredRack.ready() ? "SC-532: Bounce Selection accepts a MIDI track with an inferred Instrument Rack"
                               : inferredRack.error().c_str());
    if (History(store).canUndo()) check(History(store).undo().ok, "undo inferred rack selection bounce");
    // ADR-0045: an audio clip placed on a MIDI track without instruments still produces audio output.
    db.exec("DELETE FROM devices WHERE id IN (50,51); DELETE FROM device_chains WHERE id IN (50,51);"
            "DELETE FROM clips WHERE id=52;");
    insert(51, 53, 0);
    auto audioOnMidi = prepare({{51}, {1, 0}, {1, 21333333}});
    check(audioOnMidi.ready() && clip_edit::commitTrackBounce(store, audioOnMidi, 7).ok,
          audioOnMidi.ready() ? "SC-532: Bounce Selection accepts an audio clip on a MIDI track"
                              : audioOnMidi.error().c_str());
}
void command() {
    for (const auto precision :
         std::array<engine::Precision, 2>{engine::Precision::Float32, engine::Precision::Float64}) {
        Project p;
        auto options = p.options();
        options.job.session.precision = precision;
        const auto before = hear(p, "before", precision);
        const auto digest = digestProject(*p.store).text;
        auto prepared = clip_edit::prepareBounceToNewTrack(*p.store, options, loader());
        check(prepared.ready(),
              prepared.error().empty() ? "captured track bounce is ready" : prepared.error().c_str());
        if (!prepared.ready())
            continue;
        check(digestProject(*p.store).text == digest, "track-bounce preparation changes no project rows");
        check(!clip_edit::commitTrackBounce(*p.store, prepared, 8).ok,
              "track-bounce document generation is checked before native commit");
        const auto committed = clip_edit::commitTrackBounce(*p.store, prepared, 7);
        check(committed.ok, committed.error.empty() ? "bounce track, source mute and clip share one commit"
                                                    : committed.error.c_str());
        if (!committed.ok)
            continue;
        auto &db = p.store->db();
        check(db.execAndGet("SELECT parent_id FROM tracks WHERE id=30").getInt64() == 10 &&
                  db.execAndGet("SELECT color FROM tracks WHERE id=30").getInt() == 6 &&
                  db.execAndGet("SELECT kind FROM tracks WHERE id=30").getString() == "audio",
              "new plain audio sibling inherits hierarchy and palette color");
        check(db.execAndGet("SELECT monitor_mode FROM tracks WHERE id=30").getInt() == 0,
              "SC-249: a new audio track created by Bounce starts with Monitor Off");
        check(db.execAndGet("SELECT index_in_parent FROM tracks WHERE id=30").getInt() == 1 &&
                  db.execAndGet("SELECT index_in_parent FROM tracks WHERE id=22").getInt() == 2,
              "new sibling is inserted immediately after the source");
        check(db.execAndGet("SELECT dst_id FROM routing WHERE id=81").getInt() == 41 &&
                  db.execAndGet("SELECT muted FROM tracks WHERE id=21").getInt() == 1,
              "explicit output destination is retained and original is muted");
        check(db.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=31").getInt() == 0 &&
                  db.execAndGet("SELECT src_len_frames FROM audio_clips WHERE clip_id=31").getInt() == 640 &&
                  db.execAndGet("SELECT name FROM clips WHERE id=31").getString() == "Source (Bounce)",
              "new clip is named, sample-exact and Warp off");
        const auto after = hear(p, "after", precision);
        bool matches = before.size() == after.size() && !before.empty();
        for (std::size_t i = 0; i < after.size() && matches; ++i)
            matches = std::abs(before[i] - after[i]) < 1e-7f;
        check(matches, "actual heard wet output matches through the captured parent/routing in both widths");
        check(!clip_edit::commitTrackBounce(*p.store, prepared, 7).ok,
              "completed track bounce cannot be committed twice");
        check(History(*p.store).undo().ok && digestProject(*p.store).text == digest,
              "one undo restores all original tracks, order, source state and media rows");
        check(History(*p.store).redo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt() == 2,
              "one redo restores track and immutable render without running the effect again");
        check(db.execAndGet("SELECT monitor_mode FROM tracks WHERE id=30").getInt() == 0,
              "SC-249: Bounce redo restores its recorded monitor mode");
        const auto path = p.store->path();
        p.store.reset();
        StoreError error{};
        p.store = Store::open(path, error);
        check(p.store && History(*p.store).undo().ok && digestProject(*p.store).text == digest,
              "track-bounce undo survives reopen");
    }
}
void wetCopy() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES (42,'return','Return',3),(43,'vca','VCA',4);"
            "UPDATE mixer_strip SET input_gain_db=3,pan_law=1,width=0.8,phase_invert=1,delay_samples=11,"
            "vca_group_id=43 WHERE track_id=21;"
            "INSERT INTO mixer_pan_settings(track_id,mode,pan_left,pan_right) VALUES(21,'split',-0.5,0.75);"
            "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,ord,gain_db,pan,pre_fader,enabled) VALUES"
            "(82,'track',21,'track',42,'send',2,-12,0.1,1,1),(83,'track',21,'track',42,'send',3,-19,-0.2,0,0);"
            "INSERT INTO routing_send_taps(routing_id,tap) VALUES(82,'post_fx');");
    auto options = p.options();
    options.copyMixerSettings = true;
    options.job.beginSample = 0;
    options.job.endSample = 1200;
    const auto before = hear(p, "wet-before", engine::Precision::Float32, &options.job);
    const auto state = digestProject(store).text;
    auto prepared = clip_edit::prepareBounceToNewTrack(store, options, loader());
    check(prepared.ready(), prepared.error().empty() ? "post-FX bounce is ready" : prepared.error().c_str());
    if (!prepared.ready())
        return;
    const auto applied = clip_edit::commitTrackBounce(store, prepared, 7);
    check(applied.ok, applied.error.empty() ? "post-FX bounce copies mixer and sends in one edit" : applied.error.c_str());
    if (!applied.ok)
        return;
    check(db.execAndGet("SELECT count(*) FROM mixer_strip WHERE track_id=30 AND volume_db=-6 AND pan=0.25 "
                        "AND input_gain_db=0 AND pan_law=1 AND width=0.8 AND phase_invert=1 AND delay_samples=11 "
                        "AND vca_group_id=43").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM mixer_pan_settings WHERE track_id=30 AND mode='split' "
                            "AND pan_left=-0.5 AND pan_right=0.75").getInt() == 1,
          "the rendered sibling retains live mixer settings and does not reapply baked input gain");
    check(db.execAndGet("SELECT count(*) FROM routing WHERE src_id=30 AND kind='send' AND id>83 AND dst_id=42").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM routing JOIN routing_send_taps ON routing_id=routing.id "
                            "WHERE src_id=30 AND gain_db=-12 AND pan=0.1 AND ord=2 AND pre_fader=1 AND tap='post_fx'").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM routing WHERE src_id=30 AND kind='send' AND gain_db=-19 AND enabled=0").getInt() == 1,
          "outgoing sends receive distinct IDs and keep their gain, pan, tap and enabled state");
    check(db.execAndGet("SELECT muted FROM tracks WHERE id=21").getInt() == 0 &&
              db.execAndGet("SELECT muted FROM clips WHERE id=7").getInt() == 1,
          "the original clip is muted and the track remains active for later clips");
    const auto after = hear(p, "wet-after", engine::Precision::Float32, &options.job);
    bool matches = before.size() == after.size() && !before.empty();
    for (std::size_t i = 0; i < after.size() && matches; ++i)
        matches = std::abs(before[i] - after[i]) < 1e-7f;
    check(matches, "bounce playback nulls with the original including a nonzero strip delay and post-FX send");
    check(History(store).undo().ok && digestProject(store).text == state,
          "one Undo restores the original clips, strip and routes");
}
void groupMutedOrExternalSoloBounce() {
    for (const bool muteGroup : {true, false}) {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("DELETE FROM routing WHERE id=80");
        clip_edit::ImportOptions sibling;
        sibling.source = p.projectDirectory / "input.wav";
        sibling.track = 22;
        sibling.clipId = 12;
        sibling.mediaId = 112;
        sibling.at = {1, 0};
        auto imported = clip_edit::prepareImportAudio(store, sibling, 48000.0);
        if (!clip_edit::commitMaterial(store, imported).ok) throw std::runtime_error("muted sibling fixture");
        db.exec("UPDATE tracks SET muted=1 WHERE id=22");
        auto job = p.options().job;
        job.beginSample = 192;
        job.endSample = 672;
        const auto before = hear(p, "group-audible", engine::Precision::Float32, &job);
        db.exec(muteGroup ? "UPDATE tracks SET muted=1 WHERE id=10" : "UPDATE tracks SET soloed=1 WHERE id=41");
        const auto state = digestProject(store).text;
        auto bounced = clip_edit::prepareBounceSelection(store, p.options(), {{10}, {1, 4000000}, {1, 14000000}}, {}, loader());
        check(bounced.ready(), bounced.error().empty() ? "prepare a gated group bounce" : bounced.error().c_str());
        if (!bounced.ready()) continue;
        const auto committed = clip_edit::commitTrackBounce(store, bounced, 7);
        check(committed.ok, committed.error.empty() ? "commit a gated group bounce" : committed.error.c_str());
        if (!committed.ok) continue;
        const auto track = db.execAndGet("SELECT id FROM tracks WHERE name='Parent (Bounce)'").getInt64();
        check(db.execAndGet("SELECT muted FROM tracks WHERE name='Parent (Bounce)'").getInt() == int(muteGroup) &&
                  db.execAndGet("SELECT soloed FROM tracks WHERE id=41").getInt() == int(!muteGroup),
              "SC-532: preserve group mute on the new track and leave outside Solo alone");
        OpRequest listen;
        listen.opType = muteGroup ? "track.setMute" : "track.setSolo";
        listen.payload = {{"id", muteGroup ? track : 41}, {muteGroup ? "muted" : "soloed", false}};
        check(OpJournal(store).commit(listen).ok, "audition the bounced group");
        const auto after = hear(p, "group-bounced", engine::Precision::Float32, &job);
        check(before == after && std::any_of(after.begin(), after.end(), [](float value) { return value != 0; }),
              muteGroup ? "SC-532: a muted group bounces audibly with a muted child still silent"
                        : "SC-532: soloing another track cannot silence the group bounce");
        check(History(store).undo().ok && History(store).undo().ok && digestProject(store).text == state,
              "undoing the audition and bounce restores the original group");
    }
}
void groupSelectionBounce() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    db.exec("DELETE FROM routing WHERE id=80");
    const auto state = digestProject(store).text;
    auto job = p.options().job;
    job.beginSample = 192;
    job.endSample = 672;
    const auto before = hear(p, "group-before", engine::Precision::Float32, &job);
    auto bounced = clip_edit::prepareBounceSelection(store, p.options(), {{10}, {1, 4000000}, {1, 14000000}}, {}, loader());
    check(bounced.ready(), bounced.error().empty() ? "SC-532: render child material through its group" : bounced.error().c_str());
    if (!bounced.ready()) return;
    const auto result = clip_edit::commitTrackBounce(store, bounced, 7);
    check(result.ok, result.error.empty() ? "SC-532: commit group bounce" : result.error.c_str());
    if (!result.ok) return;
    check(db.execAndGet("SELECT count(*) FROM clips c JOIN tracks t ON c.track_id=t.id "
                        "WHERE t.parent_id IS NULL AND c.pos_ns=4000000 AND c.length_ns=10000000").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND muted=0").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21 AND muted=1 AND pos_ns=4000000").getInt() == 1,
          "SC-532: one group clip and only the covered source interval switched off");
    const auto after = hear(p, "group-after", engine::Precision::Float32, &job);
    check(before == after && std::any_of(before.begin(), before.end(), [](float value) { return value != 0; }),
          "SC-532: the group bounce preserves the audible post-mixer signal");
    check(History(store).undo().ok && digestProject(store).text == state, "one Undo restores the group selection");
}
void freezeSource(Project &p, std::int64_t track, std::int64_t endSample, bool wholeGroup = false) {
    auto &store = *p.store;
    render::FreezeCaptureSpec spec;
    spec.tracks = {track};
    spec.wholeGroups = wholeGroup;
    spec.endSample = endSample;
    spec.session = p.options().job.session;
    spec.documentGeneration = 7;
    auto captured = render::captureFreezeAudio(store, spec, loader());
    if (!captured.ready()) throw std::runtime_error(captured.error());
    auto frozen = freeze::prepareFreeze(store, std::move(captured), 7, 90);
    const auto frozenCommit = freeze::commitFreeze(store, frozen, 7);
    if (!frozenCommit.ok) throw std::runtime_error(frozenCommit.error);
}
void frozenWetCopy() {
    Project p;
    auto &store = *p.store;
    freezeSource(p, 21, 1200);
    auto options = p.options();
    options.copyMixerSettings = true;
    options.job.beginSample = 0;
    options.job.endSample = 1200;
    const auto before = hear(p, "frozen-before", engine::Precision::Float32, &options.job);
    const auto state = digestProject(store).text;
    processed = 0;
    auto prepared = clip_edit::prepareBounceToNewTrack(store, options, loader());
    check(prepared.ready() && processed == 0,
          prepared.error().empty() ? "the frozen bounce reads the verified wet file without loading DSP" : prepared.error().c_str());
    if (!prepared.ready())
        return;
    const auto result = clip_edit::commitTrackBounce(store, prepared, 7);
    check(result.ok, result.error.empty() ? "the original cache and new bounced track coexist" : result.error.c_str());
    if (!result.ok)
        return;
    const auto after = hear(p, "frozen-after", engine::Precision::Float32, &options.job);
    check(before == after && !before.empty() && processed == 0, "new audio matches frozen playback without rerunning the frozen effect");
    check(History(store).undo().ok && digestProject(store).text == state, "one Undo restores the frozen source's hearing state");

    auto selected = clip_edit::prepareBounceSelection(store, options, {{21}, {1, 0}, {1, 25000000}}, {}, loader());
    check(selected.ready(), "SC-532: prepare a selection on a frozen track");
    if (!selected.ready()) return;
    const auto applied = clip_edit::commitTrackBounce(store, selected, 7);
    check(applied.ok, applied.error.empty() ? "SC-532: commit the frozen selection" : applied.error.c_str());
    if (!applied.ok) return;
    check(store.db().execAndGet("SELECT muted FROM tracks WHERE id=21").getInt() == 1 &&
              store.db().execAndGet("SELECT muted FROM clips WHERE id=7").getInt() == 0 && processed == 0,
          "SC-532: silence the frozen track without editing its clips or rerunning its effect");
    check(History(store).undo().ok && digestProject(store).text == state, "one Undo restores the frozen selection");
}
void linearClipRoundedEndBounce() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    db.exec("INSERT OR REPLACE INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,60,0)");
    const auto linearWav = p.projectDirectory / "linear44117.wav";
    {
        std::vector<float> pcm(std::size_t{44117} * 2, 0.25f);
        pcm[pcm.size() - 2] = 0.75f;
        pcm[pcm.size() - 1] = 0.75f;
        audio::WavWriter writer(linearWav, 44100, 2, audio::WavFormat::Float32);
        writer.write(pcm.data(), 44117u);
        writer.close();
    }
    clip_edit::ImportOptions imp;
    imp.source = linearWav;
    imp.track = 22;
    imp.clipId = 15;
    imp.mediaId = 16;
    imp.at = {1, 0};
    imp.copyIn = true;
    imp.warp = false;
    auto imported = clip_edit::prepareImportAudio(store, imp, 48000.0);
    if (!clip_edit::commitMaterial(store, imported).ok)
        throw std::runtime_error("linear clip fixture");
    const auto snap = engine::SnapshotBuilder::fromStore(store);
    const auto *track = snap ? snap->findTrack(22) : nullptr;
    const auto *clip = track && !track->clips.empty() ? track->clips.front().get() : nullptr;
    check(clip && clip->timeBase == 1 && clip->posNs && *clip->posNs == 0 &&
              clip->lengthNs && *clip->lengthNs == 1000385488 &&
              clip->posTicks + clip->lengthTicks == 5767982,
          "snapshot floors 44117-frame 44.1 kHz linear clip end to tick 5767982");
    if (!clip)
        return;
    auto whole = p.options().job;
    whole.beginSample = 0;
    ui::SongEnd end;
    end.include(*clip);
    whole.endSample = end.sample(*snap->tempo, end.position(*snap->tempo, 48000), 48000);
    const auto exportAudio = hear(p, "linear-end", engine::Precision::Float32, &whole);
    check(exportAudio.size() == 48019u * 2, "Whole Song includes the last sample of a linear clip");
    const clip_edit::RangeSelection floored{{22}, {0, clip->posTicks}, {0, clip->posTicks + clip->lengthTicks}};
    const std::array<std::int64_t, 1> picked{15};
    {
        const auto before = digestProject(store).text;
        auto bounced = clip_edit::prepareBounceSelection(store, p.options(), floored, picked, loader());
        check(bounced.ready(), bounced.error().empty() ? "unfrozen picked linear clip bounce prepares"
                                                       : bounced.error().c_str());
        if (bounced.ready()) {
            const auto committed = clip_edit::commitTrackBounce(store, bounced, 7);
            check(committed.ok, committed.error.empty() ? "commit unfrozen picked linear clip bounce"
                                                        : committed.error.c_str());
            if (committed.ok) {
                check(db.execAndGet("SELECT count(*) FROM clips WHERE track_id=22").getInt() == 1 &&
                          db.execAndGet("SELECT muted FROM clips WHERE id=15").getInt() == 1,
                      "unfrozen picked linear clip is muted whole with no 1-sample sliver");
                check(db.execAndGet("SELECT a.src_len_frames FROM audio_clips a JOIN clips c ON c.id=a.clip_id "
                                    "JOIN tracks t ON t.id=c.track_id WHERE t.name='Sibling (Bounce)'").getInt64() == 48019 &&
                          db.execAndGet("SELECT c.length_ns FROM clips c JOIN tracks t ON t.id=c.track_id "
                                        "WHERE t.name='Sibling (Bounce)'").getInt64() == 1000385488,
                      "unfrozen picked linear clip bounce renders all 48019 samples");
                check(History(store).undo().ok && digestProject(store).text == before,
                      "one Undo restores unfrozen linear clip bounce");
            }
        }
    }
    freezeSource(p, 22, 48019);
    {
        const auto before = digestProject(store).text;
        auto bounced = clip_edit::prepareBounceSelection(store, p.options(), floored, picked, loader());
        check(bounced.ready(), bounced.error().empty() ? "frozen picked linear clip bounce does not refuse"
                                                       : bounced.error().c_str());
        if (bounced.ready()) {
            const auto committed = clip_edit::commitTrackBounce(store, bounced, 7);
            check(committed.ok, committed.error.empty() ? "commit frozen picked linear clip bounce"
                                                        : committed.error.c_str());
            if (committed.ok) {
                check(db.execAndGet("SELECT muted FROM tracks WHERE id=22").getInt() == 1 &&
                          db.execAndGet("SELECT muted FROM clips WHERE id=15").getInt() == 0 &&
                          db.execAndGet("SELECT a.src_len_frames FROM audio_clips a JOIN clips c ON c.id=a.clip_id "
                                        "JOIN tracks t ON t.id=c.track_id WHERE t.name='Sibling (Bounce)'").getInt64() == 48019,
                      "frozen picked linear clip bounce renders all 48019 samples");
                check(History(store).undo().ok && digestProject(store).text == before,
                      "one Undo restores frozen linear clip bounce");
            }
        }
    }
}
void frozenSelectionCoverage() {
    Project p(std::vector<float>(2400, 0.25f)); // 25 ms stereo at 48 kHz
    auto &store = *p.store;
    freezeSource(p, 21, 1200);
    const auto state = digestProject(store).text;
    auto cut = clip_edit::prepareBounceSelection(store, p.options(), {{21}, {1, 4000000}, {1, 14000000}}, {}, loader());
    check(!cut.ready() && cut.error().find("all active clips") != std::string::npos &&
              digestProject(store).text == state,
          "SC-532: refuse 4-14 ms without splitting or silencing the rest of a frozen 25 ms clip");

    Project pair;
    clip_edit::ImportOptions extra;
    extra.source = pair.projectDirectory / "input.wav";
    extra.track = 21;
    extra.clipId = 9;
    extra.mediaId = 10;
    extra.at = {1, 32000000};
    auto imported = clip_edit::prepareImportAudio(*pair.store, extra, 48000);
    if (!clip_edit::commitMaterial(*pair.store, imported).ok) throw std::runtime_error("second frozen clip");
    freezeSource(pair, 21, 2880);
    const auto first = clip_edit::prepareBounceSelection(*pair.store, pair.options(), {{21}, {1, 0}, {1, 25000000}}, {}, loader());
    const std::array<std::int64_t, 1> picked{7};
    const auto one = clip_edit::prepareBounceSelection(*pair.store, pair.options(), {{21}, {1, 0}, {1, 60000000}}, picked, loader());
    check(!first.ready() && !one.ready(), "SC-532: a frozen track cannot lose an outside or unpicked active clip");
}
void nestedFrozenGroupBounce() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    db.exec("DELETE FROM routing WHERE id=80;"
            "INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES(11,'group','Inner',10,2);"
            "INSERT INTO mixer_strip(track_id) VALUES(11);"
            "UPDATE tracks SET parent_id=11 WHERE id=21");
    freezeSource(p, 11, 1200, true);
    check(db.execAndGet("SELECT frozen FROM tracks WHERE id=21").getInt() == 0 &&
              engine::SnapshotBuilder::fromStore(store)->findTrack(21)->frozenByGroup == 11,
          "SC-532: the inner Group owns the source clip's freeze");
    auto job = p.options().job;
    job.beginSample = 0;
    job.endSample = 1200;
    const auto state = digestProject(store).text;
    const auto before = hear(p, "nested-before", engine::Precision::Float32, &job);
    auto bounced = clip_edit::prepareBounceSelection(store, p.options(), {{10}, {1, 0}, {1, 25000000}}, {}, loader());
    check(bounced.ready(), bounced.error().empty() ? "SC-532: render the outer Group" : bounced.error().c_str());
    if (!bounced.ready()) return;
    const auto result = clip_edit::commitTrackBounce(store, bounced, 7);
    check(result.ok, result.error.empty() ? "SC-532: commit the outer Group bounce" : result.error.c_str());
    if (!result.ok) return;
    check(db.execAndGet("SELECT muted FROM tracks WHERE id=11").getInt() == 1 &&
              db.execAndGet("SELECT sum(muted) FROM tracks WHERE id IN (10,21)").getInt() == 0 &&
              db.execAndGet("SELECT muted FROM clips WHERE id=7").getInt() == 0,
          "SC-532: mute only the cached inner Group and leave its child intact");
    check(hear(p, "nested-after", engine::Precision::Float32, &job) == before &&
              std::any_of(before.begin(), before.end(), [](float v) { return v != 0; }),
          "SC-532: the outer Group bounce preserves audible playback");
    check(History(store).undo().ok && digestProject(store).text == state, "one Undo restores the nested Group");
    const auto cut = clip_edit::prepareBounceSelection(store, p.options(), {{10}, {1, 4000000}, {1, 14000000}}, {}, loader());
    check(!cut.ready() && cut.error().find("all active clips") != std::string::npos,
          "SC-532: partial coverage of the inner Group is refused before rendering");
    const auto child = clip_edit::prepareBounceSelection(store, p.options(), {{21}, {1, 0}, {1, 25000000}}, {}, loader());
    check(!child.ready(), "SC-532: a member alone cannot stand in for the frozen Group's mix");
}
void inPlace() {
    for (const auto precision :
         std::array<engine::Precision, 2>{engine::Precision::Float32, engine::Precision::Float64}) {
        Project p;
        p.store->db().exec("UPDATE mixer_strip SET input_gain_db=6 WHERE track_id=21;UPDATE tracks SET "
                           "record_armed=1 WHERE id=21;");
        const auto before = hear(p, "inplace-before", precision);
        const auto state = digestProject(*p.store).text;
        clip_edit::InPlaceBounceOptions options;
        options.sourceTrack = 21;
        options.clipId = 31;
        options.mediaId = 32;
        options.documentGeneration = 7;
        options.job = p.options().job;
        options.job.beginSample = 0;
        options.job.endSample = 1024;
        options.job.session.precision = precision;
        auto prepared = clip_edit::prepareBounceInPlace(*p.store, options, loader());
        check(prepared.ready(),
              prepared.error().empty() ? "whole-chain Bounce in Place prepared" : prepared.error().c_str());
        if (!prepared.ready())
            continue;
        check(digestProject(*p.store).text == state,
              "in-place preparation parks no live state before commit");
        const auto committed = clip_edit::commitTrackBounce(*p.store, prepared, 7);
        check(committed.ok, committed.error.empty()
                                ? "in-place replacement and parked chain share one undo step"
                                : committed.error.c_str());
        if (!committed.ok)
            continue;
        auto &db = p.store->db();
        check(db.execAndGet("SELECT count(*) FROM clips WHERE track_id=21").getInt() == 1 &&
                  db.execAndGet("SELECT id FROM clips WHERE track_id=21").getInt() == 31 &&
                  db.execAndGet("SELECT warp_enabled FROM audio_clips WHERE clip_id=31").getInt() == 0,
              "in-place render replaces the entire original material, Warp off");
        check(db.execAndGet("SELECT enabled FROM devices WHERE id=1").getInt() == 0 &&
                  db.execAndGet("SELECT input_gain_db FROM mixer_strip WHERE track_id=21").getDouble() == 0 &&
                  db.execAndGet("SELECT record_armed FROM tracks WHERE id=21").getInt() == 0 &&
                  db.execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=21").getDouble() == -6 &&
                  db.execAndGet("SELECT pan FROM mixer_strip WHERE track_id=21").getDouble() == 0.25,
              "baked input gain resets and inserts park while fader/pan remain live");
        processed = 0;
        const auto after = hear(p, "inplace-after", precision);
        check(processed == 0, "parked device DSP is never processed when playing the bounced file");
        bool matches = before.size() == after.size() && !before.empty();
        for (std::size_t i = 0; i < after.size() && matches; ++i)
            matches = std::abs(after[i] - before[i]) < 1e-7f;
        check(
            matches,
            "whole-chain in-place playback matches actual source without processing it twice in both widths");
        check(History(*p.store).undo().ok && digestProject(*p.store).text == state,
              "one in-place undo restores exact original clips, input gain and device state");
        check(History(*p.store).redo().ok &&
                  db.execAndGet("SELECT enabled FROM devices WHERE id=1").getInt() == 0,
              "in-place redo restores immutable render without rerunning source DSP");
    }
    Project sourceMidi;
    auto &midiDb = sourceMidi.store->db();
    midiDb.exec("UPDATE tracks SET kind='midi' WHERE id=21;"
                "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(1,'saved',0.75);");
    test::installMidiTrackOutputs(*sourceMidi.store);
    midiDb.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(81,'midi','Sender',81);"
                "INSERT INTO midi_track_outputs VALUES(81,21,3)");
    const auto midiState = digestProject(*sourceMidi.store).text;
    clip_edit::InPlaceBounceOptions replace;
    replace.sourceTrack = 21;
    replace.clipId = 31;
    replace.mediaId = 32;
    replace.documentGeneration = 7;
    replace.job = sourceMidi.options().job;
    replace.job.beginSample = 0;
    replace.job.endSample = 1024;
    replace.replaceDevices = true;
    auto replaced = clip_edit::prepareBounceInPlace(*sourceMidi.store, replace, loader());
    const auto replacedResult = clip_edit::commitTrackBounce(*sourceMidi.store, replaced, 7);
    check(replacedResult.ok && midiDb.execAndGet("SELECT kind FROM tracks WHERE id=21").getString() == "audio" &&
              midiDb.execAndGet("SELECT count(*) FROM devices WHERE id=1").getInt() == 0,
          replacedResult.error.empty() ? "Bounce in Place can convert MIDI to audio and remove baked devices" : replacedResult.error.c_str());
    if (replacedResult.ok) {
        check(midiDb.execAndGet("SELECT count(*) FROM midi_track_outputs").getInt() == 0,
              "SC-277: Bounce in Place removes the incoming MIDI To route");
        check(History(*sourceMidi.store).undo().ok && digestProject(*sourceMidi.store).text == midiState &&
                  midiDb.execAndGet("SELECT count(*) FROM midi_track_outputs WHERE track_id=81 AND destination_track_id=21 AND channel=3").getInt() == 1,
              "one Undo restores the MIDI track, its incoming route and removed device with its state");
    }
    Project restricted;
    clip_edit::InPlaceBounceOptions options;
    options.sourceTrack = 21;
    options.clipId = 31;
    options.mediaId = 32;
    options.job = restricted.options().job;
    options.job.beginSample = 0;
    options.job.endSample = 100;
    auto partial = clip_edit::prepareBounceInPlace(*restricted.store, options, loader());
    check(!partial.ready() && partial.error().find("every clip") != std::string::npos,
          "partial whole-chain bounce refuses to disable effects for unrendered material");
    options.job.endSample = 1024;
    restricted.store->db().exec("INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) "
                                "VALUES(90,'track',22,'track',21,'main')");
    auto incoming = clip_edit::prepareBounceInPlace(*restricted.store, options, loader());
    check(!incoming.ready() && incoming.error().find("incoming") != std::string::npos,
          "live incoming main audio refuses a double-summed in-place replacement");
}
void inPlaceManualArm() {
    Project p;
    auto &store = *p.store;
    OpJournal journal(store);
    const auto armed = [&] { return engine::SnapshotBuilder::fromStore(store)->findTrack(21)->recordArmed; };
    const auto arm = [&] {
        OpRequest change;
        change.opType = "session.setTrackArm";
        change.payload = {{"id", 21}, {"armed", true}};
        return journal.commit(change).ok;
    };
    const auto before = journal.headSeq();
    clip_edit::InPlaceBounceOptions options;
    options.sourceTrack = 21;
    options.clipId = 31;
    options.mediaId = 32;
    options.documentGeneration = 7;
    options.job = p.options().job;
    options.job.beginSample = 0;
    options.job.endSample = 1024;
    auto prepared = clip_edit::prepareBounceInPlace(store, options, loader());
    check(prepared.ready() && arm() && armed() && journal.headSeq() == before,
          "manual Arm made while a Bounce in Place is pending does not change its starting undo head");
    check(!clip_edit::commitTrackBounce(store, prepared, 8).ok && armed(),
          "a refused Bounce in Place preserves the live Arm switch");
    check(clip_edit::commitTrackBounce(store, prepared, 7).ok && !armed(),
          "committing Bounce in Place disarms the manually armed source");
    History history(store);
    check(history.undo().ok && journal.headSeq() == before && !armed(),
          "one Undo restores the source without replaying its manual Arm switch");
    check(arm() && history.redo().ok && armed(), "Redo keeps a newer manual Arm switch");
}
void writeSwitch(Store &store, std::int64_t lane, bool enabled = true) {
    AutomationPoint on{};
    on.point_id = 1;
    on.value = enabled ? 1.0 : 0.0;
    const std::array<AutomationPoint, 1> points{on};
    if (!store.putAutomationData(lane, {}, writeStream<AutomationPoint>(FourCC::Automation, points)))
        throw std::runtime_error("cannot write automation fixture");
}
void inPlaceRefusesPreFxTap() {
    auto makeOptions = [](const Project &p, bool replaceDevices) {
        clip_edit::InPlaceBounceOptions options;
        options.sourceTrack = 21;
        options.clipId = 31;
        options.mediaId = 32;
        options.documentGeneration = 7;
        options.replaceDevices = replaceDevices;
        options.job = p.options().job;
        options.job.beginSample = 0;
        options.job.endSample = 1024;
        return options;
    };
    {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(42,'return','Return',3);"
                "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,ord,gain_db,pan,pre_fader,enabled) "
                "VALUES(82,'track',21,'track',42,'send',0,0,0,1,1);"
                "INSERT INTO routing_send_taps(routing_id,tap) VALUES(82,'pre_fx');");
        const auto state = digestProject(store).text;
        const auto refusedReplace = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        const auto refusedPark = clip_edit::prepareBounceInPlace(store, makeOptions(p, false), loader());
        check(!refusedReplace.ready() && refusedReplace.error().find("Pre FX") != std::string::npos &&
                  !refusedPark.ready() && refusedPark.error().find("Pre FX") != std::string::npos &&
                  digestProject(store).text == state,
              "Bounce in Place refuses when an enabled insert would turn a Pre FX send wet");
        db.exec("UPDATE devices SET enabled=0 WHERE id=1; UPDATE mixer_strip SET input_gain_db=6 WHERE track_id=21;");
        const auto refusedGain = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(!refusedGain.ready() && refusedGain.error().find("Pre FX") != std::string::npos,
              "Bounce in Place refuses when nonzero input gain would alter a Pre FX send");
        db.exec("UPDATE mixer_strip SET input_gain_db=0 WHERE track_id=21;");
        const auto allowedDry = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(allowedDry.ready(),
              allowedDry.error().empty() ? "Bounce in Place succeeds with Pre FX send when nothing post-PreFX is baked"
                                         : allowedDry.error().c_str());
    }
    {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("INSERT INTO device_chains(id,track_id) VALUES(2,22);"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,2,0,1,'KeyTarget');"
                "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,ord,gain_db,pan,pre_fader,enabled) "
                "VALUES(83,'track',21,'device',2,'sidechain',0,0,0,1,1);"
                "INSERT INTO routing_key_taps(routing_id,tap) VALUES(83,'pre_fx');");
        const auto state = digestProject(store).text;
        const auto refused = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(!refused.ready() && refused.error().find("Pre FX") != std::string::npos &&
                  digestProject(store).text == state,
              "Bounce in Place refuses when an enabled insert would turn a Pre FX sidechain wet");
        db.exec("UPDATE routing_key_taps SET tap='post_fx' WHERE routing_id=83;");
        const auto allowed = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(allowed.ready(),
              allowed.error().empty() ? "changing sidechain tap to Post FX allows Bounce in Place"
                                      : allowed.error().c_str());
    }
    {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,pre_fader) "
                "VALUES(83,'track',21,'device',1,'sidechain',1);"
                "INSERT INTO routing_key_taps(routing_id,tap) VALUES(83,'pre_fx');");
        const auto state = digestProject(store).text;
        const auto parked = clip_edit::prepareBounceInPlace(store, makeOptions(p, false), loader());
        check(!parked.ready() && parked.error().find("Pre FX") != std::string::npos,
              "a parked device keeps its dry self-key");
        auto removed = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(removed.ready(), removed.error().empty() ? "removing the device also removes its own Pre FX key"
                                                      : removed.error().c_str());
        if (removed.ready()) {
            const auto result = clip_edit::commitTrackBounce(store, removed, 7);
            check(result.ok && db.execAndGet("SELECT count(*) FROM routing WHERE id=83").getInt() == 0 &&
                      History(store).undo().ok && digestProject(store).text == state,
                  "self-key disappears with its device and returns on Undo");
        }
    }
    {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("UPDATE tracks SET kind='instrument' WHERE id=21;"
                "UPDATE devices SET plugin_ref_id=NULL,is_rack=1,rack_kind=NULL WHERE id=1;"
                "INSERT INTO device_chains(id,parent_device_id) VALUES(2,1);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(2,'vst3','test.notes','Notes','instrument');"
                "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(2,2,0,2,'Notes');"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(42,'return','Return',3);"
                "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,pre_fader) "
                "VALUES(82,'track',21,'track',42,'send',1);"
                "INSERT INTO routing_send_taps(routing_id,tap) VALUES(82,'pre_fx');");
        const auto allowed = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(allowed.ready(), allowed.error().empty() ? "Pre FX is after an inferred Instrument Rack"
                                                      : allowed.error().c_str());
        db.exec("INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(3,1,1,1,'Insert')");
        const auto refused = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
        check(!refused.ready() && refused.error().find("Pre FX") != std::string::npos,
              "an audio effect after the inferred rack still changes the Pre FX send");
    }
    {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        db.exec("UPDATE devices SET enabled=0 WHERE id=1;"
                "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,enabled) "
                "VALUES(91,'device',1,'enabled','enum',1);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(42,'return','Return',3);"
                "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,pre_fader) "
                "VALUES(82,'track',21,'track',42,'send',1);"
                "INSERT INTO routing_send_taps(routing_id,tap) VALUES(82,'pre_fx');");
        writeSwitch(store, 91, false);
        check(clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader()).ready(),
              "an off-only activator leaves the bypassed device dry");
        writeSwitch(store, 91);
        processed = 0;
        (void)hear(p, "active", engine::Precision::Float32);
        check(processed > 0, "Device Activator automation actually runs the bypassed effect");
        for (const bool replace : {false, true}) {
            const auto refused = clip_edit::prepareBounceInPlace(store, makeOptions(p, replace), loader());
            check(!refused.ready() && refused.error().find("Pre FX") != std::string::npos,
                  "an automated insert cannot turn a dry send wet");
        }
        db.exec("UPDATE automation_lanes SET enabled=0 WHERE id=91");
        check(clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader()).ready(),
              "a disabled Device Activator lane leaves a bypassed insert dry");
        db.exec("UPDATE automation_lanes SET enabled=1 WHERE id=91;"
                "UPDATE routing_send_taps SET tap='post_fx' WHERE routing_id=82");
        const auto state = digestProject(store).text;
        auto parked = clip_edit::prepareBounceInPlace(store, makeOptions(p, false), loader());
        const auto committed = clip_edit::commitTrackBounce(store, parked, 7);
        check(committed.ok, committed.error.c_str());
        if (committed.ok) {
            processed = 0;
            (void)hear(p, "parked", engine::Precision::Float32);
            check(processed == 0 && db.execAndGet("SELECT enabled FROM automation_lanes WHERE id=91").getInt() == 0,
                  "parking the insert also parks its activator so it cannot process twice");
            check(History(store).undo().ok && digestProject(store).text == state,
                  "one Undo restores the Device Activator with its points and bypass");
        }
    }
    for (const bool frozen : {false, true}) {
        Project p;
        auto &store = *p.store;
        auto &db = store.db();
        if (!db.tableExists("track_inputs")) {
            std::ifstream schema(fs::path(__FILE__).parent_path().parent_path() /
                                 "docs/format/pending/track-routing-1.31.sql");
            if (!schema)
                throw std::runtime_error("missing staged Audio From schema");
            db.exec(std::string{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()});
        }
        db.exec("INSERT INTO track_inputs(track_id,source_track_id,tap) VALUES(22,21,'pre_fx')");
        if (frozen)
            freezeSource(p, 21, 1200);
        const auto state = digestProject(store).text;
        if (frozen) {
            const auto refused = freeze::flatten(store, 21, 31);
            check(!refused.ok && refused.error.find("Pre FX") != std::string::npos &&
                      digestProject(store).text == state,
                  "Flatten preserves a different track's dry Audio From input");
        } else {
            for (const bool replace : {false, true}) {
                const auto refused = clip_edit::prepareBounceInPlace(store, makeOptions(p, replace), loader());
                check(!refused.ready() && refused.error().find("Pre FX") != std::string::npos &&
                          digestProject(store).text == state,
                      "Bounce in Place preserves a different track's dry Audio From input");
            }
            db.exec("UPDATE track_inputs SET tap='post_fx' WHERE track_id=22");
            const auto allowed = clip_edit::prepareBounceInPlace(store, makeOptions(p, true), loader());
            check(allowed.ready(), allowed.error().empty() ? "Post FX Audio From permits Bounce in Place"
                                                          : allowed.error().c_str());
        }
    }
}
void wholeSongRates() {
    engine::ClipNode clip;
    clip.timeBase = 1;
    clip.posNs = 0;
    const auto rangeAt = [&](const engine::TempoMap &tempo, std::int64_t ns, int projectRate) {
        clip.lengthNs = ns;
        clip.lengthTicks = tempo.storedNanosecondsToTicks(ns);
        ui::SongEnd end;
        end.include(clip);
        return ui::ExportRange{0, end.position(tempo, projectRate), end};
    };
    const engine::TempoMap steady{{{0, 120, 0}}};
    ui::ExportChoices choices;
    const auto song = rangeAt(steady, 91666667, 48000);
    choices.lengthTicks = song.length;
    choices.songEnd = song.songEnd;
    choices.sampleRate = 44100;
    check(ui::exportJob(choices, {}, "song.wav", steady).endSample == 4043,
          "Whole Song keeps the 4043rd sample after switching from 48 to 44.1 kHz");
    auto &batch = choices.batch;
    batch.advanced = true;
    batch.sources = {0};
    batch.parts = {{"Whole song", 0, song.length, true, song.songEnd}};
    for (auto part : ui::partsBetweenLocators({{"Intro", 0}, {"End", 1000}}, song.length, song.songEnd)) {
        part.on = true;
        batch.parts.push_back(part);
    }
    for (const int rate : {48000, 44100}) {
        ui::ExportFormat format;
        format.sampleRate = rate;
        batch.formats.push_back(format);
    }
    const auto jobs = ui::exportJobs(choices, {}, {}, steady);
    check(jobs.size() == 6 && jobs[0].endSample == 4400 && jobs[1].endSample == 4043 &&
              jobs[2].endSample == jobs[4].beginSample && jobs[3].endSample == jobs[5].beginSample &&
              jobs[4].endSample == 4400 && jobs[5].endSample == 4043,
          "Whole Song and the last locator end independently for each format card");
    check(ui::exportSample(steady, rangeAt(steady, 2947846, 48000).length, 48000) == 141,
          "jump past the last locator does not add silence to a 130-frame 44.1 kHz clip");
    engine::ClipNode beat;
    beat.lengthTicks = 5765760;
    auto mixed = song.songEnd;
    mixed.include(beat);
    check(mixed.position(steady, 48000) == beat.lengthTicks &&
              mixed.sample(steady, beat.lengthTicks, 44100) == ui::exportSample(steady, beat.lengthTicks, 44100),
          "a later beat clip wins over an earlier linear endpoint");
    clip.posNs = 1000000000;
    clip.lengthNs = 91666667;
    mixed.include(clip);
    check(mixed.sample(steady, mixed.position(steady, 48000), 44100) == 48143,
          "a later linear clip keeps its position across a second boundary");
    clip.posNs = 0;
    int longEnds = 0, shortEnds = 0, wrongJumps = 0;
    for (const double bpm : {20., 60., 91.25, 120., 128., 173., 340., 999.}) {
        engine::TempoMap tempo{{{0, bpm, 0}}};
        for (const int source : {44100, 48000, 96000})
            for (std::int64_t frames = 1; frames <= 5000; ++frames) {
                const auto ns = (frames * 1000000000 + source / 2) / source;
                const auto expected = [ns](int rate) { return (ns * rate + 500000000) / 1000000000; };
                const auto range = rangeAt(tempo, ns, 48000);
                wrongJumps += ui::exportSample(tempo, range.length, 48000) != expected(48000);
                for (const int rate : ui::kExportSampleRates) {
                    const auto samples = range.songEnd.sample(tempo, range.length, rate);
                    longEnds += samples > expected(rate);
                    shortEnds += samples < expected(rate);
                }
            }
    }
    std::printf("whole song: %d long, %d short, %d locator mismatches\n", longEnds, shortEnds, wrongJumps);
    check(longEnds == 0 && shortEnds == 0 && wrongJumps == 0, "linear song ends agree with playback at all export rates");
}
void addTone(Store &store, std::int64_t sender) {
    store.db().exec("UPDATE clips SET muted=1,track_id=22 WHERE id=7;"
                    "UPDATE tracks SET kind='instrument' WHERE id=21;"
                    "UPDATE plugin_refs SET subtype='instrument' WHERE id=1;"
                    "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(9," +
                    std::to_string(sender) + ",'midi',0,0,200000)");
    NoteRecord note{};
    note.note_id = 1;
    note.start_ticks = 2000;
    note.dur_ticks = 180000;
    note.key = 60;
    note.vel_on = 100;
    note.probability = 10000;
    const std::array<NoteRecord, 1> notes{note};
    if (!store.putEventStream(9, "notes", writeStream<NoteRecord>(FourCC::Notes, notes)))
        throw std::runtime_error("could not write the instrument note");
}
std::vector<float> bouncePcm(Project &p, clip_edit::TrackBounce &bounce, std::int64_t track = 0) {
    auto &store = *p.store;
    const auto state = digestProject(store).text;
    if (!bounce.ready()) throw std::runtime_error(bounce.error());
    const auto committed = clip_edit::commitTrackBounce(store, bounce, 7);
    if (!committed.ok) throw std::runtime_error(committed.error);
    SQLite::Statement file(store.db(), "SELECT rel_path FROM media_files JOIN audio_clips ON media_id=media_files.id "
                           "JOIN clips ON clip_id=clips.id JOIN tracks ON track_id=tracks.id "
                           "WHERE clips.muted=0 AND (tracks.id=? OR (?=0 AND tracks.name LIKE '% (Bounce)'))");
    file.bind(1, track);
    file.bind(2, track);
    if (!file.executeStep()) throw std::runtime_error("no bounced file");
    audio::WavReader wav(p.projectDirectory / media::pathFromUtf8(file.getColumn(0).getString()));
    file.reset();
    std::vector<float> pcm(1024 * 2);
    check(wav.frames() == 1024 && wav.read(pcm.data(), 1024) == 1024, "read the bounced note");
    check(History(store).undo().ok && digestProject(store).text == state, "Undo restores all gates and routes");
    return pcm;
}
void nestedDrumReturn() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    test::installChainMix(store);
    if (!test::installDrumChains(store)) throw std::runtime_error("missing drum sends");
    addTone(store, 21);
    db.exec("DELETE FROM routing WHERE id=80;"
            "UPDATE tracks SET parent_id=41 WHERE id=10;"
            "INSERT INTO tracks(id,kind,name,parent_id,index_in_parent) VALUES(42,'return','Room',10,2);"
            "INSERT INTO devices(id,chain_id,ord,is_rack,rack_kind) VALUES(10,1,1,1,'drum');"
            "INSERT INTO device_chains(id,parent_device_id,ord) VALUES(11,10,0),(12,10,1);"
            "UPDATE devices SET chain_id=11 WHERE id=1;"
            "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,is_return) "
            "VALUES(11,60,60,0),(12,NULL,NULL,1);"
            "INSERT INTO rack_chain_sends(id,chain_id,return_chain_id) VALUES(20,11,12);"
            "INSERT INTO rack_chain_sends(id,chain_id,return_track_id) VALUES(21,12,42)");
    const auto render = [&] {
        auto bounce = clip_edit::prepareBounceSelection(store, p.options(), {{10}, {1, 0}, {1, 21333333}}, {}, loader());
        return bouncePcm(p, bounce);
    };
    const auto open = render();
    db.exec("UPDATE tracks SET muted=1 WHERE id=42");
    const auto dry = render();
    check(open[512] > dry[512] && dry[512] > 0, "the grouped return adds to the dry pad");
    db.exec("UPDATE tracks SET muted=0 WHERE id=42; UPDATE tracks SET muted=1 WHERE id=41");
    check(render() == open, "an enclosing mute cannot remove the Drum Rack return");
    db.exec("UPDATE tracks SET muted=0 WHERE id=41;"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,value_domain,enabled) "
            "VALUES(91,'track',41,'mute','enum',1)");
    writeSwitch(store, 91);
    check(render() == open, "an enclosing mute envelope cannot remove the Drum Rack return");
    db.exec("UPDATE automation_lanes SET owner_id=10 WHERE id=91");
    const auto silent = render();
    check(std::ranges::all_of(silent, [](float value) { return value == 0; }),
          "the selected group's own mute envelope still plays");
}
void outsideSolo() {
    Project p;
    auto &store = *p.store;
    auto &db = store.db();
    test::installMidiTrackOutputs(store);
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(81,'midi','Sender',3),(82,'audio','Other',4);"
            "INSERT INTO midi_track_outputs VALUES(81,21,3);DELETE FROM routing WHERE id=80");
    addTone(store, 81);
    auto options = p.options();
    options.job.beginSample = 0;
    options.job.endSample = 1024;
    options.muteOriginal = false;
    options.copyMixerSettings = true;
    const auto direct = [&](bool withPin = false) {
        render::Control control;
        if (withPin) control.pinnedProject = render::PinnedProject::capture(store);
        auto bounce = clip_edit::prepareBounceToNewTrack(store, options, loader(), std::move(control));
        return bouncePcm(p, bounce, options.newTrack);
    };
    const auto inPlace = [&](bool withPin = false) {
        clip_edit::InPlaceBounceOptions replace;
        replace.sourceTrack = 21;
        replace.clipId = 31;
        replace.mediaId = 32;
        replace.documentGeneration = 7;
        replace.job = options.job;
        replace.replaceDevices = true;
        render::Control control;
        if (withPin) control.pinnedProject = render::PinnedProject::capture(store);
        auto bounce = clip_edit::prepareBounceInPlace(store, replace, loader(), std::move(control));
        return bouncePcm(p, bounce, 21);
    };
    const auto clean = direct();
    check(clean[512] > 0 && inPlace() == clean, "both track commands print notes forwarded over MIDI To");
    db.exec("UPDATE tracks SET soloed=1 WHERE id=82");
    check(direct() == clean, "outside Solo leaves the MIDI To sender audible on a new track");
    check(direct(true) == clean, "pre-pinned Bounce to New Track ignores outside Solo on MIDI To");
    check(inPlace() == clean, "outside Solo leaves the MIDI To sender audible in place");
    check(inPlace(true) == clean, "pre-pinned Bounce Track in Place ignores outside Solo on MIDI To");
    db.exec("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(10,21,'midi',0,0,200000)");
    auto selection = clip_edit::prepareBounceSelection(store, options, {{21}, {1, 0}, {1, 21333333}}, {}, loader());
    check(bouncePcm(p, selection) == clean, "the selected receiver also keeps its forwarded notes");
    db.exec("DELETE FROM clips WHERE id=10");
    db.exec("UPDATE tracks SET muted=1 WHERE id=81");
    const auto muted = direct();
    check(std::ranges::all_of(muted, [](float value) { return value == 0; }), "a muted MIDI sender stays muted");
    db.exec("UPDATE tracks SET muted=0 WHERE id=81; UPDATE tracks SET soloed=0 WHERE id=82");
    options.sourceTrack = 10;
    options.copyMixerSettings = false;
    const auto bus = direct();
    check(bus[512] > 0, "the direct group command prints the receiving instrument");
    db.exec("UPDATE tracks SET soloed=1 WHERE id=82");
    check(direct() == bus, "direct group bounce ignores outside Solo");
    check(direct(true) == bus, "pre-pinned direct group bounce ignores outside Solo");
    db.exec("UPDATE tracks SET soloed=0 WHERE id=82; UPDATE tracks SET muted=1 WHERE id=10");
    check(direct() == bus, "direct group bounce ignores its static mute");
    check(direct(true) == bus, "pre-pinned direct group bounce ignores its static mute");
}
void failureRecovery() {
    Project p;
    auto options = p.options();
    auto &db = p.store->db();
    db.exec("CREATE TABLE future_deferred(id INTEGER PRIMARY KEY,parent INTEGER REFERENCES tracks(id) "
            "DEFERRABLE INITIALLY DEFERRED) STRICT;CREATE TEMP TRIGGER fail_bounce AFTER INSERT ON clips BEGIN "
            "INSERT INTO future_deferred VALUES(new.id,9999);END;");
    const auto before = digestProject(*p.store).text;
    const auto assets = p.assets();
    auto prepared = clip_edit::prepareBounceToNewTrack(*p.store, options, loader());
    check(prepared.ready(), "track bounce prepared before deferred SQL fault");
    const auto failed = clip_edit::commitTrackBounce(*p.store, prepared, 7);
    check(!failed.ok && digestProject(*p.store).text == before && p.assets() == assets,
          "late track-bounce SQL fault restores sibling order/mute and removes only its own publication");
    db.exec("DROP TRIGGER temp.fail_bounce;DROP TABLE future_deferred;");
    check(clip_edit::commitTrackBounce(*p.store, prepared, 7).ok,
          "same track-bounce job retries after late SQL failure without rerendering");
    Project stale;
    options = stale.options();
    auto capture = clip_edit::prepareBounceToNewTrack(*stale.store, options, loader());
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 21}, {"name", "Newer"}};
    check(OpJournal(*stale.store).commit(rename).ok, "intervening source-track edit");
    const auto rejected = clip_edit::commitTrackBounce(*stale.store, capture, 7);
    check(!rejected.ok && rejected.stale &&
              stale.store->db().execAndGet("SELECT count(*) FROM tracks WHERE id=30").getInt() == 0,
          "stale track-bounce head refuses before sibling creation/publication");
    options = stale.options();
    options.routingId = 0;
    check(!clip_edit::prepareBounceToNewTrack(*stale.store, options, loader()).ready(),
          "explicit Main destination requires an allocated routing identity");
    std::stop_source stop;
    stop.request_stop();
    render::Control control;
    control.stop = stop.get_token();
    options = stale.options();
    check(!clip_edit::prepareBounceToNewTrack(*stale.store, options, loader(), control).ready(),
          "cancelled track bounce never creates a track");
    Project lockedParent;
    lockedParent.store->db().exec("UPDATE tracks SET locked=1 WHERE id=10");
    const auto lockedBefore = digestProject(*lockedParent.store).text;
    auto lockedNew = clip_edit::prepareBounceToNewTrack(*lockedParent.store, lockedParent.options(), loader());
    auto lockedSel = clip_edit::prepareBounceSelection(*lockedParent.store, lockedParent.options(),
                                                       {{21}, {1, 0}, {1, 21333333}}, {}, loader());
    clip_edit::InPlaceBounceOptions lockedInPlaceOpts;
    lockedInPlaceOpts.sourceTrack = 21;
    lockedInPlaceOpts.clipId = 31;
    lockedInPlaceOpts.mediaId = 32;
    lockedInPlaceOpts.documentGeneration = 7;
    lockedInPlaceOpts.job = lockedParent.options().job;
    lockedInPlaceOpts.job.beginSample = 0;
    lockedInPlaceOpts.job.endSample = 1024;
    auto lockedInPlace = clip_edit::prepareBounceInPlace(*lockedParent.store, lockedInPlaceOpts, loader());
    check(!lockedNew.ready() && !lockedSel.ready() && !lockedInPlace.ready() &&
              digestProject(*lockedParent.store).text == lockedBefore,
          "a locked enclosing group refuses Bounce to New Track, Bounce Selection and Bounce in Place on its child");
    Project lockedChild;
    lockedChild.store->db().exec("UPDATE tracks SET locked=1 WHERE id=21");
    const auto lockedChildBefore = digestProject(*lockedChild.store).text;
    auto lockedGroupSel = clip_edit::prepareBounceSelection(*lockedChild.store, lockedChild.options(),
                                                            {{10}, {1, 0}, {1, 21333333}}, {}, loader());
    auto lockedGroupOpts = lockedChild.options();
    lockedGroupOpts.sourceTrack = 10;
    auto lockedGroupNew = clip_edit::prepareBounceToNewTrack(*lockedChild.store, lockedGroupOpts, loader());
    check(!lockedGroupSel.ready() && !lockedGroupNew.ready() &&
              digestProject(*lockedChild.store).text == lockedChildBefore,
          "an unlocked group with a locked child refuses Group Bounce Selection and Group Bounce to New Track");
}
void bounceCopiesTrackOutputs() {
    Project p;
    auto &db = p.store->db();
    if (!db.tableExists("track_outputs")) {
        std::ifstream schema(fs::path(__FILE__).parent_path().parent_path() /
                             "docs/format/pending/track-routing-1.31.sql");
        if (!schema)
            throw std::runtime_error("missing staged track-routing-1.31.sql");
        db.exec(std::string{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()});
    }
    db.exec("INSERT INTO track_outputs(track_id,mode,output_ref) VALUES(21,'sends_only',NULL)");
    const auto beforeSendsOnly = digestProject(*p.store).text;
    auto opts = p.options();
    opts.copyMixerSettings = true;
    opts.job.beginSample = 0;
    opts.job.endSample = 1200;
    auto bouncedSends = clip_edit::prepareBounceToNewTrack(*p.store, opts, loader());
    check(bouncedSends.ready() && clip_edit::commitTrackBounce(*p.store, bouncedSends, 7).ok,
          "Bounce to New Track commits for a Sends Only track");
    SQLite::Statement q1(db, "SELECT mode,COALESCE(output_ref,'') FROM track_outputs WHERE track_id=30");
    check(q1.executeStep() && q1.getColumn(0).getString() == "sends_only" && q1.getColumn(1).getString().empty(),
          "Bounce to New Track preserves Sends Only track_outputs when copying mixer settings");
    check(History(*p.store).undo().ok && digestProject(*p.store).text == beforeSendsOnly,
          "one Undo removes the bounced track and its copied Sends Only output mode");
    db.exec("UPDATE track_outputs SET mode='ext_out',output_ref='ext:stereo:3' WHERE track_id=21");
    const auto beforeExtOut = digestProject(*p.store).text;
    auto bouncedExt = clip_edit::prepareBounceToNewTrack(*p.store, opts, loader());
    check(bouncedExt.ready() && clip_edit::commitTrackBounce(*p.store, bouncedExt, 7).ok,
          "Bounce to New Track commits for an Ext. Out track");
    SQLite::Statement q2(db, "SELECT mode,COALESCE(output_ref,'') FROM track_outputs WHERE track_id=30");
    check(q2.executeStep() && q2.getColumn(0).getString() == "ext_out" && q2.getColumn(1).getString() == "ext:stereo:3",
          "Bounce to New Track preserves Ext. Out track_outputs channel pair when copying mixer settings");
    check(History(*p.store).undo().ok && digestProject(*p.store).text == beforeExtOut,
          "one Undo removes the bounced track and its copied Ext. Out output mode");
}
void exportBatchFilenameLengthPreflight() {
    ui::ExportChoices longName;
    longName.batch.advanced = true;
    longName.batch.projectRate = 48000;
    longName.batch.folder = fs::path("out");
    longName.batch.sources = {7};
    longName.batch.names = {{7, "Drums"}};
    longName.batch.parts = {{"Whole song", 0, textproj::kWhole, true}};
    ui::ExportFormat fmt;
    fmt.name = "WAV 24 bit";
    fmt.container = "WAV";
    fmt.on = true;
    longName.batch.formats = {fmt};
    longName.batch.pattern = {{ui::ExportNamePart::Kind::Song, {}}};
    std::string cjk;
    for (int i = 0; i < 66; ++i)
        cjk += "\xe3\x81\x82"; // 66 * 3 = 198 UTF-8 bytes; + ".wav" = 202 bytes > 200
    longName.batch.song = cjk;
    const auto refusedOver = ui::exportBatchRefusals(longName);
    check(!refusedOver.empty() && refusedOver.front().find("200 UTF-8 bytes") != std::string::npos,
          "a 198-byte multi-byte stem plus .wav is refused before export starts");
    longName.batch.song = std::string(196, 'a'); // 196 + 4 (".wav") = 200 bytes exact
    check(ui::exportBatchRefusals(longName).empty(), "a 200-byte final .wav filename is admitted");
    longName.batch.formats[0].container = "AIFF"; // 196 + 5 (".aiff") = 201 bytes > 200
    check(!ui::exportBatchRefusals(longName).empty(),
          "a 196-byte stem plus 5-byte .aiff suffix is refused before export starts");
}
} // namespace
int main() {
    try {
        selectionBounce();
        command();
        wetCopy();
        groupMutedOrExternalSoloBounce();
        groupSelectionBounce();
        frozenWetCopy();
        linearClipRoundedEndBounce();
        frozenSelectionCoverage();
        nestedFrozenGroupBounce();
        inPlace();
        inPlaceManualArm();
        inPlaceRefusesPreFxTap();
        wholeSongRates();
        nestedDrumReturn();
        outsideSolo();
        failureRecovery();
        bounceCopiesTrackOutputs();
        exportBatchFilenameLengthPreflight();
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("track bounce: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
