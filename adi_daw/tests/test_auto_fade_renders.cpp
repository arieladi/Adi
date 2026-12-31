// SPDX-License-Identifier: AGPL-3.0-or-later
// Auto Fades are heard in every render as in playback (F11 of the check of 23 December; SC-687).
// Through the document the window uses: two overlapping clips dropped on an audio track, the
// song's Auto Fades set as the Auto Fades box commits them, then played, exported as the Export
// page starts its render, frozen and bounced in place. Each must keep the fade in, the crossfade
// and the fade out. Before the fix only playback had them: the file, the frozen track and the
// bounced clip had hard edges and both clips at full level where they overlap. A track frozen without
// Auto Fades shows stale once they are turned on, and its song still opens.
#include "adi/audio/wav_file.hpp"
#include "adi/auto_fades.hpp"
#include "adi/consolidate.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/session.hpp"
#include "adi/history.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/ui/export_choices.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include "track_render_wait.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace adi;
namespace fs = std::filesystem;
using Command = ui::TransportMailbox::Command;
constexpr int kFrames = 512;
constexpr int kRate = 48000;
constexpr std::int64_t kTrack = 4;          // the new song's audio track
constexpr std::int64_t kClip = kRate;       // one second: two beats at the new song's 120 BPM
constexpr std::int64_t kSecond = kRate / 2; // the second clip starts a beat in
constexpr std::int64_t kEnd = kSecond + kClip;
constexpr double kRampMs = 10.;
constexpr std::int64_t kRamp = kRate / 100; // 10 ms
int checks = 0, failures = 0;

void check(bool condition, const std::string &message) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL %s\n", message.c_str());
    }
}

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

fs::path writeProgram(const fs::path &folder) {
    const auto wav = folder / "program.wav";
    audio::WavWriter writer(wav, kRate, 1, audio::WavFormat::Float32);
    std::vector<float> samples(static_cast<std::size_t>(kClip), .25f);
    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    writer.close();
    return wav;
}

struct Song {
    fs::path path;
    std::unique_ptr<ui::ProjectDocument> document;
    std::array<float, kFrames> left{}, right{};
    float *out[2]{left.data(), right.data()};
    engine::AudioIo io{out, nullptr, 2, 0, kFrames};
    std::int64_t milliseconds = 0;

    ui::ProjectDocument &doc() { return *document; }
    void tick() {
        milliseconds += 16;
        document->tick(milliseconds);
    }
    void block() {
        if (auto *clips = document->session().clips()) (void)clips->prime(std::chrono::seconds(5));
        left.fill(0.f);
        right.fill(0.f);
        document->process(io);
        io.streamTimeSamples += kFrames;
    }
    // Play from the song's start as the window does and keep the left output from the first rolling block.
    std::vector<float> play(std::int64_t frames) {
        (void)document->mailbox().post(Command::Stop);
        block();
        require(document->mailbox().post(Command::Locate, std::int64_t{0}) && document->mailbox().post(Command::Play),
                "post Locate and Play");
        std::vector<float> heard;
        auto &transport = document->session().transport();
        for (int waited = 0; static_cast<std::int64_t>(heard.size()) < frames; ++waited) {
            require(waited < 20000, "the song never started playing");
            block();
            if (heard.empty() && !transport.playing()) continue;
            heard.insert(heard.end(), left.begin(), left.end());
            if (waited % 8 == 7) tick();
        }
        (void)document->mailbox().post(Command::Stop);
        block();
        tick();
        heard.resize(static_cast<std::size_t>(frames));
        return heard;
    }
    void waitForTrackRender(const std::string &what) {
        const auto wait = test::waitWhileAdvancing([&] { return doc().trackRenderRunning(); }, [&] { tick(); },
                                                   std::chrono::seconds(30), std::chrono::seconds(300));
        const auto status = doc().takeTrackRenderStatus();
        require(wait.finished && status && status->ends_with("complete."),
                what + ": " + (status ? *status : wait.describe()));
    }
};

// Equal-gain fade in, fade out and crossfade of 10 ms, as the Auto Fades box commits them.
AutoFadeSettings songFades() {
    AutoFadeSettings fades;
    fades.fadeIn = fades.fadeOut = fades.crossfade = true;
    fades.inMilliseconds = fades.outMilliseconds = kRampMs;
    fades.law = AutoFadeLaw::EqualGain;
    return fades;
}

