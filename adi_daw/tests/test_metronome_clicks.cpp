// SPDX-License-Identifier: AGPL-3.0-or-later
// The metronome clicks on every beat at its level, through the document the window uses: its ops,
// its synchronise, its frame tick and its audio callback. An empty song and a song with one audio
// clip, after a fresh load, toggling the metronome, changing its sound and level, moving the loop,
// and a mixer fader drag (the director's report of 1 December: a click heard once, then silence).
#include "adi/audio/wav_file.hpp"
#include "adi/engine/session.hpp"
#include "adi/gesture_producers.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/textproj.hpp"
#include "adi/transport_settings.hpp"
#include "adi/store.hpp"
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
constexpr std::int64_t kTrack = 4;
constexpr std::int64_t kBeat = kRate / 2;  // 120 BPM, the new song's tempo
constexpr std::int64_t kBar = 4 * kBeat;   // 4/4
// The click's amplitude at 0 dB. Builds before the metronome level (1 December) clicked at 0.2 and
// had no level op; the same test then runs without step (d) so earlier builds can be compared.
// Read in main(), after every static registration.
bool hasLevel = false;
double nominal = 0.8;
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

// A steady program level under the clicks.
fs::path writeProgram(const fs::path &folder, std::int64_t frames = 8 * kBar) {
    const auto wav = folder / "program.wav";
    audio::WavWriter writer(wav, kRate, 1, audio::WavFormat::Float32);
    std::vector<float> samples(static_cast<std::size_t>(frames), .1f);
    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    writer.close();
    return wav;
}

// A plug-in on Main that delays its input by `delay` frames and reports it, as a look-ahead
// limiter does. The click then waits for the compensated program.
struct LatentDevice final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::int32_t delay;
    std::array<std::vector<float>, 2> ring;
    std::size_t at = 0;
    explicit LatentDevice(std::int32_t frames) : delay(frames) {
        identity_.format = "internal";
        identity_.uid = "metronome-latent-fixture";
        identity_.name = "Latent fixture";
        for (auto &lane : ring) lane.assign(static_cast<std::size_t>(frames), 0.f);
    }
    const device::DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    std::int32_t latencySamples() const noexcept override { return delay; }
    void prepare(double, std::int32_t) override {
        for (auto &lane : ring) std::fill(lane.begin(), lane.end(), 0.f);
        at = 0;
    }
    void process(const engine::NodeIo &io) noexcept override {
        for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i) {
            for (int c = 0; c < io.channels; ++c) {
                auto &cell = ring[static_cast<std::size_t>(std::min(c, 1))][at];
                const float input = io.in && io.in[c] ? io.in[c][i] : 0.f;
                io.out[c][i] = cell;
                if (c < 2) cell = input;
            }
            at = (at + 1) % ring[0].size();
        }
    }
};

// Put the latent plug-in on Main of a closed song.
void addLatentMain(const fs::path &path) {
    StoreError error{};
    auto store = Store::open(path, error);
    require(store != nullptr, "open the song to add a latent plug-in");
    const auto master = store->db().execAndGet("SELECT id FROM tracks WHERE kind='master'").getInt64();
    store->db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(901,'internal','metronome-latent-fixture','Latent');"
                     "INSERT INTO device_chains(id,track_id) VALUES(902," + std::to_string(master) + ");"
                     "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(903,902,0,901,'Latent')");
}

struct Song {
    fs::path path;
    std::int32_t latency = 0;
    std::unique_ptr<ui::ProjectDocument> document;
    std::array<float, kFrames> left{}, right{};
    float *out[2]{left.data(), right.data()};
    engine::AudioIo io{out, nullptr, 2, 0, kFrames};
    std::int64_t milliseconds = 0;

