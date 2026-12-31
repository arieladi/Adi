// SPDX-License-Identifier: AGPL-3.0-or-later
// Songs with a slow device: a device with a long delay of its own (8,880 samples at 48 kHz), loaded
// as the Browser loads a plug-in. Each test goes through the document the window uses: its ops, its
// loadPlugin, its startRecording and a software audio device (DeviceCore) as its callback. Each runs
// at blocks of 512 and of 129, and compares sample positions exactly. The reference is always the
// same song without the device: a switched-off device keeps its delay (ADR-0203 d4).
//
// T1: a take beside a slow device on another track lies where the same take lies without it.
// T2: a step in a track's volume curve acts on the sample at which its beat leaves Main, when the
//     track's own device is slow: not earlier by the device's delay.
// T3: Freeze of the slow track: the song's delay falls by the device's delay, and no track moves
//     against the click.
// T4: a step in a built-in device's automation acts where its beat leaves Main, when a slow device
//     is before it on the track, in playback and in an Export of the same song (SC-702).
// T5: a group switched off by its automation shows its meter as off where its beat leaves Main, when
//     a slow device is in the group (SC-702).
// T6: that same step releases MIDI on the right sample, direct to a port and through a track (SC-702).
#include "test_groups.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/engine/session.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/transport_settings.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/ui/automation_mode.hpp"
#include "adi/ui/export_choices.hpp"
#include "adi/ui/midi_output_feed.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/track_edits.hpp"
#include "juce/builtin_host.hpp"
#include "juce/device_core.hpp"
#include "midi_destinations_fixture.hpp"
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
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace adi;
namespace fs = std::filesystem;
constexpr int kRate = 48000;
constexpr std::int32_t kSlow = 8880;              // the slow device's own delay
constexpr std::array<std::int32_t, 2> kBlocks{512, 129};
constexpr std::int64_t kBeat = kRate / 2;         // 120 BPM, the new song's tempo
constexpr std::int64_t kBar = 4 * kBeat;          // 4/4
constexpr std::int64_t kBarTicks = 4 * textproj::kPPQ; // bar 2, sample 96000
constexpr std::int64_t kSlowTrack = 6;            // a new audio track that holds only the slow device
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

// A device that plays its input `delay` frames later and reports that delay, as a look-ahead
// limiter or a linear-phase EQ does. The ring is allocated here, never on the audio thread.
struct SlowDevice final : device::DeviceInstance {
    device::DeviceIdentity identity_;
    std::int32_t delay;
    std::array<std::vector<float>, 2> ring;
    std::size_t at = 0;
    explicit SlowDevice(std::int32_t frames, const char *uid = "test.slow-8880") : delay(frames) {
        identity_.format = "clap";
        identity_.uid = uid;
        identity_.name = "Slow";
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

// The host's loader. Freeze calls it again on a worker, so it makes a new device each time.
std::unique_ptr<device::DeviceInstance> loadSlow(const engine::DeviceRequest &request, std::string &error) {
    if (request.ref && request.ref->uid == "test.slow-8880") return std::make_unique<SlowDevice>(kSlow);
    // T3's shorter device on Main, as a limiter there has.
    if (request.ref && request.ref->uid == "test.slow-1000") return std::make_unique<SlowDevice>(1000, "test.slow-1000");
    error = "not a test device";
    return {};
}

std::unique_ptr<ui::ProjectDocument> openSong(const fs::path &path, const engine::DeviceLoader &loader = loadSlow) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, loader, error);
    require(doc != nullptr, "open " + path.filename().string() + ": " + error);
    return doc;
}

bool edit(ui::ProjectDocument &doc, const char *type, Payload payload) {
    OpRequest request;
    request.opType = type;
    request.payload = std::move(payload);
    const auto result = doc.ops().submit(std::move(request));
    if (!result.ok) std::printf("op %s refused: %s\n", type, result.error.c_str());
    return result.ok && doc.synchronise();
}

// The Browser's Load on an effect.
void loadSlowDevice(ui::ProjectDocument &doc, std::int64_t track, const char *uid = "test.slow-8880") {
    rows::PluginRef ref;
    ref.format = "clap";
    ref.uid = uid;
    ref.name = "Slow";
    ref.subtype = "effect";
    require(doc.loadPlugin(ref, track) && doc.synchronise(), "load the slow device: " + doc.error());
}

std::int32_t graphLatency(ui::ProjectDocument &doc) {
    const auto graph = doc.session().graph().currentGraph();
    return graph ? graph->latencySamples() : -1;
}

// A mono file of `frames` frames, silent but for one sample of `level` at `impulse`.
fs::path writeImpulse(const fs::path &folder, const char *name, std::int64_t frames, std::int64_t impulse,
                      float level = .5f) {
    const auto wav = folder / name;
    audio::WavWriter writer(wav, kRate, 1, audio::WavFormat::Float32);
    std::vector<float> samples(static_cast<std::size_t>(frames), 0.f);
    samples[static_cast<std::size_t>(impulse)] = level;
    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    writer.close();
    return wav;
}

// Drag a file from the Browser onto `track` at `tick`, as the window drops it: Warp off, the whole file.
void dropFile(ui::ProjectDocument &doc, const fs::path &file, std::int64_t track, std::int64_t tick) {
    ui::AudioImport import;
    require(doc.prepareImport(media::pathUtf8(file), 1, import), doc.error());
    auto dropped = ui::dropAudio(*doc.view().current(), track, tick, "Click", import);
    require(dropped.refusal.empty() && doc.ops().submit(std::move(dropped.ops)).ok && doc.synchronise(),
            "drop " + file.filename().string());
}

// Where the landed take's first sample above half the impulse sounds on the timeline: the clip
// plays file frame f at its start less its source start plus f. `startTick` gets the clip's start.
std::int64_t takeTransient(ui::ProjectDocument &doc, const std::string &label, std::int64_t &startTick) {
    const bool settled = doc.settleRecording();
    const auto landed = doc.takeLanded();
    require(settled && landed && landed->ok && landed->clips.size() == 1, label + ": one take lands");
    SQLite::Statement row(doc.store().db(),
                          "SELECT c.pos_ticks,a.src_start_frames,m.rel_path FROM clips c JOIN audio_clips a "
                          "ON a.clip_id=c.id JOIN media_files m ON m.id=a.media_id WHERE c.id=?");
    row.bind(1, landed->clips.front());
    require(row.executeStep(), label + ": the take has a clip and a file");
    audio::WavReader file(media::projectFolder(doc.store()) / media::pathFromUtf8(row.getColumn(2).getString()));
    const auto frames = static_cast<std::size_t>(file.frames());
    std::vector<float> samples(frames * file.channels());
    require(frames > 0 && file.read(samples.data(), static_cast<std::uint32_t>(frames)) == frames,
            label + ": read the take");
    std::int64_t onset = -1;
    for (std::size_t f = 0; f < frames && onset < 0; ++f)
        if (std::abs(samples[f * file.channels()]) > .25f) onset = static_cast<std::int64_t>(f);
    require(onset >= 0, label + ": the take holds the impulse");
    startTick = row.getColumn(0).getInt64();
    const auto tempo = doc.view().current()->tempo;
    const auto placed = std::llround(tempo->ticksToSeconds(row.getColumn(0).getInt64()) * kRate);
    return placed - row.getColumn(1).getInt64() + onset;
}