// A new song with the program dropped twice on its audio track, at the start and a beat later, so the
// clips overlap for half a second; and the song's Auto Fades on unless `fades` is false.
std::unique_ptr<Song> overlappingClips(const fs::path &folder, const std::string &name, bool fades = true) {
    auto song = std::make_unique<Song>();
    song->path = folder / (name + ".adi");
    std::string error;
    song->document = ui::ProjectDocument::open(song->path, true, {}, error);
    require(song->document != nullptr, "open " + name + ": " + error);
    song->doc().prepare(kRate, kFrames);
    const auto program = writeProgram(folder);
    for (const std::int64_t at : {std::int64_t{0}, textproj::kPPQ}) {
        ui::AudioImport import;
        require(song->doc().prepareImport(media::pathUtf8(program), 1, import), song->doc().error());
        auto dropped = ui::dropAudio(*song->doc().view().current(), kTrack, at, "Program", import);
        require(dropped.refusal.empty() && song->doc().ops().submit(std::move(dropped.ops)).ok &&
                    song->doc().synchronise(),
                "drop the program clip");
    }
    const auto overlap = song->doc().store().db().execAndGet(
        "SELECT COUNT(*) FROM clips WHERE track_id=" + std::to_string(kTrack)).getInt64();
    require(overlap == 2, "two clips on the audio track");
    require(!fades || (song->doc().ops().submit(setAutoFades(std::nullopt, songFades())).ok &&
                       song->doc().synchronise()),
            "set the song's Auto Fades");
    song->tick();
    return song;
}

double ratio(const std::vector<float> &audio, std::int64_t at, double single) {
    return std::abs(static_cast<double>(audio.at(static_cast<std::size_t>(at)))) / single;
}

// `audio` starts at the song's start. With equal-gain Auto Fades of 10 ms: one clip's level alone, a
// quarter of it 2.5 ms into the fade in and 2.5 ms before the end of the fade out, and one clip's level
// across the overlap, where without the crossfade both clips sound at full level, twice it.
void expectFaded(const std::vector<float> &audio, const std::string &label, bool fadeIn = true) {
    const double single = std::abs(static_cast<double>(audio.at(static_cast<std::size_t>(kSecond / 2))));
    require(single > .05, label + ": the first clip sounds alone (" + std::to_string(single) + ")");
    const auto overlapRatio = ratio(audio, kSecond + kSecond / 4, single);
    const auto crossRatio = ratio(audio, kSecond + kSecond / 2, single);
    check(std::abs(overlapRatio - 1.) < .02 && std::abs(crossRatio - 1.) < .02,
          label + ": the overlap is crossfaded, one clip's level, not both at full (" + std::to_string(overlapRatio) +
              ", " + std::to_string(crossRatio) + " of one clip)");
    const auto outRatio = ratio(audio, kEnd - kRamp / 4, single);
    check(std::abs(outRatio - .25) < .05,
          label + ": the last clip fades out (" + std::to_string(outRatio) + " of its level 2.5 ms before its end)");
    if (fadeIn) {
        const auto inRatio = ratio(audio, kRamp / 4, single);
        check(std::abs(inRatio - .25) < .05,
              label + ": the first clip fades in (" + std::to_string(inRatio) + " of its level 2.5 ms in)");
    }
}

// Playback: the base the renders must match. The transport's own start is not judged (fade in).
void playback(const fs::path &folder) {
    auto song = overlappingClips(folder, "playback");
    expectFaded(song->play(kEnd + kRate / 10), "playback", false);
    song->document->release();
}

// File > Export Audio/Video with the page's defaults but 32-bit float, Main, the first two bars, as the
// window runs it: the document's export gate, the wait for the transport, the capture, the page's jobs on
// one pinned copy of the song, and the queue its render runs under the export's lease.
void exportAudio(const fs::path &folder) {
    auto song = overlappingClips(folder, "export");
    auto &doc = song->doc();
    require(doc.beginExport(), "begin the export: " + doc.error());
    for (int waited = 0; !doc.exportReady(); ++waited) {
        require(waited < 2000, "the transport never stopped for the export");
        song->block();
        song->tick();
    }
    require(doc.captureExportState(), "capture the export: " + doc.error());
    ui::ExportChoices choices;
    choices.lengthTicks = 2 * textproj::kWhole;
    choices.bitDepth = 32;
    const auto current = doc.view().current();
    require(current && current->tempo, "the song has a tempo");
    const auto output = folder / "Export.wav";
    auto jobs = ui::exportJobs(choices, doc.store().path(), output, *current->tempo);
    require(jobs.size() == 1, "one export job");
    render::Control control;
    control.pinnedProject = render::PinnedProject::capture(doc.store());
    require(control.pinnedProject != nullptr, "pin the song for the export");
    control.heavyJob = doc.exportLease();
    control.stop = control.heavyJob->stopToken();
    render::Queue queue;
    for (auto &job : jobs) queue.add(std::move(job));
    queue.run({}, std::move(control));
    doc.endExport();
    const auto entries = queue.snapshot();
    require(entries.size() == 1 && entries.front().result.state == render::JobState::Completed,
            "the export completes: " + (entries.empty() ? std::string("no entry") : entries.front().result.error));
    audio::WavReader reader(entries.front().result.output);
    require(reader.frames() >= static_cast<std::uint64_t>(kEnd), "the export holds both clips");
    std::vector<float> interleaved(static_cast<std::size_t>(reader.frames()) * reader.channels());
    reader.read(interleaved.data(), static_cast<std::uint32_t>(reader.frames()));
    std::vector<float> leftChannel(static_cast<std::size_t>(reader.frames()));
    for (std::size_t i = 0; i < leftChannel.size(); ++i) leftChannel[i] = interleaved[i * reader.channels()];
    expectFaded(leftChannel, "Export");
    song->document->release();
}