    ui::ProjectDocument &doc() { return *document; }
    void open(bool create) {
        std::string error;
        engine::DeviceLoader loader;
        if (latency > 0)
            loader = [frames = latency](const engine::DeviceRequest &, std::string &) {
                return std::make_unique<LatentDevice>(frames);
            };
        document = ui::ProjectDocument::open(path, create, std::move(loader), error);
        require(document != nullptr, "open " + path.filename().string() + ": " + error);
        document->prepare(kRate, kFrames);
    }
    // The window's frame timer.
    void tick() {
        milliseconds += 16;
        document->tick(milliseconds);
    }
    bool op(const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        const auto result = document->ops().submit(std::move(request));
        if (!result.ok) std::printf("op %s refused: %s\n", type, result.error.c_str());
        const bool synced = result.ok && document->synchronise();
        tick();
        return synced;
    }
    // The test runs blocks faster than real time, so it waits for the clip's pages before each one,
    // as an offline driver does; otherwise a slow runner reads silence where the program should be
    // and a beat's program level is misjudged (main's Windows Debug run of 2 December).
    void block() {
        if (auto *clips = document->session().clips()) (void)clips->prime(std::chrono::seconds(5));
        left.fill(0.f);
        right.fill(0.f);
        document->process(io);
        io.streamTimeSamples += kFrames;
    }
    // Play from `start` as the window does, and keep `frames` of the left output from the first
    // rolling block on, less its first `skip` frames (a start between beats). The frame timer runs
    // about every 85 ms of audio, as it would beside it.
    // With a latent plug-in the first beat is heard `latency` frames after the start.
    std::vector<float> play(std::int64_t start, std::int64_t frames, std::int64_t skip = 0) {
        skip += latency;
        frames += skip;
        (void)document->mailbox().post(Command::Stop);
        block();
        require(document->mailbox().post(Command::Locate, start) && document->mailbox().post(Command::Play),
                "post Locate and Play");
        std::vector<float> heard;
        heard.reserve(static_cast<std::size_t>(frames));
        auto &transport = document->session().transport();
        for (int waited = 0; static_cast<std::int64_t>(heard.size()) < frames; ++waited) {
            require(waited < 20000, "the song never started playing");
            const bool before = transport.playing();
            const auto at = transport.position();
            block();
            if (heard.empty()) {
                if (!transport.playing()) continue;
                require(!before || at == start, "playback starts at the located beat");
            }
            heard.insert(heard.end(), left.begin(), left.end());
            if (waited % 8 == 7) tick();
        }
        heard.resize(static_cast<std::size_t>(frames));
        heard.erase(heard.begin(), heard.begin() + static_cast<std::ptrdiff_t>(skip));
        return heard;
    }
};

// Every beat of `audio`, which starts on a beat, must click at `amplitude`: its peak above the
// program level, within the first 10 ms of the beat. The program level is read mid-beat, where the
// last click has died away.
void expectClicks(const std::vector<float> &audio, double amplitude, const std::string &label) {
    const auto beats = static_cast<std::int64_t>(audio.size()) / kBeat;
    int clicked = 0;
    std::string peaks;
    for (std::int64_t beat = 0; beat < beats; ++beat) {
        const auto start = static_cast<std::size_t>(beat * kBeat);
        const double program = audio[start + static_cast<std::size_t>(kBeat / 2)];
        double peak = 0;
        for (std::size_t i = start; i < start + 480; ++i)
            peak = std::max(peak, std::abs(static_cast<double>(audio[i]) - program));
        const bool heard = peak >= .5 * amplitude && peak <= amplitude + 1e-3;
        clicked += heard ? 1 : 0;
        char text[32];
        std::snprintf(text, sizeof text, " %.4f", peak);
        peaks += text;
    }
    check(beats > 0 && clicked == beats,
          label + ": " + std::to_string(clicked) + " of " + std::to_string(beats) + " beats click at " +
              std::to_string(amplitude) + " (peaks" + peaks + ")");
}

// No beat of `audio` clicks at all: nothing departs from the program level by more than float
// rounding (a click at -70 dB would peak near 2.5e-4).
void expectSilence(const std::vector<float> &audio, const std::string &label) {
    const auto beats = static_cast<std::int64_t>(audio.size()) / kBeat;
    double loudest = 0;
    for (std::int64_t beat = 0; beat < beats; ++beat) {
        const auto start = static_cast<std::size_t>(beat * kBeat);
        const double program = audio[start + static_cast<std::size_t>(kBeat / 2)];
        for (std::size_t i = start; i < start + 480; ++i)
            loudest = std::max(loudest, std::abs(static_cast<double>(audio[i]) - program));
    }
    check(beats > 0 && loudest < 1e-6, label + ": silent, the loudest departure is " + std::to_string(loudest));
}