// T1. An impulse clip on track 5 at a known sample. Track 4 records it twice, each in a song of its
// own: (a) Audio From Resampling, which takes Main; (b) through the input, with Monitor Off, from a
// software cable that returns the device's output `cable` frames later (SC-502's loopback), the
// round trip the window passes to startRecording. Each take starts at bar 2 from a stopped
// transport, with Loop off, and is longer than the slow device's delay and the cable together
// (SC-22, DF-E104 b). The slow device sits on track 6, which plays nothing. A silent clip on track 4
// ends at bar 2. The slow device moves the take's audio, never its clip: the take begins where it
// begins without the device and cuts that clip no further (SC-694). A Resampling take begins at bar 2.
void takeBesideSlowDevice(const fs::path &folder, std::int32_t frames) {
    constexpr std::int64_t impulse = 110000;   // inside bar 2, off the grid
    constexpr std::int32_t cable = 1000;       // at least one block of 512, so the cable never reads ahead
    constexpr std::int64_t takeFrames = 57600; // 1.2 s: under the 2 s ring
    const auto clipFile = writeImpulse(folder, "impulse.wav", 4 * kBar, impulse);
    const auto earlierFile = writeImpulse(folder, "earlier.wav", kBar, 0, 0.f);
    const auto block = std::to_string(frames);
    struct Take {
        std::int64_t transient, startTick, earlierLength;
    };
    const auto record = [&](bool slow, bool resampling) {
        const auto label = std::string("T1 ") + (resampling ? "Resampling" : "input") + " take, blocks of " + block +
                           (slow ? ", slow device on another track" : ", no slow device");
        auto doc = openSong(folder / ((slow ? "slow-" : "plain-") + std::string(resampling ? "main-" : "input-") +
                                      block + ".adi"));
        require(edit(*doc, "track.create", {{"id", kSlowTrack}, {"kind", "audio"}, {"name", "Slow"}}),
                label + ": add a track for the slow device");
        if (slow) loadSlowDevice(*doc, kSlowTrack);
        dropFile(*doc, clipFile, 5, 0);
        dropFile(*doc, earlierFile, 4, 0);
        std::int64_t earlier = 0;
        {
            SQLite::Statement row(doc->store().db(), "SELECT id,length_ticks FROM clips WHERE track_id=4");
            require(row.executeStep() && row.getColumn(1).getInt64() == kBarTicks,
                    label + ": a clip on track 4 ends at bar 2");
            earlier = row.getColumn(0).getInt64();
        }
        if (resampling)
            require(edit(*doc, "track.setInput", {{"id", 4}, {"input", "resampling"}}),
                    label + ": choose Resampling under Audio From");
        else
            require(edit(*doc, "track.setMonitorMode", {{"id", 4}, {"mode", 0}}), label + ": Monitor Off");
        require(edit(*doc, "track.setArm", {{"id", 4}, {"armed", true}}), label + ": arm track 4");
        require(!readTransportSettings(doc->store()).loopEnabled, label + ": Loop is off");

        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open the software device");
        const auto latency = graphLatency(*doc);
        check(latency == (slow ? kSlow : 0),
              label + ": the song's delay is " + std::to_string(latency) + " samples");
        const int inputs = resampling ? 0 : 1;
        doc->setInputChannels(inputs);
        require(doc->startRecording(kBarTicks, inputs, false, cable),
                label + ": start recording: " + doc->error());
        const auto blocks = (takeFrames + frames - 1) / frames;
        std::vector<float> wire(static_cast<std::size_t>(blocks * frames + cable), 0.f);
        std::vector<float> right(static_cast<std::size_t>(frames));
        for (std::int64_t b = 0; b < blocks; ++b) {
            if (auto *clips = doc->session().clips()) (void)clips->prime(std::chrono::seconds(5));
            const auto at = static_cast<std::size_t>(b * frames);
            const float *in[]{wire.data() + at};
            float *out[]{wire.data() + at + cable, right.data()};
            driver.process(out, 2, resampling ? nullptr : in, inputs, frames, engine::OutputChannelMap{3});
        }
        check(driver.oversizeRefusals() == 0, label + ": every block was taken");
        driver.close();
        Take take{};
        take.transient = takeTransient(*doc, label, take.startTick);
        SQLite::Statement row(doc->store().db(), "SELECT pos_ticks,length_ticks FROM clips WHERE id=?");
        row.bind(1, earlier);
        require(row.executeStep() && row.getColumn(0).getInt64() == 0,
                label + ": the clip on track 4 still begins at the song's start");
        take.earlierLength = row.getColumn(1).getInt64();
        return take;
    };
    for (const bool resampling : {true, false}) {
        const auto kind = std::string(resampling ? "a Resampling take" : "an input take");
        const auto plainTake = record(false, resampling);
        const auto slowTake = record(true, resampling);
        const auto plain = plainTake.transient, slow = slowTake.transient;
        std::printf("T1 blocks of %d, %s: impulse at %lld; take's transient %lld without, %lld with the slow device;"
                    " clip at tick %lld without, %lld with; the clip before keeps %lld ticks without, %lld with\n",
                    frames, kind.c_str(), static_cast<long long>(impulse), static_cast<long long>(plain),
                    static_cast<long long>(slow), static_cast<long long>(plainTake.startTick),
                    static_cast<long long>(slowTake.startTick), static_cast<long long>(plainTake.earlierLength),
                    static_cast<long long>(slowTake.earlierLength));
        // Main holds no hardware offset (SC-269), and the cable's round trip is corrected (SC-502).
        check(plain == impulse, "T1: without a slow device " + kind + " (blocks of " + block +
                                    ") lies on the clip's impulse, at " + std::to_string(plain));
        check(slow == plain, "T1: with a slow device on another track " + kind + " (blocks of " + block +
                                 ") lies where it lies without it: " + std::to_string(slow) + " against " +
                                 std::to_string(plain));
        // The take's clip: where it begins, and how much of the clip that ends at bar 2 it leaves.
        check(slowTake.startTick == plainTake.startTick,
              "T1: with a slow device on another track " + kind + " (blocks of " + block +
                  ") begins where it begins without it: tick " + std::to_string(slowTake.startTick) + " against " +
                  std::to_string(plainTake.startTick));
        check(slowTake.earlierLength == plainTake.earlierLength,
              "T1: with a slow device on another track " + kind + " (blocks of " + block +
                  ") cuts the clip that ends at bar 2 no further than without it: " +
                  std::to_string(slowTake.earlierLength) + " ticks left against " +
                  std::to_string(plainTake.earlierLength));
        if (resampling)
            check(plainTake.startTick == kBarTicks && plainTake.earlierLength == kBarTicks,
                  "T1: without a slow device a Resampling take (blocks of " + block +
                      ") begins at bar 2 and leaves the clip that ends there whole: tick " +
                      std::to_string(plainTake.startTick));
    }
    // SC-694 regression 1: with Options > Delay Compensation off, Main is not delayed by another
    // track's slow device, so takes beside it must not be shifted early by that device's delay.
    for (const bool resampling : {true, false}) {
        const auto kind = std::string(resampling ? "Resampling" : "input");
        const auto label = "T1 Delay Compensation off, " + kind + ", blocks of " + block;
        auto doc = openSong(folder / ("dc-off-" + kind + "-" + block + ".adi"));
        require(edit(*doc, "track.create", {{"id", kSlowTrack}, {"kind", "audio"}, {"name", "Slow"}}), label + ": track");
        loadSlowDevice(*doc, kSlowTrack);
        dropFile(*doc, clipFile, 5, 0);
        if (resampling)
            require(edit(*doc, "track.setInput", {{"id", 4}, {"input", "resampling"}}), label + ": resampling");
        else
            require(edit(*doc, "track.setMonitorMode", {{"id", 4}, {"mode", 0}}), label + ": monitor off");
        require(edit(*doc, "track.setArm", {{"id", 4}, {"armed", true}}), label + ": arm");
        require(doc->setDelayCompensation(false), label + ": delay compensation off");

        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open");
        const int inputs = resampling ? 0 : 1;
        doc->setInputChannels(inputs);
        require(doc->startRecording(kBarTicks, inputs, false, cable), label + ": start");
        const auto blocks = (takeFrames + frames - 1) / frames;
        std::vector<float> wire(static_cast<std::size_t>(blocks * frames + cable), 0.f);
        std::vector<float> right(static_cast<std::size_t>(frames));
        for (std::int64_t b = 0; b < blocks; ++b) {
            if (auto *clips = doc->session().clips()) (void)clips->prime(std::chrono::seconds(5));
            const auto at = static_cast<std::size_t>(b * frames);
            const float *in[]{wire.data() + at};
            float *out[]{wire.data() + at + cable, right.data()};
            driver.process(out, 2, resampling ? nullptr : in, inputs, frames, engine::OutputChannelMap{3});
        }
        driver.close();
        std::int64_t startTick = 0;
        const auto dcOff = takeTransient(*doc, label, startTick);
        check(dcOff == impulse,
              label + ": take lies on the impulse without shifting early: " + std::to_string(dcOff) +
                  " against " + std::to_string(impulse));
    }
    // SC-694 regression 2: Punch In + Punch Out beside a slow device keeps capturing through the
    // latency tail while playback rolls past Punch Out, so a 1-bar punch reaches Punch Out intact
    // and a 16th-note punch (shorter than 8,880 samples) still lands.
    for (const bool resampling : {true, false}) {
        const auto kind = std::string(resampling ? "Resampling" : "input");
        const auto label = "T1 Punch In+Out, " + kind + ", blocks of " + block;
        auto doc = openSong(folder / ("punch-1bar-" + kind + "-" + block + ".adi"));
        require(edit(*doc, "track.create", {{"id", kSlowTrack}, {"kind", "audio"}, {"name", "Slow"}}), label + ": track");
        loadSlowDevice(*doc, kSlowTrack);
        dropFile(*doc, clipFile, 5, 0);
        if (resampling)
            require(edit(*doc, "track.setInput", {{"id", 4}, {"input", "resampling"}}), label + ": resampling");
        else
            require(edit(*doc, "track.setMonitorMode", {{"id", 4}, {"mode", 0}}), label + ": monitor off");
        require(edit(*doc, "track.setArm", {{"id", 4}, {"armed", true}}), label + ": arm");
        require(edit(*doc, "transport.setLoop", {{"on", false}, {"start", kBarTicks}, {"end", 2 * kBarTicks}}), label + ": brace");
        require(edit(*doc, "transport.setPunch", {{"in", true}, {"out", true}}), label + ": punch");
        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open");
        const int inputs = resampling ? 0 : 1;
        doc->setInputChannels(inputs);
        require(doc->startRecording(0, inputs, false, cable), label + ": start");
        const auto punchRoll = 2 * kBar + kBar / 2;
        const auto blocks = (punchRoll + frames - 1) / frames;
        std::vector<float> wire(static_cast<std::size_t>(blocks * frames + cable), 0.f);
        std::vector<float> right(static_cast<std::size_t>(frames));
        for (std::int64_t b = 0; b < blocks; ++b) {
            if (auto *clips = doc->session().clips()) (void)clips->prime(std::chrono::seconds(5));
            const auto at = static_cast<std::size_t>(b * frames);
            const float *in[]{wire.data() + at};
            float *out[]{wire.data() + at + cable, right.data()};
            driver.process(out, 2, resampling ? nullptr : in, inputs, frames, engine::OutputChannelMap{3});
        }
        driver.close();
        std::int64_t startTick = 0;
        const auto punched = takeTransient(*doc, label, startTick);
        const auto lenTicks = doc->store().db().execAndGet("SELECT length_ticks FROM clips WHERE track_id=4").getInt64();
        check(punched == impulse && startTick == kBarTicks && lenTicks == kBarTicks,
              label + ": 1-bar punch keeps full span and exact timing (transient=" + std::to_string(punched) +
                  ", start=" + std::to_string(startTick) + ", len=" + std::to_string(lenTicks) + ")");
    }
    {
        const auto label = "T1 short 16th-note Punch In+Out, Resampling, blocks of " + block;
        const auto shortEnd = kBarTicks + textproj::kPPQ / 4; // 6,000 samples < kSlow (8,880)
        auto doc = openSong(folder / ("punch-16th-" + block + ".adi"));
        require(edit(*doc, "track.create", {{"id", kSlowTrack}, {"kind", "audio"}, {"name", "Slow"}}), label + ": track");
        loadSlowDevice(*doc, kSlowTrack);
        dropFile(*doc, clipFile, 5, 0);
        require(edit(*doc, "track.setInput", {{"id", 4}, {"input", "resampling"}}), label + ": resampling");
        require(edit(*doc, "track.setArm", {{"id", 4}, {"armed", true}}), label + ": arm");
        require(edit(*doc, "transport.setLoop", {{"on", false}, {"start", kBarTicks}, {"end", shortEnd}}), label + ": brace");
        require(edit(*doc, "transport.setPunch", {{"in", true}, {"out", true}}), label + ": punch");
        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open");
        doc->setInputChannels(0);
        require(doc->startRecording(0, 0, false, cable), label + ": start");
        const auto shortRoll = kBar + kBeat;
        const auto blocks = (shortRoll + frames - 1) / frames;
        std::vector<float> left(static_cast<std::size_t>(frames)), right(static_cast<std::size_t>(frames));
        for (std::int64_t b = 0; b < blocks; ++b) {
            if (auto *clips = doc->session().clips()) (void)clips->prime(std::chrono::seconds(5));
            float *out[]{left.data(), right.data()};
            driver.process(out, 2, nullptr, 0, frames, engine::OutputChannelMap{3});
        }
        driver.close();
        const bool settled = doc->settleRecording();
        const auto landed = doc->takeLanded();
        const bool ok = settled && landed && landed->ok && landed->clips.size() == 1;
        std::int64_t pos = -1, len = -1;
        if (ok) {
            SQLite::Statement row(doc->store().db(), "SELECT pos_ticks,length_ticks FROM clips WHERE id=?");
            row.bind(1, landed->clips.front());
            if (row.executeStep()) { pos = row.getColumn(0).getInt64(); len = row.getColumn(1).getInt64(); }
        }
        check(ok && pos == kBarTicks && len == textproj::kPPQ / 4,
              label + ": 16th-note punch lands whole beside slow device (ok=" + std::to_string(ok) +
                  ", pos=" + std::to_string(pos) + ", len=" + std::to_string(len) + ")");
    }
}