// Freeze Track from the track's menu, then play the frozen track.
void freezeTrack(const fs::path &folder) {
    auto song = overlappingClips(folder, "freeze");
    song->doc().configureFreezeTail(0);
    require(song->doc().freezeTrack(kTrack), "start Freeze: " + song->doc().error());
    song->waitForTrackRender("Freeze the track");
    require(song->doc().store().db().execAndGet("SELECT frozen FROM tracks WHERE id=" + std::to_string(kTrack))
                    .getInt() != 0,
            "the track is frozen");
    expectFaded(song->play(kEnd + kRate / 10), "Freeze, played", false);
    song->document->release();
}

// Bounce Track in Place, then play the bounced clip.
void bounceInPlace(const fs::path &folder) {
    auto song = overlappingClips(folder, "bounce");
    song->doc().configureFreezeTail(0);
    require(song->doc().bounceTrackInPlace(kTrack), "start Bounce in Place: " + song->doc().error());
    song->waitForTrackRender("Bounce the track in place");
    const auto clips = song->doc().store().db().execAndGet(
        "SELECT COUNT(*) FROM clips WHERE track_id=" + std::to_string(kTrack)).getInt64();
    require(clips == 1, "Bounce in Place leaves one clip, " + std::to_string(clips) + " found");
    // The bounced clip has its own edges, faded again in playback: only the overlap can tell.
    const auto heard = song->play(kEnd + kRate / 10);
    const double single = std::abs(static_cast<double>(heard.at(static_cast<std::size_t>(kSecond / 2))));
    const auto overlapRatio = ratio(heard, kSecond + kSecond / 4, single);
    check(single > .05 && std::abs(overlapRatio - 1.) < .02,
          "Bounce in Place, played: the overlap was bounced crossfaded, one clip's level (" +
              std::to_string(overlapRatio) + " of one clip)");
    song->document->release();
}

// Consolidate across the overlapping clips, then inspect the consolidated WAV scaled by its clip gain.
void consolidate(const fs::path &folder, bool overrideOff) {
    auto song = overlappingClips(folder, overrideOff ? "track_override" : "consolidate");
    if (overrideOff)
        require(song->doc().ops().submit(setAutoFades(kTrack, AutoFadeSettings{})).ok &&
                song->doc().synchronise(), "disable automatic fades on this track");
    auto &store = song->doc().store();
    const clip_edit::RangeSelection range{
        {kTrack}, {1, 0}, {1, static_cast<std::int64_t>(std::llround(static_cast<double>(kEnd) * 1.e9 / kRate))}};
    auto prepared = clip_edit::prepareAudioConsolidation(store, range, kRate);
    require(prepared.edit.ok && clip_edit::commitMaterial(store, prepared).ok,
            "Consolidate overlapping clips: " + prepared.edit.error);
    auto &db = store.db();
    SQLite::Statement row(db,
        "SELECT m.rel_path,c.gain_db FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
        "JOIN media_files m ON m.id=a.media_id WHERE c.track_id=?");
    row.bind(1, kTrack);
    require(row.executeStep(), "Consolidate leaves one clip on the audio track");
    const auto wav = media::projectFolder(store) / media::pathFromUtf8(row.getColumn(0).getString());
    const double gain = std::pow(10.0, row.getColumn(1).getDouble() / 20.0);
    audio::WavReader reader(wav);
    require(reader.frames() == static_cast<std::uint64_t>(kEnd), "Consolidated WAV spans both clips");
    std::vector<float> interleaved(static_cast<std::size_t>(reader.frames()) * reader.channels());
    reader.read(interleaved.data(), static_cast<std::uint32_t>(reader.frames()));
    std::vector<float> leftChannel(static_cast<std::size_t>(reader.frames()));
    for (std::size_t i = 0; i < leftChannel.size(); ++i)
        leftChannel[i] = static_cast<float>(static_cast<double>(interleaved[i * reader.channels()]) * gain);
    require(!row.executeStep(), "Consolidate leaves no second clip");
    if (overrideOff) {
        const double single = leftChannel.at(static_cast<std::size_t>(kSecond / 2));
        check(single > .05 && std::abs(ratio(leftChannel, kSecond + kSecond / 4, single) - 2.) < .02 &&
                  std::abs(ratio(leftChannel, kRamp / 4, single) - 1.) < .02 &&
                  std::abs(ratio(leftChannel, kEnd - kRamp / 4, single) - 1.) < .02,
              "Consolidate respects a track override that disables the song fades");
    } else {
        expectFaded(leftChannel, "Consolidate");
    }
    check(History(store).undo().ok &&
              db.execAndGet("SELECT COUNT(*) FROM clips WHERE track_id=" + std::to_string(kTrack)).getInt() == 2,
          "Consolidate: Undo restores both original clips");
    song->document->release();
}
// The frozen track as the Arrangement shows it: frozen, and whether its title says stale.
bool shownStale(ui::ProjectDocument &doc) {
    const auto current = doc.view().current();
    const auto *track = current ? current->findTrack(kTrack) : nullptr;
    require(track && track->frozen, "the track is frozen");
    return track->freezeStale && ui::trackHeaderName(*track, 1).ends_with(" stale");
}