void run(const fs::path &folder, bool withClip, std::int32_t latency = 0) {
    auto name = std::string(withClip ? "song with a clip" : "empty song");
    if (latency > 0) name += " and " + std::to_string(latency) + " frames of plug-in latency";
    Song song;
    song.path = folder / ((withClip ? "clip" : "empty") + std::to_string(latency) + ".adi");
    song.open(true);
    if (withClip) {
        ui::AudioImport import;
        require(song.doc().prepareImport(media::pathUtf8(writeProgram(folder)), 1, import), song.doc().error());
        auto dropped = ui::dropAudio(*song.doc().view().current(), kTrack, 0, "Program", import);
        require(dropped.refusal.empty() && song.doc().ops().submit(std::move(dropped.ops)).ok &&
                    song.doc().synchronise(),
                "drop the program clip");
    }
    require(song.op("transport.setMetronome", {{"on", true}}), "switch the metronome on");
    // Bar two on: the clip's own start is behind the playhead.
    const std::int64_t from = kBar;
    const std::int64_t length = 3 * kBar;

    // (a) A fresh load of the saved song.
    song.document->release();
    song.document.reset();
    if (latency > 0) {
        addLatentMain(song.path);
        song.latency = latency;
    }
    song.open(false);
    expectClicks(song.play(from, length), nominal, name + ", (a) fresh load");
    // Read once the callback has adopted the graph.
    check(song.doc().session().graph().renderedLatency() == latency,
          name + ": the rendered latency is " + std::to_string(song.doc().session().graph().renderedLatency()));

    // (b) Off and on again, twice.
    for (int round = 0; round < 2; ++round)
        require(song.op("transport.setMetronome", {{"on", false}}) &&
                    song.op("transport.setMetronome", {{"on", true}}),
                "toggle the metronome");
    expectClicks(song.play(from, length), nominal, name + ", (b) metronome off and on");

    // (c) Each sound.
    for (const auto sound : {MetronomeSound::Wood, MetronomeSound::Click, MetronomeSound::Classic}) {
        require(song.op("transport.setMetronomeOptions", {{"sound", static_cast<int>(sound)}}),
                "change the click sound");
        expectClicks(song.play(from, length), nominal,
                     name + ", (c) sound " + std::to_string(static_cast<int>(sound)));
    }

    // (d) The level row's op.
    if (hasLevel) {
        require(song.op("transport.setMetronomeLevel", {{"levelDb", -12.0}}), "change the click level");
        expectClicks(song.play(from, length), nominal * std::pow(10., -12. / 20.), name + ", (d) level -12 dB");
        // The floor is silence, -inf (ADR-0278 d12), not a click 70 dB down.
        require(song.op("transport.setMetronomeLevel", {{"levelDb", kMetronomeMinLevelDb}}), "click level at its floor");
        expectSilence(song.play(from, length), name + ", (d) level at the floor");
        require(song.op("transport.setMetronomeLevel", {{"levelDb", 0.0}}), "click level back to 0 dB");
    }

    // (e) A loop, played across its end, then moved.
    require(song.op("transport.setLoop", {{"on", true}, {"start", textproj::kWhole}, {"end", 3 * textproj::kWhole}}),
            "set a two-bar loop");
    expectClicks(song.play(kBar, 4 * kBar), nominal, name + ", (e) across the loop's end");
    require(song.op("transport.setLoop", {{"on", true}, {"start", 2 * textproj::kWhole}, {"end", 4 * textproj::kWhole}}),
            "move the loop");
    expectClicks(song.play(2 * kBar, 4 * kBar), nominal, name + ", (e) after moving the loop");
    // The playhead between beats inside the loop, and past the loop's end with the loop on.
    expectClicks(song.play(2 * kBar + kBeat / 3, 4 * kBar, kBeat - kBeat / 3), nominal,
                 name + ", (e) started between beats inside the loop");
    expectClicks(song.play(5 * kBar, 2 * kBar), nominal, name + ", (e) started past the loop's end");
    require(song.op("transport.setLoopEnabled", {{"on", false}}), "loop off");
    expectClicks(song.play(kBar + kBeat / 3, length, kBeat - kBeat / 3), nominal,
                 name + ", (e) loop off, started between beats");

    // (f) A fader drag on the mixer, held and then let go.
    const gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, kTrack, {}, {-70, 6, -150}};
    require(song.doc().beginMixerDrag(fader, -3, "Change Track Volume"), "begin a fader drag: " + song.doc().error());
    song.tick();
    expectClicks(song.play(from, length), nominal, name + ", (f) during a fader drag");
    require(song.doc().mixerDrag(-6) && song.doc().endMixerDrag(), "let the fader go: " + song.doc().error());
    song.tick();
    expectClicks(song.play(from, length), nominal, name + ", (f) after a fader drag");

    // And a toggle after the drag, the director's next move.
    require(song.op("transport.setMetronome", {{"on", false}}) && song.op("transport.setMetronome", {{"on", true}}),
            "toggle after the drag");
    expectClicks(song.play(from, length), nominal, name + ", (f) toggled after a fader drag");
    song.document->release();
}