// The window's Play (transport.play, then Locate and Play through the mailbox), and `frames` of Main
// from the first rolling block on, both channels.
struct Heard {
    std::vector<float> left, right;
};
// `afterBlock`, when given, is called after each kept block with the index of its first sample.
Heard playFromStart(ui::ProjectDocument &doc, device::DeviceCore &driver, std::int32_t frames, std::int64_t length,
                    const std::function<void(std::int64_t)> &afterBlock = {}) {
    OpRequest request;
    request.opType = "transport.play";
    request.payload = Payload::object();
    require(doc.ops().submit(std::move(request)).ok, "transport.play");
    require(doc.mailbox().post(ui::TransportMailbox::Command::Locate, 0) &&
                doc.mailbox().post(ui::TransportMailbox::Command::Play),
            "post Locate and Play");
    Heard heard;
    heard.left.reserve(static_cast<std::size_t>(length + frames));
    heard.right.reserve(static_cast<std::size_t>(length + frames));
    std::vector<float> left(static_cast<std::size_t>(frames)), right(static_cast<std::size_t>(frames));
    auto &transport = doc.session().transport();
    for (int waited = 0; static_cast<std::int64_t>(heard.left.size()) < length; ++waited) {
        require(waited < 20000, "the song never started playing");
        if (auto *clips = doc.session().clips()) (void)clips->prime(std::chrono::seconds(5));
        float *out[]{left.data(), right.data()};
        driver.process(out, 2, nullptr, 0, frames, engine::OutputChannelMap{3});
        if (heard.left.empty() && !transport.playing()) continue;
        const auto first = static_cast<std::int64_t>(heard.left.size());
        heard.left.insert(heard.left.end(), left.begin(), left.end());
        heard.right.insert(heard.right.end(), right.begin(), right.end());
        if (afterBlock) afterBlock(first);
    }
    return heard;
}