// A song frozen without Auto Fades, frozen again and closed.
std::unique_ptr<Song> frozenWithoutFades(const fs::path &folder, const std::string &name) {
    auto song = overlappingClips(folder, name, false);
    song->doc().configureFreezeTail(0);
    require(song->doc().freezeTrack(kTrack), "start Freeze: " + song->doc().error());
    song->waitForTrackRender("Freeze the track");
    check(!shownStale(song->doc()), name + ": a fresh freeze without Auto Fades is current");
    return song;
}

// The song opened again, as File > Open does, with its frozen track shown stale; an export of that track
// is refused by name until it is frozen again, and Unfreeze works.
void reopenStale(const fs::path &path, const std::string &label) {
    std::string error;
    auto reopened = ui::ProjectDocument::open(path, false, {}, error);
    check(reopened != nullptr, label + ": the song opens (" + error + ")");
    if (!reopened) return;
    reopened->prepare(kRate, kFrames);
    check(shownStale(*reopened), label + ": after opening, the frozen track shows stale");
    const std::array<render::Source, 1> sources{{{kTrack, engine::OfflineTap::PostFader}}};
    const auto refusal = render::offlineAdmissionError(reopened->session().model(), sources);
    check(refusal.find("stale freeze") != std::string::npos && refusal.find("Auto Fades") != std::string::npos,
          label + ": an export of the track names the stale freeze and Auto Fades (" + refusal + ")");
    check(reopened->unfreezeTrack(kTrack), label + ": Unfreeze the stale track: " + reopened->error());
    reopened->release();
}

// Before this repair, a song saved by an earlier ADI with Auto Fades on and a frozen audio track could
// not be opened, and turning Auto Fades on with a frozen track was refused. Both must keep the freeze and
// show it stale, as a clip volume edit does.
void staleFreeze(const fs::path &folder) {
    // A song saved before renders had Auto Fades: its freeze left them out, as a freeze made with them
    // off does, and the song's Auto Fades row was written while the track stayed frozen.
    auto older = frozenWithoutFades(folder, "older");
    const auto olderPath = older->path;
    older->document->release();
    older.reset();
    {
        SQLite::Database file(olderPath.string(), SQLite::OPEN_READWRITE);
        file.exec("INSERT INTO auto_fade_settings VALUES(0,NULL,1,1,1,10.0,10.0,'equalGain')");
    }
    reopenStale(olderPath, "a song frozen before Auto Fades were rendered");

    // The song's Auto Fades turned on in the Auto Fades box while the track is frozen.
    auto song = frozenWithoutFades(folder, "turned-on");
    const auto turnedOn = song->doc().ops().submit(setAutoFades(std::nullopt, songFades()));
    check(turnedOn.ok && song->doc().synchronise(),
          "the song's Auto Fades turn on with a frozen audio track (" + turnedOn.error + ")");
    check(shownStale(song->doc()), "turning Auto Fades on shows the frozen track as stale");
    const auto path = song->path;
    song->document->release();
    song.reset();
    reopenStale(path, "Auto Fades turned on after Freeze");
}
} // namespace

int main(int argc, char **argv) {
    const std::string only = argc > 1 ? argv[1] : "all";
    try {
        test::TempDirectory folder("auto_fade_renders", "songs");
        if (only == "all" || only == "playback") playback(folder.path());
        if (only == "all" || only == "export") exportAudio(folder.path());
        if (only == "all" || only == "freeze") freezeTrack(folder.path());
        if (only == "all" || only == "bounce") bounceInPlace(folder.path());
        if (only == "all" || only == "consolidate") {
            consolidate(folder.path(), false);
            consolidate(folder.path(), true);
        }
        if (only == "all" || only == "stale") staleFreeze(folder.path());
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("%s -- %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