// A song with a frozen track and a fader drag held open (a live gesture preview): switching the
// metronome off and on and changing its level reach the audio at once, not at some later edit.
void metronomeRhythms(const fs::path &folder) {
    Song song{};
    song.path = folder / "rhythms.adi";
    song.open(true);
    require(song.op("transport.setMetronome", {{"on", true}}), "turn on the metronome");
    constexpr std::array<std::int64_t, 10> steps{kBeat, kBar, kBar / 2, kBar / 3, kBar / 4,
                                                kBar / 6, kBar / 8, kBar / 12, kBar / 16, kBar / 24};
    for (std::size_t rhythm = 0; rhythm < steps.size(); ++rhythm) {
        const auto saved = song.op("transport.setMetronomeOptions", {{"rhythm", rhythm}});
        check(saved, "SC-582: the project accepts metronome rhythm " + std::to_string(rhythm));
        if (!saved) continue;
        const auto samples = song.play(0, kBar);
        const auto step = steps[rhythm];
        bool onGrid = true;
        for (std::int64_t at = 0; at < kBar; at += step) {
            const auto begin = samples.begin() + at;
            onGrid = onGrid && std::any_of(begin, begin + 96, [](float v) { return std::abs(v) > .1f; });
            onGrid = onGrid && std::abs(samples[static_cast<std::size_t>(at + step / 2)]) < .01f;
        }
        check(onGrid, "SC-582: rendered clicks follow metronome rhythm " + std::to_string(rhythm));
    }
    require(song.op("transport.setMetronomeOptions", {{"eighthNotes", true}}), "restore a legacy eighth-note selection");
    const auto eighth = song.play(0, kBeat);
    check(std::any_of(eighth.begin() + kBeat / 2, eighth.begin() + kBeat / 2 + 96,
                      [](float v) { return std::abs(v) > .1f; }), "SC-582: the legacy eighth-note setting still plays eighths");
}
void frozenDuringGesture(const fs::path &folder) {
    const std::string name = "frozen track with a fader drag held";
    Song song;
    song.path = folder / "frozen.adi";
    song.open(true);
    // DF-E132: finalization hashes both WAVs without reporting progress. Freeze only
    // through the last beat we play. This track has no effects tail.
    const std::int64_t from = kBar, length = 3 * kBar;
    song.doc().configureFreezeTail(0);
    ui::AudioImport import;
    require(song.doc().prepareImport(media::pathUtf8(writeProgram(folder, from + length)), 1, import), song.doc().error());
    auto dropped = ui::dropAudio(*song.doc().view().current(), kTrack, 0, "Program", import);
    require(dropped.refusal.empty() && song.doc().ops().submit(std::move(dropped.ops)).ok && song.doc().synchronise(),
            "drop the program clip");
    require(song.doc().freezeTrack(kTrack), "start Freeze: " + song.doc().error());
    const auto wait = test::waitWhileAdvancing([&] { return song.doc().trackRenderRunning(); }, [&] { song.tick(); },
                                               std::chrono::seconds(30), std::chrono::seconds(300));
    const auto status = song.doc().takeTrackRenderStatus();
    require(wait.finished && status && status->ends_with("complete."),
            "Freeze the program track: " + (status ? *status : wait.describe()));
    require(song.op("transport.setMetronome", {{"on", true}}), "switch the metronome on");
    expectClicks(song.play(from, length), nominal, name + ": before the drag");

    const gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, kTrack, {}, {-70, 6, -150}};
    require(song.doc().beginMixerDrag(fader, -3, "Change Track Volume"), "begin a fader drag: " + song.doc().error());
    song.tick();
    require(song.op("transport.setMetronome", {{"on", false}}), "metronome off during the drag");
    expectSilence(song.play(from, length), name + ": metronome off");
    require(song.op("transport.setMetronome", {{"on", true}}), "metronome on during the drag");
    expectClicks(song.play(from, length), nominal, name + ": metronome on again");
    if (hasLevel) {
        require(song.op("transport.setMetronomeLevel", {{"levelDb", -12.0}}), "click level during the drag");
        expectClicks(song.play(from, length), nominal * std::pow(10., -12. / 20.), name + ": level -12 dB");
    }
    require(song.doc().mixerDrag(-6) && song.doc().endMixerDrag(), "let the fader go: " + song.doc().error());
    song.tick();
    expectClicks(song.play(from, length), hasLevel ? nominal * std::pow(10., -12. / 20.) : nominal,
                 name + ": after the drag");
    song.document->release();
}
} // namespace

int main() {
    try {
        hasLevel = OpRegistry::instance().find("transport.setMetronomeLevel") != nullptr;
        nominal = hasLevel ? 0.8 : 0.2;
        std::printf("click level op %s, nominal click %.1f\n", hasLevel ? "present" : "absent", nominal);
        std::fflush(stdout);
        test::TempDirectory folder("metronome_clicks", "songs");
        run(folder.path(), false);
        run(folder.path(), true);
        // More than one callback of latency, as a look-ahead limiter on Main can have.
        run(folder.path(), true, 3000);
        metronomeRhythms(folder.path());
        frozenDuringGesture(folder.path());
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("%s -- %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