// The first index of `audio` whose size is over `threshold`, or -1.
std::int64_t firstOver(const std::vector<float> &audio, float threshold) {
    for (std::size_t i = 0; i < audio.size(); ++i)
        if (std::abs(audio[i]) > threshold) return static_cast<std::int64_t>(i);
    return -1;
}

// T2. Track 4 plays a steady level through its own slow device, panned hard left. Its volume curve,
// drawn as Automation Mode draws it, is silence up to beat 5 and 0 dB from beat 5 on: a step, two
// breakpoints at the same time. Track 5 plays an impulse exactly at beat 5, with no device, panned
// hard right: it leaves Main where beat 5 leaves Main, the song's delay after the transport. The
// step must open track 4 there too. The strip reads its curve on a grid of 32 frames counted from
// each callback (StripNode::kControlFrames), so the first sound of track 4 is the first point of that
// grid at or after the impulse: never before it, and up to 31 frames after it. The same song without
// the device is the reference.
void volumeStepOnSlowTrack(const fs::path &folder, std::int32_t frames) {
    constexpr std::int64_t beat5 = 4 * kBeat;            // 2.1.1: sample 96000
    constexpr std::int64_t beat5Ticks = 4 * textproj::kPPQ;
    const auto block = std::to_string(frames);
    const auto steady = folder / "steady.wav";
    {
        audio::WavWriter writer(steady, kRate, 1, audio::WavFormat::Float32);
        std::vector<float> samples(static_cast<std::size_t>(4 * kBar), .1f);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto beat = writeImpulse(folder, "beat5.wav", 4 * kBar, beat5);
    const auto heardStep = [&](bool slow) {
        const auto label = std::string("T2 volume step, blocks of ") + block +
                           (slow ? ", slow device on the track" : ", no slow device");
        auto doc = openSong(folder / ((slow ? "slow-volume-" : "plain-volume-") + block + ".adi"));
        require(!readTransportSettings(doc->store()).metronome, label + ": the metronome is off");
        if (slow) loadSlowDevice(*doc, 4);
        dropFile(*doc, steady, 4, 0);
        dropFile(*doc, beat, 5, 0);
        require(edit(*doc, "mixer.setPan", {{"id", 4}, {"pan", -1.0}}) &&
                    edit(*doc, "mixer.setPan", {{"id", 5}, {"pan", 1.0}}),
                label + ": pan track 4 left and track 5 right");
        // AdiRootComponent::addAutomationPoint: the next free lane and data ids, point 1; one
        // Add Breakpoint batch for each click.
        const std::array<std::pair<std::int64_t, double>, 3> points{
            {{0, ui::kAutomationSilenceDb}, {beat5Ticks, ui::kAutomationSilenceDb}, {beat5Ticks, 0.0}}};
        for (const auto &[tick, db] : points) {
            const auto snap = doc->view().current();
            const auto *track = snap->findTrack(4);
            ui::AutomationIds ids;
            ids.lane = doc->store().db().execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM automation_lanes").getInt64();
            ids.data = doc->store().db().execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM automation_data").getInt64();
            ids.point = 1;
            require(track != nullptr, label + ": track 4");
            auto ops = ui::addAutomationPoint(ui::trackEnvelope(*snap, 4), 4, "volume", tick, db, track->volumeDb, ids);
            require(!ops.empty() && doc->ops().submit(std::move(ops)).ok && doc->synchronise(),
                    label + ": add a breakpoint");
        }
        {
            const auto snap = doc->view().current();
            const auto env = ui::trackEnvelope(*snap, 4);
            require(env.data != nullptr && env.data->points.size() == 3, label + ": the curve has three breakpoints");
            const auto before = ui::envelopeValue(*env.data, beat5Ticks - 1);
            const auto at = ui::envelopeValue(*env.data, beat5Ticks);
            require(before && at && *before <= ui::kAutomationSilenceDb + 1e-9 && std::abs(*at) < 1e-9,
                    label + ": the curve steps from silence to 0 dB at beat 5");
        }

        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open the software device");
        const auto latency = graphLatency(*doc);
        check(latency == (slow ? kSlow : 0), label + ": the song's delay is " + std::to_string(latency) + " samples");
        const auto heard = playFromStart(*doc, driver, frames, beat5 + 2 * kSlow);
        check(driver.oversizeRefusals() == 0, label + ": every block was taken");
        driver.close();
        const auto impulse = firstOver(heard.right, .25f);
        const auto opened = firstOver(heard.left, 1e-5f);
        require(impulse >= 0, label + ": Main holds track 5's impulse");
        require(opened >= 0, label + ": Main holds track 4 after the step");
        std::printf("T2 blocks of %d, %s: beat 5 leaves Main at %lld; track 4 is first heard at %lld (%+lld)\n", frames,
                    slow ? "slow device on track 4" : "no slow device", static_cast<long long>(impulse),
                    static_cast<long long>(opened), static_cast<long long>(opened - impulse));
        check(impulse == beat5 + (slow ? kSlow : 0),
              label + ": beat 5 leaves Main the song's delay after the transport, at " + std::to_string(impulse));
        return std::make_pair(impulse, opened);
    };
    // The strip reads its lanes at the start of each block and then every 32 frames of it
    // (StripNode::kControlFrames). So the step is first heard at the first such point at or after
    // the impulse. Main is kept from the start of the first rolling block, so blocks start at
    // multiples of the block size.
    constexpr std::int64_t kGrid = 32;
    const auto gridPoint = [frames](std::int64_t at) {
        const std::int64_t start = at / frames * frames;
        return std::min(start + (at - start + kGrid - 1) / kGrid * kGrid, start + frames);
    };
    for (const bool slow : {false, true}) {
        const auto [impulse, opened] = heardStep(slow);
        const auto where = std::string(slow ? "with a slow device on the track" : "without a slow device");
        check(opened == gridPoint(impulse),
              "T2: " + where + " a volume step at beat 5 (blocks of " + block +
                  ") acts at the first control point at or after where beat 5 leaves Main, " +
                  std::to_string(gridPoint(impulse)) + ": first heard at " + std::to_string(opened) + ", " +
                  std::to_string(opened - impulse) + " samples from beat 5");
    }
}

// The window's Stop: transport.stop, then Stop through the mailbox, and blocks until it has stopped.
void stopPlaying(ui::ProjectDocument &doc, device::DeviceCore &driver, std::int32_t frames) {
    OpRequest request;
    request.opType = "transport.stop";
    request.payload = Payload::object();
    require(doc.ops().submit(std::move(request)).ok, "transport.stop");
    require(doc.mailbox().post(ui::TransportMailbox::Command::Stop), "post Stop");
    std::vector<float> left(static_cast<std::size_t>(frames)), right(static_cast<std::size_t>(frames));
    for (int waited = 0; doc.session().transport().playing(); ++waited) {
        require(waited < 100, "the song never stopped");
        float *out[]{left.data(), right.data()};
        driver.process(out, 2, nullptr, 0, frames, engine::OutputChannelMap{3});
    }
}

// T3. Track 4 holds the slow device; Main holds a shorter one, 1,000 samples, so the song's delay
// is 9,880 samples and Freeze must leave 1,000 of it. Track 4 plays an impulse at 62000, panned
// hard left; track 5, with no device, plays one at 60000, panned hard right. The metronome is on:
// its click is the same in both channels, so the difference of the channels holds the two
// impulses alone. The song plays from 1.1.1 before and after Freeze of track 4. Then the song's
// delay falls by 8,880 samples exactly, everything Main plays comes 8,880 samples sooner, and
// each impulse lies as far from the first click as it did.
void freezeSlowTrack(const fs::path &folder, std::int32_t frames) {
    constexpr std::int32_t kMainDelay = 1000;
    constexpr std::int64_t slowImpulse = 62000, plainImpulse = 60000; // mid beat 3, where the click has died
    const auto block = std::to_string(frames);
    const auto label = "T3 Freeze, blocks of " + block;
    const auto slowFile = writeImpulse(folder, "freeze-slow.wav", 4 * kBar, slowImpulse);
    const auto plainFile = writeImpulse(folder, "freeze-plain.wav", 4 * kBar, plainImpulse);
    auto doc = openSong(folder / ("freeze-" + block + ".adi"));
    doc->configureFreezeTail(0);
    const auto master = doc->store().db().execAndGet("SELECT id FROM tracks WHERE kind='master'").getInt64();
    loadSlowDevice(*doc, master, "test.slow-1000");
    loadSlowDevice(*doc, 4);
    dropFile(*doc, slowFile, 4, 0);
    dropFile(*doc, plainFile, 5, 0);
    require(edit(*doc, "mixer.setPan", {{"id", 4}, {"pan", -1.0}}) && edit(*doc, "mixer.setPan", {{"id", 5}, {"pan", 1.0}}),
            label + ": pan track 4 left and track 5 right");
    require(edit(*doc, "transport.setMetronome", {{"on", true}}), label + ": switch the metronome on");
    require(!readTransportSettings(doc->store()).loopEnabled, label + ": Loop is off");

    device::DeviceCore driver;
    require(driver.open(*doc, kRate, frames, frames).opened, label + ": open the software device");
    struct Pass {
        std::int32_t delay = -1, rendered = -1;
        std::int64_t click = -1, slow = -1, plain = -1;
    };
    const auto play = [&](const char *when) {
        Pass pass;
        pass.delay = graphLatency(*doc);
        const auto heard = playFromStart(*doc, driver, frames, 4 * kBeat);
        pass.rendered = doc->session().graph().renderedLatency();
        stopPlaying(*doc, driver, frames);
        pass.click = firstOver(heard.left, 1e-3f);
        for (std::size_t i = 0; i < heard.left.size(); ++i) {
            const auto difference = heard.right[i] - heard.left[i];
            if (pass.plain < 0 && difference > .2f) pass.plain = static_cast<std::int64_t>(i);
            if (pass.slow < 0 && difference < -.2f) pass.slow = static_cast<std::int64_t>(i);
        }
        std::printf("T3 blocks of %d, %s: song's delay %d (rendered %d); first click at %lld; track 4's impulse at "
                    "%lld, track 5's at %lld\n",
                    frames, when, pass.delay, pass.rendered, static_cast<long long>(pass.click),
                    static_cast<long long>(pass.slow), static_cast<long long>(pass.plain));
        require(pass.click >= 0 && pass.slow >= 0 && pass.plain >= 0,
                label + " " + when + ": Main holds the click and both impulses");
        return pass;
    };
    const auto before = play("before Freeze");
    check(before.delay == kSlow + kMainDelay && before.rendered == kSlow + kMainDelay,
          label + ": before Freeze the song's delay is the two devices', " + std::to_string(before.delay) +
              " samples (rendered " + std::to_string(before.rendered) + ")");
    check(before.plain == plainImpulse + kSlow + kMainDelay && before.slow == slowImpulse + kSlow + kMainDelay,
          label + ": before Freeze both impulses leave Main the song's delay after the transport");

    require(doc->freezeTrack(4), label + ": start Freeze: " + doc->error());
    std::int64_t milliseconds = 0;
    const auto wait = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                               [&] { doc->tick(milliseconds += 16); }, std::chrono::seconds(30),
                                               std::chrono::seconds(300));
    const auto status = doc->takeTrackRenderStatus();
    require(wait.finished && status && status->ends_with("complete."),
            label + ": Freeze track 4: " + (status ? *status : wait.describe()));
    require(doc->synchronise(), label + ": synchronise after Freeze");
    const auto *frozen = doc->view().current()->findTrack(4);
    require(frozen != nullptr && frozen->frozen, label + ": track 4 is frozen");

    const auto after = play("after Freeze");
    check(after.delay == kMainDelay && after.rendered == kMainDelay,
          "T3: Freeze of the slow track (blocks of " + block + ") lowers the song's delay by the device's " +
              std::to_string(kSlow) + " samples: " + std::to_string(before.delay) + " to " +
              std::to_string(after.delay) + " (rendered " + std::to_string(after.rendered) + ")");
    check(before.click - after.click == kSlow,
          "T3: after Freeze (blocks of " + block + ") the click comes the device's delay sooner: " +
              std::to_string(before.click) + " to " + std::to_string(after.click));
    check(after.plain - after.click == before.plain - before.click,
          "T3: after Freeze (blocks of " + block + ") the track without a device keeps its place against the click: " +
              std::to_string(after.plain - after.click) + " against " + std::to_string(before.plain - before.click));
    check(after.slow - after.click == before.slow - before.click,
          "T3: after Freeze (blocks of " + block + ") the frozen track keeps its place against the click: " +
              std::to_string(after.slow - after.click) + " against " + std::to_string(before.slow - before.click));
    check(driver.oversizeRefusals() == 0, label + ": every block was taken");
    driver.close();
}

// T4. Track 4 plays a steady level through its slow device and then Utility, a built-in effect with
// no song position, panned hard left. Utility's Mute is drawn as Automation Mode draws it: on up to
// beat 5, off from beat 5 on, a step. Track 5 plays an impulse exactly at beat 5, with no device,
// panned hard right. Utility takes a lane's value at its frame (DF-E50) and its gain rises from the
// first sample after it, so track 4 must be first heard exactly where beat 5 leaves Main: not earlier
// by the slow device's delay. The same holds in an Export of the same song, through the export's own
// steps (beginExport, captureExportState, exportJobs, a pinned project and the queue). The same song
// without the slow device is the reference (SC-702).
void builtinStepBehindSlowDevice(const fs::path &folder, std::int32_t frames) {
#if ADI_WITH_PD
    constexpr std::int64_t beat5 = 4 * kBeat;
    constexpr std::int64_t beat5Ticks = 4 * textproj::kPPQ;
    const auto block = std::to_string(frames);
    const auto steady = folder / "builtin-steady.wav";
    {
        audio::WavWriter writer(steady, kRate, 1, audio::WavFormat::Float32);
        std::vector<float> samples(static_cast<std::size_t>(4 * kBar), .1f);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto beat = writeImpulse(folder, "builtin-beat5.wav", 4 * kBar, beat5);
    const engine::DeviceLoader loader = device::withBuiltinDevices(loadSlow);
    for (const bool slow : {false, true}) {
        const auto label = std::string("T4 Utility's Mute, blocks of ") + block +
                           (slow ? ", slow device before it" : ", no slow device");
        const auto song = std::string(slow ? "slow-utility-" : "plain-utility-") + block;
        auto doc = openSong(folder / (song + ".adi"), loader);
        require(!readTransportSettings(doc->store()).metronome, label + ": the metronome is off");
        if (slow) loadSlowDevice(*doc, 4);
        require(doc->insertBuiltin("org.adidaw.builtin.utility", 4, {}) && doc->synchronise(),
                label + ": load Utility after it: " + doc->error());
        dropFile(*doc, steady, 4, 0);
        dropFile(*doc, beat, 5, 0);
        require(edit(*doc, "mixer.setPan", {{"id", 4}, {"pan", -1.0}}) &&
                    edit(*doc, "mixer.setPan", {{"id", 5}, {"pan", 1.0}}),
                label + ": pan track 4 left and track 5 right");
        // Automation Mode's chooser on track 4, then three Add Breakpoint batches on Utility's Mute.
        std::optional<ui::AutomationTarget> mute;
        {
            const auto parameters = doc->automationParameters(4);
            for (const auto &choice : ui::automationChoices(*doc->view().current(), 4, parameters.get()))
                if (choice.ownerKind == "device" && choice.device == "Utility" && choice.paramName == "Mute")
                    mute = choice;
        }
        require(mute.has_value() && mute->stepped, label + ": the chooser offers Utility's Mute, a switch");
        const std::array<std::pair<std::int64_t, double>, 3> points{{{0, 1.0}, {beat5Ticks, 1.0}, {beat5Ticks, 0.0}}};
        for (const auto &[tick, value] : points) {
            const auto snap = doc->view().current();
            ui::AutomationIds ids;
            ids.lane = doc->store().db().execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM automation_lanes").getInt64();
            ids.data = doc->store().db().execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM automation_data").getInt64();
            ids.point = 1;
            auto ops = ui::addAutomationPoint(ui::envelopeOf(*snap, *mute), *mute, tick, value, mute->defaultValue, ids);
            require(!ops.empty() && doc->ops().submit(std::move(ops)).ok && doc->synchronise(),
                    label + ": add a breakpoint");
        }

        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open the software device");
        const auto latency = graphLatency(*doc);
        check(latency == (slow ? kSlow : 0), label + ": the song's delay is " + std::to_string(latency) + " samples");
        const auto heard = playFromStart(*doc, driver, frames, beat5 + 2 * kSlow);
        check(driver.oversizeRefusals() == 0, label + ": every block was taken");
        stopPlaying(*doc, driver, frames);
        driver.close();
        const auto impulse = firstOver(heard.right, .25f);
        const auto opened = firstOver(heard.left, 1e-5f);
        require(impulse >= 0 && opened >= 0, label + ": Main holds track 5's impulse and track 4 after the step");
        std::printf("T4 blocks of %d, %s, playback: beat 5 leaves Main at %lld; track 4 is first heard at %lld (%+lld)\n",
                    frames, slow ? "slow device before Utility" : "no slow device", static_cast<long long>(impulse),
                    static_cast<long long>(opened), static_cast<long long>(opened - impulse));
        check(impulse == beat5 + (slow ? kSlow : 0),
              label + ": beat 5 leaves Main the song's delay after the transport, at " + std::to_string(impulse));
        check(opened == impulse, label + ": in playback Utility's Mute step at beat 5 acts where beat 5 leaves Main, " +
                                     std::to_string(impulse) + ": first heard at " + std::to_string(opened) + ", " +
                                     std::to_string(opened - impulse) + " samples from beat 5");

        // Export: Main, two bars, 32-bit float, no dither, no normalization.
        require(doc->beginExport() && doc->exportReady() && doc->captureExportState(),
                label + ": start the export: " + doc->error());
        ui::ExportChoices choices;
        choices.lengthTicks = 2 * kBarTicks;
        choices.bitDepth = 32;
        choices.dither = "No Dither";
        const auto file = folder / (song + ".wav");
        auto jobs = ui::exportJobs(choices, doc->store().path(), file, *doc->view().current()->tempo);
        require(jobs.size() == 1, label + ": one export job");
        jobs.front().session.precision = doc->session().graph().precision();
        jobs.front().session.delayCompensation = doc->session().graph().delayCompensation();
        render::Control control;
        control.heavyJob = doc->exportLease();
        control.stop = control.heavyJob->stopToken();
        control.pinnedProject = render::PinnedProject::capture(doc->store());
        render::Queue queue;
        queue.add(std::move(jobs.front()));
        queue.run(loader, control);
        const auto delivered = queue.snapshot();
        doc->endExport();
        require(delivered.size() == 1 && delivered.front().result.state == render::JobState::Completed,
                label + ": the export completes: " + (delivered.empty() ? std::string() : delivered.front().result.error));
        audio::WavReader wav(file);
        const auto length = static_cast<std::size_t>(wav.frames());
        std::vector<float> interleaved(length * wav.channels());
        require(wav.channels() == 2 && wav.read(interleaved.data(), static_cast<std::uint32_t>(length)) == length,
                label + ": read the export");
        std::vector<float> left(length), right(length);
        for (std::size_t i = 0; i < length; ++i) {
            left[i] = interleaved[2 * i];
            right[i] = interleaved[2 * i + 1];
        }
        const auto exportedImpulse = firstOver(right, .25f);
        const auto exportedOpened = firstOver(left, 1e-5f);
        std::printf("T4 blocks of %d, %s, Export: beat 5 at %lld; track 4 is first heard at %lld (%+lld)\n", frames,
                    slow ? "slow device before Utility" : "no slow device", static_cast<long long>(exportedImpulse),
                    static_cast<long long>(exportedOpened), static_cast<long long>(exportedOpened - exportedImpulse));
        check(exportedImpulse == beat5, label + ": the Export holds beat 5 at sample " + std::to_string(beat5) +
                                            ", at " + std::to_string(exportedImpulse));
        check(exportedOpened == exportedImpulse,
              label + ": in the Export Utility's Mute step at beat 5 acts at beat 5, " + std::to_string(exportedImpulse) +
                  ": first heard at " + std::to_string(exportedOpened));

        // Parked: Monitor In on track 4, the playhead parked 100 samples after the step, and a steady
        // level at the input. Parked, Utility reads its lane at the playhead, where Mute is off, as the
        // strip does (ADR-0164 d1): the input is heard once it has passed the slow device. Read the
        // slow device's delay back from the playhead, Mute would still be on and nothing would be heard.
        require(edit(*doc, "track.setMonitorMode", {{"id", 4}, {"mode", 1}}), label + ": Monitor In on track 4");
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open the software device again");
        doc->setInputChannels(1);
        require(doc->mailbox().post(ui::TransportMailbox::Command::Locate, beat5 + 100), label + ": park after the step");
        std::vector<float> input(static_cast<std::size_t>(frames), .1f), monitorLeft(static_cast<std::size_t>(frames)),
            monitorRight(static_cast<std::size_t>(frames));
        std::int64_t monitored = -1;
        for (std::int64_t done = 0; done < 3 * kSlow && monitored < 0; done += frames) {
            const float *in[]{input.data()};
            float *out[]{monitorLeft.data(), monitorRight.data()};
            driver.process(out, 2, in, 1, frames, engine::OutputChannelMap{3});
            const auto at = firstOver(monitorLeft, 1e-5f);
            if (at >= 0) monitored = done + at;
        }
        const bool parked = !doc->session().transport().playing() &&
                            doc->session().transport().position() == beat5 + 100;
        driver.close();
        check(parked && monitored >= 0, label + ": parked after the step, Utility lets the monitored input through" +
                                            (monitored >= 0 ? ", first heard " + std::to_string(monitored) +
                                                                  " samples after the input began"
                                                            : std::string(", but nothing was heard")));
    }
#else
    (void)folder;
    (void)frames;
#endif
}

// Draw the Track Activator step with three Add Breakpoint edits, as in Automation Mode.
void muteAtBeatFive(ui::ProjectDocument &doc, std::int64_t track, const std::string &label) {
    const auto activator = ui::activatorTarget(track);
    const std::array<std::pair<std::int64_t, double>, 3> points{{{0, 0.0}, {kBarTicks, 0.0}, {kBarTicks, 1.0}}};
    for (const auto &[tick, value] : points) {
        const auto snap = doc.view().current();
        ui::AutomationIds ids;
        ids.lane = doc.store().db().execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM automation_lanes").getInt64();
        ids.data = doc.store().db().execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM automation_data").getInt64();
        ids.point = 1;
        auto ops = ui::addAutomationPoint(ui::envelopeOf(*snap, activator), activator, tick, value, 0.0, ids);
        require(!ops.empty() && doc.ops().submit(std::move(ops)).ok && doc.synchronise(),
                label + ": add an activator breakpoint");
    }
}

// T5. Track 4 plays a steady level through its slow device, inside a group panned hard left. The
// group's Track Activator is drawn as Automation Mode draws it: on up to beat 5, off from beat 5 on.
// Track 5 plays an impulse exactly at beat 5, panned hard right. A group switched off shows its meter
// as off (SC-622). The sign follows the sound: it is first shown in the block in which beat 5 leaves
// Main, not earlier by the slow device's delay. The meter is published once per block, from the
// block's last sample, so the check is the block (SC-702).
void groupOffSignBehindSlowDevice(const fs::path &folder, std::int32_t frames) {
    constexpr std::int64_t beat5 = 4 * kBeat;
    const auto block = std::to_string(frames);
    const auto steady = folder / "group-steady.wav";
    {
        audio::WavWriter writer(steady, kRate, 1, audio::WavFormat::Float32);
        std::vector<float> samples(static_cast<std::size_t>(4 * kBar), .1f);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto beat = writeImpulse(folder, "group-beat5.wav", 4 * kBar, beat5);
    for (const bool slow : {false, true}) {
        const auto label = std::string("T5 group's off sign, blocks of ") + block +
                           (slow ? ", slow device in the group" : ", no slow device");
        auto doc = openSong(folder / ((slow ? "slow-group-" : "plain-group-") + block + ".adi"));
        require(!readTransportSettings(doc->store()).metronome, label + ": the metronome is off");
        if (slow) loadSlowDevice(*doc, 4);
        dropFile(*doc, steady, 4, 0);
        dropFile(*doc, beat, 5, 0);
        // Group Tracks on track 4, as the window's command makes it.
        auto grouped = ui::groupTrack(doc->view().current()->tracks, 4);
        const auto group = grouped.select;
        require(grouped.refusal.empty() && doc->ops().submit(std::move(grouped.ops)).ok && doc->synchronise(),
                label + ": group track 4");
        require(edit(*doc, "mixer.setPan", {{"id", group}, {"pan", -1.0}}) &&
                    edit(*doc, "mixer.setPan", {{"id", 5}, {"pan", 1.0}}),
                label + ": pan the group left and track 5 right");
        muteAtBeatFive(*doc, group, label);

        device::DeviceCore driver;
        require(driver.open(*doc, kRate, frames, frames).opened, label + ": open the software device");
        const auto latency = graphLatency(*doc);
        check(latency == (slow ? kSlow : 0), label + ": the song's delay is " + std::to_string(latency) + " samples");
        const auto *strip = doc->session().strips().stripFor(group);
        require(strip != nullptr, label + ": the group has a strip");
        std::int64_t offFrom = -1;
        const auto heard = playFromStart(*doc, driver, frames, beat5 + 2 * kSlow, [&](std::int64_t first) {
            if (offFrom < 0 && strip->meter().off.load(std::memory_order_relaxed)) offFrom = first;
        });
        check(driver.oversizeRefusals() == 0, label + ": every block was taken");
        stopPlaying(*doc, driver, frames);
        driver.close();
        const auto impulse = firstOver(heard.right, .25f);
        require(impulse >= 0, label + ": Main holds track 5's impulse");
        std::int64_t quiet = -1;
        for (auto i = static_cast<std::size_t>(impulse); i < heard.left.size() && quiet < 0; ++i)
            if (std::abs(heard.left[i]) < 1e-6f) quiet = static_cast<std::int64_t>(i);
        std::printf("T5 blocks of %d, %s: beat 5 leaves Main at %lld; the group falls silent at %lld; its meter is "
                    "first off in the block from %lld\n",
                    frames, slow ? "slow device in the group" : "no slow device", static_cast<long long>(impulse),
                    static_cast<long long>(quiet), static_cast<long long>(offFrom));
        check(impulse == beat5 + (slow ? kSlow : 0),
              label + ": beat 5 leaves Main the song's delay after the transport, at " + std::to_string(impulse));
        // The strip ramps a mute over 5 ms (240 samples) from its next control point.
        check(quiet >= impulse && quiet < impulse + 1000,
              label + ": the group falls silent where beat 5 leaves Main, at " + std::to_string(quiet));
        const auto expected = impulse / frames * frames;
        check(offFrom == expected, label + ": the group's meter is first shown off in the block in which beat 5 "
                                           "leaves Main, from " + std::to_string(expected) + ": from " +
                                           std::to_string(offFrom));
    }
}

// SC-702. Drive ProjectDocument as the window does and read the port worker's queue, without a
// physical port. The held note crosses beat 5. A second note begins exactly on the muted side.
void midiPortBehindSlowDevice(const fs::path &folder, std::int32_t frames, bool viaTrack) {
    for (const bool slow : {false, true}) {
        const auto route = std::string(viaTrack ? "via-track" : "direct");
        const auto label = "T6 MIDI port " + route + ", blocks of " + std::to_string(frames) +
                           (slow ? ", slow device" : ", no slow device");
        auto doc = openSong(folder / (route + (slow ? "-slow-" : "-plain-") + std::to_string(frames) + ".adi"));
        constexpr std::int64_t track = 2;
        const std::int64_t sender = viaTrack ? 3 : track;
        if (slow) loadSlowDevice(*doc, track);
        if (viaTrack) {
            test::installMidiTrackOutputs(doc->store());
            require(edit(*doc, "routing.setMidiTrackOutput", {{"id", track}, {"destination", sender}, {"channel", 4}}),
                    label + ": send to the other MIDI track");
        }
        require(edit(*doc, "routing.connect", {{"id", 81}, {"srcKind", "track"}, {"src", sender}, {"dstKind", "hw_out"},
                                                {"dst", 0}, {"kind", "main"}, {"midiPort", "out:test"}, {"midiChannel", 7}}),
                label + ": choose MIDI To");
        require(edit(*doc, "clip.create", {{"id", 1}, {"track", track}, {"kind", "midi"}, {"pos", 0},
                                             {"length", 2 * kBarTicks}}), label + ": make a MIDI clip");
        for (int i = 0; i < 2; ++i)
            require(edit(*doc, "note.insert", {{"clip", 1}, {"note", i + 1}, {"start", (3 + i) * textproj::kPPQ},
                                               {"dur", 2 * textproj::kPPQ}, {"key", 60 + i}, {"vel", 100}}),
                    label + ": draw a note");
        muteAtBeatFive(*doc, track, label);
        doc->prepare(kRate, frames);
        auto feed = std::make_unique<ui::MidiOutputFeed>();
        std::vector<float> left(static_cast<std::size_t>(frames)), right(left.size());
        float *channels[]{left.data(), right.data()};
        engine::AudioIo io;
        io.frames = frames;
        io.out = channels;
        io.numOut = 2;
        require(doc->mailbox().post(ui::TransportMailbox::Command::Locate, 0) &&
                    doc->mailbox().post(ui::TransportMailbox::Command::Play), label + ": play");
        std::int64_t start = -1, attack = -1, release = -1;
        int notes = 0, releases = 0;
        for (std::int64_t first = 0; start < 0 || first - start < kBar + 2 * kSlow; first += frames) {
            require(first < 4 * kBar, label + ": playback did not start");
            io.streamTimeSamples = first;
            {
                ui::MidiOutputFeed::Block output(*feed, first, static_cast<double>(first) * 1000.0 / kRate, kRate);
                io.midiHardware = &output.sink;
                doc->process(io);
            }
            if (start < 0 && doc->mailbox().playing()) start = first;
            for (ui::MidiOutputFeed::Packet packet; feed->pop(packet);) {
                if (packet.epoch != feed->revision()) continue;
                require(packet.port == engine::midiPortKey("out:test") && packet.track == sender, label + ": right output");
                const auto sample = std::llround(packet.dueMs * kRate / 1000.0) - start;
                if ((packet.word & 0xfff00000u) == 0x20900000u) {
                    ++notes;
                    if (packet.word == 0x20963c64u) attack = sample; // channel 7, C, velocity 100
                } else if (packet.word == (viaTrack ? 0x20863c00u : engine::kMidiHardwareRelease)) {
                    // A track sends its own note-off. A direct port releases the whole route.
                    ++releases;
                    release = sample;
                }
            }
        }
        doc->release();
        const auto delay = slow ? kSlow : 0;
        std::printf("%s: note at %lld, release at %lld\n", label.c_str(), static_cast<long long>(attack),
                    static_cast<long long>(release));
        check(notes == 1 && attack == 3 * kBeat + delay, label + ": only the first note goes out, on beat 4");
        check(releases == 1 && release == kBar + delay, label + ": beat 5 releases the held note exactly once");
    }
}

void runAll(const fs::path &folder, std::string_view only, test::Groups &groups) {
    for (const auto frames : kBlocks) {
        const auto part = std::to_string(frames);
        const auto selected = [&](const char *id) {
            return (only.empty() || only == id) && groups.begin(part, std::string(id) + "-" + part);
        };
        if (selected("T1")) takeBesideSlowDevice(folder, frames);
        if (selected("T2")) volumeStepOnSlowTrack(folder, frames);
        if (selected("T3")) freezeSlowTrack(folder, frames);
        if (selected("T4")) builtinStepBehindSlowDevice(folder, frames);
        if (selected("T5")) groupOffSignBehindSlowDevice(folder, frames);
        if (selected("T6")) {
            midiPortBehindSlowDevice(folder, frames, false);
            midiPortBehindSlowDevice(folder, frames, true);
        }
    }
}
} // namespace

// No argument runs every test. --slow-device-only runs them too, alone, and takes T1 to T6 to run one;
// any other name is refused, so a typo never passes with no checks.
int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string_view only;
    const bool byPart = argc >= 2 && std::string_view(argv[1]) == "--part";
    if (argc >= 2 && !byPart && std::string_view(argv[1]) != "--slow-device-only") {
        std::printf("usage: %s [--slow-device-only [T1|T2|T3|T4|T5|T6]]\n", argv[0]);
        return 2;
    }
    if (!byPart && argc >= 3) only = argv[2];
    if (!byPart && (argc > 3 || (argc == 3 && only != "T1" && only != "T2" && only != "T3" && only != "T4" &&
                       only != "T5" && only != "T6"))) {
        std::printf("usage: %s [--slow-device-only [T1|T2|T3|T4|T5|T6]]\n", argv[0]);
        return 2;
    }
    try {
        test::TempDirectory folder("slow_device", "songs");
        test::Groups groups(argc, argv, checks);
        runAll(folder.path(), only, groups);
        if (!groups.complete()) return 2;
    } catch (const std::exception &error) {
        check(false, error.what());
    }
    std::printf("%s -- %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
