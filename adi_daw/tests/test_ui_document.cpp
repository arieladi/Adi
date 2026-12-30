// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_groups.hpp"
#include "wait_for_event.hpp"
#include "midi_destinations_fixture.hpp"
#include "older_minor_fixture.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/track_image.hpp"
#include "adi/controller_lanes.hpp"
#include "adi/digest.hpp"
#include "adi/blob.hpp"
#include "adi/builtin_catalog.hpp"
#include "adi/rack_presets.hpp"
#include "adi/clip_commands.hpp"
#include "adi/warp_commands.hpp"
#include "adi/edit_plan.hpp"
#include "adi/engine/clip_details.hpp"
#include "adi/engine/midi_memory.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/recording_recovery_plan.hpp"
#include "adi/library/index.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/media/publish_file.hpp"
#include "adi/project_backup.hpp"
#include "adi/recording_commands.hpp"
#include "adi/scan_process.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/render/queue.hpp"
#include "adi/settings/store.hpp"
#include "adi/track_audio_input.hpp"
#include "adi/ui/playback_problems.hpp"
#include "adi/ui/plugin_hold_off.hpp"
#include "adi/ui/project_backup_schedule.hpp"
#include "adi/ui/project_document.hpp"
#include "adi/ui/recording_edits.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/ui/automation_mode.hpp"
#include "knobs_device.hpp"
#include "plugin_window_undo_fixture.hpp"
#include "temp_directory.hpp"
#include "chain_mix_fixture.hpp"
#include "adi/drum_pad.hpp"
#include "adi/note_diff.hpp"
#include "return_project_fixture.hpp"
#include "scoped_environment.hpp"
#include "track_render_wait.hpp"
#include "juce/builtin_host.hpp"
#include "juce/builtin_samples.hpp"
#include "juce/device_core.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif
using namespace adi;
namespace {
int checks = 0, failures = 0;
void check(bool ok, const char *what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what);
    }
}
class Tone final : public engine::Node {
  public:
    void process(const engine::NodeIo &io) noexcept override {
        for (int i = 0; i < io.frames; ++i) {
            const auto sample =
                io.transport ? io.transport->timelineSample + io.blockOffset + i : 0;
            const float value =
                io.transport && io.transport->playing
                    ? static_cast<float>(.2 * std::sin(2 * 3.141592653589793 * 750 *
                                                       static_cast<double>(sample) / 48000))
                    : 0;
            for (int c = 0; c < io.channels; ++c)
                io.out[c][io.blockOffset + i] = value;
        }
    }
    const char *name() const noexcept override { return "document tone"; }
};
class WorkerTone final : public engine::Node {
  public:
    bool canProcessOnWorker() const noexcept override { return true; }
    void process(const engine::NodeIo &io) noexcept override {
        for (int c = 0; c < io.channels; ++c)
            std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.125f);
    }
    const char *name() const noexcept override { return "device graph worker tone"; }
};
// Step 1.28, test d: an older ADI opens a song one minor newer than itself
// read-write (SPEC 11), says so in one sentence, and keeps the MPE zone of a
// hardware MIDI output through an edit and a reopen. This build stands in for
// a 1.25 build facing a 1.28 song.
void newerSongKeepsMpeOutput(const std::filesystem::path &dir) {
    const auto file = dir / "newer-mpe.adi";
    std::int64_t keys = 0;
    {
        std::string error;
        auto made = ui::ProjectDocument::open(file, true, {}, error);
        check(made != nullptr, "1.28 test d: create a song");
        if (!made) return;
        for (const auto &track : made->view().current()->tracks)
            if (!keys && track->kind == "midi") keys = track->id;
        OpRequest route;
        route.opType = "routing.connect";
        route.payload = {{"id", 81}, {"srcKind", "track"}, {"src", keys}, {"dstKind", "hw_out"}, {"dst", 0},
                         {"kind", "main"}, {"midiPort", "out:synth"}, {"midiChannel", 1},
                         {"mpeZone", "lower"}, {"mpeMembers", 5}};
        check(keys != 0 && made->ops().submit(route).ok && made->synchronise(),
              "1.28 test d: store a lower zone of five members");
        // One minor newer than this build. The number may be one ADR-0318 d12 leaves empty;
        // the SPEC 11 path for a newer minor is the same for every number.
        made->store().db().exec("PRAGMA user_version = " + std::to_string(kUserVersion + 1));
        made->release();
    }
    const rows::MidiOutput zoned{"out:synth", 1, engine::MpeOutputZone{false, 5}};
    const auto expected = "This project was made by a newer ADI (format 1." + std::to_string(kSchemaMinor + 1) +
                          ", this build supports 1." + std::to_string(kSchemaMinor) +
                          "). This build cannot show everything in the project. Unseen data is kept as it is.";
    for (int pass = 0; pass < 2; ++pass) {
        std::string error;
        auto document = ui::ProjectDocument::open(file, false, {}, error);
        check(document != nullptr && !document->store().readOnly(),
              "1.28 test d: the older build opens it for writing");
        if (!document) return;
        check(document->warning().find(expected) != std::string::npos,
              "1.28 test d: it says in one sentence that a newer ADI made the song");
        const auto *track = document->view().current()->findTrack(keys);
        check(track && track->midiOutput == zoned, "1.28 test d: it reads and keeps the MPE zone");
        if (pass == 0) {
            OpRequest rename;
            rename.opType = "track.rename";
            rename.payload = {{"id", keys}, {"name", "Keys 2"}};
            check(document->ops().submit(rename).ok && document->synchronise() &&
                      document->view().current()->findTrack(keys)->midiOutput == zoned,
                  "1.28 test d: an edit in the older build keeps the zone");
        }
        document->release();
    }
}

// SC-384: a rate or buffer the engine cannot use is said in plain words, once, and cleared when a usable
// format runs again.
void unusableFormatSaid(const std::filesystem::path &dir) {
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "unusable-format.adi", true, {}, error);
    check(document != nullptr, "SC-384: a project for the device's formats");
    if (!document) return;
    document->prepare(48000.0, 512);
    check(!document->takeFormatProblem().has_value(), "SC-384: a usable format says nothing");
    document->prepare(32000.0, 512);
    const auto low = document->takeFormatProblem();
    check(low && low->find("32000 Hz") != std::string::npos && low->find("44.1 kHz") != std::string::npos &&
              low->find("Settings > Audio") != std::string::npos,
          "SC-384: 32 kHz is said: ADI needs 44.1 kHz or more, and where to choose");
    check(!document->takeFormatProblem().has_value(), "SC-384: said once");
    document->prepare(48000.0, 8192);
    const auto big = document->takeFormatProblem();
    check(big && big->find("8192") != std::string::npos && big->find("4096") != std::string::npos,
          "SC-384: a buffer of 8192 is said: 4096 at most");
    document->prepare(48000.0, 512);
    const auto cleared = document->takeFormatProblem();
    check(cleared && cleared->empty(), "SC-384: a usable format again clears the line");
    document->release();
}

void deviceGraphWorkers(const std::filesystem::path &dir) {
    std::array<WorkerTone, 4> sources;
    std::vector<std::int64_t> tracks;
    settings::AppSettings preferences(appdata::App::Daw, dir / "device-graph-workers.json");
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "device-graph-workers.adi", true, {}, error);
    check(document != nullptr, "graph workers: open a project through the document");
    if (!document) return;
    auto &session = document->session();
    for (const auto &track : document->view().current()->tracks)
        if (track->kind == "audio" || track->kind == "midi")
            tracks.push_back(track->id);
    check(tracks.size() == sources.size(), "graph workers: independent audio and MIDI strips");
    if (tracks.size() != sources.size()) return;
    session.setSourcesFor([&](std::int64_t id) {
        for (std::size_t i = 0; i < tracks.size(); ++i)
            if (id == tracks[i]) return std::vector<engine::Node *>{&sources[i]};
        return std::vector<engine::Node *>{};
    });

    constexpr int minimum = settings::kGraphWorkersMinimumFrames;
    int lastGrant = 0;
    document->configureGraphWorkers([&](std::int32_t granted) -> std::uint32_t {
        lastGrant = granted;
        return settings::graphWorkersEnabled(preferences.get(settings::kGraphWorkersKey), granted) ? 2U : 0U;
    }, minimum);
    device::DeviceCore driver;
    const auto workerCount = [&] { return session.graph().currentGraph()->renderWorkerCount(); };
    check(driver.open(*document, 48000, 2048, 1023).sizeMismatch() &&
              lastGrant == 1023 && workerCount() == 0,
          "graph workers: a large request with a 1023-frame grant stays serial");
    const auto before = session.stats().rebuilds;
    check(driver.changeBlockSize(48000, 256, minimum).sizeMismatch() &&
              lastGrant == minimum && workerCount() == 2 && session.stats().rebuilds == before + 1,
          "graph workers: a small request with a 1024-frame grant prepares workers in one build");

    std::array<float, minimum> left{}, right{};
    std::array<float *, 2> outputs{left.data(), right.data()};
    driver.process(outputs.data(), 2, nullptr, 0, minimum - 1);
    check(session.graph().currentGraph()->stats().workerNodeBlocks == 0 && left[0] > 0,
          "graph workers: a short callback renders serially on the prepared graph");
    driver.process(outputs.data(), 2, nullptr, 0, minimum);
    const auto parallelLeft = left;
    const auto parallelRight = right;
    check(session.graph().currentGraph()->stats().workerNodeBlocks > 0 && left[0] > 0,
          "graph workers: a full callback dispatches independent tracks");
    auto *parallel = session.graph().currentGraph();
    const auto builds = session.stats().rebuilds;
    check(driver.changeBlockSize(48000, 2048, minimum).opened &&
              session.graph().currentGraph() == parallel && session.stats().rebuilds == builds,
          "graph workers: unchanged grant and policy preserve the live graph");

    check(preferences.set(settings::kGraphWorkersKey, "off", {}, error),
          "graph workers: the internal Off override is accepted");
    check(driver.changeBlockSize(48000, 2048, minimum).opened &&
              workerCount() == 0 && session.stats().rebuilds == builds + 1,
          "graph workers: Off takes effect at the same granted format");
    driver.process(outputs.data(), 2, nullptr, 0, minimum);
    check(left == parallelLeft && right == parallelRight, "graph workers: serial and parallel output match exactly");
    check(preferences.set(settings::kGraphWorkersKey, "auto", {}, error),
          "graph workers: automatic device policy can be restored");
    check(driver.changeBlockSize(48000, 4096, 2048).opened && workerCount() == 2 &&
              driver.changeBlockSize(48000, 4096, 512).opened && lastGrant == 512 && workerCount() == 0,
          "graph workers: changing device size back below the boundary removes the workers");
    driver.close();
    check(driver.open(*document, 48000, 256, minimum).opened && workerCount() == 2,
          "graph workers: a restarted device reapplies its actual grant");
    driver.close();
}
double bin(const std::array<float, 2048> &data, int k) {
    std::complex<double> sum{};
    for (int i = 0; i < 1024; ++i)
        sum += static_cast<double>(data[static_cast<std::size_t>(i) * 2]) *
               std::polar(1., -2 * 3.141592653589793 * k * i / 1024.);
    return std::abs(sum) / 512.;
}

// A declared nonzero runtime latency prevents the publication test from passing merely because
// DevicePanelData::latency defaulted to zero. The two controls retain the shared headless fixture.
class SurfaceKnobs : public device::DeviceInstance {
  public:
    explicit SurfaceKnobs(std::int32_t initialLatency = 37, engine::EventFlow flow = engine::EventFlow::Through,
                          std::string cutoffId = "cutoff")
        : reportedLatency(initialLatency), controls(std::move(cutoffId)), flow_(flow) {}
    const device::DeviceIdentity &identity() const noexcept override { return controls.identity(); }
    bool loaded() const noexcept override { return true; }
    std::string_view processingIssue() const noexcept override { return issue; }
    void process(const engine::NodeIo &io) noexcept override { device::passThrough(io); }
    std::int32_t latencySamples() const noexcept override { return reportedLatency; }
    engine::EventFlow eventFlow() const noexcept override { return flow_; }
    std::int32_t paramCount() const noexcept override { return controls.paramCount(); }
    const device::ParamDescriptor *paramAt(std::int32_t i) const noexcept override { return controls.paramAt(i); }
    device::ParamValue getParam(const std::string &id) const noexcept override { return controls.getParam(id); }
    bool setParam(const std::string &id, const device::ParamValue &v) override { return controls.setParam(id, v); }
    std::string paramText(const std::string &id, double v) const override { return controls.paramText(id, v); }
    std::int32_t reportedLatency;
    test::Knobs controls;
    std::string issue;
  private:
    engine::EventFlow flow_;
};

class SilentStateKnobs : public SurfaceKnobs {
  public:
    explicit SilentStateKnobs(std::string cutoffId = "cutoff")
        : SurfaceKnobs(0, engine::EventFlow::Through, std::move(cutoffId)) {}
    std::uint64_t stateEpoch() const noexcept override { return epoch_; }
    std::vector<std::string> stateRoles() const override { return {"chunk"}; }
    std::vector<std::uint8_t> saveState(const std::string &role) const override {
        if (role != "chunk" || refuseSave)
            return {};
        if (auto notify = std::exchange(onSave, {}))
            notify();
        return {patch};
    }
    bool loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) override {
        if (role != "chunk" || bytes.size() != 1)
            return false;
        patch = bytes.front();
        return true;
    }
    void nativeDragWithoutEnd(double value, std::int32_t index = 1) {
        broadcastParam(index, engine::ParamEventKind::Begin, 0);
        controls.setParam(paramAt(index)->id, device::ParamValue::fromNormalized(value));
        broadcastParam(index, engine::ParamEventKind::Value, value);
    }
    void nativeDrag(double value, std::int32_t index = 1) {
        nativeDragWithoutEnd(value, index);
        broadcastParam(index, engine::ParamEventKind::End, value);
    }
    void signalChangedState() {
        const auto announced = beginStateSignal();
        ++epoch_;
    }
    std::uint8_t patch = 1;
    bool refuseSave = false;
    mutable std::function<void()> onSave;
  private:
    std::uint64_t epoch_ = 0;
};

class WindowStateKnobs : public SilentStateKnobs {
  public:
    std::vector<std::uint8_t> saveState(const std::string &role) const override {
        auto bytes = SilentStateKnobs::saveState(role);
        if (!bytes.empty()) {
            const auto value = getParam(paramAt(1)->id).normalized;
            const auto scalar = std::bit_cast<Scalar>(value);
            bytes.insert(bytes.end(), scalar.begin(), scalar.end());
        }
        return bytes;
    }
    bool loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) override {
        if (bytes.size() != 1 + sizeof(double) || !SilentStateKnobs::loadState(role, {bytes.front()}))
            return false;
        Scalar scalar{};
        std::copy(bytes.begin() + 1, bytes.end(), scalar.begin());
        return setParam(paramAt(1)->id, device::ParamValue::fromNormalized(std::bit_cast<double>(scalar)));
    }
  private:
    using Scalar = std::array<std::uint8_t, sizeof(double)>;
};

// SC-171: an edit never stalls because the history is full. At the cap one edit in two hundred used
// to compact the history inside itself (1.06 s against 0.16 s, measured at 2000 steps). A document's
// edit over the cap now commits as it is, and the document compacts the history on its tick once
// nothing has been written for a moment, under the same rules.
void historyCompactsBetweenEdits(const std::filesystem::path &path) {
    std::string error;
    auto document = ui::ProjectDocument::open(path, true, {}, error);
    check(document != nullptr, "SC-171: open a project");
    if (!document)
        return;
    constexpr std::int64_t cap = 30;
    UndoRetentionPolicy policy;
    policy.maxTransactions = cap;
    check(History(document->store()).setUndoRetentionPolicy(policy).ok, "SC-171: a cap of thirty steps");
    const auto steps = [&] {
        return document->store().db().execAndGet(
            "SELECT COUNT(DISTINCT txn_id) FROM ops WHERE tags<>'ephemeral' AND op_type<>'history.root'").getInt64();
    };
    bool committed = true;
    for (int i = 0; committed && i < 3 * cap && steps() < cap + 2; ++i) {
        std::vector<OpRequest> rename(1);
        rename[0].opType = "project.setName";
        rename[0].payload = {{"name", "Step " + std::to_string(i)}};
        committed = document->ops().submit(std::move(rename)).ok && document->synchronise();
    }
    check(committed && steps() == cap + 2,
          "SC-171: edits that take the history over its cap commit without compacting it inside the edit");
    check(document->store().historyCompactionDue(), "SC-171: the compaction is left due");
    document->tick(10'000);
    check(steps() == cap + 2, "SC-171: the history is not compacted before the project has been quiet");
    document->tick(10'000 + ui::ProjectDocument::kHistoryCompactionQuietMs);
    check(steps() <= cap * 9 / 10 && !document->store().historyCompactionDue(),
          "SC-171: a quiet moment compacts the history to its low-water mark, outside any edit");
    std::vector<OpRequest> later(1);
    later[0].opType = "project.setName";
    later[0].payload = {{"name", "After"}};
    check(document->ops().submit(std::move(later)).ok && document->synchronise() &&
              document->store().db().execAndGet("SELECT name FROM project WHERE id=1").getString() == "After" &&
              document->ops().undo().ok,
          "SC-171: the compacted history still takes edits and undoes them");
}

// SC-170: never VACUUM while the song is playing, recording, or during a quiet tick;
// reclaim freed pages on song close when >= 25% of the file and >= 4 MiB are free.
void historyFileCompactionRespectsTransportAndClose(const std::filesystem::path &path) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "SC-170 doc: open a project");
    if (!doc) return;
    doc->store().db().exec(
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(91,'vst3','sc170.sampler','Sampler','instrument');"
        "INSERT INTO device_chains(id,track_id) VALUES(91,1);"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(91,91,0,91,'Sampler')");
    const auto addPresets = [&](int startIndex, int count) {
        UndoRetentionPolicy generous;
        generous.maxBytes = 25000000;
        check(History(doc->store()).setUndoRetentionPolicy(generous).ok, "SC-170 doc: generous cap");
        for (int i = 0; i < count; ++i) {
            std::vector<std::uint8_t> bytes(512 * 1024);
            std::uint64_t x = static_cast<std::uint64_t>(startIndex + i + 1) * std::uint64_t{0x9e3779b97f4a7c15ULL};
            for (std::size_t off = 0; off < bytes.size(); off += 8) {
                x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
                const std::uint64_t v = x * std::uint64_t{0x2545f4914f6cdd1dULL};
                std::memcpy(bytes.data() + off, &v, 8);
            }
            const auto hash = media::blake3Bytes(std::span<const std::byte>(
                reinterpret_cast<const std::byte *>(bytes.data()), bytes.size()));
            check(static_cast<bool>(hash), "SC-170 doc: hash blob");
            SQLite::Statement ins(doc->store().db(),
                                  "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
            ins.bind(1, hash.hex);
            ins.bind(2, bytes.data(), static_cast<int>(bytes.size()));
            ins.bind(3, static_cast<std::int64_t>(bytes.size()));
            ins.exec();
            OpRequest op;
            op.opType = "device.loadState";
            op.payload = {{"dev", 91}, {"role", "chunk"}, {"hash", hash.hex}, {"hint", "preset"}};
            check(doc->ops().submit(op).ok, "SC-170 doc: commit preset");
        }
        (void)doc->store().db().exec("PRAGMA wal_checkpoint(TRUNCATE)");
    };

    int vacuums = 0;
    sqlite3_trace_v2(
        doc->store().db().getHandle(), SQLITE_TRACE_STMT,
        [](unsigned, void *ctx, void *, void *x) -> int {
            if (x && std::strcmp(static_cast<const char *>(x), "VACUUM") == 0)
                ++(*static_cast<int *>(ctx));
            return 0;
        },
        &vacuums);

    doc->prepare(48000.0, 64);
    std::array<float, 64> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;

    // 1. Playing: lowering the undo cap trims rows but never VACUUMs.
    addPresets(0, 18);
    const auto sizeBeforePlay = std::filesystem::file_size(path);
    check(sizeBeforePlay > 8000000, "SC-170 doc: song grew past 8 MB before play");
    doc->mailbox().post(ui::TransportMailbox::Command::Play);
    doc->process(io);
    check(doc->mailbox().playing(), "SC-170 doc: transport is playing");
    UndoRetentionPolicy tight;
    tight.maxBytes = 200000;
    const auto playCap = History(doc->store()).setUndoRetentionPolicy(tight);
    const auto blobsAfterPlay = doc->store().db().execAndGet("SELECT count(*) FROM state_blobs").getInt64();
    check(playCap.ok && blobsAfterPlay <= 5 && vacuums == 0,
          (std::string("SC-170 doc: setUndoRetentionPolicy while playing prunes rows with 0 VACUUMs (vacuums=") +
              std::to_string(vacuums) + ")").c_str());
    doc->mailbox().post(ui::TransportMailbox::Command::Stop);
    doc->process(io);
    check(!doc->mailbox().playing(), "SC-170 doc: transport stopped");

    // 2. Recording: lowering the undo cap trims rows but never VACUUMs.
    addPresets(100, 18);
    vacuums = 0;
    doc->setAutomationArmed(true);
    check(doc->startRecording(0, 0, false) && doc->recording(), "SC-170 doc: recording started");
    const auto recCap = History(doc->store()).setUndoRetentionPolicy(tight);
    const auto blobsAfterRec = doc->store().db().execAndGet("SELECT count(*) FROM state_blobs").getInt64();
    check(recCap.ok && blobsAfterRec <= 5 && vacuums == 0,
          (std::string("SC-170 doc: setUndoRetentionPolicy while recording prunes rows with 0 VACUUMs (vacuums=") +
              std::to_string(vacuums) + ")").c_str());
    doc->stopRecording();
    for (int i = 0; i < 10 && (doc->recording() || doc->landingTake()); ++i) {
        doc->process(io);
        doc->tick(1000 + i * 50);
    }

    // 3. Quiet tick compaction never VACUUMs.
    doc->tick(10'000);
    doc->tick(10'000 + ui::ProjectDocument::kHistoryCompactionQuietMs);
    check(vacuums == 0,
          (std::string("SC-170 doc: quiet tick compaction never runs VACUUM (vacuums=") + std::to_string(vacuums) + ")").c_str());

    // 4. Closing the document compacts the >= 25% & >= 4 MiB freed pages cleanly.
    const auto sizeBeforeClose = std::filesystem::file_size(path);
    doc.reset();
    const auto sizeAfterClose = std::filesystem::file_size(path);
    StoreError openErr{};
    auto reopened = Store::open(path, openErr);
    const auto freelist = reopened ? reopened->db().execAndGet("PRAGMA freelist_count").getInt64() : -1;
    check(reopened != nullptr && sizeAfterClose < sizeBeforeClose / 2 && freelist == 0 &&
              reopened->db().execAndGet("PRAGMA integrity_check").getString() == "ok",
          (std::string("SC-170 doc: closing the song compacts freed pages cleanly (before=") +
              std::to_string(sizeBeforeClose) + ", after=" + std::to_string(sizeAfterClose) +
              ", freelist=" + std::to_string(freelist) + ")").c_str());
}

// SC-358: Phase Nudge Down / Up temporarily slows or speeds playback without modifying
// the song's authored tempo_map or Undo history, and returns cleanly on release or Stop.
void phaseNudgeDuringPlayback(const std::filesystem::path &path) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "SC-358 doc: open project");
    if (!doc) return;
    doc->prepare(48000.0, 64);
    std::array<float, 64> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;

    const auto authoredBpm = [&] {
        return doc->store().db().execAndGet("SELECT bpm FROM tempo_map WHERE pos_ticks=0").getDouble();
    };
    const auto undoBefore = History(doc->store()).head();

    // Stopped: nudge does nothing.
    check(!doc->setPhaseNudge(-1) && !doc->setPhaseNudge(1) && doc->phaseNudge() == 0 &&
              !doc->session().beginRender().externalTempoBpm().has_value(),
          "SC-358 doc: phase nudge does nothing while stopped");

    // Playing at 120 BPM: measure normal tick advance over 40 blocks.
    doc->mailbox().post(ui::TransportMailbox::Command::Play);
    doc->process(io);
    check(doc->mailbox().playing(), "SC-358 doc: playback started");
    const auto tick0 = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    for (int i = 0; i < 40; ++i) doc->process(io);
    const auto tickNormalEnd = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    const auto normalDelta = tickNormalEnd - tick0;
    check(normalDelta > 0, "SC-358 doc: normal playback advances musical ticks");

    // Nudge Down (-4% -> 115.2 BPM): slows tick advance without altering tempo_map or Undo.
    check(doc->setPhaseNudge(-1) && doc->phaseNudge() == -1, "SC-358 doc: engage Phase Nudge Down");
    const auto downBpm = doc->session().beginRender().externalTempoBpm();
    check(downBpm.has_value() && std::abs(*downBpm - 115.2) < 1e-6,
          "SC-358 doc: Phase Nudge Down runs playback at 115.2 BPM");
    const auto downStart = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    for (int i = 0; i < 40; ++i) doc->process(io);
    const auto downEnd = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    const auto downDelta = downEnd - downStart;
    check(downDelta > 0 && downDelta < normalDelta,
          "SC-358 doc: Phase Nudge Down advances fewer musical ticks over 40 blocks than 120 BPM");
    check(std::abs(authoredBpm() - 120.0) < 1e-6 && History(doc->store()).head() == undoBefore,
          "SC-358 doc: Phase Nudge Down leaves tempo_map at 120 BPM with zero Undo steps");

    // Release back to authored tempo (120 BPM) while still playing.
    check(doc->setPhaseNudge(0) && doc->phaseNudge() == 0 &&
              !doc->session().beginRender().externalTempoBpm().has_value(),
          "SC-358 doc: releasing Phase Nudge restores authored tempo while playing");
    const auto resumeStart = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    for (int i = 0; i < 40; ++i) doc->process(io);
    const auto resumeEnd = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    const auto resumeDelta = resumeEnd - resumeStart;
    check(std::abs(resumeDelta - normalDelta) <= 10,
          "SC-358 doc: after release playback resumes advancing at 120 BPM");

    // Nudge Up (+4% -> 124.8 BPM): speeds tick advance.
    check(doc->setPhaseNudge(1) && doc->phaseNudge() == 1, "SC-358 doc: engage Phase Nudge Up");
    const auto upBpm = doc->session().beginRender().externalTempoBpm();
    check(upBpm.has_value() && std::abs(*upBpm - 124.8) < 1e-6,
          "SC-358 doc: Phase Nudge Up runs playback at 124.8 BPM");
    const auto upStart = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    for (int i = 0; i < 40; ++i) doc->process(io);
    const auto upEnd = doc->session().beginRender().tickAtSample(doc->mailbox().position());
    const auto upDelta = upEnd - upStart;
    check(upDelta > normalDelta,
          "SC-358 doc: Phase Nudge Up advances more musical ticks over 40 blocks than 120 BPM");

    // Stopping clears any active nudge and resets performed tempo on tick().
    doc->mailbox().post(ui::TransportMailbox::Command::Stop);
    doc->process(io);
    doc->tick(1000);
    check(!doc->mailbox().playing() && doc->phaseNudge() == 0 &&
              !doc->session().beginRender().externalTempoBpm().has_value(),
          "SC-358 doc: Stop + tick clears active nudge and restores pure authored timing");

    // Recording: phase nudge is refused while recording.
    doc->setAutomationArmed(true);
    check(doc->startRecording(0, 0, false) && doc->recording(), "SC-358 doc: start recording");
    check(!doc->setPhaseNudge(1) && doc->phaseNudge() == 0,
          "SC-358 doc: phase nudge is refused while recording");
    doc->stopRecording();
    for (int i = 0; i < 10 && (doc->recording() || doc->landingTake()); ++i) {
        doc->process(io);
        doc->tick(2000 + i * 50);
    }
    check(std::abs(authoredBpm() - 120.0) < 1e-6 && History(doc->store()).head() == undoBefore,
          "SC-358 doc: authored tempo_map and Undo history remain untouched after all nudges");
}

void keptRedoReload(const std::filesystem::path &path) {
    std::string error;
    auto document = ui::ProjectDocument::open(path, true, {}, error);
    check(document != nullptr, "ADR-0269 d11: open a project for the kept Redo reload");
    if (!document)
        return;
    const auto name = [&] {
        return document->store().db().execAndGet("SELECT name FROM project WHERE id=1").getString();
    };
    constexpr std::int64_t reusedTrack = 20;
    const auto editBranch = [&](const char *projectName, const char *trackName, const char *kind) {
        std::vector<OpRequest> requests(2);
        requests[0].opType = "project.setName";
        requests[0].payload = {{"name", projectName}};
        requests[1].opType = "track.create";
        requests[1].payload = {{"id", reusedTrack}, {"name", trackName}, {"kind", kind}};
        return document->ops().submit(std::move(requests)).ok && document->synchronise();
    };
    if (!editBranch("Kept", "Older MIDI Track", "midi") || !document->ops().undo().ok ||
        !editBranch("Current", "Newer Audio Track", "audio")) {
        check(false, "ADR-0269 d11: create an abandoned Redo line");
        return;
    }
    const auto head = History(document->store()).head();
    OpRequest arm;
    arm.opType = "session.setTrackArm";
    arm.payload = {{"id", reusedTrack}, {"armed", true}};
    const auto trackState = [&](std::string_view trackName, bool armed) {
        const auto snapshot = document->view().current();
        const auto *track = snapshot->findTrack(reusedTrack);
        return track && track->name == trackName && track->recordArmed == armed &&
               document->recordStates().at(reusedTrack).armed == armed;
    };
    check(document->ops().submit(arm).ok && document->synchronise() && trackState("Newer Audio Track", true) &&
              History(document->store()).head() == head,
          "ADR-0269 d13: a manually armed track reuses the numeric ID of a different track on the kept line");
    const auto branches = History(document->store()).branches();
    const auto kept = std::find_if(branches.begin(), branches.end(), [](const auto &branch) {
        return branch.keptRedoStateHash.has_value();
    });
    check(kept != branches.end(), "ADR-0269 d11: the history exposes the lasting Redo entry");
    if (kept == branches.end())
        return;

    auto reload = document->reopenAtStoredHistory(ui::HistoryKeptRedoTarget{kept->id}, 100);
    check(reload.document && reload.error.empty(), "ADR-0269 d11: restore the kept line and reload its Session");
    if (!reload.document)
        return;
    document = std::move(reload.document);
    const auto restore = History(document->store()).nextUndo();
    check(name() == "Kept" && restore && restore->opCount == 1 && restore->sessionReloadRequired,
          "ADR-0269 d11: reopening loads the recorded state and names one new Undo step");
    check(trackState("Older MIDI Track", false),
          "ADR-0269 d13: the restored MIDI track does not inherit the unrelated audio track's manual Arm");
    if (!restore)
        return;
    const auto stale = document->reopenAtStoredHistory(ui::HistoryStepTarget{ui::HistoryDirection::Undo, 0}, 200);
    check(!stale.document && !stale.error.empty() && name() == "Kept",
          "ADR-0269 d11: a stale queued history command leaves the recorded project untouched");
    auto undo = document->reopenAtStoredHistory(ui::HistoryStepTarget{ui::HistoryDirection::Undo, restore->txnId}, 300);
    check(undo.document && undo.error.empty(), "ADR-0269 d11: the restore itself can be undone through reload");
    if (!undo.document)
        return;
    document = std::move(undo.document);
    check(name() == "Current" && History(document->store()).head() == head,
          "ADR-0269 d11: one Undo restores the state from before the kept line was restored");
    check(trackState("Newer Audio Track", false),
          "ADR-0269 d13: undoing a wholesale restore keeps the authored arm state");
    auto redo = document->reopenAtStoredHistory(ui::HistoryStepTarget{ui::HistoryDirection::Redo, restore->txnId}, 400);
    if (redo.document)
        document = std::move(redo.document);
    check(redo.error.empty() && name() == "Kept", "ADR-0269 d11: Redo restores the same recorded state");
    OpRequest laterEdit;
    laterEdit.opType = "project.setName";
    laterEdit.payload = {{"name", "Later edit"}};
    if (document->ops().submit(laterEdit).ok && document->synchronise()) {
        const auto later = History(document->store()).head();
        const auto pending = document->ops().restoreHistoryHead(head, 500);
        check(!pending.ok && pending.sessionReloadRequired && name() == "Later edit" &&
                  History(document->store()).head() == later,
              "ADR-0269 d11: history navigation preflights reload before undoing any later edits");
    } else {
        check(false, "ADR-0269 d11: add a step after the restore");
    }
    if (!document->ops().undo().ok || !document->synchronise())
        throw std::runtime_error("could not return to the restored head");
    // Both opens refuse an unsupported view. A reader holds the pre-rollback snapshot.
    document->store().db().exec("CREATE VIEW v_reload_failure AS SELECT 1");
    SQLite::Database reader(media::pathUtf8(path), SQLite::OPEN_READONLY);
    reader.exec("BEGIN");
    (void)reader.execAndGet("SELECT count(*) FROM project").getInt();
    auto failed = document->reopenAtStoredHistory(ui::HistoryStepTarget{ui::HistoryDirection::Undo, restore->txnId}, 600);
    const auto reason = failed.error;
    check(!failed.document && failed.replayBaseChanged && !reason.empty(), "both history reopens failed");
    failed.closeAfterFailure(std::move(document));
    check(failed.error.starts_with(reason) && failed.error.find("-wal") != std::string::npos,
          "recovery reports the checkpoint warning alongside the original reload error");
    reader.exec("ROLLBACK");
}

void capturedPluginState(const std::filesystem::path &dir) {
    bool refuseAtOpen = false;
    const auto loader = [&](const engine::DeviceRequest &request, std::string &)
        -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && (request.ref->uid == "test.silent-state" || request.ref->uid == "test.second-state")) {
            auto device = std::make_unique<SilentStateKnobs>();
            device->refuseSave = refuseAtOpen && request.ref->uid == "test.silent-state";
            return device;
        }
        return {};
    };
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "silent.adi", true, loader, error);
    check(document != nullptr, "SC-09: open a document for a plug-in with silent state changes");
    if (!document)
        return;
    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = "test.silent-state";
    plugin.name = "Silent sampler";
    plugin.subtype = "effect";
    const bool inserted = document->insertPlugin(plugin, 4);
    const auto &devices = document->session().model().devices;
    const auto samplerRow = std::find_if(devices.begin(), devices.end(),
                                        [&](const auto &device) { return device.name == plugin.name; });
    check(inserted && samplerRow != devices.end(), "SC-09: insert the sampler");
    if (!inserted || samplerRow == devices.end())
        return;
    const auto id = samplerRow->id;
    const auto instance = [&](ui::ProjectDocument &doc) {
        return dynamic_cast<SilentStateKnobs *>(doc.session().instanceFor(id));
    };
    auto *sampler = instance(*document);
    check(sampler && sampler->stateEpoch() == 0, "SC-09: fixture gives no state-change signal");
    if (!sampler)
        return;

    auto snapshot = document->takeSnapshot("Baseline", 1'000'000, 0);
    check(snapshot.ok, "SC-09: save the first opaque state with a snapshot");
    sampler->patch = 2;
    const auto before = History(document->store()).head();
    snapshot = document->takeSnapshot("Changed patch", 2'000'000, 0);
    const auto history = History(document->store()).readTimeline();
    const auto head = History(document->store()).head();
    check(snapshot.ok && head != before && !history.snapshots.empty() && history.snapshots.front().opSeq == head,
          "SC-09: a named snapshot follows the new opaque state in history");
    check(document->takeSnapshot("Same patch", 3'000'000, 0).ok && History(document->store()).head() == head,
          "SC-09: capturing unchanged state appends no undo step");

    plugin.uid = "test.second-state";
    plugin.name = "Other sampler";
    const bool insertedSecond = document->insertPlugin(plugin, 4);
    const auto &currentDevices = document->session().model().devices;
    const auto secondRow = std::find_if(currentDevices.begin(), currentDevices.end(),
                                       [&](const auto &device) { return device.name == plugin.name; });
    check(insertedSecond && secondRow != currentDevices.end(), "SC-430: insert an independent second sampler");
    if (!insertedSecond || secondRow == currentDevices.end()) return;
    const auto secondId = secondRow->id;
    const auto secondInstance = [secondId](ui::ProjectDocument &doc) {
        return dynamic_cast<SilentStateKnobs *>(doc.session().instanceFor(secondId));
    };
    sampler = instance(*document);
    auto *second = secondInstance(*document);
    if (!sampler || !second) return;

    const auto markedStale = [id, secondId](Store &store) {
        SQLite::Statement read(store.db(), "SELECT value FROM session_state WHERE key='devices.stale_state'");
        if (!read.executeStep()) return false;
        const auto marks = Payload::parse(read.getColumn(0).getString());
        return marks.contains(std::to_string(id)) && !marks.contains(std::to_string(secondId));
    };
    const auto namesStaleSampler = [](const std::string &warning) {
        return warning.find("Silent sampler") != std::string::npos && warning.find("stale") != std::string::npos &&
               warning.find("Other sampler") == std::string::npos;
    };
    sampler->patch = 3;
    sampler->refuseSave = true;
    check(!document->capturePluginState(id) && document->error().find("Silent sampler") != std::string::npos,
          "SC-430: a structural per-device capture still refuses unreadable state");
    sampler->signalChangedState();
    second->patch = 7;
    check(document->beginExport() && document->exportReady() && document->captureExportState() &&
              namesStaleSampler(document->pluginStateWarning()) && markedStale(document->store()),
          "a stopped export captures healthy state and retains the unreadable plug-in's saved state");
    document->endExport();
    check(document->takeSnapshot("Sampler did not answer", 4'000'000, 0).ok &&
          namesStaleSampler(document->pluginStateWarning()) && markedStale(document->store()),
          "SC-430: a signalled but unreadable plug-in does not hold Take Snapshot");
    const auto copy = dir / "silent-copy.adi";
    check(document->saveCopy(copy) && namesStaleSampler(document->warning()),
          "SC-430: Save a Copy names the device and uses its last saved state");
    refuseAtOpen = true;
    auto reopened = ui::ProjectDocument::open(copy, false, loader, error);
    refuseAtOpen = false;
    check(reopened && instance(*reopened) && instance(*reopened)->patch == 2 &&
          secondInstance(*reopened) && secondInstance(*reopened)->patch == 7 && markedStale(reopened->store()),
          "SC-430: the copy keeps old failed bytes, fresh healthy bytes, and just the failed device's stale mark");
    check(reopened && reopened->capturePluginState() && namesStaleSampler(reopened->pluginStateWarning()),
          "SC-430: a device already unreadable when the project opens does not block capture");
    reopened.reset();

    sampler->signalChangedState();
    const auto staleSave = dir / "silent-stale-save.adi";
    check(document->saveAs(staleSave) && namesStaleSampler(document->warning()) && markedStale(document->store()),
          "SC-430: synchronous Save As switches projects with the stale state marked");
    sampler = instance(*document);
    if (!sampler) return;
    sampler->signalChangedState();
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    const auto asyncSave = dir / "silent-stale-async.adi";
    check(document->startSave(asyncSave, ui::ProjectDocument::SaveKind::as), "SC-430: begin staged Save As");
    // A hang guard, not a speed claim: 30 s, as saveWhileTheWindowIsUsed. The 5 s it had ran out with the
    // save still running on a build PC shared by eight checks (the test was wrong to time it).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    auto progress = document->saveProgress();
    while (progress && progress->phase != Phase::succeeded && progress->phase != Phase::failed &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        document->advanceSave();
        progress = document->saveProgress();
    }
    check(progress && progress->phase == Phase::succeeded && namesStaleSampler(document->warning()) &&
          markedStale(document->store()), "SC-430: staged Save As publishes with the warning saved alongside its result");
    document->clearSave();

    ui::ProjectDocument::ExportJob exportJob;
    const auto zip = dir / "silent-stale.zip";
    if (document->prepareCollectAndExport(zip, exportJob)) {
        const auto exported = ui::ProjectDocument::runCollectAndExport(exportJob);
        check(exported.ok && std::filesystem::is_regular_file(zip) && namesStaleSampler(exported.warning),
              "SC-430: Collect and Export finishes and carries the stale state warning");
    } else {
        check(false, "SC-430: Collect and Export prepares despite unreadable device state");
    }

    sampler = instance(*document);
    if (!sampler) return;
    sampler->refuseSave = false;
    const auto recoveredCopy = dir / "silent-recovered.adi";
    check(document->saveCopy(recoveredCopy) && document->warning().empty() && !markedStale(document->store()),
          "SC-430: successful retry captures the device and clears the stale mark");
    reopened = ui::ProjectDocument::open(recoveredCopy, false, loader, error);
    check(reopened && instance(*reopened) && instance(*reopened)->patch == 3,
          "SC-09: opening Save a Copy restores the patch that made no callback");
    reopened.reset();

    sampler->patch = 4;
    const auto saved = dir / "silent-saved.adi";
    check(document->saveAs(saved), "SC-09: Save As captures silent state before it switches");
    reopened = ui::ProjectDocument::open(saved, false, loader, error);
    check(reopened && instance(*reopened) && instance(*reopened)->patch == 4,
          "SC-09: opening Save As restores the latest patch");
    reopened.reset();
    sampler = instance(*document);
    if (!sampler)
        return;

    sampler->patch = 5;
    using engine::ParamEventKind;
    check(document->parameterGesture(id, "cutoff", ParamEventKind::Begin, .5) &&
              document->parameterGesture(id, "cutoff", ParamEventKind::Value, .8),
          "SC-09: the strip has an unfinished knob drag");
    sampler->nativeDragWithoutEnd(.6);
    check(document->capturePluginState(), "SC-09: close captures both open knob drags and the silent patch");
    document.reset();
    reopened = ui::ProjectDocument::open(saved, false, loader, error);
    const auto *closed = reopened ? instance(*reopened) : nullptr;
    check(closed && closed->patch == 5 && std::abs(closed->getParam("cutoff").normalized - .8) < 1e-12 &&
              std::abs(closed->getParam("gain").normalized - .6) < 1e-12,
          "SC-09: reopening restores the silent patch and each drag's last value");
}

Payload readLatencyReport(Store &store) {
    SQLite::Statement query(store.db(), "SELECT value FROM session_state WHERE key='devices.reported_latency'");
    return query.executeStep() ? Payload::parse(query.getColumn(0).getString()) : Payload(nullptr);
}

void slowProjectOpen(const std::filesystem::path &dir) {
    using Clock = std::chrono::steady_clock;
    constexpr int deviceCount = 20;
    constexpr auto deviceTime = std::chrono::milliseconds(25);
    const auto file = dir / "slow-open.adi";
    {
        StoreError error{};
        auto store = Store::createEmpty(file, error);
        if (!store) throw std::runtime_error(toString(error));
        auto &db = store->db();
        db.exec("INSERT INTO project(id,name) VALUES(1,'Slow project');"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Slow source',0),(9,'master','Main',1);"
                "INSERT INTO mixer_strip(track_id) SELECT id FROM tracks;"
                "INSERT INTO plugin_refs(id,format,uid,name) VALUES"
                "(1,'clap','test.slow-open','Slow Open'),(2,'clap','test.slow-unavailable','Unavailable');"
                "INSERT INTO device_chains(id,track_id) SELECT 1,id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1");
        const std::array bytes{std::byte{0x42}};
        const auto hash = media::blake3Bytes(bytes);
        if (!hash) throw std::runtime_error("hash slow-open state");
        SQLite::Statement blob(db, "INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,1)");
        blob.bind(1, hash.hex);
        blob.bind(2, bytes.data(), 1);
        blob.exec();
        SQLite::Statement device(db, "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(?,1,?,?,'Slow device')");
        SQLite::Statement state(db, "INSERT INTO plugin_state(device_id,stream_role,state_hash) VALUES(?,'state',?)");
        for (int id = 1; id <= deviceCount; ++id) {
            device.bind(1, id);
            device.bind(2, id - 1);
            device.bind(3, id == deviceCount ? 2 : 1);
            device.exec();
            device.reset();
            state.bind(1, id);
            state.bind(2, hash.hex);
            state.exec();
            state.reset();
        }
    }
    struct Trace {
        std::thread::id owner = std::this_thread::get_id();
        bool ownerOnly = true;
        int attempts = 0, created = 0, restored = 0, prepared = 0, destroyed = 0;
        void onOwner() { ownerOnly = ownerOnly && std::this_thread::get_id() == owner; }
    } trace;
    class SlowDevice final : public device::DeviceInstance {
      public:
        explicit SlowDevice(Trace &events) : events_(events) { events_.onOwner(); ++events_.created; }
        ~SlowDevice() override { events_.onOwner(); ++events_.destroyed; }
        const device::DeviceIdentity &identity() const noexcept override { return identity_; }
        bool loaded() const noexcept override { return true; }
        bool loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) override {
            events_.onOwner();
            const bool accepted = role == "state" && bytes == std::vector<std::uint8_t>{0x42};
            if (accepted) ++events_.restored;
            return accepted;
        }
        void prepare(double, std::int32_t) override { events_.onOwner(); ++events_.prepared; }
        void process(const engine::NodeIo &io) noexcept override { device::passThrough(io); }
      private:
        Trace &events_;
        device::DeviceIdentity identity_;
    };
    const auto loader = [&](const engine::DeviceRequest &request, std::string &error)
        -> std::unique_ptr<device::DeviceInstance> {
        trace.onOwner();
        ++trace.attempts;
        std::this_thread::sleep_for(deviceTime);
        if (request.ref && request.ref->uid == "test.slow-open") return std::make_unique<SlowDevice>(trace);
        error = "the fixture plug-in is unavailable";
        return {};
    };
    const auto elapsed = [](Clock::time_point start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    using OpenJob = ui::ProjectDocument::OpenJob;
    using Phase = OpenJob::Phase;
    const auto active = [](const OpenJob &job) {
        return job.phase() != Phase::ready && job.phase() != Phase::failed;
    };
    const auto start = Clock::now();
    auto job = ui::ProjectDocument::startOpen(file, false, loader);
    check(job && job->phase() == Phase::preparing && trace.attempts == 0, "opening starts before any device is loaded");
    if (!job) return;
    double longestTurn = elapsed(start);
    int turns = 0, mostLoadsInATurn = trace.attempts;
    std::size_t lastCompleted = 0;
    bool monotonic = true, sawDevices = false, sawGraph = false;
    while (active(*job) && turns < 4 * deviceCount) {
        sawDevices = sawDevices || job->phase() == Phase::loadingDevices;
        sawGraph = sawGraph || job->phase() == Phase::buildingGraph;
        const auto turn = Clock::now();
        const int attemptsBefore = trace.attempts;
        job->advance();
        longestTurn = std::max(longestTurn, elapsed(turn));
        mostLoadsInATurn = std::max(mostLoadsInATurn, trace.attempts - attemptsBefore);
        ++turns;
        const auto completed = job->completedDevices();
        monotonic = monotonic && completed >= lastCompleted && completed <= job->totalDevices();
        lastCompleted = completed;
    }
    const double wall = elapsed(start);
    std::printf("SC-415 20 slow plug-ins: %.2f ms wall, %.2f ms longest owner turn, %d turns, %d loader calls, %d resolved\n",
                wall, longestTurn, turns, trace.attempts, trace.created);
    check(monotonic && sawDevices && sawGraph && lastCompleted == deviceCount && job->totalDevices() == deviceCount &&
              turns >= deviceCount && job->phase() == Phase::ready,
          "device progress is monotonic and owner turns continue through graph preparation");
    auto document = job->takeDocument();
    check(document != nullptr, job->error().empty() ? "the slow project opens" : job->error().c_str());
    if (!document) return;
    const auto *missing = document->session().entryFor(deviceCount);
    check(trace.attempts == deviceCount && document->session().stats().loaded == deviceCount - 1 &&
              document->session().stats().placeholders == 1 && missing && missing->placeholder,
          "all twenty devices are attempted, including one retained placeholder");
    document.reset();
    check(trace.ownerOnly && trace.created == deviceCount - 1 && trace.restored == trace.created &&
              trace.prepared >= trace.created && trace.destroyed == trace.created,
          "plug-in creation, state restore, DSP preparation and destruction stay with the document owner");
    // The claim is that the owner gets its turn back between two plug-in loads, so it is
    // counted, not timed: no turn makes more than one loader call. This line used to
    // compare the longest turn with a third of the wall time; the longest turn is the
    // project's opening or its graph, not a load, and on a loaded build PC it ran over
    // (474 ms of a 1220 ms wall, every load still in its own turn). The times are
    // printed above.
    check(mostLoadsInATurn <= 1, "opening yields to the owner between slow plug-in loads");

    trace = {};
    auto cancelled = ui::ProjectDocument::startOpen(file, false, loader);
    check(cancelled != nullptr, "create a second candidate to cancel");
    if (!cancelled) return;
    for (int step = 0; active(*cancelled) && trace.attempts < 4 && step < deviceCount; ++step)
        cancelled->advance();
    check(active(*cancelled) && trace.attempts == 4 && !cancelled->takeDocument(),
          "a partial open exposes progress without exposing an installable document");
    cancelled.reset();
    check(trace.ownerOnly && trace.created == 4 && trace.restored == 4 && trace.destroyed == 4,
          "cancelling between steps destroys only the devices created so far on their owner");
    {
        StoreError error{};
        const auto reopened = Store::open(file, error);
        check(reopened != nullptr, "a cancelled open releases its project file lease");
    }

    trace = {};
    auto stale = ui::ProjectDocument::startOpen(file, false, loader);
    check(stale != nullptr, "create a candidate to test a concurrent project change");
    if (!stale) return;
    for (int step = 0; active(*stale) && trace.attempts < 1 && step < deviceCount; ++step)
        stale->advance();
    check(active(*stale) && trace.attempts == 1, "a staged candidate has begun resolving the original stored project");
    {
        SQLite::Database writer(media::pathUtf8(file), SQLite::OPEN_READWRITE);
        writer.exec("UPDATE project SET name='Changed during Open' WHERE id=1");
    }
    for (int step = 0; active(*stale) && step < 4 * deviceCount; ++step)
        stale->advance();
    check(stale->phase() == Phase::failed && !stale->error().empty() && !stale->takeDocument(),
          "a change on another SQLite connection refuses the now-stale candidate");
    stale.reset();
    check(trace.ownerOnly && trace.created > 0 && trace.destroyed == trace.created,
          "a stale candidate releases all of its devices on the owner");
}

void backgroundWorkersOpenReadOnly(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    const auto folder = dir / "worker-readonly";
    fs::create_directories(folder);
    const auto wav = folder / "sample.wav";
    {
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        std::array<float, 256> pcm{};
        pcm.fill(0.25f);
        writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
        writer.close();
    }
    const auto project = folder / "song.adi";
    std::string error;
    auto doc = ui::ProjectDocument::open(project, true, device::withBuiltinDevices(), error);
    check(doc != nullptr, "worker read-only test opens project");
    if (!doc) return;
    doc->prepare(48000, 64);
    const std::int64_t trackId = 4; // default Audio track
#if ADI_WITH_PD
    const bool inserted = doc->insertBuiltin("org.adidaw.builtin.color-cab", trackId, {});
    check(inserted, "worker read-only test inserts Color Cab");
    if (!inserted) return;
    std::int64_t cabId = 0;
    if (const auto feed = doc->parameterFeed().current())
        for (const auto &row : *feed)
            if (row.uid == "org.adidaw.builtin.color-cab") cabId = row.id;
    check(cabId != 0, "worker read-only test finds Color Cab device id");
    if (cabId == 0) return;
#endif

    const auto wavUtf8 = media::pathUtf8(wav);
    ui::ImportChoices choices;
    choices.copyIn = false;
    choices.warp = false;
#if ADI_WITH_PD
    const auto sampleJob = doc->sampleEditJob(cabId, 1, wav, 1);
#endif
    const auto matJob = doc->materialJob(wavUtf8, trackId, 0, choices, 1);
    const auto batchJob = doc->materialBatchJob({{wavUtf8, "sample.wav"}}, trackId, 0, false, choices, {}, 1);
    doc->release();
    doc.reset();

    auto readHeader = [&]() {
        std::array<char, 100> header{};
        std::ifstream in(project, std::ios::binary);
        in.read(header.data(), static_cast<std::streamsize>(header.size()));
        return header;
    };
    const auto before = readHeader();

#if ADI_WITH_PD
    const auto samplePrepared = ui::ProjectDocument::captureSampleEdit(sampleJob);
    check(samplePrepared.ok && readHeader() == before,
          "captureSampleEdit opens the project read-only without mutating the .adi header");
#endif

    ui::AudioImport dropped;
    std::string why;
    const bool importOk = ui::ProjectDocument::captureImport(project, wavUtf8, 1, dropped, why);
    check(importOk && readHeader() == before,
          "captureImport opens the project read-only without mutating the .adi header");

    const auto matPrepared = ui::ProjectDocument::prepareMaterial(matJob);
    check(matPrepared.edit.ok && readHeader() == before,
          "prepareMaterial opens the project read-only without mutating the .adi header");

    const auto batchPrepared = ui::ProjectDocument::prepareMaterialBatch(batchJob);
    check(batchPrepared.edit.ok && readHeader() == before,
          "prepareMaterialBatch opens the project read-only without mutating the .adi header");
}

void manyDeviceTickSpeed(const std::filesystem::path &dir) {
    using Clock = std::chrono::steady_clock;
    constexpr int warmupTicks = 5, timedTicks = 80, frames = 64;
    struct ParameterReads {
        std::size_t counts = 0, descriptors = 0, values = 0, texts = 0;
    };
    class StandIn final : public device::DeviceInstance {
      public:
        StandIn(int parameterCount, ParameterReads &reads)
            : parameters_(static_cast<std::size_t>(parameterCount)), reads_(reads) {
            identity_.format = "vst3";
            identity_.uid = "test.many-parameters";
            identity_.name = "Parameter stand-in";
            for (int index = 0; index < parameterCount; ++index) {
                auto &parameter = parameters_[static_cast<std::size_t>(index)];
                parameter.id = std::to_string(index);
                parameter.name = "Parameter " + parameter.id;
                parameter.defaultValue = device::ParamValue::fromNormalized(0.25);
            }
        }
        const device::DeviceIdentity &identity() const noexcept override { return identity_; }
        bool loaded() const noexcept override { return true; }
        void pumpMainThread() override { ++pumps; }
        void process(const engine::NodeIo &io) noexcept override { ++blocks; device::passThrough(io); }
        std::int32_t paramCount() const noexcept override {
            ++reads_.counts;
            return static_cast<std::int32_t>(parameters_.size());
        }
        const device::ParamDescriptor *paramAt(std::int32_t index) const noexcept override {
            ++reads_.descriptors;
            return index >= 0 && static_cast<std::size_t>(index) < parameters_.size()
                ? &parameters_[static_cast<std::size_t>(index)] : nullptr;
        }
        device::ParamValue getParam(const std::string &) const noexcept override {
            ++reads_.values;
            return device::ParamValue::fromNormalized(0.25);
        }
        std::string paramText(const std::string &, double) const override { ++reads_.texts; return "25%"; }
        int pumps = 0, blocks = 0;

      private:
        std::vector<device::ParamDescriptor> parameters_;
        ParameterReads &reads_;
        device::DeviceIdentity identity_;
    };
    const auto compare = [&](int deviceCount, int parameterCount) {
        const auto makeProject = [&](const char *shape) {
            const auto file = dir / ("stand-ins-" + std::to_string(deviceCount) + "-" + shape + ".adi");
            StoreError error{};
            auto store = Store::createEmpty(file, error);
            if (!store) throw std::runtime_error(toString(error));
            auto &db = store->db();
            db.exec("INSERT INTO project(id,name) VALUES(1,'Plug-in tick benchmark');"
                    "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(100,'master','Main',100);"
                    "INSERT INTO plugin_refs(id,format,uid,name) VALUES"
                    "(1,'vst3','test.many-parameters','Parameter stand-in');");
            for (int track = 1; track <= deviceCount; ++track) {
                const auto id = std::to_string(track);
                db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(" + id + ",'audio','Track'," + id + ");"
                        "INSERT INTO device_chains(id,track_id) VALUES(" + id + "," + id + ");"
                        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(" + id + "," + id + ",0,1,'Stand-in');");
            }
            db.exec("INSERT INTO mixer_strip(track_id) SELECT id FROM tracks");
            return file;
        };
        // Both shapes are open at once and their timed ticks alternate, so load on a busy
        // machine falls on both alike. Timed one after the other, a spell of load during only
        // one shape read as parameter cost (macOS, 19 December: 3.71x at 700 parameters
        // while the 2,000-parameter pair gave 0.99x).
        struct Shape {
            int parameters = 0;
            ParameterReads reads;
            std::vector<StandIn *> instances;
            std::unique_ptr<ui::ProjectDocument> doc;
            std::array<double, timedTicks> times{};
            double median = 0;
        };
        std::array<Shape, 2> shapes;
        shapes[0].parameters = 2;
        shapes[1].parameters = parameterCount;
        const std::array<const char *, 2> shapeNames{"sparse", "dense"};
        std::array<float, frames> left{}, right{};
        std::array<float *, 2> outputs{left.data(), right.data()};
        engine::AudioIo io;
        io.out = outputs.data();
        io.numOut = static_cast<std::int32_t>(outputs.size());
        io.frames = frames;
        for (std::size_t index = 0; index < shapes.size(); ++index) {
            auto &shape = shapes[index];
            std::string error;
            shape.doc = ui::ProjectDocument::open(makeProject(shapeNames[index]), false,
                [&shape](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
                    if (!request.ref || request.ref->uid != "test.many-parameters") return {};
                    auto instance = std::make_unique<StandIn>(shape.parameters, shape.reads);
                    shape.instances.push_back(instance.get());
                    return instance;
                }, error);
            check(shape.doc != nullptr, error.empty() ? "open plug-in tick benchmark project" : error.c_str());
            if (!shape.doc) return;
            check(shape.instances.size() == static_cast<std::size_t>(deviceCount) &&
                      shape.doc->session().stats().loaded == deviceCount,
                  "all shapes use the same live plug-in count and routing");
            shape.doc->prepare(48000, frames);
            shape.doc->process(io);
            check(std::all_of(shape.instances.begin(), shape.instances.end(), [](const StandIn *p) { return p->blocks == 1; }),
                  "the running graph processes every stand-in");
            for (int tick = 0; tick < warmupTicks; ++tick) shape.doc->tick(tick * 20);
            shape.reads = {};
            for (auto *instance : shape.instances) instance->pumps = 0;
        }
        for (int tick = 0; tick < timedTicks; ++tick) {
            // Alternate which shape goes first, so neither always follows the other.
            for (std::size_t turn = 0; turn < shapes.size(); ++turn) {
                auto &shape = shapes[(static_cast<std::size_t>(tick) + turn) % shapes.size()];
                const auto start = Clock::now();
                shape.doc->tick((warmupTicks + tick) * 20);
                shape.times[static_cast<std::size_t>(tick)] =
                    std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            }
        }
        for (auto &shape : shapes) {
            std::sort(shape.times.begin(), shape.times.end());
            shape.median = (shape.times[shape.times.size() / 2 - 1] + shape.times[shape.times.size() / 2]) / 2;
            const bool allPumped = std::all_of(shape.instances.begin(), shape.instances.end(), [&](const StandIn *p) {
                return p->pumps == timedTicks && p->blocks == 1;
            });
            std::printf("SC-417 %d x %d: %.3f ms median idle tick, %zu count / %zu descriptor / %zu value / %zu text reads, %s\n",
                        deviceCount, shape.parameters, shape.median, shape.reads.counts, shape.reads.descriptors,
                        shape.reads.values, shape.reads.texts,
                        allPumped ? "all plug-ins pumped each tick" : "unexpected plug-in pump or process count");
            check(allPumped, "each idle tick pumps every live plug-in once without running the audio callback");
            check(shape.reads.counts == 0 && shape.reads.descriptors == 0 && shape.reads.values == 0 &&
                      shape.reads.texts == 0,
                  "idle ticks without demand do not ask plug-ins for parameters");
            shape.reads = {};
            const auto choices = shape.doc->automationParameters(1);
            check(choices && choices->size() == 1 && choices->front().track == 1 &&
                      choices->front().declarations().size() == static_cast<std::size_t>(shape.parameters) &&
                      choices->front().defaultValues().at("0") == 0.25 && choices->front().parameters().empty(),
                  "the lane chooser gets declarations and defaults from just its track");
            check(shape.reads.counts == 1 && shape.reads.descriptors == static_cast<std::size_t>(shape.parameters) &&
                      shape.reads.values == 0 && shape.reads.texts == 0,
                  "opening the lane chooser reads metadata without polling live values");
        }
        for (auto &shape : shapes) shape.doc->release();
        const double sparse = shapes[0].median, dense = shapes[1].median;
        std::printf("SC-417 %d devices: %.2fx idle tick at %d instead of 2 parameters\n",
                    deviceCount, dense / sparse, parameterCount);
        check(dense < 3 * sparse, "idle tick cost tracks plug-in count, not the size of each parameter table");
    };
    compare(20, 700);
    compare(40, 2000);
}

void reportedDeviceLatency(const std::filesystem::path &dir) {
    const auto loader = [](std::int32_t latency) -> engine::DeviceLoader {
        return [latency](const engine::DeviceRequest &request, std::string &error)
            -> std::unique_ptr<device::DeviceInstance> {
            if (request.ref && request.ref->uid == test::kKnobsUid) return std::make_unique<SurfaceKnobs>(latency);
            error = "fixture has no such device";
            return nullptr;
        };
    };
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "reported-latency.adi", true, loader(0), error);
    check(document != nullptr, "reported latency document opens");
    if (!document) return;
    auto &store = document->store();
    auto &db = store.db();
    db.exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'clap','") +
            test::kKnobsUid + "','Latency controls'),(4,'clap','test.unavailable','Unavailable')");
    std::vector<OpRequest> add(3);
    add[0].opType = "chain.create";
    add[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
    add[1].opType = add[2].opType = "device.insert";
    add[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "Loaded"}, {"latency", 0}};
    add[2].payload = {{"id", 4}, {"chain", 3}, {"ord", 1}, {"ref", 4}, {"name", "Unavailable"}, {"latency", 999}};
    check(document->ops().submit(std::move(add)).ok && document->synchronise(), "latency fixture devices load");
    document->tick(0);
    auto *knobs = dynamic_cast<SurfaceKnobs *>(document->session().instanceFor(3));
    if (!knobs) { check(false, "resolved fixture device"); return; }
    const auto initial = readLatencyReport(store);
    check(initial.is_object() && initial["version"] == 1 && initial["devices"].size() == 1 &&
              initial["devices"][0]["device_id"] == 3 && initial["devices"][0]["latency_samples"] == 0,
          "loaded zero is explicit and an unavailable device has no reported measurement");

    using Event = engine::ParamEventKind;
    const auto beforeHead = History(store).head();
    check(document->parameterGesture(3, "cutoff", Event::Begin, .5) &&
              document->parameterGesture(3, "cutoff", Event::Value, .6), "open a real uncommitted parameter gesture");
    knobs->reportedLatency = 237;
    document->tick(10);
    check(History(store).head() == beforeHead && readLatencyReport(store) == initial,
          "an uncommitted gesture does not rewrite the reported latency");
    check(document->parameterGesture(3, "cutoff", Event::End, .6), "commit the control gesture");
    const auto settledHead = History(store).head();
    document->tick(20);
    const auto settled = readLatencyReport(store);
    const Payload latencyRow{{"device_id", 3}, {"plugin_ref_id", 3}, {"format", "clap"},
                             {"uid", test::kKnobsUid}, {"latency_samples", 237}};
    check(settledHead && settledHead != beforeHead && settled.is_object() && settled["history_head"] == *settledHead &&
              settled["devices"].size() == 1 && settled["devices"][0] == latencyRow && History(store).head() == settledHead &&
              db.execAndGet("SELECT latency_samples FROM devices WHERE id=3").getInt() == 0,
          "settled report is bound to the actual identity and history without an authored edit");
    const auto changes = db.execAndGet("SELECT total_changes()").getInt64();
    document->tick(30);
    check(db.execAndGet("SELECT total_changes()").getInt64() == changes,
          "a repeated settled reading causes no SQL write");

    check(document->deviceAction("device.setLatency", {{"id", 3}, {"latency", 19}}), "explicit authored latency remains editable");
    document->prepare(96000., 256);
    knobs->reportedLatency = 475;
    const auto copy = dir / "reported-latency-copy.adi";
    check(document->saveCopy(copy), "Save a Copy refreshes a settled rate and latency before the next tick");
    StoreError openError{};
    auto saved = Store::open(copy, openError, true);
    check(saved != nullptr, "read the copied project without activating any devices");
    if (!saved) return;
    const auto copied = readLatencyReport(*saved);
    const auto copiedHead = History(*saved).head();
    check(copiedHead && copied.is_object() && copied["sample_rate"] == 96000. && copied["history_head"] == *copiedHead &&
              copied["devices"].size() == 1 && copied["devices"][0]["latency_samples"] == 475 &&
              saved->db().execAndGet("SELECT latency_samples FROM devices WHERE id=3").getInt() == 19,
          "copied file retains exact measured samples, rate and history separately from the authored value");
    saved.reset();
    auto reopened = ui::ProjectDocument::open(copy, false, loader(61), error);
    check(reopened != nullptr, "reopen activates the saved project using the current device");
    if (!reopened) return;
    const auto measuredAgain = readLatencyReport(reopened->store());
    check(measuredAgain.is_object() && measuredAgain["sample_rate"] == reopened->session().spec().sampleRate &&
              measuredAgain["devices"].size() == 1 && measuredAgain["devices"][0]["latency_samples"] == 61 &&
              History(reopened->store()).head() == copiedHead &&
              reopened->store().db().execAndGet("SELECT latency_samples FROM devices WHERE id=3").getInt() == 19,
          "reopen replaces the saved observation with the new reported latency and preserves history");
    check(document->ops().undo().ok && document->synchronise() &&
              db.execAndGet("SELECT latency_samples FROM devices WHERE id=3").getInt() == 0,
          "Undo reverses only the explicit authored latency");
    check(document->deviceAction("device.remove", {{"id", 3}}), "remove the measured device");
    document->tick(40);
    const auto removed = readLatencyReport(store);
    check(removed.is_object() && removed["devices"].is_array() && removed["devices"].empty(),
          "removed and unavailable devices leave no measured row");
}

void selectedOrArmedInstrumentStaysAwake(const std::filesystem::path &dir) {
    struct IdleProbe final : SurfaceKnobs {
        explicit IdleProbe(engine::EventFlow flow) : SurfaceKnobs(0, flow) {}
        // It stands in for the CLAP plug-ins the song names: only hosted plug-ins are woken (ADR-0278 d17).
        const device::DeviceIdentity &identity() const noexcept override { return hosted; }
        std::int64_t tailSamples() const noexcept override { return 0; }
        device::DeviceIdentity hosted{"clap", "idle.instrument", "Idle synth", "ADI", "1.0"};
        void process(const engine::NodeIo &io) noexcept override {
            ++calls;
            device::passThrough(io);
        }
        int calls = 0;
    };
    const auto file = dir / "instrument-awake.adi";
    const auto loader = [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
        if (!request.ref)
            return {};
        return std::make_unique<IdleProbe>(request.ref->subtype == "instrument" ? engine::EventFlow::Consume
                                                                               : engine::EventFlow::Through);
    };
    std::string error;
    auto doc = ui::ProjectDocument::open(file, true, loader, error);
    check(doc != nullptr, "idle instrument: open the document");
    if (!doc)
        return;
    doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                          "(20,'clap','idle.instrument','Idle synth','instrument'),"
                          "(21,'clap','idle.effect','Idle effect','effect')");
    const auto request = [](const char *operation, Payload payload) {
        OpRequest edit;
        edit.opType = operation;
        edit.payload = std::move(payload);
        return edit;
    };
    const bool made = doc->ops().submit(std::vector<OpRequest>{
        request("chain.create", {{"id", 20}, {"track", 2}, {"ord", 0}, {"name", "Devices"}}),
        request("chain.create", {{"id", 21}, {"track", 3}, {"ord", 0}, {"name", "Devices"}}),
        request("device.insert", {{"id", 20}, {"chain", 20}, {"ord", 0}, {"ref", 20}, {"name", "Synth A"}, {"latency", 0}}),
        request("device.insert", {{"id", 21}, {"chain", 21}, {"ord", 0}, {"ref", 20}, {"name", "Synth B"}, {"latency", 0}}),
        request("device.insert", {{"id", 22}, {"chain", 20}, {"ord", 1}, {"ref", 21}, {"name", "Effect"}, {"latency", 0}}),
    }).ok && doc->synchronise();
    check(made, "idle instrument: load two synths and an audio effect");
    if (!made)
        return;

    constexpr int frames = 64;
    doc->prepare(48000, frames);
    auto *first = dynamic_cast<IdleProbe *>(doc->session().instanceFor(20));
    auto *second = dynamic_cast<IdleProbe *>(doc->session().instanceFor(21));
    auto *effect = dynamic_cast<IdleProbe *>(doc->session().instanceFor(22));
    check(first && second && effect, "idle instrument: all three plugin instances are present");
    if (!first || !second || !effect) {
        doc->release();
        return;
    }
    std::array<float, frames> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    const auto block = [&] {
        const std::array was{first->calls, second->calls, effect->calls};
        doc->process(io);
        io.streamTimeSamples += io.frames;
        return std::array{first->calls - was[0], second->calls - was[1], effect->calls - was[2]};
    };
    // A hosted plug-in sleeps only after its output has been quiet for the hold (ADR-0278 d17: 30 seconds).
    const auto settle = [&] {
        for (int i = 0; i < 48000 * 31 / frames; ++i)
            (void)block();
    };
    settle();
    check(block() == std::array{0, 0, 0}, "idle instrument: unselected and unarmed zero-tail devices sleep");
    const auto published = doc->session().graph().stats().published;
    const auto ops = OpJournal(doc->store()).count();
    auto selection = doc->sessionState().selection();
    selection.track = 2;
    check(doc->sessionState().select(selection, error) && block() == std::array{1, 0, 0},
          "idle instrument: selection wakes a silent synth without waking its effect");
    check(doc->session().graph().stats().published == published && OpJournal(doc->store()).count() == ops &&
              !doc->recordStates().at(2).armed,
          "idle instrument: selection does not rebuild, arm or write an Undo step");

    const auto armSecond = [&](bool armed) {
        return doc->ops().submit(request("session.setTrackArm", {{"id", 3}, {"armed", armed}})).ok && doc->synchronise();
    };
    check(armSecond(true) && block() == std::array{1, 1, 0},
          "idle instrument: an explicitly armed synth runs even when a different track is selected");
    selection.track = 0;
    const bool deselected = doc->sessionState().select(selection, error);
    settle();
    check(deselected && block() == std::array{0, 1, 0}, "idle instrument: deselection lets the unarmed synth sleep");
    const bool disarmed = armSecond(false);
    settle();
    check(disarmed && block() == std::array{0, 0, 0},
          "idle instrument: releasing the last protection lets both synths sleep");
    doc->sessionState().restore({{"selection", {{"track", 2}}}});
    check(block() == std::array{1, 0, 0} &&
              doc->store().db().execAndGet("SELECT SUM(always_process) FROM devices").getInt() == 0,
          "idle instrument: an Undo selection restore wakes the synth without changing authored always-process flags");
    doc->release();
    doc.reset();
    doc = ui::ProjectDocument::open(file, false, loader, error);
    check(doc != nullptr, "idle instrument: reopen with the saved track selection");
    if (!doc)
        return;
    doc->prepare(48000, frames);
    first = dynamic_cast<IdleProbe *>(doc->session().instanceFor(20));
    second = dynamic_cast<IdleProbe *>(doc->session().instanceFor(21));
    effect = dynamic_cast<IdleProbe *>(doc->session().instanceFor(22));
    io.streamTimeSamples = 0;
    // The other two are hosted and start awake until their quiet hold passes; only the selected synth is asserted.
    check(first && second && effect && block()[0] == 1,
          "idle instrument: the restored track is awake from the first callback");
    doc->release();
}

void refusedBeginOwnership(const std::filesystem::path &dir) {
    using engine::ParamEventKind;
    for (const bool guarded : {false, true}) for (const bool configuration : {false, true}) {
        std::string error;
        const auto file = dir / (std::string("refused-begin-") + (guarded ? "guarded-" : "common-") +
                                 (configuration ? "configuration.adi" : "automatable.adi"));
        auto document = ui::ProjectDocument::open(file, true, test::knobsLoader(), error);
        check(document != nullptr, "refused Begin: fresh headless document");
        if (!document) continue;
        try {
            document->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'clap','") +
                test::kKnobsUid + "','UI knobs')");
            std::vector<OpRequest> make(2);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "UI knobs"}, {"latency", 0}};
            check(document->ops().submit(std::move(make)).ok && document->synchronise(),
                  "refused Begin: loaded device");
            document->tick(0);
            auto *knobs = dynamic_cast<test::Knobs *>(document->session().instanceFor(3));
            check(knobs && knobs->hasParamSink(), "refused Begin: callback producer attached");
            if (!knobs) continue;
            knobs->configuration(configuration);
            const auto publication = document->parameterFeed().current();
            const auto shown = std::find_if(publication->begin(), publication->end(), [](const auto &p) { return p.id == 3; });
            check(shown != publication->end(), "refused Begin: published exact target");
            if (shown == publication->end()) continue;
            const auto runtime = shown->runtime;
            const auto stamp = shown->instance;
            const auto event = [&](ParamEventKind kind, double v) {
                return guarded ? document->parameterGestureExpected(3, "cutoff", kind, v, runtime, stamp)
                               : document->parameterGesture(3, "cutoff", kind, v);
            };
            const auto count = [&] { return document->store().db().execAndGet("SELECT count(*) FROM ops").getInt64(); };
            const auto before = count();
            const auto undoBefore = document->ops().nextUndo()->txnId;
            // A completed SDK-window edit is queued without a timer tick. Begin must
            // drain it and discover the SQL refusal only after accepting the new owner.
            knobs->windowGesture(1, .6);
            document->store().db().exec("CREATE TEMP TRIGGER refuse_older BEFORE INSERT ON main.ops "
                "WHEN NEW.op_type='device.setParam' BEGIN SELECT RAISE(ABORT,'older gesture rejected'); END");
            check(!event(ParamEventKind::Begin, .5) &&
                      document->error().find("older gesture rejected") != std::string::npos &&
                      count() == before && document->ops().nextUndo()->txnId == undoBefore,
                  "refused Begin: reports older store failure without a journal/head change");
            const auto pending = document->pendingParameterGestures();
            const auto old = std::find_if(pending.begin(), pending.end(), [](const auto &p) {
                return p.parameterId == "gain";
            });
            check(old != pending.end() && old->owner && old->submission == CapturedSubmissionPhase::Refused,
                  "refused Begin: older refused transaction remains owned and inspectable");
            const auto oldOwner = old != pending.end() ? old->owner : nullptr;
            document->store().db().exec("DROP TRIGGER refuse_older");
            document->tick(1);
            document->tick(2);
            const auto settled = document->pendingParameterGestures();
            check(std::none_of(settled.begin(), settled.end(), [](const auto &p) {
                      return p.parameterId == "cutoff";
                  }) && std::any_of(settled.begin(), settled.end(), [&](const auto &p) {
                      return oldOwner && p.owner && oldOwner->sameOwner(*p.owner) &&
                             p.submission == CapturedSubmissionPhase::Refused;
                  }) && count() == before,
                  "refused Begin: new unclaimed owner retires; older refusal is never retried or cancelled");
            check(event(ParamEventKind::Begin, .5) && event(ParamEventKind::Value, .75) &&
                      event(ParamEventKind::End, .75) &&
                      std::abs(knobs->getParam("cutoff").normalized - .75) < 1e-12,
                  "refused Begin: first fresh same-parameter gesture accepts and releases its explicit bracket");
            // Completed packets remain FIFO behind the deliberately unretried older
            // refusal. Accepting the new edit must neither retry nor erase that packet.
            const auto completed = document->pendingParameterGestures();
            check(count() == before && std::any_of(completed.begin(), completed.end(), [&](const auto &p) {
                      return oldOwner && p.owner && oldOwner->sameOwner(*p.owner) &&
                             p.submission == CapturedSubmissionPhase::Refused;
                  }), "refused Begin: a completed newer edit does not silently retry an older refused transaction");
        } catch (const std::exception &e) { check(false, e.what()); }
    }
}

void playbackProblemProjection() {
    const std::vector<std::string> messages{
        "clips#9: missing media",
        "devices#12 (Synth (Stereo)): kept as a placeholder",
        "routing#4: a key source is unavailable",
        "clips#2: the requested pitch shift needs Warp",
        "devices#3: key input is unavailable",
        "clips#9: cannot open the media",
        "devices#12 (Synth (Stereo)): state could not be read",
        "clips#-3: missing media",
        "devices#9223372036854775807 (): missing",
        "automation: clips#15: unsupported",
        " clips#7: this is not a leading clip tag",
        "clips#7 (not a clip tag): unsupported",
        "clips#07: padded IDs are not engine tags",
        "clips#7a: malformed ID",
        "clips#9223372036854775808: out of range",
        "devices#+11: malformed ID",
        "devices#-0: malformed ID",
        "devices#11 (open name: missing delimiter",
        "devices#11 (end name) : malformed delimiter",
        "devices#11",
    };
    const auto projected = ui::projectPlaybackProblems(messages);
    check(projected.reasons == messages, "SC-151: every complete reason stays in engine order");
    check(projected.clipIds == std::vector<std::int64_t>{-3, 2, 9} &&
              projected.deviceIds == std::vector<std::int64_t>{3, 12, INT64_MAX},
          "SC-151: only exact clip and device tags mark IDs, once each in sorted order");
    const auto empty = ui::projectPlaybackProblems({});
    check(empty.reasons.empty() && empty.clipIds.empty() && empty.deviceIds.empty(),
          "SC-151: clearing engine warnings clears all lists and markers");
}

// SC-674: each check reads the file as another process would, before the call returns.
void interruptedStartup(const std::filesystem::path &dir) {
    const auto file = dir / "loading-project.json";
    ui::LoadingGuard guard(file);
    check(guard.beginStartup().empty(), "SC-674: no notice on the first launch");
    std::vector<std::string> trace;
    guard.log = [&](const std::string &line) { trace.push_back(line); };
    const auto interrupted = [&](const char *step, const char *detail, const char *action) {
        const auto saved = ui::LoadingGuard::read(file);
        return saved && saved->project.empty() && saved->step == step && saved->detail == detail &&
               saved->notice().find(detail) != std::string::npos && saved->notice().find(action) != std::string::npos;
    };
    check(interrupted("settings", "", "Settings"), "SC-674: recover an interrupted settings read");
    guard.step("audio", "ASIO / Studio USB");
    check(interrupted("audio", "ASIO / Studio USB", "Settings > Audio"), "SC-674: recover the driver and output");
    guard.step("scan");
    guard.step("midi", {}, true);
    guard.progress("Stage Keys");
    check(interrupted("midi", "Stage Keys", "Tempo & MIDI"), "SC-674: recover the MIDI port");
    guard.step("scan", {}, true);
    guard.progress("VST3 Echo");
    check(interrupted("scan", "VST3 Echo", "Alt"), "SC-674: recover the file being scanned");
    guard.step("song", "Blue.adi");
    guard.arm(dir / "Blue.adi");
    check(interrupted("song", "Blue.adi", "backup"), "SC-674: recover the song without holding off its plug-ins");
    guard.loading("clap", "echo", "Echo");
    const auto plugin = ui::LoadingGuard::read(file);
    check(plugin && plugin->step == "plugin" && plugin->uid == "echo" &&
              plugin->notice().find("Echo") != std::string::npos && plugin->notice().find("Blue.adi") != std::string::npos,
          "SC-674: the plug-in load identifies its step as well as its song");
    ui::LoadingGuard next(file);
    check(plugin && next.beginStartup() == plugin->notice(), "SC-674: the next launch names the interruption");
    next.step("song", "Other.adi");
    next.arm(dir / "Other.adi");
    next.disarm();
    next.started();
    const auto pending = ui::LoadingGuard::read(file);
    check(pending && pending->notice().empty() && ui::LoadingGuard::names(*pending, dir / "Blue.adi"),
          "SC-674: opening a different song keeps SC-320 recovery without repeating the startup notice");
    guard.ended();
    guard.disarm();
    check(interrupted("song", "Blue.adi", "backup"), "SC-674: between plug-in calls the song is still opening");
    {
        audio::CallbackScope callback;
        check(!ui::LoadingGuard::read(file), "SC-674: the audio callback cannot read the marker");
        guard.progress("not on the audio thread");
    }
    check(interrupted("song", "Blue.adi", "backup"), "SC-674: the callback cannot replace the marker");
    guard.started();
    check(!std::filesystem::exists(file) && guard.beginStartup().empty(),
          "SC-674: a completed launch leaves no warning even if the app later stops");
    guard.started(true);
    check(!std::filesystem::exists(file), "SC-674: a clean cancellation leaves no interrupted launch");
    check(trace == std::vector<std::string>{"End settings", "Begin audio ASIO / Studio USB", "End audio",
              "Begin scan", "Begin midi", "midi Stage Keys", "End midi", "scan VST3 Echo", "End scan",
              "Begin song Blue.adi", "Begin plugin Echo", "End plugin Echo", "End song", "Started"},
          "SC-674: the trace brackets each startup step once, including the overlapping scan and MIDI ports");
}

// SC-320 (ADR-0258 d16): a plug-in that brought ADI down as the project loaded leaves the marker naming it;
// the next open holds the plug-ins off, and the user then loads all but that one, or all.
void heldOffAfterACrash(const std::filesystem::path &dir) {
    const auto file = dir / "held-off.adi";
    const auto markerFile = dir / "held-off-marker.json";
    std::vector<std::string> markedWhileLoading;
    engine::DeviceLoader inner = [&](const engine::DeviceRequest &request, std::string &error)
        -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && (request.ref->uid == "test.calm" || request.ref->uid == "test.crashy")) {
            const auto marker = ui::LoadingGuard::read(markerFile);
            markedWhileLoading.push_back(marker ? marker->uid : std::string("<none>"));
            return std::make_unique<test::Knobs>("cutoff", "clap");
        }
        error = "not a test plug-in";
        return nullptr;
    };
    auto guard = std::make_shared<ui::LoadingGuard>(markerFile);
    std::string error;
    {
        auto document = ui::ProjectDocument::open(file, true, inner, error);
        check(document != nullptr, "held off: a fresh project");
        if (!document) return;
        try {
            document->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES"
                                        "(3,'clap','test.calm','Calm'),(4,'clap','test.crashy','Crashy')");
            std::vector<OpRequest> make(3);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "Calm"}, {"latency", 0}};
            make[2].opType = "device.insert";
            make[2].payload = {{"id", 4}, {"chain", 3}, {"ord", 1}, {"ref", 4}, {"name", "Crashy"}, {"latency", 0}};
            check(document->ops().submit(std::move(make)).ok && document->synchronise(), "held off: two plug-ins");
        } catch (const std::exception &e) {
            check(false, e.what());
            return;
        }
    }
    // An ordinary open, guarded: while each plug-in loads, the marker names it; the end removes it.
    markedWhileLoading.clear();
    {
        auto plain = std::make_shared<ui::PluginHoldOff>();
        guard->arm(file);
        auto document = ui::ProjectDocument::open(file, false, ui::holdingOff(inner, plain, guard), error);
        guard->disarm();
        check(document && document->session().stats().loaded == 2, "held off: an ordinary open loads both");
        check(markedWhileLoading == std::vector<std::string>{"test.calm", "test.crashy"},
              "held off: while each plug-in loads, the marker names it");
        check(!std::filesystem::exists(markerFile), "held off: a clean open leaves no marker");
    }
    // The crash: Crashy's load began and never ended.
    guard->arm(file);
    guard->loading("clap", "test.crashy", "Crashy");
    auto lingering = std::make_shared<ui::LoadingGuard>(markerFile); // the next run's guard
    const auto marker = ui::LoadingGuard::read(markerFile);
    check(marker && ui::LoadingGuard::names(*marker, file) && marker->uid == "test.crashy" && marker->name == "Crashy",
          "held off: the marker left behind names the project and the plug-in that was loading");
    check(marker && !ui::LoadingGuard::names(*marker, dir / "another.adi"), "held off: and no other project");
    // The next open holds them all off; each is a placeholder that says why.
    auto holdOff = std::make_shared<ui::PluginHoldOff>();
    holdOff->scope = ui::PluginHoldOff::Scope::All;
    lingering->arm(file);
    markedWhileLoading.clear();
    auto document = ui::ProjectDocument::open(file, false, ui::holdingOff(inner, holdOff, lingering), error);
    lingering->disarm();
    check(document != nullptr, "held off: the project opens");
    if (!document) return;
    auto &session = document->session();
    check(markedWhileLoading.empty(), "held off: no plug-in was asked to load");
    const auto *calm = session.entryFor(3), *crashy = session.entryFor(4);
    check(calm && calm->placeholder && crashy && crashy->placeholder &&
              calm->error.find("held off") != std::string::npos,
          "held off: both stand as placeholders, their reason said");
    const auto playback = ui::projectPlaybackProblems(session.problems());
    check(std::binary_search(playback.deviceIds.begin(), playback.deviceIds.end(), 3) &&
              std::binary_search(playback.deviceIds.begin(), playback.deviceIds.end(), 4) &&
              playback.reasons == session.problems(),
          "SC-151: actual engine placeholder reasons are listed and mark both devices");
    const auto loadIssueFor = [&document](std::int64_t id) {
        const auto publication = document->parameterFeed().current();
        const auto panel = std::find_if(publication->begin(), publication->end(),
                                        [id](const auto &device) { return device.id == id; });
        return panel == publication->end() ? std::string{} : panel->loadIssue;
    };
    check(loadIssueFor(3).find("this project's plug-ins") != std::string::npos &&
              loadIssueFor(4).find("this project's plug-ins") != std::string::npos,
          "SC-89: both device panels carry the project-wide hold-off reason");
    check(document->wakeMissingPlugins() == 0, "held off: a scan's wake leaves them held off");
    // "Load All but Crashy".
    holdOff->scope = ui::PluginHoldOff::Scope::One;
    holdOff->format = "clap";
    holdOff->uid = "test.crashy";
    check(document->wakeMissingPlugins() == 1, "held off: Load All but Crashy loads one");
    calm = session.entryFor(3);
    crashy = session.entryFor(4);
    check(calm && !calm->placeholder && session.instanceFor(3) && session.instanceFor(3)->loaded(),
          "held off: Calm is loaded");
    check(crashy && crashy->placeholder, "held off: Crashy stays held off");
    document->tick(0);
    check(loadIssueFor(3).empty() && loadIssueFor(4).find("this plug-in") != std::string::npos,
          "SC-89: loading clears the first warning and the second retains the current hold-off reason");
    // "Load All" (or the next ordinary open).
    holdOff->scope = ui::PluginHoldOff::Scope::None;
    check(document->wakeMissingPlugins() == 1 && session.entryFor(4) && !session.entryFor(4)->placeholder,
          "held off: Load All loads Crashy too");
}

// SC-325: the expression route remembered for a plug-in is the one its next instance starts with, on the
// device row, so the project plays it the same anywhere.
void rememberedRouteStartsANewInstance(const std::filesystem::path &dir) {
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "remembered-route.adi", true, test::knobsLoader("cutoff", "clap"), error);
    check(document != nullptr, "route: a fresh project");
    if (!document) return;
    std::vector<std::pair<std::string, std::string>> asked;
    document->pluginRouteDefault = [&](const std::string &format, const std::string &uid)
        -> std::optional<engine::RouteChoice> {
        asked.emplace_back(format, uid);
        return engine::RouteChoice::MpeMidi;
    };
    rows::PluginRef ref;
    ref.format = "clap";
    ref.uid = test::kKnobsUid;
    ref.name = "UI knobs";
    ref.subtype = "effect";
    const bool loaded = document->loadPlugin(ref, 2);
    check(loaded, ("route: the plug-in loads: " + document->error()).c_str());
    check(asked.size() == 1 && asked[0].first == "clap" && asked[0].second == test::kKnobsUid,
          "route: the remembered route is asked for that plug-in");
    try {
        SQLite::Statement row(document->store().db(),
                              "SELECT r.route FROM device_expression_routes r JOIN devices d ON d.id=r.device_id "
                              "JOIN plugin_refs p ON p.id=d.plugin_ref_id WHERE p.uid=?");
        row.bind(1, test::kKnobsUid);
        check(row.executeStep() && row.getColumn(0).getString() == "mpe_midi",
              "route: the new instance's device row holds it");
    } catch (const std::exception &e) {
        check(false, e.what());
    }
    check(document->ops().undo().ok && document->store().db().execAndGet(
                                            "SELECT count(*) FROM device_expression_routes").getInt() == 0,
          "route: one undo step takes the device and its route away together");
}

void pluginTouchPublication(const std::filesystem::path &file) {
    std::string error;
    auto document = ui::ProjectDocument::open(file, true, test::knobsLoader("0000001f", "clap"), error);
    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = test::kKnobsUid;
    plugin.name = "UI knobs";
    plugin.subtype = "effect";
    if (!document || !document->insertPlugin(plugin, 2) || !document->insertPlugin(plugin, 2)) {
        check(false, "SC-317: two hosted plug-ins to observe in the document feed");
        return;
    }
    const auto fixtureDevices = [](const ui::ParameterPublication &publication) {
        std::vector<const ui::DevicePanelData *> devices;
        for (const auto &device : publication)
            if (device.track == 2 && device.uid == test::kKnobsUid)
                devices.push_back(&device);
        return devices;
    };
    const auto untapped = document->parameterFeed().current();
    const auto initial = fixtureDevices(*untapped);
    if (initial.size() != 2) {
        check(false, "SC-317: two identities are published without parameter demand");
        return;
    }
    const auto id = initial.front()->id;
    auto *knobs = dynamic_cast<test::Knobs *>(document->session().instanceFor(id));
    if (!knobs) {
        check(false, "SC-317: the editor's fixture callback producer exists");
        return;
    }
    check(!initial.front()->pluginTouch && initial.front()->declarations().empty(),
          "SC-317: there is no initial touch on the identity-only publication");
    knobs->windowGesture(0, .625);
    document->tick(0);
    const auto touched = document->parameterFeed().current();
    const auto targetsAfterTouch = fixtureDevices(*touched);
    const auto touch = targetsAfterTouch.front()->pluginTouch;
    check(touch && touch->parameter == "0000001f" && touch->sequence != 0 &&
              targetsAfterTouch.front()->declarations().empty() && !targetsAfterTouch.back()->pluginTouch &&
              targetsAfterTouch.front()->runtime.sameInstance(initial.front()->runtime),
          "SC-317: the editor touch has the exact stable parameter ID and instance without panel demand");
    knobs->windowGesture(0, .75);
    document->tick(1);
    const auto repeated = document->parameterFeed().current();
    const auto again = fixtureDevices(*repeated).front()->pluginTouch;
    check(touch && again && again->parameter == touch->parameter && again->sequence > touch->sequence,
          "SC-317: another gesture on the same parameter publishes a new touch sequence");
    document->tick(2);
    check(document->parameterFeed().current() == repeated,
          "SC-317: an idle tick reuses the shared touch publication");
    const auto offersTouchedParameter = [&](const ui::ParameterPublication *available) {
        const auto targets = ui::automationChoices(*document->view().current(), 2, available);
        const auto first = std::find_if(targets.begin(), targets.end(), [&](const auto &target) {
            return target.ownerKind == "device" && target.ownerId == id;
        });
        return first != targets.end() && first->lastTouched && first->paramRef == "31" &&
               std::count_if(targets.begin(), targets.end(), [](const auto &target) { return target.lastTouched; }) == 1;
    };
    const auto catalogue = document->automationParameters(2);
    check(offersTouchedParameter(catalogue.get()) && document->parameterFeed().current() == repeated,
          "SC-317: the explicit Automation catalogue offers the touched parameter without adding panel demand");
    document->setParameterDemand(document.get(), {id, initial.back()->id});
    const auto available = document->parameterFeed().current();
    check(offersTouchedParameter(available.get()),
          "SC-317: Automation offers the touched parameter first for its exact device");

    knobs->windowGesture(1, .625);
    knobs->windowGesture(0, .875);
    document->pollParameterEdits();
    const auto burst = document->parameterFeed().current();
    const auto *burstDevice = fixtureDevices(*burst).front();
    const auto history = burstDevice->recentPluginTouches;
    check(history && history->size() >= 2 && burstDevice->pluginTouch &&
              (*history)[history->size() - 2].parameter == "gain" &&
              history->back() == *burstDevice->pluginTouch && history->back().parameter == "0000001f" &&
              (*history)[history->size() - 2].sequence < history->back().sequence,
          "SC-317: polling the Configure baseline publishes both editor touches in order");
    document->tick(3);
    check(fixtureDevices(*document->parameterFeed().current()).front()->recentPluginTouches == history,
          "SC-317: unchanged history stays shared across publications");
}

void moveOrdinaryDevice(const std::filesystem::path &file) {
    std::string error;
    auto document = ui::ProjectDocument::open(file, true, test::knobsLoader(), error);
    check(document != nullptr, "SC-83: a project to move devices in");
    if (!document)
        return;
    constexpr std::int64_t sourceTrack = 2, targetTrack = 4;
    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = test::kKnobsUid;
    plugin.name = "UI knobs";
    plugin.subtype = "effect";
    const bool inserted = document->insertPlugin(plugin, sourceTrack) && document->insertPlugin(plugin, sourceTrack);
    check(inserted, "SC-83: two ordinary plug-ins in the source chain");
    if (!inserted)
        return;
    const auto chain = [&](std::int64_t track) {
        std::vector<ui::DevicePanelData> devices;
        const auto publication = document->parameterFeed().current();
        for (const auto &device : *publication)
            if (device.track == track)
                devices.push_back(device);
        return devices;
    };
    const auto original = chain(sourceTrack);
    const bool initial = original.size() == 2 && chain(targetTrack).empty();
    check(initial, "SC-83: the published source chain and a destination without a chain");
    if (!initial)
        return;
    const auto first = original.front().id;
    const auto moving = original.back();
    auto *const runtime = document->session().instanceFor(moving.id);
    check(runtime != nullptr && document->deviceAction("device.setParam", {{"dev", moving.id}, {"param", "cutoff"}, {"norm", .75}}),
          "SC-83: the moving device has a live instance and saved parameter");
    auto &db = document->store().db();
    const auto order = [&](std::int64_t track) {
        std::vector<std::int64_t> ids;
        for (const auto &device : chain(track))
            ids.push_back(device.id);
        return ids;
    };
    check(document->moveDevice(moving, sourceTrack, first) &&
              order(sourceTrack) == std::vector<std::int64_t>{moving.id, first},
          "SC-83: the document moves the second ordinary device before the first");
    const auto reorderedHead = OpJournal(document->store()).headSeq();
    check(document->moveDevice(moving, sourceTrack, first) && document->moveDevice(moving, sourceTrack, moving.id) &&
              OpJournal(document->store()).headSeq() == reorderedHead,
          "SC-83: dropping on itself or in the same place leaves history alone");
    const auto countTargetChains = [&] {
        SQLite::Statement count(db, "SELECT count(*) FROM device_chains WHERE track_id=?");
        count.bind(1, targetTrack);
        (void)count.executeStep();
        return count.getColumn(0).getInt();
    };
    check(countTargetChains() == 0 && document->moveDevice(moving, targetTrack, {}) && countTargetChains() == 1 &&
              order(sourceTrack) == std::vector<std::int64_t>{first} && order(targetTrack) == std::vector<std::int64_t>{moving.id},
          "SC-83: a drop on an empty track creates a chain and moves the same row to it");
    SQLite::Statement state(db, "SELECT normalized_value FROM plugin_params WHERE device_id=? AND param_id='cutoff'");
    state.bind(1, moving.id);
    check(state.executeStep() && state.getColumn(0).getDouble() == .75 &&
              document->session().instanceFor(moving.id) == runtime,
          "SC-83: the moved plug-in retains its parameter and runtime");
    state.reset();
    const auto crossTrackHead = OpJournal(document->store()).headSeq();
    check(!document->moveDevice(moving, sourceTrack, first) && OpJournal(document->store()).headSeq() == crossTrackHead,
          "SC-83: the old drag cannot move the device again from its previous track");
    check(document->ops().nextUndo()->label == "Move Device" && document->ops().undo().ok && document->synchronise(),
          "SC-83: the cross-track move is one Undo step");
    document->tick(0);
    check(countTargetChains() == 0 && order(sourceTrack) == std::vector<std::int64_t>{moving.id, first} &&
              order(targetTrack).empty() && OpJournal(document->store()).headSeq() == reorderedHead,
          "SC-83: Undo restores the source order and removes the added chain");
}
void deviceRangeEdits(const std::filesystem::path &file) {
    constexpr std::int64_t source = 2, destination = 4;
    std::string error;
    auto document = ui::ProjectDocument::open(file, true, test::knobsLoader(), error);
    if (!document) {
        check(false, "SC-288: a project for device range edits");
        return;
    }
    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = test::kKnobsUid;
    plugin.name = "UI knobs";
    plugin.subtype = "effect";
    if (!document->insertPlugin(plugin, source) || !document->insertPlugin(plugin, source) ||
        !document->insertPlugin(plugin, source) || !document->insertPlugin(plugin, destination)) {
        check(false, "SC-288: three devices in one chain and an anchor in another");
        return;
    }
    const auto panels = [&](std::int64_t track) {
        const auto current = document->parameterFeed().current();
        std::vector<ui::DevicePanelData> devices;
        std::copy_if(current->begin(), current->end(), std::back_inserter(devices),
                     [track](const auto &device) { return device.track == track; });
        return devices;
    };
    const auto order = [&](std::int64_t track) {
        std::vector<std::int64_t> ids;
        for (const auto &device : panels(track)) ids.push_back(device.id);
        return ids;
    };
    const auto undo = [&] {
        const bool done = document->ops().undo().ok;
        document->tick(0);
        return done;
    };
    const auto original = panels(source);
    const auto other = panels(destination);
    if (original.size() != 3 || other.size() != 1) {
        check(false, "SC-288: both chains are published");
        return;
    }
    const auto sourceOrder = order(source), destinationOrder = order(destination);
    const auto head = OpJournal(document->store()).headSeq();
    std::array selected{original[1], original[0]};
    std::vector<DeviceCopy> clipboard;
    check(document->copyDevices(selected, clipboard) && clipboard.size() == 2 &&
              clipboard.front().insert.at("id").get<std::int64_t>() == sourceOrder.front() &&
              OpJournal(document->store()).headSeq() == head,
          "SC-288: Copy stages the range in chain order without writing history");
    std::array invalid{original[0], other[0]};
    check(!document->copyDevices(invalid, clipboard, true) && clipboard.size() == 2 &&
              OpJournal(document->store()).headSeq() == head && order(source) == sourceOrder,
          "SC-288: an invalid Cut keeps all devices and the previous clipboard");
    check(document->pasteDevices(clipboard, destination, other[0].id) && order(destination).size() == 3 &&
              order(destination).back() == other[0].id && order(source) == sourceOrder &&
              undo() && order(destination) == destinationOrder,
          "SC-288: one Paste and one Undo cover both new devices");
    check(document->moveDevices(selected, destination, other[0].id) &&
              order(destination) == std::vector<std::int64_t>{sourceOrder[0], sourceOrder[1], other[0].id} &&
              order(source) == std::vector<std::int64_t>{sourceOrder[2]} &&
              !document->removeDevices(selected) && undo() && order(source) == sourceOrder,
          "SC-288: Move retains IDs and order, rejects the previous source, and undoes once");
    check(document->copyDevices(selected, clipboard, true) && order(source) == std::vector<std::int64_t>{sourceOrder[2]} &&
              clipboard.size() == 2 && undo() && order(source) == sourceOrder,
          "SC-288: one Cut removes the range and one Undo restores it");
    const auto refreshed = panels(source);
    check(refreshed.size() >= 2 && document->removeDevices(std::span<const ui::DevicePanelData>(refreshed).first(2)) &&
              order(source) == std::vector<std::int64_t>{sourceOrder[2]} && undo() && order(source) == sourceOrder,
          "SC-288: one Delete removes the range and one Undo restores it");
}
void extractRackChain(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "chain-drop.adi", true, {}, error);
    check(doc != nullptr, "SC-304: open a track for extracting chains");
    if (!doc) return;
    auto &store = doc->store();
    test::installChainMix(store);
    auto &db = store.db();
    db.exec("INSERT INTO device_chains(id,track_id) VALUES(70,2);"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(71,70,'Layers',1,'instrument');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name,muted,key_zone) VALUES"
            "(72,71,0,'Keys',1,X'007F007F'),(73,71,1,'Bass',0,NULL);"
            "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind) VALUES"
            "(74,72,3,'Voice',1,'instrument'),(75,72,8,'Echo',1,'audio_effect'),(76,73,0,'Low',1,'instrument');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(77,74,0,'Bright'),(78,75,0,'Wet');"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(79,78,'Room',1,'audio_effect');"
            "INSERT INTO rack_chain_mix(chain_id,volume_db,pan) VALUES(72,-7.5,0.25),(77,-12,0);");
    doc->view().refresh(store);
    check(doc->synchronise(), "SC-304: realise the nested rack");
    const auto before = digestProject(store).text;
    const auto head = History(store).head();
    check(!doc->extractRackChain(3, 71, 72, true) && !doc->extractRackChain(2, 74, 72, true) &&
              !doc->extractRackChain(2, 71, 70, false) && digestProject(store).text == before && History(store).head() == head,
          "SC-304: stale track, rack or chain refuses without creating a destination");
    const auto track = doc->extractRackChain(2, 71, 72, true);
    check(track > 0, "SC-304: drag an instrument chain to its own track");
    if (track <= 0) return;
    const auto landed = [&] {
        SQLite::Statement moved(db, "SELECT t.name,t.kind,t.muted,m.volume_db,m.pan,d.id FROM tracks t "
                                    "JOIN mixer_strip m ON m.track_id=t.id JOIN device_chains c ON c.track_id=t.id "
                                    "JOIN devices d ON d.chain_id=c.id WHERE t.id=? ORDER BY d.ord,d.id");
        moved.bind(1, track);
        return moved.executeStep() && moved.getColumn(0).getString() == "Keys" &&
               moved.getColumn(1).getString() == "midi" && moved.getColumn(2).getInt() == 1 &&
               moved.getColumn(3).getDouble() == -7.5 && moved.getColumn(4).getDouble() == .25 &&
               moved.getColumn(5).getInt() == 74 && moved.executeStep() && moved.getColumn(5).getInt() == 75 &&
               !moved.executeStep() && db.execAndGet("SELECT count(*) FROM device_chains WHERE id=72").getInt() == 0 &&
               db.execAndGet("SELECT chain_id FROM devices WHERE id=76").getInt() == 73 &&
               db.execAndGet("SELECT volume_db FROM rack_chain_mix WHERE chain_id=77").getDouble() == -12.;
    };
    check(landed(), "SC-304: the branch takes its name, mixer and ordered devices, leaving its sibling in place");
    check(doc->ops().undo().ok && doc->synchronise() && History(store).head() == head &&
              digestProject(store).text == before && db.execAndGet("SELECT volume_db FROM rack_chain_mix WHERE chain_id=72").getDouble() == -7.5,
          "SC-304: one Undo restores the branch, zones and mixer at their old identities");
    check(doc->ops().redo().ok && doc->synchronise() && landed(), "SC-304: one Redo repeats the extraction");
    check(doc->ops().undo().ok && doc->synchronise(), "SC-304: return to the original rack");
    const auto audio = doc->extractRackChain(2, 75, 78, false);
    SQLite::Statement effects(db, "SELECT t.kind,t.name FROM tracks t JOIN device_chains c ON c.track_id=t.id "
                                  "JOIN devices d ON d.chain_id=c.id WHERE t.id=? AND d.id=79");
    effects.bind(1, audio);
    check(audio > 0 && effects.executeStep() && effects.getColumn(0).getString() == "audio" &&
              effects.getColumn(1).getString() == "Wet", "SC-304: a nested effect dragged from the list makes an audio track");
}

void extractDrumChain(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "drum-drop.adi", true, {}, error);
    check(doc != nullptr, "SC-304: open a drum project");
    if (!doc) return;
    auto &store = doc->store();
    auto &db = store.db();
    if (!test::installDrumChains(store)) {
        check(false, "SC-304: install drum chain storage");
        return;
    }
    db.exec("INSERT INTO device_chains(id,track_id) VALUES(70,2);"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(71,70,'Kit',1,'drum');"
            "INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES"
            "(72,71,0,'Kick'),(73,71,1,'Snare'),(74,71,2,'Room');"
            "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note,is_return) VALUES"
            "(72,36,60,0),(73,38,60,0),(74,NULL,NULL,1);"
            "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES"
            "(75,72,'Voice',1,'instrument'),(76,73,'Body',1,'instrument'),(77,74,'Space',1,'audio_effect');"
            "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Launch');");
    doc->view().refresh(store);
    std::vector<OpRequest> setup;
    for (int clip : {101, 102}) {
        OpRequest create;
        create.opType = "clip.create";
        create.payload = {{"id", clip}, {"track", 2}, {"kind", "midi"},
                          {"pos", clip == 101 ? 480 : 0}, {"length", textproj::kWhole}};
        setup.push_back(std::move(create));
        for (int key : {36, 38}) {
            OpRequest insert;
            insert.opType = "note.insert";
            insert.payload = {{"clip", clip}, {"note", key}, {"start", key * 2}, {"dur", 240},
                              {"key", key}, {"vel", 100}};
            setup.push_back(std::move(insert));
        }
    }
    const bool seeded = doc->ops().submit(std::move(setup)).ok;
    check(seeded, "SC-304: create two drums in each performance");
    if (!seeded) return;
    std::ifstream variations(std::filesystem::path(__FILE__).parent_path().parent_path() /
                             "docs/format/pending/note-variations-1.45.sql");
    db.exec(std::string{std::istreambuf_iterator<char>(variations), std::istreambuf_iterator<char>()});
    db.exec("INSERT INTO note_variations VALUES(1,101,36,10,7,'one'),(2,101,38,-11,7,'one'),"
            "(3,102,36,10,7,'one'),(4,102,38,-11,7,'one')");
    db.exec("INSERT INTO note_expression(id,clip_id,note_id,dimension,data) VALUES"
            "(1,101,36,64,X'123456'),(2,101,38,64,X'6789');"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id,has_stop) VALUES(2,10,102,0);"
            "INSERT INTO clip_launch(clip_id,launch_quant) VALUES(102,1);");
    doc->view().refresh(store);
    check(doc->synchronise(), "SC-304: realise the drum project");
    const auto before = digestProject(store).text;
    const auto head = History(store).head();
    const auto kick = doc->extractRackChain(2, 71, 72, true);
    check(kick > 0, ("SC-304: extract the kick from the mixer. " + doc->error()).c_str());
    if (kick <= 0) return;
    const auto step = doc->ops().nextUndo();
    check(step && step->label == "Insert Device and Track", "SC-304: a mixer drag names the single insertion step");
    const auto only = [&](std::int64_t clip, int key) {
        const auto notesForClip = notes::captureNotes(store, clip);
        if (!notesForClip.ok || notesForClip.records().size() != 1) return false;
        const auto value = notes::values(notesForClip.records().front(), error);
        return value && value->key == key && value->velocity == 100 && value->start == key * 2 && value->duration == 240;
    };
    const auto moved = [&] {
        SQLite::Statement landed(db, "SELECT c.id,c.pos_ticks,s.scene_id,s.has_stop,l.launch_quant FROM clips c "
                                     "LEFT JOIN clip_slots s ON s.clip_id=c.id LEFT JOIN clip_launch l ON l.clip_id=c.id "
                                     "WHERE c.track_id=? ORDER BY c.pos_ticks DESC");
        landed.bind(1, kick);
        if (!landed.executeStep() || landed.getColumn(1).getInt() != 480 || !landed.getColumn(2).isNull()) return false;
        const auto arrangement = landed.getColumn(0).getInt64();
        SQLite::Statement expression(db, "SELECT count(*) FROM note_expression WHERE "
                                         "(clip_id=? AND note_id=36 AND data=X'123456') OR "
                                         "(clip_id=101 AND note_id=38 AND data=X'6789')");
        expression.bind(1, arrangement);
        return only(101, 38) && only(102, 38) && only(arrangement, 36) && landed.executeStep() &&
               only(landed.getColumn(0).getInt64(), 36) && landed.getColumn(2).getInt() == 10 &&
               landed.getColumn(3).getInt() == 0 && landed.getColumn(4).getInt() == 1 && !landed.executeStep() &&
               expression.executeStep() && expression.getColumn(0).getInt() == 2 &&
               db.execAndGet("SELECT count(*) FROM note_expression").getInt() == 2 &&
               db.execAndGet("SELECT count(*) FROM devices d JOIN rack_drum_chains r ON d.chain_id=r.chain_id "
                             "WHERE d.id=75 AND r.receive_note=36 AND r.play_note=60").getInt() == 1;
    };
    check(moved(), "SC-304: mixer extraction moves only matching notes with their expression, mapping and Session slot");
    const auto variationsMoved = [&] {
        return db.execAndGet("SELECT count(*) FROM note_variations").getInt() == 4 &&
               db.execAndGet("SELECT count(*) FROM note_variations WHERE mode='one' AND "
                             "((clip_id IN (101,102) AND note_id=38 AND deviation=-11) OR "
                             "(clip_id NOT IN (101,102) AND note_id=36 AND deviation=10))").getInt() == 4;
    };
    check(variationsMoved(), "SC-230: Extract Chain carries only the moved notes' variations in both views");
    const auto extracted = db.execAndGet("SELECT id FROM clips WHERE id NOT IN (101,102) AND pos_ticks=480").getInt64();
    OpRequest draw;
    draw.opType = "note.insert";
    draw.payload = {{"clip", extracted}, {"note", 38}, {"start", 720}, {"dur", 120}, {"key", 36}, {"vel", 90}};
    const bool drawn = doc->ops().submit(draw).ok;
    check(drawn, "SC-230: the extracted clip can reuse the other pad's note identity");
    if (drawn) check(doc->ops().undo().ok && doc->synchronise(), "SC-230: undo the new note");

    check(doc->ops().undo().ok && doc->synchronise() && History(store).head() == head &&
              digestProject(store).text == before && doc->ops().redo().ok && doc->synchronise() && moved(),
          "SC-304: the entire drum extraction undoes and redoes in one step");
    check(variationsMoved(), "SC-230: Redo keeps each extracted variation with its note");
    if (!doc->ops().undo().ok || !doc->synchronise()) {
        check(false, "SC-304: restore the kit");
        return;
    }
    db.exec("UPDATE rack_drum_chains SET receive_note=NULL,play_note=NULL WHERE chain_id=72");
    doc->view().refresh(store);
    const auto allBefore = digestProject(store).text;
    const auto arrangementBefore = notes::captureNotes(store, 101).from();
    const auto sessionBefore = notes::captureNotes(store, 102).from();
    const auto all = doc->extractRackChain(2, 71, 72, true);
    SQLite::Statement allChain(db, "SELECT t.name FROM tracks t JOIN device_chains root ON root.track_id=t.id "
                                   "JOIN devices kit ON kit.chain_id=root.id AND kit.rack_kind='drum' "
                                   "JOIN device_chains c ON c.parent_device_id=kit.id "
                                   "JOIN rack_drum_chains r ON r.chain_id=c.id "
                                   "JOIN devices d ON d.chain_id=c.id "
                                   "WHERE t.id=? AND d.id=75 AND r.receive_note IS NULL AND r.is_return=0");
    allChain.bind(1, all);
    check(all > 0 && allChain.executeStep() && allChain.getColumn(0).getString() == "Kick" &&
              !allChain.executeStep() && db.execAndGet("SELECT count(*) FROM clips").getInt() == 2 &&
              db.execAndGet("SELECT count(*) FROM note_expression").getInt() == 2 &&
              notes::captureNotes(store, 101).from() == arrangementBefore &&
              notes::captureNotes(store, 102).from() == sessionBefore,
          "SC-304: All Notes moves the chain without creating clips or taking notes in either view");
    if (all <= 0 || !doc->ops().undo().ok || !doc->synchronise() || digestProject(store).text != allBefore) {
        check(false, "SC-304: undo extraction of an All Notes chain");
        return;
    }
    db.exec("UPDATE rack_drum_chains SET receive_note=36,play_note=60 WHERE chain_id=72");
    db.exec("INSERT INTO device_chains(id,parent_device_id,ord,name) VALUES(80,71,3,'Layer');"
            "INSERT INTO rack_drum_chains(chain_id,receive_note,play_note) VALUES(80,36,48);");
    doc->view().refresh(store);
    const auto layer = doc->extractRackChain(2, 71, 72, true);
    const auto layered = [&] {
        SQLite::Statement duplicate(db, "SELECT id FROM clips WHERE track_id=? ORDER BY id");
        duplicate.bind(1, layer);
        return duplicate.executeStep() && only(duplicate.getColumn(0).getInt64(), 36) &&
               duplicate.executeStep() && only(duplicate.getColumn(0).getInt64(), 36) && !duplicate.executeStep();
    };
    check(layer > 0 && layered() && notes::captureNotes(store, 101).records().size() == 2 &&
              notes::captureNotes(store, 102).records().size() == 2 && db.execAndGet("SELECT count(*) FROM note_expression").getInt() == 3,
          "SC-304: a layered sibling keeps the shared hits and their expression");
    if (layer <= 0 || !doc->ops().undo().ok || !doc->synchronise()) {
        check(false, "SC-304: restore layered kit");
        return;
    }
    test::installChainMix(store);
    db.exec("UPDATE rack_drum_chains SET choke_group=1,play_note=48 WHERE chain_id=72;"
            "UPDATE rack_drum_chains SET choke_group=2,play_note=72 WHERE chain_id=73;"
            "UPDATE rack_drum_chains SET choke_group=3,play_note=84 WHERE chain_id=80;"
            "INSERT INTO rack_chain_mix VALUES(72,-3.1,-0.3),(73,-6,0.4),(80,-9,0.5);"
            "INSERT INTO rack_chain_sends(chain_id,return_chain_id,gain_db) VALUES(72,74,-6),(73,74,-12),(80,74,-18)");
    doc->view().refresh(store);
    check(doc->synchronise(), "SC-309: open a layered pad with separate mappings, levels and sends");
    const auto original = digestProject(store).text;
    const auto swap = [&](int from, int to) {
        if (!doc->swapDrumPads(2, 71, from, to)) return false;
        const auto undo = doc->ops().nextUndo();
        const bool exchanged = db.execAndGet(
            "SELECT count(*) FROM rack_drum_chains d JOIN rack_chain_mix USING(chain_id) "
            "JOIN rack_chain_sends USING(chain_id) WHERE return_chain_id=74 AND "
            "(d.chain_id,receive_note,play_note,choke_group,volume_db,pan,gain_db) IN "
            "((72,38,48,1,-3.1,-0.3,-6),(73,36,72,2,-6,0.4,-12),(80,38,84,3,-9,0.5,-18))").getInt() == 3 &&
            notes::captureNotes(store, 101).from() == arrangementBefore &&
            notes::captureNotes(store, 102).from() == sessionBefore;
        check(undo && undo->label == "Paste Into Drum Pad", "SC-309: the swap is named Paste Into Drum Pad");
        return doc->ops().undo().ok && doc->synchronise() && digestProject(store).text == original && exchanged;
    };
    check(swap(36, 38), "SC-309: dragging a layered pad swaps only Receive notes in one step");
    check(swap(38, 36), "SC-309: dropping on a layered pad carries both layers back in the opposite direction");
    const auto snare = doc->extractRackChain(2, 71, 73, false);
    check(snare > 0 && db.execAndGet("SELECT count(*) FROM clips").getInt() == 2 &&
              notes::captureNotes(store, 101).records().size() == 2 && notes::captureNotes(store, 102).records().size() == 2,
          "SC-304: the Chain List takes the devices without taking MIDI data");
    const auto room = doc->extractRackChain(2, 71, 74, false);
    SQLite::Statement output(db, "SELECT t.kind FROM tracks t JOIN device_chains c ON c.track_id=t.id "
                                 "JOIN devices d ON d.chain_id=c.id WHERE t.id=? AND d.id=77");
    output.bind(1, room);
    check(room > 0 && output.executeStep() && output.getColumn(0).getString() == "return",
          ("SC-304: extracting a drum return makes a return track. " + doc->error()).c_str());
}

void dropDeviceOnNewTrack(const std::filesystem::path &dir) {
    constexpr std::int64_t existingTrack = 4;
    for (const auto *subtype : {"instrument", "midi_effect", "effect"}) {
        const auto path = dir / (std::string("new-track-") + subtype + ".adi");
        StoreError fixtureError{};
        auto authored = test::createProjectWithReturns(path, fixtureError);
        check(authored != nullptr, "SC-84/61: a saved project with authored returns");
        if (!authored)
            continue;
        authored.reset();
        std::string error;
        auto document = ui::ProjectDocument::open(path, false, test::knobsLoader(), error);
        check(document != nullptr, "SC-84/61: a document for dropping a device below the tracks");
        if (!document)
            continue;
        rows::PluginRef plugin;
        plugin.format = "clap";
        plugin.uid = test::kKnobsUid;
        plugin.name = "Drop device";
        plugin.subtype = subtype;
        auto &db = document->store().db();
        const auto tracks = [&] { return db.execAndGet("SELECT count(*) FROM tracks").getInt(); };
        const auto before = tracks();
        const auto beforeHead = OpJournal(document->store()).headSeq();
        ui::Selection selection;
        selection.track = existingTrack;
        selection.marked = true;
        selection.insert = textproj::kWhole;
        selection.start = selection.insert;
        selection.end = selection.insert * 2;
        check(document->sessionState().select(selection, error), "SC-84/61: select an existing track first");
        const ui::RecordingDefaults defaults{"off", false};
        check(!document->loadPlugin(plugin, 0, std::int64_t{1}, &defaults) && tracks() == before &&
                  OpJournal(document->store()).headSeq() == beforeHead,
              "SC-84/61: an incompatible anchor leaves no new track or history");
        db.exec("CREATE TEMP TRIGGER refuse_device_drop BEFORE INSERT ON main.ops "
                "WHEN NEW.op_type='device.insert' BEGIN SELECT RAISE(ABORT,'drop rejected'); END");
        check(!document->loadPlugin(plugin, 0, {}, &defaults) && tracks() == before &&
                  OpJournal(document->store()).headSeq() == beforeHead && document->sessionState().selection() == selection,
              "SC-84/61: a late device refusal rolls back the track and leaves the selection alone");
        db.exec("DROP TRIGGER refuse_device_drop");
        const auto loaded = document->loadPlugin(plugin, 0, {}, &defaults);
        const auto selected = document->sessionState().selection();
        const auto current = document->view().current();
        const auto *track = current->findTrack(selected.track);
        if (plugin.subtype == "instrument")
            check(loaded && track && track->name == "# " + plugin.name,
                  "loading an instrument gives its new MIDI track the numbered instrument name");
        const auto *firstReturn = current->findTrack(6);
        const std::string_view expectedKind = std::string_view(subtype) == "effect" ? "audio" : "midi";
        check(loaded && tracks() == before + 1 && track != nullptr && track->kind == expectedKind &&
                  track->parent == 0 && firstReturn != nullptr && track->indexInParent < firstReturn->indexInParent &&
                  selected.track != existingTrack && selected.start == selected.end && selected.insert == selection.insert,
              "SC-84/61: the correct new top-level track is selected before the returns");
        if (!loaded || track == nullptr)
            continue;
        {
            SQLite::Statement row(db, "SELECT t.monitor_mode,o.record_enabled,o.keep_monitoring_latency,d.name "
                "FROM tracks t JOIN track_recording_options o ON o.track_id=t.id "
                "JOIN device_chains c ON c.track_id=t.id JOIN devices d ON d.chain_id=c.id WHERE t.id=?");
            row.bind(1, track->id);
            const int expectedMonitor = expectedKind == "audio" ? 0 : 2;
            check(row.executeStep() && row.getColumn(0).getInt() == expectedMonitor && row.getColumn(1).getInt() == 0 &&
                      row.getColumn(2).getInt() == 0 && row.getColumn(3).getString() == plugin.name,
                  "SC-84/61: new-track recording defaults and the device are created together");
        }
        const auto step = document->ops().nextUndo();
        const auto undone = document->ops().undo();
        check(step && step->label == "Insert Drop device" && undone.ok && document->synchronise() && tracks() == before &&
                  OpJournal(document->store()).headSeq() == beforeHead,
              "SC-84/61: one Undo removes the track and the device");
    }
    {
        std::string error;
        auto document = ui::ProjectDocument::open(dir / "new-track-midi-effect.adi", true, device::withBuiltinDevices(), error);
        const bool loaded = document && document->insertBuiltin("org.adidaw.builtin.chord", 0, {});
        const auto *track = loaded ? document->view().current()->findTrack(document->sessionState().selection().track) : nullptr;
        check(track && track->kind == "midi", "SC-294: dropping Chord below the tracks creates a MIDI track");
    }
    const auto *builtin = findBuiltin("org.adidaw.builtin.auto-filter");
    if (builtin != nullptr && builtin->available) {
        std::string error;
        auto document = ui::ProjectDocument::open(dir / "new-track-builtin.adi", true, {}, error);
        const bool loaded = document && document->insertBuiltin(std::string(builtin->uid), 0, {});
        const auto *track = loaded ? document->view().current()->findTrack(document->sessionState().selection().track) : nullptr;
        check(track != nullptr && track->kind == "audio",
              "SC-84: an ADI audio effect dropped below the tracks creates an audio track too");
    }
}

void playDrumKit(const std::filesystem::path &dir) {
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "play-drum-kit.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr, "SC-295: a project for a playable drum kit");
    if (!document) return;
    constexpr std::int64_t midiTrack = 2;
    auto &store = document->store();
    auto &db = store.db();
    check(!document->insertBuiltin(kDrumRackUid, midiTrack, {}) && !db.tableExists("rack_drum_chains"),
          "SC-295: an older song refuses kit creation");
    if (!test::installDrumChains(store)) return;
    check(!document->insertBuiltin(kDrumRackUid, 4, {}), "SC-295: Drum Rack requires a MIDI track");
    const bool made = document->insertBuiltin(kDrumRackUid, midiTrack, {});
    check(made, ("SC-295: insert an empty Drum Rack from Instruments. " + document->error()).c_str());
    if (!made) return;
    const auto rack = db.execAndGet("SELECT id FROM devices WHERE is_rack=1 AND rack_kind='drum'").getInt64();
    const auto *oneShot = findBuiltin("org.adidaw.builtin.oneshot");
    if (!oneShot || !oneShot->available) return;
    const auto file = dir / media::pathFromUtf8("drum-tone-\xc3\xa9.wav");
    {
        std::array<float, 1024> samples{};
        for (std::size_t sample = 0; sample < samples.size(); ++sample)
            samples[sample] = static_cast<float>(.5 * std::sin(static_cast<double>(sample) * .13));
        audio::WavWriter writer(file, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    document->session().graph().setFadeFrames(0);
    document->prepare(48000, 64);
    std::vector<OpRequest> setup(2);
    setup[0].opType = "clip.create";
    setup[0].payload = {{"id", 1}, {"track", midiTrack}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
    setup[1].opType = "note.insert";
    setup[1].payload = {{"clip", 1}, {"note", 1}, {"start", 0}, {"dur", textproj::kPPQ}, {"key", 60}, {"vel", 127}};
    const bool midiReady = document->ops().submit(std::move(setup)).ok && document->synchronise();
    check(midiReady, "a note is ready to play on a fresh MIDI track");
    if (!midiReady)
        return;
    std::int64_t stream = 0;
    const auto play = [&] {
        document->mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        document->mailbox().post(ui::TransportMailbox::Command::Play);
        std::array<float, 64> left{}, right{};
        float *out[]{left.data(), right.data()};
        engine::AudioIo io;
        io.out = out;
        io.numOut = 2;
        io.frames = 64;
        float peak = 0.f;
        for (int block = 0; block < 16; ++block) {
            left.fill(1.f);
            right.fill(1.f);
            io.streamTimeSamples = stream;
            document->process(io);
            stream += io.frames;
            for (const float value : left)
                peak = std::max(peak, std::abs(value));
            for (const float value : right)
                peak = std::max(peak, std::abs(value));
        }
        document->mailbox().post(ui::TransportMailbox::Command::Stop);
        // The default patch loops while held and releases for 50 ms after Stop.
        // Drain that hit before testing whether the next attack reaches the pad.
        for (int block = 0; block < 64; ++block) {
            io.streamTimeSamples = stream;
            document->process(io);
            stream += io.frames;
        }
        return peak;
    };
    const std::array files{file};
    const auto notesBefore = notes::captureNotes(store,1).from();
    const bool filled = document->loadDrumSamples(midiTrack, rack, 60, files, 7);
    check(filled, ("SC-295: commit OneShot to the selected pad. " + document->error()).c_str());
    if (!filled) return;
    check(play() > 0.01f, "SC-295: a MIDI clip sounds the OneShot on its pad");
    const auto head = History(store).head();
    check(!document->swapDrumPads(4,rack,60,36) && !document->swapDrumPads(midiTrack,rack,-1,36) &&
              !document->swapDrumPads(midiTrack,rack,60,128) && History(store).head()==head,
          "SC-295: wrong owner or invalid keys cannot alter the kit");
    const auto moved = document->swapDrumPads(midiTrack,rack,60,36);
    check(moved && db.execAndGet("SELECT receive_note FROM rack_drum_chains").getInt()==36 &&
              notes::captureNotes(store,1).from()==notesBefore && play()==0.f,
          "SC-295: moving a pad to an empty key leaves the clip byte-identical and changes what it plays");
    if (!moved) return;
    check(document->ops().undo().ok && document->synchronise() && play()>0.01f &&
              document->ops().redo().ok && document->synchronise() && play()==0.f,
          "SC-295: pad Undo and Redo change playback with the mapping");
    check(document->loadDrumSamples(midiTrack, rack, 60, files, 8), "SC-295: load the second pad");
    const auto first = db.execAndGet("SELECT chain_id FROM rack_drum_chains WHERE receive_note=36").getInt64();
    check(document->swapDrumPads(midiTrack,rack,36,60) &&
              db.execAndGet("SELECT chain_id FROM rack_drum_chains WHERE receive_note=60").getInt64()==first &&
              db.execAndGet("SELECT count(*) FROM rack_drum_chains WHERE receive_note=36").getInt()==1 &&
              document->ops().undo().ok && document->synchronise() &&
              db.execAndGet("SELECT chain_id FROM rack_drum_chains WHERE receive_note=36").getInt64()==first,
          "SC-295: occupied pads swap in one step");
    const auto one = play();
    const std::array pair{file, file};
    const bool stack = document->loadDrumSamples(midiTrack, rack, 60, pair, 9, true);
    const auto doubled = [&] {
        return db.execAndGet("SELECT count(*) FROM rack_drum_chains").getInt()==2 &&
               db.execAndGet("SELECT count(*) FROM devices WHERE rack_kind='instrument'").getInt()==1 &&
               notes::captureNotes(store,1).from()==notesBefore && one>.01f && play()>1.8f*one;
    };
    check(stack && doubled(), "SC-309: Alt-drop on an occupied pad plays both layers together from its original note");
    check(stack && document->ops().undo().ok && document->synchronise() && std::abs(play()-one)<.001f &&
              document->ops().redo().ok && document->synchronise() && doubled(),
          "SC-309: one Undo and Redo switch between the single hit and both layers");
    rows::PluginRef fx;
    fx.format = "internal";
    fx.uid = "org.adidaw.builtin.utility";
    const auto placed = [&] {
        return db.execAndGet("SELECT count(*) FROM devices d JOIN plugin_refs p ON p.id=d.plugin_ref_id "
                             "JOIN rack_drum_chains m ON m.chain_id=d.chain_id JOIN devices r ON r.chain_id=d.chain_id "
                             "WHERE m.receive_note=60 AND p.uid='org.adidaw.builtin.utility' AND d.ord>r.ord "
                             "AND r.rack_kind='instrument'").getInt()==1;
    };
    const bool joined = document->insertDrumDevice({midiTrack,rack,60},fx);
    check(joined && placed() && doubled(), "SC-309: Utility follows the nested rack on its own pad and passes both sounds");
    check(joined && document->ops().undo().ok && document->synchronise() && !placed() && doubled(),
          "SC-309: Undo removes only the effect from the layered pad");
    const auto devices = [&] {
        return db.execAndGet("SELECT group_concat(id,',') FROM (SELECT id FROM devices "
                             "WHERE is_rack=0 ORDER BY id)").getString();
    };
    const auto instruments = devices();
    const bool combined = document->swapDrumPads(midiTrack,rack,36,60,true);
    const auto allThree = [&] {
        return devices()==instruments && notes::captureNotes(store,1).from()==notesBefore &&
               db.execAndGet("SELECT count(*) FROM rack_drum_chains").getInt()==1 &&
               db.execAndGet("SELECT count(*) FROM rack_drum_chains m JOIN devices r ON r.chain_id=m.chain_id "
                             "JOIN device_chains c ON c.parent_device_id=r.id WHERE m.receive_note=60 "
                             "AND r.rack_kind='instrument'").getInt()==2 && play()>2.5f*one;
    };
    check(combined && allThree(), "SC-309: Alt-drag a single hit onto a layered pad, playing all three original voices");
    check(combined && document->ops().undo().ok && document->synchronise() && devices()==instruments && doubled() &&
              document->ops().redo().ok && document->synchronise() && allThree(),
          "SC-309: Undo and Redo move both device trees intact without rewriting clip notes");
    check(document->insertBuiltin(kDrumRackUid,0,{}) &&
              db.execAndGet("SELECT count(*) FROM devices WHERE rack_kind='drum'").getInt()==2,
          "SC-295: dropping the kit into empty space creates a MIDI track");
}

void drumReturnMixerGating(const std::filesystem::path &dir) {
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "drum-return-gating.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr, "SC-295: a project for Drum Return to Song Return mixer gating");
    if (!document) return;
    auto &store = document->store();
    if (!test::installDrumChains(store)) return;
    auto &db = store.db();
    const auto midiTrack = db.execAndGet("SELECT id FROM tracks WHERE kind='midi' ORDER BY id LIMIT 1").getInt64();
    const auto otherTrack = db.execAndGet("SELECT id FROM tracks WHERE kind='audio' ORDER BY id LIMIT 1").getInt64();
    {
        std::vector<OpRequest> ops(3);
        ops[0].opType = "track.create";
        ops[0].payload = {{"id", 41}, {"kind", "return"}, {"name", "Hall"}};
        ops[1].opType = "routing.connect";
        ops[1].payload = {{"id", 500}, {"srcKind", "track"}, {"src", otherTrack},
                          {"dstKind", "track"}, {"dst", 41}, {"kind", "send"}};
        ops[2].opType = "routing.setGain";
        ops[2].payload = {{"id", 500}, {"db", 0.0}};
        check(document->ops().submit(std::move(ops)).ok, "SC-295: create Hall return and send from Audio");
    }
    const bool made = document->insertBuiltin(kDrumRackUid, midiTrack, {});
    check(made, "SC-295: insert Drum Rack for return routing check");
    if (!made) return;
    const auto rack = db.execAndGet("SELECT id FROM devices WHERE rack_kind='drum' LIMIT 1").getInt64();
    const auto *oneShot = findBuiltin("org.adidaw.builtin.oneshot");
    if (!oneShot || !oneShot->available) return;
    const auto wav = dir / "drum-return-hit.wav";
    {
        std::array<float, 1024> samples{};
        for (std::size_t sample = 0; sample < samples.size(); ++sample)
            samples[sample] = static_cast<float>(0.5 * std::sin(static_cast<double>(sample) * 0.13));
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    document->session().graph().setFadeFrames(0);
    document->prepare(48000, 64);
    {
        std::vector<OpRequest> ops(2);
        ops[0].opType = "clip.create";
        ops[0].payload = {{"id", 101}, {"track", midiTrack}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
        ops[1].opType = "note.insert";
        ops[1].payload = {{"clip", 101}, {"note", 1}, {"start", 0}, {"dur", textproj::kPPQ}, {"key", 60}, {"vel", 127}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise(), "SC-295: add MIDI note for return gating");
    }
    const std::array files{wav};
    check(document->loadDrumSamples(midiTrack, rack, 60, files, 10), "SC-295: load pad sample for return gating");
    const auto padChain = db.execAndGet("SELECT chain_id FROM rack_drum_chains WHERE receive_note=60").getInt64();
    {
        std::vector<OpRequest> ops(3);
        ops[0].opType = "chain.create";
        ops[0].payload = {{"id", 800}, {"device", rack}, {"ord", 10}, {"name", "Room"}, {"drum", {{"return", true}}}};
        ops[1].opType = "chain.setDrumSend";
        ops[1].payload = {{"id", 901}, {"chain", padChain}, {"returnChain", 800}, {"db", 0.0}};
        ops[2].opType = "chain.setDrumSend";
        ops[2].payload = {{"id", 902}, {"chain", 800}, {"returnTrack", 41}, {"db", 0.0}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise(),
              "SC-295: route Drum Return Room to Song Return Hall");
    }
    std::int64_t stream = 0;
    const auto play = [&](int firstBlock = 0) {
        std::array<float, 64> left{}, right{};
        float *out[]{left.data(), right.data()};
        engine::AudioIo io;
        io.out = out;
        io.numOut = 2;
        io.frames = 64;
        for (int block = 0; block < 32; ++block) {
            io.streamTimeSamples = stream;
            document->process(io);
            stream += io.frames;
        }
        document->mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        document->mailbox().post(ui::TransportMailbox::Command::Play);
        float peak = 0.f;
        for (int block = 0; block < 16; ++block) {
            left.fill(0.f);
            right.fill(0.f);
            io.streamTimeSamples = stream;
            document->process(io);
            stream += io.frames;
            if (block < firstBlock) continue;
            for (const float value : left) peak = std::max(peak, std::abs(value));
            for (const float value : right) peak = std::max(peak, std::abs(value));
        }
        document->mailbox().post(ui::TransportMailbox::Command::Stop);
        for (int block = 0; block < 64; ++block) {
            io.streamTimeSamples = stream;
            document->process(io);
            stream += io.frames;
        }
        return peak;
    };
    const auto submitOne = [&](const char *type, Payload payload) {
        OpRequest op;
        op.opType = type;
        op.payload = std::move(payload);
        return document->ops().submit(std::move(op)).ok && document->synchronise();
    };

    // Silence dry output (-150 dB) so only Room -> Hall -> Main can reach Main.
    check(submitOne("mixer.setVolume", {{"id", midiTrack}, {"db", -150.0}}), "SC-295: silence dry drum track");
    check(play() > 0.01f, "SC-295: Drum Return routed to Song Return plays wet audio");
    check(submitOne("track.setSolo", {{"id", midiTrack}, {"soloed", true}}) && play() > 0.01f,
          "SC-295: soloing the drum track keeps its Song Return audible under Solo in Place");
    {
        std::vector<OpRequest> ops(3);
        ops[0].opType = "track.setSolo"; ops[0].payload = {{"id", midiTrack}, {"soloed", false}};
        ops[1].opType = "mixer.setVolume"; ops[1].payload = {{"id", midiTrack}, {"db", 0.0}};
        ops[2].opType = "track.setMute"; ops[2].payload = {{"id", midiTrack}, {"muted", true}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise() && play() < 1e-4f,
              "SC-295: muting the drum track silences its Drum Return -> Song Return route");
    }
    {
        std::vector<OpRequest> ops(3);
        ops[0].opType = "track.setMute"; ops[0].payload = {{"id", midiTrack}, {"muted", false}};
        ops[1].opType = "mixer.setVolume"; ops[1].payload = {{"id", midiTrack}, {"db", -150.0}};
        ops[2].opType = "track.setSolo"; ops[2].payload = {{"id", otherTrack}, {"soloed", true}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise() && play() < 1e-4f,
              "SC-295: soloing another track feeding the same Song Return does not leak the un-soloed drum track");
    }
    {
        std::vector<OpRequest> ops(2);
        ops[0].opType = "track.setSolo"; ops[0].payload = {{"id", otherTrack}, {"soloed", false}};
        ops[1].opType = "track.setSolo"; ops[1].payload = {{"id", 41}, {"soloed", true}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise() && play() > 0.01f,
              "SC-295: soloing the Song Return hears the Drum Return feeding it");
    }
    {
        std::vector<OpRequest> ops(3);
        ops[0].opType = "track.setSolo"; ops[0].payload = {{"id", 41}, {"soloed", false}};
        ops[1].opType = "track.create"; ops[1].payload = {{"id", 42}, {"kind", "group"}, {"name", "Band"}};
        ops[2].opType = "track.setParent"; ops[2].payload = {{"id", midiTrack}, {"parent", 42}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise(),
              "SC-295: move the drum track inside a Group track");
    }
    check(submitOne("track.setSolo", {{"id", 42}, {"soloed", true}}) && play() > 0.01f,
          "SC-295: soloing the enclosing Group keeps the Drum Return's Song Return audible");
    {
        std::vector<OpRequest> ops(2);
        ops[0].opType = "track.setSolo"; ops[0].payload = {{"id", 42}, {"soloed", false}};
        ops[1].opType = "track.setMute"; ops[1].payload = {{"id", 42}, {"muted", true}};
        check(document->ops().submit(std::move(ops)).ok && document->synchronise() && play() < 1e-4f,
              "SC-295: muting the enclosing Group silences the Drum Return -> Song Return route");
    }
    // SC-295: automated Track Activators replace their own static switch.
    // Listen after the five-millisecond gain ramp. The dry fader is still down.
    const auto muteLane = [&](std::int64_t laneId, std::int64_t owner, bool muted, bool switchOff = false) {
        automation::LaneSpec lane;
        lane.id = laneId;
        lane.ownerId = owner;
        lane.paramRef = "mute";
        lane.paramName = "Mute";
        auto points = Payload::array({Payload{{"id", 1}, {"time", 0}, {"value", muted ? 1.0 : 0.0},
                                               {"curve", 0}, {"tension", 0.0}}});
        if (switchOff)
            points.push_back({{"id", 2}, {"time", textproj::kPPQ / 64}, {"value", 1.0}, {"curve", 0}, {"tension", 0.0}});
        std::vector<OpRequest> ops;
        ops.push_back(automation::createLane(lane));
        ops.push_back(automation::writePoints(laneId, laneId, nullptr, std::move(points)));
        return document->ops().submit(std::move(ops)).ok && document->synchronise();
    };
    const auto eraseLane = [&](std::int64_t id) {
        return document->ops().submit(automation::deleteLane(id)).ok && document->synchronise();
    };
    check(submitOne("track.setMute", {{"id", 42}, {"muted", false}}) && play(5) > 0.01f,
          "SC-295: unmuted Group restores the wet-only signal");
    check(muteLane(701, 42, true) && play(5) < 1e-4f,
          "SC-295: automated Group mute silences the Drum Return");
    check(eraseLane(701) && muteLane(702, midiTrack, true) && play(5) < 1e-4f,
          "SC-295: the drum track's own mute automation gates the send");
    check(eraseLane(702) && submitOne("track.setMute", {{"id", 42}, {"muted", true}}) &&
              muteLane(703, 42, false) && play(5) > 0.01f,
          "SC-295: Group automation can open a statically muted Group");
    check(submitOne("track.setMute", {{"id", 42}, {"muted", false}}) &&
              submitOne("track.create", {{"id", 43}, {"kind", "group"}, {"name", "Outer"}}) &&
              submitOne("track.setParent", {{"id", 42}, {"parent", 43}}) && play(5) > 0.01f,
          "SC-295: the wet-only signal passes both open Groups");
    check(muteLane(704, 43, true) && play(5) < 1e-4f,
          "SC-295: an automated mute two Groups up silences the Drum Return");
    check(submitOne("track.setSolo", {{"id", midiTrack}, {"soloed", true}}) && play(5) < 1e-4f,
          "SC-295: Solo-in-Place cannot bypass the outer Group's automated mute");
    check(eraseLane(704) && muteLane(705, 43, false, true) && play() > 0.01f && play(12) < 1e-4f,
          "SC-295: Solo-in-Place keeps the Return until the outer mute point inside the note");
    check(eraseLane(705) && play(5) > 0.01f,
          "SC-295: removing the outer lane leaves the inner Group's unmute in force");
    check(submitOne("track.setSolo", {{"id", midiTrack}, {"soloed", false}}) &&
              submitOne("track.setSolo", {{"id", otherTrack}, {"soloed", true}}) && play(5) < 1e-4f,
          "SC-295: Group unmute automation cannot open a send excluded by solo");
    check(submitOne("track.setSolo", {{"id", otherTrack}, {"soloed", false}}) &&
              submitOne("track.setMute", {{"id", 42}, {"muted", true}}) && eraseLane(703) && play(5) < 1e-4f,
          "SC-295: removing the inner lane restores its static mute");
    check(submitOne("track.setMute", {{"id", 42}, {"muted", false}}) &&
              submitOne("chain.setDrumSend", {{"id", 902}, {"chain", 800}, {"returnTrack", 41}, {"db", -150.0}}) &&
              submitOne("mixer.setVolume", {{"id", midiTrack}, {"db", 0.0}}) && play(5) > 0.01f &&
              muteLane(706, 42, true) && play(5) < 1e-4f,
          "SC-295: the dry-only control follows the same Group automation");
}

void dropSampleInstrument(const std::filesystem::path &dir) {
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "sample-instrument.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr, "SC-283: a project for a sample instrument");
    if (!document)
        return;
    constexpr std::int64_t midiTrack = 2, audioTrack = 4;
    auto &db = document->store().db();
    const auto deviceOnTrack = [&] {
        SQLite::Statement row(db, "SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id WHERE c.track_id=?");
        row.bind(1, midiTrack);
        return row.executeStep() ? row.getColumn(0).getInt64() : std::int64_t{0};
    };
    const auto file = dir / media::pathFromUtf8("drop-tone-\xc3\xa9.wav");
    {
        std::array<float, 1024> samples{};
        for (std::size_t sample = 0; sample < samples.size(); ++sample)
            samples[sample] = static_cast<float>(.5 * std::sin(static_cast<double>(sample) * .13));
        audio::WavWriter writer(file, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    document->session().graph().setFadeFrames(0);
    document->prepare(48000, 64);
    std::vector<OpRequest> setup(2);
    setup[0].opType = "clip.create";
    setup[0].payload = {{"id", 1}, {"track", midiTrack}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
    setup[1].opType = "note.insert";
    setup[1].payload = {{"clip", 1}, {"note", 1}, {"start", 0}, {"dur", textproj::kPPQ}, {"key", 60}, {"vel", 127}};
    const bool midiReady = document->ops().submit(std::move(setup)).ok && document->synchronise();
    check(midiReady, "a note is ready to play on a fresh MIDI track");
    if (!midiReady)
        return;
    std::int64_t stream = 0;
    const auto play = [&] {
        document->mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        document->mailbox().post(ui::TransportMailbox::Command::Play);
        std::array<float, 64> left{}, right{};
        float *out[]{left.data(), right.data()};
        engine::AudioIo io;
        io.out = out;
        io.numOut = 2;
        io.frames = 64;
        float peak = 0.f;
        for (int block = 0; block < 16; ++block) {
            left.fill(1.f);
            right.fill(1.f);
            io.streamTimeSamples = stream;
            document->process(io);
            stream += io.frames;
            for (const float value : left)
                peak = std::max(peak, std::abs(value));
            for (const float value : right)
                peak = std::max(peak, std::abs(value));
        }
        document->mailbox().post(ui::TransportMailbox::Command::Stop);
        io.streamTimeSamples = stream;
        document->process(io);
        stream += io.frames;
        return peak;
    };
    check(deviceOnTrack() == 0 && play() == 0.f, "a fresh MIDI track plays its note silently without an instrument");
    const auto *oneShot = findBuiltin("org.adidaw.builtin.oneshot");
    if (oneShot == nullptr || !oneShot->available) {
        check(!document->loadSampleInstrument(midiTrack, file, 7) && deviceOnTrack() == 0,
              "SC-283: without the instrument backend, the drop leaves no device");
        document->release();
        return;
    }
    const bool ready = document->insertBuiltin("org.adidaw.builtin.oneshot", midiTrack, {});
    check(ready, "SC-283: insert an empty instrument on the MIDI track");
    if (!ready)
        return;
    const auto original = deviceOnTrack();
    const auto head = OpJournal(document->store()).headSeq();
    const auto mediaCount = [&] { return db.execAndGet("SELECT count(*) FROM media_files").getInt(); };
    const auto beforeMedia = mediaCount();
    check(original != 0 && !document->loadSampleInstrument(midiTrack, dir / "missing-drop.wav", 7) &&
              !document->loadSampleInstrument(audioTrack, file, 7) && deviceOnTrack() == original &&
              mediaCount() == beforeMedia && OpJournal(document->store()).headSeq() == head,
          "SC-283: an invalid source or an audio destination leaves the original instrument and history alone");
    db.exec("CREATE TEMP TRIGGER reject_sample_state BEFORE INSERT ON main.ops WHEN NEW.op_type='device.loadState' "
            "BEGIN SELECT RAISE(ABORT,'state rejected'); END");
    check(!document->loadSampleInstrument(midiTrack, file, 7) && deviceOnTrack() == original &&
              mediaCount() == beforeMedia && OpJournal(document->store()).headSeq() == head,
          "SC-283: a late state refusal rolls back instrument replacement and media import");
    db.exec("DROP TRIGGER reject_sample_state");
    const auto library = dir / "drop-library";
    document->devicePresetLibrary = [library] { return library; };
    const auto visible = document->parameterFeed().current();
    const auto emptyInstrument = std::find_if(visible->begin(), visible->end(),
                                              [&](const auto &row) { return row.id == original; });
    check(emptyInstrument != visible->end() && document->saveSampleDropDefault(*emptyInstrument, true) &&
              preset::readSampleDrop(library, true).has_value() && !preset::readSampleDrop(library, false),
          "SC-281: save the empty instrument for pads without changing Device View");
    const auto folder = library / "Defaults" / "Dropping Samples" / "On Device View";
    std::filesystem::create_directories(folder);
    preset::Preset drop;
    drop.name = drop.deviceName = "OneShot";
    drop.device = {"internal", "org.adidaw.builtin.oneshot", {}};
    drop.parameters["18"] = .625;
    std::filesystem::copy_file(preset::write(library, drop), folder / "OneShot.adipreset");
    const bool loaded = document->loadSampleInstrument(midiTrack, file, 7);
    const auto instrument = deviceOnTrack();
    const auto hasSample = [&] {
        const auto view = document->view().current();
        return std::any_of(view->sampleSlots.begin(), view->sampleSlots.end(), [&](const auto &slot) {
            return slot && slot->deviceId == instrument && slot->slot == 1 && !slot->empty && !slot->missing;
        });
    };
    check(loaded && instrument != 0 && instrument != original && hasSample() && mediaCount() == beforeMedia + 1,
          "SC-283: dropping one sample creates a filled OneShot on the MIDI track");
    if (!loaded)
        return;
    const auto *dropped = document->session().instanceFor(instrument);
    check(dropped && dropped->getParam("18").normalized == .625 && hasSample(),
          "SC-281: a Device View drop uses the saved instrument settings and the newly dropped sound");
    check(play() > .05f, "SC-283: the MIDI clip's note plays the dropped sample through the live document");
    const auto step = document->ops().nextUndo();
    check(step && step->label == "Load Sample Instrument" && document->ops().undo().ok && document->synchronise() &&
              deviceOnTrack() == original && mediaCount() == beforeMedia && OpJournal(document->store()).headSeq() == head,
          "SC-283: one Undo restores the previous instrument and removes the sample import");
    check(document->ops().redo().ok && document->synchronise() && deviceOnTrack() == instrument && hasSample() && play() > .05f,
          "SC-283: Redo restores the same loaded instrument and its sound");
    const auto *restored = document->session().instanceFor(instrument);
    check(restored && restored->getParam("18").normalized == .625,
          "SC-281: one Redo restores the sample and the settings from the drop");
    const auto playsOnce = [&] {
        auto *instance = document->session().instanceFor(instrument);
        return instance && instance->getParam("1").normalized == .5 && instance->getParam("5").normalized == 0. &&
               instance->getParam("11").normalized == 0.;
    };
    check(playsOnce(), "SC-609: the running OneShot has 1-Shot, Loop off and Trigger after a drop");
    const auto longer = dir / "long-loop.wav";
    {
        std::vector<float> samples(65 * 8000, .125f);
        audio::WavWriter writer(longer, 8000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto loops = [&] {
        auto *instance = document->session().instanceFor(instrument);
        return instance && instance->getParam("1").normalized == 0. && instance->getParam("5").normalized == 1.;
    };
    check(document->assignSample(instrument, 1, longer, 8) && loops(),
          "SC-609: a long replacement changes the running device to Classic with Loop on");
    const auto navigateSample = [&](bool undo) {
        const auto result = undo ? document->ops().undo() : document->ops().redo();
        if (!result.ok || !document->synchronise()) return false;
        document->tick(static_cast<std::int64_t>(checks));
        return true;
    };
    check(navigateSample(true) && playsOnce() && navigateSample(false) && loops(),
          "SC-609: Undo and Redo restore both live playback modes");
    document->release();
}

void colorDeviceUndo(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    using engine::ParamEventKind;
    constexpr auto cabUid = "org.adidaw.builtin.color-cab";
    constexpr auto combUid = "org.adidaw.builtin.chord-comb";
    constexpr auto stateId = "1";
    constexpr auto sampleRole = "sample:1";
    constexpr std::int64_t audioTrack = 4;
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "color-undo.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr, "SC-484: open a project with the built-in loader");
    if (!document) return;
    document->prepare(48000, 64);
    const bool inserted = document->insertBuiltin(cabUid, audioTrack, {}) &&
                          document->insertBuiltin(combUid, audioTrack, {});
    check(inserted, "SC-484: insert Color Cab and Chord Comb through the browser operation");
    if (!inserted) return;

    const auto devices = document->parameterFeed().current();
    const auto deviceId = [&](std::string_view uid) {
        const auto at = std::find_if(devices->begin(), devices->end(), [uid](const auto &row) { return row.uid == uid; });
        return at == devices->end() ? std::int64_t{0} : at->id;
    };
    const auto cabId = deviceId(cabUid);
    const auto combId = deviceId(combUid);
    auto *const cab = document->session().instanceFor(cabId);
    auto *const comb = document->session().instanceFor(combId);
    check(cab && comb, "SC-484: both cards have live built-in instances");
    if (!cab || !comb) return;

    const auto head = [&] { return OpJournal(document->store()).headSeq(); };
    const auto navigate = [&](bool undo) {
        const auto result = undo ? document->ops().undo() : document->ops().redo();
        if (!result.ok || !document->synchronise()) return false;
        document->tick(static_cast<std::int64_t>(checks));
        return true;
    };
    const auto combStateIs = [&](double expected) {
        if (document->session().instanceFor(combId) != comb) return false;
        const auto value = comb->getParam(stateId);
        return value.hasReal && std::abs(value.real - expected) < .00001;
    };
    const auto oldStateHead = head();
    const auto original = comb->getParam(stateId);
    check(combStateIs(0) && document->parameterGesture(combId, stateId, ParamEventKind::Begin, original.normalized) &&
              document->parameterGesture(combId, stateId, ParamEventKind::Value, 1.) &&
              document->parameterGesture(combId, stateId, ParamEventKind::End, 1.) && combStateIs(7),
          "SC-484: selecting Chord Comb's eighth State changes the live device");
    check(navigate(true) && head() == oldStateHead, "SC-484: Chord Comb State is one Undo step");
    check(combStateIs(0),
          "SC-484: one Undo restores the original Chord Comb State on the same instance");
    check(navigate(false) && combStateIs(7), "SC-484: Redo restores the eighth Chord Comb State");

    const auto first = dir / "cab-low.wav";
    const auto next = dir / "cab-high.wav";
    const auto writeTone = [](const auto &path, double frequency) {
        std::array<float, 1024> tone{};
        for (std::size_t i = 0; i < tone.size(); ++i)
            tone[i] = static_cast<float>(.5 * std::sin(2. * 3.141592653589793 * frequency * static_cast<double>(i) / 48000.));
        audio::WavWriter writer(path, 48000, 1, audio::WavFormat::Float32);
        writer.write(tone.data(), static_cast<std::uint32_t>(tone.size()));
        writer.close();
    };
    writeTone(first, 750.);
    writeTone(next, 3000.);
    const auto sampleState = [&] {
        return document->session().instanceFor(cabId) == cab ? cab->saveState(sampleRole) : std::vector<std::uint8_t>{};
    };
    const auto slotIs = [&](std::string_view name, std::size_t size) {
        const auto view = document->view().current();
        return std::any_of(view->sampleSlots.begin(), view->sampleSlots.end(), [&](const auto &slot) {
            return slot && slot->deviceId == cabId && slot->slot == 1 && !slot->empty && !slot->missing &&
                   slot->hasDerivedState && slot->fileName == name && slot->colorCabOptions.size == size;
        });
    };
    const auto kernelSizeIs = [](const auto &bytes, std::size_t size) {
        const auto state = Payload::from_cbor(bytes, true, false);
        const auto derived = state.find("derived");
        return derived != state.end() && derived->contains("kernel") && derived->at("kernel").size() == size;
    };
    constexpr auto defaultSize = device::kColorCabDefaultSize;
    constexpr std::size_t largerSize = 512;
    const auto emptySample = sampleState();
    check(document->assignSample(cabId, 1, first, 7) && slotIs("cab-low.wav", defaultSize),
          "SC-484: dropping a WAV builds Color Cab's first colour at the default Size");
    const auto firstSample = sampleState();
    const auto firstSampleHead = head();
    check(!emptySample.empty() && firstSample != emptySample && kernelSizeIs(firstSample, defaultSize),
          "SC-484: the live instance receives the default-sized derived kernel");
    const auto job = document->colorCabDesignJob(cabId, {.size = largerSize});
    auto prepared = ui::ProjectDocument::captureSampleEdit(job);
    check(document->applySampleEdit(std::move(prepared), job) && slotIs("cab-low.wav", largerSize),
          "SC-484: choosing a larger Size rebuilds the same sample's colour");
    const auto largerSample = sampleState();
    check(kernelSizeIs(largerSample, largerSize), "SC-484: the live instance receives the larger kernel");
    check(navigate(true) && head() == firstSampleHead && slotIs("cab-low.wav", defaultSize),
          "SC-484: one Undo restores the earlier Size in the project");
    check(sampleState() == firstSample,
          "SC-484: one Undo restores the earlier Size and its live kernel");
    check(navigate(false) && slotIs("cab-low.wav", largerSize) && sampleState() == largerSample,
          "SC-484: Redo restores the larger Size and its live kernel");
    const auto largerSampleHead = head();
    check(document->assignSample(cabId, 1, next, 8) && slotIs("cab-high.wav", largerSize),
          "SC-484: dropping a second WAV rebuilds its colour at the selected Size");
    const auto nextSample = sampleState();
    check(nextSample != largerSample && kernelSizeIs(nextSample, largerSize),
          "SC-484: the two samples produce distinct derived states at the selected Size");
    check(navigate(true) && head() == largerSampleHead && slotIs("cab-low.wav", largerSize),
          "SC-484: replacing a sample, including its import, is one Undo step");
    check(sampleState() == largerSample,
          "SC-484: one Undo restores the earlier sample and its live colour");
    check(navigate(false) && slotIs("cab-high.wav", largerSize) && sampleState() == nextSample,
          "SC-484: Redo restores the replacement sample and its live colour");
    const auto legacy = device::inspectBuiltinSample(Payload::from_cbor(firstSample));
    check(legacy.colorCabOptions == dsp::ColorCabOptions{}, "SC-504: an old sample uses the original DSP settings");
    constexpr dsp::ColorCabOptions design{largerSize, .8, .7, 7.};
    const auto redesign = document->colorCabDesignJob(cabId, design);
    check(document->applySampleEdit(ui::ProjectDocument::captureSampleEdit(redesign), redesign),
          "SC-504: the worker rebuilds Gamma, Smoothing and Pitch in one edit");
    const auto designSample = sampleState();
    const auto designState = Payload::from_cbor(designSample);
    check(device::inspectBuiltinSample(designState).colorCabOptions == design &&
              designState.at("derived") != Payload::from_cbor(nextSample).at("derived"),
          "SC-504: the saved settings are read back and produce a new response");
    check(navigate(true) && sampleState() == nextSample &&
              navigate(false) && sampleState() == designSample,
          "SC-504: undo and redo restore both the settings and derived response");
    check(document->clearSample(cabId, 1) && document->assignSample(cabId, 1, first, 9) &&
              device::inspectBuiltinSample(Payload::from_cbor(sampleState())).colorCabOptions == design,
          "SC-504: clearing and replacing the sample keep the chosen design");
    const auto changedSample = sampleState();
    const auto cabBank = [&](ui::DeviceCompare action) {
        document->tick(static_cast<std::int64_t>(checks));
        const auto panels = document->parameterFeed().current();
        for (const auto &panel : *panels)
            if (panel.id == cabId) return document->compareDevice(panel, action);
        return false;
    };
    using Compare = ui::DeviceCompare;
    const auto beforeSwitch = head();
    check(cabBank(Compare::Switch) && head() != beforeSwitch && sampleState() == emptySample,
          "SC-298: B starts with the empty colour, not A's sample and design");
    if (head() != beforeSwitch) {
        check(navigate(true) && head() == beforeSwitch && sampleState() == changedSample &&
                  navigate(false) && sampleState() == emptySample,
              "SC-298: a state-only switch is one Undo and Redo, including the live sample");
        check(document->assignSample(cabId, 1, next, 10), "SC-298: load a different colour into B");
        const auto otherSample = sampleState();
        const auto wet = [&] { return cab->getParam("2").normalized; };
        const auto originalWet = wet();
        const auto otherWet = originalWet > .5 ? .25 : .75;
        check(document->parameterGesture(cabId, "2", ParamEventKind::Begin, originalWet) &&
                  document->parameterGesture(cabId, "2", ParamEventKind::Value, otherWet) &&
                  document->parameterGesture(cabId, "2", ParamEventKind::End, otherWet),
              "SC-298: set a different Dry / Wet in B");
        const auto editedB = head();
        check(otherSample != changedSample && cabBank(Compare::Switch) && sampleState() == changedSample &&
                  slotIs("cab-low.wav", design.size) && std::abs(wet() - originalWet) < 1.e-6,
              "SC-298: A restores its sample, design, stored size and parameter");
        check(navigate(true) && head() == editedB && sampleState() == otherSample && std::abs(wet() - otherWet) < 1.e-6 &&
                  navigate(false) && sampleState() == changedSample && std::abs(wet() - originalWet) < 1.e-6,
              "SC-298: one Undo and Redo move the parameter and loaded sample together");
        check(cabBank(Compare::Switch) && sampleState() == otherSample && std::abs(wet() - otherWet) < 1.e-6,
              "SC-298: B retains the second sample and its own Dry / Wet");
        const auto both = head();
        check(cabBank(Compare::Copy) && cabBank(Compare::Switch) && sampleState() == otherSample && head() == both,
              "SC-298: copying B to A includes its sample and leaves the equal switch out of Undo");
    }
    document->release();
#else
    (void)dir;
#endif
}

void hotSwapLiveState(const std::filesystem::path &dir) {
    enum class Kind { Plugin, Preset, DefaultZone, Refused, Changed };
    struct Case { const char *file; Kind kind; };
    constexpr std::array<Case, 5> cases{{
        {"swap-default-zone.adi", Kind::DefaultZone},
        {"swap-plugin.adi", Kind::Plugin}, {"swap-preset.adi", Kind::Preset},
        {"swap-refused.adi", Kind::Refused}, {"swap-changed.adi", Kind::Changed}}};
    for (const auto &item : cases) {
        const auto loader = device::withBuiltinDevices(
            [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
                return request.ref && (request.ref->uid == "test.hot-swap" || request.ref->uid == "test.replacement")
                    ? std::make_unique<SilentStateKnobs>() : nullptr;
            });
        std::string error;
        auto doc = ui::ProjectDocument::open(dir / item.file, true, loader, error);
        rows::PluginRef plugin;
        plugin.format = "clap";
        plugin.uid = "test.hot-swap";
        plugin.name = "Hot-Swap source";
        plugin.subtype = "effect";
        const bool inserted = doc && doc->insertPlugin(plugin, 4) && doc->capturePluginState();
        check(inserted, "Hot-Swap capture: store a hosted device baseline");
        if (!inserted)
            continue;
        const auto &devices = doc->session().model().devices;
        const auto source = std::find_if(devices.begin(), devices.end(), [&](const auto &entry) {
            return entry.name == plugin.name;
        });
        if (source == devices.end())
            continue;
        const auto id = source->id;
        if (item.kind == Kind::DefaultZone) {
            test::installDeviceMpeZones(doc->store());
            OpRequest zone;
            zone.opType = "device.setMpeZone";
            zone.payload = {{"dev", id}, {"mpeZone", "upper"}, {"mpeMembers", 3}};
            check(doc->ops().submit(zone).ok && doc->synchronise(), "SC-406: start at upper/3 before Hot-Swap");
        }
        auto *knobs = dynamic_cast<SilentStateKnobs *>(doc->session().instanceFor(id));
        const auto published = doc->parameterFeed().current();
        check(published != nullptr, "Hot-Swap capture: publish the device panel data");
        if (!published)
            continue;
        const auto panel = std::find_if(published->begin(), published->end(),
                                        [id](const auto &entry) { return entry.id == id; });
        check(knobs && panel != published->end(), "Hot-Swap capture: identify the selected exact runtime");
        if (!knobs || panel == published->end())
            continue;
        const auto target = *panel;
        auto replacement = plugin;
        replacement.uid = "test.replacement";
        replacement.name = "Replacement";
        if (item.kind == Kind::Refused) {
            const auto head = OpJournal(doc->store()).headSeq();
            knobs->refuseSave = true;
            check(doc->hotSwapPlugin(target, replacement) == 0 &&
                      doc->session().instanceFor(id) == knobs && OpJournal(doc->store()).headSeq() == head &&
                      doc->error().find("Hot-Swap source") != std::string::npos,
                  "Hot-Swap capture: an unreadable live target refuses replacement");
            continue;
        }
        if (item.kind == Kind::Changed) {
            bool locked = false;
            knobs->onSave = [&] {
                OpRequest request;
                request.opType = "track.setLocked";
                request.payload = {{"id", 4}, {"locked", true}};
                locked = doc->ops().submit(request).ok && doc->synchronise();
            };
            check(doc->hotSwapBuiltin(target, "org.adidaw.builtin.utility") == 0 && locked &&
                      doc->session().instanceFor(id) == knobs &&
                      doc->error().find("locked track") != std::string::npos,
                  "Hot-Swap capture: a target locked during capture is revalidated before replacement");
            continue;
        }
        // This opaque state is live only. The device does not issue a change notification.
        knobs->patch = 9;
        std::int64_t swapped = 0;
        if (item.kind == Kind::Preset || item.kind == Kind::DefaultZone) {
            preset::Preset presetValue;
            presetValue.device = {plugin.format, plugin.uid, {}};
            presetValue.name = "Hot-Swap test preset";
            presetValue.state["chunk"] = {std::byte{23}};
            swapped = doc->hotSwapPreset(target, std::move(presetValue));
            check(swapped == id && knobs->patch == 23, "Hot-Swap capture: recall an in-place preset");
            if (item.kind == Kind::DefaultZone)
                check(doc->store().db().execAndGet("SELECT count(*) FROM device_mpe_zones").getInt() == 0,
                      "SC-406: a preset with no zone restores the implicit lower/15 default");
        } else {
            swapped = doc->hotSwapPlugin(target, replacement);
            check(swapped != 0 && swapped != id, "Hot-Swap capture: replace the device with another plug-in");
        }
        const bool undone = swapped && doc->ops().undo().ok && doc->synchronise();
        doc->tick(1);
        auto *restored = dynamic_cast<SilentStateKnobs *>(doc->session().instanceFor(id));
        check(undone && restored && restored->patch == 9,
              "Hot-Swap capture: one Undo restores the latest live opaque state");
        if (item.kind == Kind::DefaultZone)
            check(doc->store().db().execAndGet("SELECT count(*) FROM device_mpe_zones WHERE zone='upper' AND members=3").getInt() == 1,
                  "SC-406: the same Undo restores upper/3");
    }
}

// SC-686 (F10): an instrument sounds only what it is still handed. One that comes back by Undo
// after a Hot-Swap or a delete, or that is dragged to another track, while a clip's chord sounds
// must not drone. The instrument here sounds a constant level while it holds any note.
class HeldKeys final : public SurfaceKnobs {
  public:
    HeldKeys() : SurfaceKnobs(0, engine::EventFlow::Consume) {}
    std::int64_t tailSamples() const noexcept override { return 0; }
    void process(const engine::NodeIo &io) noexcept override {
        for (const auto &e : io.events) {
            if (e.type == engine::EventType::NoteOn) {
                if (count_ < static_cast<int>(ids_.size()))
                    ids_[static_cast<std::size_t>(count_++)] = e.noteId;
            } else if (e.type == engine::EventType::NoteOff) {
                for (int i = 0; i < count_; ++i)
                    if (ids_[static_cast<std::size_t>(i)] == e.noteId) {
                        ids_[static_cast<std::size_t>(i)] = ids_[static_cast<std::size_t>(--count_)];
                        break;
                    }
            } else if (e.type == engine::EventType::Controller && (e.paramId == 120 || e.paramId == 123)) {
                count_ = 0;
            }
        }
        held.store(count_);
        const float level = count_ > 0 ? .25f : 0.f;
        for (std::int32_t c = 0; c < io.channels; ++c)
            if (io.out && io.out[c])
                std::fill_n(io.out[c], io.frames, level);
    }
    std::atomic<int> held{0};
  private:
    std::array<std::uint64_t, 16> ids_{};
    int count_ = 0;
};

void hangingNotes(const std::filesystem::path &dir) {
    enum class Kind { HotSwap, Remove, Move };
    constexpr std::array<std::pair<Kind, const char *>, 3> cases{{
        {Kind::HotSwap, "hot-swap"}, {Kind::Remove, "delete"}, {Kind::Move, "move"}}};
    for (const auto &[kind, name] : cases) {
        const auto loader = [](const engine::DeviceRequest &request, std::string &)
            -> std::unique_ptr<device::DeviceInstance> {
            return request.ref && (request.ref->uid == "test.held-keys" || request.ref->uid == "test.held-keys-2")
                ? std::make_unique<HeldKeys>() : nullptr;
        };
        std::string error;
        auto doc = ui::ProjectDocument::open(dir / (std::string("hanging-") + name + ".adi"), true, loader, error);
        check(doc != nullptr, "SC-686: open a new song");
        if (!doc)
            continue;
        doc->session().graph().setFadeFrames(0);
        doc->prepare(48000, 64);
        rows::PluginRef synth;
        synth.format = "clap";
        synth.uid = "test.held-keys";
        synth.name = "Held synth";
        synth.subtype = "instrument";
        std::vector<OpRequest> clip(3);
        clip[0].opType = "clip.create";
        clip[0].payload = {{"id", 1}, {"track", 2}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
        for (int note = 1; note <= 2; ++note) {
            clip[static_cast<std::size_t>(note)].opType = "note.insert";
            clip[static_cast<std::size_t>(note)].payload = {{"clip", 1}, {"note", note}, {"start", 0},
                {"dur", textproj::kPPQ / 4}, {"key", 56 + 4 * note}, {"vel", 100}};
        }
        const bool made = doc->loadPlugin(synth, 2) && doc->ops().submit(std::move(clip)).ok && doc->synchronise();
        check(made, "SC-686: a MIDI clip with a chord and an instrument on its track");
        if (!made)
            continue;
        const auto publication = doc->parameterFeed().current();
        const auto panel = publication ? std::find_if(publication->begin(), publication->end(),
                                                      [](const auto &entry) { return entry.track == 2; })
                                       : decltype(publication->end()){};
        auto *instrument = dynamic_cast<HeldKeys *>(publication && panel != publication->end()
                                                         ? doc->session().instanceFor(panel->id) : nullptr);
        check(instrument != nullptr, "SC-686: the instrument is live");
        if (!instrument)
            continue;
        const auto target = *panel;
        std::array<float, 64> left{}, right{};
        float *outputs[]{left.data(), right.data()};
        std::int64_t stream = 0;
        const auto play = [&](int blocks) {
            float peak = 0;
            for (int block = 0; block < blocks; ++block) {
                engine::AudioIo io;
                io.out = outputs;
                io.numOut = 2;
                io.frames = 64;
                io.streamTimeSamples = stream;
                doc->process(io);
                stream += 64;
                for (const float sample : left)
                    peak = std::max(peak, std::abs(sample));
            }
            return peak;
        };
        doc->mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        doc->mailbox().post(ui::TransportMailbox::Command::Play);
        check(play(20) > .01f && instrument->held.load() == 2, "SC-686: the chord sounds");
        const std::string label = std::string("SC-686: ") + name;
        if (kind == Kind::Move) {
            check(doc->moveDevice(target, 3, {}) && doc->session().instanceFor(target.id) == instrument,
                  (label + ": the sounding instrument moves to the other MIDI track").c_str());
            play(2);
            check(instrument->held.load() == 0, (label + ": the moved instrument lets the chord go at once").c_str());
            // The chord's end, then Stop. Before the fix the moved instrument still droned here.
            const float after = play(150);
            doc->mailbox().post(ui::TransportMailbox::Command::Stop);
            const float stopped = play(4);
            check(instrument->held.load() == 0 && after < 1e-6f && stopped < 1e-6f,
                  (label + ": nothing drones on the new track, before or after Stop").c_str());
        } else {
            bool edited = false;
            if (kind == Kind::HotSwap) {
                auto replacement = synth;
                replacement.uid = "test.held-keys-2";
                replacement.name = "Other synth";
                const auto swapped = doc->hotSwapPlugin(target, replacement);
                edited = swapped != 0 && swapped != target.id;
            } else {
                edited = doc->deviceAction("device.remove", {{"id", target.id}});
            }
            check(edited, (label + ": the sounding instrument leaves the track").c_str());
            // The chord ends while the instrument is out of the song. Then Undo brings it back.
            play(150);
            check(doc->ops().undo().ok && doc->synchronise() &&
                      doc->session().instanceFor(target.id) == instrument,
                  (label + ": Undo brings back the same instrument").c_str());
            const float revived = play(4);
            check(instrument->held.load() == 0 && revived < 1e-6f,
                  (label + ": the instrument that comes back does not sound the old chord").c_str());
            doc->mailbox().post(ui::TransportMailbox::Command::Stop);
            check(play(4) < 1e-6f && instrument->held.load() == 0, (label + ": and Stop finds it silent").c_str());
        }
        doc->release();
    }
}

void pluginWindowStateUndo(const std::filesystem::path &dir) {
    const auto loader = [](const engine::DeviceRequest &request, std::string &)
        -> std::unique_ptr<device::DeviceInstance> {
        return request.ref && request.ref->uid == "test.plugin-window-undo"
            ? std::make_unique<WindowStateKnobs>() : nullptr;
    };
    rows::PluginRef ref;
    ref.format = "clap";
    ref.uid = "test.plugin-window-undo";
    ref.name = "Window state fixture";
    ref.subtype = "effect";
    constexpr std::int64_t track = 4;
    const auto fixtureId = [&](ui::ProjectDocument &document) {
        const auto panel = document.parameterFeed().current();
        const auto device = std::find_if(panel->begin(), panel->end(), [&](const auto &item) {
            return item.name == ref.name && item.track == track;
        });
        return device == panel->end() ? std::int64_t{0} : device->id;
    };
    const auto start = [&](const char *name) -> std::unique_ptr<ui::ProjectDocument> {
        std::string error;
        auto document = ui::ProjectDocument::open(dir / name, true, loader, error);
        if (document && document->insertPlugin(ref, track) && document->capturePluginState() && fixtureId(*document))
            return document;
        check(false, "HI-07: prepare a project with a saved opaque plug-in baseline");
        return {};
    };
    const auto live = [](ui::ProjectDocument &doc, std::int64_t id) {
        return dynamic_cast<SilentStateKnobs *>(doc.session().instanceFor(id));
    };
    const auto patch = [&](ui::ProjectDocument &doc, std::int64_t id) {
        const auto *state = live(doc, id);
        return state ? static_cast<int>(state->patch) : -1;
    };
    const auto begin = [](ui::ProjectDocument &doc, std::int64_t id) { return doc.beginPluginEditorState(id); };
    const auto end = [](ui::ProjectDocument &doc, std::int64_t id) { return doc.endPluginEditorState(id); };
    const auto undo = [](ui::ProjectDocument &doc) {
        const bool ok = doc.ops().undo().ok && doc.synchronise();
        doc.tick(1);
        return ok;
    };
    const auto redo = [](ui::ProjectDocument &doc) {
        const bool ok = doc.ops().redo().ok && doc.synchronise();
        doc.tick(1);
        return ok;
    };

    // SC-09: change only the opaque chunk, without opening an editor or notifying the host.
    enum class Edit { Duplicate, Paste, Remove, RemoveRack, DeleteChain, CopyTrack, DeleteTrack };
    const auto unannouncedDeviceEdits = [&](const char *name, Edit edit) {
        auto doc = start(name);
        if (!doc) return;
        const auto id = fixtureId(*doc);
        const auto change = [&](std::uint8_t value) {
            auto *plugin = live(*doc, id);
            if (plugin) plugin->patch = value;
            return plugin != nullptr;
        };
        const auto select = [&](auto action) {
            const auto panel = doc->parameterFeed().current();
            const auto selected = std::find_if(panel->begin(), panel->end(), [id](const auto &p) { return p.id == id; });
            return selected != panel->end() && action(std::span{&*selected, 1});
        };
        const auto hasCopy = [&](int expected) {
            const auto panel = doc->parameterFeed().current();
            return std::count_if(panel->begin(), panel->end(), [&](const auto &item) {
                return item.track == track && item.name == ref.name && item.id != id &&
                       patch(*doc, item.id) == expected;
            }) == 1;
        };
        std::vector<DeviceCopy> clipboard;
        const auto copy = [&](auto selection) { return doc->copyDevices(selection, clipboard); };
        // A retired instance can outlive its row. Check the actual deletion
        // and the persisted chunk too, so retaining a live object cannot pass.
        const auto storedPatch = [&] {
            SQLite::Statement q(doc->store().db(),
                "SELECT b.data FROM devices d LEFT JOIN plugin_state p ON p.device_id=d.id AND p.stream_role='chunk' "
                "LEFT JOIN state_blobs b ON b.hash_blake3=p.state_hash WHERE d.id=?");
            q.bind(1, id);
            if (!q.executeStep()) return -1;
            const auto data = q.getColumn(0);
            return data.getBytes() > 0 ? static_cast<int>(*static_cast<const std::uint8_t *>(data.getBlob())) : -2;
        };
        if (edit == Edit::Duplicate) {
            // Single-device Duplicate (as ui_main.cpp root->devices.duplicate calls it).
            DeviceCopy singleCopy;
            check(change(11) && doc->copyDevice(id, singleCopy) &&
                      doc->pasteDevices(std::span(&singleCopy, 1), track, {}, ui::ProjectDocument::DevicePaste::Duplicate) &&
                      patch(*doc, id) == 11 && hasCopy(11),
                  "SC-09: single-device DevicePaste::Duplicate takes the live chunk without an editor or change event");
            check(undo(*doc) && patch(*doc, id) == 11 && !hasCopy(11),
                  "SC-09: undoing single-device Duplicate leaves the original playing its live patch");
            // Selection Duplicate (as ui_main.cpp root->devices.duplicateSelection calls it).
            check(change(12) && select(copy) &&
                      doc->pasteDevices(clipboard, track, {}, ui::ProjectDocument::DevicePaste::Duplicate) &&
                      patch(*doc, id) == 12 && hasCopy(12),
                  "SC-09: selection DevicePaste::Duplicate takes the live chunk without an editor or change event");
            check(undo(*doc) && patch(*doc, id) == 12 && !hasCopy(12),
                  "SC-09: undoing selection Duplicate leaves the original playing its live patch");
        } else if (edit == Edit::Paste) {
            check(change(22) && select(copy) && change(33) && doc->pasteDevices(clipboard, track, {}) &&
                      patch(*doc, id) == 33 && hasCopy(22),
                  "SC-09: Paste uses the Copy-time chunk and keeps later changes on the source");
            check(undo(*doc) && patch(*doc, id) == 33 && !hasCopy(22),
                  "SC-09: undoing Paste preserves the later patch on the source");
        } else if (edit == Edit::Remove) {
            check(change(44) && select([&](auto selection) { return doc->removeDevices(selection); }) &&
                      storedPatch() == -1, "SC-09: removing the selected device removes its row");
            check(undo(*doc) && patch(*doc, id) == 44 && storedPatch() == 44,
                  "SC-09: Undo after device deletion restores the unannounced patch");
        } else if (edit == Edit::RemoveRack || edit == Edit::DeleteChain) {
            // Outer { Inner { the device } }. Neither a rack nor a chain has a state of its own to save.
            const auto submit = [&](const char *type, Payload payload) {
                OpRequest request;
                request.opType = type;
                request.payload = std::move(payload);
                return doc->ops().submit(std::move(request)).ok;
            };
            const auto chain = doc->store().db().execAndGet(
                "SELECT chain_id FROM devices WHERE id=" + std::to_string(id)).getInt64();
            const bool nested =
                submit("device.insert", {{"id", 900}, {"chain", chain}, {"name", "Outer"}, {"rack", true}, {"rackKind", "audio_effect"}}) &&
                submit("chain.create", {{"id", 910}, {"device", 900}, {"name", "First"}}) &&
                submit("device.insert", {{"id", 901}, {"chain", 910}, {"name", "Inner"}, {"rack", true}, {"rackKind", "audio_effect"}}) &&
                submit("chain.create", {{"id", 911}, {"device", 901}, {"name", "Second"}}) &&
                submit("device.move", {{"id", id}, {"chain", 911}, {"ord", 0}}) && doc->synchronise();
            check(nested && patch(*doc, id) == 1, ("SC-09: put the device into a rack in a rack. " + doc->error()).c_str());
            const auto remove = [&] {
                return edit == Edit::RemoveRack ? doc->deviceAction("device.remove", {{"id", 900}})
                                                : doc->deviceAction("chain.delete", {{"id", 910}});
            };
            if (!nested || !change(66)) return;
            const auto head = OpJournal(doc->store()).headSeq();
            live(*doc, id)->refuseSave = true;
            const bool refused = !remove() && doc->error().find("Could not save plug-in state") != std::string::npos;
            check(refused && storedPatch() == 1 && OpJournal(doc->store()).headSeq() == head,
                  "SC-09: a plug-in in a rack that cannot be read keeps its rack and its chain");
            if (!refused) (void)undo(*doc);
            if (auto *plugin = live(*doc, id)) plugin->refuseSave = false;
            check(change(66) && remove() && storedPatch() == -1, "SC-09: a removed rack or chain takes its device along");
            check(undo(*doc) && patch(*doc, id) == 66 && storedPatch() == 66,
                  "SC-09: Undo brings the rack or the chain back with the unannounced patch");
        } else if (edit == Edit::CopyTrack) {
            auto &store = doc->store();
            const auto previous = OpJournal(store).headSeq();
            const auto stored = storedPatch();
            const auto blobs = [&] { return store.db().execAndGet("SELECT count(*) FROM state_blobs").getInt(); };
            const auto count = blobs();
            auto contents = detail::captureTrackForCopy(store.db(), track);
            OpTransactionInputs inputs;
            check(change(55) && doc->copyTrackDevices(contents, inputs) && !inputs.stateBlobs.empty() &&
                      previous == OpJournal(store).headSeq() && storedPatch() == stored && blobs() == count,
                  "DF-E108: track Copy keeps silent changes on the clipboard without writing history or blobs");
            auto cloned = detail::copyTrackContents(store.db(), contents, 0, 2, doc->retainedDeviceId());
            const auto destination = cloned.at("root").get<std::int64_t>();
            OpRequest create;
            create.opType = "track.create";
            create.payload = {{"id", destination}, {"kind", "audio"}, {"name", "Copy"}, {"contents", std::move(cloned)}};
            std::vector<OpRequest> requests{std::move(create)};
            CommitOptions options;
            options.expectHead.emplace(OpJournal(store).headSeq());
            check(change(66) && doc->ops().commitPrepared(requests, [&](Store &target, Actor) {
                      return OpJournal(target).commitCaptured(requests, appliedSource(target), options, inputs);
                  }).ok && doc->synchronise(), "DF-E108: paste the captured track in one transaction");
            // The panel publishes on its next tick. Check the playing instance
            // directly, including the frame before that publication.
            const auto pasted = [&] {
                SQLite::Statement query(store.db(), "SELECT d.id FROM devices d JOIN device_chains c ON d.chain_id=c.id "
                                                    "WHERE c.track_id=? AND d.name=?");
                query.bind(1, destination);
                query.bind(2, ref.name);
                return query.executeStep() && patch(*doc, query.getColumn(0).getInt64()) == 55;
            };
            check(pasted(), "DF-E108: Paste plays the original Copy-time patch");
            check(patch(*doc, id) == 66, "DF-E108: Paste preserves the later patch on the source");
            check(undo(*doc) && !pasted() && OpJournal(store).headSeq() == previous && patch(*doc, id) == 66 &&
                      redo(*doc) && pasted(), "DF-E108: one Undo and Redo for a track and its live state");
        } else {
            OpRequest removeTrack;
            removeTrack.opType = "track.delete";
            removeTrack.payload = {{"id", track}};
            check(change(55) && doc->requireTrackPluginState(std::span(&track, 1)) && doc->ops().submit(removeTrack).ok &&
                      doc->synchronise() && storedPatch() == -1, "SC-09: deleting the track removes its device row");
            check(undo(*doc) && patch(*doc, id) == 55 && storedPatch() == 55,
                  "SC-09: Undo after track deletion restores the unannounced patch");
        }
    };
    unannouncedDeviceEdits("silent-duplicate.adi", Edit::Duplicate);
    unannouncedDeviceEdits("silent-paste.adi", Edit::Paste);
    unannouncedDeviceEdits("silent-device-delete.adi", Edit::Remove);
    unannouncedDeviceEdits("silent-rack-delete.adi", Edit::RemoveRack);
    unannouncedDeviceEdits("silent-chain-delete.adi", Edit::DeleteChain);
    unannouncedDeviceEdits("silent-track-copy.adi", Edit::CopyTrack);
    unannouncedDeviceEdits("silent-track-delete.adi", Edit::DeleteTrack);
    // DF-E108: one descendant, a second device that can refuse, and a
    // completely unrelated track whose plug-in must not even be asked.
    {
        auto doc = start("track-removal-state.adi");
        if (!doc) return;
        const auto submit = [&](const char *type, Payload payload) {
            OpRequest request;
            request.opType = type;
            request.payload = std::move(payload);
            return doc->ops().submit(std::move(request)).ok && doc->synchronise();
        };
        const auto id = fixtureId(*doc);
        const bool setup = submit("track.create", {{"id", 70}, {"kind", "group"}, {"name", "Band"}, {"index", 0}}) &&
                           submit("track.setParent", {{"id", track}, {"parent", 70}}) &&
                           doc->insertPlugin(ref, track) && doc->insertPlugin(ref, 5) && doc->capturePluginState();
        check(setup, "DF-E108: prepare a group with two devices and a separate track");
        if (!setup) return;
        std::int64_t second = 0, other = 0;
        const auto publication = doc->parameterFeed().current();
        for (const auto &item : *publication)
            if (item.name == ref.name && item.id != id) {
                if (item.track == track) second = item.id;
                if (item.track == 5) other = item.id;
            }
        check(live(*doc, id) && live(*doc, second) && live(*doc, other), "DF-E108: the three devices are live");
        if (!live(*doc, id) || !live(*doc, second) || !live(*doc, other)) return;
        auto &store = doc->store();
        const auto head = [&] { return OpJournal(store).headSeq(); };
        const auto before = head();
        const std::array<std::int64_t, 1> removed{70};
        const auto captured = [&] { return doc->requireTrackPluginState(removed); };
        const auto stored = [&](std::int64_t device) {
            SQLite::Statement q(store.db(), "SELECT b.data FROM plugin_state p JOIN state_blobs b ON "
                                            "p.state_hash=b.hash_blake3 WHERE p.device_id=? AND p.stream_role='chunk'");
            q.bind(1, device);
            if (!q.executeStep()) return -1;
            const auto data = q.getColumn(0);
            return data.getBytes() ? static_cast<int>(*static_cast<const std::uint8_t *>(data.getBlob())) : -2;
        };
        check(captured() && head() == before, "DF-E108: byte-identical device states add no Undo");
        live(*doc, id)->patch = 73;
        live(*doc, second)->refuseSave = true;
        check(!captured() && doc->error().find("Could not save plug-in state") != std::string::npos &&
                  head() == before && stored(id) == 1 && stored(second) == 1,
              "DF-E108: a failed read refuses the removal without committing earlier reads");
        live(*doc, second)->refuseSave = false;
        live(*doc, other)->patch = 91;
        bool touched = false;
        live(*doc, other)->onSave = [&] { touched = true; };
        const bool saved = captured();
        live(*doc, other)->onSave = {};
        const auto state = doc->ops().nextUndo();
        check(saved && !touched && stored(other) == 1 && stored(id) == 73,
              "DF-E108: only the changed descendant is captured");
        const auto &deviceName = live(*doc, id)->identity().name;
        check(state && !deviceName.empty() && state->label == deviceName + ": state",
              "DF-E108: the capture step names the running device");
        check(saved && submit("track.delete", {{"id", 70}}) && stored(id) == -1 &&
                  undo(*doc) && stored(id) == 73 && patch(*doc, id) == 73,
              "DF-E108: first Undo restores the group and the patch it played");
        check(undo(*doc) && head() == before && stored(id) == 1 && patch(*doc, id) == 1,
              "DF-E108: second Undo restores the earlier live and saved patch");
        check(redo(*doc) && stored(id) == 73 && patch(*doc, id) == 73 &&
                  redo(*doc) && stored(id) == -1 && stored(other) == 1 && patch(*doc, other) == 91,
              "DF-E108: Redo twice removes the group and leaves the unrelated patch alone");
    }

    if (auto doc = start("unchanged.adi")) {
        const auto id = fixtureId(*doc);
        const auto before = History(doc->store()).head();
        const auto digest = digestProject(doc->store()).text;
        check(begin(*doc, id) && end(*doc, id) && History(doc->store()).head() == before &&
                  digestProject(doc->store()).text == digest,
              "HI-07: opening and closing an unchanged editor writes nothing");
    }
    if (auto doc = start("grouped-close.adi")) {
        const auto id = fixtureId(*doc);
        const auto before = History(doc->store()).head();
        const auto digest = test::pluginEditorProjectDigest(doc->store());
        auto *plugin = live(*doc, id);
        check(plugin && begin(*doc, id), "HI-07: opening captures the editor's original opaque state");
        if (plugin) {
            plugin->patch = 8;
            doc->tick(1);
            plugin->patch = 22;
            check(History(doc->store()).head() == before && end(*doc, id) &&
                      History(doc->store()).head() != before && patch(*doc, id) == 22,
                  "HI-07: several silent editor changes become one step when its window closes");
            const auto edited = History(doc->store()).head();
            const auto editedDigest = test::pluginEditorProjectDigest(doc->store());
            check(undo(*doc) && History(doc->store()).head() == before && patch(*doc, id) == 1 &&
                      test::pluginEditorProjectDigest(doc->store()) == digest,
                  "HI-07: exactly one Undo restores opening chunk and project state");
            check(redo(*doc) && History(doc->store()).head() == edited && patch(*doc, id) == 22 &&
                      test::pluginEditorProjectDigest(doc->store()) == editedDigest,
                  "HI-07: Redo restores the exact closing chunk and project state");
        }
    }
    if (auto doc = start("opening-baseline.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin) {
            plugin->patch = 9;
            check(begin(*doc, id) && History(doc->store()).head() == before,
                  "HI-07: the editor begins at the live opening chunk even when the saved chunk is older");
            plugin->patch = 21;
            check(end(*doc, id) && undo(*doc) && History(doc->store()).head() == before && patch(*doc, id) == 9,
                  "HI-07: Undo restores the actual live opening chunk from a stale saved baseline");
        } else {
            check(false, "HI-07: load a plug-in with an older saved chunk");
        }
    }
    if (auto doc = start("save-open.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin && begin(*doc, id)) {
            plugin->patch = 15;
            const auto copyPath = dir / "saved-while-open.adi";
            std::string error;
            auto saved = doc->saveCopy(copyPath) ? ui::ProjectDocument::open(copyPath, false, loader, error) : nullptr;
            check(saved && patch(*saved, id) == 15,
                  "HI-07: Save while open writes the actual live opaque chunk to the file");
            check(History(doc->store()).head() == before,
                  "HI-07: Save while open keeps the editor's history step pending");
            plugin->patch = 31;
            check(end(*doc, id) && undo(*doc) && patch(*doc, id) == 1 && History(doc->store()).head() == before &&
                      redo(*doc) && patch(*doc, id) == 31,
                  "HI-07: after saving, editor Undo still reaches its original opening state in one step");
        } else {
            check(false, "HI-07: open a real document editor state scope before saving");
        }
    }
    if (auto doc = start("save-as-open.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin && begin(*doc, id)) {
            plugin->patch = 19;
            const auto newPath = dir / "adopted-while-open.adi";
            check(doc->saveAs(newPath) && doc->store().path() == newPath && patch(*doc, id) == 19 &&
                      History(doc->store()).head() == before,
                  "HI-07: Save As adopts the file with the current chunk while the window step stays pending");
            plugin = live(*doc, id);
            if (plugin) plugin->patch = 29;
            check(plugin && end(*doc, id) && undo(*doc) && patch(*doc, id) == 1 &&
                      History(doc->store()).head() == before && redo(*doc) && patch(*doc, id) == 29,
                  "HI-07: the open editor keeps its original Undo baseline across Save As adoption");
        } else {
            check(false, "HI-07: open an editor before adopting a new project file");
        }
    }
    if (auto doc = start("snapshot-open.adi")) {
        const auto id = fixtureId(*doc);
        auto* plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin && begin(*doc, id)) {
            plugin->patch = 14;
            const auto first = doc->takeSnapshot("First open patch", 100, 0);
            plugin->patch = 25;
            const auto second = doc->takeSnapshot("Second open patch", 200, 0);
            check(first.ok && second.ok && first.id != second.id && History(doc->store()).head() == before,
                  "HI-07: two named saves with an open editor leave its Undo step pending");
            const auto path = doc->store().path();
            doc.reset(); // Simulate leaving the process before the editor can seal its window step.
            std::string error;
            auto reopened = ui::ProjectDocument::open(path, false, loader, error);
            check(reopened && patch(*reopened, id) == 25 && History(reopened->store()).head() != before &&
                      undo(*reopened) && patch(*reopened, id) == 1 && History(reopened->store()).head() == before,
                  "HI-07: reopening recovers the latest saved editor and its opening state in one Undo step");
            if (reopened && first.ok && second.ok) {
                auto firstReload = reopened->reopenAtStoredHistory(ui::HistorySnapshotTarget{first.id}, 300);
                check(firstReload.document && patch(*firstReload.document, id) == 14,
                      "HI-07: restoring a named save at the current head loads its own open editor chunk");
                if (firstReload.document) {
                    reopened.reset();
                    auto secondReload = firstReload.document->reopenAtStoredHistory(ui::HistorySnapshotTarget{second.id}, 400);
                    check(secondReload.document && patch(*secondReload.document, id) == 25,
                          "HI-07: a second named save at the same head restores its distinct editor chunk");
                }
            }
        } else {
            check(false, "HI-07: open an editor before taking named saves");
        }
    }
    if (auto doc = start("undo-open.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin && begin(*doc, id)) {
            plugin->patch = 17;
            check(undo(*doc) && History(doc->store()).head() == before && patch(*doc, id) == 1 &&
                      History(doc->store()).nextRedo() && redo(*doc) && patch(*doc, id) == 17,
                  "HI-07: project Undo while open first captures the window step and immediately undoes it");
            const auto redone = History(doc->store()).head();
            check(end(*doc, id) && History(doc->store()).head() == redone,
                  "HI-07: closing after undo and redo does not write the editor step again");
        } else {
            check(false, "HI-07: open a real document editor state scope before Undo");
        }
    }
    if (auto doc = start("copy-open.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        OpRequest rename;
        rename.opType = "project.setName";
        rename.payload = {{"name", "Existing Redo"}};
        const bool haveRedo = doc->ops().submit(rename).ok && doc->ops().undo().ok && doc->synchronise();
        if (plugin && haveRedo && begin(*doc, id)) {
            const auto redoStep = History(doc->store()).nextRedo();
            const auto before = History(doc->store()).head();
            const auto digest = digestProject(doc->store()).text;
            plugin->patch = 24;
            DeviceCopy single;
            const bool copied = doc->copyDevice(id, single);
            auto keptRedo = History(doc->store()).nextRedo();
            check(copied && redoStep && keptRedo && keptRedo->txnId == redoStep->txnId &&
                      History(doc->store()).head() == before && digestProject(doc->store()).text == digest,
                  "HI-07: Copy after a silent live edit leaves project state, Undo and existing Redo unchanged");
            const auto panel = doc->parameterFeed().current();
            const auto selected = std::find_if(panel->begin(), panel->end(), [id](const auto &p) { return p.id == id; });
            plugin->patch = 26;
            std::vector<DeviceCopy> range;
            const bool copiedRange = selected != panel->end() &&
                                     doc->copyDevices(std::span{&*selected, 1}, range) && range.size() == 1;
            keptRedo = History(doc->store()).nextRedo();
            check(copiedRange && redoStep && keptRedo && keptRedo->txnId == redoStep->txnId &&
                      History(doc->store()).head() == before && digestProject(doc->store()).text == digest,
                  "HI-07: the chain Copy action also preserves history while taking a fresh state image");
            const auto countPatch = [&](int expected) {
                const auto current = doc->parameterFeed().current();
                return std::count_if(current->begin(), current->end(), [&](const auto &item) {
                    return item.id != id && patch(*doc, item.id) == expected;
                });
            };
            check(copied && doc->pasteDevice(single, track, {}) && countPatch(24) == 1 &&
                      copiedRange && doc->pasteDevices(range, track, {}) && countPatch(26) == 1,
                  "HI-07: each detached clipboard image pastes the chunk heard at its own Copy time");
        } else {
            check(false, "HI-07: prepare a redo line and editor before copying");
        }
    }
    if (auto doc = start("hot-swap-open.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto panel = doc->parameterFeed().current();
        const auto selected = std::find_if(panel->begin(), panel->end(), [id](const auto &p) { return p.id == id; });
        if (plugin && selected != panel->end() && begin(*doc, id)) {
            plugin->patch = 9;
            preset::Preset replacement;
            replacement.device = {ref.format, ref.uid, {}};
            replacement.name = "Window state replacement";
            auto bytes = plugin->saveState("chunk");
            bytes.front() = 41;
            for (auto byte : bytes)
                replacement.state["chunk"].push_back(static_cast<std::byte>(byte));
            check(doc->hotSwapPreset(*selected, std::move(replacement)) == id && patch(*doc, id) == 41 &&
                      undo(*doc) && patch(*doc, id) == 9,
                  "HI-07: one Undo of an in-place Hot-Swap with its window open restores the latest live chunk");
            if (auto *restored = live(*doc, id)) restored->patch = 23;
            const auto afterSwapUndo = History(doc->store()).head();
            check(end(*doc, id) && History(doc->store()).head() != afterSwapUndo && undo(*doc) &&
                      History(doc->store()).head() == afterSwapUndo && patch(*doc, id) == 9,
                  "HI-07: further edits in the same window still create a single close step after Hot-Swap Undo");
        } else {
            check(false, "HI-07: open a same-device preset Hot-Swap target");
        }
    }
    if (auto doc = start("parameter.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin && begin(*doc, id)) {
            const auto parameter = plugin->paramAt(1)->id;
            const auto original = plugin->getParam(parameter).normalized;
            plugin->nativeDrag(.71);
            const bool settled = doc->settleParameters();
            const auto moved = History(doc->store()).head();
            check(settled && moved != before && end(*doc, id) && History(doc->store()).head() == moved &&
                      undo(*doc) && History(doc->store()).head() == before &&
                      std::abs(plugin->getParam(parameter).normalized - original) < 1e-6,
                  "HI-07: one host-visible native parameter move remains exactly one step");
        } else {
            check(false, "HI-07: open an editor for the host-visible gesture");
        }
    }
    if (auto doc = start("parameter-and-opaque.adi")) {
        const auto id = fixtureId(*doc);
        auto *plugin = live(*doc, id);
        const auto before = History(doc->store()).head();
        if (plugin && begin(*doc, id)) {
            const auto parameter = plugin->paramAt(1)->id;
            const auto original = plugin->getParam(parameter).normalized;
            plugin->patch = 33;
            plugin->nativeDrag(.63);
            const bool settled = doc->settleParameters();
            const auto gesture = History(doc->store()).head();
            check(settled && gesture != before && end(*doc, id) && History(doc->store()).head() != gesture &&
                      undo(*doc) && History(doc->store()).head() == gesture && patch(*doc, id) == 1 &&
                      std::abs(plugin->getParam(parameter).normalized - .63) < 1e-6,
                  "HI-07: reversing an opaque chunk preserves its separate host-visible gesture from the same chunk");
            check(undo(*doc) && History(doc->store()).head() == before && patch(*doc, id) == 1 &&
                      std::abs(plugin->getParam(parameter).normalized - original) < 1e-6,
                  "HI-07: the host-visible gesture is still independently undone once");
        } else {
            check(false, "HI-07: open an editor with a chunk that also carries a host-visible control");
        }
    }
}

void devicePresetExportGate(const std::filesystem::path &dir) {
    const auto loader = [](const engine::DeviceRequest &request, std::string &)
        -> std::unique_ptr<device::DeviceInstance> {
        return request.ref && request.ref->uid == "test.export-preset" ? std::make_unique<SilentStateKnobs>("7") : nullptr;
    };
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "export-preset.adi", true, loader, error);
    rows::PluginRef plugin;
    plugin.format = "vst3";
    plugin.uid = "test.export-preset";
    plugin.name = "Export preset fixture";
    plugin.subtype = "effect";
    if (!doc || !doc->insertPlugin(plugin, 4)) {
        check(false, "export gate: prepare a hosted plug-in for preset save");
        return;
    }
    const auto &devices = doc->session().model().devices;
    const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto &row) { return row.name == plugin.name; });
    if (device == devices.end()) {
        check(false, "export gate: find the inserted plug-in");
        return;
    }
    const auto id = device->id;
    doc->setParameterDemand(doc.get(), {id});
    doc->tick(0);
    if (!doc->beginExport() || !doc->exportReady() || !doc->captureExportState()) {
        check(false, ("export gate: enter a stopped export before saving a preset. " + doc->error()).c_str());
        return;
    }
    const auto published = doc->parameterFeed().current();
    if (!published) {
        check(false, "export gate: publish the preset target");
        return;
    }
    const auto panel = std::find_if(published->begin(), published->end(), [id](const auto &entry) { return entry.id == id; });
    auto *knobs = dynamic_cast<SilentStateKnobs *>(doc->session().instanceFor(id));
    if (!knobs || panel == published->end()) {
        check(false, "export gate: find the live preset target");
        return;
    }

    int stateReads = 0;
    knobs->onSave = [&] { ++stateReads; };
    const auto head = OpJournal(doc->store()).headSeq();
    const auto library = dir / "Export Preset Library";
    const auto sentinel = dir / "unchanged-preset-result";
    auto saved = sentinel;
    const bool wroteDuringExport = doc->saveDevicePreset(*panel, library, "While Exporting", saved);
    check(!wroteDuringExport && doc->error().find("export") != std::string::npos,
          "export gate: public Save Preset refuses while the document is locked");
    check(stateReads == 0 && saved == sentinel && !std::filesystem::exists(library) &&
              OpJournal(doc->store()).headSeq() == head,
          "export gate: refused Save Preset leaves SDK state, the library and the project untouched");

    doc->endExport();
    knobs->onSave = [&] { ++stateReads; };
    const bool savedAfterExport = doc->saveDevicePreset(*panel, library, "After Export", saved);
    knobs->onSave = {};
    check(savedAfterExport && saved != sentinel && std::filesystem::is_regular_file(saved) && stateReads > 0 &&
              OpJournal(doc->store()).headSeq() == head,
          "export gate: the same device can capture and write a preset after unlocking");
}

void devicePresetRoundTrip(const std::filesystem::path &dir) {
    constexpr auto oneShot = "org.adidaw.builtin.oneshot";
    constexpr std::int64_t track = 2;
    std::string error;
    auto source = ui::ProjectDocument::open(dir / "preset-source.adi", true, device::withBuiltinDevices(), error);
    check(source != nullptr, "SC-85: a project to save a preset from");
    if (!source)
        return;
    preset::Preset shell;
    shell.device = {"vst3", "fixture.shell", 12};
    shell.name = "Shell preset";
    rows::PluginRef other;
    other.format = "vst3";
    other.uid = "fixture.shell";
    other.shellId = 34;
    const auto initialHead = OpJournal(source->store()).headSeq();
    check(source->loadDevicePreset(shell, track, {}, other) == 0 &&
              source->error().find("exact plug-in") != std::string::npos &&
              OpJournal(source->store()).headSeq() == initialHead,
          "SC-85: a different shell member cannot load the preset or change history");
    const auto *builtin = findBuiltin(oneShot);
    if (builtin == nullptr || !builtin->available)
        return;

    const auto prepareTrack = [track](ui::ProjectDocument &document) {
        document.session().graph().setFadeFrames(0);
        document.prepare(48000, 64);
        std::vector<OpRequest> ops(2);
        ops[0].opType = "clip.create";
        ops[0].payload = {{"id", 1}, {"track", track}, {"kind", "midi"}, {"pos", 0},
                          {"length", textproj::kWhole}};
        ops[1].opType = "note.insert";
        ops[1].payload = {{"clip", 1}, {"note", 1}, {"start", 0}, {"dur", textproj::kPPQ},
                          {"key", 60}, {"vel", 127}};
        return document.ops().submit(std::move(ops)).ok && document.synchronise();
    };
    const auto renderNote = [](ui::ProjectDocument &document) {
        std::array<float, 64 * 16> rendered{};
        std::array<float, 64> left{}, right{};
        float *outputs[]{left.data(), right.data()};
        engine::AudioIo io;
        io.out = outputs;
        io.numOut = 2;
        io.frames = 64;
        document.mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        document.mailbox().post(ui::TransportMailbox::Command::Play);
        for (int block = 0; block < 16; ++block) {
            io.streamTimeSamples = block * io.frames;
            document.process(io);
            std::copy(left.begin(), left.end(), rendered.begin() + block * io.frames);
        }
        document.mailbox().post(ui::TransportMailbox::Command::Stop);
        io.streamTimeSamples += io.frames;
        document.process(io);
        return rendered;
    };
    const auto wave = dir / "preset-embedded-source.wav";
    {
        std::array<float, 1024> samples{};
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<float>(.5 * std::sin(static_cast<double>(i) * .13));
        audio::WavWriter writer(wave, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    if (!prepareTrack(*source) || !source->loadSampleInstrument(track, wave, 17)) {
        check(false, ("build the OneShot preset source: " + source->error()).c_str());
        return;
    }
    const auto &model = source->session().model();
    const auto original = std::find_if(model.devices.begin(), model.devices.end(),
                                       [](const auto &row) { return row.name == "OneShot"; });
    auto *instance = original != model.devices.end() ? source->session().instanceFor(original->id) : nullptr;
    check(instance && instance->loaded(), "the preset source is a real OneShot");
    if (!instance)
        return;
    const auto deviceId = original->id;
    constexpr auto volume = "18";
    constexpr double setting = .375;
    using engine::ParamEventKind;
    check(source->parameterGesture(deviceId, volume, ParamEventKind::Begin, instance->getParam(volume).normalized) &&
              source->parameterGesture(deviceId, volume, ParamEventKind::Value, setting) &&
              source->parameterGesture(deviceId, volume, ParamEventKind::End, setting) &&
              instance->getParam(volume).normalized == setting,
          "the source OneShot's volume was changed through its authored parameter gesture");
    std::ifstream infoSchema(std::filesystem::path(__FILE__).parent_path().parent_path() / "docs/format/pending/info-text-1.41.sql");
    source->store().db().exec(std::string{std::istreambuf_iterator<char>(infoSchema), std::istreambuf_iterator<char>()});
    OpRequest info;
    info.opType = "info.setText";
    info.payload = {{"kind", "device"}, {"id", deviceId}, {"text", "Intro"}};
    check(source->ops().submit(info).ok && source->synchronise(), "SC-367: document the preset source");
    source->setParameterDemand(source.get(), {deviceId});
    source->tick(0);
    const auto feed = source->parameterFeed().current();
    check(feed != nullptr, "the document published a parameter feed for preset capture");
    if (!feed)
        return;
    const auto panel = std::find_if(feed->begin(), feed->end(), [&](const auto &device) { return device.id == deviceId; });
    check(panel != feed->end(), "the Device View has the exact preset source runtime");
    if (panel == feed->end())
        return;
    const auto library = dir / "Preset Test Library";
    std::filesystem::path saved;
    const auto sourceHead = OpJournal(source->store()).headSeq();
    if (!source->saveDevicePreset(*panel, library, "Portable OneShot", saved)) {
        check(false, ("save the OneShot preset: " + source->error()).c_str());
        return;
    }
    check(OpJournal(source->store()).headSeq() == sourceHead,
          "saving a library file creates no project Undo step");
    const auto listing = preset::list(library);
    const auto values = preset::read(saved);
    const preset::Identity identity{"internal", oneShot, {}};
    check(listing.size() == 1 && listing.front().path == saved && listing.front().deviceKey == preset::deviceKey(identity) &&
              values.device == identity && values.name == "Portable OneShot" && values.parameters.contains(volume) &&
              values.parameters.at(volume) == setting && values.state.contains("sample:1"),
          "the library file round-trips the OneShot identity, edited parameter and sample");
    const auto expectedAudio = renderNote(*source);
    check(std::any_of(expectedAudio.begin(), expectedAudio.end(), [](float v) { return std::abs(v) > .05f; }),
          "the source OneShot note is audible");
    source->release();
    source.reset();
    check(std::filesystem::remove(wave), "remove the original audio before loading the independent preset");

    auto target = ui::ProjectDocument::open(dir / "preset-target.adi", true, device::withBuiltinDevices(), error);
    const bool targetReady = target && prepareTrack(*target);
    check(targetReady, "a separate project with just the same MIDI note");
    if (!targetReady)
        return;
    const auto before = OpJournal(target->store()).headSeq();
    check(values.infoText == "Intro" && !target->store().db().tableExists("object_info"),
          "SC-367: the saved preset has Info Text and the receiving Set predates it");
    const auto loaded = target->loadDevicePreset(values, track, {});
    check(loaded != 0, "SC-367: an annotated preset loads even without Info Text support");
    if (loaded == 0) {
        check(false, ("load the saved OneShot preset: " + target->error()).c_str());
        return;
    }
    const auto samePreset = [&] {
        SQLite::Statement row(target->store().db(),
                              "SELECT d.preset_name,p.normalized_value FROM devices d JOIN plugin_params p "
                              "ON p.device_id=d.id WHERE d.id=? AND p.param_id=?");
        row.bind(1, loaded);
        row.bind(2, volume);
        const auto *runtime = target->session().instanceFor(loaded);
        const auto snapshot = target->view().current();
        const bool availableSample = std::any_of(snapshot->sampleSlots.begin(), snapshot->sampleSlots.end(),
            [&](const auto &slot) { return slot && slot->deviceId == loaded && !slot->empty && !slot->missing; });
        return row.executeStep() && row.getColumn(0).getString() == values.name && row.getColumn(1).getDouble() == setting &&
               runtime && runtime->loaded() && runtime->getParam(volume).normalized == setting && availableSample;
    };
    check(samePreset() && renderNote(*target) == expectedAudio,
          "the new project binds the authored preset and renders exactly the same note without its source file");
    const auto snapshot = target->view().current();
    const auto embedded = std::find_if(snapshot->sampleSlots.begin(), snapshot->sampleSlots.end(),
                                       [&](const auto &slot) { return slot && slot->deviceId == loaded && slot->slot == 1; });
    check(embedded != snapshot->sampleSlots.end() && !(*embedded)->mediaId && !(*embedded)->filePresent,
          "SC-291: a portable preset's sample has no source file to reveal");
    if (embedded != snapshot->sampleSlots.end()) {
        auto &waveforms = target->waveforms();
        waveforms.peaks(**embedded);
        for (int i = 0; i < 5000 && waveforms.delivered() == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto peaks = waveforms.peaks(**embedded);
        const auto span = peaks ? ui::peakSpan(*peaks, 0., 1024., 0) : std::nullopt;
        check(peaks && peaks->channels == 1 && peaks->frames == 1024 && peaks->sampleRate == 48000 &&
                  span && span->minimum < -.45f && span->maximum > .45f,
              "SC-291: the waveform worker draws the original audio embedded in the portable preset");
    }
    const auto pendingUndo = target->ops().nextUndo();
    check(pendingUndo && pendingUndo->label == "Load Device Preset" && target->ops().undo().ok &&
              target->synchronise() && OpJournal(target->store()).headSeq() == before && !samePreset(),
          "a single Undo removes the loaded preset and its device");
    check(target->ops().redo().ok && target->synchronise() && samePreset(),
          "a single Redo restores the stored parameters and embedded sample on that device");
    target->release();

    auto recall = ui::ProjectDocument::open(dir / "preset-hot-swap.adi", true, device::withBuiltinDevices(), error);
    if (!recall || !prepareTrack(*recall) || !recall->insertBuiltin(oneShot, track, {})) {
        check(false, "SC-285: a project with a fresh OneShot and a playable MIDI note");
        return;
    }
    const auto device = recall->store().db().execAndGet("SELECT MAX(id) FROM devices").getInt64();
    auto *const originalRuntime = recall->session().instanceFor(device);
    auto publication = recall->parameterFeed().current();
    const auto panelForRecall = std::find_if(publication->begin(), publication->end(),
                                            [&](const auto &entry) { return entry.id == device; });
    if (panelForRecall == publication->end() || !originalRuntime) {
        check(false, "SC-285: capture the fresh device's runtime and slot");
        recall->release();
        return;
    }
    const auto expected = *panelForRecall;
    const double untouched = originalRuntime->getParam(volume).normalized;
    automation::LaneSpec lane;
    lane.id = 1;
    lane.ownerKind = "device";
    lane.ownerId = device;
    lane.paramRef = volume;
    lane.paramName = "Volume";
    lane.enabled = false;
    check(recall->ops().submit(automation::createLane(lane)).ok && recall->synchronise(),
          "SC-285: the selected OneShot has authored automation");
    const auto recallHead = OpJournal(recall->store()).headSeq();
    const auto originalAudio = renderNote(*recall);
    const auto originalAutomation = [&] {
        const auto recallSnapshot = recall->view().current();
        const auto *row = recallSnapshot->findAutomationLane(lane.id);
        return row && row->ownerId == device && row->paramRef == lane.paramRef;
    };
    auto unsupported = values;
    unsupported.parameters.emplace("no-such-control", .5);
    check(recall->hotSwapPreset(expected, std::move(unsupported)) == 0 &&
              OpJournal(recall->store()).headSeq() == recallHead,
          "SC-285: incompatible preset parameters leave the live device and history unchanged");
    auto stale = expected;
    stale.chain = 0;
    check(!recall->hotSwapTarget(stale) && recall->hotSwapPreset(stale, values) == 0 &&
              OpJournal(recall->store()).headSeq() == recallHead,
          "SC-285: a stale captured chain cannot write to the device");
    if (recall->hotSwapPreset(expected, values) != device) {
        check(false, ("SC-285: apply a preset to the same instance: " + recall->error()).c_str());
        recall->release();
        return;
    }
    recall->tick(0);
    check(originalAutomation() && recall->session().instanceFor(device) == originalRuntime &&
              originalRuntime->getParam(volume).normalized == setting && renderNote(*recall) == expectedAudio,
          "SC-285: recall keeps the instance and its automation and plays the embedded sample");
    check(recall->ops().undo().ok && recall->synchronise(), "SC-285: undo preset recall once");
    recall->tick(1);
    SQLite::Statement param(recall->store().db(), "SELECT 1 FROM plugin_params WHERE device_id=? AND param_id=?");
    param.bind(1, device);
    param.bind(2, volume);
    SQLite::Statement sample(recall->store().db(), "SELECT 1 FROM plugin_state WHERE device_id=? AND stream_role='sample:1'");
    sample.bind(1, device);
    check(OpJournal(recall->store()).headSeq() == recallHead && originalAutomation() &&
              recall->session().instanceFor(device) == originalRuntime && !param.executeStep() && !sample.executeStep() &&
              originalRuntime->getParam(volume).normalized == untouched && renderNote(*recall) == originalAudio,
          "SC-285: one Undo restores the unrecorded parameter, empty sample and previous sound");
    check(recall->ops().redo().ok && recall->synchronise(), "SC-285: redo preset recall once");
    recall->tick(2);
    check(originalAutomation() && recall->session().instanceFor(device) == originalRuntime && renderNote(*recall) == expectedAudio,
          "SC-285: Redo restores the same instrument's recalled sound");
    recall->release();
}

// SC-298. Live 12 manual 23.2.2. Both settings start at the loaded sound.
void compareDeviceSettings(const std::filesystem::path &dir) {
    constexpr auto uid = "org.adidaw.builtin.utility";
    const auto *utility = findBuiltin(uid);
    if (!utility || !utility->available) return;
    using ui::DeviceCompare;
    const auto path = dir / "compare-device.adi";
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, device::withBuiltinDevices(), error);
    const bool ready = doc && doc->insertBuiltin(uid, 4, {});
    check(ready, "SC-298: one Utility to compare");
    if (!ready) return;
    const auto panel = [&] {
        doc->tick(0);
        const auto feed = doc->parameterFeed().current();
        for (const auto &data : *feed)
            if (data.track == 4 && data.uid == uid) return data;
        return ui::DevicePanelData{};
    };
    const auto id = panel().id;
    const auto gain = [&] {
        const auto *runtime = doc->session().instanceFor(id);
        return runtime ? runtime->getParam("11").normalized : -1.;
    };
    const auto setGain = [&](double value) {
        using engine::ParamEventKind;
        return doc->parameterGesture(id, "11", ParamEventKind::Begin, gain()) &&
               doc->parameterGesture(id, "11", ParamEventKind::Value, value) &&
               doc->parameterGesture(id, "11", ParamEventKind::End, value);
    };
    const auto at = [&](bool b, double value) {
        const auto shown = panel();
        return shown.id == id && shown.bankB == b && std::abs(gain() - value) < 1.e-6;
    };
    const auto change = [&] { return doc->compareDevice(panel(), DeviceCompare::Switch); };
    const auto original = gain();
    check(original >= 0. && setGain(.8125) && at(false, .8125), "SC-298: the first edit affects only A");
    const auto before = doc->ops().nextUndo();
    const auto old = panel();
    const bool switched = change();
    check(switched && at(true, original), "SC-298: switch to the original sound in B");
    if (!switched) return;
    check(!doc->compareDevice(old, DeviceCompare::Switch) && at(true, original),
          "SC-298: a stale Switch to B action cannot switch back to A");
    check(doc->ops().undo().ok && doc->synchronise() && at(false, .8125) && before && doc->ops().nextUndo() &&
              doc->ops().nextUndo()->txnId == before->txnId, "SC-298: one Undo restores A and its values");
    check(doc->ops().redo().ok && doc->synchronise() && at(true, original), "SC-298: Redo selects B again");
    check(setGain(.375) && change() && at(false, .8125) && change() && at(true, .375),
          "SC-298: both sides retain their own changes");
    check(doc->compareDevice(panel(), DeviceCompare::Copy) && at(true, .375) && setGain(.625) &&
              change() && at(false, .375), "SC-298: Copy B to A leaves B selected and editable");
    check(change() && at(true, .625), "SC-298: save while B is selected");
    DeviceCopy copied;
    const auto duplicateStartsHere = [&] {
        if (!doc->copyDevice(id, copied) || !doc->pasteDevice(copied, 5, {})) return false;
        const auto feed = doc->parameterFeed().current();
        for (const auto &data : *feed) {
            if (data.track != 5 || data.uid != uid || data.bankB) continue;
            const auto *other = doc->session().instanceFor(data.id);
            return other && std::abs(other->getParam("11").normalized - .625) < 1.e-6 &&
                   doc->compareDevice(data, DeviceCompare::Switch) &&
                   std::abs(other->getParam("11").normalized - .625) < 1.e-6;
        }
        return false;
    };
    check(duplicateStartsHere() && at(true, .625), "SC-298: both sides of a pasted device use only the active values");
    doc.reset();
    doc = ui::ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    check(doc && at(false, .625), "SC-298: reopen with the saved values as A");
    if (!doc) return;
    const auto saved = doc->ops().nextUndo();
    check(change() && at(true, .625) && saved && doc->ops().nextUndo() &&
              doc->ops().nextUndo()->txnId == saved->txnId, "SC-298: B starts equal, switching adds no empty Undo");
    automation::LaneSpec lane;
    lane.id = 1;
    lane.ownerKind = "device";
    lane.ownerId = id;
    lane.paramRef = "11";
    lane.paramName = "Gain";
    lane.defaultValue = .5;
    check(doc->ops().submit(automation::createLane(lane)).ok && doc->synchronise() &&
              !doc->session().overriddenLanes().contains(1), "SC-298: automation starts active");
    check(change() && doc->session().overriddenLanes().contains(1) && change() &&
              doc->session().overriddenLanes().contains(1) && doc->reenableAutomation(1) &&
              !doc->session().overriddenLanes().contains(1), "SC-298: returning to a bank does not re-enable automation");
}

void builtinDeviceControls(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "builtin-controls.adi", true, device::withBuiltinDevices(), error);
    check(document != nullptr, "SC-454: open a project with the built-in loader");
    if (!document) return;

    constexpr std::int64_t audioTrack = 4;
    for (const auto &builtin : builtinCatalog()) {
        const auto message = "SC-454: insert " + std::string(builtin.name);
        const auto target = builtin.instrument ? 0 : builtin.category == "MIDI Effects" ? 2 : audioTrack;
        check(document->insertBuiltin(std::string(builtin.uid), target, {}), message.c_str());
    }
    constexpr std::string_view eqUid = "org.adidaw.builtin.eq-eight";
    constexpr std::string_view shaperUid = "org.adidaw.builtin.adi-shaper";
    std::vector<std::int64_t> ids;
    std::int64_t eqId = 0;
    const auto identity = document->parameterFeed().current();
    for (const auto &device : *identity) {
        if (device.format != "internal" || !findBuiltin(device.uid)) continue;
        ids.push_back(device.id);
        if (device.uid == eqUid) eqId = device.id;
    }
    check(ids.size() == builtinCatalog().size() && eqId != 0, "SC-454: every catalog device has a Device View identity");

    document->setParameterDemand(document.get(), ids);
    document->tick(0);
    const auto initial = document->parameterFeed().current();
    for (const auto &device : *initial) {
        if (std::find(ids.begin(), ids.end(), device.id) == ids.end()) continue;
        const auto &declarations = device.declarations();
        const auto &records = device.parameters();
        const auto &entries = device.resolved.entries;
        const auto message = "SC-454: " + device.name + " shows its own controls in declaration order";
        check(device.available && !device.plugin && !device.resolved.configured && !device.resolved.showsConfigureHint &&
                  !declarations.empty() && records.size() == declarations.size() &&
                  std::equal(entries.begin(), entries.end(), records.begin(), records.end(),
                             [](const auto &entry, const auto &record) { return !entry.missing && entry.id == record.id; }) &&
                  std::equal(declarations.begin(), declarations.end(), records.begin(),
                             [](const auto &declaration, const auto &record) { return declaration.id == record.id; }),
              message.c_str());
        if (device.uid == eqUid || device.uid == shaperUid)
            check(entries.size() > panel::kDefaultLimit, "SC-454: the hosted parameter ceiling leaves built-ins intact");
        if (device.uid == eqUid) {
            const auto type = std::find_if(records.begin(), records.end(), [](const auto &record) { return record.id == "2"; });
            check(type != records.end() && type->shape == panel::Shape::Menu && type->choiceLabels.size() == 8 &&
                      type->choiceLabels[2] == "LowShelf" && type->choiceLabels[3] == "Peak",
                  "SC-454: EQ Eight's filter menu uses the device's named choices");
        }
    }
    if (eqId == 0) return;

    check(document->deviceAction("device.setPanel", {{"dev", eqId}, {"params", Payload::array()}}),
          "SC-454: save a legacy empty Configure list on EQ Eight");
    document->tick(0);
    const auto after = document->parameterFeed().current();
    const auto eq = std::find_if(after->begin(), after->end(), [eqId](const auto &device) { return device.id == eqId; });
    check(eq != after->end() && !eq->resolved.configured && !eq->resolved.showsConfigureHint &&
              eq->resolved.entries.size() > panel::kDefaultLimit,
          "SC-454: a saved Configure list cannot hide EQ Eight's controls");
#else
    (void)dir;
#endif
}

void builtinEqPairedGesture(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    using engine::ParameterPair;
    using engine::ParameterPairEvent;
    constexpr auto frequency = "13", gain = "14";
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "eq-pair.adi", true, device::withBuiltinDevices(), error);
    const bool inserted = document && document->insertBuiltin(std::string(kBuiltinEqUid), 4, {});
    check(inserted, "DEV-36: insert a canonical EQ for a graph gesture");
    if (!inserted) return;
    const auto publication = document->parameterFeed().current();
    const auto target = std::find_if(publication->begin(), publication->end(), [](const auto &entry) {
        return entry.uid == kBuiltinEqUid && entry.available;
    });
    auto *runtime = target == publication->end() ? nullptr : document->session().instanceFor(target->id);
    check(runtime != nullptr, "DEV-36: the graph gesture has a guarded EQ runtime");
    if (!runtime) return;

    const auto originalFrequency = runtime->getParam(frequency).normalized;
    const auto originalGain = runtime->getParam(gain).normalized;
    const ParameterPair stepped{{{frequency, .22}, {"12", .5}}};
    const ParameterPair invalid{{{frequency, .22}, {gain, 1.25}}};
    const ParameterPair duplicate{{{frequency, .22}, {frequency, .4}}};
    check(!runtime->supportsParameterPair(stepped) && !runtime->supportsParameterPair(duplicate) &&
              !runtime->setParameterPair(stepped) && !runtime->setParameterPair(duplicate) &&
              !runtime->setParameterPair(invalid) && runtime->getParam(frequency).normalized == originalFrequency &&
              runtime->getParam(gain).normalized == originalGain,
          "DEV-36: stepped, duplicate and invalid pair requests change neither EQ control");

    const ParameterPair input{{{frequency, originalFrequency}, {gain, originalGain}}};
    constexpr double draggedFrequency = .68, draggedGain = .81;
    const ParameterPair dragged{{{frequency, draggedFrequency}, {gain, draggedGain}}};
    std::shared_ptr<const gesture::OwnerToken> owner;
    const auto sendGesture = [&](ParameterPairEvent event, const ParameterPair &values) {
        return document->parameterPairGestureExpected(target->id, values, event, target->runtime, target->instance, owner);
    };
    const bool moved = sendGesture(ParameterPairEvent::Begin, input) && sendGesture(ParameterPairEvent::Value, dragged) &&
                       sendGesture(ParameterPairEvent::End, dragged);
    const auto valuesAre = [&](double expectedFrequency, double expectedGain) {
        const auto *live = document->session().instanceFor(target->id);
        return live && std::abs(live->getParam(frequency).normalized - expectedFrequency) < 1.e-6 &&
               std::abs(live->getParam(gain).normalized - expectedGain) < 1.e-6;
    };
    check(moved && valuesAre(draggedFrequency, draggedGain), "DEV-36: dragging the EQ node takes both values");
    if (!moved) return;
    const auto edit = document->ops().nextUndo();
    check(edit && edit->label == "EQ: EQ band", "DEV-36: the paired Undo label names the built-in EQ");
    const auto undone = document->ops().undo();
    document->tick(1);
    check(undone.ok && valuesAre(originalFrequency, originalGain),
          "DEV-36: one Undo restores both values of the EQ node");
#else
    (void)dir;
#endif
}

void builtinEqNameOnReopen(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    constexpr std::int64_t audioTrack = 4;
    const auto file = dir / "legacy-eq-name.adi";
    std::string error;
    auto legacy = ui::ProjectDocument::open(file, true, {}, error);
    check(legacy != nullptr, "DEV-36: create the legacy EQ project fixture");
    if (!legacy) return;

    const auto insert = [&](const std::string &name) {
        auto prepared = prepareBuiltinInsert(legacy->store(), kBuiltinEqUid, audioTrack);
        if (!prepared.ok) return std::int64_t{};
        for (auto &request : prepared.requests) {
            if (request.opType == "pluginRef.register") request.payload.at("row").at("name") = "EQ Eight";
            if (request.opType == "device.insert") request.payload.at("name") = name;
            request.label = "Insert EQ Eight";
        }
        return commitBuiltinInsert(legacy->store(), prepared).ok ? prepared.deviceId : std::int64_t{};
    };
    const auto legacyId = insert("EQ Eight");
    const auto customId = insert("Bass EQ");
    check(legacyId != 0 && customId != 0, "DEV-36: save old default and custom EQ names under the original UID");
    if (!legacyId || !customId) return;
    legacy.reset();

    auto document = ui::ProjectDocument::open(file, false, device::withBuiltinDevices(), error);
    check(document != nullptr, "DEV-36: reopen the legacy EQ project");
    if (!document) return;
    document->tick(0);
    const auto publication = document->parameterFeed().current();
    const auto shows = [&](std::int64_t id, std::string_view name) {
        return std::ranges::any_of(*publication, [&](const auto &panel) {
            return panel.id == id && panel.name == name && panel.uid == kBuiltinEqUid && panel.available && !panel.plugin;
        });
    };
    check(shows(legacyId, "EQ"), "DEV-36: the reopened built-in uses its EQ title and existing identity");
    check(shows(customId, "Bass EQ"), "DEV-36: the reopened built-in keeps its custom title");
    check(document->store().db().execAndGet("SELECT count(*) FROM devices WHERE name='EQ Eight'").getInt() == 1 &&
              document->store().db().execAndGet("SELECT count(*) FROM plugin_refs WHERE name='EQ Eight'").getInt() == 1,
          "DEV-36: reopening leaves the saved legacy rows untouched");
    check(document->insertBuiltin(std::string(kBuiltinEqUid), audioTrack, {}) &&
              document->store().db().execAndGet("SELECT count(*) FROM devices WHERE name='EQ'").getInt() == 1 &&
              document->ops().nextUndo() && document->ops().nextUndo()->label == "Insert EQ",
          "DEV-36: a new insertion uses EQ and can reuse the saved reference");
#else
    (void)dir;
#endif
}

// SC-668: a Defaults folder kept in a song's own folder gives that song its own device defaults, ahead of the
// User Library's, as in Live; with it removed the library's default applies again.
void songFolderDevicePresets(const std::filesystem::path &dir) {
    constexpr auto utilityUid = "org.adidaw.builtin.utility";
    constexpr auto utilityGain = "11";
    constexpr double libraryGain = .8125, songGain = .375;
    constexpr std::int64_t audioTrack = 4;
    using engine::ParamEventKind;
    const auto *utility = findBuiltin(utilityUid);
    if (!utility || !utility->available)
        return;
    const auto library = dir / "SC-668 Library";
    const auto folder = dir / "sc668-song";
    std::filesystem::create_directories(folder);
    const auto loader = device::withBuiltinDevices(test::knobsLoader("cutoff", "clap"));
    std::string error;
    auto source = ui::ProjectDocument::open(dir / "sc668-source.adi", true, loader, error);
    auto song = ui::ProjectDocument::open(folder / "song.adi", true, loader, error);
    check(source && song, "SC-668: a source project and a song in its own folder");
    if (!source || !song)
        return;
    const auto panelOn = [](ui::ProjectDocument &document, std::int64_t track) {
        const auto feed = document.parameterFeed().current();
        if (feed)
            for (const auto &data : *feed)
                if (data.track == track && data.uid == utilityUid)
                    return std::optional{data};
        return std::optional<ui::DevicePanelData>{};
    };
    const auto gainOf = [&](ui::ProjectDocument &document) {
        const auto panel = panelOn(document, audioTrack);
        const auto *instance = panel ? document.session().instanceFor(panel->id) : nullptr;
        return instance && instance->loaded() ? instance->getParam(utilityGain).normalized : -1.;
    };
    // The source is an existing v1 song. The destination registers its first Utility on load.
    source->store().db().exec("INSERT INTO plugin_refs(id, format, uid, version, name, subtype) "
                              "VALUES(91, 'internal', 'org.adidaw.builtin.utility', '1', 'Utility', 'effect');"
                              "INSERT INTO device_chains(id,track_id) VALUES(91,5);"
                              "INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(91,91,91,'Legacy Utility')");
    const auto stereoAt = [&](ui::ProjectDocument &document, double position) {
        const auto panel = panelOn(document, audioTrack);
        const auto *runtime = panel ? document.session().instanceFor(panel->id) : nullptr;
        if (!runtime) return false;
        SQLite::Statement query(document.store().db(),
            "SELECT normalized_value FROM plugin_params WHERE device_id=? AND param_id='3'");
        query.bind(1, panel->id);
        return query.executeStep() && std::abs(query.getColumn(0).getDouble() - position) < 1.e-6 &&
               std::abs(runtime->getParam("3").normalized - position) < 1.e-6 && runtime->paramText("3", position) == "Stereo";
    };
    // Save the Utility's default twice from the source: once into the song's folder, once into the library.
    const bool inserted = source->insertBuiltin(utilityUid, audioTrack, {});
    const auto saveAt = [&](double gain, const std::filesystem::path &root) {
        const auto panel = panelOn(*source, audioTrack);
        const auto *runtime = panel ? source->session().instanceFor(panel->id) : nullptr;
        if (!panel || !runtime ||
            !source->parameterGesture(panel->id, utilityGain, ParamEventKind::Begin, runtime->getParam(utilityGain).normalized) ||
            !source->parameterGesture(panel->id, utilityGain, ParamEventKind::Value, gain) ||
            !source->parameterGesture(panel->id, utilityGain, ParamEventKind::End, gain))
            return false;
        source->setParameterDemand(source.get(), {panel->id});
        source->tick(0);
        const auto edited = panelOn(*source, audioTrack);
        return edited && source->saveDefaultDevicePreset(*edited, root);
    };
    check(inserted && saveAt(songGain, folder) && saveAt(libraryGain, library),
          "SC-668: the Utility's default saved in the song's folder and in the User Library");
    const auto insertedGain = [&] {
        const bool ok = song->insertBuiltin(utilityUid, audioTrack, {});
        const double gain = gainOf(*song);
        check(ok && stereoAt(*song, 1./3), "SC-607: an old default preset recalls Stereo in a new song");
        const bool undone = ok && song->ops().undo().ok && song->synchronise();
        return undone ? gain : -1.;
    };
    song->devicePresetLibrary = [library] { return library; };
    check(std::abs(insertedGain() - songGain) < 1e-7, "SC-668: the song's own default comes ahead of the User Library's");
    song->devicePresetLibrary = {};
    check(std::abs(insertedGain() - songGain) < 1e-7, "SC-668: the song's own default applies with no User Library set");
    std::filesystem::remove_all(folder / "Defaults");
    song->devicePresetLibrary = [library] { return library; };
    check(std::abs(insertedGain() - libraryGain) < 1e-7, "SC-668: without it the User Library's default applies again");

    const auto saved = preset::readDefault(library, {"internal", utilityUid, {}});
    song->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype,version) "
                            "VALUES(91,'internal','org.adidaw.builtin.utility','Utility','effect','1')");
    check(saved && song->loadDevicePreset(*saved, audioTrack, {}) && stereoAt(*song, 1./3),
          "SC-607: the explicit v1 preset converts both state and subsequent parameter writes");
    song.reset();
    song = ui::ProjectDocument::open(folder / "song.adi", false, loader, error);
    check(song && stereoAt(*song, 1./3), "SC-607: Stereo survives a reopen after preset conversion");
    if (!song) return;
    const auto newer = panelOn(*song, audioTrack);
    const auto older = panelOn(*source, audioTrack);
    std::filesystem::path file;
    if (newer) {
        song->setParameterDemand(song.get(), {newer->id});
        song->tick(0);
    }
    const auto refreshed = panelOn(*song, audioTrack);
    const bool swapped = refreshed && older && song->saveDevicePreset(*refreshed, library, "New Stereo", file) &&
                         source->hotSwapPreset(*older, preset::read(file)) == older->id;
    source->tick(0);
    check(swapped && stereoAt(*source, 1.), "SC-607: Hot-Swap converts v2 Stereo back to v1");
    for (auto *document : {source.get(), song.get()}) {
        const bool legacy = document == source.get();
        const auto path = document->store().path();
        const auto target = dir / (legacy ? "from-v1.adi" : "from-v2.adi");
        auto copy = ui::ProjectDocument::open(target, true, loader, error, nullptr, path);
        check(copy && copy->insertBuiltin(utilityUid, 5, {}) &&
              copy->store().db().execAndGet("SELECT version FROM plugin_refs WHERE uid='org.adidaw.builtin.utility'").getInt()
                  == (legacy ? 1 : 2) &&
              copy->store().db().execAndGet("SELECT count(*) FROM extensions WHERE ns='org.adidaw.builtin.utility' "
                                           "AND key='parameter_version'").getInt() == (legacy ? 0 : 1),
              "SC-607: templates reuse the reference order and marker for later Utilities");
    }
}

void lowHighPreset(const std::filesystem::path &dir) {
    constexpr auto uid = "org.adidaw.builtin.auto-filter";
    const auto *info = findBuiltin(uid);
    if (!info || !info->available) return;
    std::string error;
    const auto loader = device::withBuiltinDevices(test::knobsLoader("cutoff", "clap"));
    const auto path = dir / "low-high.adi";
    auto song = ui::ProjectDocument::open(path, true, loader, error);
    check(song != nullptr, "SC-480: open an Auto Filter song");
    if (!song) return;
    const auto marked = [&] {
        return song->store().db().execAndGet("SELECT count(*) FROM extensions WHERE key='low_high'").getInt() == 1;
    };
    preset::Preset old;
    old.device = {"internal", uid, {}};
    old.deviceName = "Auto Filter";
    old.parameters = {{"1", 1.}};
    const auto id = song->loadDevicePreset(old, 4, {});
    const auto matches = [&](double type) {
        const auto *runtime = song->session().instanceFor(id);
        return runtime && std::abs(runtime->getParam("1").normalized - type) < 1.e-6;
    };
    check(id && matches(.9) && !marked(), "SC-480: a parameter-only old Vowel preset stays on Vowel");
    if (!id) return;
    using engine::ParamEventKind;
    const auto move = [&](const char *param, double position) {
        const auto *runtime = song->session().instanceFor(id);
        const bool moved = runtime && song->parameterGesture(id, param, ParamEventKind::Begin, runtime->getParam(param).normalized) &&
            song->parameterGesture(id, param, ParamEventKind::Value, position) &&
            song->parameterGesture(id, param, ParamEventKind::End, position);
        song->tick(0);
        return moved;
    };
    check(move("1", 1.) && matches(1.) && marked(), "SC-480: choosing Low + High marks the song");
    check(move("3", .8) && move("43", .25), "SC-480: independently move the high and low cutoffs");
    const bool captured = song->capturePluginState(id);
    check(captured, ("SC-480: capture both cutoffs. " + song->error()).c_str());
    song->setParameterDemand(song.get(), {id});
    song->tick(0);
    const auto feed = song->parameterFeed().current();
    std::filesystem::path file;
    bool saved = false;
    if (feed)
        for (const auto &panel : *feed)
            if (panel.id == id) saved = song->saveDevicePreset(panel, dir / "filter-library", "Both", file);
    check(saved, ("SC-480: save the combined preset. " + song->error()).c_str());
    song.reset();
    song = ui::ProjectDocument::open(path, false, loader, error);
    check(song && matches(1.) && marked(), "SC-480: both cuts reopen on the same device");
    if (!song || !saved) return;
    const auto other = song->loadDevicePreset(preset::read(file), 4, {});
    const auto *loaded = song->session().instanceFor(other);
    check(loaded && loaded->getParam("1").normalized == 1. &&
              std::abs(loaded->getParam("3").normalized - .8) < 1.e-6 &&
              std::abs(loaded->getParam("43").normalized - .25) < 1.e-6,
          "SC-480: the combined preset restores both cutoffs and the new Type");
    check(move("1", .9), "SC-480: start recording from Vowel");
    song->prepare(48000, 64);
    if (!song->startRecording(0, 0, false)) {
        check(false, "SC-480: start Arrangement Record");
        return;
    }
    std::array<float,64> left{}, right{};
    float* outputs[]{left.data(),right.data()};
    engine::AudioIo io;
    io.out = outputs; io.numOut = 2; io.frames = 64;
    const auto record = [&](const char* param, double value) {
        song->process(io);
        const auto* instance = song->session().instanceFor(id);
        if (!instance || !song->parameterGesture(id, param, ParamEventKind::Begin, instance->getParam(param).normalized) ||
            !song->parameterGesture(id, param, ParamEventKind::Value, value)) return false;
        song->process(io);
        return song->parameterGesture(id, param, ParamEventKind::End, value);
    };
    const auto wrote = [&](const char* param, double expected, bool expanded = false) {
        SQLite::Statement lane(song->store().db(), "SELECT id FROM automation_lanes WHERE owner_kind='device' "
                                                  "AND owner_id=? AND param_ref=?");
        lane.bind(1,id); lane.bind(2,param);
        if (!lane.executeStep()) return false;
        const auto laneId = lane.getColumn(0).getInt64();
        SQLite::Statement scale(song->store().db(), "SELECT 1 FROM extensions WHERE scope_kind='automation_lane' "
                                                   "AND scope_id=? AND key='type_11'");
        scale.bind(1,laneId);
        if (scale.executeStep() != expanded) return false;
        const auto bytes = song->store().getAutomationData(laneId,{});
        if (!bytes) return false;
        const StreamReader<AutomationPoint> points(*bytes,FourCC::Automation);
        for (std::uint32_t i = 0; i < points.count(); ++i)
            if (const auto point = points.at(i); point && std::abs(point->value - expected) < 1.e-6) return true;
        return false;
    };
    check(record("1",.6) && wrote("1",6./9), "SC-480: record Comb in a ten-choice lane");
    check(record("1",1.) && wrote("1",1.,true) && wrote("1",.6,true),
          "SC-480: recording Low + High promotes the earlier Comb point");
    check(record("3",.7) && record("43",.3) && wrote("3",.7) && wrote("43",.3),
          "SC-480: record the two cutoffs in separate lanes");
    song->stopRecording();
}

void chainFilterTypes(const std::filesystem::path &dir) {
    if (const auto *info = findBuiltin("org.adidaw.builtin.auto-filter"); !info || !info->available) return;
    const auto path = dir / "rack-filters.adi";
    std::string error;
    auto song = ui::ProjectDocument::open(path, true, device::withBuiltinDevices(), error);
    if (!song) { check(false, "SC-480: open the rack source"); return; }
    song->store().db().exec(
        "INSERT INTO device_chains(id,track_id) VALUES(70,4);"
        "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(80,70,'FX',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id,name) VALUES(71,80,'Filters');"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype,version) VALUES"
        "(90,'internal','org.adidaw.builtin.auto-filter','Auto Filter','effect','2');"
        "INSERT INTO devices(id,chain_id,plugin_ref_id,ord,name) VALUES"
        "(81,71,90,0,'Both'),(82,71,90,1,'Old'),(83,71,90,2,'New');"
        "INSERT INTO plugin_params(device_id,param_id,normalized_value,real_value) VALUES"
        "(81,'1',1,10),(82,'1',1,NULL),(82,'43',.4,NULL),(83,'1',.9,9);"
        "INSERT INTO extensions(ns,key,criticality) VALUES('org.adidaw.builtin.auto-filter','low_high','essential');");
    song.reset();
    song = ui::ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    if (!song) { check(false, "SC-480: reopen the rack source"); return; }
    auto snapshot = preset::captureChain(song->store(), song->session().model(), 80, 71);
    snapshot.name = "Dormant";
    const auto file = preset::write(dir / "filter-racks", snapshot);
    song.reset();
    auto target = ui::ProjectDocument::open(dir / "filter-recall.adi", true, device::withBuiltinDevices(), error);
    if (!target) { check(false, "SC-480: open the rack destination"); return; }
    const auto rack = target->loadDevicePreset(preset::read(file), 4, {});
    SQLite::Statement choices(target->store().db(),
        "SELECT p.real_value FROM devices d JOIN plugin_params p ON p.device_id=d.id "
        "JOIN device_chains c ON c.id=d.chain_id WHERE c.parent_device_id=? AND p.param_id='1' ORDER BY d.ord");
    choices.bind(1,rack);
    check(rack && choices.executeStep() && choices.getColumn(0).getInt()==10 &&
          choices.executeStep() && choices.getColumn(0).getInt()==9 &&
          choices.executeStep() && choices.getColumn(0).getInt()==9,
          ("SC-480: dormant rack presets distinguish Low + High and both Vowel encodings. " + target->error()).c_str());
}

// SC-480. Compare keeps the Type of each side, Low + High included.
void compareFilterTypes(const std::filesystem::path &dir) {
    constexpr auto uid = "org.adidaw.builtin.auto-filter";
    if (const auto *info = findBuiltin(uid); !info || !info->available) return;
    using ui::DeviceCompare;
    const auto path = dir / "compare-filter.adi";
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, device::withBuiltinDevices(), error);
    const bool ready = doc && doc->insertBuiltin(uid, 4, {});
    check(ready, "SC-480: one Auto Filter to compare");
    if (!ready) return;
    const auto panel = [&] {
        doc->tick(0);
        const auto feed = doc->parameterFeed().current();
        for (const auto &data : *feed)
            if (data.track == 4 && data.uid == uid) return data;
        return ui::DevicePanelData{};
    };
    auto id = panel().id;
    const auto type = [&] {
        const auto *runtime = doc->session().instanceFor(id);
        return runtime ? runtime->getParam("1").normalized : -1.;
    };
    const auto choose = [&](double value) {
        using engine::ParamEventKind;
        return doc->parameterGesture(id, "1", ParamEventKind::Begin, type()) &&
               doc->parameterGesture(id, "1", ParamEventKind::Value, value) &&
               doc->parameterGesture(id, "1", ParamEventKind::End, value);
    };
    const auto at = [&](bool b, double value) {
        const auto shown = panel();
        return shown.id == id && shown.bankB == b && std::abs(type() - value) < 1.e-6;
    };
    const auto saved = [&](double real) {
        SQLite::Statement row(doc->store().db(), "SELECT real_value FROM plugin_params WHERE device_id=? AND param_id='1'");
        row.bind(1, id);
        return row.executeStep() && !row.isColumnNull(0) && std::abs(row.getColumn(0).getDouble() - real) < 1.e-6;
    };
    const auto marked = [&] {
        return doc->store().db().execAndGet("SELECT count(*) FROM extensions WHERE key='low_high'").getInt() == 1;
    };
    const auto change = [&] { return doc->compareDevice(panel(), DeviceCompare::Switch); };
    check(choose(.9) && at(false, .9) && change() && choose(.6) && at(true, .6),
          "SC-480: Vowel in A and Comb in B");
    check(change() && at(false, .9) && saved(9), "SC-480: switching to A restores Vowel, not NotchLP");
    check(change() && at(true, .6) && saved(6), "SC-480: switching to B restores Comb, not DJ");
    check(choose(1.) && at(true, 1.) && marked(), "SC-480: Low + High in B marks the song");
    check(change() && at(false, .9) && change() && at(true, 1.) && saved(10) && marked(),
          "SC-480: Low + High comes back in B with its mark");
    doc.reset();
    doc = ui::ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    check(doc && at(false, 1.) && marked(), "SC-480: the compared Low + High reopens as saved");
    if (!doc) return;
    // An older song stores Vowel as normalized 1 with no real value.
    doc.reset();
    const auto older = dir / "compare-filter-older.adi";
    doc = ui::ProjectDocument::open(older, true, device::withBuiltinDevices(), error);
    check(doc && doc->insertBuiltin(uid, 4, {}), "SC-480: one Auto Filter in an older song");
    if (!doc) return;
    id = panel().id;
    check(choose(.9) && saved(9), "SC-480: Vowel in the older song");
    {
        SQLite::Statement old(doc->store().db(),
            "UPDATE plugin_params SET normalized_value=1,real_value=NULL WHERE device_id=? AND param_id='1'");
        old.bind(1, id);
        check(old.exec() == 1, "SC-480: store the Type as an older song does");
    }
    doc.reset();
    doc = ui::ProjectDocument::open(older, false, device::withBuiltinDevices(), error);
    check(doc && at(false, .9), "SC-480: the older Vowel opens as Vowel");
    if (!doc) return;
    check(change() && choose(.6) && at(true, .6) && change() && at(false, .9) && saved(9),
          "SC-480: Compare keeps the older Vowel, not Low + High");
}

void chainUtilityChannels(const std::filesystem::path &dir) {
    constexpr auto uid = "org.adidaw.builtin.utility";
    if (const auto *info = findBuiltin(uid); !info || !info->available) return;
    const auto file = dir / "rack-utility.adi";
    const auto library = dir / "Utility Chains";
    std::string error;
    auto source = ui::ProjectDocument::open(file, true, device::withBuiltinDevices(), error);
    if (!source) { check(false, "SC-308: open a rack with Utility"); return; }
    source->store().db().exec(
        "INSERT INTO device_chains(id,track_id) VALUES(70,4);"
        "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(80,70,'FX',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id,name) VALUES(71,80,'Modes');"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype,version) VALUES"
        "(90,'internal','org.adidaw.builtin.utility','Utility','effect','2');"
        "INSERT INTO devices(id,chain_id,plugin_ref_id,ord,name) VALUES"
        "(81,71,90,0,'Left'),(82,71,90,1,'Stereo'),(83,71,90,2,'Right'),(84,71,90,3,'Swap');"
        "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES"
        "(81,'3',0),(82,'3',1./3),(83,'3',2./3),(84,'3',1);");
    source.reset();
    source = ui::ProjectDocument::open(file, false, device::withBuiltinDevices(), error);
    if (!source) { check(false, "SC-308: reopen Utility modes"); return; }
    source->tick(0);
    const auto panels = source->parameterFeed().current();
    const auto rack = std::ranges::find(*panels, 80, &ui::DevicePanelData::id);
    std::filesystem::path saved;
    const bool wrote = rack!=panels->end() && source->saveChainPreset(*rack,71,library,"Modes",saved);
    check(wrote, ("SC-308: save the four Utility modes. " + source->error()).c_str());
    if (!wrote) return;
    const auto values = preset::read(saved);
    auto target = ui::ProjectDocument::open(dir / "utility-recall.adi", true, device::withBuiltinDevices(), error);
    if (!target) { check(false, "SC-308: open the preset destination"); return; }
    target->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype,version) "
                              "VALUES(91,'internal','org.adidaw.builtin.utility','Utility','effect','1')");
    const auto loaded = target->loadDevicePreset(values, 4, {});
    check(loaded && target->store().db().execAndGet("SELECT version FROM plugin_refs WHERE id=91").getString() == "2",
          "DF-E129: the first Utility in a chain upgrades its unused ref for every following device");
    check(loaded!=0, ("SC-308: load Utility chain. " + target->error()).c_str());
    if (!loaded) return;
    SQLite::Statement modes(target->store().db(),
        "SELECT p.normalized_value FROM devices d JOIN plugin_params p ON d.id=p.device_id "
        "JOIN device_chains c ON c.id=d.chain_id WHERE c.parent_device_id=? AND p.param_id='3' ORDER BY d.ord,d.id");
    modes.bind(1, loaded);
    for (int mode = 0; mode < 4; ++mode)
        check(modes.executeStep() && std::abs(modes.getColumn(0).getDouble()-static_cast<double>(mode)/3.) < 1.e-6,
              ("SC-308: Utility v2 preserves Channel mode " + std::to_string(mode)).c_str());
}

void rackChainPresets(const std::filesystem::path &dir) {
    using ui::ProjectDocument;
    const auto path = dir / "rack-source.adi";
    const auto library = dir / "Chain Library";
    std::string error;
    auto source = ProjectDocument::open(path, true, {}, error);
    if (!source) { check(false, "SC-308: open the source project"); return; }
    source->store().db().exec(
        "INSERT INTO device_chains(id,track_id) VALUES(70,4);"
        "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(80,70,'FX',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id,name,vel_zone,soloed) VALUES(71,80,'Return',X'0C701040',1);"
        "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES(81,71,'Parallel',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id,name) VALUES(72,81,'Inner');"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(90,'clap','test.chain','Gain','effect');"
        "INSERT INTO devices(id,chain_id,plugin_ref_id,ord,name,enabled) VALUES"
        "(82,72,90,0,'Inside',0),(83,71,90,1,'After',1);"
        "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(82,'gain',0.625);"
        "INSERT INTO device_panels(device_id) VALUES(82);"
        "INSERT INTO device_panel_params(device_id,ord,param_id) VALUES(82,0,'gain');"
        "INSERT INTO device_expression_routes(device_id,route) VALUES(82,'plain');");
    source.reset();
    source = ProjectDocument::open(path, false, {}, error);
    if (!source) { check(false, "SC-308: reopen a nested rack"); return; }
    auto &origin = source->store().db();
    if (!origin.tableExists("object_info")) {
        std::ifstream schema(std::filesystem::path(__FILE__).parent_path().parent_path() /
                             "docs/format/pending/info-text-1.41.sql");
        origin.exec(std::string{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()});
    }
    origin.exec("INSERT INTO object_info(kind,chain_id,text) VALUES('chain',72,'Inner chain');"
                "INSERT INTO object_info(kind,device_id,text) VALUES('device',82,'Inside gain'),('device',83,'After gain');");
    source->tick(0);
    const auto feed = source->parameterFeed().current();
    const auto rack = std::ranges::find(*feed, 80, &ui::DevicePanelData::id);
    std::filesystem::path saved;
    const auto head = OpJournal(source->store()).headSeq();
    // This build may leave all children dormant. Exercise a live child inside
    // the nested rack and a dormant sibling in the very same capture.
    SilentStateKnobs live;
    live.patch = 93;
    const auto snapshot = preset::captureChain(source->store(), source->session().model(), 80, 71,
        [&](std::int64_t id, preset::Preset &child) {
            if (id!=82) return false;
            const auto patch = live.saveState("chunk");
            child.state["chunk"] = {static_cast<std::byte>(patch.at(0))};
            child.parameters["gain"] = .875;
            return true;
        });
    const auto &inside = snapshot.chains.at(0).devices.at(0).preset.chains.at(0).devices.at(0).preset;
    check(inside.state.contains("chunk") && inside.state.at("chunk")==std::vector{std::byte{93}} &&
              inside.parameters.at("gain")==.875 && inside.panel && inside.panel->at(0)=="gain" &&
              snapshot.chains.at(0).devices.at(1).preset.state.empty(),
          "SC-308: a live child supplies its current patch and controls without changing its sibling or panel");
    const bool wrote = rack != feed->end() && !source->saveChainPreset(*rack, 72, library, "Wrong", saved) &&
                       source->saveChainPreset(*rack, 71, library, "Wet", saved);
    check(wrote && preset::list(library).size() == 1 && OpJournal(source->store()).headSeq() == head,
          "SC-308: only the rack's own chain can be saved, with no edit to the song");
    if (!wrote) return;
    source.reset();
    auto target = ProjectDocument::open(dir / "rack-destination.adi", true, {}, error);
    if (!target) { check(false, "SC-308: open the destination project"); return; }
    auto &db = target->store().db();
    const auto before = OpJournal(target->store()).headSeq();
    const auto values = preset::read(saved);
    const auto &children = values.chains.at(0).devices;
    check(children.at(0).preset.chains.at(0).devices.at(0).preset.infoText == "Inside gain" &&
              children.at(1).preset.infoText == "After gain",
          "SC-308: the file retains each nested device note even when loading into a plain project");
    check(!target->loadDevicePreset(values, 4, {}) && OpJournal(target->store()).headSeq() == before &&
              db.execAndGet("SELECT count(*) FROM devices").getInt() == 0,
          "SC-308: a missing nested plug-in refuses the whole load without creating an empty rack");
    target->resolvePresetPlugin = [](const preset::Identity &identity, bool) -> std::optional<rows::PluginRef> {
        if (identity.format != "clap" || identity.uid != "test.chain") return {};
        rows::PluginRef ref;
        ref.format = identity.format; ref.uid = identity.uid; ref.name = "Gain"; ref.subtype = "effect";
        return ref;
    };
    const bool plain = !db.tableExists("object_info");
    const auto other = target->loadDevicePreset(values, 4, {});
    check(other && (!plain || !db.tableExists("object_info")),
          "SC-308: a plain project loads the devices without adding Info Text storage");
    const auto intact = [&] {
        return db.execAndGet("SELECT count(*) FROM device_chains c JOIN devices r ON c.id=r.chain_id "
            "JOIN device_chains inner_c ON inner_c.parent_device_id=r.id JOIN devices d ON d.chain_id=inner_c.id "
            "JOIN plugin_params p ON p.device_id=d.id JOIN device_panel_params panel ON panel.device_id=d.id "
            "JOIN device_expression_routes e ON e.device_id=d.id JOIN devices tail ON tail.chain_id=c.id "
            "WHERE c.name='Return' AND c.soloed=1 AND c.vel_zone=X'0C701040' AND r.name='Parallel' AND r.is_rack=1 "
            "AND d.name='Inside' AND d.enabled=0 AND p.normalized_value=0.625 AND panel.param_id='gain' "
            "AND e.route='plain' AND tail.name='After' AND tail.ord>r.ord AND tail.plugin_ref_id=d.plugin_ref_id").getInt();
    };
    check(other && other != 80 && intact() == 1, "SC-308: another song recalls nested chains and their ordered devices");
    if (!other) return;
    check(target->ops().undo().ok && target->synchronise() && OpJournal(target->store()).headSeq() == before &&
              db.execAndGet("SELECT count(*) FROM plugin_refs WHERE uid='test.chain'").getInt() == 0 &&
              target->ops().redo().ok && target->synchronise() && intact() == 1,
          "SC-308: the rack, chain, referenced devices and settings undo and redo in one step");
    check(target->loadDevicePreset(values, 4, other) == other && intact() == 2 &&
              target->ops().undo().ok && target->synchronise() && intact() == 1,
          "SC-308: load into the selected matching rack as a second chain with fresh IDs");
}

void trackRackDefaults(const std::filesystem::path &dir) {
    const auto library = dir / "rack-track-library";
    const auto file = dir / "rack-track-source.adi";
    std::string error;
    auto source = ui::ProjectDocument::open(file, true, {}, error);
    if (!source) { check(false, "SC-281: open a rack track"); return; }
    source->store().db().exec(
        "INSERT INTO device_chains(id,track_id) VALUES(70,4),(71,2);"
        "INSERT INTO devices(id,chain_id,ord,name,is_rack,rack_kind,enabled) VALUES"
        "(80,70,0,'Parallel',1,'audio_effect',0),(81,71,0,'Notes',1,'midi_effect',1),"
        "(82,71,1,'Layered',1,'instrument',1);"
        "INSERT INTO device_chains(id,parent_device_id,ord,name,muted,key_zone) VALUES"
        "(72,80,1,'Wet',1,NULL),(73,80,0,'Dry',0,NULL),(74,82,0,'Keys',0,X'107F107F');"
        "INSERT INTO devices(id,chain_id,name,is_rack,rack_kind) VALUES"
        "(83,74,'Kit',1,'drum'),(84,72,'Inner',1,'audio_effect');"
        "INSERT INTO device_chains(id,parent_device_id,name) VALUES(75,84,'Room');"
        "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(90,'clap','test.fx','Gain','effect');"
        "INSERT INTO devices(id,chain_id,plugin_ref_id,name) VALUES(85,75,90,'Room Gain'),(86,73,90,'Dry Gain');"
        "INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(85,'gain',0.625),(86,'gain',0.25);");
    source.reset();
    source = ui::ProjectDocument::open(file, false, {}, error);
    if (!source) { check(false, "SC-281: reopen source racks"); return; }
    source->devicePresetLibrary = [library] { return library; };
    source->tick(0);
    const bool audio = source->saveTrackDefault(4);
    check(audio, ("SC-281: save all parallel chains in an audio track default. " + source->error()).c_str());
    const bool midi = source->saveTrackDefault(2);
    check(midi, ("SC-307: save MIDI Effect, Instrument and Drum racks. " + source->error()).c_str());
    if (!audio || !midi) return;
    source.reset();
    auto target = ui::ProjectDocument::open(dir / "rack-track-target.adi", true, {}, error);
    if (!target) { check(false, "SC-281: open a destination for rack tracks"); return; }
    target->devicePresetLibrary = [library] { return library; };
    auto &db = target->store().db();
    const auto insert = [&](std::int64_t id, bool isMidi) {
        auto edit = ui::insertTrack(target->view().current()->tracks, 4, isMidi, nullptr, id);
        const auto result = target->submitNewTrack(std::move(edit.ops));
        if (!result && id!=40) std::printf("SC-281: %s\n", result.error.c_str());
        return result.ok && target->synchronise();
    };
    check(!insert(40,false) && !target->view().current()->findTrack(40) &&
              db.execAndGet("SELECT count(*) FROM devices").getInt()==0,
          "SC-281: a missing plug-in inside a rack refuses the complete track");
    target->resolvePresetPlugin = [](const preset::Identity &key, bool) -> std::optional<rows::PluginRef> {
        if (key.format!="clap" || key.uid!="test.fx") return {};
        rows::PluginRef ref;
        ref.format=key.format; ref.uid=key.uid; ref.name="Gain"; ref.subtype="effect";
        return ref;
    };
    const auto intact = [&] {
        return db.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON d.chain_id=c.id "
                             "JOIN devices parent ON c.parent_device_id=parent.id JOIN plugin_params p ON p.device_id=d.id "
                             "WHERE (parent.name='Parallel' AND parent.enabled=0 AND c.ord=0 AND c.name='Dry' AND p.normalized_value=0.25) "
                             "OR (parent.name='Inner' AND c.name='Room' AND p.normalized_value=0.625)").getInt()==2 &&
               db.execAndGet("SELECT count(*) FROM device_chains WHERE name='Wet' AND muted=1 AND ord=1").getInt()==1 &&
               db.execAndGet("SELECT count(*) FROM plugin_refs WHERE uid='test.fx'").getInt()==1;
    };
    check(insert(41,false) && intact(), "SC-281: restore parallel order, mute, nested settings and a shared plug-in reference");
    check(target->ops().undo().ok && target->synchronise() && !target->view().current()->findTrack(41) &&
              db.execAndGet("SELECT count(*) FROM devices").getInt()==0 &&
              target->ops().redo().ok && target->synchronise() && intact(),
          "SC-281: one Undo and Redo includes the whole rack and its devices");
    check(insert(42,true) &&
              db.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON d.chain_id=c.id "
                            "WHERE c.track_id=42 AND ((d.rack_kind='midi_effect' AND d.ord=0) "
                            "OR (d.rack_kind='instrument' AND d.ord=1))").getInt()==2 &&
              db.execAndGet("SELECT count(*) FROM devices d JOIN device_chains c ON d.chain_id=c.id "
                            "WHERE d.rack_kind='drum' AND c.name='Keys' AND c.key_zone=X'107F107F'").getInt()==1,
          "SC-307: a new MIDI track restores the empty racks, nested kit and key zone");
}

void trackDefaults(const std::filesystem::path &dir) {
    constexpr auto utility = "org.adidaw.builtin.utility";
    if (const auto *info = findBuiltin(utility); !info || !info->available) return;
    const auto library = dir / "track-library";
    const auto folder = dir / "track-default-target";
    std::filesystem::create_directories(folder);
    std::string why;
    auto source = ui::ProjectDocument::open(dir / "track-default-source.adi", true, device::withBuiltinDevices(), why);
    auto target = ui::ProjectDocument::open(folder / "song.adi", true, device::withBuiltinDevices(), why);
    if (!source || !target) { check(false, "SC-281: open track default projects"); return; }
    source->devicePresetLibrary = target->devicePresetLibrary = [library] { return library; };
    check(source->insertBuiltin(utility, 4, {}) && source->insertBuiltin(utility, 4, {}),
          "SC-281: two devices sharing one identity on the source track");
    const auto panels = source->parameterFeed().current();
    if (panels->size() < 2) { check(false, "SC-281: both devices available"); return; }
    const auto first = panels->front().id;
    auto *runtime = source->session().instanceFor(first);
    using engine::ParamEventKind;
    check(runtime && source->parameterGesture(first, "11", ParamEventKind::Begin, runtime->getParam("11").normalized) &&
              source->parameterGesture(first, "11", ParamEventKind::Value, .8125) &&
              source->parameterGesture(first, "11", ParamEventKind::End, .8125),
          "SC-281: change only the first device");
    source->tick(0);
    const auto before = OpJournal(source->store()).headSeq();
    const bool saved = source->saveTrackDefault(4);
    check(saved && OpJournal(source->store()).headSeq() == before,
          ("SC-281: saving the track leaves the source untouched: " + source->error()).c_str());
    if (!saved) return;
    auto &db = target->store().db();
    const auto insert = [&](std::int64_t id) {
        auto edit = ui::insertTrack(target->view().current()->tracks, 4, false, nullptr, id);
        const auto result = target->submitNewTrack(std::move(edit.ops));
        if (!result && id != 42) std::printf("SC-281: %s\n", result.error.c_str());
        return result.ok && target->synchronise();
    };
    const auto count = [&] { return db.execAndGet("SELECT count(*) FROM devices").getInt(); };
    const auto hasSetting = [&] {
        const auto id = db.execAndGet("SELECT coalesce(min(id),0) FROM devices").getInt64();
        const auto *instance = target->session().instanceFor(id);
        return instance && std::abs(instance->getParam("11").normalized - .8125) < 1e-7;
    };
    check(insert(40) && count() == 2 && hasSetting(), "SC-281: a new audio track gets the saved chain and settings");
    check(target->ops().undo().ok && target->synchronise() && !target->view().current()->findTrack(40) && count() == 0,
          "SC-281: one Undo removes the track and both devices");
    preset::writeTrackDefault(folder, false, {});
    check(target->ops().redo().ok && target->synchronise() && count() == 2 && hasSetting(),
          "SC-281: Redo uses the captured chain even after defaults change");
    check(insert(41) && count() == 2, "SC-281: an empty song default overrides the User Library");
    preset::Preset unavailable;
    unavailable.name = unavailable.deviceName = "Unavailable";
    unavailable.device = {"clap", "org.adi.test.absent", {}};
    preset::writeTrackDefault(folder, false, {{unavailable, true}});
    check(!insert(42) && !target->view().current()->findTrack(42) && count() == 2,
          "SC-281: a failed default leaves no partial track");
}

void deviceDefaultPresets(const std::filesystem::path &dir) {
    constexpr auto utilityUid = "org.adidaw.builtin.utility";
    constexpr auto utilityGain = "11";
    constexpr double savedGain = .8125, explicitGain = .375;
    constexpr std::int64_t audioTrack = 4, otherAudioTrack = 5;
    using engine::ParamEventKind;

    const auto library = dir / "Device Defaults Library";
    const auto loader = device::withBuiltinDevices(test::knobsLoader("cutoff", "clap"));
    std::string error;
    auto source = ui::ProjectDocument::open(dir / "default-preset-source.adi", true, loader, error);
    auto target = ui::ProjectDocument::open(dir / "default-preset-target.adi", true, loader, error);
    check(source && target, "SC-299: two projects for defaults shared through the User Library");
    if (!source || !target)
        return;
    target->devicePresetLibrary = [library] { return library; };

    const auto panelOn = [](ui::ProjectDocument &document, std::int64_t track, std::string_view uid) {
        const auto feed = document.parameterFeed().current();
        if (feed)
            for (const auto &data : *feed)
                if (data.track == track && data.uid == uid)
                    return std::optional{data};
        return std::optional<ui::DevicePanelData>{};
    };
    const auto head = [](ui::ProjectDocument &document) { return OpJournal(document.store()).headSeq(); };
    const auto hasGain = [](ui::ProjectDocument &document, std::int64_t id, double expected) {
        SQLite::Statement value(document.store().db(),
                                "SELECT normalized_value FROM plugin_params WHERE device_id=? AND param_id=?");
        value.bind(1, id);
        value.bind(2, utilityGain);
        const auto *instance = document.session().instanceFor(id);
        return value.executeStep() && std::abs(value.getColumn(0).getDouble() - expected) < 1e-7 &&
               instance && instance->loaded() && std::abs(instance->getParam(utilityGain).normalized - expected) < 1e-7;
    };

    if (const auto *utility = findBuiltin(utilityUid); utility && utility->available) {
        const bool inserted = source->insertBuiltin(utilityUid, audioTrack, {});
        const auto original = panelOn(*source, audioTrack, utilityUid);
        const auto *runtime = original ? source->session().instanceFor(original->id) : nullptr;
        if (!inserted || !original || !runtime) {
            check(false, "SC-299: load the real Utility in the source project");
        } else {
            check(source->parameterGesture(original->id, utilityGain, ParamEventKind::Begin,
                                           runtime->getParam(utilityGain).normalized) &&
                      source->parameterGesture(original->id, utilityGain, ParamEventKind::Value, savedGain) &&
                      source->parameterGesture(original->id, utilityGain, ParamEventKind::End, savedGain) &&
                      hasGain(*source, original->id, savedGain),
                  "SC-299: the source Utility has an edited gain in the store and the runtime");
            // As in Device View, let the owner finish publishing the edit before
            // reading the current device identity for its title menu.
            source->setParameterDemand(source.get(), {original->id});
            source->tick(0);
            const auto edited = panelOn(*source, audioTrack, utilityUid);
            const auto sourceHead = head(*source);
            const bool saved = edited && source->saveDefaultDevicePreset(*edited, library);
            const auto saveMessage = "SC-299: Save as Default Preset changes the library without a project edit" +
                                     (saved || source->error().empty() ? std::string{} : " (" + source->error() + ")");
            check(saved && head(*source) == sourceHead, saveMessage.c_str());

            const auto beforeDrop = head(*target);
            const auto trackCount = [&] { return target->view().current()->tracks.size(); };
            const auto beforeCount = trackCount();
            const bool dropped = target->insertBuiltin(utilityUid, 0, {});
            const auto newTrack = target->sessionState().selection().track;
            const auto *track = target->view().current()->findTrack(newTrack);
            const auto recalled = panelOn(*target, newTrack, utilityUid);
            check(dropped && trackCount() == beforeCount + 1 && track && track->kind == "audio" && recalled &&
                      hasGain(*target, recalled->id, savedGain),
                  "SC-299: a drop below the tracks creates and selects an audio track with the stored Utility gain");
            if (dropped) {
                check(target->ops().undo().ok && target->synchronise() && head(*target) == beforeDrop &&
                          trackCount() == beforeCount && !target->view().current()->findTrack(newTrack),
                      "SC-299: one Undo removes the new track, device and its default preset values");
            }

            preset::Preset choice;
            choice.device = {"internal", utilityUid, {}};
            choice.name = "Explicit Utility Preset";
            choice.parameters.emplace(utilityGain, explicitGain);
            choice.parameters.emplace("3", 1.); // parameter-only, predates parameterVersion
            const auto explicitDevice = target->loadDevicePreset(choice, audioTrack, {});
            check(explicitDevice != 0 && hasGain(*target, explicitDevice, explicitGain),
                  "SC-299: loading an explicit Utility preset applies its gain over the saved default");
            const auto *loadedUtility = target->session().instanceFor(explicitDevice);
            check(loadedUtility && std::abs(loadedUtility->getParam("3").normalized - 1./3) < 1.e-6,
                  "SC-607: a parameter-only preset without a version means v1");
        }
    }

    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = test::kKnobsUid;
    plugin.name = "UI Knobs";
    plugin.subtype = "effect";
    const bool added = source->loadPlugin(plugin, audioTrack);
    const auto original = panelOn(*source, audioTrack, plugin.uid);
    check(added && original && original->available, "SC-299: load a CLAP plug-in with two available controls");
    if (!added || !original || !original->available)
        return;

    const auto shownPanel = [&](std::int64_t track) {
        const auto device = panelOn(*target, track, plugin.uid);
        if (!device)
            return std::optional<panel::Resolved>{};
        target->setParameterDemand(target.get(), {device->id});
        target->tick(0);
        const auto withParameters = panelOn(*target, track, plugin.uid);
        return withParameters ? std::optional{withParameters->resolved} : std::nullopt;
    };
    const auto savePanel = [&](Payload ids) {
        if (!source->deviceAction("device.setPanel", {{"dev", original->id}, {"params", std::move(ids)}}))
            return false;
        source->tick(0);
        const auto configured = panelOn(*source, audioTrack, plugin.uid);
        return configured && source->saveDefaultDevicePreset(*configured, library);
    };
    const auto hasControls = [](const panel::Resolved &resolved, std::string_view first, std::string_view second) {
        return resolved.entries.size() == 2 && resolved.entries[0].id == first && !resolved.entries[0].missing &&
               resolved.entries[1].id == second && !resolved.entries[1].missing;
    };

    const auto *plugIn = source->session().instanceFor(original->id);
    const double factoryCutoff = plugIn->getParam("cutoff").normalized;
    check(source->parameterGesture(original->id, "cutoff", ParamEventKind::Begin, factoryCutoff) &&
              source->parameterGesture(original->id, "cutoff", ParamEventKind::Value, .875) &&
              source->parameterGesture(original->id, "cutoff", ParamEventKind::End, .875),
          "SC-649: change the source plug-in before saving its panel default");
    const auto beforePlugIn = head(*target);
    const bool loaded = savePanel(Payload::array({"gain", "cutoff"})) && target->loadPlugin(plugin, audioTrack);
    const auto configured = shownPanel(audioTrack);
    check(loaded && configured && configured->configured && hasControls(*configured, "gain", "cutoff"),
          "SC-299: a new plug-in shows the saved controls in the authored order");
    const auto fileDefault = preset::readDefault(library, {plugin.format, plugin.uid, {}});
    check(fileDefault && fileDefault->parameters.empty() && fileDefault->state.empty() && fileDefault->panel,
          "SC-649: the plug-in default file contains only its panel configuration");
    if (loaded) {
        const auto fresh = panelOn(*target, audioTrack, plugin.uid);
        check(fresh && target->session().instanceFor(fresh->id)->getParam("cutoff").normalized == factoryCutoff,
              "SC-649: loading a new plug-in keeps its factory cutoff");
        const bool undone = target->ops().undo().ok && target->synchronise();
        target->tick(0);
        check(undone && head(*target) == beforePlugIn && !panelOn(*target, audioTrack, plugin.uid),
              "SC-299: one Undo removes the plug-in and its custom panel");
    }

    const bool hidden = savePanel(Payload::array()) && target->loadPlugin(plugin, audioTrack);
    const auto empty = shownPanel(audioTrack);
    check(hidden && empty && empty->configured && empty->entries.empty(),
          "SC-299: saving an explicitly empty default keeps the next plug-in panel empty");

    const bool reset = savePanel(nullptr) && target->loadPlugin(plugin, otherAudioTrack);
    // Older defaults included sound settings. Preserve only their control layout on insertion.
    if (!fileDefault)
        return;
    auto legacy = *fileDefault;
    legacy.parameters["cutoff"] = .125;
    legacy.state["chunk"] = {std::byte{42}};
    (void)preset::writeDefault(library, legacy);
    check(target->loadPlugin(plugin, 0), "SC-649: read a pre-existing plug-in default");
    const auto fromLegacy = panelOn(*target, target->sessionState().selection().track, plugin.uid);
    check(fromLegacy && target->session().instanceFor(fromLegacy->id)->getParam("cutoff").normalized == factoryCutoff &&
              target->store().db().execAndGet("SELECT count(*) FROM plugin_state WHERE device_id=" +
                                              std::to_string(fromLegacy->id)).getInt() == 0,
          "SC-649: earlier plug-in defaults cannot restore an edited parameter or state stream");
    const auto automatic = shownPanel(otherAudioTrack);
    check(reset && automatic && !automatic->configured && hasControls(*automatic, "cutoff", "gain"),
          "SC-299: saving an unconfigured panel restores the automatic controls in plug-in order");
}

void mixSurfacePublication(const std::filesystem::path &file) {
    using engine::ParamEventKind;
    engine::DeviceLoader loader = [](const engine::DeviceRequest &request, std::string &error)
        -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && request.ref->uid == test::kKnobsUid)
            return std::make_unique<SurfaceKnobs>();
        error = "not the surface fixture";
        return nullptr;
    };
    std::string error;
    auto document = ui::ProjectDocument::open(file, true, std::move(loader), error);
    check(document != nullptr, "Mix View: an owned document for the real parameter publication");
    if (!document)
        return;
    try {
        document->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'clap','") +
                                   test::kKnobsUid + "','Surface controls'),(4,'clap','test.unavailable','Unavailable')");
        std::vector<OpRequest> make(3);
        make[0].opType = "chain.create";
        make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
        make[1].opType = "device.insert";
        make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 1}, {"ref", 3},
                           {"name", "Same name"}, {"latency", 0}};
        make[2].opType = "device.insert";
        make[2].payload = {{"id", 4}, {"chain", 3}, {"ord", 0}, {"ref", 4},
                           {"name", "Same name"}, {"latency", 999}};
        check(document->ops().submit(std::move(make)).ok && document->synchronise(),
              "Mix View: actual loaded and missing devices in authored order");
        document->setParameterDemand(document.get(), {3, 4});
        document->tick(0);
        const auto panelOf = [&](std::int64_t id) -> const ui::DevicePanelData * {
            const auto publication = document->parameterFeed().current();
            for (const auto &data : *publication)
                if (data.id == id)
                    return &data;
            return nullptr;
        };
        auto *knobs = dynamic_cast<SurfaceKnobs *>(document->session().instanceFor(3));
        const auto *initial = panelOf(3);
        const auto *missing = panelOf(4);
        check(knobs && initial && missing, "Mix View: both devices retain their own publication records");
        if (!knobs || !initial || !missing)
            return;
        const auto firstStamp = initial->instance;
        const auto firstRuntime = initial->runtime;
        check(initial->processingIssue.empty() && missing->processingIssue.empty() &&
                  knobs->controls.processingIssue().empty(),
              "processing issue is empty by default without changing missing-device reporting");
        check(firstStamp != 0 && missing->instance != 0 && firstStamp != missing->instance &&
                  initial->available && initial->latency == 37 && !missing->available && missing->latency == 0 &&
                  firstRuntime.sameInstance(document->session().deviceRuntimeToken(3)) &&
                  document->session().resolveDevice(firstRuntime) == knobs,
              "Mix View: opaque stamps, exact runtime, actual latency and missing availability are published");
        std::vector<std::int64_t> order;
        for (const auto &data : *document->parameterFeed().current())
            if (data.track == 2)
                order.push_back(data.id);
        check(order == std::vector<std::int64_t>{4, 3},
              "Mix View: publication follows chain order rather than device id or duplicate names");
        const auto kept = document->parameterFeed().current();
        document->tick(1);
        check(panelOf(3)->instance == firstStamp && panelOf(4)->instance == missing->instance,
              "Mix View: a fresh value publication does not remint loaded or missing instance stamps");
        check(document->deviceAction("device.rename", {{"id", 3}, {"name", "Renamed controls"}}) &&
                  document->ops().nextUndo() && document->ops().nextUndo()->label == "Change \"Device Name\"",
              "SC-529: renaming a device records Live's Undo label");
        check(document->deviceAction("device.setEnabled", {{"id", 3}, {"enabled", false}}) &&
                  document->deviceAction("device.move", {{"id", 3}, {"chain", 3}, {"ord", -1}}),
              "Mix View: rename, bypass and reorder use existing document operations");
        check(panelOf(3)->instance == firstStamp && panelOf(3)->available && !panelOf(3)->enabled &&
                  panelOf(3)->latency == 37 && panelOf(3)->runtime.sameInstance(firstRuntime) &&
                  panelOf(3)->name == "Renamed controls",
              "Mix View: metadata edits preserve the instance and a bypassed device remains available");
        const auto old = std::find_if(kept->begin(), kept->end(), [](const auto &d) { return d.id == 3; });
        check(old != kept->end() && old->name == "Same name" && old->enabled,
              "Mix View: another surface's retained publication stays immutable");
        const auto headTxn = [&] {
            const auto head = document->ops().nextUndo();
            return head ? head->txnId : std::int64_t{0};
        };
        const auto opCount = [&] { return document->store().db().execAndGet("SELECT count(*) FROM ops").getInt64(); };
        const auto rowValue = [&](const std::string &param) -> std::optional<double> {
            for (const auto &row : document->session().model().pluginParams)
                if (row.deviceId == 3 && row.paramId == param)
                    return row.normalized;
            return std::nullopt;
        };
        const auto beforeGesture = opCount(), beforeTxn = headTxn();
        knobs->issue = "The configuration owner could not prepare the requested settings.";
        document->tick(0);
        check(panelOf(3)->processingIssue == knobs->issue && panelOf(3)->available &&
                  panelOf(3)->instance == firstStamp && panelOf(3)->runtime.sameInstance(firstRuntime) &&
                  panelOf(3)->latency == 37 &&
                  std::all_of(panelOf(3)->declarations().begin(), panelOf(3)->declarations().end(),
                              [](const auto &parameter) { return parameter.modifiable; }) &&
                  opCount() == beforeGesture && headTxn() == beforeTxn,
              "nonfatal processing issue preserves availability, exact target, latency, edits and history");
        check(document->parameterGestureExpected(3, "cutoff", ParamEventKind::Begin, .5, firstRuntime, firstStamp) &&
                  document->parameterGestureExpected(3, "cutoff", ParamEventKind::Value, .65, firstRuntime, firstStamp) &&
                  document->parameterGestureExpected(3, "cutoff", ParamEventKind::Value, .8, firstRuntime, firstStamp) &&
                  opCount() == beforeGesture && headTxn() == beforeTxn &&
                  std::abs(knobs->getParam("cutoff").normalized - .8) < 1e-9,
              "Mix View: the exact presented target sounds immediately and writes nothing before gesture End");
        check(document->parameterGestureExpected(3, "cutoff", ParamEventKind::End, .8, firstRuntime, firstStamp) &&
                  document->ops().nextUndo() && document->ops().nextUndo()->opCount == 2 &&
                  headTxn() != beforeTxn && rowValue("cutoff") && std::abs(*rowValue("cutoff") - .8) < 1e-9 &&
                  panelOf(3)->instance == firstStamp,
              "Mix View: one guarded gesture is one undo transaction and preserves the instance stamp");
        const auto issuePublication = document->parameterFeed().current();
        knobs->issue = "The configuration worker could not start.";
        document->tick(0);
        const auto keptIssue = std::find_if(issuePublication->begin(), issuePublication->end(),
                                           [](const auto &d) { return d.id == 3; });
        check(keptIssue != issuePublication->end() &&
                  keptIssue->processingIssue == "The configuration owner could not prepare the requested settings." &&
                  panelOf(3)->processingIssue == knobs->issue,
              "retained parameter publication owns its status text across later runtime mutations");
        knobs->issue.clear();
        document->tick(0);
        check(panelOf(3)->processingIssue.empty() && panelOf(3)->available &&
                  panelOf(3)->instance == firstStamp && panelOf(3)->latency == 37,
              "clearing a processing issue restores ordinary presentation without replacing the device");
        check(document->ops().undo().ok && document->synchronise() && headTxn() == beforeTxn && !rowValue("cutoff"),
              "Mix View: one undo returns the guarded parameter gesture to the previous stored state");
        check(document->ops().redo().ok && document->synchronise() && rowValue("cutoff") &&
                  std::abs(*rowValue("cutoff") - .8) < 1e-9,
              "Mix View: one redo restores the whole guarded gesture");

        check(document->deviceAction("device.remove", {{"id", 3}}) && !panelOf(3),
              "Mix View: removing a device removes its publication before undo");
        check(document->ops().undo().ok && document->synchronise(), "Mix View: undo restores the actual device");
        document->tick(2);
        const auto restoredStamp = panelOf(3)->instance;
        const auto restoredRuntime = panelOf(3)->runtime;
        check(restoredStamp != firstStamp && restoredRuntime.sameInstance(firstRuntime),
              "Mix View: undo remints the surface stamp even when the engine deliberately retains the runtime");
        check(!document->deviceTargetCurrent(3, firstRuntime, firstStamp) &&
                  document->deviceTargetCurrent(3, restoredRuntime, restoredStamp) &&
                  document->session().resolveDevice(restoredRuntime) == knobs,
              "SC-329: the preset chooser gate rejects the stale stamp and resolves the restored target");
        const auto setsBeforeStale = knobs->controls.sets;
        const auto opsBeforeStale = opCount();
        const auto valueBeforeStale = knobs->getParam("gain").normalized;
        bool rejected = true;
        for (const auto event : {ParamEventKind::Begin, ParamEventKind::Value, ParamEventKind::End})
            rejected = !document->parameterGestureExpected(3, "gain", event, .9, firstRuntime, firstStamp) && rejected;
        check(rejected && document->error().find("changed") != std::string::npos &&
                  knobs->controls.sets == setsBeforeStale && opCount() == opsBeforeStale &&
                  knobs->getParam("gain").normalized == valueBeforeStale && !rowValue("gain"),
              "Mix View: stale retained callbacks cannot change the restored device or create undo operations");
        check(document->parameterGestureExpected(3, "gain", ParamEventKind::Begin, .25, restoredRuntime, restoredStamp) &&
                  document->parameterGestureExpected(3, "gain", ParamEventKind::Value, .4, restoredRuntime, restoredStamp) &&
                  document->parameterGestureExpected(3, "gain", ParamEventKind::End, .4, restoredRuntime, restoredStamp) &&
                  rowValue("gain") && std::abs(*rowValue("gain") - .4) < 1e-9,
              "Mix View: the restored device accepts a fresh explicitly targeted gesture");

        document->prepare(48000, 128);
        document->tick(3);
        const auto formatStamp = panelOf(3)->instance;
        const auto formatRuntime = panelOf(3)->runtime;
        const auto setsBeforeFormat = knobs->controls.sets;
        const auto opsBeforeFormat = opCount();
        check(formatRuntime.sameInstance(restoredRuntime) && !document->session().resolveDevice(restoredRuntime) &&
                  !document->parameterGestureExpected(3, "gain", ParamEventKind::Value, .95, restoredRuntime, formatStamp) &&
                  knobs->controls.sets == setsBeforeFormat && opCount() == opsBeforeFormat &&
                  std::abs(knobs->getParam("gain").normalized - .4) < 1e-9,
              "Mix View: a format-stale runtime is refused even when its instance claim is unchanged");
        check(document->parameterGestureExpected(3, "gain", ParamEventKind::Begin, .4, formatRuntime, formatStamp) &&
                  document->parameterGestureExpected(3, "gain", ParamEventKind::Value, .45, formatRuntime, formatStamp) &&
                  document->parameterGestureExpected(3, "gain", ParamEventKind::End, .45, formatRuntime, formatStamp),
              "Mix View: the new format's presented runtime remains editable");

        const auto activeStamp = panelOf(3)->instance;
        const auto activeRuntime = panelOf(3)->runtime;
        check(document->parameterGestureExpected(3, "cutoff", ParamEventKind::Begin, .8, activeRuntime, activeStamp) &&
                  document->parameterGestureExpected(3, "cutoff", ParamEventKind::Value, .82, activeRuntime, activeStamp),
              "Mix View: an explicit target-owned drag is active when the device format changes");
        document->prepare(96000, 256);
        document->tick(4);
        const auto resumedStamp = panelOf(3)->instance;
        const auto resumedRuntime = panelOf(3)->runtime;
        check(resumedStamp != activeStamp && resumedRuntime.sameInstance(activeRuntime),
              "Mix View: format epoch invalidation remints the surface target even for the same SDK instance");
        const auto setsBeforeStaleEnd = knobs->controls.sets;
        const auto opsBeforeStaleEnd = opCount();
        check(!document->parameterGestureExpected(3, "cutoff", ParamEventKind::End, .82,
                                                  activeRuntime, activeStamp) &&
                  knobs->controls.sets == setsBeforeStaleEnd && opCount() == opsBeforeStaleEnd,
              "Mix View: stale End cannot write a value into the changed format or append a stale commit");
        const bool resumedBegin = document->parameterGestureExpected(3, "cutoff", ParamEventKind::Begin,
            knobs->getParam("cutoff").normalized, resumedRuntime, resumedStamp);
        const auto beginError = document->error();
        const bool resumedValue = resumedBegin && document->parameterGestureExpected(3, "cutoff",
            ParamEventKind::Value, .86, resumedRuntime, resumedStamp);
        const auto valueError = document->error();
        const bool resumedEnd = resumedBegin && document->parameterGestureExpected(3, "cutoff",
            ParamEventKind::End, .86, resumedRuntime, resumedStamp);
        const auto endError = document->error();
        const bool resumed = resumedBegin && resumedValue && resumedEnd;
        if (!resumed)
            std::printf("  active-format recovery Begin=%d (%s), Value=%d (%s), End=%d (%s)\n",
                        resumedBegin ? 1 : 0, beginError.c_str(), resumedValue ? 1 : 0, valueError.c_str(),
                        resumedEnd ? 1 : 0, endError.c_str());
        check(resumed && rowValue("cutoff") && std::abs(*rowValue("cutoff") - .86) < 1e-9,
              "Mix View: a format interruption releases the explicit owner and a fresh same-parameter drag commits");

        check(document->deviceAction("device.remove", {{"id", 3}}) &&
                  document->deviceAction("device.insert", {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 4},
                                                            {"name", "Replacement"}, {"latency", 999}}),
              "Mix View: reuse of the numeric device id with another authored reference");
        const auto *replacement = panelOf(3);
        check(replacement && replacement->instance != resumedStamp && !replacement->available && replacement->latency == 0 &&
                  std::all_of(replacement->records.begin(), replacement->records.end(), [](const auto &r) { return r.missing; }),
              "Mix View: an unmatched retained engine instance cannot advertise editable replacement controls");
        const auto replacementSets = knobs->controls.sets;
        const auto replacementOps = opCount();
        check(replacement && !document->parameterGestureExpected(3, "gain", ParamEventKind::Value, .99,
                                                                 resumedRuntime, replacement->instance) &&
                  knobs->controls.sets == replacementSets && opCount() == replacementOps,
              "Mix View: the exact current stamp cannot authorize editing an unavailable replacement");
    } catch (const std::exception &e) {
        check(false, e.what());
    }
    document->release();
}
} // namespace
// E5: ADI's import with choices (Live 12 manual 9.2; ADR-0132 d6): prepared on a connection of its
// own, as the app's worker does, and committed through the document as one undo step.
void importWithChoices(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "import-choices.adi", true, {}, error);
    check(doc != nullptr, "a project for the import with choices");
    if (!doc)
        return;
    // A second of a tone, outside the project's folder.
    const auto outside = dir / "outside";
    std::filesystem::create_directories(outside);
    const auto wav = outside / "Tone.wav";
    {
        std::vector<float> samples(48000);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<float>(0.5 * std::sin(static_cast<double>(i) * 2 * 3.14159265358979 * 220 / 48000.));
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    const auto audioTrack = [&] {
        for (const auto &t : doc->view().current()->tracks)
            if (t && t->kind == "audio")
                return t->id;
        return std::int64_t{0};
    }();
    const auto clipsOn = [&](std::int64_t track) {
        std::size_t n = 0;
        if (const auto *t = doc->view().current()->findTrack(track))
            n = t->clips.size();
        return n;
    };
    // Copy on: the file lands in the project's folder and plays from there, in one undo step.
    ui::ImportChoices copy;
    copy.copyIn = true;
    const auto before = doc->ops().nextUndo();
    auto job = doc->materialJob(wav.string(), audioTrack, 0, copy, 1'700'000'000'000'000);
    auto prepared = ui::ProjectDocument::prepareMaterial(job);
    check(prepared.edit.ok && clipsOn(audioTrack) == 0, "prepared on its own connection, nothing written yet");
    const auto clip = doc->commitMaterial(prepared, job);
    doc->synchronise();
    check(clip != 0 && clipsOn(audioTrack) == 1, "committed: one clip on the track");
    {
        SQLite::Database db(doc->store().path().string(), SQLite::OPEN_READONLY);
        const auto rel = db.execAndGet("SELECT rel_path FROM media_files ORDER BY id DESC LIMIT 1").getString();
        const auto copied = doc->store().path().parent_path() / ui::pathFromUtf8(rel);
        check(std::filesystem::exists(copied) && copied.parent_path().filename() == "audio" &&
                  copied.parent_path().parent_path() == doc->store().path().parent_path(),
              "the file was copied into the project's audio folder, and the pool points there");
    }
    const auto step = doc->ops().nextUndo();
    check(step && (!before || step->txnId != before->txnId), "one undo step");
    check(doc->ops().undo().ok && (doc->synchronise(), clipsOn(audioTrack) == 0), "one undo takes the clip and its pool row away");
    // Create Fades on Clip Edges on: the clip has short fades at both ends.
    ui::ImportChoices fades;
    fades.edgeFades = true;
    job = doc->materialJob(wav.string(), audioTrack, 0, fades, 1'700'000'000'000'001);
    prepared = ui::ProjectDocument::prepareMaterial(job);
    const auto faded = doc->commitMaterial(prepared, job);
    doc->synchronise();
    bool edges = false;
    if (const auto *t = doc->view().current()->findTrack(audioTrack))
        for (const auto &c : t->clips)
            if (c->id == faded)
                edges = c->fadeInTicks > 0 && c->fadeOutTicks > 0;
    check(faded != 0 && edges, "Create Fades on Clip Edges gives the clip fades at both ends");
    doc->ops().undo();
    doc->synchronise();
    // Warp on, a second of a tone with no beat in it: a named refusal, nothing written.
    ui::ImportChoices warp;
    warp.warp = true;
    job = doc->materialJob(wav.string(), audioTrack, 0, warp, 1'700'000'000'000'002);
    prepared = ui::ProjectDocument::prepareMaterial(job);
    check(doc->commitMaterial(prepared, job) == 0 && doc->error().find("Tone.wav") != std::string::npos &&
              clipsOn(audioTrack) == 0,
          "Warp on with no beat to find is refused, named, and nothing lands");
    // The project changed between preparing and committing: stale, and nothing is left.
    job = doc->materialJob(wav.string(), audioTrack, 0, copy, 1'700'000'000'000'003);
    prepared = ui::ProjectDocument::prepareMaterial(job);
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", audioTrack}, {"name", "Renamed"}};
    check(doc->ops().submit(std::move(rename)).ok, "an edit lands meanwhile");
    doc->synchronise();
    std::int64_t media = 0;
    {
        SQLite::Database db(doc->store().path().string(), SQLite::OPEN_READONLY);
        media = db.execAndGet("SELECT count(*) FROM media_files").getInt64();
    }
    check(doc->commitMaterial(prepared, job) == 0 && doc->error().find("changed") != std::string::npos &&
              clipsOn(audioTrack) == 0,
          "the import prepared before it refuses as stale");
    {
        SQLite::Database db(doc->store().path().string(), SQLite::OPEN_READONLY);
        check(db.execAndGet("SELECT count(*) FROM media_files").getInt64() == media, "and leaves no pool row");
    }
    // An import with choices replaces the covered part in the same journal step.
    job = doc->materialJob(wav.string(), audioTrack, 0, fades, 1'700'000'000'000'004);
    prepared = ui::ProjectDocument::prepareMaterial(job);
    const auto original = doc->commitMaterial(prepared, job);
    doc->synchronise();
    const auto shard = outside / "Shard.wav";
    {
        std::vector<float> samples(12000, .3f);
        audio::WavWriter writer(shard, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    const auto halfBeat = textproj::kPPQ / 2;
    job = doc->materialJob(shard.string(), audioTrack, halfBeat, copy, 1'700'000'000'000'005);
    prepared = ui::ProjectDocument::prepareMaterial(job);
    check(prepared.edit.ok && original != 0 && clipsOn(audioTrack) == 1,
          "preparing the overlap leaves the original intact");
    const auto replacement = doc->commitMaterial(prepared, job);
    doc->synchronise();
    const auto *track = doc->view().current()->findTrack(audioTrack);
    check(replacement != 0 && track && track->clips.size() == 3 &&
              track->clips[0]->id == original && track->clips[0]->lengthTicks == halfBeat &&
              track->clips[1]->id == replacement && track->clips[1]->posTicks == halfBeat &&
              track->clips[1]->lengthTicks == halfBeat &&
              track->clips[2]->posTicks == 2 * halfBeat && track->clips[2]->lengthTicks == 2 * halfBeat &&
              track->clips[2]->contentOffsetNs == 500'000'000,
          "copy-in placement replaces its covered range and trims both old pieces to the proper source");
    check(doc->ops().undo().ok && (doc->synchronise(), clipsOn(audioTrack) == 1) &&
              doc->view().current()->findTrack(audioTrack)->clips.front()->id == original &&
              doc->view().current()->findTrack(audioTrack)->clips.front()->lengthTicks == 4 * halfBeat,
          "one undo removes the imported copy's rows and restores the uncut audio");

    OpRequest gain;
    gain.opType = "clip.setGain";
    gain.payload = {{"id", original}, {"gain", -7.0}};
    check(doc->ops().submit(std::move(gain)).ok, "set the sample's own gain before saving defaults");
    doc->synchronise();
    const auto defaultsPath = dir / "import-sample-defaults.sqlite";
    const auto beforeSave = doc->ops().nextUndo();
    check(doc->saveSampleDefaults(original, defaultsPath) && beforeSave && doc->ops().nextUndo() &&
              beforeSave->txnId == doc->ops().nextUndo()->txnId,
          "saving authored defaults writes to the Library without adding project history");
    job = doc->materialJob(wav.string(), audioTrack, 8 * halfBeat, warp, 1'700'000'000'000'006);
    job.defaultsIndex = defaultsPath;
    prepared = ui::ProjectDocument::prepareMaterial(job);
    const auto recalled = doc->commitMaterial(prepared, job);
    doc->synchronise();
    const auto *recalledTrack = doc->view().current()->findTrack(audioTrack);
    check(recalled != 0 && recalledTrack && recalledTrack->clips.size() == 2 &&
              recalledTrack->clips.back()->id == recalled && std::abs(recalledTrack->clips.back()->gainDb + 7.0) < 1e-6 &&
              recalledTrack->clips.back()->posTicks == 8 * halfBeat,
          "a prompted drop recalls authored gain and Warp off before trying to find a beat");
    doc->release();

    // A renamed copy of the same content recalls the defaults in a new project and a new media row.
    auto fresh = ui::ProjectDocument::open(dir / "plain-defaults.adi", true, {}, error);
    check(fresh != nullptr, "open another project for a plain drop");
    if (!fresh)
        return;
    const auto renamed = outside / "Renamed Tone.wav";
    std::filesystem::copy_file(wav, renamed);
    ui::AudioImport imported;
    check(fresh->prepareImport(renamed.string(), 1'700'000'000'000'007, imported, defaultsPath),
          "prepare a plain drop with the same content under a different path");
    std::vector<ui::DroppedAudio> files{{"Renamed Tone", std::move(imported)}};
    auto drop = ui::dropAudio(*fresh->view().current(), 0, halfBeat, std::move(files), false, nullptr,
                              &fresh->store());
    check(drop.refusal.empty() && fresh->ops().submit(std::move(drop.ops)).ok && fresh->synchronise(),
          "commit a defaulted clip, its new track and its new pool row in one drop");
    const auto *plainTrack = fresh->view().current()->findTrack(drop.select);
    check(plainTrack && plainTrack->clips.size() == 1 && plainTrack->clips.front()->name == "Renamed Tone" &&
              std::abs(plainTrack->clips.front()->gainDb + 7.0) < 1e-6 && plainTrack->clips.front()->posTicks == halfBeat &&
              drop.endOnTarget == 5 * halfBeat,
          "the plain drop uses sample defaults by content and keeps the new clip's name and position");
    check(fresh->ops().undo().ok && fresh->synchronise() && !fresh->view().current()->findTrack(drop.select),
          "one undo takes the whole drop away");
    fresh->release();
}
// The extremes a waveform column draws (`peakSpan`): always those of real bins.
// Arrangement Record (MX-09; Live 12 manual 21.1): the armed audio track records from the device's
// input through the document's callback; stopped, the take lands on the timer as one undo step, its
// samples the input's, and Undo takes it back. Nothing armed, or an armed audio track with no
// input device, are refused with a reason.
// DF-E44: a take that is not kept goes with its files; a folder the system would not remove stays, and the
// Status Bar says so. POSIX only: a read-only work folder refuses the removal of its entries, except to root.
void discardRefusalSaid(const std::filesystem::path &dir) {
#if defined(_WIN32)
    (void)dir;
#else
    if (::geteuid() == 0) {
        std::printf("skip: a discard refusal needs a non-root user (root removes from a read-only folder)\n");
        return;
    }
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "refused.adi", true, {}, error);
    check(doc != nullptr, "a project to record into");
    if (!doc)
        return;
    doc->prepare(48000, 64);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    check(doc->ops().submit(arm).ok && doc->synchronise(), "3 Audio armed");
    const auto work = media::projectFolder(doc->store());
    const auto entries = [&] {
        std::size_t n = 0;
        for ([[maybe_unused]] const auto &entry : std::filesystem::directory_iterator(work))
            ++n;
        return n;
    };
    const auto before = entries();
    check(doc->startRecording(0, 1, false) && entries() == before + 1, "Record makes the take's private folder");
    // Nothing recorded: the take is not kept, and its folder cannot be removed.
    check(::chmod(work.c_str(), 0555) == 0, "the work folder made read-only");
    doc->stopRecording();
    doc->release();
    doc->settleRecording();
    const bool landed = !doc->landingTake();
    const auto said = doc->takeLanded();
    (void)::chmod(work.c_str(), 0755);
    check(landed && said && !said->ok && said->message.find("The take was not kept") != std::string::npos &&
              said->message.find("could not be removed") != std::string::npos &&
              said->message.find(media::pathUtf8(work)) != std::string::npos,
          "the Status Bar says the take's files stay, and where");
    if (said)
        std::printf("discard refused: %s\n", said->message.c_str());
    check(entries() == before + 1, "the folder stays for the next attempt");
#endif
}
void externalInputRecording(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "external-input.adi", true, {}, error);
    check(doc != nullptr, "SC-23: a project with external input tracks");
    if (!doc)
        return;
    const auto edit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    const bool configured = edit("track.create", {{"id", 8}, {"kind", "audio"}, {"name", "Stereo"}}) &&
                            edit("track.setInput", {{"id", 4}, {"input", "ext:mono:2"}}) &&
                            edit("track.setInput", {{"id", 8}, {"input", "ext:stereo:5"}}) &&
                            edit("track.setArm", {{"id", 4}, {"armed", true}}) &&
                            edit("track.setArm", {{"id", 8}, {"armed", true}}) && doc->synchronise();
    check(configured, "SC-23: set and arm the two authored input routes");
    if (!configured)
        return;

    // Physical inputs 2, 5 and 6 arrive as callback channels 0, 1 and 2.
    doc->setExternalAudioInputs({{"ext:mono:2", "Voice", {0}}, {"ext:stereo:5", "Keys", {1, 2}}});
    constexpr int frames = 64, blocks = 8;
    constexpr std::uint32_t capturedFrames = frames * blocks;
    constexpr std::array<float, 3> levels{0.125f, -0.25f, 0.5f};
    std::array<std::array<float, frames>, levels.size()> input{};
    for (std::size_t channel = 0; channel < levels.size(); ++channel)
        input[channel].fill(levels[channel]);
    std::array<float, frames> left{}, right{};
    const float *inputs[]{input[0].data(), input[1].data(), input[2].data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 3;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    doc->prepare(48000, frames);
    // SC-537: started with Create Fades on Clip Edges on.
    const bool started = doc->startRecording(0, io.numIn, false, 0, {}, audio::WavFormat::Float32, false, true);
    check(started, "SC-23: record one mono input and one stereo pair at the same time");
    if (!started) {
        doc->release();
        return;
    }
    const auto inputMeter = doc->externalInputMeter();
    inputMeter->beginReading();
    for (int block = 0; block < blocks; ++block) {
        io.streamTimeSamples = block * frames;
        doc->process(io);
    }
    inputMeter->endReading();
    check(inputMeter->peak(0) == 0.125f && inputMeter->peak(1) == 0.25f && inputMeter->peak(2) == 0.5f,
          "SC-23: the picker measures each packed input independently");
    doc->release();
    check(inputMeter->peak(0) == 0.f && inputMeter->peak(1) == 0.f && inputMeter->peak(2) == 0.f,
          "SC-23: stopping the device clears the chooser meters");
    check(doc->settleRecording(), "SC-23: settle the recorded inputs");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && landed->clips.size() == 2, "SC-23: both input takes land");
    check(doc->store().db().execAndGet("SELECT count(*) FROM clips WHERE fade_in_ticks>0 AND fade_out_ticks>0 "
                                       "AND fade_in_curve=4 AND fade_out_curve=4").getInt() == 2,
          "SC-537: with Create Fades on Clip Edges on, both takes land with the 4 ms S-curve on each edge");
    const auto recorded = [&](int track, std::size_t firstInput, std::uint16_t channels) {
        SQLite::Statement path(doc->store().db(),
                               "SELECT m.rel_path FROM clips c JOIN audio_clips a ON c.id=a.clip_id "
                               "JOIN media_files m ON a.media_id=m.id WHERE c.track_id=?");
        path.bind(1, track);
        if (!path.executeStep())
            return false;
        audio::WavReader wav(media::projectFolder(doc->store()) / media::pathFromUtf8(path.getColumn(0).getString()));
        std::vector<float> samples(static_cast<std::size_t>(capturedFrames) * channels);
        if (wav.channels() != channels || wav.frames() != capturedFrames ||
            wav.read(samples.data(), capturedFrames) != capturedFrames)
            return false;
        for (std::size_t i = 0; i < samples.size(); ++i)
            if (samples[i] != levels[firstInput + i % channels])
                return false;
        return true;
    };
    check(recorded(4, 0, 1), "SC-23: the mono take contains only physical input 2");
    check(recorded(8, 1, 2), "SC-23: the stereo take contains physical inputs 5 and 6 in order");

    check(edit("track.setArm", {{"id", 8}, {"armed", false}}) && doc->synchronise(),
          "SC-23: disarm the track whose input is still available");
    doc->setExternalAudioInputs({{"ext:stereo:5", "Keys", {0, 1}}});
    doc->prepare(48000, frames);
    check(!doc->startRecording(0, 2, false) && !doc->recording() && !doc->landingTake() && !doc->error().empty(),
          "SC-23: a missing authored input refuses recording instead of taking another channel");
    const auto *track = doc->view().current()->findTrack(4);
    check(track && track->inputRef && *track->inputRef == "ext:mono:2",
          "SC-23: losing an input keeps the track's authored source");
    doc->release();
}

void resamplingRecording(const std::filesystem::path &dir) {
    for (const bool mixed : {false, true}) {
        WorkerTone songSource, destinationSource;
        std::string error;
        auto doc = ui::ProjectDocument::open(dir / (mixed ? "mixed-main.adi" : "main-only.adi"), true, {}, error);
        check(doc != nullptr, "SC-269: open a project for resampling");
        if (!doc)
            continue;
        const auto edit = [&](const char *type, Payload payload) {
            OpRequest request;
            request.opType = type;
            request.payload = std::move(payload);
            return doc->ops().submit(request).ok;
        };
        const bool setup = edit("track.create", {{"id", 8}, {"kind", "audio"}, {"name", "Song"}}) &&
                           edit("track.create", {{"id", 9}, {"kind", "return"}, {"name", "Return"}}) &&
                           edit("routing.connect", {{"id", 91}, {"srcKind", "track"}, {"src", 4},
                                                    {"dstKind", "track"}, {"dst", 9}, {"kind", "send"}}) &&
                           edit("routing.setGain", {{"id", 91}, {"db", 0.0}}) &&
                           edit("routing.setSendTap", {{"id", 91}, {"tap", "pre_fx"}}) &&
                           edit("track.setInput", {{"id", 4}, {"input", "resampling"}}) &&
                           edit("track.setArm", {{"id", 4}, {"armed", true}}) &&
                           (!mixed || (edit("track.create", {{"id", 10}, {"kind", "audio"}, {"name", "Mic"}}) &&
                                       edit("track.setInput", {{"id", 10}, {"input", "ext:mono:1"}}) &&
                                       edit("track.setMonitorMode", {{"id", 10}, {"mode", 0}}) &&
                                       edit("track.setArm", {{"id", 10}, {"armed", true}}))) &&
                           doc->synchronise();
        check(setup, "SC-269: arm Resampling alongside a pre-FX send and an optional mono physical input");
        if (!setup)
            continue;
        doc->session().setSourcesFor([&](std::int64_t track) {
            if (track == 4)
                return std::vector<engine::Node *>{&destinationSource};
            if (track == 8)
                return std::vector<engine::Node *>{&songSource};
            return std::vector<engine::Node *>{};
        });
        if (mixed) {
            check(doc->session().setPrecision(engine::Precision::Float64), "SC-269: resample a double graph");
            doc->setExternalAudioInputs({{"ext:mono:1", "Mic", {0}}});
        }
        constexpr int frames = 64, blocks = 12;
        constexpr std::uint32_t takeFrames = frames * blocks;
        constexpr auto start = textproj::kPPQ;
        doc->prepare(48000, frames);
        const bool started = doc->startRecording(start, mixed ? 1 : 0, false, 100);
        check(started, "SC-269: begin a Main take with or without physical I/O");
        if (!started) {
            doc->release();
            continue;
        }
        std::array<float, frames> input{}, right{};
        const float *inputs[]{input.data()};
        float *outputs[]{input.data(), right.data()}; // input may share the driver's output buffer
        for (int block = 0; block < blocks; ++block) {
            input.fill(0.375f);
            doc->process({mixed ? outputs : nullptr, mixed ? inputs : nullptr, mixed ? 2 : 0, mixed ? 1 : 0,
                          frames, block * frames});
        }
        doc->release();
        check(doc->settleRecording(), "SC-269: finalise the shared take");
        const auto result = doc->takeLanded();
        check(result && result->ok && result->clips.size() == (mixed ? 2u : 1u),
              "SC-269: Main lands as an ordinary Arrangement take");
        const auto verify = [&](int track, std::uint16_t width, float value, bool internal) {
            SQLite::Statement clip(doc->store().db(),
                                   "SELECT c.pos_ticks, m.rel_path FROM clips c JOIN audio_clips a ON c.id=a.clip_id "
                                   "JOIN media_files m ON a.media_id=m.id WHERE c.track_id=?");
            clip.bind(1, track);
            if (!clip.executeStep() || (internal && clip.getColumn(0).getInt64() != start))
                return false;
            audio::WavReader wav(media::projectFolder(doc->store()) / media::pathFromUtf8(clip.getColumn(1).getString()));
            std::vector<float> samples(static_cast<std::size_t>(takeFrames) * width);
            return wav.channels() == width && wav.frames() == takeFrames &&
                   wav.read(samples.data(), takeFrames) == takeFrames &&
                   std::all_of(samples.begin() + static_cast<std::ptrdiff_t>(samples.size() / 2), samples.end(),
                               [value](float sample) { return std::abs(sample - value) < 0.0001f; });
        };
        check(verify(4, 2, 0.125f, true),
              "SC-269: Main includes the song and excludes the destination and its send, with no hardware offset");
        if (mixed)
            check(verify(10, 1, 0.375f, false), "SC-269: a mixed take keeps the original aliased physical input");
    }
}

void trackAudioInputRecording(const std::filesystem::path &dir) {
    class Half final : public device::DeviceInstance {
      public:
        const device::DeviceIdentity &identity() const noexcept override { return identity_; }
        bool loaded() const noexcept override { return true; }
        void process(const engine::NodeIo &io) noexcept override {
            for (int ch = 0; ch < io.channels; ++ch)
                for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i)
                    io.out[ch][i] = io.in[ch][i] * 0.5f;
        }
      private:
        device::DeviceIdentity identity_{"clap", "test.sc277.half", "Half", "", ""};
    };
    WorkerTone source;
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "track-audio-input.adi", true,
        [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (request.ref && request.ref->uid == "test.sc277.half")
                return std::make_unique<Half>();
            return {};
        }, error);
    check(doc != nullptr, "SC-277: open a document for Track Audio From");
    if (!doc)
        return;
    check(!hasTrackAudioInputStorage(doc->store()), "SC-277: default projects leave the new format inactive");
    std::ifstream schema(ADI_TRACK_ROUTING_SCHEMA);
    if (!schema)
        throw std::runtime_error("Cannot read staged Track Audio From schema");
    const std::string sql{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()};
    auto &db = doc->store().db();
    db.exec(sql);
    const auto edit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr std::int64_t song = 30, pre = 31, post = 32, mixer = 33;
    const std::array routes{std::pair{pre, engine::Tap::PreFx}, std::pair{post, engine::Tap::PostFx},
                            std::pair{mixer, engine::Tap::PostMixer}};
    if (!edit("track.create", {{"id", song}, {"kind", "audio"}, {"name", "Program"}})) {
        check(false, "SC-277: create the source track");
        return;
    }
    db.exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(30,'clap','test.sc277.half','Half')");
    bool setup = edit("chain.create", {{"id", 30}, {"track", song}, {"ord", 0}, {"name", "Devices"}}) &&
                 edit("device.insert", {{"id", 30}, {"chain", 30}, {"ord", 0}, {"ref", 30}, {"name", "Half"}}) &&
                 edit("mixer.setVolume", {{"id", song}, {"db", -6.020599913279624}});
    for (const auto &[receiver, tap] : routes)
        setup = setup && edit("track.create", {{"id", receiver}, {"kind", "audio"}, {"name", "Receiver"}}) &&
                (receiver != mixer || edit("track.setInput", {{"id", receiver}, {"input", "resampling"}})) &&
                edit("track.setArm", {{"id", receiver}, {"armed", true}}) &&
                edit("track.setMonitorMode", {{"id", receiver}, {"mode", 0}}) &&
                doc->ops().submit(setTrackAudioInput(receiver, rows::TrackAudioInput{song, tap})).ok;
    setup = setup && doc->synchronise();
    check(setup, "SC-277: save three distinct tap sources on armed Monitor Off tracks");
    if (!setup)
        return;
    doc->session().setSourcesFor([&](std::int64_t track) {
        return track == song ? std::vector<engine::Node *>{&source} : std::vector<engine::Node *>{};
    });
    constexpr int frames = 64, blocks = 12;
    constexpr std::uint32_t takeFrames = frames * blocks;
    constexpr auto start = textproj::kPPQ;
    doc->prepare(48000, frames);
    const bool started = doc->startRecording(start, 0, false, 100);
    check(started, "SC-277: start the three Track Audio From takes without hardware inputs");
    if (!started) {
        doc->release();
        return;
    }
    std::array<float, frames> left{}, right{};
    float *out[]{left.data(), right.data()};
    for (int block = 0; block < blocks; ++block)
        doc->process({out, nullptr, 2, 0, frames, block * frames});
    check(std::abs(left.back() - 0.03125f) < 0.0001f && std::abs(right.back() - 0.03125f) < 0.0001f,
          "SC-277: Monitor Off leaves Main with just the source's processed and mixed signal");
    doc->release();
    check(doc->settleRecording(), "SC-277: finalise all three tap takes together");
    const auto result = doc->takeLanded();
    check(result && result->ok && result->clips.size() == 3, "SC-277: each tap lands an Arrangement clip");
    const auto verify = [&](std::int64_t track, float value) {
        SQLite::Statement clip(db,
                               "SELECT c.pos_ticks, m.rel_path FROM clips c JOIN audio_clips a ON c.id=a.clip_id "
                               "JOIN media_files m ON a.media_id=m.id WHERE c.track_id=?");
        clip.bind(1, track);
        if (!clip.executeStep() || clip.getColumn(0).getInt64() != start)
            return false;
        audio::WavReader wav(media::projectFolder(doc->store()) / media::pathFromUtf8(clip.getColumn(1).getString()));
        std::array<float, 2 * takeFrames> samples{};
        return wav.channels() == 2 && wav.frames() == takeFrames && wav.read(samples.data(), takeFrames) == takeFrames &&
               std::all_of(samples.begin() + takeFrames, samples.end(),
                           [value](float sample) { return std::abs(sample - value) < 0.0001f; });
    };
    check(verify(pre, 0.125f) && verify(post, 0.0625f) && verify(mixer, 0.03125f),
          "SC-277: Pre FX, Post FX, and Post Mixer WAVs isolate the stages without a hardware offset");
}

void recordingBitDepth(const std::filesystem::path &dir) {
    std::string error;
    const auto settingsFile = dir / "settings.json";
    settings::AppSettings store(appdata::App::Daw, settingsFile);
    check(store.get("record.bitDepth") == 32 && store.get("export.bitDepth") == 24,
          "SC-25: old settings default to 32-bit float for recording independently of export");
    check(!store.set("record.bitDepth", 20, {}, error) && store.get("record.bitDepth") == 32,
          "SC-25: unsupported depths leave the recording preference unchanged");

    auto doc = ui::ProjectDocument::open(dir / "record-bit-depth.adi", true, {}, error);
    check(doc != nullptr, "SC-25: a project to record each allowed depth");
    if (!doc)
        return;
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    if (!doc->ops().submit(arm).ok || !doc->synchronise())
        throw std::runtime_error("could not arm the audio track");

    using Format = audio::WavFormat;
    constexpr std::array<float, 4> input{.25f + 0x1p-20f, -.5f - 0x1p-24f, 1.25f, -1.25f};
    struct Case {
        int depth;
        Format format;
        std::array<float, 4> samples;
    };
    const std::array cases{
        Case{16, Format::Pcm16, {.25f, -.5f, 1.f - 0x1p-15f, -1.f}},
        Case{24, Format::Pcm24, {input[0], -.5f - 0x1p-23f, 1.f - 0x1p-23f, -1.f}},
        Case{32, Format::Float32, input},
    };
    constexpr int frames = 64;
    std::array<float, frames> in{}, left{}, right{};
    for (std::size_t i = 0; i < in.size(); ++i)
        in[i] = input[i % input.size()];
    const float *inputs[]{in.data()};
    float *outputs[]{left.data(), right.data()};
    std::int64_t tick = 0;
    for (const auto &example : cases) {
        if (!store.set("record.bitDepth", example.depth, {}, error) || !store.save(error))
            throw std::runtime_error(error);
        settings::AppSettings reopened(appdata::App::Daw, settingsFile);
        const auto depth = reopened.get("record.bitDepth").get<int>();
        check(depth == example.depth && reopened.get("export.bitDepth") == 24,
              "SC-25: the saved recording depth reloads and leaves the export depth alone");
        doc->prepare(48000, frames);
        if (!doc->startRecording(tick, 1, false, 0, {}, ui::recordingWavFormat(depth)))
            throw std::runtime_error(doc->error());
        // Editing the preference during recording affects the next job only.
        if (!store.set("record.bitDepth", example.depth == 16 ? 24 : 16, {}, error))
            throw std::runtime_error(error);
        doc->process({outputs, inputs, 2, 1, frames, 0});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        auto preview = doc->session().recording().preview();
        while (!preview && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            preview = doc->session().recording().preview();
        }
        check(preview && !preview->peaks.bins.empty() &&
                  preview->peaks.bins.front() == media::PeakBin{example.samples[3], example.samples[2]},
              "SC-25: the recording preview uses the stored PCM or floating-point extrema");
        doc->release();
        check(doc->settleRecording(), "SC-25: settle the take in the selected encoding");
        const auto landed = doc->takeLanded();
        check(landed && landed->ok && landed->clips.size() == 1, "SC-25: the take lands");
        if (!landed || !landed->ok || landed->clips.size() != 1)
            return;
        SQLite::Statement row(doc->store().db(),
                              "SELECT m.rel_path,m.format,m.bit_depth FROM media_files m JOIN audio_clips a "
                              "ON m.id=a.media_id WHERE a.clip_id=?");
        row.bind(1, landed->clips.front());
        if (!row.executeStep())
            throw std::runtime_error("the recording has no media row");
        const auto path = media::projectFolder(doc->store()) / media::pathFromUtf8(row.getColumn(0).getString());
        audio::WavReader file(path);
        std::array<float, frames> actual{};
        bool exact = file.format() == example.format && file.frames() == frames && file.channels() == 1 &&
                     file.read(actual.data(), frames) == frames;
        for (std::size_t i = 0; i < actual.size(); ++i)
            exact = exact && actual[i] == example.samples[i % example.samples.size()];
        check(exact && path.extension() == ".wav" && row.getColumn(1).getString() == "wav" &&
                  row.getColumn(2).getInt() == example.depth,
              "SC-25: the WAV header, exact samples and media pool use the selected depth");
        tick += textproj::kPPQ;
    }
}

void captureDuringAutomation(const std::filesystem::path &dir) {
    struct Pass { const char *file; bool native, targeted; };
    constexpr std::array<Pass, 4> passes{{
        {"strip-all.adi", false, false}, {"strip-target.adi", false, true},
        {"native-all.adi", true, false}, {"native-target.adi", true, true}}};
    for (const auto &pass : passes) {
        const auto loader = [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            return request.ref && request.ref->uid == "test.automation-capture"
                ? std::make_unique<SilentStateKnobs>("7") : nullptr;
        };
        std::string error;
        auto doc = ui::ProjectDocument::open(dir / pass.file, true, loader, error);
        check(doc != nullptr, "capture automation: open a project");
        if (!doc)
            continue;
        doc->prepare(48000, 64);
        rows::PluginRef plugin;
        plugin.format = "clap";
        plugin.uid = "test.automation-capture";
        plugin.name = "Automation capture";
        plugin.subtype = "effect";
        check(doc->insertPlugin(plugin, 4), "capture automation: insert a hosted device");
        const auto &devices = doc->session().model().devices;
        const auto target = std::find_if(devices.begin(), devices.end(), [&](const auto &entry) {
            return entry.name == plugin.name;
        });
        if (target == devices.end())
            continue;
        const auto id = target->id;
        auto *knobs = dynamic_cast<SilentStateKnobs *>(doc->session().instanceFor(id));
        doc->setAutomationArmed(true);
        const bool started = knobs && doc->capturePluginState() && doc->startRecording(0, 0, false);
        check(started, ("capture automation: start Arrangement Record with a stored device baseline: " +
                        doc->error()).c_str());
        if (!started) {
            doc->release();
            continue;
        }
        std::array<float, 64> left{}, right{};
        float *outputs[]{left.data(), right.data()};
        engine::AudioIo io{outputs, nullptr, 2, 0, 64};
        doc->process(io);
        const auto head = OpJournal(doc->store()).headSeq();
        const auto params = [&] {
            return doc->store().db().execAndGet("SELECT count(*) FROM plugin_params").getInt();
        };
        const auto beforeParams = params();
        using Event = engine::ParamEventKind;
        if (pass.native) {
            knobs->nativeDragWithoutEnd(.7, 0);
            if (pass.targeted)
                doc->pollParameterEdits();
        } else {
            check(doc->parameterGesture(id, "7", Event::Begin, .5) &&
                      doc->parameterGesture(id, "7", Event::Value, .7),
                  "capture automation: strip touch is still held");
        }
        io.streamTimeSamples += io.frames;
        doc->process(io);
        const auto snapshot = pass.targeted ? History::SnapshotResult{} : doc->takeSnapshot("During a touch", 1, 0);
        const bool captured = pass.targeted ? doc->capturePluginState(id) : snapshot.ok;
        check(captured, (std::string("capture automation: finish an active pass in ") + pass.file +
                         " " + doc->error()).c_str());
        const auto step = doc->ops().nextUndo();
        check(captured && step && step->label == "Record Automation" && params() == beforeParams &&
                  doc->store().db().execAndGet("SELECT count(*) FROM automation_lanes WHERE owner_kind='device'").getInt() == 1,
              "capture automation: one envelope edit and no stray static parameter edit");
        check(captured && doc->ops().undo().ok && OpJournal(doc->store()).headSeq() == head,
              "capture automation: one Undo returns to the state before the touch");
        doc->stopRecording();
        doc->release();
    }
}

void arrangementAutomation(const std::filesystem::path &dir) {
    std::string error;
    auto doc=ui::ProjectDocument::open(dir/"automation-record.adi",true,test::knobsLoader("7"),error);
    check(doc!=nullptr,"a project for Arrangement automation");
    if(!doc)return;
    doc->prepare(48000,64);
    const bool started=doc->startRecording(0,0,false);
    check(started && doc->recording() && doc->session().automationRecording(),
          "Arrangement Record starts automation with no armed tracks or audio inputs");
    if(!started)return;
    std::array<float,64> l{},r{};
    float *outputs[]{l.data(),r.data()};
    engine::AudioIo io;
    io.out=outputs;io.numOut=2;io.frames=64;
    auto block=[&] {doc->process(io);};
    block();
    const auto before=OpJournal(doc->store()).headSeq();
    const gesture::RelativeScalarSelection volume{gesture::ScalarKind::TrackVolume,4,{}, {-70,6,-150}};
    const bool touched=doc->beginMixerDrag(volume,std::nullopt,"Change Track Volume");
    const bool first=doc->mixerDrag(-6);
    block();
    const bool second=doc->mixerDrag(-12);
    block();
    const bool ended=doc->endMixerDrag();
    check(touched && first && second && ended,"a touched fader previews and releases during Arrangement Record");
    check(doc->store().db().execAndGet("SELECT count(*) FROM automation_lanes WHERE owner_kind='track'"
                                        " AND owner_id=4 AND param_ref='volume'").getInt()==1,
          "first recorded touch creates a Volume envelope");
    const auto lane=doc->store().db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes"
                                                " WHERE owner_kind='track' AND owner_id=4 AND param_ref='volume'").getInt64();
    bool firstWritten=false,secondWritten=false;
    if(const auto data=doc->store().getAutomationData(lane,{})) {
        StreamReader<AutomationPoint> points(*data,FourCC::Automation);
        for(std::uint32_t i=0;i<points.count();++i)if(const auto point=points.at(i)) {
            firstWritten=firstWritten || std::abs(point->value + 6) < 1e-9;
            secondWritten=secondWritten || std::abs(point->value + 12) < 1e-9;
        }
    }
    check(firstWritten && secondWritten && !doc->session().automationOverridden(),
          "the written pass keeps both played values and follows automation on release");
    doc->stopRecording();
    check(!doc->recording() && !doc->session().automationRecording() && !doc->landingTake(),
          "stopping automation alone has no audio take to land");
    check(History(doc->store()).undo().ok && OpJournal(doc->store()).headSeq()==before &&
              doc->store().db().execAndGet("SELECT count(*) FROM automation_lanes WHERE id="+std::to_string(lane)).getInt()==0,
          "one Undo restores the curve and its absence before recording");

    doc->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'vst3','")+
        test::kKnobsUid+"','UI knobs')");
    std::vector<OpRequest> make(2);
    make[0].opType="chain.create";
    make[0].payload={{"id",3},{"track",2},{"ord",0},{"name","Devices"}};
    make[1].opType="device.insert";
    make[1].payload={{"id",3},{"chain",3},{"ord",0},{"ref",3},{"name","UI knobs"},{"latency",0}};
    check(doc->ops().submit(make).ok && doc->synchronise(),"a device to write while Arrangement Record is on");
    check(doc->startRecording(0,0,true),"automation can punch in while playing without an armed track");
    const auto beforeKnob=OpJournal(doc->store()).headSeq();
    using Event=engine::ParamEventKind;
    check(doc->parameterGesture(3,"7",Event::Begin,.5) &&
              doc->parameterGesture(3,"7",Event::Value,.7),"a device strip knob can be touched");
    block();
    check(doc->parameterGesture(3,"7",Event::End,.7),"releasing the knob completes the touch");
    const auto knobLane=doc->store().db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes"
                                                    " WHERE owner_kind='device' AND owner_id=3 AND param_ref='7'").getInt64();
    const auto wrote=[&](double value) {
        const auto data=doc->store().getAutomationData(knobLane,{});
        if(!data)return false;
        const StreamReader<AutomationPoint> points(*data,FourCC::Automation);
        for(std::uint32_t i=0;i<points.count();++i)
            if(const auto point=points.at(i);point && std::abs(point->value - value) < 1e-9)return true;
        return false;
    };
    check(wrote(.7) && !doc->session().automationOverridden() &&
              doc->store().db().execAndGet("SELECT count(*) FROM plugin_params WHERE device_id=3").getInt()==0,
          "device touch records normalized automation and leaves the manual parameter row untouched");
    const auto beforeNative=OpJournal(doc->store()).headSeq();
    block();
    if(auto *knobs=dynamic_cast<test::Knobs*>(doc->session().instanceFor(3))) {
        knobs->windowGesture(0,.35);
        knobs->windowGesture(0,.4);
    } else check(false,"the hosted editor is attached");
    doc->tick(1);
    doc->tick(2);
    check(wrote(.4) && !doc->session().automationOverridden(),
          "two gestures in one hosted-editor drain preserve the last pass");
    doc->stopRecording();
    check(doc->ops().undo().ok && wrote(.35),"the first Undo restores the previous hosted-editor pass");
    check(doc->ops().undo().ok && OpJournal(doc->store()).headSeq()==beforeNative && !wrote(.35),
          "the next Undo reverses the first hosted-editor pass");
    check(doc->ops().undo().ok && OpJournal(doc->store()).headSeq()==beforeKnob,
          "one Undo reverses the device strip pass");

    OpRequest loop;loop.opType="transport.setLoop";loop.payload={{"on",true},{"start",0},{"end",61501}};
    check(doc->ops().submit(loop).ok && doc->synchronise(),"a short loop for a held touch");
    doc->mailbox().post(ui::TransportMailbox::Command::Locate,0);
    block();
    check(doc->startRecording(0,0,true) &&
          doc->beginMixerDrag(volume,std::nullopt,"Change Track Volume") && doc->mixerDrag(-9),
          "an automation-only touch can record with looping enabled");
    for(int i=0;i<6;++i){block();doc->tick(i+2);}
    check(doc->endMixerDrag(),"release a touch held across a loop wrap");
    const auto loopLane=doc->store().db().execAndGet("SELECT coalesce(max(id),0) FROM automation_lanes"
                                                    " WHERE owner_kind='track' AND owner_id=4").getInt64();
    bool carried=false;
    if(const auto data=doc->store().getAutomationData(loopLane,{})) {
        const StreamReader<AutomationPoint> points(*data,FourCC::Automation);
        for(std::uint32_t i=0;i<points.count();++i)
            if(const auto point=points.at(i);point && point->time==0 && std::abs(point->value + 9) < 1e-9)carried=true;
    }
    check(carried,"the held value is recorded at the next loop start");
    check(doc->recording() && doc->session().automationRecording() && !doc->landingTake(),
          "polling keeps an automation-only recording open");
    doc->release();
    doc->tick(9);
    check(!doc->recording() && !doc->session().automationRecording() && !doc->landingTake(),
          "device release stops an automation-only recording without trying to land a take");
}
void recordedAutomationLinear(const std::filesystem::path &dir) {
    class ContinuousAndSwitch final : public device::DeviceInstance {
      public:
        ContinuousAndSwitch() {
            identity_.name = "Knob and switch";
            identity_.format = "test";
            params_[0].id = "7";
            params_[0].name = "Cutoff";
            params_[0].defaultValue = device::ParamValue::fromNormalized(0.5);
            params_[1].id = "8";
            params_[1].name = "Mode";
            params_[1].shape = device::ParamShape::Switch;
            params_[1].stepCount = 2;
            params_[1].defaultValue = device::ParamValue::fromNormalized(0.0);
        }
        const device::DeviceIdentity &identity() const noexcept override { return identity_; }
        bool loaded() const noexcept override { return true; }
        void process(const engine::NodeIo &io) noexcept override { device::passThrough(io); }
        std::int32_t paramCount() const noexcept override { return 2; }
        const device::ParamDescriptor *paramAt(std::int32_t index) const noexcept override {
            return index >= 0 && index < 2 ? &params_[static_cast<std::size_t>(index)] : nullptr;
        }
        device::ParamValue getParam(const std::string &id) const noexcept override {
            for (std::size_t i = 0; i < 2; ++i)
                if (params_[i].id == id)
                    return device::ParamValue::fromNormalized(values_[i].load(std::memory_order_relaxed));
            return {};
        }
        bool setParam(const std::string &id, const device::ParamValue &value) override {
            for (std::size_t i = 0; i < 2; ++i)
                if (params_[i].id == id) {
                    values_[i].store(value.normalized, std::memory_order_relaxed);
                    return true;
                }
            return false;
        }

      private:
        device::DeviceIdentity identity_;
        std::array<device::ParamDescriptor, 2> params_;
        std::array<std::atomic<double>, 2> values_{{0.5, 0.0}};
    };
    const auto loader = [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
        return request.ref && request.ref->uid == "test.sc546" ? std::make_unique<ContinuousAndSwitch>() : nullptr;
    };
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "sc546-linear.adi", true, loader, error);
    check(doc != nullptr, "SC-546: open project");
    if (!doc)
        return;
    doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'vst3','test.sc546','Knob and switch')");
    std::vector<OpRequest> setup(2);
    setup[0].opType = "chain.create";
    setup[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
    setup[1].opType = "device.insert";
    setup[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "Knob and switch"}, {"latency", 0}};
    check(doc->ops().submit(setup).ok && doc->synchronise(), "SC-546: insert test device");

    doc->prepare(48000, 64);
    check(doc->startRecording(0, 0, false), "SC-546: start automation recording");
    std::array<float, 64> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    auto block = [&] { doc->process(io); };
    block(); // sample 64

    const gesture::RelativeScalarSelection volume{gesture::ScalarKind::TrackVolume, 4, {}, {-70, 6, -150}};
    check(doc->beginMixerDrag(volume, std::nullopt, "Change Track Volume") &&
              doc->mixerDrag(-3) && doc->mixerDrag(-6),
          "SC-546: same-buffer fader moves coalesce");
    block(); // sample 128
    check(doc->mixerDrag(-12), "SC-546: second-buffer fader move");
    block(); // sample 192
    check(doc->endMixerDrag(), "SC-546: release fader");

    const auto volumeLane = doc->store().db().execAndGet(
        "SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_kind='track' AND owner_id=4 AND param_ref='volume'").getInt64();
    constexpr auto kLinear = static_cast<std::uint8_t>(engine::CurveShape::Linear);
    constexpr auto kHold = static_cast<std::uint8_t>(engine::CurveShape::Hold);
    bool coalesced = true, faderStartLinear = false, faderSecondLinear = false;
    if (const auto data = doc->store().getAutomationData(volumeLane, {})) {
        const StreamReader<AutomationPoint> points(*data, FourCC::Automation);
        for (std::uint32_t i = 0; i < points.count(); ++i)
            if (const auto pt = points.at(i)) {
                if (std::abs(pt->value + 3.0) < 1e-9)
                    coalesced = false;
                if (std::abs(pt->value + 6.0) < 1e-9 && pt->curve == kLinear)
                    faderStartLinear = true;
                if (std::abs(pt->value + 12.0) < 1e-9 && pt->curve == kLinear)
                    faderSecondLinear = true;
            }
    }
    const auto program = engine::compileAutomation(doc->session().model(), 48000.0);
    const auto *volumeProgram = program ? program->lane(volumeLane) : nullptr;
    const double midFader = volumeProgram ? engine::valueAt(*volumeProgram, 96) : 0.0;
    check(coalesced && faderStartLinear && faderSecondLinear && std::abs(midFader + 9.0) < 0.05,
          "SC-546: recorded fader move writes one Linear point per buffer and interpolates smoothly");

    using Event = engine::ParamEventKind;
    block(); // sample 256
    check(doc->parameterGesture(3, "7", Event::Begin, 0.5) &&
              doc->parameterGesture(3, "7", Event::Value, 0.2),
          "SC-546: continuous knob move 1");
    block(); // sample 320
    check(doc->parameterGesture(3, "7", Event::Value, 0.8), "SC-546: continuous knob move 2");
    block(); // sample 384
    check(doc->parameterGesture(3, "7", Event::End, 0.8), "SC-546: release continuous knob");

    const auto knobLane = doc->store().db().execAndGet(
        "SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_kind='device' AND owner_id=3 AND param_ref='7'").getInt64();
    bool knobFirstLinear = false, knobSecondLinear = false;
    if (const auto data = doc->store().getAutomationData(knobLane, {})) {
        const StreamReader<AutomationPoint> points(*data, FourCC::Automation);
        for (std::uint32_t i = 0; i < points.count(); ++i)
            if (const auto pt = points.at(i)) {
                if (std::abs(pt->value - 0.2) < 1e-9 && pt->curve == kLinear)
                    knobFirstLinear = true;
                if (std::abs(pt->value - 0.8) < 1e-9 && pt->curve == kLinear)
                    knobSecondLinear = true;
            }
    }
    const auto knobProgramAll = engine::compileAutomation(doc->session().model(), 48000.0);
    const auto *knobProgram = knobProgramAll ? knobProgramAll->lane(knobLane) : nullptr;
    const double midKnob = knobProgram ? engine::valueAt(*knobProgram, 288) : 0.0;
    check(knobFirstLinear && knobSecondLinear && std::abs(midKnob - 0.5) < 1e-3,
          "SC-546: recorded knob move writes Linear points and plays back as a straight line");

    block(); // sample 448
    check(doc->parameterGesture(3, "8", Event::Begin, 0.0) &&
              doc->parameterGesture(3, "8", Event::Value, 1.0),
          "SC-546: stepped switch toggle");
    block(); // sample 512
    check(doc->parameterGesture(3, "8", Event::End, 1.0), "SC-546: release stepped switch");
    const auto switchLane = doc->store().db().execAndGet(
        "SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_kind='device' AND owner_id=3 AND param_ref='8'").getInt64();
    bool switchHeld = false;
    if (const auto data = doc->store().getAutomationData(switchLane, {})) {
        const StreamReader<AutomationPoint> points(*data, FourCC::Automation);
        for (std::uint32_t i = 0; i < points.count(); ++i)
            if (const auto pt = points.at(i); pt && std::abs(pt->value - 1.0) < 1e-9 && pt->curve == kHold)
                switchHeld = true;
    }
    check(switchHeld, "SC-546: stepped switch keeps Hold curve");
    doc->stopRecording();
    doc->release();
}
void recordedAutomationHoldsWhileStationary(const std::filesystem::path &dir) {
    struct HoldKnobs final : SilentStateKnobs {
        using SilentStateKnobs::SilentStateKnobs;
        void nativeMove(double v) {
            controls.setParam(paramAt(0)->id, device::ParamValue::fromNormalized(v));
            broadcastParam(0, engine::ParamEventKind::Value, v);
        }
        void nativeEnd(double v) { broadcastParam(0, engine::ParamEventKind::End, v); }
    };
    HoldKnobs *nativeDevice = nullptr;
    const auto loader = [&](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
        if (!request.ref || request.ref->uid != "test.sc546.hold")
            return nullptr;
        auto created = std::make_unique<HoldKnobs>("7");
        nativeDevice = created.get();
        return created;
    };
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "sc546-hold.adi", true, loader, error);
    check(doc != nullptr, "SC-546 hold: open project");
    if (!doc)
        return;
    doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'vst3','test.sc546.hold','Hold knobs')");
    std::vector<OpRequest> setup(2);
    setup[0].opType = "chain.create";
    setup[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
    setup[1].opType = "device.insert";
    setup[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "Hold knobs"}, {"latency", 0}};
    check(doc->ops().submit(setup).ok && doc->synchronise() && nativeDevice != nullptr,
          "SC-546 hold: insert test device");
    if (!nativeDevice)
        return;

    doc->prepare(48000, 64);
    check(doc->startRecording(0, 0, false), "SC-546 hold: start automation recording");
    std::array<float, 64> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    std::int64_t tickMs = 0;
    auto block = [&] { doc->process(io); };
    auto holdWithTicks = [&](int blocks) {
        for (int b = 1; b <= blocks; ++b) {
            block();
            if (b % 12 == 0) {
                tickMs += 16;
                doc->tick(tickMs);
            }
        }
    };

    // 1. Mixer fader: move to -6 dB, hold still for 1.0 s with 60 Hz tick(), then move to -18 dB.
    block(); // sample 64
    const gesture::RelativeScalarSelection volume{gesture::ScalarKind::TrackVolume, 4, {}, {-70, 6, -150}};
    check(doc->beginMixerDrag(volume, std::nullopt, "Change Track Volume") && doc->mixerDrag(-6),
          "SC-546 hold: initial mixer fader move");
    holdWithTicks(750); // 1.0 s at 48 kHz -> sample 48064
    check(doc->mixerDrag(-18), "SC-546 hold: mixer fader move after 1 s pause");
    block();
    check(doc->endMixerDrag(), "SC-546 hold: release mixer fader");

    const auto volumeLane = doc->store().db().execAndGet(
        "SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_kind='track' AND owner_id=4 AND param_ref='volume'").getInt64();
    std::uint32_t faderPointCount = 0;
    if (const auto data = doc->store().getAutomationData(volumeLane, {})) {
        const StreamReader<AutomationPoint> points(*data, FourCC::Automation);
        faderPointCount = points.count();
    }
    const auto faderProgramAll = engine::compileAutomation(doc->session().model(), 48000.0);
    const auto *faderProgram = faderProgramAll ? faderProgramAll->lane(volumeLane) : nullptr;
    const double faderQ1 = faderProgram ? engine::valueAt(*faderProgram, 12064) : 0.0;
    const double faderMid = faderProgram ? engine::valueAt(*faderProgram, 24064) : 0.0;
    const double faderLate = faderProgram ? engine::valueAt(*faderProgram, 45664) : 0.0;
    const double faderEnd = faderProgram ? engine::valueAt(*faderProgram, 48064) : 0.0;
    check(std::abs(faderQ1 + 6.0) < 0.05 && std::abs(faderMid + 6.0) < 0.05 &&
              std::abs(faderLate + 6.0) < 0.05 && std::abs(faderEnd + 18.0) < 0.05 &&
              faderPointCount > 0 && faderPointCount <= 8,
          "SC-546 hold: stationary mixer fader holds flat across pause without point bloat");

    // Smooth continuous drag with 60 Hz tick() still interpolates linearly with no staircase.
    const gesture::RelativeScalarSelection pan{gesture::ScalarKind::TrackPan, 4, {}, {-1, 1, std::nullopt}};
    block();
    const auto smoothStart = doc->session().transport().position();
    check(doc->beginMixerDrag(pan, std::nullopt, "Change Track Pan") && doc->mixerDrag(0.2),
          "SC-546 hold: smooth drag start");
    for (int b = 0; b < 12; ++b)
        block();
    tickMs += 16;
    doc->tick(tickMs);
    check(doc->mixerDrag(0.6), "SC-546 hold: smooth drag middle");
    for (int b = 0; b < 12; ++b)
        block();
    tickMs += 16;
    doc->tick(tickMs);
    check(doc->mixerDrag(1.0), "SC-546 hold: smooth drag end");
    block();
    check(doc->endMixerDrag(), "SC-546 hold: smooth drag release");
    const auto panLane = doc->store().db().execAndGet(
        "SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_kind='track' AND owner_id=4 AND param_ref='pan'").getInt64();
    const auto panProgramAll = engine::compileAutomation(doc->session().model(), 48000.0);
    const auto *panProgram = panProgramAll ? panProgramAll->lane(panLane) : nullptr;
    const double panMid1 = panProgram ? engine::valueAt(*panProgram, smoothStart + 384) : -1.0;
    const double panMid2 = panProgram ? engine::valueAt(*panProgram, smoothStart + 1152) : -1.0;
    check(std::abs(panMid1 - 0.4) < 0.05 && std::abs(panMid2 - 0.8) < 0.05,
          "SC-546 hold: continuous drag with 60 Hz ticks keeps linear interpolation");

    // 2. Device strip continuous knob: move to 0.2, hold 1.0 s with 60 Hz tick(), move to 0.8.
    using Event = engine::ParamEventKind;
    block();
    const auto knobStart = doc->session().transport().position();
    check(doc->parameterGesture(3, "7", Event::Begin, 0.5) &&
              doc->parameterGesture(3, "7", Event::Value, 0.2),
          "SC-546 hold: device strip knob initial move");
    holdWithTicks(750);
    const auto knobMove2 = doc->session().transport().position();
    check(doc->parameterGesture(3, "7", Event::Value, 0.8), "SC-546 hold: device strip knob move after pause");
    block();
    check(doc->parameterGesture(3, "7", Event::End, 0.8), "SC-546 hold: release device strip knob");

    const auto knobLane = doc->store().db().execAndGet(
        "SELECT coalesce(max(id),0) FROM automation_lanes WHERE owner_kind='device' AND owner_id=3 AND param_ref='7'").getInt64();
    const auto knobProgramAll = engine::compileAutomation(doc->session().model(), 48000.0);
    const auto *knobProgram = knobProgramAll ? knobProgramAll->lane(knobLane) : nullptr;
    const double knobMid = knobProgram ? engine::valueAt(*knobProgram, (knobStart + knobMove2) / 2) : 0.0;
    const double knobLate = knobProgram ? engine::valueAt(*knobProgram, knobMove2 - 2400) : 0.0;
    const double knobEnd = knobProgram ? engine::valueAt(*knobProgram, knobMove2) : 0.0;
    check(std::abs(knobMid - 0.2) < 1e-3 && std::abs(knobLate - 0.2) < 1e-3 && std::abs(knobEnd - 0.8) < 1e-3,
          "SC-546 hold: stationary device strip knob holds flat across pause");

    // 3. Hosted plug-in window (nativeWrites_): Begin+Value(0.2), hold 1.0 s with 60 Hz tick(), Value(0.8) delivered on tick().
    block();
    const auto nativeStart = doc->session().transport().position();
    nativeDevice->nativeDragWithoutEnd(0.2, 0);
    tickMs += 16;
    doc->tick(tickMs);
    holdWithTicks(750);
    const auto nativeMove2 = doc->session().transport().position();
    nativeDevice->nativeMove(0.8);
    tickMs += 16;
    doc->tick(tickMs);
    block();
    nativeDevice->nativeEnd(0.8);
    tickMs += 16;
    doc->tick(tickMs);

    const auto nativeProgramAll = engine::compileAutomation(doc->session().model(), 48000.0);
    const auto *nativeProgram = nativeProgramAll ? nativeProgramAll->lane(knobLane) : nullptr;
    const double nativeMid = nativeProgram ? engine::valueAt(*nativeProgram, (nativeStart + nativeMove2) / 2) : 0.0;
    const double nativeLate = nativeProgram ? engine::valueAt(*nativeProgram, nativeMove2 - 2400) : 0.0;
    const double nativeEnd = nativeProgram ? engine::valueAt(*nativeProgram, nativeMove2) : 0.0;
    check(std::abs(nativeMid - 0.2) < 1e-3 && std::abs(nativeLate - 0.2) < 1e-3 && std::abs(nativeEnd - 0.8) < 1e-3,
          "SC-546 hold: stationary hosted plug-in control holds flat across pause");

    doc->stopRecording();
    doc->release();
}
void mixerDragAfterSessionLaunchKeepsOverride(const std::filesystem::path &dir) {
    const auto projectPath = dir / "sc549-drag.adi";
    const auto wavPath = dir / "tone.wav";
    {
        std::vector<float> samples(48000 * 2, 0.5f);
        audio::WavWriter wav(wavPath, 48000, 2, audio::WavFormat::Float32);
        wav.write(samples.data(), 48000);
        wav.close();
    }
    {
        StoreError storeErr{};
        auto store = Store::createNewProject(projectPath, storeErr);
        check(store != nullptr, "SC-549 drag: create fixture project");
        if (!store)
            return;
        store->db().exec(
            "INSERT INTO scenes(id,ord,name) VALUES(10,0,'Launch');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'tone','tone.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db) VALUES"
            "(101,4,'audio',0,23063040,0.0),(102,5,'audio',0,23063040,0.0);"
            "INSERT INTO audio_clips(clip_id,media_id,src_len_frames) VALUES(101,1,48000),(102,1,48000);"
            "INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(4,10,101),(5,10,102);"
            "INSERT INTO clip_launch(clip_id,launch_quant,ram_mode) VALUES(101,1,1),(102,1,1);"
            "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,default_value) VALUES"
            "(1,'track',4,'volume',1,'real',0.0),(2,'track',5,'volume',1,'real',0.0);");
        AutomationPoint pt{};
        pt.point_id = 1;
        pt.time = 0;
        pt.value = -6.0;
        pt.curve = 1;
        const auto blob = writeStream<AutomationPoint>(
            FourCC::Automation, std::span<const AutomationPoint>(&pt, 1), 1,
            StreamFlags::SortedByTime | StreamFlags::TimeIsNanos);
        check(store->putAutomationData(1, std::nullopt, blob) && store->putAutomationData(1, 101, blob) &&
                  store->putAutomationData(2, std::nullopt, blob) && store->putAutomationData(2, 102, blob),
              "SC-549 drag: store arrangement and clip automation");
    }

    std::string error;
    auto doc = ui::ProjectDocument::open(projectPath, false, {}, error);
    check(doc != nullptr && doc->session().launchIncarnation() != 0,
          "SC-549 drag: open persisted Session project");
    if (!doc)
        return;
    const auto incarnation = doc->session().launchIncarnation();
    doc->prepare(48000, 64);
    std::array<float, 64> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;

    const auto slotPress = [&](std::int64_t trackId, std::int64_t clipId) {
        engine::LaunchRequest req;
        req.kind = engine::LaunchRequestKind::SlotPress;
        req.track = trackId;
        req.scene = 10;
        req.clip = clipId;
        req.incarnation = incarnation;
        return doc->session().postLaunchGesture(std::array{req});
    };

    // Sub-case A: launch clip 101 on track 4, then drag track 4 Volume via UI drag before tick().
    check(slotPress(4, 101), "SC-549 drag: launch clip 101");
    doc->process(io);
    const gesture::RelativeScalarSelection track4Vol{gesture::ScalarKind::TrackVolume, 4, {}, {-70, 6, -150}};
    check(doc->beginMixerDrag(track4Vol, std::nullopt, "Change Track Volume") &&
              doc->mixerDrag(-12) && doc->endMixerDrag(),
          "SC-549 drag: drag track 4 Volume before tick");
    check(doc->session().overriddenLanes().contains(1) && doc->view().current()->automationOverridden,
          "SC-549 drag: override set immediately after endMixerDrag");
    doc->tick(16);
    check(doc->session().overriddenLanes().contains(1) && doc->view().current()->automationOverridden,
          "SC-549 drag: next tick preserves manual override from UI mixer drag");

    // Sub-case B: override track 5 Volume, then relaunch track 5 clip 102 while track 4 is being dragged.
    // Committing track 4's drag must re-enable track 5 immediately while keeping track 4 overridden.
    const gesture::RelativeScalarSelection track5Vol{gesture::ScalarKind::TrackVolume, 5, {}, {-70, 6, -150}};
    check(doc->beginMixerDrag(track5Vol, std::nullopt, "Change Track Volume") &&
              doc->mixerDrag(-15) && doc->endMixerDrag(),
          "SC-549 drag: override track 5 Volume");
    doc->tick(32);
    check(doc->session().overriddenLanes().contains(2), "SC-549 drag: track 5 Volume is overridden");

    check(doc->beginMixerDrag(track4Vol, std::nullopt, "Change Track Volume") && doc->mixerDrag(-10),
          "SC-549 drag: begin second drag on track 4");
    check(slotPress(5, 102), "SC-549 drag: launch track 5 clip 102 during track 4 drag");
    doc->process(io);
    check(doc->endMixerDrag(), "SC-549 drag: commit second drag on track 4");
    check(!doc->session().overriddenLanes().contains(2) && doc->session().overriddenLanes().contains(1),
          "SC-549 drag: promote re-enables relaunched track 5 lane immediately and keeps track 4 overridden");
    doc->tick(48);
    check(!doc->session().overriddenLanes().contains(2) && doc->session().overriddenLanes().contains(1),
          "SC-549 drag: state remains consistent after next tick");
    doc->release();
}
void arrangementRecord(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "record.adi", true, {}, error);
    check(doc != nullptr, "a project to record into");
    if (!doc)
        return;
    doc->prepare(48000, 64);
    const auto armed = [&](std::int64_t id, bool on) {
        OpRequest r;
        r.opType = "track.setArm";
        r.payload = {{"id", id}, {"armed", on}};
        return doc->ops().submit(r).ok && doc->synchronise();
    };
    doc->setAutomationArmed(false);
    check(!doc->startRecording(0, 2, false) && doc->error() == "Arm a track to record into it.",
          "with nothing armed, Record says to arm a track");
    doc->setAutomationArmed(true);
    check(armed(4, true), "3 Audio armed");
    check(!doc->startRecording(0, 0, false) && doc->error().find("no inputs") != std::string::npos,
          "a device with no inputs is refused");
    // walk-B B3: the armed track stored as "# Audio" (as Insert Audio Track names one) shows "3 Audio".
    {
        OpRequest rename;
        rename.opType = "track.rename";
        rename.payload = {{"id", 4}, {"name", "# Audio"}};
        check(doc->ops().submit(rename).ok && doc->synchronise(), "3 Audio stored as \"# Audio\"");
    }
    const auto clipsBefore = doc->store().db().execAndGet("SELECT count(*) FROM clips").getInt();
    doc->setInputChannels(1);
    check(doc->startRecording(0, 1, false) && doc->recording(), "Record starts with one input");
    std::array<float, 64> in{}, l{}, r{};
    const float *inputs[]{in.data()};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    std::int64_t stream = 0;
    bool microphoneSilent = true;
    for (int b = 0; b < 32; ++b) {
        for (int i = 0; i < 64; ++i)
            in[static_cast<std::size_t>(i)] = static_cast<float>((stream + i) % 17) / 32.f - .25f;
        io.streamTimeSamples = stream;
        doc->process(io);
        microphoneSilent = microphoneSilent &&
            std::all_of(l.begin(), l.end(), [](float sample) { return sample == 0.f; }) &&
            std::all_of(r.begin(), r.end(), [](float sample) { return sample == 0.f; });
        stream += 64;
    }
    check(doc->mailbox().playing(), "the Record command started the transport");
    check(microphoneSilent, "SC-249: recording on a new audio track does not monitor the input");
    doc->stopRecording();
    check(!doc->recording() && doc->landingTake(), "stopped, the take is landing");
    std::optional<ui::ProjectDocument::TakeLanded> landed;
    for (int i = 0; i < 5000 && !landed; ++i) {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
        doc->tick(i);
        landed = doc->takeLanded();
        if (!landed)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (landed && !landed->ok)
        std::printf("take: %s\n", landed->message.c_str());
    check(landed && landed->ok && landed->clips.size() == 1 && landed->message == "Recorded one take.",
          "the take lands on the timer, once");
    check(!doc->takeLanded(), "and is reported once");
    auto &db = doc->store().db();
    check(db.execAndGet("SELECT count(*) FROM clips").getInt() == clipsBefore + 1 && landed &&
              db.execAndGet("SELECT track_id FROM clips WHERE id=" + std::to_string(landed->clips.front())).getInt64() == 4,
          "one clip on the armed track");
    const auto *track = doc->view().current()->findTrack(4);
    check(track != nullptr && track->clips.size() == 1 && track->clips.front()->name == "3 Audio",
          "the clip is named after its track as its header shows it (\"# Audio\" shows \"3 Audio\"), and the view shows it");
    check(doc->ops().canUndo() && doc->ops().undo().ok && doc->synchronise() &&
              db.execAndGet("SELECT count(*) FROM clips").getInt() == clipsBefore,
          "one Undo takes the whole take back");
    // A locate mid-take lands the recorded prefix and reports why recording stopped.
    const auto before = std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator{});
    check(doc->startRecording(0, 1, true) && doc->recording(), "Record while playing");
    for (int b = 0; b < 4; ++b) {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
    }
    const auto heldInput = in;
    doc->mailbox().post(ui::TransportMailbox::Command::Locate, 48000);
    std::optional<ui::ProjectDocument::TakeLanded> failed;
    for (int i = 0; i < 5000 && !failed; ++i) {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
        doc->tick(i);
        failed = doc->takeLanded();
        if (!failed)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(failed && failed->ok && failed->clips.size() == 1 &&
              failed->message.find("Kept the audio") != std::string::npos &&
              failed->message.find("jumped") != std::string::npos && !doc->recording(),
          "a locate mid-take ends recording, warns about the discontinuity and places the prefix");
    if (failed && failed->ok && failed->clips.size() == 1) {
        SQLite::Statement path(db, "SELECT m.rel_path FROM audio_clips a JOIN media_files m ON m.id=a.media_id "
                                   "WHERE a.clip_id=?");
        path.bind(1, failed->clips.front());
        if (!path.executeStep())
            throw std::runtime_error("placed recording has no media");
        audio::WavReader saved(media::projectFolder(doc->store()) / media::pathFromUtf8(path.getColumn(0).getString()));
        std::array<float, 256> samples{};
        bool exact = saved.frames() == samples.size() &&
                     saved.read(samples.data(), static_cast<std::uint32_t>(samples.size())) == samples.size();
        for (std::size_t i = 0; i < samples.size(); ++i)
            exact = exact && samples[i] == heldInput[i % heldInput.size()];
        check(exact, "the placed WAV contains exactly the four blocks accepted before the locate");
        check(doc->ops().undo().ok && doc->synchronise() &&
                  db.execAndGet("SELECT count(*) FROM clips").getInt() == clipsBefore,
              "one Undo removes the whole interrupted take");
    }
    check(std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator{}) == before,
          "and leaves no private take in the project's folder");
    // A driver may stop delivering callbacks without a user pressing Stop.
    check(doc->startRecording(0, 1, true), "Record again");
    for (int b = 0; b < 4; ++b) {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
    }
    doc->release();
    std::optional<ui::ProjectDocument::TakeLanded> settled;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (int i = 0; !settled && std::chrono::steady_clock::now() < deadline; ++i) {
        doc->tick(i);
        settled = doc->takeLanded();
        if (!settled)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(settled && settled->ok && !doc->recording() && !doc->landingTake(),
          "the document timer lands the take after device loss without another audio callback");
}
void loopClockAdmission(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "loop-clock.adi", true, {}, error);
    if (!doc)
        throw std::runtime_error(error);
    OpRequest brace;
    brace.opType = "transport.setLoop";
    const auto setBrace = [&](std::int64_t end) {
        brace.payload = {{"on", true}, {"start", 0}, {"end", end}};
        if (!doc->ops().submit(brace).ok || !doc->synchronise())
            throw std::runtime_error("could not set the recording brace");
    };
    doc->prepare(48000, 64);
    setBrace(1);
    engine::AudioRecordingSpec request;
    check(!doc->session().configureArrangementLoopRecording(request, error),
          "SC-27: the one-frame playback extension does not create a recordable musical brace");

    setBrace(textproj::kPPQ);
    if (!doc->session().setExternalTempo(doc->store(), 60.0))
        throw std::runtime_error(doc->session().error());
    check(!doc->session().configureArrangementLoopRecording(request, error) &&
              error.find("authored tempo") != std::string::npos,
          "SC-27: a performed clock different from the authored clock refuses loop recording");
    if (!doc->session().setExternalTempo(doc->store(), std::nullopt))
        throw std::runtime_error(doc->session().error());
    check(doc->session().configureArrangementLoopRecording(request, error) && request.loop &&
              request.loop->beginSample == 0 && request.loop->endSample == 24000 && request.loop->tempo,
          "SC-27: the restored authored clock provides the published loop bounds and immutable map");
    doc->release();
}
void deviceRecordingGap(const std::filesystem::path &dir, bool oversized) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "gap.adi", true, {}, error);
    if (!doc)
        throw std::runtime_error(error);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    if (!doc->ops().submit(arm).ok || !doc->synchronise())
        throw std::runtime_error("could not arm the recording gap fixture");

    constexpr std::int32_t granted = 64;
    constexpr std::uint64_t rate = 48000;
    device::DeviceCore driver;
    if (!driver.open(*doc, static_cast<double>(rate), granted, granted).opened)
        throw std::runtime_error("could not open the synthetic recording device");
    doc->setInputChannels(1);
    if (!doc->startRecording(0, 1, false))
        throw std::runtime_error(doc->error());

    std::array<float, granted + 1> input{}, left{}, right{};
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    const auto block = [&](float signal, std::int32_t frames, std::uint64_t start, int xruns) {
        input.fill(signal);
        const auto time = 1'000'000'000 + (start * 1'000'000'000 + rate / 2) / rate;
        driver.process(outputs, 2, inputs, 1, frames, {}, {{time}, xruns});
    };
    block(0.125f, granted, 0, 0);
    const auto missing = oversized ? granted + 1 : granted;
    if (oversized) {
        block(0.25f, missing, granted, 0);
        check(driver.oversizeRefusals() == 1 &&
                  std::all_of(left.begin(), left.end(), [](float value) { return value == 0.0f; }),
              "a refused oversized driver block silences its entire output");
    }
    // In the xrun case there was no callback for B. The device reports the
    // hardware start time of C and the incremented counter with its first PCM.
    block(0.375f, granted, static_cast<std::uint64_t>(granted + missing), oversized ? 0 : 1);
    doc->stopRecording();
    driver.close();
    const bool settled = doc->settleRecording();
    const auto take = doc->takeLanded();
    check(settled && take && take->ok && take->clips.size() == 1,
          "the driver gap leaves one usable take including the later block");
    if (!take || !take->ok || take->clips.size() != 1)
        return;

    SQLite::Statement path(doc->store().db(), "SELECT m.rel_path FROM audio_clips a JOIN media_files m "
                                              "ON m.id=a.media_id WHERE a.clip_id=?");
    path.bind(1, take->clips.front());
    if (!path.executeStep())
        throw std::runtime_error("recording gap take has no media");
    audio::WavReader saved(media::projectFolder(doc->store()) / media::pathFromUtf8(path.getColumn(0).getString()));
    std::array<float, granted * 3 + 1> pcm{};
    const auto expected = static_cast<std::uint32_t>(granted * 2 + missing);
    const auto frames = saved.read(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
    const bool exact = frames == expected && saved.frames() == expected &&
        std::all_of(pcm.begin(), pcm.begin() + granted, [](float value) { return value == 0.125f; }) &&
        std::all_of(pcm.begin() + granted, pcm.begin() + granted + missing, [](float value) { return value == 0.0f; }) &&
        std::all_of(pcm.begin() + granted + missing, pcm.begin() + expected, [](float value) { return value == 0.375f; });
    if (!exact)
        std::printf("%s: WAV has %llu frames, sample %d is %.3f, status \"%s\"\n",
                    oversized ? "oversized B" : "missing B", static_cast<unsigned long long>(saved.frames()),
                    granted, static_cast<double>(pcm[granted]), take->message.c_str());
    check(exact, oversized ? "oversized B is replaced by 65 frames of silence between A and C"
                           : "missing B is replaced by 64 frames of silence between A and C");
    check(take->message.find(std::to_string(missing) + " frames") != std::string::npos &&
              take->message.find("take frame 64") != std::string::npos,
          "the recording reports the exact missing length and take position");
}
void loopRecord(const std::filesystem::path &dir, bool retimeBeforeLanding = false) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "loop.adi", true, {}, error);
    check(doc != nullptr, "SC-27: a project to record its loop");
    if (!doc)
        return;
    constexpr int blockFrames = 64, loopFrames = 16000, partialFrames = 640;
    constexpr auto loopEnd = textproj::kPPQ / 2;
    // The playback clock uses 90 BPM before the first stored tempo event too.
    std::vector<OpRequest> setup(4);
    setup[0].opType = "project.removeTempoEvent";
    setup[0].payload = {{"pos", 0}};
    setup[1].opType = "project.insertTempoEvent";
    setup[1].payload = {{"pos", 2 * textproj::kPPQ}, {"bpm", 90.0}};
    setup[2].opType = "track.setArm";
    setup[2].payload = {{"id", 4}, {"armed", true}};
    setup[3].opType = "transport.setLoop";
    setup[3].payload = {{"on", true}, {"start", 0}, {"end", loopEnd}};
    if (!doc->ops().submit(setup).ok || !doc->synchronise())
        throw std::runtime_error("could not prepare loop recording");
    const auto workFolder = dir / "capture";
    std::filesystem::create_directory(workFolder);
    doc->prepare(48000, blockFrames);
    const bool started = doc->startRecording(0, 1, false, 0, media::pathUtf8(workFolder), audio::WavFormat::Pcm24);
    check(started && doc->recording(), "SC-27: Record starts an audio take with the loop on");
    if (!started) {
        doc->release();
        return;
    }

    std::array<float, blockFrames> input{}, left{}, right{};
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = blockFrames;
    for (int frame = 0; frame < 2 * loopFrames + partialFrames; frame += blockFrames) {
        input.fill(static_cast<float>(1 + frame / loopFrames) / 8.0f);
        io.streamTimeSamples = frame;
        doc->process(io);
    }
    doc->release();
    if (retimeBeforeLanding)
        doc->store().db().exec("UPDATE tempo_map SET bpm=120.0");
    const bool settled = doc->settleRecording();
    const auto landed = doc->takeLanded();
    if (retimeBeforeLanding) {
        check(settled && landed && !landed->ok && landed->message.find("tempo changed") != std::string::npos &&
                  landed->message.find(media::pathUtf8(workFolder)) != std::string::npos &&
                  doc->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
              "SC-27: a changed authored clock refuses attachment and reports the recovery folder");
        bool retained = false;
        for (const auto &entry : std::filesystem::directory_iterator(workFolder)) {
            if (!entry.is_directory())
                continue;
            const auto wavPath = entry.path() / "take-0.wav";
            if (std::filesystem::is_regular_file(wavPath)) {
                audio::WavReader wav(wavPath);
                retained = wav.frames() == 2 * loopFrames + partialFrames;
            }
        }
        check(retained, "SC-27: the complete raw loop WAV survives a clock refusal");
        return;
    }
    if (landed && !landed->ok)
        std::printf("loop take: %s\n", landed->message.c_str());
    check(settled && landed && landed->ok && landed->message.find("3 passes") != std::string::npos &&
              landed->clips.size() == 1,
          "SC-27: two full passes and a final partial pass land");

    auto &db = doc->store().db();
    const auto takeLanes = [&] {
        return db.execAndGet("SELECT count(*) FROM lanes WHERE track_id=4 AND kind='take'").getInt();
    };
    check(takeLanes() == 3, "SC-27: three separate take lanes");
    {
        SQLite::Statement takes(db, "SELECT a.src_start_frames, a.src_len_frames, c.length_ticks, a.warp_enabled, a.warp_mode, "
                                    "a.warp_markers, c.name, l.name FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                                    "JOIN lanes l ON l.id=c.lane_id "
                                    "WHERE c.track_id=4 AND c.lane_id IS NOT NULL ORDER BY a.src_start_frames");
        bool allPasses = true, warped = true, named = true;
        for (int pass = 0; pass < 3; ++pass) {
            if (!takes.executeStep()) {
                allPasses = false;
                break;
            }
            warped = warped && takes.getColumn(3).getInt() == 1 && takes.getColumn(4).getString() == "beats" &&
                     !takes.getColumn(5).isNull();
            named = named && takes.getColumn(6).getString() == "3 Audio" && takes.getColumn(7).getString() == "Lane";
            allPasses = allPasses && takes.getColumn(0).getInt() == pass * loopFrames &&
                        takes.getColumn(1).getInt() == (pass < 2 ? loopFrames : partialFrames) &&
                        (pass == 2 || takes.getColumn(2).getInt64() == loopEnd);
        }
        check(allPasses && !takes.executeStep(), "SC-27: each lane references exactly its source interval");
        check(allPasses && warped, "SC-248: every pass admits Beats Warp on the frozen 90 BPM render clock");
        check(allPasses && named, "SC-564: fresh lanes are named Lane and each pass takes the displayed track name");
    }
    if (landed && landed->ok && landed->clips.size() == 1) {
        SQLite::Statement selected(db, "SELECT a.src_start_frames, a.src_len_frames, m.rel_path, c.fade_in_ticks, c.fade_out_ticks, c.name "
                                       "FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                                       "JOIN media_files m ON m.id=a.media_id WHERE c.id=? AND c.lane_id IS NULL");
        selected.bind(1, landed->clips.front());
        const bool hasMain = selected.executeStep();
        check(hasMain && selected.getColumn(0).getInt() == 2 * loopFrames &&
                  selected.getColumn(1).getInt() == partialFrames && selected.getColumn(5).getString() == "3 Audio",
              "SC-27: the visible main clip selected is the final pass");
        if (hasMain) {
            check(selected.getColumn(3).getInt64() == 0 && selected.getColumn(4).getInt64() == 0 &&
                      db.execAndGet("SELECT count(*) FROM clips WHERE track_id=4 AND lane_id IS NULL AND name='3 Audio'").getInt() == 2,
                  "ADR-0272: loop Stop leaves the named final pass and preceding tail unfaded");
            const auto relative = selected.getColumn(2).getString();
            check(relative == "Samples/Recorded/3 Audio 0001.wav" && std::filesystem::is_empty(workFolder),
                  "SC-27: the shared WAV uses the displayed track name and the private capture is cleaned");
            audio::WavReader wav(media::projectFolder(doc->store()) / media::pathFromUtf8(relative));
            std::array<float, 1> sample{};
            bool exact = wav.frames() == 2 * loopFrames + partialFrames && wav.channels() == 1 &&
                         wav.format() == audio::WavFormat::Pcm24;
            for (int pass = 0; pass < 3 && exact; ++pass) {
                wav.seek(static_cast<std::uint64_t>(pass * loopFrames));
                exact = wav.read(sample.data(), 1) == 1 && sample.front() == static_cast<float>(pass + 1) / 8.0f;
            }
            check(exact, "SC-27: the shared WAV holds all three passes in capture order");
        }
    }
    if (takeLanes() == 3) {
        const auto firstPass = db.execAndGet(
            "SELECT c.id FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
            "WHERE c.track_id=4 AND c.lane_id IS NOT NULL AND a.src_start_frames=0").getInt64();
        SQLite::Statement secondTake(db,
            "SELECT c.lane_id FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
            "WHERE c.track_id=4 AND c.lane_id IS NOT NULL AND a.src_start_frames=?");
        secondTake.bind(1, loopFrames);
        if (!secondTake.executeStep())
            throw std::runtime_error("second recorded take is absent from its lane");
        const auto secondLane = secondTake.getColumn(0).getInt64();
        secondTake.reset();
        const auto apply = [&](clip_edit::PreparedEdit edit) {
            const auto result = doc->ops().commitPrepared(std::move(edit), clip_edit::commitPrepared);
            if (!result.ok)
                std::printf("comp edit: %s\n", result.error.c_str());
            return result.ok && doc->synchronise();
        };
        const auto wholeFirstPass = [&](Store &store) {
            SQLite::Statement whole(store.db(), "SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                "WHERE c.track_id=4 AND c.lane_id IS NULL AND c.pos_ticks=0 AND c.length_ticks=? "
                "AND a.src_start_frames=0 AND a.src_len_frames=? AND a.warp_enabled=1 "
                "AND c.name='3 Audio' AND c.fade_in_ticks=0 AND c.fade_out_ticks=0");
            whole.bind(1, loopEnd);
            whole.bind(2, loopFrames);
            return whole.executeStep() && whole.getColumn(0).getInt() == 1;
        };
        const auto swipedSecondPass = [&](Store &store) {
            SQLite::Statement copied(store.db(), "SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                "WHERE c.track_id=4 AND c.lane_id IS NULL AND c.pos_ticks=? AND c.length_ticks=? "
                "AND a.src_start_frames=? AND a.warp_enabled=1 AND c.content_offset_ticks=? "
                "AND c.name='3 Audio' AND c.fade_in_ticks=0 AND c.fade_out_ticks=0");
            copied.bind(1, loopEnd / 4);
            copied.bind(2, loopEnd / 2);
            copied.bind(3, loopFrames);
            copied.bind(4, loopEnd / 4);
            return copied.executeStep() && copied.getColumn(0).getInt() == 1;
        };
        const auto recordedHead = History(doc->store()).head();
        const bool chose = apply(clip_edit::prepareChooseTake(doc->store(), firstPass, 48000));
        check(chose && wholeFirstPass(doc->store()) && takeLanes() == 3,
              "CT-04: choose a whole recorded pass through the document's captured edit path");
        if (chose) {
            const auto chosenHead = History(doc->store()).head();
            const bool swiped = apply(clip_edit::prepareTakeToMain(doc->store(), 4, secondLane,
                                                                  {0, loopEnd * 3 / 4}, {0, loopEnd / 4}, 48000));
            check(swiped && swipedSecondPass(doc->store()) && takeLanes() == 3,
                  "CT-04 and ADR-0272: a reverse swipe composes named Warp audio with both edges unfaded");
            if (swiped) {
                const auto copy = dir / "Comp Copy.adi";
                const bool saved = doc->saveCopy(copy, true);
                auto reopened = saved ? ui::ProjectDocument::open(copy, false, {}, error) : nullptr;
                check(reopened && swipedSecondPass(reopened->store()),
                      "CT-04: Save a Copy and reopen retains the current named comp before any Undo");
                check(reopened && reopened->ops().undo().ok && reopened->synchronise() && wholeFirstPass(reopened->store()),
                      "CT-04: one Undo after reopen restores the saved whole-pass choice");
                check(doc->ops().undo().ok && doc->synchronise() && History(doc->store()).head() == chosenHead &&
                          wholeFirstPass(doc->store()), "CT-04: one Undo restores the whole-pass choice");
            }
            check(doc->ops().undo().ok && doc->synchronise() && History(doc->store()).head() == recordedHead,
                  "CT-04: one more Undo restores the recorder's initial comp");
        }
    }
    for (int remaining = 2; remaining >= 0; --remaining) {
        const auto next = doc->ops().nextUndo();
        if (!next || next->label != "Record" || !doc->ops().undo().ok) {
            check(false, "SC-27: each pass is a separate Record undo step");
            break;
        }
        check(takeLanes() == remaining, "SC-27: one Undo removes exactly one pass");
    }
    const auto undo = doc->ops().nextUndo();
    check(takeLanes() == 0 && db.execAndGet("SELECT count(*) FROM clips WHERE track_id=4").getInt() == 0 &&
              (!undo || undo->label != "Record"),
          "SC-27: exactly three recording undo steps restore the original track");

    engine::AudioRecordingPreview preview;
    preview.startSample = 108;
    preview.loop = engine::AudioRecordingLoop{100, 132};
    const auto completed = preview.latestPass(88);
    const auto partial = preview.latestPass(112);
    check(completed.startSample == 100 && completed.sourceStartFrame == 56 && completed.frames == 32 &&
              partial.startSample == 100 && partial.sourceStartFrame == 88 && partial.frames == 24,
          "SC-27: the live waveform uses wrapped pass bounds and cumulative file offsets");
}
// A loop recording is corrected for the device's round trip, as a linear take is (SC-22). What the
// player heard at a moment of a pass reaches the input the round trip later, so each pass's take
// reads the shared file that much further on, into the next pass; the last pass ends that much
// earlier. Before, every pass was placed as captured and sounded late by the whole round trip.
void loopRecordWithDeviceLatency(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "loop-latency.adi", true, {}, error);
    check(doc != nullptr, "SC-27, SC-22: a project to record its loop with device latency");
    if (!doc)
        return;
    constexpr int blockFrames = 64, loopFrames = 16000, partialFrames = 640, latency = 192;
    constexpr auto loopEnd = textproj::kPPQ / 2;
    std::vector<OpRequest> setup(5);
    setup[0].opType = "project.removeTempoEvent";
    setup[0].payload = {{"pos", 0}};
    setup[1].opType = "project.insertTempoEvent";
    setup[1].payload = {{"pos", 2 * textproj::kPPQ}, {"bpm", 90.0}};
    setup[2].opType = "track.setArm";
    setup[2].payload = {{"id", 4}, {"armed", true}};
    setup[3].opType = "track.setMonitorMode";
    setup[3].payload = {{"id", 4}, {"mode", 0}};
    setup[4].opType = "transport.setLoop";
    setup[4].payload = {{"on", true}, {"start", 0}, {"end", loopEnd}};
    if (!doc->ops().submit(setup).ok || !doc->synchronise())
        throw std::runtime_error("could not prepare loop recording with latency");
    doc->prepare(48000, blockFrames);
    const bool started = doc->startRecording(0, 1, false, latency);
    check(started && doc->recording(), "SC-27, SC-22: Record starts a loop take with the device's round trip");
    if (!started) {
        doc->release();
        return;
    }
    // The input carries what was played: the value of the pass the player heard, the round trip late.
    // Before the first heard sample the input holds what came before the take.
    const auto played = [](int frame) {
        return frame < latency ? 0.875f : static_cast<float>(1 + (frame - latency) / loopFrames) / 8.0f;
    };
    std::array<float, blockFrames> input{}, left{}, right{};
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = blockFrames;
    constexpr int captured = 2 * loopFrames + partialFrames;
    for (int frame = 0; frame < captured; frame += blockFrames) {
        for (int i = 0; i < blockFrames; ++i)
            input[static_cast<std::size_t>(i)] = played(frame + i);
        io.streamTimeSamples = frame;
        doc->process(io);
    }
    std::shared_ptr<const engine::AudioRecordingPreview> preview;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        preview = doc->session().recording().preview();
        if (!preview || preview->peaks.frames < static_cast<std::uint64_t>(captured)) {
            preview.reset();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } while (!preview && std::chrono::steady_clock::now() < deadline);
    doc->release();
    const bool settled = doc->settleRecording();
    const auto landed = doc->takeLanded();
    if (landed && !landed->ok)
        std::printf("loop latency take: %s\n", landed->message.c_str());
    check(settled && landed && landed->ok && landed->message.find("3 passes") != std::string::npos &&
              landed->clips.size() == 1,
          "SC-27, SC-22: the loop take with device latency lands its three passes");
    if (!landed || !landed->ok)
        return;
    auto &db = doc->store().db();
    SQLite::Statement takes(db, "SELECT c.pos_ticks, a.src_start_frames, a.src_len_frames, m.rel_path "
                                "FROM clips c JOIN audio_clips a ON a.clip_id=c.id JOIN media_files m ON m.id=a.media_id "
                                "WHERE c.track_id=4 AND c.lane_id IS NOT NULL ORDER BY a.src_start_frames");
    bool shifted = true, heard = true;
    for (int pass = 0; pass < 3; ++pass) {
        if (!takes.executeStep()) {
            shifted = false;
            break;
        }
        const auto source = takes.getColumn(1).getInt64(), length = takes.getColumn(2).getInt64();
        shifted = shifted && takes.getColumn(0).getInt64() == 0 && source == pass * loopFrames + latency &&
                  length == (pass < 2 ? loopFrames : partialFrames - latency);
        // The first and the last sample each take plays is the pass the player heard there.
        audio::WavReader wav(media::projectFolder(doc->store()) / media::pathFromUtf8(takes.getColumn(3).getString()));
        std::array<float, 1> sample{};
        for (const auto at : {source, source + length - 1}) {
            wav.seek(static_cast<std::uint64_t>(at));
            heard = heard && wav.read(sample.data(), 1) == 1 && sample.front() == static_cast<float>(pass + 1) / 8.0f;
        }
    }
    check(shifted && !takes.executeStep(),
          "SC-22: each pass's take reads the file the round trip later, and the last pass ends that much earlier");
    check(heard, "SC-22: every pass plays at the time it was heard, with nothing of the pass before or after");
    SQLite::Statement main(db, "SELECT a.src_start_frames, a.src_len_frames FROM clips c "
                               "JOIN audio_clips a ON a.clip_id=c.id WHERE c.id=? AND c.lane_id IS NULL");
    main.bind(1, landed->clips.front());
    check(main.executeStep() && main.getColumn(0).getInt64() == 2 * loopFrames + latency &&
              main.getColumn(1).getInt64() == partialFrames - latency,
          "SC-22: the main lane's copy is the corrected last pass");
    check(preview != nullptr, "SC-20: the live waveform of the loop take was published");
    if (preview) {
        const auto drawn = preview->latestPass(captured);
        check(drawn.startSample == 0 && drawn.sourceStartFrame == std::uint64_t{2 * loopFrames + latency} &&
                  drawn.frames == std::uint64_t{partialFrames - latency},
              "SC-20, SC-22: the waveform drawn while recording is the corrected part of the last pass");
    }
}
void loopRecordCountsAudiblePasses(const std::filesystem::path &dir) {
    std::string error;
    auto doc=ui::ProjectDocument::open(dir/"loop-pass-count.adi",true,{},error);
    if(!doc)throw std::runtime_error(error);
    constexpr int rate=48000, block=64, loopFrames=128;
    const auto end=doc->view().current()->tempo->secondsToTicks(static_cast<double>(loopFrames)/rate);
    std::vector<OpRequest> setup(3);
    setup[0].opType="track.setArm";
    setup[0].payload={{"id",4},{"armed",true}};
    setup[1].opType="track.setMonitorMode";
    setup[1].payload={{"id",4},{"mode",0}};
    setup[2].opType="transport.setLoop";
    setup[2].payload={{"on",true},{"start",0},{"end",end}};
    if(!doc->ops().submit(setup).ok || !doc->synchronise())throw std::runtime_error(doc->error());
    doc->prepare(rate,block);
    if(!doc->startRecording(0,1,false,-loopFrames))throw std::runtime_error(doc->error());
    std::array<float,block> input{},left{},right{};
    input.fill(0.25f);
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(),right.data()};
    for(int frame=0;frame<loopFrames+block;frame+=block)
        doc->process({outputs,inputs,2,1,block,frame});
    doc->release();
    const auto settled=doc->settleRecording();
    const auto landed=doc->takeLanded();
    check(settled && landed && landed->ok && landed->clips.size()==1 &&
          doc->store().db().execAndGet("SELECT count(*) FROM clips WHERE track_id=4 AND lane_id IS NOT NULL").getInt()==1,
          "F3: an early corrected loop pass can be wholly empty while the next one lands");
    check(landed && landed->message.find("Recorded one pass of the loop.")!=std::string::npos,
          "F3: the recording status counts the passes that landed, ignoring the empty leading pass");
}
void refusedRecordingKeepsAudio(const std::filesystem::path &dir, bool loop = false) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "record.adi", true, {}, error);
    check(doc != nullptr, "a project for testing refused recording publication");
    if (!doc)
        return;
    constexpr int blockFrames = 64, blocks = 4;
    doc->prepare(48000, blockFrames);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    if (!doc->ops().submit(arm).ok || !doc->synchronise())
        throw std::runtime_error("could not arm the audio track");
    if (loop) {
        OpRequest brace;
        brace.opType = "transport.setLoop";
        const auto end = doc->view().current()->tempo->secondsToTicks(2.0 * blockFrames / 48000.0);
        brace.payload = {{"on", true}, {"start", 0}, {"end", end}};
        if (!doc->ops().submit(brace).ok || !doc->synchronise())
            throw std::runtime_error("could not set the loop brace");
    }

    // The recorder can write its private directory, but placing the take needs Samples/Recorded.
    const auto project = media::projectFolder(doc->store());
    std::filesystem::create_directories(project / "Samples");
    const auto obstruction = project / "Samples" / "Recorded";
    {
        std::ofstream file(obstruction);
        if (!(file << "not a directory"))
            throw std::runtime_error("could not obstruct recording publication");
    }
    const auto recovery = dir / media::pathFromUtf8("Recover\xc3\xa9");
    if (!doc->startRecording(0, 1, false, 0, media::pathUtf8(recovery)))
        throw std::runtime_error(doc->error());
    std::filesystem::path capture;
    for (const auto &entry : std::filesystem::directory_iterator(recovery))
        if (entry.is_directory() && media::pathUtf8(entry.path().filename()).starts_with(".adi-record-"))
            capture = entry.path();
    if (capture.empty())
        throw std::runtime_error("recording did not make a private directory in the configured recovery folder");

    std::array<float, blockFrames> samples{}, left{}, right{};
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = static_cast<float>(i % 17) / 32.f - .25f;
    const float *inputs[]{samples.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = blockFrames;
    for (int block = 0; block < blocks; ++block) {
        io.streamTimeSamples = static_cast<std::int64_t>(block) * blockFrames;
        doc->process(io);
    }
    doc->release();
    const bool settled = doc->settleRecording();
    const auto landed = doc->takeLanded();
    check(settled && landed && !landed->ok && landed->clips.empty() &&
              landed->message.find(media::pathUtf8(capture)) != std::string::npos,
          "a take that cannot attach reports the full location of its retained capture");
    check(doc->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
          "refused publication adds no media row");
    const auto file = capture / "take-0.wav";
    const bool retained = std::filesystem::is_regular_file(file);
    check(retained, "refused publication leaves the original WAV on disk");
    if (retained) {
        audio::WavReader reader(file);
        std::array<float, blockFrames * blocks> saved{};
        bool exact = reader.frames() == saved.size() && reader.channels() == 1 &&
                     reader.read(saved.data(), static_cast<std::uint32_t>(saved.size())) == saved.size();
        for (std::size_t i = 0; i < saved.size(); ++i)
            exact = exact && saved[i] == samples[i % samples.size()];
        check(exact, "the saved but unplaced WAV still holds all captured PCM");
    }
}
// SC-679: audio and MIDI recorded in one pass. The audio cannot be placed, as with a full drive, so it
// stays in the recording folder. The played notes are still added where they were played, and the
// message says so. Both the plain take and the loop take. With nothing played, the plain take adds an
// empty MIDI clip, as a take whose audio is added does, and the loop take is refused as before.
void refusedRecordingKeepsMidi(const std::filesystem::path &dir, bool loop, bool played = true,
                              bool refuseMidi = false, bool releaseOnly = false) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "record.adi", true, {}, error);
    check(doc != nullptr, "SC-679: a project for a mixed take whose audio cannot be added");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr int frames = 64;
    const auto end = doc->view().current()->tempo->secondsToTicks(4.0 * frames / 48000.0);
    if (!set("track.setArm", {{"id", 2}, {"armed", true}}) || !set("track.setArm", {{"id", 4}, {"armed", true}}) ||
        !set("track.setMonitorMode", {{"id", 2}, {"mode", 0}}) ||
        !set("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) ||
        (loop && !set("transport.setLoop", {{"on", true}, {"start", 0}, {"end", end}})) || !doc->synchronise())
        throw std::runtime_error("could not configure the mixed take");
    doc->prepare(48000, frames);
    // Placing the audio needs Samples/Recorded. A file in its place refuses the audio, as a full drive does.
    const auto project = media::projectFolder(doc->store());
    std::filesystem::create_directories(project / "Samples");
    {
        std::ofstream file(project / "Samples" / "Recorded");
        if (!(file << "not a directory"))
            throw std::runtime_error("could not obstruct recording publication");
    }
    const auto recovery = dir / "recordings";
    if (!doc->startRecording(0, 1, false, 0, media::pathUtf8(recovery)))
        throw std::runtime_error(doc->error());
    std::array<float, frames> in{}, left{}, right{};
    in.fill(.25f);
    const float *inputs[]{in.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    block();
    if (played)
        check(doc->session().enqueueMidiInput(80, {0, engine::EventType::NoteOn, 1, 64, 9, 0, 1.0}, 80) &&
                  doc->session().enqueueMidiInput(112, {0, engine::EventType::NoteOff, 1, 64, 9, 0, 64 / 127.0}, 112),
              "SC-679: one note is played while the take records");
    // The device loses one block of input, so the kept WAV has a silent stretch the message must name.
    io.unmeasuredInputGap = true;
    block();
    io.unmeasuredInputGap = false;
    for (int i = 0; i < (loop ? 5 : 1); ++i)
        block();
    if (releaseOnly) {
        // Only consume the first event. The take still contains the played
        // note, while Capture MIDI has only the release after its watermark.
        std::vector<engine::MidiMemorySnapshot> history;
        if (!doc->session().readMidiHistories(history, error) || history.size() != 1 ||
            history.front().events.size() != 2 || history.front().events.back().event.type != engine::EventType::NoteOff)
            throw std::runtime_error("expected one note in the live history");
        history.front().events.resize(1);
        doc->session().consumeMidiHistories(history);
    }
    // The WAV cannot be published. Fail the fallback MIDI write as well, without
    // changing which tracks are armed or what the running input has heard.
    if (refuseMidi)
        doc->store().db().exec("CREATE TEMP TRIGGER refuse_midi BEFORE INSERT ON main.clips "
                               "WHEN NEW.kind='midi' BEGIN SELECT RAISE(ABORT,'MIDI write refused'); END");
    doc->stopRecording();
    block();
    if (!refuseMidi)
        doc->release();
    check(doc->settleRecording(), "SC-679: the mixed take settles");
    std::filesystem::path capture;
    for (const auto &entry : std::filesystem::directory_iterator(recovery))
        if (entry.is_directory() && media::pathUtf8(entry.path().filename()).starts_with(".adi-record-"))
            capture = entry.path();
    const auto landed = doc->takeLanded();
    if (landed && !landed->ok)
        std::printf("SC-679 %s take: %s\n", loop ? "loop" : "plain", landed->message.c_str());
    auto &db = doc->store().db();
    const auto midiClips = [&] {
        return db.execAndGet("SELECT count(*) FROM clips WHERE track_id=2 AND kind='midi'").getInt();
    };
    check(landed && landed->warns() &&
              landed->message.find("64 frames of audio lost at take frame") != std::string::npos,
          "SC-679: the window is told to show the message, and it names the silence in the kept WAV");
    if (refuseMidi) {
        db.exec("DROP TRIGGER refuse_midi");
        check(landed && !landed->ok && midiClips() == 0 && !capture.empty() &&
                  landed->message.find(media::pathUtf8(capture)) != std::string::npos &&
                  landed->message.find("The MIDI could not be added") != std::string::npos &&
                  landed->message.find("MIDI write refused") != std::string::npos &&
                  landed->message.find("The MIDI was added") == std::string::npos,
              "SC-679: refusing both keeps the audio location and explains the MIDI refusal");
        if (releaseOnly) {
            check(landed && landed->message.find("Capture MIDI") == std::string::npos && !doc->canCaptureMidi(),
                  "SC-58: a refused take cannot promise recovery from a remaining note end");
            const auto empty = doc->captureRecentMidi(0, false);
            check(!empty.ok && empty.message.find("No new MIDI") != std::string::npos,
                  "SC-58: the release was retained but cannot create a clip");
            doc->release();
            return;
        }
        check(doc->session().midiHistoryAvailable(2) && !doc->session().midiHistoryAvailable(3),
              "SC-58: only the MIDI track with recent input has a capture available");
        check(landed && landed->message.find("Capture MIDI") != std::string::npos && doc->canCaptureMidi(),
              "SC-58: the warning points to Capture MIDI while the played input is available");
        const auto caught = doc->captureRecentMidi(0, false);
        if (!caught.ok)
            std::printf("SC-58: Capture MIDI after refusal: %s\n", caught.message.c_str());
        check(caught.ok && caught.clips.size() == 1 && midiClips() == 1 &&
                  !doc->session().midiHistoryAvailable(2),
              "SC-58: after the write obstruction clears, Capture MIDI still adds the note");
        if (caught.ok && caught.clips.size() == 1) {
            const auto detail = engine::readClipDetails(doc->store(), caught.clips.front(), true, true);
            check(detail.clip && detail.clip->notes.size() == 1 && detail.clip->notes.front().key == 64,
                  "SC-58: the recovered key is the one played in the refused take");
        }
        doc->release();
        return;
    }
    if (!played) {
        check(landed && landed->message.find("Capture MIDI") == std::string::npos,
              "SC-58: a take with nothing played does not promise a capture");
        if (loop)
            check(landed && !landed->ok && landed->message.starts_with("Could not add the recorded take. ") &&
                      midiClips() == 0,
                  "SC-679: a loop take with nothing played is refused as before");
        else
            check(landed && landed->ok &&
                      landed->message.find("The MIDI was added. The audio could not be added") != std::string::npos &&
                      midiClips() == 1 &&
                      engine::readClipDetails(doc->store(),
                                              db.execAndGet("SELECT id FROM clips WHERE track_id=2 AND kind='midi'")
                                                  .getInt64(),
                                              true, true)
                          .clip->notes.empty(),
                  "SC-679: a plain take with nothing played adds an empty MIDI clip");
        return;
    }
    check(landed && landed->ok && midiClips() == 1 && !landed->clips.empty(),
          loop ? "SC-679: the loop take adds its MIDI though its audio cannot be added"
               : "SC-679: the take adds its MIDI though its audio cannot be added");
    check(landed && landed->message.find("The MIDI was added. The audio could not be added") != std::string::npos &&
              !capture.empty() && landed->message.find(media::pathUtf8(capture)) != std::string::npos,
          "SC-679: the message says the MIDI was added and where the audio stayed");
    check(db.execAndGet("SELECT count(*) FROM media_files").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=4").getInt() == 0,
          "SC-679: the audio track gets no clip and no media row");
    if (landed && landed->ok && midiClips() == 1) {
        const auto clip = db.execAndGet("SELECT id FROM clips WHERE track_id=2 AND kind='midi'").getInt64();
        const auto detail = engine::readClipDetails(doc->store(), clip, true, true);
        check(detail.clip && detail.clip->posTicks == 0 && detail.clip->notes.size() == 1 &&
                  detail.clip->notes.front().key == 64,
              "SC-679: the note lands where it was played");
        // Record Quantize, on in a new song, is its own Undo step after a plain take (ADR-0286).
        const auto step = doc->ops().nextUndo();
        const bool quantized = step && step->label == "Record Quantize";
        check((!quantized || doc->ops().undo().ok) && doc->ops().undo().ok && midiClips() == 0 &&
                  doc->ops().redo().ok && midiClips() == 1,
              "SC-679: Undo removes the kept MIDI and Redo brings it back");
    }
    check(!capture.empty() && std::filesystem::is_regular_file(capture / "take-0.wav"),
          "SC-679: the WAV stays in the recording folder");
}
// SC-502: measure a click sent through a software cable with Loop and Monitor off.
// At 48 kHz the reported 114 ms spans eleven full callbacks and 192 more frames.
void calibratedOverdub(const std::filesystem::path &dir) {
    constexpr int rate = 48000, frames = 480, total = 24 * frames, delay = 5472;
    const auto record = [&](const char *file, std::int64_t compensation) {
        std::string error;
        auto doc = ui::ProjectDocument::open(dir / file, true, {}, error);
        if (!doc) throw std::runtime_error(error);
        const auto set = [&](const char *type, Payload payload) {
            OpRequest request;
            request.opType = type;
            request.payload = std::move(payload);
            return doc->ops().submit(request).ok;
        };
        if (!set("track.setArm", {{"id", 4}, {"armed", true}}) ||
            !set("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) ||
            !set("transport.setMetronome", {{"on", true}}) || !doc->synchronise() ||
            readTransportSettings(doc->store()).loopEnabled)
            throw std::runtime_error("SC-502: could not arm a linear take");
        device::DeviceCore driver;
        if (!driver.open(*doc, rate, frames, frames).opened)
            throw std::runtime_error("SC-502: could not open the software device");
        doc->setInputChannels(1);
        const auto tempo = doc->view().current()->tempo;
        const auto beat = 2 * textproj::kPPQ;
        if (!doc->startRecording(beat, 1, false, compensation)) throw std::runtime_error(doc->error());
        std::vector<float> cable(total + delay), captured(total);
        std::array<float, frames> right{};
        for (int at = 0; at < total; at += frames) {
            const float *inputs[]{cable.data() + at};
            float *outputs[]{cable.data() + at + delay, right.data()};
            driver.process(outputs, 2, inputs, 1, frames, engine::OutputChannelMap{3});
        }
        driver.close();
        const bool settled = doc->settleRecording();
        const auto landed = doc->takeLanded();
        if (!settled || !landed || !landed->ok || landed->clips.size() != 1)
            throw std::runtime_error("SC-502: expected one recorded clip");
        SQLite::Statement row(doc->store().db(),
            "SELECT c.pos_ticks,a.src_start_frames,m.rel_path FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
            "JOIN media_files m ON m.id=a.media_id WHERE c.id=?");
        row.bind(1, landed->clips.front());
        if (!row.executeStep()) throw std::runtime_error("SC-502: missing take");
        audio::WavReader saved(media::projectFolder(doc->store()) / media::pathFromUtf8(row.getColumn(2).getString()));
        if (saved.channels() != 1 || saved.frames() != total || saved.read(captured.data(), total) != total)
            throw std::runtime_error("SC-502: incomplete loopback file");
        const auto onset = [](auto first, auto last) {
            const auto click = std::find_if(first, last, [](float v) { return std::abs(v) > .1f; });
            if (click == last) throw std::runtime_error("SC-502: missing click");
            return click - first;
        };
        const auto sent = onset(cable.begin() + delay, cable.end());
        check(sent < frames, "SC-502: the metronome clicks in the first block of the beat");
        const auto returned = onset(captured.begin(), captured.end());
        const auto placed = std::llround(tempo->ticksToSeconds(row.getColumn(0).getInt64()) * rate);
        const auto grid = std::llround(tempo->ticksToSeconds(beat) * rate);
        return placed - row.getColumn(1).getInt64() + returned - grid - sent;
    };
    const auto measured = record("calibrate.adi", 0);
    check(measured == delay, "SC-502: uncompensated take is late by exactly the cable delay");
    check(record("overdub.adi", measured) == 0, "SC-502: the compensated transient lands on the emitted click");
}

// `startSample` 0 is the take most songs begin with: Record from 1.1.1. The correction then reaches
// before the song's start, and the clip must hide those first samples instead of landing late.
void recordWithDeviceLatency(const std::filesystem::path &dir, int startSample = 48000) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "overdub.adi", true, {}, error);
    check(doc != nullptr, "SC-22: a project to record an overdub");
    if (!doc)
        return;
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    OpRequest monitor;
    monitor.opType = "track.setMonitorMode";
    monitor.payload = {{"id", 4}, {"mode", 0}};
    check(doc->ops().submit(arm).ok && doc->ops().submit(monitor).ok && doc->synchronise(),
          "SC-22: arm the audio track with Monitor Off for loopback compensation");

    constexpr int rate = 48000, frames = 64;
    constexpr int referenceClick = 256;
    constexpr int inputLatency = 64, outputLatency = 128;
    constexpr int delayedClick = referenceClick + inputLatency + outputLatency;
    constexpr int captureFrames = 512;
    doc->prepare(rate, frames);
    const auto tempo = doc->view().current()->tempo;
    const auto insert = tempo->secondsToTicks(static_cast<double>(startSample) / rate);
    const bool started = doc->startRecording(insert, 1, false, inputLatency + outputLatency);
    check(started, "SC-22: start a take with the driver's reported round-trip latency");
    if (!started)
        return;

    std::array<float, frames> input{}, left{}, right{};
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    for (int blockStart = 0; blockStart < captureFrames; blockStart += frames) {
        input.fill(0);
        if (delayedClick >= blockStart && delayedClick < blockStart + frames)
            input[static_cast<std::size_t>(delayedClick - blockStart)] = 0.75f;
        io.streamTimeSamples = blockStart;
        doc->process(io);
    }
    const auto previewDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    std::shared_ptr<const engine::AudioRecordingPreview> preview;
    do {
        preview = doc->session().recording().preview();
        if (!preview)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (!preview && std::chrono::steady_clock::now() < previewDeadline);
    doc->release();
    check(doc->settleRecording(), "SC-22: settle the overdub after the device closes");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && landed->clips.size() == 1, "SC-22: the overdub lands");
    if (!landed || !landed->ok || landed->clips.size() != 1)
        return;
    SQLite::Statement take(doc->store().db(),
                           "SELECT c.pos_ticks, m.rel_path, a.src_start_frames, a.src_len_frames FROM clips c "
                           "JOIN audio_clips a ON a.clip_id=c.id "
                           "JOIN media_files m ON m.id=a.media_id WHERE c.id=?");
    take.bind(1, landed->clips.front());
    check(take.executeStep(), "SC-22: the overdub has a timeline position and a media file");
    if (!take.hasRow())
        return;

    const auto mediaPath = media::projectFolder(doc->store()) / media::pathFromUtf8(take.getColumn(1).getString());
    audio::WavReader saved(mediaPath);
    std::array<float, captureFrames> audio{};
    const auto clipStart = std::llround(tempo->ticksToSeconds(take.getColumn(0).getInt64()) * rate);
    // The clip plays the file from `sourceStart`: file frame f sounds at clipStart - sourceStart + f.
    const auto sourceStart = take.getColumn(2).getInt64(), sourceLength = take.getColumn(3).getInt64();
    const auto hidden = std::max(0, inputLatency + outputLatency - startSample);
    const auto expectedStart = std::max(0, startSample - inputLatency - outputLatency);
    check(preview && preview->startSample == clipStart,
          "SC-20, SC-22: live peaks and the placed clip share the compensated start");
    check(saved.frames() == audio.size() && saved.read(audio.data(), captureFrames) == audio.size() &&
              audio[delayedClick] == 0.75f &&
              clipStart - sourceStart + delayedClick == startSample + referenceClick,
          "SC-22: the saved impulse is unmodified and lines up with the reference click on the timeline");
    check(sourceStart == hidden && sourceLength == captureFrames - hidden,
          "SC-22: a take from the song's start hides the samples its correction puts before the start");
    if (preview) {
        const auto drawn = preview->latestPass(captureFrames);
        check(drawn.startSample == expectedStart && static_cast<std::int64_t>(drawn.sourceStartFrame) == hidden &&
                  static_cast<std::int64_t>(drawn.frames) == captureFrames - hidden,
              "SC-20, SC-22: the waveform drawn while recording is the part of the take the clip will play");
    }
}
void recordMidiWhenAudioFallsBeforeSongStart(const std::filesystem::path &dir, bool missingInput = false) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "short-mixed.adi", true, {}, error);
    if (!doc)
        throw std::runtime_error(error);
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    if (!set("track.setArm", {{"id", 2}, {"armed", true}}) ||
        !set("track.setRecordQuantize", {{"id", 2}, {"on", false}}) ||
        !set("track.setArm", {{"id", 4}, {"armed", true}}) ||
        !set("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) || !doc->synchronise())
        throw std::runtime_error("could not prepare the short mixed recording");
    constexpr int block = 64, latency = 192;
    doc->prepare(48000, block);
    const auto workFolder = dir / "capture";
    if (!doc->startRecording(0, 1, false, latency, media::pathUtf8(workFolder)))
        throw std::runtime_error(doc->error());
    std::array<float, block> input{}, left{}, right{};
    input.fill(.125f);
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io{outputs, inputs, 2, 1, block, 0};
    if (missingInput) {
        // The first callback carries playable MIDI but no physical input.
        doc->store().db().exec("CREATE TEMP TRIGGER refuse_midi BEFORE INSERT ON main.clips "
                               "WHEN NEW.kind='midi' BEGIN SELECT RAISE(ABORT,'MIDI write refused'); END");
        io.in = nullptr;
        io.numIn = 0;
        check(doc->session().enqueueMidiInput(8, {0, engine::EventType::NoteOn, 0, 60, 1, 0, 1.}, 8) &&
                  doc->session().enqueueMidiInput(24, {0, engine::EventType::NoteOff, 0, 60, 1, 0, 0.}, 24),
              "SC-679: a MIDI note arrives while the input is missing");
        doc->process(io);
        doc->tick(block);
        doc->stopRecording();
        io.streamTimeSamples += block;
        doc->process(io);
        doc->tick(2 * block);
        check(doc->settleRecording(), "SC-679: settle the take without an audio file");
        doc->store().db().exec("DROP TRIGGER refuse_midi");
        const auto result = doc->takeLanded();
        if (result) std::printf("SC-679 input refusal: %s\n", result->message.c_str());
        check(result && !result->ok && result->warns() &&
                  result->message.find("did not deliver the input channels") != std::string::npos &&
                  result->message.find("MIDI write refused") != std::string::npos &&
                  result->message.find("Try Capture MIDI") != std::string::npos,
              "SC-679: missing audio and failed MIDI give both reasons and the capture hint");
        check(doc->captureRecentMidi(0, false).ok, "SC-58: the note survives missing audio");
        doc->release();
        return;
    }
    doc->process(io);
    io.streamTimeSamples += block;
    using engine::EventType;
    if (!doc->session().enqueueMidiInput(block + 8, {0, EventType::NoteOn, 0, 60, 1, 0, .75}, block + 8) ||
        !doc->session().enqueueMidiInput(block + 24, {0, EventType::NoteOff, 0, 60, 1, 0, 0.}, block + 24))
        throw std::runtime_error("could not queue the test note");
    doc->process(io);
    doc->tick(2 * block);
    doc->release();
    const bool settled = doc->settleRecording();
    const auto landed = doc->takeLanded();
    check(settled && landed && landed->ok && landed->clips.size() == 1 &&
              landed->message.find("before its latency-corrected start") != std::string::npos &&
              landed->message.find(media::pathUtf8(workFolder)) != std::string::npos,
          "SC-22: a take wholly before song zero keeps the MIDI and reports where the audio stayed");
    if (!landed || !landed->ok || landed->clips.size() != 1)
        return;
    const auto midi = engine::readClipDetails(doc->store(), landed->clips.front(), true, true);
    bool keptWav = false;
    for (const auto &entry : std::filesystem::directory_iterator(workFolder)) {
        const auto path = entry.path() / "take-0.wav";
        if (std::filesystem::is_regular_file(path))
            keptWav = audio::WavReader(path).frames() == 2 * block;
    }
    check(midi.clip && midi.clip->trackId == 2 && midi.clip->notes.size() == 1 && midi.clip->notes.front().key == 60 &&
              keptWav && doc->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
          "SC-22: staged publication keeps the complete raw WAV and the recorded MIDI note but attaches no audio");
    check(doc->ops().undo().ok && doc->store().db().execAndGet("SELECT count(*) FROM clips WHERE track_id=2").getInt() == 0,
          "SC-22: one Undo removes the placeable MIDI take");
}
// SC-447: a take is whole while the window works. As in the program, the device's callback runs on a
// thread of its own while the owner's timer ticks, reads the live waveform and edits other tracks:
// volume, mute, a rename, a new track, a new clip, Undo. The take must hold every sample the device
// delivered, and Undo and Redo of the landed take must leave the same audio.
void takeIsWholeWhileTheOwnerWorks(const std::filesystem::path &dir) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr int rate = 48'000, block = 256;
    constexpr std::int64_t frames = 20 * rate;
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "whole-take.adi", true, {}, error);
    check(doc != nullptr, "SC-447: a project to record into");
    if (!doc)
        return;
    std::string refused;
    const auto edit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        const auto result = doc->ops().submit(request);
        if (!result.ok && refused.empty())
            refused = std::string(type) + ": " + result.error;
        return result.ok;
    };
    const bool armed = edit("track.setArm", {{"id", 4}, {"armed", true}}) &&
                       edit("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) && doc->synchronise();
    check(armed, "SC-447: arm the audio track");
    if (!armed)
        return;
    doc->prepare(rate, block);
    const bool started = doc->startRecording(0, 2, false);
    check(started, "SC-447: start the take");
    if (!started) {
        doc->release();
        return;
    }
    const auto folder = media::projectFolder(doc->store());
    std::filesystem::path written;
    for (const auto &entry : std::filesystem::directory_iterator(folder))
        if (media::pathUtf8(entry.path().filename()).starts_with(".adi-record-"))
            written = entry.path() / "take-0.wav";
    check(!written.empty(), "SC-447: the recorder made its private take folder");
    if (written.empty()) {
        doc->release();
        return;
    }
    // Exactly representable, never periodic in a block, different on each input.
    const auto sample = [](std::int64_t frame, std::size_t channel) {
        const auto mixed = (static_cast<std::uint64_t>(frame) + 1U) * (channel == 0 ? 2654435761ULL : 40503ULL);
        return static_cast<float>((mixed >> 7U) & 0xffffU) / 65536.f - 0.5f;
    };
    std::atomic<std::int64_t> delivered{0};
    std::atomic<bool> deviceDone{false};
    std::thread device([&] {
        std::array<float, block> left{}, right{}, outLeft{}, outRight{};
        const float *inputs[]{left.data(), right.data()};
        float *outputs[]{outLeft.data(), outRight.data()};
        engine::AudioIo io;
        io.in = inputs;
        io.numIn = 2;
        io.out = outputs;
        io.numOut = 2;
        const auto began = Clock::now();
        std::int64_t stream = 0;
        for (int turn = 0; stream < frames; ++turn) {
            // Faster than a device, but never past the writer: the ring holds two seconds.
            std::error_code sizeError;
            const auto size = std::filesystem::file_size(written, sizeError);
            const auto onDisk = sizeError ? 0 : static_cast<std::int64_t>(size / (2 * sizeof(float)));
            if (stream - onDisk > rate / 2) {
                if (Clock::now() - began > 3min)
                    break;
                std::this_thread::sleep_for(1ms);
                continue;
            }
            // A driver may deliver less than it granted.
            const auto wanted = turn % 37 == 0 ? std::int64_t{96} : std::int64_t{block};
            io.frames = static_cast<std::int32_t>(std::min(wanted, frames - stream));
            io.streamTimeSamples = stream;
            for (std::int32_t i = 0; i < io.frames; ++i) {
                left[static_cast<std::size_t>(i)] = sample(stream + i, 0);
                right[static_cast<std::size_t>(i)] = sample(stream + i, 1);
            }
            doc->process(io);
            stream += io.frames;
            delivered.store(stream, std::memory_order_release);
            if (turn % 8 == 0)
                std::this_thread::sleep_for(1ms);
        }
        deviceDone.store(true, std::memory_order_release);
    });
    int edits = 0, turns = 0;
    bool editsOk = true, stillRecording = true;
    std::uint64_t previewFrames = 0;
    const auto ownerBegan = Clock::now();
    while (!deviceDone.load(std::memory_order_acquire)) {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ownerBegan).count();
        doc->tick(now);
        stillRecording = stillRecording && doc->recording();
        if (const auto preview = doc->session().recording().preview())
            previewFrames = std::max(previewFrames, preview->peaks.frames);
        (void)doc->session().recording().acceptedFrames();
        switch (turns % 8) {
        case 0: editsOk = edit("mixer.setVolume", {{"id", 5}, {"db", -1.0 - turns % 12}}) && editsOk; break;
        case 1: editsOk = edit("track.setMute", {{"id", 5}, {"muted", turns % 16 == 1}}) && editsOk; break;
        case 2: editsOk = edit("track.rename", {{"id", 5}, {"name", "Turn " + std::to_string(turns)}}) && editsOk; break;
        case 3: editsOk = edit("track.create", {{"id", 1000 + turns}, {"kind", "audio"}, {"name", "Added"}}) && editsOk; break;
        case 4: editsOk = edit("clip.create", {{"id", 5000 + turns}, {"track", 2}, {"kind", "midi"},
                                               {"pos", (turns / 8) * textproj::kWhole}, {"length", textproj::kWhole}}) && editsOk; break;
        case 5: editsOk = doc->ops().undo().ok && editsOk; break;
        case 6: editsOk = edit("mixer.setPan", {{"id", 5}, {"pan", turns % 16 == 6 ? .25 : -.25}}) && editsOk; break;
        default: break;
        }
        edits += turns % 8 != 7 ? 1 : 0;
        editsOk = doc->synchronise() && editsOk;
        ++turns;
        std::this_thread::sleep_for(1ms);
    }
    device.join();
    const auto captured = delivered.load(std::memory_order_acquire);
    std::printf("whole take: %d owner turns and %d edits beside %lld frames\n", turns, edits,
                static_cast<long long>(captured));
    if (!refused.empty())
        std::printf("whole take: an edit was refused: %s\n", refused.c_str());
    check(editsOk && edits > 0, "SC-447: the owner's edits land while the take records");
    check(captured == frames && stillRecording && doc->recording() &&
              doc->session().recording().acceptedFrames() == static_cast<std::uint64_t>(frames),
          "SC-447: the recorder accepts every delivered frame and goes on recording under the owner's work");
    check(previewFrames > 0, "SC-447: the live waveform arrives while the owner works");

    doc->stopRecording();
    std::array<float, block> idleIn{}, idleLeft{}, idleRight{};
    const float *idleInputs[]{idleIn.data(), idleIn.data()};
    float *idleOutputs[]{idleLeft.data(), idleRight.data()};
    engine::AudioIo idle;
    idle.in = idleInputs;
    idle.numIn = 2;
    idle.out = idleOutputs;
    idle.numOut = 2;
    idle.frames = block;
    idle.streamTimeSamples = captured;
    doc->process(idle);
    std::optional<ui::ProjectDocument::TakeLanded> landed;
    const auto stoppedAt = Clock::now();
    while (!landed && Clock::now() - stoppedAt < 1min) {
        doc->tick(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ownerBegan).count());
        landed = doc->takeLanded();
        if (!landed)
            std::this_thread::sleep_for(1ms);
    }
    if (landed)
        std::printf("whole take: %s\n", landed->message.c_str());
    check(landed && landed->ok && landed->clips.size() == 1 && landed->message == "Recorded one take.",
          "SC-447: the take lands whole, with no interruption said");
    if (!landed || !landed->ok || landed->clips.size() != 1) {
        doc->release();
        return;
    }
    auto &db = doc->store().db();
    const auto wholeOnDisk = [&] {
        SQLite::Statement clip(db, "SELECT a.src_start_frames, a.src_len_frames, m.rel_path FROM clips c "
                                   "JOIN audio_clips a ON a.clip_id=c.id JOIN media_files m ON m.id=a.media_id "
                                   "WHERE c.track_id=4");
        if (!clip.executeStep() || clip.getColumn(0).getInt64() != 0 || clip.getColumn(1).getInt64() != frames)
            return false;
        audio::WavReader wave(folder / media::pathFromUtf8(clip.getColumn(2).getString()));
        const auto channels = static_cast<std::size_t>(wave.channels());
        if (wave.frames() != static_cast<std::uint64_t>(frames) || channels == 0 || channels > 2 || clip.executeStep())
            return false;
        std::vector<float> interleaved(static_cast<std::size_t>(block) * channels);
        for (std::int64_t at = 0; at < frames;) {
            const auto count = static_cast<std::uint32_t>(std::min<std::int64_t>(block, frames - at));
            if (wave.read(interleaved.data(), count) != count)
                return false;
            for (std::uint32_t i = 0; i < count; ++i)
                for (std::size_t channel = 0; channel < channels; ++channel)
                    if (interleaved[static_cast<std::size_t>(i) * channels + channel] != sample(at + i, channel)) {
                        std::printf("whole take: frame %lld differs on channel %zu\n",
                                    static_cast<long long>(at + i), channel);
                        return false;
                    }
            at += count;
        }
        return true;
    };
    check(wholeOnDisk(), "SC-447: the landed take is the input, sample for sample");
    const auto undo = doc->ops().nextUndo();
    check(undo && undo->label == "Record Audio" && doc->ops().undo().ok && doc->synchronise() &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=4").getInt() == 0,
          "SC-447: one Undo takes the take away");
    check(doc->ops().redo().ok && doc->synchronise() && wholeOnDisk(),
          "SC-447: Redo brings the same take back, its audio still whole on disk");
    doc->release();
}
// Even when Stop comes before another callback, the refused block belongs
// to the take as a reported range of silence at the original stream position.
enum class DeviceGap { Refused, RefusedAtStop, Unmeasured };
void refusedDeviceBlockKeepsTakeTime(const std::filesystem::path &dir, DeviceGap gap = DeviceGap::Refused) {
    const bool stopImmediately = gap == DeviceGap::RefusedAtStop;
    const bool unmeasured = gap == DeviceGap::Unmeasured;
    const auto file = unmeasured ? "unmeasured.adi" : stopImmediately ? "refused-block-stop.adi" : "refused-block.adi";
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / file, true, {}, error);
    check(doc != nullptr, "refused block: a project to record into");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    check(set("track.setArm", {{"id", 4}, {"armed", true}}) && set("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) &&
              doc->synchronise(),
          "refused block: arm the audio track");
    constexpr int granted = 256, prefix = 4 * granted;
    const int missing = unmeasured ? granted : 2 * granted;
    const int click = prefix + missing + granted + 17;
    device::DeviceCore driver;
    check(driver.open(*doc, 48000, granted, granted).opened, "refused block: the device opens at 256 frames");
    const bool started = doc->startRecording(0, 1, false);
    check(started, "refused block: start the take");
    if (!started) {
        driver.close();
        return;
    }
    std::array<float, 2 * granted> input{}, left{}, right{};
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    int fed = 0;
    const auto callback = [&](int frames) {
        for (int i = 0; i < frames; ++i)
            input[static_cast<std::size_t>(i)] = static_cast<float>(fed + i) / 8192.f;
        // SC-503: the driver reports one more loss, with no timestamps or lost
        // frame count. A later click must still line up with the engine clock.
        device::CallbackTiming timing;
        if (unmeasured) {
            timing.xrunCount = fed < prefix ? 0 : 1;
            if (fed >= prefix + missing)
                for (int i = 0; i < frames; ++i)
                    input[static_cast<std::size_t>(i)] = fed + i == click ? .75f : 0.f;
        }
        driver.process(outputs, 2, inputs, 1, frames, engine::OutputChannelMap{3}, timing);
        fed += frames;
    };
    for (int block = 0; block < 4; ++block)
        callback(granted);
    callback(missing);
    check(driver.oversizeRefusals() == (unmeasured ? 0 : 1) && driver.streamTime() == prefix + missing,
          "device gap: the stream clock counts the flagged or refused block");
    if (!stopImmediately) {
        for (int block = 0; block < 4; ++block)
            callback(granted);
    }
    const int takeFrames = fed;
    doc->stopRecording();
    if (!stopImmediately)
        callback(granted);
    driver.close();
    check(doc->settleRecording(), "refused block: settle the take");
    const auto landed = doc->takeLanded();
    if (landed)
        std::printf("refused block: %s\n", landed->message.c_str());
    check(landed && landed->ok && landed->clips.size() == 1,
          "refused block: the take lands through the device gap");
    const auto notice = std::to_string(missing) + " frames of audio lost at take frame 1024 and replaced with silence";
    check(landed && landed->message.find(notice) != std::string::npos,
          "device gap: the message gives the gap's length and position");
    if (!landed || landed->clips.size() != 1)
        return;
    SQLite::Statement take(doc->store().db(),
                           "SELECT m.rel_path FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                           "JOIN media_files m ON m.id=a.media_id WHERE c.id=?");
    take.bind(1, landed->clips.front());
    if (!take.executeStep()) {
        check(false, "refused block: the take has a file");
        return;
    }
    audio::WavReader saved(media::projectFolder(doc->store()) / media::pathFromUtf8(take.getColumn(0).getString()));
    std::vector<float> audio(static_cast<std::size_t>(saved.frames()));
    bool exact = saved.channels() == 1 && saved.frames() == static_cast<std::uint64_t>(takeFrames) &&
                 saved.read(audio.data(), static_cast<std::uint32_t>(audio.size())) == audio.size();
    for (std::size_t i = 0; exact && i < audio.size(); ++i) {
        float expected = static_cast<float>(i) / 8192.f;
        if (i >= prefix && i < static_cast<std::size_t>(prefix + missing)) expected = 0.f;
        else if (unmeasured && i >= prefix) expected = i == static_cast<std::size_t>(click) ? .75f : 0.f;
        exact = audio[i] == expected;
    }
    check(exact, unmeasured ? "SC-503: the same clip holds silence and the later click at its engine frame"
                            : "refused block: the take holds exact silence at the gap and preserves every other sample");
}
// SC-447: a cycle the driver drops never reaches ADI's stream clock, so the take cannot see it. The
// device counts its dropouts; a take during which the count rose says so when it lands, never silently
// (ADR-0271 d13/d14). A device that cannot count (-1) and a take with none add nothing.
void dropoutsWhileRecordingAreSaid(const std::filesystem::path &dir) {
    const auto take = [&](const char *file, int before, int after, int overrunsBefore = -1,
                          int overrunsAfter = -1) -> std::optional<ui::ProjectDocument::TakeLanded> {
        std::string error;
        auto doc = ui::ProjectDocument::open(dir / file, true, {}, error);
        check(doc != nullptr, "dropouts: a project to record into");
        if (!doc)
            return std::nullopt;
        OpRequest arm;
        arm.opType = "track.setArm";
        arm.payload = {{"id", 4}, {"armed", true}};
        check(doc->ops().submit(arm).ok && doc->synchronise(), "dropouts: arm the audio track");
        int dropouts = before, overruns = overrunsBefore;
        doc->deviceDropoutCount = [&dropouts] { return dropouts; };
        doc->processingOverrunCount = [&overruns] { return overruns; };
        constexpr int granted = 256;
        device::DeviceCore driver;
        check(driver.open(*doc, 48000, granted, granted).opened, "dropouts: the device opens");
        if (!doc->startRecording(0, 1, false)) {
            check(false, "dropouts: start the take");
            driver.close();
            return std::nullopt;
        }
        std::array<float, granted> input{}, left{}, right{};
        const float *inputs[]{input.data()};
        float *outputs[]{left.data(), right.data()};
        for (int block = 0; block < 4; ++block)
            driver.process(outputs, 2, inputs, 1, granted, engine::OutputChannelMap{3});
        dropouts = after;
        overruns = overrunsAfter;
        for (int block = 0; block < 4; ++block)
            driver.process(outputs, 2, inputs, 1, granted, engine::OutputChannelMap{3});
        doc->stopRecording();
        driver.process(outputs, 2, inputs, 1, granted, engine::OutputChannelMap{3});
        driver.close();
        check(doc->settleRecording(), "dropouts: settle the take");
        auto landed = doc->takeLanded();
        if (landed)
            std::printf("dropouts: %s\n", landed->message.c_str());
        doc->deviceDropoutCount = nullptr;
        doc->processingOverrunCount = nullptr;
        return landed;
    };
    const auto two = take("two-dropouts.adi", 5, 7);
    check(two && two->ok && two->clips.size() == 1 &&
              two->message.find("The audio device reported 2 dropouts while recording, so parts of the take may be "
                                "missing.") != std::string::npos,
          "dropouts: a take during which the device dropped input twice lands and says so");
    const auto one = take("one-dropout.adi", 0, 1);
    check(one && one->ok &&
              one->message.find("reported a dropout while recording, so part of the take may be missing.") !=
                  std::string::npos,
          "dropouts: one dropout is said in the singular");
    const auto none = take("no-dropouts.adi", 3, 3);
    check(none && none->ok && none->message.find("dropout") == std::string::npos,
          "dropouts: a take with no dropouts says nothing of them");
    const auto uncounted = take("uncounted.adi", -1, -1);
    check(uncounted && uncounted->ok && uncounted->message.find("dropout") == std::string::npos,
          "dropouts: a device that cannot count its dropouts adds nothing");
    // A callback that overran its time is the computer falling behind, not the device dropping input:
    // the take says which (JUCE's AudioDeviceManager::getXRunCount adds the two together).
    const auto behind = take("fell-behind.adi", 4, 4, 1, 3);
    check(behind && behind->ok && behind->message.find("dropout") == std::string::npos &&
              behind->message.find("The computer fell behind processing audio 2 times while recording, so parts of "
                                   "the take may be missing.") != std::string::npos,
          "dropouts: processing overruns are said as the computer falling behind, not as device dropouts");
    const auto both = take("both-causes.adi", 0, 1, 0, 1);
    check(both && both->ok && both->message.find("reported a dropout while recording") != std::string::npos &&
              both->message.find("fell behind processing audio once") != std::string::npos,
          "dropouts: a device dropout and an overrun are each said once");
}
// ADR-0271 d13/d14: a take recovered after a crash lands saying where the disk could not keep up, in the
// words a live take uses. The take is made by the engine's recorder on the project (its free-space check
// holds the writer, as a slow disk would, so the small ring fills and three blocks become a gap) and is
// left on disk unplaced, as a crash leaves it; the document then recovers and lands it.
void recoveredTakeSaysItsGaps(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    const auto file = dir / "recovered-gaps.adi";
    std::string error;
    {
        auto created = ui::ProjectDocument::open(file, true, {}, error);
        check(created != nullptr, "recovered gaps: a project to recover into");
        if (!created)
            return;
        OpRequest arm;
        arm.opType = "track.setArm";
        arm.payload = {{"id", 4}, {"armed", true}};
        check(created->ops().submit(arm).ok && created->synchronise(), "recovered gaps: arm the audio track");
    }
    const auto root = dir / "takes";
    fs::create_directories(root);
    constexpr std::uint32_t block = 128;
    constexpr std::int64_t songStart = 12 * 48000;
    constexpr std::uint64_t total = 7 * block;
    const auto sample = [](std::uint64_t frame) { return static_cast<float>(frame + 1) / 8192.f; };
    engine::recording_recovery::LaunchTake launch;
    {
        StoreError opened{};
        auto store = Store::open(file, opened);
        check(store != nullptr, "recovered gaps: open the project for the engine's recorder");
        if (!store)
            return;
        // Declared before the Session, so that the writer never outlives them.
        std::atomic<unsigned> spaceChecks{0};
        std::atomic<bool> holdWriter{true};
        engine::Session session;
        struct Release {
            std::atomic<bool> &hold;
            ~Release() { hold.store(false); }
        } release{holdWriter};
        engine::SessionSpec format{2, 48000, static_cast<int>(block)};
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, format)) {
            check(false, "recovered gaps: load the project into the engine");
            return;
        }
        engine::AudioRecordingSpec request;
        request.workFolder = root;
        request.sampleRate = 48000;
        request.maxFrames = block;
        request.ringFrames = 2 * block;
        request.targets = {{4, {0}}};
        request.freeSpace = [&](const fs::path &) -> std::optional<std::uintmax_t> {
            if (spaceChecks.fetch_add(1) > 0)
                while (holdWriter.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return std::uintmax_t{1} << 40;
        };
        if (!adi::recording::configureRecovery(*store, request, error) || !session.startRecording(request, error)) {
            check(false, error.c_str());
            return;
        }
        session.transport().locate(songStart);
        session.transport().play();
        std::array<float, block> source{};
        const float *inputs[]{source.data()};
        std::array<float, 2 * block> out{};
        float *outputs[]{out.data(), out.data() + block};
        std::uint64_t stream = 0;
        const auto feed = [&] {
            for (std::uint32_t frame = 0; frame < block; ++frame)
                source[frame] = sample(stream + frame);
            engine::AudioIo io;
            io.in = inputs;
            io.numIn = 1;
            io.out = outputs;
            io.numOut = 2;
            io.frames = static_cast<int>(block);
            io.streamTimeSamples = static_cast<std::int64_t>(stream);
            session.process(io);
            stream += block;
        };
        // Two blocks fill the ring; the next three find no room: one gap of 384 frames (8 ms) at frame 256.
        for (int count = 0; count < 5; ++count)
            feed();
        holdWriter.store(false);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (session.recording().queuedFrames() != 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        for (int count = 0; count < 2; ++count)
            feed();
        session.recording().stop();
        engine::AudioIo idle;
        idle.frames = 1;
        idle.out = outputs;
        idle.numOut = 2;
        session.process(idle);
        std::optional<engine::AudioRecordingResult> recorded;
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
             !recorded && std::chrono::steady_clock::now() < until;) {
            recorded = session.recording().poll();
            if (!recorded)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(recorded && recorded->failure == engine::RecordingFailure::None && recorded->frames == total &&
                  recorded->gaps().size() == 1,
              "recovered gaps: the slow disk left one gap in the take, which went on");
        if (!recorded || recorded->gaps().size() != 1)
            return;
        launch.directory = recorded->directory();
        launch.recordingId = recorded->recordingId();
        launch.sourceProject = request.sourceProject;
        launch.projectUuid = request.recoveryProjectUuid;
        launch.tracks = {4};
    } // The take stays on disk, unplaced, as a crash leaves it; the project is closed.
    auto doc = ui::ProjectDocument::open(file, false, {}, error);
    check(doc != nullptr, "recovered gaps: reopen the project");
    if (!doc)
        return;
    check(doc->startTakeRecovery(launch), "recovered gaps: start recovering the take");
    check(doc->settleRecording(), "recovered gaps: the recovery lands");
    const auto landed = doc->takeLanded();
    if (landed)
        std::printf("recovered gaps: %s\n", landed->message.c_str());
    check(landed && landed->ok && landed->clips.size() == 1 &&
              landed->message.rfind("Recovered the interrupted audio recording.", 0) == 0 &&
              landed->message.find(" The disk could not keep up once: 8 ms of input is silence in the take, at "
                                   "0:12.0 in the song.") != std::string::npos,
          "recovered gaps: the recovered take lands and says its gap, as a live take does");
    if (!landed || landed->clips.size() != 1)
        return;
    SQLite::Statement take(doc->store().db(), "SELECT m.rel_path FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                                              "JOIN media_files m ON m.id=a.media_id WHERE c.id=?");
    take.bind(1, landed->clips.front());
    if (!take.executeStep()) {
        check(false, "recovered gaps: the take has a file");
        return;
    }
    audio::WavReader saved(media::projectFolder(doc->store()) / media::pathFromUtf8(take.getColumn(0).getString()));
    std::vector<float> heard(static_cast<std::size_t>(saved.frames()));
    bool exact = saved.channels() == 1 && saved.frames() == total &&
                 saved.read(heard.data(), static_cast<std::uint32_t>(heard.size())) == heard.size();
    for (std::size_t frame = 0; exact && frame < heard.size(); ++frame)
        exact = heard[frame] == (frame >= 256 && frame < 640 ? 0.f : sample(frame));
    check(exact, "recovered gaps: the placed take holds the input at its time and silence in the gap");
}
void mixedRecordingLatency(const std::filesystem::path &dir) {
    constexpr int rate = 48000, frames = 64, reportedSamples = 32;
    constexpr const char *setting = "audio.driverErrorCompensationMs";
    settings::AppSettings preferences(appdata::App::Daw, dir / "device-dec.json");
    std::string error;
    check(preferences.set(setting, 150.0, {}, error) && preferences.set(setting, -150.0, {}, error) &&
              !preferences.set(setting, 150.01, {}, error),
          "SC-255: Settings accepts both 150 ms bounds and refuses values outside them");
    check(engine::recordingLatencyCorrection(reportedSamples, rate, 150.0) == 7232 &&
              engine::recordingLatencyCorrection(reportedSamples, rate, -150.0) == -7168 &&
              engine::recordingLatencyCorrection(reportedSamples, rate, 150.01) == reportedSamples,
          "SC-255: the 48 kHz correction uses the same bounds as Settings");
    struct Case { double milliseconds; int capturedAt; std::int64_t correctedStart; const char *file; };
    const std::array examples{Case{1.25, 128, 36, "positive-dec.adi"},
                              Case{-1.25, 128, 156, "negative-dec.adi"},
                              Case{111.90, 8192, 2789, "calibrated-dec.adi"}};
    for (const auto &example : examples) {
        if (!preferences.set(setting, example.milliseconds, {}, error))
            throw std::runtime_error(error);
        auto doc = ui::ProjectDocument::open(dir / example.file, true, {}, error);
        if (!doc)
            throw std::runtime_error(error);
        const auto set = [&](const char *type, Payload payload) {
            OpRequest request;
            request.opType = type;
            request.payload = std::move(payload);
            if (!doc->ops().submit(request).ok)
                throw std::runtime_error("could not configure the latency fixture");
        };
        struct Target { int id, mode; bool keep; std::int64_t start; };
        const std::array targets{Target{4, 0, true, example.correctedStart}, Target{5, 2, true, example.capturedAt},
                                 Target{8, 1, false, example.correctedStart}};
        set("track.create", {{"id", 8}, {"kind", "audio"}, {"name", "Monitored"}});
        for (const auto &track : targets) {
            set("track.setArm", {{"id", track.id}, {"armed", true}});
            set("track.setMonitorMode", {{"id", track.id}, {"mode", track.mode}});
            set("track.setKeepMonitoringLatency", {{"id", track.id}, {"on", track.keep}});
        }
        if (!doc->synchronise())
            throw std::runtime_error(doc->error());
        doc->prepare(rate, frames);
        const auto tempo = doc->view().current()->tempo;
        const auto tick = tempo->secondsToTicks(static_cast<double>(example.capturedAt) / rate);
        const auto correction = engine::recordingLatencyCorrection(
            reportedSamples, rate, preferences.get(setting).get<double>());
        if (example.milliseconds == 111.90)
            check(correction - reportedSamples == 5371, "SC-255: 111.90 ms adds 5371 samples at 48 kHz");
        if (!doc->startRecording(tick, 1, false, correction))
            throw std::runtime_error(doc->error());
        // The job keeps the choices it read when Record was pressed.
        set("track.setKeepMonitoringLatency", {{"id", 5}, {"on", false}});
        set("track.setKeepMonitoringLatency", {{"id", 8}, {"on", true}});
        if (!doc->synchronise())
            throw std::runtime_error(doc->error());
        std::array<float, frames> input{}, left{}, right{};
        input[7] = .5f;
        const float *inputs[]{input.data()};
        float *outputs[]{left.data(), right.data()};
        doc->process({outputs, inputs, 2, 1, frames, 0});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        auto preview = doc->session().recording().preview();
        while (!preview && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            preview = doc->session().recording().preview();
        }
        doc->release();
        check(doc->settleRecording(), "SC-255: settle simultaneous takes with different monitoring timing");
        const auto landed = doc->takeLanded();
        check(landed && landed->ok && landed->clips.size() == targets.size(), "SC-255: the armed tracks all land");
        if (!preview)
            throw std::runtime_error("the recording preview did not arrive");
        const auto snapshot = doc->view().current();
        for (const auto &target : targets) {
            const auto *track = snapshot->findTrack(target.id);
            const auto item = std::find_if(preview->tracks.begin(), preview->tracks.end(),
                                           [&](const auto &entry) { return entry.trackId == target.id; });
            check(track && track->clips.size() == 1 && item != preview->tracks.end() &&
                      preview->latestPass(preview->peaks.frames, item->placementOffsetSamples).startSample == target.start &&
                      track->clips.front()->audio && track->clips.front()->audio->warpEnabled &&
                      std::llround(tempo->ticksToSeconds(track->clips.front()->posTicks) * rate) == target.start,
                  "SC-255: the per-track preview and warped clip share the start from its latched timing");
        }
    }
}

void countInPositionFeedback(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "count-in.adi", true, {}, error);
    check(doc != nullptr, "create a document for count-in feedback");
    if (!doc)
        return;
    const auto submit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr int maxFrames = 1024;
    constexpr int sixteenthFrames = 6000;
    constexpr int barFrames = 12 * sixteenthFrames; // 6/8 at 120 BPM and 48 kHz
    constexpr auto startTick = textproj::kPPQ;
    doc->prepare(48000, maxFrames);
    const bool configured = submit("project.insertTimeSignature", {{"pos", startTick}, {"num", 6}, {"den", 8}}) &&
                            submit("track.setArm", {{"id", 4}, {"armed", true}}) &&
                            submit("transport.setCountIn", {{"bars", 2}}) && doc->synchronise();
    check(configured, "configure two bars of 6/8 and arm 3 Audio");
    if (!configured)
        return;

    std::array<float, maxFrames> input{}, left{}, right{};
    const float *inputs[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    std::int64_t stream = 0;
    const auto advance = [&](int frames) {
        while (frames > 0) {
            const auto block = std::min(frames, maxFrames);
            doc->process({outputs, inputs, 2, 1, block, stream});
            stream += block;
            frames -= block;
        }
    };
    auto &mailbox = doc->mailbox();
    const auto at = [&](int bar, int beat, int sixteenth) {
        const auto where = mailbox.countInPosition();
        return where.bar == bar && where.beat == beat && where.sixteenth == sixteenth;
    };
    check(at(0, 0, 0), "the count-in position is inactive while stopped");
    if (!doc->startRecording(startTick, 1, false))
        throw std::runtime_error(doc->error());
    advance(sixteenthFrames - 1);
    check(at(-2, 1, 1) && mailbox.playing() && mailbox.position() == 24000,
          "the first count-in sixteenth holds the take position at the launch point");
    advance(1);
    check(at(-2, 1, 2), "the countdown advances at the first sixteenth boundary");
    advance(sixteenthFrames);
    check(at(-2, 2, 1), "6/8 has two sixteenths per displayed beat");
    advance(barFrames - 2 * sixteenthFrames - 1);
    check(at(-2, 6, 2), "the first count-in bar displays its final sixteenth");
    advance(1);
    check(at(-1, 1, 1), "the next callback crosses exactly into the last count-in bar");
    advance(barFrames - 1);
    check(at(-1, 6, 2) && doc->session().recording().acceptedFrames() == 0,
          "the last count-in frame still shows a negative bar and has recorded nothing");
    advance(2);
    check(at(0, 0, 0) && mailbox.playing() && mailbox.position() == 24001 &&
              doc->session().recording().acceptedFrames() == 1,
          "the callback crossing the count-in end clears the display and captures only its last frame");

    using Command = ui::TransportMailbox::Command;
    doc->stopRecording();
    check(mailbox.post(Command::Stop), "queue Stop after capture");
    advance(1);
    doc->release();
    check(doc->settleRecording(), "settle the first take before restarting");
    doc->prepare(48000, maxFrames);
    if (!doc->startRecording(startTick, 1, false))
        throw std::runtime_error(doc->error());
    advance(1);
    check(at(-2, 1, 1), "a new recording starts a fresh count-in");
    doc->stopRecording();
    check(mailbox.post(Command::Stop), "queue Stop during count-in");
    advance(1);
    check(at(0, 0, 0) && !mailbox.playing() && mailbox.position() == 24000 &&
              doc->session().recording().acceptedFrames() == 0,
          "Stop clears the count-in position without starting capture or advancing the timeline");
    doc->release();
    check(doc->settleRecording(), "settle the stopped count-in");
}
std::optional<std::uint64_t> ownerReadBytes() {
#if defined(__linux__)
    std::ifstream stats("/proc/thread-self/io");
    std::string field;
    std::uint64_t bytes = 0;
    while (stats >> field >> bytes)
        if (field == "rchar:")
            return bytes;
#endif
    return std::nullopt;
}
void largeProjectSaveResponse(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    constexpr std::uintmax_t payloadBytes = 256U * 1024U * 1024U;
    constexpr std::string_view sourceName = "Saved from the WAL", laterName = "Edited during Save As";
    const auto source = dir / "source" / "song.adi";
    const auto copy = dir / "copy" / "copy.adi";
    const auto saved = dir / "saved" / "saved.adi";
    const auto cancelled = dir / "cancelled" / "cancelled.adi";
    const auto stale = dir / "stale" / "stale.adi";
    for (const auto &path : {source, copy, saved, cancelled, stale})
        fs::create_directories(path.parent_path());
    std::string error;
    auto doc = ui::ProjectDocument::open(source, true, {}, error);
    check(doc != nullptr, "large project save: open the fixture");
    if (!doc)
        return;

    const auto wav = source.parent_path() / "snare.wav";
    {
        std::array<float, 4800> samples{};
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<float>(i % 17) / 32.f - .25f;
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    ui::AudioImport import;
    const bool prepared = doc->prepareImport(wav.string(), 1'700'000'000'000'000, import);
    auto drop = ui::dropAudio(*doc->view().current(), 4, 0, "Snare", import);
    const bool placed = prepared && drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise();
    check(placed, "large project save: the project references a playable WAV");
    if (!placed)
        return;

    // Materialize real SQLite pages without making the project parser decode
    // hundreds of megabytes of unrelated musical events before the benchmark.
    {
        auto &db = doc->store().db();
        db.exec("CREATE TABLE save_fixture_blocks(id INTEGER PRIMARY KEY, data BLOB NOT NULL) STRICT");
        db.exec("WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<256) "
                "INSERT INTO save_fixture_blocks SELECT i, zeroblob(1048576) FROM n");
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
        db.exec("PRAGMA wal_autocheckpoint=0");
    }
    const auto sourceBytes = fs::file_size(source);
    check(sourceBytes >= payloadBytes, "large project save: at least 256 MiB of pages are in the source file");
    const auto checkpointTime = fs::last_write_time(source);
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 4}, {"name", sourceName}};
    rename.label = "Rename Track";
    const bool renamed = doc->ops().submit(rename).ok && doc->synchronise();
    auto wal = source;
    wal += "-wal";
    std::error_code walError;
    const auto walBytes = fs::file_size(wal, walError);
    check(renamed && !walError && walBytes > 32 && fs::last_write_time(source) == checkpointTime,
          "large project save: the journaled track name is still in the source WAL");
    if (!renamed)
        return;
    std::printf("Large project save fixture: %ju main-file bytes, %ju WAL bytes\n", sourceBytes,
                walError ? std::uintmax_t{0} : walBytes);
    const auto ops = OpJournal(doc->store()).count();
    const auto identity = doc->deviceCopyIdentity();

    const auto terminal = [](Phase phase) {
        return phase == Phase::succeeded || phase == Phase::cancelled || phase == Phase::failed;
    };
    struct Observation {
        std::optional<Phase> phase;
        Clock::duration longestTurn{};
        int pagesDone = 0, pagesTotal = 0;
        bool progressOrdered = true;
    };
    const auto settle = [&](Clock::time_point start, Clock::duration firstTurn) {
        Observation observed;
        observed.longestTurn = firstTurn;
        auto progress = doc->saveProgress();
        while (progress) {
            if (observed.phase && progress->phase < *observed.phase)
                observed.progressOrdered = false;
            if (progress->pagesDone < observed.pagesDone || progress->pagesDone > progress->pagesTotal ||
                (observed.pagesTotal != 0 && progress->pagesTotal != observed.pagesTotal))
                observed.progressOrdered = false;
            observed.phase = progress->phase;
            observed.pagesDone = progress->pagesDone;
            observed.pagesTotal = progress->pagesTotal;
            if (terminal(*observed.phase) || Clock::now() - start >= 2min)
                break;
            std::this_thread::sleep_for(1ms);
            const auto turn = Clock::now();
            doc->advanceSave();
            progress = doc->saveProgress();
            observed.longestTurn = std::max(observed.longestTurn, Clock::now() - turn);
        }
        if (observed.phase && terminal(*observed.phase)) {
            const auto turn = Clock::now();
            doc->clearSave();
            observed.longestTurn = std::max(observed.longestTurn, Clock::now() - turn);
        }
        return observed;
    };
    const auto measure = [&](const char *label, const fs::path &path, SaveKind kind) {
        const auto readBefore = ownerReadBytes();
        const auto start = Clock::now();
        const bool started = doc->startSave(path, kind);
        const auto observed = settle(start, Clock::now() - start);
        const auto elapsed = Clock::now() - start;
        const auto readAfter = ownerReadBytes();
        const bool ok = started && observed.phase == Phase::succeeded;
        if (!ok)
            std::printf("%s failed: %s\n", label, doc->error().c_str());
        check(ok, label);
        check(observed.progressOrdered && observed.pagesTotal > 0 && observed.pagesDone == observed.pagesTotal,
              "large project save: phase and page progress reaches a complete stable total");
        check(observed.longestTurn < 250ms, "large project save: each owner turn returns within 250 ms");
#if defined(__linux__)
        check(readBefore && readAfter, "large project save: capture Linux owner-thread read counters");
#endif
        const auto ms = [](Clock::duration value) { return std::chrono::duration<double, std::milli>(value).count(); };
        std::printf("%s: %.2f ms longest owner turn, %.2f ms total, %d/%d pages", label, ms(observed.longestTurn),
                    ms(elapsed), observed.pagesDone, observed.pagesTotal);
        if (readBefore && readAfter) {
            const auto bytes = *readAfter - *readBefore;
            std::printf(", %llu owner read bytes", static_cast<unsigned long long>(bytes));
            check(bytes < 32U * 1024U * 1024U, "large project save: the owner reads less than 32 MiB");
        }
        std::printf("\n");
        return ok;
    };
    const auto trackName = [](Store &store) { return store.db().execAndGet("SELECT name FROM tracks WHERE id=4").getString(); };
    const auto verify = [&](Store &store, std::string_view expectedName) {
        auto &db = store.db();
        const auto mediaId = db.execAndGet("SELECT media_id FROM audio_clips").getInt64();
        std::string problem;
        const auto resolved = media::resolveMedia(media::projectFolder(store), media::mediaRow(db, mediaId), problem);
        return !resolved.empty() && fs::equivalent(resolved, wav) &&
               trackName(store) == expectedName &&
               db.execAndGet("SELECT sum(length(data)) FROM save_fixture_blocks").getInt64() ==
                   static_cast<std::int64_t>(payloadBytes);
    };
    if (measure("Large project Save a Copy", copy, SaveKind::copy)) {
        check(fs::equivalent(doc->store().path(), source) && doc->name() == "song" &&
                  doc->deviceCopyIdentity() == identity,
              "large project Save a Copy: the live document and its identity stay on the source");
        StoreError opened{};
        auto copied = Store::open(copy, opened, true);
        check(copied && verify(*copied, sourceName) && OpJournal(*copied).count() == ops,
              "large project Save a Copy: the destination includes the WAL, payload, history, and resolved WAV");
    }
    if (measure("Large project Save As", saved, SaveKind::as)) {
        check(fs::equivalent(doc->store().path(), saved) && doc->name() == "saved" &&
                  doc->deviceCopyIdentity() != identity && verify(doc->store(), sourceName) && OpJournal(doc->store()).count() == ops,
              "large project Save As: the live document adopts a snapshot with the WAL, payload, history, and WAV");
        check(doc->ops().undo().ok && doc->synchronise() && doc->view().current()->findTrack(4)->name != sourceName,
              "large project Save As: Undo still reaches the journaled rename in the new file");
        check(doc->ops().redo().ok && doc->synchronise() && trackName(doc->store()) == sourceName,
              "large project Save As: Redo restores the journaled rename in the new file");
        StoreError opened{};
        auto original = Store::open(source, opened, true);
        check(original && verify(*original, sourceName) && OpJournal(*original).count() == ops,
              "large project Save As: the source keeps its original snapshot after edits in the destination");
    } else {
        return;
    }

    const auto savedIdentity = doc->deviceCopyIdentity();
    const auto cancelStart = Clock::now();
    const bool startedCancel = doc->startSave(cancelled, SaveKind::copy);
    doc->cancelSave();
    const auto cancelledRun = settle(cancelStart, Clock::now() - cancelStart);
    check(startedCancel && cancelledRun.phase == Phase::cancelled && !doc->saveProgress() &&
              fs::is_empty(cancelled.parent_path()) && doc->deviceCopyIdentity() == savedIdentity,
          "large project save: cancellation removes its stage, leaves no copy, and keeps the live project");

    const auto staleStart = Clock::now();
    const bool startedStale = doc->startSave(stale, SaveKind::as);
    // The owner has not yet run a turn that could adopt any worker result.
    rename.payload = {{"id", 4}, {"name", laterName}};
    const bool edited = doc->ops().submit(rename).ok && doc->synchronise();
    const auto staleRun = settle(staleStart, {});
    // The first copy is older than the project and is never adopted: the copy is made again, over it.
    check(startedStale && edited && staleRun.phase == Phase::succeeded && !doc->saveProgress() &&
              fs::equivalent(doc->store().path(), stale) && doc->deviceCopyIdentity() != savedIdentity &&
              trackName(doc->store()) == laterName && OpJournal(doc->store()).count() == ops + 1 &&
              verify(doc->store(), laterName),
          "large project save: an edit made while Save As copies is saved with it, by a second copy");
    StoreError opened{};
    auto left = Store::open(saved, opened, true);
    check(left && trackName(*left) == laterName && OpJournal(*left).count() == ops + 1,
          "large project save: the project left behind keeps the edit made while saving");
    for (const auto &path : {copy, saved, stale}) {
        const bool clean = std::none_of(fs::directory_iterator(path.parent_path()), fs::directory_iterator(),
                                       [](const auto &entry) { return entry.path().filename().string().starts_with(".adi-save-"); });
        check(clean, "large project save: a completed save leaves no staging directory");
    }
}
void longTakeStopResponse(const std::filesystem::path &dir) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr int rate = 48'000, block = 4'096;
    constexpr std::int64_t frames = 30 * 60 * rate;
    constexpr std::array<std::int64_t, 4> tracks{4, 5, 8, 9};
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "long-take.adi", true, {}, error);
    check(doc != nullptr, "long take: open the project");
    if (!doc)
        return;
    std::vector<OpRequest> edits;
    for (const auto id : {8, 9}) {
        OpRequest &add = edits.emplace_back();
        add.opType = "track.create";
        add.payload = {{"id", id}, {"kind", "audio"}, {"name", "Recording track"}};
    }
    for (const auto id : tracks) {
        OpRequest &arm = edits.emplace_back();
        arm.opType = "track.setArm";
        arm.payload = {{"id", id}, {"armed", true}};
    }
    const bool armed = doc->ops().submit(edits).ok && doc->synchronise();
    check(armed, "long take: arm four audio tracks");
    if (!armed)
        return;
    doc->prepare(rate, block);
    const bool recording = doc->startRecording(0, 2, false);
    check(recording, "long take: start stereo arrangement recording");
    if (!recording) {
        doc->release();
        return;
    }
    std::filesystem::path lastTake;
    const auto folder = media::projectFolder(doc->store());
    for (const auto &entry : std::filesystem::directory_iterator(folder))
        if (media::pathUtf8(entry.path().filename()).starts_with(".adi-record-"))
            lastTake = entry.path() / "take-3.wav";
    check(!lastTake.empty(), "long take: the recorder made its private take folder");
    if (lastTake.empty()) {
        doc->release();
        return;
    }

    const auto sample = [](std::int64_t frame, int channel) {
        return channel == 0 ? static_cast<float>(frame % 127 - 63) / 128.f
                            : static_cast<float>(frame % 113 - 56) / 128.f;
    };
    std::array<float, block> left{}, right{}, outLeft{}, outRight{};
    const float *inputs[]{left.data(), right.data()};
    float *outputs[]{outLeft.data(), outRight.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 2;
    io.out = outputs;
    io.numOut = 2;
    const auto captureStarted = Clock::now();
    std::int64_t stream = 0;
    while (stream < frames) {
        // The burst runs much faster than a device. Pace it against the last WAV
        // writer so queued audio never fills the recorder's two-second ring.
        std::error_code sizeError;
        const auto size = std::filesystem::file_size(lastTake, sizeError);
        const auto written = sizeError ? 0 : static_cast<std::int64_t>(size / (2 * sizeof(float)));
        if (stream - written > 65'536) {
            if (Clock::now() - captureStarted > 3min)
                break;
            std::this_thread::sleep_for(1ms);
            continue;
        }
        io.frames = static_cast<std::int32_t>(std::min<std::int64_t>(block, frames - stream));
        io.streamTimeSamples = stream;
        for (int i = 0; i < io.frames; ++i) {
            left[static_cast<std::size_t>(i)] = sample(stream + i, 0);
            right[static_cast<std::size_t>(i)] = sample(stream + i, 1);
        }
        doc->process(io);
        stream += io.frames;
    }
    check(stream == frames && doc->session().recording().acceptedFrames() == frames,
          "long take: capture all 30 minutes on the four tracks");
    if (stream != frames || doc->session().recording().acceptedFrames() != frames) {
        doc->release();
        return;
    }

    const auto readBefore = ownerReadBytes();
    const auto stoppedAt = Clock::now();
    doc->stopRecording();
    const auto buttonTime = Clock::now() - stoppedAt;
    io.streamTimeSamples = stream;
    doc->process(io);
    auto longestTick = Clock::duration::zero();
    std::optional<Clock::time_point> clipsVisible;
    std::optional<ui::ProjectDocument::TakeLanded> landed;
    while (!landed && Clock::now() - stoppedAt < 2min) {
        const auto tickStarted = Clock::now();
        doc->tick(std::chrono::duration_cast<std::chrono::milliseconds>(tickStarted - stoppedAt).count());
        longestTick = std::max(longestTick, Clock::now() - tickStarted);
        if (!clipsVisible) {
            const auto *track = doc->view().current()->findTrack(tracks.front());
            if (track && !track->clips.empty())
                clipsVisible = Clock::now();
        }
        landed = doc->takeLanded();
        if (!landed)
            std::this_thread::sleep_for(1ms);
    }
    const auto finishedAt = Clock::now();
    const auto readAfter = ownerReadBytes();
    const auto ms = [](auto duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
    std::printf("long take stop: 30 min, 4 stereo tracks at %d Hz, capture %.0f ms, Stop call %.3f ms, "
                "longest owner tick %.3f ms, Stop to clips %.3f ms, Stop to completion %.3f ms\n",
                rate, ms(stoppedAt - captureStarted), ms(buttonTime), ms(longestTick),
                ms(clipsVisible.value_or(finishedAt) - stoppedAt), ms(finishedAt - stoppedAt));
    if (readBefore && readAfter) {
        const auto bytes = *readAfter - *readBefore;
        std::printf("long take stop: owner read %llu bytes\n", static_cast<unsigned long long>(bytes));
        check(bytes < 32 * 1'024 * 1'024, "long take: the owner does not read the recorded WAV data");
    }
    check(longestTick < 250ms, "long take: the owner timer returns within 250 ms");
    if (landed && !landed->ok)
        std::printf("long take stop: %s\n", landed->message.c_str());
    check(landed && landed->ok && landed->clips.size() == tracks.size() && !doc->takeLanded(),
          "long take: land four clips and report the result once");
    if (!landed || !landed->ok || landed->clips.size() != tracks.size()) {
        doc->release();
        return;
    }

    auto &db = doc->store().db();
    SQLite::Statement clips(db, "SELECT c.track_id, a.src_start_frames, a.src_len_frames, m.rel_path "
                                "FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                                "JOIN media_files m ON m.id=a.media_id ORDER BY c.track_id");
    std::string relative;
    bool exact = true;
    for (const auto track : tracks) {
        if (!clips.executeStep()) {
            exact = false;
            break;
        }
        if (relative.empty())
            relative = clips.getColumn(3).getString();
        exact = exact && clips.getColumn(0).getInt64() == track && clips.getColumn(1).getInt64() == 0 &&
                clips.getColumn(2).getInt64() == frames && clips.getColumn(3).getString() == relative;
    }
    check(exact && !relative.empty() && !clips.executeStep(),
          "long take: each armed track references the whole take and identical audio deduplicates");
    if (!relative.empty()) {
        audio::WavReader wave(folder / media::pathFromUtf8(relative));
        std::array<float, 2 * block> interleaved{};
        exact = wave.frames() == frames && wave.channels() == 2 && wave.sampleRate() == rate;
        for (std::int64_t at = 0; exact && at < frames;) {
            const auto count = static_cast<std::uint32_t>(std::min<std::int64_t>(block, frames - at));
            exact = wave.read(interleaved.data(), count) == count;
            for (std::uint32_t i = 0; exact && i < count; ++i)
                exact = interleaved[2 * i] == sample(at + i, 0) && interleaved[2 * i + 1] == sample(at + i, 1);
            at += count;
        }
        check(exact, "long take: the landed WAV matches all stereo input samples");
    }
    const auto undo = doc->ops().nextUndo();
    check(undo && undo->label == "Record Audio" && doc->ops().undo().ok && doc->synchronise() &&
              db.execAndGet("SELECT count(*) FROM clips").getInt() == 0,
          "long take: one Undo removes all four clips");
    doc->release();
}

void recordedControllerLayouts(const std::filesystem::path &path, bool record) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "SC-242 project for two keyboard layouts");
    if (!doc) return;
    auto &db = doc->store().db();
    std::ifstream ddl(ADI_CONTROLLER_LAYOUT_SCHEMA);
    db.exec(std::string{std::istreambuf_iterator<char>(ddl), std::istreambuf_iterator<char>()});
    db.exec("INSERT INTO tuning_systems(id,name,source,period_cents,description) VALUES(47,'Three','scala',1200,'');"
            "INSERT INTO tuning_degrees(tuning_id,degree,cents,name) VALUES(47,0,0,'C'),(47,1,350,'D'),(47,2,700,'G');"
            "INSERT INTO key_map(id,pos_ticks,root,scale_id,scale_mask) VALUES(74,0,0,'three',4095);"
            "INSERT INTO key_map_tunings VALUES(74,47);"
            "INSERT INTO key_map_degrees VALUES(74,0),(74,1),(74,2);"
            "INSERT INTO track_controller_layouts VALUES(2,'white')");
    for (const int track : {2, 3}) {
        OpRequest arm;
        arm.opType = "track.setArm";
        arm.payload = {{"id", track}, {"armed", true}};
        check(doc->ops().submit(arm).ok, "arm both MIDI tracks");
    }
    check(doc->synchronise(), "publish the two layouts");
    doc->prepare(48000, 64);
    if (record && !doc->startRecording(0, 0, false)) {
        check(false, "start recording both tuned tracks");
        return;
    }
    using engine::EventType;
    auto &session = doc->session();
    check(session.enqueueMidiInput(8, {0, EventType::NoteOn, 1, 61, 17, 0, 76 / 127.0}) &&
          session.enqueueMidiInput(40, {0, EventType::NoteOff, 1, 61, 17, 0, 38 / 127.0}) &&
          session.enqueueMidiInput(50, {0, EventType::NoteOn, 1, 62, 18, 0, 102 / 127.0}) &&
          session.enqueueMidiInput(86, {0, EventType::NoteOff, 1, 62, 18, 0, 64 / 127.0}), "play C sharp and D");
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    for (int start = 0; start < 256; start += 64) doc->process({outputs, nullptr, 2, 0, 64, start});
    ui::ProjectDocument::TakeLanded take;
    if (record) {
        doc->stopRecording();
        doc->process({outputs, nullptr, 2, 0, 64, 256});
        doc->release();
        check(doc->settleRecording(), "settle the two tuned takes");
        if (const auto landed = doc->takeLanded()) take = *landed;
    } else {
        take = doc->captureRecentMidi(0, false);
    }
    if (!take.ok || take.clips.size() != 2) std::printf("SC-242 %s: %s\n", record ? "Record" : "Capture", take.message.c_str());
    check(take.ok && take.clips.size() == 2, "both layout clips land");
    for (const auto clip : take.clips) {
        const auto read = engine::readClipDetails(doc->store(), clip);
        check(read.clip.has_value(), "read the stored notes");
        if (!read.clip) continue;
        const auto &notes = read.clip->notes;
        const auto cents = [](const auto &n) { return n.key * 100. + n.tuningCents; };
        if (read.clip->trackId == 2)
            check(notes.size() == 1 && cents(notes[0]) == 6350. && notes[0].velocity == 102,
                  record ? "Record omits silent C sharp and stores D at 350 cents" : "Capture omits silent C sharp and stores D at 350 cents");
        else
            check(notes.size() == 2 && cents(notes[0]) == 6350. && cents(notes[1]) == 6700.,
                  record ? "Record uses All Keys pitches" : "Capture uses All Keys pitches");
    }
}

void arrangementMidiRecord(const std::filesystem::path &path, bool mixed, bool quantize = false, bool filtered = false) {
    std::string error;
    constexpr std::int32_t upstreamLatency = 16;
    auto doc = ui::ProjectDocument::open(path, true,
        [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (request.ref->uid == "record.test.delay")
                return std::make_unique<SurfaceKnobs>(16);
            if (request.ref->uid == "record.test.keys")
                return std::make_unique<SurfaceKnobs>(0, engine::EventFlow::Consume);
            return nullptr;
        }, error);
    check(doc != nullptr, "a project for Arrangement MIDI recording");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    if (mixed) {
        doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                              "(30,'clap','record.test.delay','Delay','effect'),"
                              "(31,'clap','record.test.keys','Keys','instrument')");
        check(set("chain.create", {{"id", 30}, {"track", 2}, {"ord", 0}, {"name", "Devices"}}) &&
                  set("device.insert", {{"id", 30}, {"chain", 30}, {"ord", 0}, {"ref", 30}, {"name", "Delay"}, {"latency", 0}}) &&
                  set("device.insert", {{"id", 31}, {"chain", 30}, {"ord", 1}, {"ref", 31}, {"name", "Keys"}, {"latency", 0}}),
              "the monitored track has an instrument after a device with latency");
    }
    constexpr std::string_view inputName = "in:test:keys";
    const auto midiPort = filtered ? engine::midiInputKey(inputName) : 0;
    if (filtered)
        check(set("track.setInput", {{"id", 2}, {"input", engine::midiInputRef({inputName, 2})}}),
              "route the recording track to the test keyboard on MIDI channel 2");
    check(set("track.setRecordQuantize", {{"id", 2}, {"on", quantize}, {"grid", "1/16"}}) &&
              set("track.setArm", {{"id", 2}, {"armed", true}}) &&
              set("track.setMonitorMode", {{"id", 2}, {"mode", 1}}) &&
              (!mixed || (set("track.setRecordQuantize", {{"id", 3}, {"on", quantize}, {"grid", "1/32"}}) &&
                          set("track.setArm", {{"id", 3}, {"armed", true}}) &&
                          set("track.setMonitorMode", {{"id", 3}, {"mode", 0}}) &&
                          set("track.setArm", {{"id", 4}, {"armed", true}}) &&
                          set("track.rename", {{"id", 4}, {"name", "# Audio"}}))) && doc->synchronise(),
          "armed monitored MIDI, optionally with unmonitored MIDI and audio");
    doc->prepare(48000, 64);
    const auto clipCount = [&] { return doc->store().db().execAndGet("SELECT count(*) FROM clips").getInt(); };
    const auto before = clipCount();
    const auto workFolder = path.parent_path() / (mixed ? "mixed-capture" : "midi-capture");
    if (!doc->startRecording(0, mixed ? 1 : 0, false, 0, media::pathUtf8(workFolder))) {
        check(false, "MIDI-only Record works without audio input, mixed Record with one input");
        return;
    }
    std::array<float, 64> input{}, left{}, right{};
    const float *channels[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = mixed ? channels : nullptr;
    io.numIn = mixed ? 1 : 0;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    const std::int64_t lead = quantize ? 4096 : 0;
    while (io.streamTimeSamples < lead + 64)
        block();
    if (filtered) {
        check(doc->session().enqueueMidiInput(lead + 96, {0, engine::EventType::NoteOn, 1, 60, 17, 0, 1.0},
                                              lead + 64, engine::midiInputKey("in:test:pads")) &&
                  doc->session().enqueueMidiInput(lead + 104, {0, engine::EventType::NoteOn, 0, 62, 18, 0, 1.0},
                                                  lead + 72, midiPort) &&
                  doc->session().enqueueMidiInput(lead + 105, {0, engine::EventType::Controller, 1, 0, 0, 74, .5},
                                                  lead + 73, engine::midiInputKey("in:test:pads")) &&
                  doc->session().enqueueMidiInput(lead + 106, {0, engine::EventType::Controller, 0, 0, 0, 1, .5},
                                                  lead + 74, midiPort),
              "the callback receives notes and controls from a different endpoint and channel");
    }
    check(doc->session().enqueueMidiInput(lead + 112, {0, engine::EventType::NoteOn, 1, 64, 9, 0, 1.0}, lead + 80, midiPort) &&
              doc->session().enqueueMidiInput(lead + 120, {0, engine::EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Pitch), 9, 0, 3.0}, lead + 88, midiPort) &&
              doc->session().enqueueMidiInput(lead + 120, {0, engine::EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Timbre), 9, 0, 0.25}, lead + 88, midiPort) &&
              doc->session().enqueueMidiInput(lead + 120, {0, engine::EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Pressure), 9, 0, 0.5}, lead + 88, midiPort) &&
              doc->session().enqueueMidiInput(lead + 121, {0, engine::EventType::Controller, 1, 0, 0, 1, .25},
                                              lead + 89, midiPort) &&
              doc->session().enqueueMidiInput(lead + 122, {0, engine::EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Pitch), 0, 0, 1.}, lead + 90, midiPort),
          "one held MPE note, mod wheel and channel pitch with separate played and heard timestamps");
    block();
    const auto live = doc->liveMidiTakes();
    check(!live.empty() && live.front().notes.size() == 1 && live.front().notes.front().end == live.front().end &&
              clipCount() == before, "the held note appears before any clip row is committed");
    check(doc->session().enqueueMidiInput(lead + 160, {0, engine::EventType::NoteOff, 1, 64, 9, 0, 0.5}, lead + 128, midiPort),
          "the held note releases");
    block();
    while (quantize && io.streamTimeSamples < 6400)
        block();
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "the audio and MIDI takes settle together");
    const auto landed = doc->takeLanded();
    const auto expected = mixed ? 3 : 1;
    check(landed && landed->ok && clipCount() == before + expected && doc->liveMidiTakes().empty(),
          "one committed clip per armed track replaces the growing take");
    if (!landed || !landed->ok)
        return;
    if (mixed) {
        const auto relative = doc->store().db().execAndGet("SELECT rel_path FROM media_files").getString();
        check(relative == "Samples/Recorded/3 Audio 0001.wav" &&
                  std::filesystem::is_regular_file(media::projectFolder(doc->store()) / media::pathFromUtf8(relative)),
              "the mixed take publishes under the displayed audio track name");
        check(std::filesystem::is_directory(workFolder) && std::filesystem::is_empty(workFolder),
              "publication removes the private capture from the configured work folder");
    } else {
        check(!std::filesystem::exists(workFolder), "MIDI-only recording does not create an audio work folder");
    }
    if (quantize) {
        for (const auto id : landed->clips) {
            const auto read = engine::readClipDetails(doc->store(), id, true, true);
            if (!read.clip || read.clip->kind != "midi")
                continue;
            const auto &clip = *read.clip;
            const auto expectedTick = textproj::kPPQ / (clip.trackId == 2 ? 4 : 8);
            check(clip.notes.size() == 1 && clip.notes.front().startTicks == expectedTick &&
                      clip.noteExpressions.curves.size() == 3,
                  "each track's Rec-Q grid moves its recorded note and retains note expression");
        }
        const auto step = doc->ops().nextUndo();
        check(step && step->label == "Record Quantize" && step->opCount == 2 &&
                  doc->ops().undo().ok && clipCount() == before + expected,
              "one Record Quantize undo restores both tracks and leaves the raw mixed take");
    }
    for (const auto id : landed->clips) {
        const auto read = engine::readClipDetails(doc->store(), id, true, true);
        if (!read.clip || read.clip->kind != "midi")
            continue;
        const auto &clip = *read.clip;
        const double samples = clip.trackId == 2 && mixed ? 112.0 - upstreamLatency : 80.0;
        const auto ticks = static_cast<std::int64_t>(std::lround((static_cast<double>(lead) + samples) * textproj::kPPQ / 24000.0));
        check(clip.notes.size() == 1 && clip.notes.front().startTicks == ticks && clip.notes.front().key == 64,
              "monitored notes land where heard and unmonitored notes where played");
        const auto &curves = clip.noteExpressions.curves;
        check(clip.noteExpressions.problems.empty() && curves.size() == 3 && !clip.notes.empty() &&
                  std::all_of(curves.begin(), curves.end(), [&](const auto &curve) {
                      return curve.noteId == clip.notes.front().id && curve.points.size() == 1 && curve.points.front().time_ticks > 0;
                  }), "the clip preserves bend, slide and pressure as note-relative curves");
        const auto controls = controllers::readLanes(doc->store(), id);
        const auto hasControl = [&](int controller, double value) {
            return std::any_of(controls.lanes.begin(), controls.lanes.end(), [&](const auto &lane) {
                return lane.channel == 1 && lane.controller == controller && lane.points.size() == 1 &&
                       lane.points.front().value == value;
            });
        };
        check(controls.ok && controls.lanes.size() == 2 && hasControl(1, .25) &&
                  hasControl(controllers::kPitchBend, .75),
              "MIDI-only and staged mixed publication keep the two controller lanes through Rec-Q undo");
    }
    check(doc->ops().undo().ok && clipCount() == before && doc->ops().redo().ok && clipCount() == before + expected,
          "one Undo and one Redo for the whole take");
    if (quantize)
        check(doc->ops().redo().ok && doc->ops().nextUndo()->label == "Record Quantize" && clipCount() == before + expected,
              "redo reapplies Record Quantize as a separate step");
}
// SC-563. Live 12 keeps a note already held when recording starts: the new clip begins with it and
// it lasts until its release. Notes released before the start, even ones heard a block later, are not
// recorded. The track does not monitor, so its notes land where they were played.
void arrangementMidiRecordHeldNote(const std::filesystem::path &path) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "a project for a note held when MIDI recording starts");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    check(set("track.setArm", {{"id", 2}, {"armed", true}}) && set("track.setMonitorMode", {{"id", 2}, {"mode", 0}}) &&
              doc->synchronise(), "an armed MIDI track that does not monitor");
    doc->prepare(48000, 64);
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    auto &session = doc->session();
    check(session.enqueueMidiInput(200, {0, engine::EventType::NoteOn, 0, 60, 31, 0, 100 / 127.0}, 200) &&
              session.enqueueMidiInput(300, {0, engine::EventType::NoteOn, 0, 62, 32, 0, 1.0}, 300) &&
              session.enqueueMidiInput(400, {0, engine::EventType::NoteOff, 0, 62, 32, 0, 0.5}, 400) &&
              session.enqueueMidiInput(600, {0, engine::EventType::NoteOn, 0, 67, 35, 0, 1.0}, 600),
          "one key held and one released before Record");
    while (io.streamTimeSamples < 640)
        block();
    if (!doc->startRecording(0, 0, false)) {
        check(false, "MIDI recording starts with a key held");
        return;
    }
    // Played in the block before the start, heard in the first recorded block.
    const std::int64_t start = 640;
    const auto pitch = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    check(session.enqueueMidiInput(start + 8, {0, engine::EventType::NoteOn, 0, 64, 33, 0, 90 / 127.0}, start - 10) &&
              session.enqueueMidiInput(start + 10, {0, engine::EventType::NoteOn, 0, 65, 34, 0, 1.0}, start - 8) &&
              session.enqueueMidiInput(start + 11, {0, engine::EventType::NoteExpression, 0, pitch, 35, 0, 5.0}, start - 12) &&
              session.enqueueMidiInput(start + 12, {0, engine::EventType::NoteOff, 0, 65, 34, 0, 0.5}, start - 4) &&
              session.enqueueMidiInput(start + 13, {0, engine::EventType::NoteExpression, 0, pitch, 33, 0, 2.0}, start + 13) &&
              // Pressed before Record's block and released in the last block before the start: the key is held
              // when the take begins on the driver, but its release was played before the start.
              session.enqueueMidiInput(start + 14, {0, engine::EventType::NoteOff, 0, 67, 35, 0, 0.5}, start - 10) &&
              session.enqueueMidiInput(start + 16, {0, engine::EventType::NoteOn, 0, 69, 36, 0, 1.0}, start - 6),
          "a key held and a key released in the block before the start, heard after it");
    block();
    // Played before the start, heard after the window has read the take's first block.
    check(session.enqueueMidiInput(start + 70, {0, engine::EventType::NoteOff, 0, 69, 36, 0, 0.5}, start - 2) &&
              session.enqueueMidiInput(start + 200, {0, engine::EventType::NoteOff, 0, 60, 31, 0, 0.5}, start + 200) &&
              session.enqueueMidiInput(start + 300, {0, engine::EventType::NoteOff, 0, 64, 33, 0, 0.5}, start + 300),
          "a key released before the start is heard a block later, and both held keys release after it");
    while (io.streamTimeSamples < start + 640)
        block();
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "the take with held notes settles");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && landed->clips.size() == 1, "one clip lands");
    if (!landed || !landed->ok || landed->clips.size() != 1)
        return;
    const auto read = engine::readClipDetails(doc->store(), landed->clips.front(), true, true);
    check(read.clip && read.clip->kind == "midi", "the landed clip is MIDI");
    if (!read.clip)
        return;
    std::vector<engine::ClipNote> notes(read.clip->notes.begin(), read.clip->notes.end());
    std::sort(notes.begin(), notes.end(), [](const auto &a, const auto &b) { return a.key < b.key; });
    const auto ticks = [](std::int64_t samples) { return samples * textproj::kPPQ / 24000; };
    check(notes.size() == 2 && notes[0].key == 60 && notes[0].startTicks == 0 && notes[0].durationTicks == ticks(200) &&
              notes[0].velocity == 100,
          "the key held before Record starts the clip and lasts until its release");
    check(notes.size() == 2 && notes[1].key == 64 && notes[1].startTicks == 0 && notes[1].durationTicks == ticks(300) &&
              notes[1].velocity == 90,
          "the key played just before the start and heard after it starts the clip too");
    check(std::none_of(notes.begin(), notes.end(), [](const auto &note) { return note.key == 62 || note.key == 65; }),
          "keys released before the start are not recorded");
    check(std::none_of(notes.begin(), notes.end(), [](const auto &note) { return note.key == 67 || note.key == 69; }),
          "keys released before the start and heard after it are not recorded");
    const auto &curves = read.clip->noteExpressions.curves;
    check(notes.size() == 2 && curves.size() == 1 && curves.front().noteId == notes[1].id &&
              curves.front().points.size() == 1 && curves.front().points.front().value == 2.0f,
          "the bend of a key that stays keeps its note, and the dropped key's bend is gone");
}
// SC-563 and SC-565. Record starts 50 frames before the wrap. A release played just before
// Record arrives in pass two, after another note at the same index in that pass has finished.
void arrangementMidiLateReleaseAcrossWrap(const std::filesystem::path &path) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "SC-563: a project for a late release across a loop wrap");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr auto beat = textproj::kPPQ;
    const auto ticks = [](std::int64_t frames) { return (frames * textproj::kPPQ + 12000) / 24000; };
    check(set("track.setArm", {{"id", 2}, {"armed", true}}) &&
              set("track.setRecordQuantize", {{"id", 2}, {"on", false}}) &&
              set("track.setMonitorMode", {{"id", 2}, {"mode", 0}}) &&
              set("transport.setLoop", {{"on", true}, {"start", 0}, {"end", beat}}) && doc->synchronise(),
          "SC-563: an armed MIDI track with monitoring off and a one-beat loop");
    doc->prepare(48000, 64);
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io{outputs, nullptr, 2, 0, 64, 0};
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    auto &session = doc->session();
    using engine::EventType;
    constexpr std::int64_t start = 640;
    check(session.enqueueMidiInput(600, {0, EventType::NoteOn, 0, 67, 1, 0, .8}, 600),
          "SC-563: the driver sees a key held just before Record");
    while (io.streamTimeSamples < start)
        block();
    if (!doc->startRecording(beat - ticks(50), 0, false)) {
        check(false, "SC-563: start a MIDI take just before the loop end");
        return;
    }
    const auto pitch = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    check(session.enqueueMidiInput(start + 10, {0, EventType::NoteOn, 0, 60, 2, 0, .8}, start + 10) &&
              session.enqueueMidiInput(start + 60, {0, EventType::NoteOn, 0, 72, 3, 0, .7}, start + 60) &&
              session.enqueueMidiInput(start + 70, {0, EventType::NoteExpression, 0, pitch, 3, 0, 2.}, start + 70) &&
              session.enqueueMidiInput(start + 85, {0, EventType::NoteOff, 0, 72, 3, 0, .25}, start + 85) &&
              session.enqueueMidiInput(start + 100, {0, EventType::NoteOff, 0, 67, 1, 0, .5}, start - 5) &&
              session.enqueueMidiInput(start + 110, {0, EventType::NoteExpression, 0, pitch, 2, 0, 1.}, start + 110) &&
              session.enqueueMidiInput(start + 135, {0, EventType::NoteOff, 0, 60, 2, 0, .5}, start + 135),
          "SC-563: a held note, a second-pass note and the late release reach the recorder");
    while (io.streamTimeSamples < start + 640)
        block();
    const auto live = doc->liveMidiTakes();
    check(live.size() == 1 && live.front().notes.size() == 2 && live.front().notes[0].key == 60 &&
              live.front().notes[1].key == 72,
          "SC-563: only the key released before Record disappears from the live take");
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "SC-563: the loop take settles");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && !landed->clips.empty(), "SC-563: the loop take lands");
    if (!landed || !landed->ok || landed->clips.empty())
        return;
    const auto read = engine::readClipDetails(doc->store(), landed->clips.back(), true, true);
    check(read.clip && read.clip->notes.size() == 2 &&
              std::ranges::none_of(read.clip->notes, [](const auto &note) { return note.key == 67; }),
          "SC-563: the finished clip drops only the key released before Record");
    if (!read.clip)
        return;
    const auto keeps = [&](int key, std::int64_t onset, std::int64_t length, int release, float bend) {
        for (const auto &note : read.clip->notes) {
            if (note.key != key || note.startTicks != onset || note.durationTicks != length ||
                note.releaseVelocity != release)
                continue;
            for (const auto &curve : read.clip->noteExpressions.curves)
                if (curve.noteId == note.id && curve.points.size() == 1 && curve.points.front().value == bend)
                    return true;
        }
        return false;
    };
    check(keeps(60, beat - ticks(40), ticks(125), 64, 1.f),
          "SC-565: the first pass keeps the whole held note and its bend after the wrap");
    check(keeps(72, ticks(10), ticks(25), 32, 2.f),
          "SC-563: the second pass keeps its own note, release and bend");
}
void arrangementMidiAutoTiming(const std::filesystem::path &path, bool overdub) {
    std::string error;
    constexpr int upstream = 16;
    auto doc = ui::ProjectDocument::open(path, true,
        [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (request.ref->uid == "record.test.delay") return std::make_unique<SurfaceKnobs>(16);
            if (request.ref->uid == "record.test.keys") return std::make_unique<SurfaceKnobs>(0, engine::EventFlow::Consume);
            return nullptr;
        }, error);
    check(doc != nullptr, "a project for Monitor Auto MIDI timing");
    if (!doc) return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    const auto tick = [](int sample) {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(sample) * textproj::kPPQ / 24000.));
    };
    doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                          "(30,'clap','record.test.delay','Delay','effect'),"
                          "(31,'clap','record.test.keys','Keys','instrument')");
    for (const int track : {2, 3}) {
        const auto chain = track * 10;
        check(set("chain.create", {{"id", chain}, {"track", track}, {"ord", 0}, {"name", "Devices"}}) &&
                  set("device.insert", {{"id", chain}, {"chain", chain}, {"ord", 0}, {"ref", 30}, {"name", "Delay"}, {"latency", 0}}) &&
                  set("device.insert", {{"id", chain + 1}, {"chain", chain}, {"ord", 1}, {"ref", 31}, {"name", "Keys"}, {"latency", 0}}) &&
                  set("track.setRecordQuantize", {{"id", track}, {"on", false}}) &&
                  set("track.setArm", {{"id", track}, {"armed", true}}) &&
                  set("track.setMonitorMode", {{"id", track}, {"mode", 2}}), "arm two Monitor Auto instruments with the same latency");
    }
    check(set("clip.create", {{"id", 100}, {"track", 2}, {"kind", "midi"}, {"pos", 0}, {"length", tick(128)}}) &&
              doc->synchronise(), "a playing clip covers the onset on only one track");
    doc->prepare(48000, 64);
    check(doc->session().midiRecordMonitor(2) && doc->session().midiRecordMonitor(3),
          "both tracks have an actual published live instrument route");
    if (!doc->startRecording(0, 0, false, 0, {}, audio::WavFormat::Float32, overdub)) {
        check(false, "record MIDI through Monitor Auto");
        return;
    }
    std::array<float, 64> left{}, right{};
    float *output[]{left.data(), right.data()};
    engine::AudioIo io{output, nullptr, 2, 0, 64, 0};
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    block();
    constexpr double mod = .3 + 0x1p-43;
    constexpr auto pitch = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    check(doc->session().enqueueMidiInput(108, {0, engine::EventType::Controller, 1, 0, 0, 1, mod}, 76) &&
              doc->session().enqueueMidiInput(112, {0, engine::EventType::NoteOn, 1, 64, 9, 0, 1}, 80) &&
              doc->session().enqueueMidiInput(144, {0, engine::EventType::NoteExpression, 1, pitch, 0, 0, 1.}, 116) &&
              doc->session().enqueueMidiInput(160, {0, engine::EventType::NoteOff, 1, 64, 9, 0, 0}, 128),
          "record notes and channel controllers on both tracks across an Auto suppression boundary");
    block();
    block();
    const auto expected = [&](std::int64_t track) {
        const bool heard = track == 3 || overdub;
        return std::pair{tick(heard ? 112 - upstream : 80), tick(heard ? 160 - upstream : 128)};
    };
    const auto preview = doc->liveMidiTakes();
    check(preview.size() == 2 && std::all_of(preview.begin(), preview.end(), [&](const auto &take) {
        const auto [start, end] = expected(take.track);
        return take.notes.size() == 1 && take.notes.front().start == start && take.notes.front().end == end;
    }), overdub ? "overdub bypasses Auto suppression for the armed tracks" :
                  "Auto suppression uses raw onset and release while the other armed track uses heard time");
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "settle the Monitor Auto MIDI recording");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && landed->clips.size() == 2, "the Monitor Auto take lands on both tracks");
    if (!landed || !landed->ok) return;
    for (const auto id : landed->clips) {
        const auto read = engine::readClipDetails(doc->store(), id, true, true);
        if (!read.clip || read.clip->notes.size() != 1 || !read.clip->posTicks) {
            check(false, "read the landed Monitor Auto note");
            continue;
        }
        const auto [start, end] = expected(read.clip->trackId);
        const auto &note = read.clip->notes.front();
        check(*read.clip->posTicks + note.startTicks == start && note.durationTicks == end - start,
              "the landed note preserves both endpoints from its track's selected clock");
        const auto lanes = controllers::readLanes(doc->store(), id);
        const bool heardMod = read.clip->trackId == 3 || overdub;
        const auto modTime = tick(heardMod ? 108 - upstream : 76);
        check(lanes.ok && lanes.lanes.size() == 2 && lanes.lanes[0].controller == 1 &&
                  lanes.lanes[0].points.size() == 1 && lanes.lanes[0].points.front().value == mod &&
                  *read.clip->posTicks + lanes.lanes[0].points.front().timeTicks == modTime &&
                  lanes.lanes[1].controller == controllers::kPitchBend && lanes.lanes[1].points.size() == 1 &&
                  lanes.lanes[1].points.front().value == .75 &&
                  *read.clip->posTicks + lanes.lanes[1].points.front().timeTicks == tick(144 - upstream),
              "CC retains its audible or raw time, and pitch follows monitoring when the clip ends under a held note");
    }
}
// SC-50. Both tracks receive the same key. The release was played before the wrap but
// reaches the instrument just after it. Monitor Off records the played time, In the heard time.
void arrangementMidiReleaseTiming(const std::filesystem::path &path) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true,
        [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (request.ref->uid == "record.test.keys")
                return std::make_unique<SurfaceKnobs>(0, engine::EventFlow::Consume);
            return nullptr;
        }, error);
    check(doc != nullptr, "SC-50: a project for a delayed release at a wrap");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    // Exact ticks at 48 kHz and 120 BPM with all event offsets multiples of 25 frames.
    constexpr auto beat = textproj::kPPQ;
    const auto ticks = [](std::int64_t frames) { return frames * textproj::kPPQ / 24000; };
    doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                          "(31,'clap','record.test.keys','Keys','instrument')");
    check(set("chain.create", {{"id", 20}, {"track", 2}, {"ord", 0}, {"name", "Devices"}}) &&
              set("device.insert", {{"id", 21}, {"chain", 20}, {"ord", 0}, {"ref", 31}, {"name", "Keys"}, {"latency", 0}}) &&
              set("track.setArm", {{"id", 2}, {"armed", true}}) &&
              set("track.setArm", {{"id", 3}, {"armed", true}}) &&
              set("track.setRecordQuantize", {{"id", 2}, {"on", false}}) &&
              set("track.setRecordQuantize", {{"id", 3}, {"on", false}}) &&
              set("track.setMonitorMode", {{"id", 2}, {"mode", 1}}) &&
              set("track.setMonitorMode", {{"id", 3}, {"mode", 0}}) &&
              set("transport.setLoop", {{"on", true}, {"start", beat}, {"end", 2 * beat}}) && doc->synchronise(),
          "SC-50: two armed tracks with different monitoring and a loop at beat two");
    doc->prepare(48000, 64);
    if (!doc->startRecording(2 * beat - ticks(300), 0, false)) {
        check(false, "SC-50: Record starts 300 frames before the wrap");
        return;
    }
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io{outputs, nullptr, 2, 0, 64, 0};
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    auto &session = doc->session();
    using engine::EventType;
    check(session.enqueueMidiInput(100, {0, EventType::NoteOn, 1, 64, 9, 0, 1.}, 100) &&
              session.enqueueMidiInput(325, {0, EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Pitch), 9, 0, 3.}, 250) &&
              session.enqueueMidiInput(325, {0, EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Pressure), 9, 0, .5}, 250) &&
              session.enqueueMidiInput(325, {0, EventType::NoteExpression, 1,
                   static_cast<std::uint16_t>(ExpressionDim::Timbre), 9, 0, .25}, 250) &&
              session.enqueueMidiInput(350, {0, EventType::NoteOff, 1, 64, 9, 0, .5}, 275),
          "SC-50: a release arrives 75 frames late across the wrap");
    while (io.streamTimeSamples < 640)
        block();
    const auto preview = doc->liveMidiTakes();
    check(preview.size() == 2 && std::ranges::all_of(preview, [&](const auto &take) {
              return take.notes.size() == 1 && take.notes.front().end == 2 * beat - ticks(take.track == 2 ? 0 : 25);
          }),
          "SC-50: only the note heard past the wrap reaches the brace in the preview");
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "SC-50: loop recording settles");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && landed->clips.size() == 2, "SC-50: both tracks land a MIDI clip");
    if (!landed || !landed->ok)
        return;
    for (const auto id : landed->clips) {
        const auto clip = engine::readClipDetails(doc->store(), id, true, true).clip;
        check(clip && clip->notes.size() == 1 && clip->posTicks == beat && clip->lengthTicks == beat,
              "SC-50: one key in the loop on each track");
        if (!clip || clip->notes.size() != 1)
            continue;
        const bool monitored = clip->trackId == 2;
        const auto &note = clip->notes.front();
        check(note.startTicks == beat - ticks(200) && note.durationTicks == ticks(monitored ? 250 : 175) &&
                  note.releaseVelocity == 64,
              monitored ? "SC-50: Monitor In keeps the release heard after the wrap"
                        : "SC-50: Monitor Off keeps the release played before the wrap");
        const auto &curves = clip->noteExpressions.curves;
        check(curves.size() == 3 && std::ranges::all_of(curves, [&](const auto &curve) {
                  return curve.noteId == note.id && curve.points.size() == 1 &&
                         curve.points.front().time_ticks == ticks(monitored ? 225 : 150);
              }),
              monitored ? "SC-239: monitored expression keeps its heard offset across the wrap"
                        : "SC-239: bend, pressure and slide stay where played before the wrap");
    }
}
void arrangementMidiLoopRecord(const std::filesystem::path &path, bool mixed) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true,
        [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (request.ref->uid == "record.test.keys")
                return std::make_unique<SurfaceKnobs>(0, engine::EventFlow::Consume);
            return nullptr;
        }, error);
    check(doc != nullptr, "a project for MIDI loop recording");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr std::int64_t beatFrames = 24000; // one beat at 120 BPM and 48 kHz
    constexpr auto beat = textproj::kPPQ;
    doc->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES"
                          "(31,'clap','record.test.keys','Keys','instrument')");
    check(set("chain.create", {{"id", 20}, {"track", 2}, {"ord", 0}, {"name", "Devices"}}) &&
              set("device.insert", {{"id", 21}, {"chain", 20}, {"ord", 0}, {"ref", 31}, {"name", "Keys"}, {"latency", 0}}) &&
              set("track.setRecordQuantize", {{"id", 2}, {"on", mixed}, {"grid", "1/16"}}) &&
              set("track.setArm", {{"id", 2}, {"armed", true}}) &&
              set("track.setMonitorMode", {{"id", 2}, {"mode", 1}}) &&
              (!mixed || set("track.setArm", {{"id", 4}, {"armed", true}})) &&
              set("transport.setLoop", {{"on", true}, {"start", 0}, {"end", beat}}) && doc->synchronise(),
          "an armed instrument track, a one-beat loop and optionally an armed audio track");
    doc->prepare(48000, 64);
    const auto clipCount = [&] { return doc->store().db().execAndGet("SELECT count(*) FROM clips").getInt(); };
    const auto audioPasses = [&] {
        return doc->store().db().execAndGet(
            "SELECT count(*) FROM clips WHERE kind='audio' AND lane_id IS NOT NULL").getInt();
    };
    const auto before = clipCount();
    if (!doc->startRecording(0, mixed ? 1 : 0, false, 0, {}, audio::WavFormat::Float32, mixed)) {
        check(false, "Arrangement Record starts when an armed MIDI track is in the loop");
        std::printf("loop record: %s\n", doc->error().c_str());
        return;
    }
    std::array<float, 64> input{}, left{}, right{};
    input.fill(0.25f);
    const float *channels[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io{outputs, mixed ? channels : nullptr, 2, mixed ? 1 : 0, 64, 0};
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    bool sent = true;
    const auto play = [&](std::int64_t sample, engine::Event event) {
        while (io.streamTimeSamples + io.frames <= sample)
            block();
        sent = doc->session().enqueueMidiInput(sample, event, sample) && sent;
    };
    using engine::EventType;
    play(4800, {0, EventType::NoteOn, 1, 60, 1, 0, .8});
    play(4800, {0, EventType::Controller, 1, 0, 0, 64, 1.});
    // SC-565: MIDI-only holds the first note across the wrap. It keeps its whole played length,
    // its release velocity and the expression played after the wrap.
    if (!mixed)
        play(beatFrames + 500, {0, EventType::NoteExpression, 1, 0, 1, 0, .75});
    play(mixed ? 9600 : beatFrames + 1000, {0, EventType::NoteOff, 1, 60, 1, 0, mixed ? 0. : .5});
    play(beatFrames + 12000, {0, EventType::NoteOn, 1, 60, 2, 0, .7});
    play(beatFrames + 13000, {0, EventType::Controller, 1, 0, 0, 64, 0.});
    play(beatFrames + 14000, {0, EventType::NoteExpression, 1, 0, 2, 0, 1.5});
    play(beatFrames + 16800, {0, EventType::NoteOff, 1, 60, 2, 0, 0});
    while (io.streamTimeSamples < 2 * beatFrames + (mixed ? 0 : 2048))
        block();
    const auto live = doc->liveMidiTakes();
    check(sent && live.size() == 1 && live.front().start == 0 && live.front().end == beat &&
              live.front().notes.size() == 2 && clipCount() == before,
          "the pending clip draws both passes inside the loop while capture is running");
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "the loop capture settles");
    const auto landed = doc->takeLanded();
    check(landed && landed->ok && doc->liveMidiTakes().empty(), "the loop take lands");
    if (!landed || !landed->ok) {
        if (landed)
            std::printf("loop record: %s\n", landed->message.c_str());
        return;
    }
    const auto count = doc->store().db().execAndGet("SELECT count(*) FROM clips WHERE track_id=2 AND kind='midi'").getInt();
    check(count == 1, "both passes land in a single MIDI clip");
    if (count != 1)
        return;
    const auto clipId = doc->store().db().execAndGet("SELECT id FROM clips WHERE track_id=2 AND kind='midi'").getInt64();
    const auto read = [&] { return engine::readClipDetails(doc->store(), clipId, true, true).clip; };
    const auto recorded = read();
    check(recorded && !recorded->laneId && recorded->posTicks == 0 && recorded->lengthTicks == beat &&
              recorded->notes.size() == 2 && recorded->notes[0].key == 60 && recorded->notes[1].key == 60 &&
              recorded->notes[0].id != recorded->notes[1].id &&
              recorded->notes[0].startTicks == (mixed ? beat / 4 : beat / 5) &&
              recorded->notes[1].startTicks == beat / 2 &&
              recorded->noteExpressions.curves.size() == (mixed ? 1u : 2u),
          "the main clip covers the brace and retains additive notes, their times and their expression");
    const auto curve = [&](std::size_t note) -> const engine::NoteExpressionCurve * {
        for (const auto &found : recorded->noteExpressions.curves)
            if (found.noteId == recorded->notes[note].id && !found.points.empty())
                return &found;
        return nullptr;
    };
    check(recorded && recorded->notes.size() == 2 && curve(1) && curve(1)->points.front().value == 1.5f,
          "the second note keeps its own expression");
    const auto heldLength = beat + 240240 - beat / 5; // the release is 1000 frames after the wrap
    check(mixed || (recorded && recorded->notes.size() == 2 && recorded->notes[0].durationTicks == heldLength &&
                     recorded->notes[0].releaseVelocity == 64 && curve(0) &&
                     curve(0)->points.front().time_ticks == beat + 120120 - beat / 5 &&
                     curve(0)->points.front().value == .75f),
          "SC-565: a note held across the wrap keeps its whole length, release velocity and expression");
    const auto pedalPoints = [&] {
        const auto controls = controllers::readLanes(doc->store(), clipId);
        return controls.ok && !controls.lanes.empty() ? controls.lanes.front().points.size() : std::size_t{};
    };
    check(pedalPoints() == 2 && audioPasses() == (mixed ? 2 : 0), "both pedal changes and any audio passes are saved");
    check(doc->ops().undo().ok && audioPasses() == (mixed ? 1 : 0), "one Undo removes the second pass on all armed tracks");
    const auto first = read();
    check(first && first->notes.size() == 1 && first->notes.front().key == 60 && pedalPoints() == 1 &&
              (mixed || first->notes.front().durationTicks == heldLength),
          "the first pass stays in the same clip after Undo, with its held note's whole length");
    check(doc->ops().undo().ok && clipCount() == before, "one more Undo removes the first pass");
    check(doc->ops().redo().ok && doc->ops().redo().ok && audioPasses() == (mixed ? 2 : 0),
          "two Redos restore both passes");
    doc.reset();
    auto reopened = ui::ProjectDocument::open(path, false, {}, error);
    const auto saved = reopened ? engine::readClipDetails(reopened->store(), clipId, true, true).clip : decltype(recorded){};
    check(saved && saved->notes.size() == 2, "the additive clip survives reopening the project");
}
// SC-562 (ADR-0286 d2, d4). One take on the two MIDI tracks, each with its own Rec-Q choice. At 48 kHz
// and 120 BPM a beat is 24000 samples, so a sample that is a multiple of 25 is an exact tick.
struct TripletTake {
    std::int64_t startSample = 0, stopSample = 0;
    std::array<Payload, 2> choices; // tracks 2 and 3
    std::vector<std::int64_t> played; // song samples, one key each, in order
};
std::array<std::vector<std::int64_t>, 2> recordTripletTake(const std::filesystem::path &path, bool loop,
                                                          const TripletTake &take) {
    const auto tickOf = [](std::int64_t sample) { return sample * textproj::kPPQ / 24000; };
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "SC-562: a project for a triplet take");
    if (!doc)
        return {};
    std::ifstream schema(ADI_RECORD_QUANTIZE_SCHEMA);
    if (!schema)
        throw std::runtime_error("Cannot read staged Record Quantization schema");
    doc->store().db().exec(std::string{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()});
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    bool ready = !loop || set("transport.setLoop", {{"on", true}, {"start", tickOf(take.startSample)},
                                                    {"end", tickOf(take.stopSample + 1200)}});
    for (std::int64_t track = 2; track <= 3; ++track) {
        auto choice = take.choices[static_cast<std::size_t>(track - 2)];
        choice["id"] = track;
        choice["on"] = true;
        ready = set("track.setRecordQuantize", std::move(choice)) && set("track.setArm", {{"id", track}, {"armed", true}}) &&
                set("track.setMonitorMode", {{"id", track}, {"mode", 0}}) && ready;
    }
    check(ready && doc->synchronise(), "SC-562: two armed MIDI tracks with their Rec-Q choices");
    doc->prepare(48000, 64);
    if (!doc->startRecording(tickOf(take.startSample), 0, false, 0, {}, audio::WavFormat::Float32, false)) {
        check(false, "SC-562: the triplet take starts");
        return {};
    }
    std::array<float, 64> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io{outputs, nullptr, 2, 0, 64, 0};
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    bool sent = true;
    const auto play = [&](std::int64_t sample, engine::Event event) {
        const auto stream = sample - take.startSample;
        while (io.streamTimeSamples + io.frames <= stream)
            block();
        sent = doc->session().enqueueMidiInput(stream, event, stream) && sent;
    };
    for (std::size_t i = 0; i < take.played.size(); ++i) {
        const auto key = static_cast<std::uint16_t>(60 + i);
        play(take.played[i], {0, engine::EventType::NoteOn, 1, key, i + 1, 0, .8});
        play(take.played[i] + 100, {0, engine::EventType::NoteOff, 1, key, i + 1, 0, 0});
    }
    while (io.streamTimeSamples < take.stopSample - take.startSample)
        block();
    doc->stopRecording();
    block();
    doc->release();
    const auto landed = doc->settleRecording() ? doc->takeLanded() : std::nullopt;
    check(sent && landed && landed->ok, "SC-562: the triplet take lands");
    std::array<std::vector<std::int64_t>, 2> starts;
    for (std::int64_t track = 2; track <= 3; ++track) {
        SQLite::Statement clips(doc->store().db(),
                                "SELECT id FROM clips WHERE track_id=? AND kind='midi' AND lane_id IS NULL");
        clips.bind(1, track);
        if (!clips.executeStep())
            continue;
        const auto clip = engine::readClipDetails(doc->store(), clips.getColumn(0).getInt64(), true).clip;
        if (!clip || !clip->posTicks)
            continue;
        auto notes = clip->notes;
        std::sort(notes.begin(), notes.end(), [](const auto &a, const auto &b) { return a.key < b.key; });
        for (const auto &note : notes)
            starts[static_cast<std::size_t>(track - 2)].push_back(*clip->posTicks + note.startTicks -
                                                                  clip->contentOffsetTicks);
    }
    return starts;
}
// ADR-0286 d2 and d4 for a linear take and for a loop pass: the nearest straight or triplet line the
// take's bounds allow, a tie to the later line, and a note with no allowed line left where it was played.
void arrangementMidiRecordTriplets(const std::filesystem::path &dir, bool loop) {
    constexpr auto beat = textproj::kPPQ;
    const std::string kind = loop ? "loop pass" : "linear take";
    const auto expect = [&](bool ok, const std::string &what) { check(ok, (what + " (" + kind + ")").c_str()); };
    const Payload with8{{"grid", "1/8"}, {"triplets", "with"}}, only8{{"grid", "1/8"}, {"triplets", "only"}};
    // 0.30, 5/12 and 0.45 of a beat.
    const auto first = recordTripletTake(dir / (kind + "-eighths.adi"), loop, {0, 30000, {with8, only8}, {7200, 10000, 10800}});
    const auto &with = first[0], &only = first[1];
    expect(with.size() == 3 && with[0] == beat / 3, "1/8 + 1/8T: a played 0.30 of a beat lands on 1/3");
    expect(with.size() == 3 && with[2] == beat / 2, "1/8 + 1/8T: a played 0.45 of a beat lands on 1/2");
    expect(with.size() == 3 && with[1] == beat / 2,
           "1/8 + 1/8T: a tie at 5/12 of a beat goes to the later line, 1/2");
    expect(only.size() == 3 && only[0] == beat / 3 && only[1] == beat / 3 && only[2] == beat / 3,
           "1/8T: 0.30, 5/12 and 0.45 of a beat land on 1/3");
    // 0.1833 of a beat: 1/6 is nearest of the 1/16 + 1/16T lines; straight 1/16 gives 1/4.
    const auto sixteenths = recordTripletTake(dir / (kind + "-sixteenths.adi"), loop,
        {0, 30000, {Payload{{"grid", "1/16"}, {"triplets", "with"}}, Payload{{"grid", "1/16"}}}, {4400}});
    expect(sixteenths[0] == std::vector<std::int64_t>{beat / 6} && sixteenths[1] == std::vector<std::int64_t>{beat / 4},
           "1/16 + 1/16T: a played 0.18 of a beat lands on 1/6, where straight 1/16 gives 1/4");
    // The take begins at 0.53 of a beat and stops at 0.75; the note is played at 0.55.
    const auto late = recordTripletTake(dir / (kind + "-late.adi"), loop,
        {12725, 18000, {with8, Payload{{"grid", "1/8"}}}, {13200}});
    expect(late[0] == std::vector<std::int64_t>{beat * 2 / 3},
           "1/8 + 1/8T: the nearest line 1/2 lies before the take, so 0.55 lands on 2/3");
    expect(late[1] == std::vector<std::int64_t>{13200 * beat / 24000},
           "straight 1/8: no line lies inside the take, so 0.55 stays where it was played");
}
void mixedPunchKeepsMidi(const std::filesystem::path &dir, bool keepSecondAudio = false, bool refuseMidi = false) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "mixed-punch.adi", true, {}, error);
    check(doc != nullptr, "SC-26: a project for a mixed punch take");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr int frames = 64;
    const auto tempo = doc->view().current()->tempo;
    // Both authored offsets are smaller than a sample. The canonical
    // sample-to-tick conversion falls beyond both ends of this brace.
    const auto start = tempo->secondsToTicks(static_cast<double>(frames) / 48000) + 16;
    const auto end = tempo->secondsToTicks(3.0 * frames / 48000) - 16;
    if (!set("track.setArm", {{"id", 2}, {"armed", true}}) ||
        !set("track.setArm", {{"id", 4}, {"armed", true}}) ||
        !set("track.setMonitorMode", {{"id", 2}, {"mode", 0}}) ||
        !set("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) ||
        (keepSecondAudio && (!set("track.setArm", {{"id", 5}, {"armed", true}}) ||
                             !set("track.setMonitorMode", {{"id", 5}, {"mode", 1}}) ||
                             !set("track.setKeepMonitoringLatency", {{"id", 5}, {"on", true}}))) ||
        !set("transport.setLoop", {{"on", false}, {"start", start}, {"end", end}}) ||
        !set("transport.setPunch", {{"in", true}, {"out", true}}) || !doc->synchronise())
        throw std::runtime_error("could not configure the mixed punch take");
    doc->prepare(48000, frames);
    const auto recovery = dir / "punch-recovery";
    if (!doc->startRecording(0, 1, false, 4 * frames, media::pathUtf8(recovery)))
        throw std::runtime_error(doc->error());

    std::array<float, frames> in{}, left{}, right{};
    in.fill(.25f);
    const float *inputs[]{in.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    block();
    check(doc->session().enqueueMidiInput(80, {0, engine::EventType::NoteOn, 1, 64, 9, 0, 1.0}, 80) &&
              doc->session().enqueueMidiInput(112, {0, engine::EventType::NoteOff, 1, 64, 9, 0, 64 / 127.0}, 112),
          "SC-26: capture one MIDI note within the brace");
    io.unmeasuredInputGap = refuseMidi;
    block();
    io.unmeasuredInputGap = false;
    block();
    const auto preview = doc->liveMidiTakes();
    check(preview.size() == 1 && preview.front().start == start && preview.front().end == end,
          "SC-26: the MIDI preview preserves both authored punch ticks within the captured samples");
    if (refuseMidi)
        doc->store().db().exec("CREATE TEMP TRIGGER refuse_midi BEFORE INSERT ON main.clips "
                               "WHEN NEW.kind='midi' BEGIN SELECT RAISE(ABORT,'MIDI write refused'); END");
    doc->stopRecording();
    block();
    if (!refuseMidi)
        doc->release();
    // Service the window's normal owner turns after recording has stopped.
    // The writer and the publication worker both have to finish before the
    // recovery folder and the committed clip rows can be inspected.
    auto tickTime = io.streamTimeSamples;
    const bool published = test::waitForEvent("SC-26 mixed punch take publication", [&] {
        if (doc->landingTake())
            doc->tick(++tickTime);
        return !doc->landingTake();
    });
    check(published && doc->settleRecording(), "SC-26: settle the mixed punch take");

    std::filesystem::path capture;
    for (const auto &entry : std::filesystem::directory_iterator(recovery))
        if (entry.is_directory() && media::pathUtf8(entry.path().filename()).starts_with(".adi-record-"))
            capture = entry.path();
    const auto landed = doc->takeLanded();
    if (refuseMidi) {
        doc->store().db().exec("DROP TRIGGER refuse_midi");
        if (landed) std::printf("SC-679 punch refusal: %s\n", landed->message.c_str());
        check(landed && !landed->ok && landed->warns() && !capture.empty() &&
                  landed->message.find(media::pathUtf8(capture)) != std::string::npos &&
                  landed->message.find("compensated punch range") != std::string::npos &&
                  landed->message.find("frames of audio lost") != std::string::npos &&
                  landed->message.find("MIDI write refused") != std::string::npos &&
                  landed->message.find("Try Capture MIDI") != std::string::npos,
              "SC-679: punch refusal preserves both causes, the gap, folder and recovery hint");
        check(doc->captureRecentMidi(0, false).ok, "SC-58: the refused punch note can be captured");
        doc->release();
        return;
    }
    const int expectedClips = keepSecondAudio ? 2 : 1;
    check(landed && landed->ok && landed->clips.size() == static_cast<std::size_t>(expectedClips) &&
              landed->message.find("compensated punch range") != std::string::npos && !capture.empty() &&
              landed->message.find(media::pathUtf8(capture)) != std::string::npos,
          "preserve the placeable tracks and report the rejected audio's full directory");
    if (!keepSecondAudio)
        check(landed && landed->warns() &&
                  landed->message.find("Audio stayed in the recording folder because no audio remains within the "
                                       "compensated punch range") != std::string::npos,
              "SC-679: audio outside its punch range with the MIDI kept still warns, so the window shows it");
    else
        check(landed && landed->warns() &&
                  landed->message.find("A piece of the take is missing: the audio of \"3 Audio\" fell outside its "
                                       "compensated punch range.") != std::string::npos,
              "SC-679: a punched take that lost one track's audio warns and names the track");
    auto &db = doc->store().db();
    check(db.execAndGet("SELECT count(*) FROM media_files").getInt() == (keepSecondAudio ? 1 : 0) &&
              db.execAndGet("SELECT count(*) FROM clips WHERE track_id=4").getInt() == 0,
          "the fully clipped track has no clip or imported audio");
    if (landed && landed->clips.size() == static_cast<std::size_t>(expectedClips)) {
        if (keepSecondAudio) {
            SQLite::Statement kept(db, "SELECT c.pos_ticks,c.length_ticks,a.src_start_frames,a.src_len_frames,a.warp_enabled "
                                       "FROM clips c JOIN audio_clips a ON a.clip_id=c.id WHERE c.id=? AND c.track_id=5");
            kept.bind(1, landed->clips.front());
            check(kept.executeStep() && kept.getColumn(0).getInt64() == start &&
                      kept.getColumn(1).getInt64() == end - start && kept.getColumn(2).getInt64() == 0 &&
                      kept.getColumn(3).getInt64() == 2 * frames && kept.getColumn(4).getInt() == 1,
                  "SC-255: the monitored track keeps its own authored, sample-exact Warp interval");
            kept.reset();
        }
        const auto detail = engine::readClipDetails(doc->store(), landed->clips.back(), true, true);
        check(detail.clip && detail.clip->kind == "midi" && detail.clip->trackId == 2 &&
                  detail.clip->posTicks == start && detail.clip->lengthTicks == end - start &&
                  detail.clip->notes.size() == 1 && detail.clip->notes.front().key == 64,
              "SC-26: the MIDI clip lands at the authored brace without overwriting either side");
        check(doc->ops().undo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt() == 0 &&
                  doc->ops().redo().ok && db.execAndGet("SELECT count(*) FROM clips").getInt() == expectedClips,
              "the landed tracks are undone and redone as one edit");
    }
    const auto wav = capture / "take-0.wav";
    const bool retained = !capture.empty() && std::filesystem::is_regular_file(wav);
    check(retained, "SC-26: the private WAV remains available for recovery");
    if (keepSecondAudio)
        check(!capture.empty() && std::filesystem::is_regular_file(capture / "take-1.wav"),
              "SC-255: partial publication retains the entire original recording directory");
    if (retained) {
        audio::WavReader reader(wav);
        std::array<float, 2 * frames> samples{};
        check(reader.channels() == 1 && reader.frames() == samples.size() &&
                  reader.read(samples.data(), static_cast<std::uint32_t>(samples.size())) == samples.size() &&
                  std::all_of(samples.begin(), samples.end(), [](float value) { return value == .25f; }),
              "SC-26: the retained WAV contains all the original punched PCM");
    }
}
// SC-679 (F3, ruled 25 December): a take that lost the sound of one track says so in one sentence, and the
// window shows it (a song opened during the take, a save waiting for it test warns()). A take that lost
// nothing does not warn. "3 Audio" corrects by the device's round trip, "4 Audio" keeps monitoring latency.
void lostTakeAudioWarns(const std::filesystem::path &dir, bool loop, bool midiOnly, bool lost) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "lost-take-audio.adi", true, {}, error);
    check(doc != nullptr, "SC-679: a project for a take that may lose audio");
    if (!doc)
        return;
    const auto set = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok;
    };
    constexpr int frames = 64;
    const auto loopEnd = doc->view().current()->tempo->secondsToTicks(4.0 * frames / 48000.0);
    if (!set("track.setArm", {{"id", 2}, {"armed", true}}) || !set("track.setArm", {{"id", 4}, {"armed", true}}) ||
        !set("track.setMonitorMode", {{"id", 2}, {"mode", 0}}) ||
        !set("track.setMonitorMode", {{"id", 4}, {"mode", 0}}) ||
        (!midiOnly && (!set("track.setArm", {{"id", 5}, {"armed", true}}) ||
                       !set("track.setMonitorMode", {{"id", 5}, {"mode", 1}}) ||
                       !set("track.setKeepMonitoringLatency", {{"id", 5}, {"on", true}}))) ||
        (loop && !set("transport.setLoop", {{"on", true}, {"start", 0}, {"end", loopEnd}})) || !doc->synchronise())
        throw std::runtime_error("could not configure the take that may lose audio");
    doc->prepare(48000, frames);
    // A round trip longer than the whole take leaves nothing of "3 Audio" inside it.
    const auto recovery = dir / "recordings";
    if (!doc->startRecording(0, 1, false, lost ? 16 * frames : 0, media::pathUtf8(recovery)))
        throw std::runtime_error(doc->error());
    std::array<float, frames> in{}, left{}, right{};
    in.fill(.25f);
    const float *inputs[]{in.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    block();
    check(doc->session().enqueueMidiInput(80, {0, engine::EventType::NoteOn, 1, 64, 9, 0, 1.0}, 80) &&
              doc->session().enqueueMidiInput(112, {0, engine::EventType::NoteOff, 1, 64, 9, 0, .5}, 112),
          "SC-679: one note is played while the take records");
    // Five blocks: the loop of four wraps once, so the loop take has two passes.
    for (int i = 0; i < 4; ++i)
        block();
    doc->stopRecording();
    block();
    doc->release();
    check(doc->settleRecording(), "SC-679: the take settles");
    const auto landed = doc->takeLanded();
    auto &db = doc->store().db();
    const auto clipsOn = [&](int track) {
        return db.execAndGet("SELECT count(*) FROM clips WHERE track_id=" + std::to_string(track)).getInt();
    };
    check(landed && landed->ok && clipsOn(2) >= 1, "SC-679: the take lands with its MIDI");
    if (!lost) {
        check(landed && !landed->warns() && landed->message.find("is missing") == std::string::npos &&
                  clipsOn(4) >= 1 && (midiOnly || clipsOn(5) >= 1),
              loop ? "SC-679: a loop take that lost nothing does not warn"
                   : "SC-679: a take that lost nothing does not warn");
        return;
    }
    std::filesystem::path capture;
    for (const auto &entry : std::filesystem::directory_iterator(recovery))
        if (entry.is_directory() && media::pathUtf8(entry.path().filename()).starts_with(".adi-record-"))
            capture = entry.path();
    const bool named = landed && !capture.empty() && landed->message.find(media::pathUtf8(capture)) != std::string::npos;
    check(clipsOn(4) == 0 && (midiOnly || clipsOn(5) >= 1),
          "SC-679: the track whose sound fell outside the take gets no clip, the others do");
    if (loop)
        check(named && landed->warns() &&
                  landed->message.find("The sound of passes 1 and 2 on \"3 Audio\" is missing: after latency "
                                       "compensation, none of it lies within the take.") != std::string::npos &&
                  (!midiOnly || landed->message.starts_with("Recorded MIDI in the loop.")),
              midiOnly ? "SC-679: a loop take that kept only its MIDI warns and names the track and its passes"
                       : "SC-679: a loop take that lost one track's passes warns and names the track and its passes");
    else
        check(named && landed->warns() &&
                  landed->message.find("A piece of the take is missing: the audio of \"3 Audio\" fell before the "
                                       "song's start after latency compensation.") != std::string::npos,
              "SC-679: a take that lost one track's audio before the song's start warns and names the track");
}
// MX-23 and SRF-02: a fader dragged is heard while it moves, writes nothing until the mouse lets go, then
// lands as one undo step; Esc puts it back (Live 12 manual 18.1).
void mixerDragHeard(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "drag.adi", true, {}, error);
    check(doc != nullptr, "a project to drag a fader in");
    if (!doc)
        return;
    OpRequest add;
    add.opType = "track.create";
    add.payload = {{"id", 8}, {"kind", "audio"}, {"name", "Tone"}};
    check(doc->ops().submit(add).ok && doc->synchronise(), "a track for the tone");
    Tone tone;
    doc->session().setSourcesFor([&](std::int64_t id) {
        return id == 8 ? std::vector<engine::Node *>{&tone} : std::vector<engine::Node *>{};
    });
    check(doc->session().rebuild(), "the tone in the graph");
    doc->prepare(48000, 64);
    std::array<float, 64> l{}, r{};
    float *channels[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = channels;
    io.numOut = 2;
    io.frames = 64;
    std::int64_t stream = 0;
    doc->mailbox().post(ui::TransportMailbox::Command::Play);
    // The level heard: the peak of L over a few blocks, once a frame has settled.
    const auto heard = [&] {
        float peak = 0;
        for (int b = 0; b < 24; ++b) {
            io.streamTimeSamples = stream;
            doc->process(io);
            stream += 64;
            doc->tick(stream);
            if (b >= 12)
                for (const float v : l)
                    peak = std::max(peak, std::abs(v));
        }
        return static_cast<double>(peak);
    };
    const auto storedDb = [&] {
        return doc->store().db().execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id = 8").getDouble();
    };
    const double base = heard();
    const auto ops = doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
    check(base > .05, "the tone is heard at 0 dB");
    gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, 8, {}, {-70, 6, -150}};
    check(doc->beginMixerDrag(fader, -12, "Change Track Volume") && doc->mixerDragging(), "the fader drag begins");
    const double dragged = heard();
    check(std::abs(dragged / base - std::pow(10.0, -12 / 20.0)) < .03 && storedDb() == 0 &&
              doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == ops,
          "dragged to -12 dB, it is heard at -12 dB while nothing is written");
    check(doc->mixerDrag(-24), "further down");
    check(std::abs(heard() / base - std::pow(10.0, -24 / 20.0)) < .03, "heard at -24 dB as it moves");
    check(doc->endMixerDrag() && !doc->mixerDragging() && std::abs(storedDb() + 24) < 1e-6 &&
              doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Change Track Volume" &&
              doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == ops + 1,
          "let go, the final value is one op, one undo step named for the fader");
    check(std::abs(heard() / base - std::pow(10.0, -24 / 20.0)) < .03, "and stays heard where it was let go");
    check(doc->ops().undo().ok && doc->synchronise() && storedDb() == 0 && std::abs(heard() / base - 1) < .03,
          "one Undo puts the fader and the sound back");
    check(doc->beginMixerDrag(fader, -40, "Change Track Volume"), "another drag");
    check(heard() / base < .03, "heard at -40 dB");
    doc->cancelMixerDrag();
    check(!doc->mixerDragging() && storedDb() == 0 && std::abs(heard() / base - 1) < .03 &&
              doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == ops + 1,
          "Esc puts it back: heard at 0 dB again, nothing written");
    // A drag that ends where it began commits nothing.
    check(doc->beginMixerDrag(fader, 0, "Change Track Volume") && doc->mixerDrag(-6) && doc->mixerDrag(0) &&
              doc->endMixerDrag() && doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == ops + 1,
          "a drag back to where it began is no undo step");
    // Pan, the same way.
    gesture::RelativeScalarSelection pan{gesture::ScalarKind::TrackPan, 8, {}, {-1, 1, std::nullopt}};
    check(doc->beginMixerDrag(pan, .5, "Change Track Panning") && doc->endMixerDrag() &&
              std::abs(doc->store().db().execAndGet("SELECT pan FROM mixer_strip WHERE track_id = 8").getDouble() - .5) < 1e-9 &&
              doc->ops().nextUndo()->label == "Change Track Panning",
          "a pan drag lands as one step too");
    doc->release();
}
struct ProcessMemory {
    std::uint64_t residentKiB = 0, peakKiB = 0;
};
ProcessMemory processMemory() {
    ProcessMemory memory;
#if defined(__linux__)
    std::ifstream status("/proc/self/status");
    std::string field;
    while (std::getline(status, field)) {
        if (field.starts_with("VmRSS:") || field.starts_with("VmHWM:")) {
            const auto value = field.find_first_of("0123456789");
            if (value == std::string::npos)
                continue;
            const auto kib = std::strtoull(field.c_str() + value, nullptr, 10);
            if (field.starts_with("VmRSS:"))
                memory.residentKiB = kib;
            else
                memory.peakKiB = kib;
        }
    }
#endif
    return memory;
}
void manyTrackMemory(const std::filesystem::path &dir) {
    constexpr std::int64_t trackCount = 256, firstAddedTrack = 8, faderTrack = 4;
    const auto file = dir / "many-track-memory.adi";
    {
        StoreError error{};
        auto store = Store::createNewProject(file, error);
        check(store != nullptr, "many-track memory: create the project fixture");
        if (!store)
            return;
        std::vector<OpRequest> tracks;
        // New already has four Arrangement tracks and Main.
        for (std::int64_t i = 0; i < trackCount - 4; ++i) {
            auto &add = tracks.emplace_back();
            add.opType = "track.create";
            add.payload = {{"id", firstAddedTrack + i}, {"kind", "audio"}, {"name", "Empty track"}};
        }
        const auto seeded = OpJournal(*store).commit(tracks);
        check(seeded.ok, "many-track memory: seed 256 empty arrangement tracks");
        if (!seeded.ok)
            return;
    }
    const auto report = [](const char *phase, ui::ProjectDocument *doc, ProcessMemory memory) {
        std::printf("256 tracks %s: RSS %llu KiB, HWM %llu KiB", phase,
                    static_cast<unsigned long long>(memory.residentKiB), static_cast<unsigned long long>(memory.peakKiB));
        if (doc != nullptr) {
            auto &host = doc->session().graph();
            const auto graph = host.currentGraph();
            const auto stats = host.stats();
            std::printf(", PDC %zu bytes, graphs %lld published / %lld swapped / %lld reclaimed",
                        graph != nullptr ? graph->compensationBytes() : 0,
                        static_cast<long long>(stats.published), static_cast<long long>(stats.swaps),
                        static_cast<long long>(stats.reclaimed));
        }
        std::printf("\n");
    };
    report("before open", nullptr, processMemory());
    Tone tone;
    std::string error;
    auto doc = ui::ProjectDocument::open(file, false, {}, error);
    check(doc && doc->session().model().tracks.size() == trackCount + 3, "many-track memory: open all 256 tracks");
    if (!doc)
        return;
    report("open", doc.get(), processMemory());
    const auto openPdc = doc->session().graph().currentGraph()->compensationBytes();

    // A test signal on one otherwise empty track makes the same real callback
    // path prove the fader still sounds right. It adds no media or plugin.
    doc->session().setSourcesFor([&](std::int64_t id) {
        return id == faderTrack ? std::vector<engine::Node *>{&tone} : std::vector<engine::Node *>{};
    });
    constexpr int frames = 512;
    doc->prepare(48000, frames);
    report("prepare", doc.get(), processMemory());
    const auto preparedPdc = doc->session().graph().currentGraph()->compensationBytes();
    std::array<float, frames> l{}, r{};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    std::int64_t stream = 0;
    const auto block = [&] {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += frames;
        doc->tick(stream / 48);
        return std::max(*std::max_element(l.begin(), l.end()), *std::max_element(r.begin(), r.end()));
    };
    doc->mailbox().post(ui::TransportMailbox::Command::Play);
    for (int i = 0; i < 8; ++i)
        (void)block();
    const double base = block();
    check(base > .05, "many-track memory: the graph is actually playing the test signal");
    report("callbacks and ticks", doc.get(), processMemory());

    const auto storedDb = [&] {
        return doc->store().db().execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id = 4").getDouble();
    };
    const auto ops = OpJournal(doc->store()).count();
    const gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, faderTrack, {}, {-70, 6, -150}};
    const bool started = doc->beginMixerDrag(fader, std::nullopt, "Change Track Volume");
    check(started, "many-track memory: start a real live fader gesture");
    report("fader begin", doc.get(), processMemory());
    if (!started) {
        doc->release();
        return;
    }
    const auto afterBegin = doc->session().graph().stats();
    ProcessMemory duringDrag;
    bool moved = true;
    for (int i = 1; i <= 20; ++i) {
        moved = doc->mixerDrag(-i) && moved;
        (void)block();
        const auto memory = processMemory();
        duringDrag.residentKiB = std::max(duringDrag.residentKiB, memory.residentKiB);
        duringDrag.peakKiB = std::max(duringDrag.peakKiB, memory.peakKiB);
    }
    const double dragged = block();
    report("20 fader updates (peak)", doc.get(), duringDrag);
    check(moved && storedDb() == 0 && OpJournal(doc->store()).count() == ops &&
              std::abs(dragged / base - .1) < .025,
          "many-track memory: the gesture changes the sound without writing history");
    check(doc->session().graph().stats().published == afterBegin.published,
          "many-track memory: live fader updates do not publish another graph");
    check(doc->endMixerDrag() && std::abs(storedDb() + 20) < 1e-6 &&
              OpJournal(doc->store()).count() == ops + 1 && doc->ops().nextUndo() &&
              doc->ops().nextUndo()->label == "Change Track Volume",
          "many-track memory: fader release writes one Undo step at the final level");
    report("fader release", doc.get(), processMemory());
    for (int i = 0; i < 8; ++i)
        (void)block();
    check(doc->ops().undo().ok && doc->synchronise(), "many-track memory: undo the fader edit");
    for (int i = 0; i < 8; ++i)
        (void)block();
    check(storedDb() == 0 && std::abs(block() / base - 1.) < .025,
          "many-track memory: one Undo restores the level and the sound");
    report("Undo, callbacks and collection", doc.get(), processMemory());
    // Leave room for real summing inputs and Track Delay history. Most edges
    // on the empty strips do not need an 8K-sample reserve of their own.
    check(std::max(openPdc, preparedPdc) < 36U * 1024U * 1024U,
          "many-track memory: empty-track PDC rings stay below 36 MiB");
    doc->release();
    doc.reset();
    report("close", nullptr, processMemory());
}
void metronomeAndLoopPlayback(const std::filesystem::path &dir) {
    std::string error;
    auto document = ui::ProjectDocument::open(dir / "transport.adi", true, {}, error);
    if (!document)
        throw std::runtime_error(error);
    auto &mailbox = document->mailbox();
    using Command = ui::TransportMailbox::Command;
    const auto set = [&](const char *type, Payload values) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(values);
        return document->ops().submit(request).ok && document->synchronise();
    };
    constexpr int blockFrames = 256;
    constexpr auto beatSamples = 24000;
    const auto q = textproj::kPPQ;
    device::DeviceCore driver;
    check(driver.open(*document, 48000, blockFrames, blockFrames).opened, "SC-441: synthetic stereo device opens");
    std::array<float, blockFrames> left{}, right{}, input{};
    input.fill(.125f);
    float *outputs[]{left.data(), right.data()};
    const float *inputs[]{input.data()};
    const auto callback = [&] {
        driver.process(outputs, 2, inputs, 1, blockFrames, engine::OutputChannelMap{3});
    };
    const auto loud = [&](float threshold) {
        return std::ranges::any_of(left, [threshold](float sample) { return std::abs(sample) > threshold; });
    };
    check(set("transport.setMetronome", {{"on", true}}) && mailbox.post(Command::Play),
          "SC-441: enable metronome during ordinary playback with the default Cue pair");
    callback();
    check(mailbox.playing() && loud(.1f) && left == right && !readTransportSettings(document->store()).loopEnabled,
          "SC-441: ordinary Play clicks through physical outputs 1/2 with no loop or record");
    check(mailbox.post(Command::Locate, beatSamples + beatSamples / 2), "SC-441: locate between quarter notes");
    callback();
    bool nextBeat = false;
    for (int i = 0; i < beatSamples / blockFrames; ++i) {
        callback();
        if (mailbox.position() > 2 * beatSamples && loud(.1f)) {
            nextBeat = true;
            break;
        }
    }
    check(nextBeat && left == right, "SC-441: ordinary playback also clicks on the next beat after an off-grid locate");
    mailbox.post(Command::Stop);
    callback();

    const auto wav = dir / "late.wav";
    const std::vector<float> pcm(beatSamples, .5f);
    {
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(pcm.data(), static_cast<std::uint32_t>(pcm.size()));
    }
    ui::AudioImport imported;
    if (!document->prepareImport(media::pathUtf8(wav), 1'700'000'000'000'000, imported))
        throw std::runtime_error(document->error());
    constexpr auto lateBeat = 17;
    auto dropped = ui::dropAudio(*document->view().current(), 4, lateBeat * q, "Late clip", imported);
    check(dropped.refusal.empty() && document->ops().submit(std::move(dropped.ops)).ok && document->synchronise() &&
              set("transport.setLoop", {{"on", true}, {"start", 0}, {"end", 16 * q}}),
          "SC-445: a real clip lies beyond the enabled empty four-bar loop");
    check(mailbox.post(Command::Locate, lateBeat * beatSamples) && mailbox.post(Command::Play),
          "SC-445: Play from the later clip through the ordinary mailbox");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        callback();
        if (mailbox.playing()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < until);
    check(mailbox.playing() && mailbox.position() == lateBeat * beatSamples + blockFrames && loud(.22f) &&
              readTransportSettings(document->store()).loopEnabled,
          "SC-445: the later program audio is heard and the saved Loop switch stays on");
    mailbox.post(Command::Stop);
    callback();
    const bool started = set("track.setArm", {{"id", 4}, {"armed", true}}) &&
                         document->startRecording(lateBeat * q, 1, false);
    check(started, "SC-445: Record can start after the enabled brace");
    if (started) {
        callback();
        auto &session = document->session();
        check(!session.transport().looping() &&
                  session.recording().acceptedFrames() == blockFrames &&
                  mailbox.position() == lateBeat * beatSamples + blockFrames,
              "SC-445: the after-End recording uses a linear take on the actual playback clock");
    }
    driver.close();
    if (started) {
        const bool settled = document->settleRecording();
        const auto landed = document->takeLanded();
        check(settled && landed && landed->ok && landed->clips.size() == 1,
              "SC-445: the linear recording lands as one clip with Loop still enabled");
    }
}

// walk-A A21: an edit committed during playback never interrupts it (Live). A clip plays; a fader drag
// let go and a plain fader commit each rebuild the graph, and no block after either is silent while the
// clip sounds. Blocks run back to back, as a callback does, with no time for a cold reader to catch up.
void commitKeepsClipSounding(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "commit.adi", true, {}, error);
    check(doc != nullptr, "a project to commit in while playing");
    if (!doc)
        return;
    const auto wav = dir / "tone.wav";
    {
        std::vector<float> samples(48000 * 8);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<float>(.2 * std::sin(2 * 3.141592653589793 * 750 * static_cast<double>(i) / 48000));
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    ui::AudioImport import;
    check(doc->prepareImport(wav.string(), 1'700'000'000'000'000, import), "the clip's file imports");
    auto dropped = ui::dropAudio(*doc->view().current(), 4, 0, "tone", import);
    check(dropped.refusal.empty() && doc->ops().submit(std::move(dropped.ops)).ok && doc->synchronise(),
          "an 8 s clip on 3 Audio");
    constexpr int frames = 480; // the block the window's device ran at 48 kHz
    doc->prepare(48000, frames);
    std::array<float, frames> l{}, r{};
    float *channels[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = channels;
    io.numOut = 2;
    io.frames = frames;
    std::int64_t stream = 0;
    const auto block = [&] {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += frames;
        doc->tick(stream);
        float peak = 0;
        for (const float v : l)
            peak = std::max(peak, std::abs(v));
        return peak;
    };
    doc->mailbox().post(ui::TransportMailbox::Command::Play);
    // Play waits for the clip's first pages; then it sounds.
    int waited = 0;
    while (block() == 0 && waited++ < 500)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    int sounding = 0;
    for (int b = 0; b < 20; ++b)
        sounding += block() > .05f;
    check(doc->mailbox().playing() && sounding == 20, "Play: the clip sounds in every block");
    // The silent blocks right after a commit, back to back.
    constexpr int burstBlocks = 20;
    const auto silentAfter = [&] {
        int silent = 0;
        for (int b = 0; b < burstBlocks; ++b)
            silent += block() == 0;
        return silent;
    };
    // DF-E134: the drag shares the playing reader. Two back-to-back bursts outrun its
    // 16,384-frame read-ahead. Prime only the existing reader, before any edit.
    auto *playing = doc->session().clips();
    check(playing && playing->prime(), "the playing reader covers the drag");
    gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, 4, {}, {-70, 6, -150}};
    check(doc->beginMixerDrag(fader, -3, "Change Track Volume") && doc->mixerDrag(-6), "a fader drag while playing");
    check(silentAfter() == 0, "the drag itself is heard without a gap");
    check(doc->endMixerDrag(), "let go: 'Change Track Volume' commits");
    const int released = silentAfter();
    std::printf("silent blocks after the fader is let go: %d\n", released);
    check(released == 0, "no block after the fader is let go is silent");
    OpRequest volume;
    volume.opType = "mixer.setVolume";
    volume.payload = {{"id", 4}, {"db", -12}};
    check(doc->ops().submit(volume).ok && doc->synchronise(), "a plain fader commit while playing");
    const int committed = silentAfter();
    std::printf("silent blocks after a plain commit: %d\n", committed);
    check(committed == 0, "no block after a plain commit is silent");
    // DF-E134: cover both bursts on the running reader before the gesture. A replacement
    // reader can miss its prime deadline even when these pages are already in memory.
    auto *heldReader = doc->session().clips();
    const auto atPan = doc->session().transport();
    auto atRelease = atPan;
    atRelease.advance(burstBlocks * frames);
    check(heldReader && heldReader->primeAt(atPan, atRelease), "the playing reader covers pan and release");
    check(doc->beginMixerDrag(fader, -9, "Change Track Volume"), "a fader held while playing");
    OpRequest pan;
    pan.opType = "mixer.setPan";
    pan.payload = {{"id", 4}, {"pan", .25}};
    check(doc->ops().submit(pan).ok && doc->synchronise(), "a pan commit while the fader is held");
    check(doc->session().clips() == heldReader, "a pan commit under a held fader keeps the playing reader");
    const int held = silentAfter();
    std::printf("silent blocks after a commit under a held fader: %d\n", held);
    check(held == 0, "no block after a commit under a held fader is silent");
    check(*std::max_element(r.begin(), r.end()) > *std::max_element(l.begin(), l.end()),
          "the rightward pan takes effect while the fader is held");
    OpRequest mute;
    mute.opType = "track.setMute";
    mute.payload = {{"id", 2}, {"muted", true}};
    check(doc->ops().submit(mute).ok && doc->synchronise(), "mute another track under the held fader");
    const auto *mutedTrack = doc->view().current()->findTrack(2);
    check(mutedTrack && mutedTrack->muted && doc->session().clips() == heldReader,
          "muting another track keeps the playing reader while the fader is held");
    check(block() > 0 && doc->mailbox().playing(), "the first block after the other track is muted still sounds");
    check(doc->endMixerDrag(), "the held fader let go");
    check(silentAfter() == 0, "and none after it is let go");
    check(doc->mailbox().playing(), "and the transport plays on");

    // DF-E134: stall only the replacement's disk worker. The old graph must
    // keep sounding while the owner prepares the new playhead and loop pages.
    const auto replace = [&](auto edit, const char *what) {
        auto *running = doc->session().clips();
        auto &graph = doc->session().graph();
        check(running && running->prime(), "the active reader is warm before the edit");
        const auto *before = graph.adoptedTransportState();
        engine::ClipPlayback::stallNewReadersForTest = true;
        const bool edited = edit() && doc->synchronise();
        engine::ClipPlayback::stallNewReadersForTest = false;
        auto *replacement = doc->session().clips();
        check(edited && replacement && replacement != running, what);
        if (!replacement || replacement == running)
            return;
        const auto peak = block();
        check(peak > 0 && graph.adoptedTransportState() == before && doc->mailbox().playing(),
              "an unready replacement leaves the playing block on the old reader");
        // The document tick can already have superseded that reader.
        if (auto *current = doc->session().clips())
            current->stallForTest(false);
        bool continuous = true;
        for (int i = 0; i < 200 && graph.adoptedTransportState() != graph.currentTransportState(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continuous = block() > 0 && continuous;
        }
        check(continuous && graph.adoptedTransportState() != before &&
                  graph.adoptedTransportState() == graph.currentTransportState() && block() > 0,
              "the prepared edit reaches playback without a gap");
    };
    const auto toneId = doc->view().current()->findTrack(4)->clips.front()->id;
    replace([&] {
        ui::AudioImport another;
        if (!doc->prepareImport(wav.string(), 1'700'000'000'000'001, another))
            return false;
        auto later = ui::dropAudio(*doc->view().current(), 4, 32 * textproj::kPPQ, "later", another);
        return later.refusal.empty() && doc->ops().submit(std::move(later.ops)).ok;
    }, "place another clip 32 beats later");
    replace([&] { return doc->ops().undo().ok; }, "undo the later clip");
    replace([&] { return doc->ops().redo().ok; }, "redo the later clip");
    OpRequest loop;
    loop.opType = "transport.setLoop";
    loop.payload = {{"on", true}, {"start", 0}, {"end", 8 * textproj::kPPQ}};
    check(doc->ops().submit(loop).ok && doc->synchronise() && block() > 0 &&
              doc->session().transport().looping(), "loop playback before the next replacement");
    OpRequest gain;
    gain.opType = "clip.setGain";
    gain.payload = {{"id", toneId}, {"gain", -18.}};
    auto &host = doc->session().graph();
    const auto unchanged = block();
    engine::ClipPlayback::stallNewReadersForTest = true;
    const bool pending = doc->ops().submit(gain).ok && doc->synchronise();
    engine::ClipPlayback::stallNewReadersForTest = false;
    check(pending && block() > 0 && host.adoptedTransportState() != host.currentTransportState(),
          "a gain change waits on the original sound");
    const auto stale = host.currentGeneration();
    check(doc->ops().undo().ok && doc->synchronise() && host.currentGeneration() > stale,
          "Undo supersedes the stalled edit before it sounds");
    bool stillOriginal = true;
    int undoBlocks = 0;
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        stillOriginal = std::abs(block() - unchanged) < .0001f && stillOriginal;
        ++undoBlocks;
    } while (host.adoptedTransportState() != host.currentTransportState() && undoBlocks < 200);
    check(stillOriginal && host.adoptedTransportState() == host.currentTransportState() &&
              std::abs(block() - unchanged) < .0001f, "the superseded gain never reaches the speakers");
    check(doc->beginMixerDrag(fader, -9, "Change Track Volume"), "hold a fader during a source change");
    replace([&] { return doc->ops().submit(gain).ok; }, "commit clip gain under the held fader");
    check(block() < unchanged * .3f, "the new gain is audible after the handover");
    check(doc->endMixerDrag() && block() > 0, "release after the source change");
    replace([&] {
        clip_edit::WarpOptions warp;
        warp.analysis.sourceBpm = 120.;
        auto prepared = clip_edit::prepareSetWarp(doc->store(), toneId, warp, 48000);
        return prepared.ok && doc->ops().commitPrepared(std::move(prepared),
            [](Store& store, clip_edit::PreparedEdit& edit, Actor actor) {
                return clip_edit::commitPrepared(store, edit, actor);
            }).ok;
    }, "enable Beats Warp on the sounding clip at 120 BPM");
    doc->release();
}
// walk-B B12: Space commits `transport.play` and then posts Play, and that commit builds a new
// generation while the transport is stopped. In the window it could be published just after the
// driver started, cold, and the second 480-frame block of playback was silent (14 of 22 Plays).
// A generation built while stopped now holds the pages at the playhead, where Play starts: right
// after such a commit, Play's first block sounds, and every block after it.
void playRightAfterAStoppedCommit(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "stopped.adi", true, {}, error);
    check(doc != nullptr, "a project to play right after a commit");
    if (!doc)
        return;
    const auto wav = dir / "tone.wav";
    {
        std::vector<float> samples(48000 * 8);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = static_cast<float>(.2 * std::sin(2 * 3.141592653589793 * 750 * static_cast<double>(i) / 48000));
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    ui::AudioImport import;
    check(doc->prepareImport(wav.string(), 1'700'000'000'000'000, import), "the clip's file imports");
    auto dropped = ui::dropAudio(*doc->view().current(), 4, 0, "tone", import);
    check(dropped.refusal.empty() && doc->ops().submit(std::move(dropped.ops)).ok && doc->synchronise(),
          "an 8 s clip on 3 Audio from 1.1.1");
    constexpr int frames = 480;
    doc->prepare(48000, frames);
    std::array<float, frames> l{}, r{};
    float *channels[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = channels;
    io.numOut = 2;
    io.frames = frames;
    std::int64_t stream = 0;
    const auto block = [&] {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += frames;
        doc->tick(stream);
        float peak = 0;
        for (const float v : l)
            peak = std::max(peak, std::abs(v));
        return peak;
    };
    for (int b = 0; b < 8; ++b) // the device runs, stopped at 1.1.1
        (void)block();
    for (int pass = 0; pass < 3; ++pass) {
        // Space: the transport.play commit, then Play, back to back.
        OpRequest play;
        play.opType = "transport.play";
        play.payload = Payload::object();
        check(doc->ops().submit(play).ok && doc->synchronise(), "Space's transport.play commit, stopped");
        doc->mailbox().post(ui::TransportMailbox::Command::Play);
        const float first = block();
        int silent = 0;
        for (int b = 0; b < 20; ++b)
            silent += block() == 0;
        std::printf("Play right after a stopped commit %d: first block peak %.3f, silent blocks after it %d\n", pass + 1,
                    static_cast<double>(first), silent);
        check(first > .05f && silent == 0, "Play right after a commit made while stopped sounds from its first block");
        OpRequest stop;
        stop.opType = "transport.stop";
        stop.payload = Payload::object();
        check(doc->ops().submit(stop).ok && doc->synchronise(), "Stop's transport.stop commit");
        doc->mailbox().post(ui::TransportMailbox::Command::Stop);
        doc->mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        for (int b = 0; b < 4; ++b)
            (void)block();
    }
    doc->release();
}
void waveformDetail(const std::filesystem::path &dir) {
    constexpr std::uint32_t frames = 131072;
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "waveform-detail.adi", true, {}, error);
    check(doc != nullptr, "a project for waveform detail");
    if (!doc)
        return;
    const auto wav = dir / "transients.wav";
    {
        std::vector<float> samples(2 * frames);
        samples[2 * 13] = .75f;
        samples.back() = -.5f;
        audio::WavWriter writer(wav, 48000, 2, audio::WavFormat::Float32);
        writer.write(samples.data(), frames);
        writer.close();
    }
    ui::AudioImport import;
    const bool imported = doc->prepareImport(wav.string(), 1'700'000'000'000'000, import);
    check(imported, "import the sparse stereo wave");
    if (!imported)
        return;
    auto drop = ui::dropAudio(*doc->view().current(), 4, 0, "transients", import);
    const bool placed = drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok;
    check(placed, "place the waveform for both editors");
    if (!placed)
        return;
    const auto snapshot = doc->view().current();
    const auto &clip = *snapshot->findTrack(4)->clips[0];
    if (!clip.audio || !clip.audio->mediaInfo) {
        check(false, "the placed source has its media identity");
        return;
    }
    // An older pool cache puts the first transient and its quiet neighbours in one bin.
    media::MediaPeaks coarse{clip.audio->mediaInfo->contentHash, 48000, 2, frames, 32,
                            std::vector<media::PeakBin>(2 * (frames / 32))};
    coarse.bins.front().maximum = .75f;
    coarse.bins.back().minimum = -.5f;
    const auto encoded = media::encodePeaks(coarse);
    SQLite::Statement cache(doc->store().db(), "UPDATE media_files SET peaks=? WHERE id=?");
    cache.bind(1, encoded.data(), static_cast<int>(encoded.size()));
    cache.bind(2, clip.audio->mediaId);
    cache.exec();

    auto &waves = doc->waveforms();
    check(!waves.peaks(*clip.audio), "the peak work starts off the window thread");
    for (int i = 0; i < 2000 && !waves.idle(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto peaks = waves.peaks(*clip.audio);
    check(peaks != nullptr, "the waveform detail lands from the worker");
    if (!peaks)
        return;
    check(ui::peakSpan(*peaks, 0., 4., 0) == media::PeakBin{}, "deep zoom isolates quiet samples beside the transient");
    check(ui::peakSpan(*peaks, 12., 16., 0) == media::PeakBin{0, .75f}, "deep zoom retains the transient itself");
    check(ui::peakSpan(*peaks, 0., frames, 0) == media::PeakBin{0, .75f} &&
              ui::peakSpan(*peaks, 0., frames, 1) == media::PeakBin{-.5f, 0},
          "zoomed out, both channels retain the full sample, including its last bin");
    check(ui::peakSpan(*peaks, 16., frames - 2., 0) == media::PeakBin{} &&
              ui::peakSpan(*peaks, 16., frames - 2., 1) == media::PeakBin{},
          "wide unaligned columns combine finer edges with whole coarse bins");
    ui::WaveformPeaks overview(peaks->finest());
    check(overview.detailValues() > 0 && overview.limitDetail(0) == 0 &&
              overview.finest().bins.size() <= ui::kWaveformOverviewBins * overview.finest().channels &&
              ui::peakSpan(overview, 0., frames, 1) == media::PeakBin{-.5f, 0},
          "an exhausted detail budget keeps bounded overview bins and their extrema");
}
// SC-409 to SC-411. Count scans as well as elapsed time so the failure is
// reproducible on slow and fast builders. Indexed reads for the edited clip
// and rebuilding the containing track are allowed by the scan budget.
void largeSongResponse(const std::filesystem::path &dir) {
    constexpr int firstTrack = 11, trackCount = 40, firstClip = 100, clipCount = 2000;
    constexpr std::int64_t clipLength = 3072;
    std::string error;
    const auto file = dir / "large-song.adi";
    auto doc = ui::ProjectDocument::open(file, true, {}, error);
    check(doc != nullptr, "large song: create a project");
    if (!doc)
        return;
    {
        std::vector<OpRequest> tracks;
        for (int track = firstTrack; track < firstTrack + trackCount; ++track) {
            OpRequest request;
            request.opType = "track.create";
            request.payload = {{"id", track}, {"kind", "midi"}, {"name", "Song track"}};
            tracks.push_back(std::move(request));
        }
        if (!doc->ops().submit(std::move(tracks)).ok) {
            check(false, "large song: create 40 tracks");
            return;
        }
        std::array<NoteRecord, 25> notes{};
        for (std::size_t i = 0; i < notes.size(); ++i) {
            notes[i].start_ticks = static_cast<std::int64_t>(i) * 96;
            notes[i].dur_ticks = 72;
            notes[i].note_id = i + 1;
            notes[i].key = 60;
            notes[i].vel_on = 100;
            notes[i].probability = 10000;
        }
        const auto bytes = writeStream<NoteRecord>(FourCC::Notes, notes, 1, StreamFlags::SortedByTime);
        auto &db = doc->store().db();
        SQLite::Transaction seed(db);
        SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(?,?,'midi',?,?)");
        for (int i = 0; i < clipCount; ++i) {
            const int id = firstClip + i;
            clip.bind(1, id);
            clip.bind(2, firstTrack + i % trackCount);
            clip.bind(3, (i / trackCount) * clipLength);
            // Leave room for the three one-tick moves below without covering the next clip.
            clip.bind(4, id == firstClip ? clipLength - 3 : clipLength);
            clip.exec();
            clip.reset();
            if (!doc->store().putEventStream(id, "notes", bytes)) {
                check(false, "large song: write the MIDI stream");
                return;
            }
        }
        seed.commit();
    }
    doc.reset();
    doc = ui::ProjectDocument::open(file, false, {}, error);
    check(doc && doc->session().model().clips.size() == clipCount &&
              doc->session().model().notes.size() == clipCount * 25,
          "large song: load 2,000 clips with 50,000 notes");
    if (!doc)
        return;
    struct Scans {
        int statements = 0;
        int steps = 0;
    };
    auto *db = doc->store().db().getHandle();
    const auto measure = [&](const char *action, auto &&perform, std::size_t repetitions = 3, bool checkScans = true) {
        Scans scans;
        std::vector<double> durations(repetitions);
        const auto trace = [](unsigned, void *data, void *statement, void *) -> int {
            auto *stmt = static_cast<sqlite3_stmt *>(statement);
            const auto *text = sqlite3_sql(stmt);
            if (!text)
                return 0;
            const std::string_view sql(text);
            if (sql.find("event_streams") == sql.npos && sql.find("FROM clips") == sql.npos &&
                sql.find("FROM \"clips\"") == sql.npos)
                return 0;
            const int steps = sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_FULLSCAN_STEP, 1);
            auto &count = *static_cast<Scans *>(data);
            count.statements += steps > 0;
            count.steps += steps;
            return 0;
        };
        bool ok = true;
        for (std::size_t i = 0; i < durations.size(); ++i) {
            sqlite3_trace_v2(db, SQLITE_TRACE_PROFILE, trace, &scans);
            const auto start = std::chrono::steady_clock::now();
            const bool performed = perform(static_cast<int>(i));
            durations[i] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            sqlite3_trace_v2(db, 0, nullptr, nullptr);
            ok = ok && performed;
        }
        std::sort(durations.begin(), durations.end());
        std::printf("Large song %s: %.2f ms median, %d scan statements, %d scan steps across %zu calls\n",
                    action, durations[durations.size() / 2], scans.statements, scans.steps, durations.size());
        check(ok, action);
        if (checkScans)
            check(scans.steps < clipCount / 2, "large song: action does not scan unrelated clips or MIDI streams");
    };
    const auto submit = [&](std::string operation, Payload payload) {
        OpRequest request;
        request.opType = std::move(operation);
        request.payload = std::move(payload);
        return doc->ops().submit(std::move(request)).ok;
    };
    const auto graphBeforeRename = doc->session().graph().stats().published;
    const auto untouchedMidi = doc->session().midiClips()->sourcesFor(firstTrack + 1).front();
    measure("rename", [&](int i) {
        return submit("track.rename", {{"id", firstTrack}, {"name", "Renamed " + std::to_string(i)}}) &&
               doc->synchronise();
    });
    check(doc->view().current()->findTrack(firstTrack)->name == "Renamed 2", "large song: rename reaches the view");
    check(doc->session().graph().stats().published == graphBeforeRename, "large song: rename leaves the playing graph in place");
    measure("move clip", [&](int i) {
        return submit("clip.move", {{"id", firstClip}, {"to", i + 1}, {"track", firstTrack}}) && doc->synchronise();
    });
    check(doc->view().current()->findTrack(firstTrack)->clips.front()->posTicks == 3,
          "large song: edited clip reaches the view");
    measure("insert note", [&](int i) {
        return submit("note.insert", {{"clip", firstClip}, {"note", 30 + i}, {"start", 48 + i}, {"dur", 24},
                                       {"key", 62}}) && doc->synchronise();
    });
    check(doc->session().model().notes.size() == clipCount * 25 + 3, "large song: inserted notes reach the engine");
    check(doc->session().midiClips()->sourcesFor(firstTrack + 1).front() == untouchedMidi,
          "large song: MIDI edits retain the source on an untouched track");
    constexpr std::int64_t lastClipIndex = clipCount / trackCount - 1;
    constexpr auto lastClip = firstClip + lastClipIndex * trackCount;
    constexpr auto lastPosition = lastClipIndex * clipLength;
    const std::array<std::int64_t, 1> movedTracks{firstTrack};
    const auto scope = edit_plan::materialScope(movedTracks, edit_plan::PlacementClock::Ticks,
                                               {lastPosition, lastPosition + clipLength + 7});
    const std::array<edit_plan::Move, 1> positions{{{lastClip, {firstTrack, std::nullopt}, {0, lastPosition + 7}}}};
    auto prepared = edit_plan::prepareMove(doc->store(), scope, positions, {});
    check(prepared.ok && prepared.requests.size() == 1, "large song: prepare the Arrangement's clip move");
    measure("commit prepared clip move", [&](int) {
        return doc->ops().commitPrepared(std::move(prepared), [](Store& store, clip_edit::PreparedEdit& edit, Actor actor) {
                   return clip_edit::commitPrepared(store, edit, actor);
               }).ok && doc->synchronise();
    }, 1);
    check(doc->view().current()->findTrack(firstTrack)->clips.back()->posTicks == lastPosition + 7,
          "large song: the prepared clip move reaches the view");
    const auto undoCount = [&] { return doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt(); };
    const auto beforeDrag = undoCount();
    const gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, firstTrack, {}, {-70, 6, -150}};
    measure("mixer begin", [&](int) { return doc->beginMixerDrag(fader, -6, "Change Track Volume"); }, 1, false);
    measure("mixer move and tick", [&](int i) {
        const bool ok = doc->mixerDrag(-7 - i);
        doc->tick(i);
        return ok;
    });
    check(undoCount() == beforeDrag && doc->view().current()->findTrack(firstTrack)->volumeDb == -9,
          "large song: preview follows the fader and leaves SQLite history alone");
    measure("mixer release", [&](int) { return doc->endMixerDrag(); }, 1, false);
    check(undoCount() == beforeDrag + 1, "large song: fader release lands one op");
    const auto afterDrag = undoCount();
    measure("play/stop before mailbox", [&](int i) {
        const bool play = i % 2 == 0;
        return submit(play ? "transport.play" : "transport.stop", Payload::object()) &&
               doc->mailbox().post(play ? ui::TransportMailbox::Command::Play : ui::TransportMailbox::Command::Stop);
    });
    check(doc->mailbox().desiredPlaying() && undoCount() == afterDrag + 3, "large song: transport reaches mailbox and journal");
}
void manualArmHistory(const std::filesystem::path &file) {
    std::string error;
    auto document = ui::ProjectDocument::open(file, true, {}, error);
    check(document != nullptr, "ADR-0269 d13: a project for manual Arm and track history");
    if (!document) return;
    const auto submit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return document->ops().submit(std::move(request)).ok && document->synchronise();
    };
    const auto state = [&](bool mute, bool solo) {
        const auto *track = document->view().current()->findTrack(4);
        return track && track->muted == mute && track->soloed == solo && track->recordArmed &&
               document->recordStates().at(4).armed &&
               document->store().db().execAndGet("SELECT record_armed FROM tracks WHERE id=4").getInt() == 0;
    };
    const auto head = [&] { return OpJournal(document->store()).headSeq(); };
    const auto initial = head();
    const bool muted = submit("track.setMute", {{"id", 4}, {"muted", true}});
    const auto muteStep = head();
    const bool soloed = submit("track.setSolo", {{"id", 4}, {"soloed", true}});
    const auto soloStep = head();
    check(muted && soloed && initial != muteStep && muteStep != soloStep &&
              submit("session.setTrackArm", {{"id", 4}, {"armed", true}}) && head() == soloStep && state(true, true),
          "ADR-0269 d13: Mute and Solo add steps; manual Arm changes only the effective recording state");

    document.reset();
    document = ui::ProjectDocument::open(file, false, {}, error);
    check(document != nullptr, "ADR-0269 d13: reopen the armed project");
    if (!document) return;
    check(state(true, true) && head() == soloStep,
          "ADR-0269 d13: reopening keeps manual Arm together with the original edit history");
    check(document->ops().undo().ok && document->synchronise() && head() == muteStep && state(true, false) &&
              document->ops().undo().ok && document->synchronise() && head() == initial && state(false, false),
          "ADR-0269 d13: Undo reverses Solo then Mute while preserving the manual Arm");
    check(document->ops().redo().ok && document->synchronise() && head() == muteStep && state(true, false) &&
              document->ops().redo().ok && document->synchronise() && head() == soloStep && state(true, true),
          "ADR-0269 d13: Redo restores Mute then Solo while preserving the manual Arm");

    constexpr std::int64_t reused = 20;
    const auto create = [&] { return submit("track.create", {{"id", reused}, {"kind", "audio"}}); };
    check(create() && submit("session.setTrackArm", {{"id", reused}, {"armed", true}}) &&
              document->recordStates().at(reused).armed && document->ops().undo().ok && document->synchronise() &&
              !document->view().current()->findTrack(reused) && create() && !document->recordStates().at(reused).armed,
          "ADR-0269 d13: an undone track's manual Arm cannot leak into a new track with the same ID");
}

void exportDocumentGate(const std::filesystem::path &dir) {
    std::string error;
    const auto project = dir / "export-gate.adi";
    auto doc = ui::ProjectDocument::open(project, true, {}, error);
    if (!doc) {
        check(false, "export gate: open the project");
        return;
    }
    const auto exportingError = [](const std::string &why) { return why.find("export") != std::string::npos; };
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 4}, {"name", "Captured"}};
    check(doc->ops().submit(rename).ok && doc->synchronise(), "export gate: establish a durable edit to protect");
    constexpr int frames = 64;
    doc->prepare(48000, frames);
    std::array<float, frames> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    const auto drive = [&] { doc->process(io); io.streamTimeSamples += io.frames; };
    check(doc->mailbox().post(ui::TransportMailbox::Command::Play), "export gate: queue Play");
    drive();
    check(doc->mailbox().playing(), "export gate: the driver's transport is rolling");
    check(doc->beginExport() && doc->exporting() && !doc->exportReady(),
          "export gate: begin excludes other operations before waiting for the driver's Stop");
    check(!doc->captureExportState(), "export gate: no state capture before the driver's Stop");
    check(!doc->beginExport(), "export gate: reject a second export");
    check(!doc->mailbox().post(ui::TransportMailbox::Command::Play), "export gate: block new Play commands");
    drive();
    check(doc->exportReady() && !doc->mailbox().playing() && doc->captureExportState(),
          "export gate: the driver stops before best-effort capture and pinning");
    const auto head = History(doc->store()).head();
    auto attempted = rename;
    attempted.payload["name"] = "During Export";
    const auto edited = doc->ops().submit(attempted);
    check(!edited && exportingError(edited.error), "export gate: reject a new project edit");
    const auto direct = OpJournal(doc->store()).commit(attempted);
    check(!direct.ok && exportingError(direct.error), "export gate: refuse a direct journal write too");
    const auto undone = doc->ops().undo();
    check(!undone.ok && exportingError(undone.error), "export gate: reject Undo");
    bool preparedRan = false;
    const auto prepared = doc->ops().commitPrepared([&](Store &, Actor) {
        preparedRan = true;
        return CommitResult{};
    });
    check(!prepared && !preparedRan && exportingError(prepared.error), "export gate: refuse prepared edits before their side effects");
    const auto save = dir / "refused-save-as.adi";
    check(!doc->startSave(save, ui::ProjectDocument::SaveKind::as) && exportingError(doc->error()),
          "export gate: refuse staged Save As");
    check(!doc->saveAs(dir / "refused-sync-save-as.adi") && exportingError(doc->error()),
          "export gate: refuse synchronous Save As");
    check(!doc->startRecording(0, 1, false) && exportingError(doc->error()), "export gate: refuse Record");
    check(!doc->freezeTrack(4) && exportingError(doc->error()), "export gate: refuse Freeze");
    check(!doc->bounceTrackToNewTrack(4) && exportingError(doc->error()), "export gate: refuse Bounce");
    check(!doc->bounceTrackInPlace(4) && exportingError(doc->error()), "export gate: refuse Bounce in Place");
    check(History(doc->store()).head() == head && doc->store().path() == project && !std::filesystem::exists(save),
          "export gate: the guarded edit set and active project stay fixed");
    doc->endExport();
    doc->endExport();
    check(!doc->exporting() && !doc->exportReady(), "export gate: release is safe after completion or cancellation");
    attempted.payload["name"] = "After Export";
    check(doc->ops().submit(attempted).ok && doc->synchronise(), "export gate: editing resumes after release");
    doc->release();
    doc.reset();
    doc = ui::ProjectDocument::open(project, false, {}, error);
    const auto snapshot = doc ? doc->view().current() : nullptr;
    const auto *track = snapshot ? snapshot->findTrack(4) : nullptr;
    check(track && track->name == "After Export", "export gate: reopening retains the edit made after release");
    if (!doc)
        return;
    check(doc->beginExport() && doc->exportReady() && doc->captureExportState(),
          "export gate: a detached device needs no callback acknowledgement");
    doc->endExport();

    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    doc->prepare(48000, frames);
    if (doc->ops().submit(arm).ok && doc->synchronise() && doc->startRecording(0, 1, false)) {
        const bool admitted = doc->beginExport();
        check(!admitted && doc->recording() && !doc->exporting(), "export gate: keep an existing recording running");
        if (admitted)
            doc->endExport();
        doc->stopRecording();
        doc->release();
        check(doc->settleRecording(), "export gate: settle the recording fixture");
        check(doc->beginExport() && doc->exportReady() && doc->captureExportState(),
              "export gate: a released device can export from stored plug-in state");
        doc->endExport();
    } else {
        check(false, "export gate: start a recording before export admission");
        doc->release();
    }
    doc.reset();
    doc = ui::ProjectDocument::open(project, false, {}, error);
    if (!doc) {
        check(false, ("export gate: reopen for the Save fixture. " + error).c_str());
        return;
    }
    using SavePhase = ui::ProjectDocument::SaveProgress::Phase;
    const bool saveStarted = doc->startSave(dir / "pending-save.adi", ui::ProjectDocument::SaveKind::copy);
    const auto progress = doc->saveProgress();
    const bool saveActive = saveStarted && progress && progress->phase != SavePhase::failed &&
                            progress->phase != SavePhase::cancelled && progress->phase != SavePhase::succeeded;
    check(saveActive, ("export gate: prepare an active Save job. " + doc->error()).c_str());
    if (!saveActive)
        return;
    const bool admitted = doc->beginExport();
    check(!admitted && !doc->exporting() && doc->error().find("project save") != std::string::npos,
          "export gate: refuse an existing Save job by name");
    if (admitted)
        doc->endExport();
    doc->cancelSave();
}

// The export the Export page starts once playback stops (ui_main.cpp startRender): the document's
// export lease, its pinned copy of the song, one job for Main or one track, the real Queue.
render::Result exportThroughPage(ui::ProjectDocument &doc, const std::filesystem::path &dir, const std::string &name,
                                 render::Source source = {}) {
    render::Result refused;
    refused.state = render::JobState::Failed;
    if (!doc.beginExport()) {
        refused.error = doc.error();
        return refused;
    }
    if (!doc.exportReady() || !doc.captureExportState()) {
        refused.error = doc.error();
        doc.endExport();
        return refused;
    }
    render::Job job;
    job.project = doc.store().path();
    job.directory = dir;
    job.nameTemplate = name;
    job.source = source;
    job.session.channels = 2;
    job.session.sampleRate = 48000;
    job.session.maxFrames = 64;
    job.endSample = 48000;
    job.encoding.format = audio::WavFormat::Float32;
    const auto lease = doc.exportLease();
    render::Control control;
    control.stop = lease->stopToken();
    control.heavyJob = lease;
    control.pinnedProject = render::PinnedProject::capture(doc.store());
    render::Queue queue;
    queue.add(job);
    queue.run(device::withBuiltinDevices(), control);
    const auto entries = queue.snapshot();
    doc.endExport();
    return entries.size() == 1 ? entries.front().result : refused;
}

bool audibleWav(const std::filesystem::path &file) {
    if (!std::filesystem::exists(file))
        return false;
    audio::WavReader wav(file);
    std::vector<float> samples(static_cast<std::size_t>(wav.channels()) * 48000);
    const auto read = wav.read(samples.data(), 48000);
    return read > 0 && std::ranges::any_of(samples, [](float value) { return std::abs(value) > .02f; });
}

// SC-09: a plug-in whose audio output depends directly on an opaque state byte that changes
// silently (stateEpoch() stays 0, no host callback). Proves that Export (captureExportState ->
// render::Queue) and Freeze (freezeTrack -> requirePluginState -> captureFreezeAudio) both render
// the unannounced patch into their WAV files, while an uncaptured Queue render still hears the old one.
class AutomatableGainKnobs final : public device::DeviceInstance {
  public:
    // The chunk contains a private editor setting beside the exposed gain.
    std::uint8_t patch = 0;
    std::vector<std::string> stateRoles() const override { return {"chunk"}; }
    std::vector<std::uint8_t> saveState(const std::string &role) const override {
        if (role != "chunk") return {};
        const double value = gain_.load(std::memory_order_acquire);
        std::vector<std::uint8_t> bytes(sizeof(value) + 1);
        std::memcpy(bytes.data(), &value, sizeof(value));
        bytes.back() = patch;
        return bytes;
    }
    bool loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) override {
        if (role != "chunk" || bytes.size() != sizeof(double) + 1) return false;
        patch = bytes.back();
        double value = 0;
        std::memcpy(&value, bytes.data(), sizeof(value));
        return setParam(param_.id, device::ParamValue::fromNormalized(value));
    }
    AutomatableGainKnobs() {
        identity_ = {"clap", "test.render-gain", "Auto Gain", "ADI", "1.0"};
        param_.id = "00000001";
        param_.name = "Gain";
        param_.defaultValue = device::ParamValue::fromNormalized(1.0);
        param_.automatable = true;
    }
    const device::DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    std::int32_t paramCount() const noexcept override { return 1; }
    const device::ParamDescriptor *paramAt(std::int32_t index) const noexcept override {
        return index == 0 ? &param_ : nullptr;
    }
    device::ParamValue getParam(const std::string &id) const noexcept override {
        return id == param_.id ? device::ParamValue::fromNormalized(gain_.load(std::memory_order_acquire))
                               : device::ParamValue{};
    }
    bool setParam(const std::string &id, const device::ParamValue &value) override {
        if (id != param_.id || !std::isfinite(value.normalized) ||
            value.normalized < 0.0 || value.normalized > 1.0)
            return false;
        gain_.store(value.normalized, std::memory_order_release);
        return true;
    }
    void process(const engine::NodeIo &io) noexcept override {
        if (!io.out || io.frames <= 0)
            return;
        for (std::int32_t e = 0; e < io.events.count; ++e) {
            const auto &event = io.events.first[e];
            if (event.type == engine::EventType::ParamValue && event.paramId == 1 &&
                std::isfinite(event.value) && event.value >= 0.0 && event.value <= 1.0)
                gain_.store(event.value, std::memory_order_release);
        }
        const float g = static_cast<float>(gain_.load(std::memory_order_acquire));
        for (std::int32_t c = 0; c < io.channels; ++c) {
            float *out = io.out[c] + io.blockOffset;
            const float *in = (io.in && io.in[c]) ? io.in[c] + io.blockOffset : nullptr;
            for (std::int32_t k = 0; k < io.frames; ++k)
                out[k] = (in ? in[k] : 0.0f) * g;
        }
    }

  private:
    device::DeviceIdentity identity_;
    device::ParamDescriptor param_;
    std::atomic<double> gain_{1.0};
};

void overriddenAutomationInOfflineRenders(const std::filesystem::path &dir) {
    const auto loader = [](const engine::DeviceRequest &request, std::string &)
        -> std::unique_ptr<device::DeviceInstance> {
        return request.ref && request.ref->uid == "test.render-gain"
                   ? std::make_unique<AutomatableGainKnobs>()
                   : nullptr;
    };
    const auto project = dir / "overridden-renders.adi";
    std::string error;
    constexpr std::int64_t track = 4;
    std::int64_t deviceId = 0;
    {
        auto seed = ui::ProjectDocument::open(project, true, loader, error);
        check(seed != nullptr, "overridden renders: create seed project");
        if (!seed)
            return;
        const auto sourceWav = dir / "overridden-half.wav";
        {
            std::vector<float> dc(24000, 0.5f);
            audio::WavWriter writer(sourceWav, 48000, 1, audio::WavFormat::Float32);
            writer.write(dc.data(), static_cast<std::uint32_t>(dc.size()));
            writer.close();
        }
        ui::AudioImport import;
        const bool prepared = seed->prepareImport(media::pathUtf8(sourceWav), 1'700'000'000'000'000, import);
        auto drop = ui::dropAudio(*seed->view().current(), track, 0, "Steady", import);
        check(prepared && drop.refusal.empty() && seed->ops().submit(std::move(drop.ops)).ok &&
                  seed->synchronise(),
              "overridden renders: place steady clip on 3 Audio");
        rows::PluginRef ref;
        ref.format = "clap";
        ref.uid = "test.render-gain";
        ref.name = "Auto Gain";
        ref.subtype = "effect";
        check(seed->insertPlugin(ref, track), "overridden renders: insert Auto Gain");
        const auto panel = seed->parameterFeed().current();
        const auto found = std::find_if(panel->begin(), panel->end(), [&](const auto &d) {
            return d.track == track && d.name == ref.name;
        });
        check(found != panel->end(), "overridden renders: locate inserted Auto Gain");
        if (found == panel->end()) {
            seed->release();
            return;
        }
        deviceId = found->id;
        automation::LaneSpec volLane;
        volLane.id = 1;
        volLane.ownerKind = "track";
        volLane.ownerId = track;
        volLane.paramRef = "volume";
        volLane.paramName = "Volume";
        volLane.timeBase = 1;
        volLane.valueDomain = "real";
        volLane.defaultValue = -12.0;
        automation::LaneSpec devLane;
        devLane.id = 2;
        devLane.ownerKind = "device";
        devLane.ownerId = deviceId;
        devLane.paramRef = "1";
        devLane.paramName = "Gain";
        devLane.timeBase = 1;
        devLane.valueDomain = "normalized";
        devLane.defaultValue = 0.25;
        const std::array<OpRequest, 2> lanes{
            automation::createLane(volLane), automation::createLane(devLane)};
        check(seed->ops().submit(std::vector<OpRequest>(lanes.begin(), lanes.end())).ok &&
                  seed->synchronise(),
              "overridden renders: create volume and device automation lanes");
        const auto writeLane = [&](std::int64_t laneId, std::span<const AutomationPoint> points) {
            const auto blob = writeStream<AutomationPoint>(
                FourCC::Automation, points, 1, StreamFlags::SortedByTime | StreamFlags::TimeIsNanos);
            return seed->store().putAutomationData(laneId, std::nullopt, blob);
        };
        // Playback stops in the first block. Measure further on, after the gain changes.
        const std::array<AutomationPoint, 1> volume{{{0, -12.0, 0, 1, 0, 0, 1}}};
        const std::array<AutomationPoint, 3> gain{{{0, 0.25, 0, 1, 0, 0, 1},
                                                    {5000000, 0.25, 0, 1, 0, 0, 2},
                                                    {10000000, 0.5, 0, 1, 0, 0, 3}}};
        check(writeLane(1, volume) && writeLane(2, gain), "overridden renders: store automation curves");
        seed->release();
    }

    auto doc = ui::ProjectDocument::open(project, false, loader, error);
    check(doc != nullptr, "overridden renders: reopen seeded project");
    if (!doc)
        return;
    doc->prepare(48000.0, 64);
    doc->configureFreezeTail(0.015625);
    check(!doc->session().overriddenLanes().contains(1) &&
              !doc->session().overriddenLanes().contains(2),
          "overridden renders: both automation lanes start active");

    // Override track Volume manually to -3 dB (~0.70795) and device Gain to 0.8.
    OpRequest setVol;
    setVol.opType = "mixer.setVolume";
    setVol.payload = {{"id", track}, {"db", -3.0}};
    check(doc->ops().submit(setVol).ok && doc->synchronise() &&
              doc->session().overriddenLanes().contains(1),
          "overridden renders: manual fader edit overrides Volume lane");
    check(doc->parameterGesture(deviceId, "00000001", engine::ParamEventKind::Begin, 1.0) &&
              doc->parameterGesture(deviceId, "00000001", engine::ParamEventKind::Value, 0.8) &&
              doc->parameterGesture(deviceId, "00000001", engine::ParamEventKind::End, 0.8) &&
              doc->session().overriddenLanes().contains(2),
          "overridden renders: manual parameter edit overrides device Gain lane");
    doc->tick(1);

    const auto measureWav = [](const std::filesystem::path &file) {
        if (!std::filesystem::is_regular_file(file))
            return -1.0f;
        audio::WavReader wav(file);
        const auto ch = static_cast<std::size_t>(std::max<std::uint16_t>(1, wav.channels()));
        std::vector<float> buf(ch * 4096);
        const auto read = wav.read(buf.data(), 4096);
        if (read < 2048)
            return -1.0f;
        float steady = 0.0f;
        for (std::size_t frame = 1024; frame < 2048; ++frame)
            steady = std::max(steady, std::abs(buf[frame * ch]));
        return steady;
    };
    const auto runExport = [&](const std::string &name) {
        render::Job job;
        job.project = doc->store().path();
        job.directory = dir;
        job.nameTemplate = name;
        job.session.channels = 2;
        job.session.sampleRate = 48000;
        job.session.maxFrames = 64;
        doc->session().copyRenderSettingsTo(job.session);
        job.endSample = 16000;
        job.encoding.format = audio::WavFormat::Float32;
        return render::renderWav(job, loader);
    };
    const float gainMinus3 = static_cast<float>(std::pow(10.0, -3.0 / 20.0));
    const float gainMinus12 = static_cast<float>(std::pow(10.0, -12.0 / 20.0));

    // Export uses the live mix. One re-enabled lane must not reset the other.
    const auto exportedOverridden = runExport("export-overridden");
    const float ampBoth = measureWav(exportedOverridden.output);
    check(exportedOverridden.state == render::JobState::Completed &&
              std::abs(ampBoth - 0.5f * 0.8f * gainMinus3) < 0.01f,
          "overridden renders: Export honors overridden volume and device automation");

    // Re-enabling Volume restores -12 dB in Export while keeping device Gain overridden at 0.8.
    check(doc->reenableAutomation(1) && !doc->session().overriddenLanes().contains(1) &&
              doc->session().overriddenLanes().contains(2),
          "overridden renders: Re-Enable Volume leaves device lane overridden");
    const auto exportedPartial = runExport("export-partial");
    const float ampPartial = measureWav(exportedPartial.output);
    check(exportedPartial.state == render::JobState::Completed &&
              std::abs(ampPartial - 0.5f * 0.8f * gainMinus12) < 0.01f,
          "overridden renders: Export follows re-enabled Volume while keeping device override");

    std::int64_t now = 1;
    const auto waitTrackRender = [&]() {
        const auto outcome = test::waitWhileAdvancing(
            [&] { return doc->trackRenderRunning(); }, [&] { doc->tick(++now); },
            std::chrono::seconds(30), std::chrono::seconds(300));
        return outcome.finished;
    };

    // Both operations bake the insert before the fader.
    const auto checkTrackRender = [&](bool freeze, float expected, bool overridden) {
        const bool started = freeze ? doc->freezeTrack(track) : doc->bounceTrackToNewTrack(track);
        const bool finished = started && waitTrackRender();
        const auto status = doc->takeTrackRenderStatus();
        auto &db = doc->store().db();
        SQLite::Statement query(db, freeze ? "SELECT freeze_media_id FROM tracks WHERE id=? AND frozen=1" :
            "SELECT a.media_id FROM clips c JOIN audio_clips a ON a.clip_id=c.id WHERE c.track_id!=? ORDER BY c.id DESC LIMIT 1");
        query.bind(1, track);
        float level = -1.0f;
        if (finished && status && query.executeStep()) {
            const auto row = media::mediaRow(db, query.getColumn(0).getInt64());
            level = measureWav(media::resolveMedia(media::projectFolder(doc->store()), row, error));
        }
        check(std::abs(level - expected) < 0.01f, freeze ? "Freeze follows device automation status"
                                                       : "Bounce follows device automation status");
        query.reset();
        if (freeze) {
            check(doc->unfreezeTrack(track), "unfreeze after checking override");
        } else {
            check(doc->ops().undo().ok && doc->synchronise() &&
                      doc->session().overriddenLanes().contains(2) == overridden,
                  "undo Bounce preserves device automation status");
        }
    };
    checkTrackRender(false, 0.4f, true);
    checkTrackRender(true, 0.4f, true);

    check(doc->requirePluginState(), "overridden renders: capture the authored state");
    const auto savedHash = [&] {
        return doc->store().db().execAndGet("SELECT state_hash FROM plugin_state WHERE stream_role='chunk' "
                                           "AND device_id=" + std::to_string(deviceId)).getString();
    };
    const auto authored = savedHash();
    // Active (re-enabled) device automation moved during playback must not be
    // turned into a manual override when Export/Freeze snapshots plug-in state.
    if (doc->session().overriddenLanes().contains(2))
        check(doc->reenableAutomation(2), "overridden renders: re-enable device Gain lane");
    check(!doc->session().overriddenLanes().contains(2), "overridden renders: device lane is active");
    std::array<float, 64> outL{}, outR{};
    float *outputs[]{outL.data(), outR.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    check(doc->mailbox().post(ui::TransportMailbox::Command::Play), "overridden renders: start");
    doc->process(io);
    check(doc->mailbox().post(ui::TransportMailbox::Command::Stop), "overridden renders: stop");
    doc->process(io);
    doc->tick(++now);
    const auto *liveDevice = doc->session().instanceFor(deviceId);
    check(liveDevice && std::abs(liveDevice->getParam("00000001").normalized - 0.25) < 1e-6,
          "overridden renders: playback moves active device parameter to the automated value");
    const auto headBeforeCapture = OpJournal(doc->store()).headSeq();
    check(doc->beginExport() && doc->exportReady() && doc->captureExportState(),
          "overridden renders: capture Export after automated playback");
    doc->endExport();
    check(savedHash() == authored, "overridden renders: automation must not replace the authored chunk");
    check(doc->requirePluginState() && !doc->session().overriddenLanes().contains(2) &&
              OpJournal(doc->store()).headSeq() == headBeforeCapture,
          "overridden renders: state capture before render keeps active device automation non-overridden");
    const auto exportedActive = runExport("export-active-after-play");
    const float ampActive = measureWav(exportedActive.output);
    check(exportedActive.state == render::JobState::Completed &&
              std::abs(ampActive - 0.5f * 0.5f * gainMinus12) < 0.01f,
          "overridden renders: Export keeps playing active device automation after live playback");
    auto *knobs = dynamic_cast<AutomatableGainKnobs *>(doc->session().instanceFor(deviceId));
    check(knobs && knobs->getParam("00000001").normalized == 0.25, "capture leaves live gain alone");
    if (knobs) {
        knobs->patch = 7;
        check(doc->requirePluginState() && savedHash() != authored, "preserve a private edit during automation");
        SQLite::Statement state(doc->store().db(), "SELECT b.data FROM plugin_state p JOIN state_blobs b ON "
                                "p.state_hash=b.hash_blake3 WHERE p.device_id=? AND p.stream_role='chunk'");
        state.bind(1, deviceId);
        double savedGain = 0;
        int patch = -1;
        if (state.executeStep()) {
            const auto data = state.getColumn(0);
            if (data.getBytes() == static_cast<int>(sizeof(double) + 1)) {
                const auto *bytes = static_cast<const std::uint8_t *>(data.getBlob());
                std::memcpy(&savedGain, bytes, sizeof(savedGain));
                patch = bytes[sizeof(savedGain)];
            }
        }
        check(patch == 7 && std::abs(savedGain - 0.8) < 1e-6 && !doc->session().overriddenLanes().contains(2),
              "saved state combines the private edit with authored gain");
    }
    checkTrackRender(false, 0.25f, false);
    checkTrackRender(true, 0.25f, false);
    doc->release();
}

class PatchGainKnobs final : public SilentStateKnobs {
  public:
    void process(const engine::NodeIo &io) noexcept override {
        const float gain = 0.1f * static_cast<float>(patch);
        for (std::int32_t c = 0; c < io.channels; ++c) {
            float *out = io.out[c] + io.blockOffset;
            const float *in = (io.in && io.in[c]) ? io.in[c] + io.blockOffset : nullptr;
            for (std::int32_t k = 0; k < io.frames; ++k)
                out[k] = (in ? in[k] : 0.0f) * gain;
        }
    }
};

void unannouncedPatchReachesExportAndFreeze(const std::filesystem::path &dir) {
    const auto loader = [](const engine::DeviceRequest &request, std::string &)
        -> std::unique_ptr<device::DeviceInstance> {
        return request.ref && request.ref->uid == "test.sc09-patch-gain"
                   ? std::make_unique<PatchGainKnobs>()
                   : nullptr;
    };
    const auto project = dir / "sc09-export-freeze.adi";
    std::string error;
    auto doc = ui::ProjectDocument::open(project, true, loader, error);
    check(doc != nullptr, "SC-09 render: open project with patch-gain plug-in loader");
    if (!doc)
        return;

    // Put a 1-second steady 0.5f audio clip on Track 4 (3 Audio).
    constexpr std::int64_t track = 4;
    const auto sourceWav = dir / "dc-half.wav";
    {
        std::vector<float> dc(48000, 0.5f);
        audio::WavWriter writer(sourceWav, 48000, 1, audio::WavFormat::Float32);
        writer.write(dc.data(), static_cast<std::uint32_t>(dc.size()));
        writer.close();
    }
    ui::AudioImport import;
    const bool prepared = doc->prepareImport(sourceWav.string(), 1'700'000'000'000'000, import);
    auto drop = ui::dropAudio(*doc->view().current(), track, 0, "Steady", import);
    check(prepared && drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise(),
          "SC-09 render: place a steady audio clip on 3 Audio");

    rows::PluginRef ref;
    ref.format = "clap";
    ref.uid = "test.sc09-patch-gain";
    ref.name = "Silent Gain";
    ref.subtype = "effect";
    check(doc->insertPlugin(ref, track) && doc->capturePluginState(),
          "SC-09 render: insert silent-state plug-in and save baseline patch 1");
    const auto panel = doc->parameterFeed().current();
    const auto found = std::find_if(panel->begin(), panel->end(), [&](const auto &d) {
        return d.track == track && d.name == ref.name;
    });
    check(found != panel->end(), "SC-09 render: plug-in appears on Track 4");
    if (found == panel->end())
        return;
    const auto deviceId = found->id;
    auto *live = dynamic_cast<PatchGainKnobs *>(doc->session().instanceFor(deviceId));
    check(live != nullptr && live->patch == 1 && live->stateEpoch() == 0,
          "SC-09 render: live instance starts at patch 1 with zero stateEpoch");
    if (!live)
        return;

    doc->prepare(48000.0, 64);
    const auto measurePlayback = [&]() {
        std::array<float, 64> l{}, r{};
        float *outputs[]{l.data(), r.data()};
        engine::AudioIo io;
        io.out = outputs;
        io.numOut = 2;
        io.frames = 64;
        doc->mailbox().post(ui::TransportMailbox::Command::Locate, 0);
        doc->mailbox().post(ui::TransportMailbox::Command::Play);
        // Play is held at the playhead until the page reader has the first page, and until then there is
        // nothing to prime. Run blocks as a device would until the song rolls, however busy the machine is.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        doc->process(io);
        while (!doc->session().transport().playing() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            doc->process(io);
        }
        if (auto *clips = doc->session().clips())
            (void)clips->prime(std::chrono::seconds(10));
        float steady = 0.0f;
        for (int b = 0; b < 40; ++b) {
            doc->process(io);
            if (b >= 10)
                steady = std::max(steady, std::abs(l[32]));
        }
        doc->mailbox().post(ui::TransportMailbox::Command::Stop);
        for (int b = 0; b < 4; ++b)
            doc->process(io);
        return steady;
    };
    const auto measureWav = [](const std::filesystem::path &file) {
        if (!std::filesystem::exists(file))
            return -1.0f;
        audio::WavReader wav(file);
        const auto ch = static_cast<std::size_t>(std::max<std::uint16_t>(1, wav.channels()));
        std::vector<float> buf(ch * 8192);
        const auto read = wav.read(buf.data(), 8192);
        if (read < 2048)
            return -1.0f;
        float steady = 0.0f;
        for (std::size_t frame = 1024; frame < 2048; ++frame)
            steady = std::max(steady, std::abs(buf[frame * ch]));
        return steady;
    };
    const auto runExport = [&](const std::string &name, bool capture) {
        render::Result out;
        out.state = render::JobState::Failed;
        if (!doc->beginExport()) {
            out.error = doc->error();
            return out;
        }
        if (capture && (!doc->exportReady() || !doc->captureExportState())) {
            out.error = doc->error();
            doc->endExport();
            return out;
        }
        render::Job job;
        job.project = doc->store().path();
        job.directory = dir;
        job.nameTemplate = name;
        job.session.channels = 2;
        job.session.sampleRate = 48000;
        job.session.maxFrames = 64;
        job.endSample = 24000;
        job.encoding.format = audio::WavFormat::Float32;
        const auto lease = doc->exportLease();
        render::Control control;
        control.stop = lease->stopToken();
        control.heavyJob = lease;
        control.pinnedProject = render::PinnedProject::capture(doc->store());
        render::Queue queue;
        queue.add(job);
        queue.run(loader, control);
        const auto entries = queue.snapshot();
        doc->endExport();
        return entries.empty() ? out : entries.front().result;
    };

    // 1. Export: mutate opaque patch 1 -> 6 silently (0.5 * 0.6 = 0.30f) with no callback.
    live->patch = 6;
    const float livePatch6 = measurePlayback();
    check(live->stateEpoch() == 0 && std::abs(livePatch6 - 0.30f) < 1e-3f,
          ("SC-09 export: silent patch 6 plays live at 0.30 without notifying the host (amp=" +
           std::to_string(livePatch6) + ")").c_str());
    const auto exported6 = runExport("sc09-captured-6", true);
    const float amp6 = measureWav(dir / "sc09-captured-6.wav");
    check(exported6.state == render::JobState::Completed && std::abs(amp6 - 0.30f) < 1e-3f,
          ("SC-09 export: captureExportState puts the unannounced patch 6 into the exported WAV (amp=" +
           std::to_string(amp6) + ")").c_str());

    // Negative control: mutate 6 -> 9 silently (0.45f). Without captureExportState, offline Queue
    // still hears 0.30f; WITH captureExportState, it hears 0.45f.
    live->patch = 9;
    const auto uncaptured9 = runExport("sc09-uncaptured-9", false);
    const float ampUncaptured = measureWav(dir / "sc09-uncaptured-9.wav");
    check(uncaptured9.state == render::JobState::Completed && std::abs(ampUncaptured - 0.30f) < 1e-3f,
          "SC-09 export: without captureExportState, offline export still loads the old saved patch 6");
    const auto captured9 = runExport("sc09-captured-9", true);
    const float ampCaptured = measureWav(dir / "sc09-captured-9.wav");
    check(captured9.state == render::JobState::Completed && std::abs(ampCaptured - 0.45f) < 1e-3f,
          "SC-09 export: with captureExportState, offline export renders the unannounced patch 9 (0.45)");

    // 2. Freeze: mutate 9 -> 8 silently (0.40f), freeze Track 4, verify frozen playback hears 0.40f
    //    (from the frozen WAV while live plug-in is parked), then unfreeze and confirm patch 8 returns.
    live->patch = 8;
    check(live->stateEpoch() == 0, "SC-09 freeze: silent patch 8 leaves stateEpoch unchanged");
    const bool freezing = doc->freezeTrack(track);
    std::int64_t now = 0;
    bool freezeFinished = false;
    if (freezing) {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        freezeFinished = outcome.finished;
    }
    const auto freezeStatus = freezing ? doc->takeTrackRenderStatus().value_or(doc->error()) : doc->error();
    const bool frozenFlag = doc->view().current()->findTrack(track) && doc->view().current()->findTrack(track)->frozen;
    const float frozenAmp = measurePlayback();
    check(freezing && freezeFinished && frozenFlag && std::abs(frozenAmp - 0.40f) < 1e-3f,
          ("SC-09 freeze: Freeze renders unannounced patch 8 into frozen WAV playback (amp=" +
           std::to_string(frozenAmp) + ", status=" + freezeStatus + ")").c_str());
    check(doc->unfreezeTrack(track), "SC-09 freeze: unfreeze Track 4");
    auto *restored = dynamic_cast<PatchGainKnobs *>(doc->session().instanceFor(deviceId));
    check(restored != nullptr && restored->patch == 8,
          "SC-09 freeze: unfreezing restores the live plug-in at unannounced patch 8");
    doc->release();
}


// SC-677: OneShot double-clicked in the Browser onto 1 MIDI, as the window loads it (ui_main.cpp
// loadBuiltin, Exclusive Arm on as Live's default), arms the track; New's MIDI tracks monitor on Auto.
// Offline no live notes arrive and the clips play, so Export, Bounce to New Track and Freeze go on, also
// after the Arm button is clicked off (which changes only the session's arm, not the stored one).
// On Monitor In the clips are silent in playback, so the render still refuses there.
void browserInstrumentRenders(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "browser-instrument.adi", true, device::withBuiltinDevices(), error);
    check(doc != nullptr, "SC-677: a new song");
    if (!doc)
        return;
    constexpr std::int64_t track = 2; // 1 MIDI
    auto &db = doc->store().db();
    const bool loaded = doc->insertBuiltin("org.adidaw.builtin.oneshot", track, std::nullopt, nullptr, true, false);
    const auto device = db.execAndGet("SELECT MAX(id) FROM devices").getInt64();
    check(loaded && db.execAndGet("SELECT record_armed FROM tracks WHERE id=2").getInt() == 1 &&
              db.execAndGet("SELECT monitor_mode FROM tracks WHERE id=2").getInt() == 2,
          "SC-677: OneShot from the Browser arms 1 MIDI with Exclusive Arm, monitoring on Auto");
    const auto tone = dir / "tone.wav";
    {
        std::vector<float> sine(48000);
        for (std::size_t i = 0; i < sine.size(); ++i)
            sine[i] = static_cast<float>(.5 * std::sin(2 * 3.14159265358979 * 440 * static_cast<double>(i) / 48000));
        audio::WavWriter writer(tone, 48000, 1, audio::WavFormat::Float32);
        writer.write(sine.data(), static_cast<std::uint32_t>(sine.size()));
        writer.close();
    }
    std::vector<OpRequest> notes(2);
    notes[0].opType = "clip.create";
    notes[0].payload = {{"id", 60}, {"track", track}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
    notes[1].opType = "note.insert";
    notes[1].payload = {{"clip", 60}, {"note", 1}, {"start", 0}, {"dur", textproj::kWhole / 2}, {"key", 60}};
    check(loaded && doc->assignSample(device, 1, tone, 1) && doc->ops().submit(std::move(notes)).ok &&
              doc->synchronise(),
          "SC-677: a sample in OneShot and a note drawn on 1 MIDI");
    auto disarm = ui::armTracks(doc->view().current()->tracks, doc->recordStates(), track, {track}, true, false);
    check(disarm.refusal.empty() && doc->ops().submit(std::move(disarm.ops)).ok && doc->synchronise() &&
              !doc->recordStates().at(track).armed,
          "SC-677: the Arm button clicks 1 MIDI off");
    const std::array main{render::Source{}};
    const auto admission = render::offlineAdmissionError(doc->session().model(), main);
    check(admission.empty(), ("SC-677: Export is not greyed by the MIDI track's monitoring: " + admission).c_str());
    // On Monitor In playback hears only live notes and leaves the clips silent, so a render still refuses.
    const auto monitorMode = [&](int mode) {
        OpRequest monitor;
        monitor.opType = "track.setMonitorMode";
        monitor.payload = {{"id", track}, {"mode", mode}};
        return doc->ops().submit(monitor).ok && doc->synchronise();
    };
    const bool monitorIn = monitorMode(1);
    const auto refusal = render::offlineAdmissionError(doc->session().model(), main);
    check(monitorIn && refusal.find(" MIDI monitors live MIDI input.") != std::string::npos,
          ("SC-677: on Monitor In Export is still greyed: " + refusal).c_str());
    check(monitorMode(2) && render::offlineAdmissionError(doc->session().model(), main).empty(),
          "SC-677: back on Monitor Auto Export is not greyed");
    const auto exported = exportThroughPage(*doc, dir, "instrument export");
    check(exported.state == render::JobState::Completed && audibleWav(dir / "instrument export.wav"),
          ("SC-677: Export renders the MIDI clip through OneShot: " + exported.error).c_str());
    std::int64_t now = 0;
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus().value_or(doc->error());
    };
    const auto tracks = db.execAndGet("SELECT count(*) FROM tracks").getInt();
    const bool bouncing = doc->bounceTrackToNewTrack(track);
    const auto bounced = bouncing ? finish() : doc->error();
    check(bouncing && bounced == "Bounce to New Track complete." &&
              db.execAndGet("SELECT count(*) FROM tracks").getInt() == tracks + 1,
          ("SC-677: Bounce to New Track renders the armed MIDI track: " + bounced).c_str());
    const bool freezing = doc->freezeTrack(track);
    const auto frozen = freezing ? finish() : doc->error();
    check(freezing && db.execAndGet("SELECT frozen FROM tracks WHERE id=2").getInt() == 1,
          ("SC-677: Freeze renders the armed MIDI track: " + frozen).c_str());
    doc->release();
#else
    (void)dir;
#endif
}

// SC-689: a Drum Rack in a song without the drum storage, and a MIDI Effect Rack, cannot play yet.
// Playback skips each with its chains and says so; the export leaves it out the same way, and the
// Export page names it first (ui_main.cpp beforeItStarts asks unplayableForExport).
void unplayableRackExport(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "unplayable-rack.adi", true, {}, error);
    check(doc != nullptr, "SC-689: a new song");
    if (!doc)
        return;
    const auto wav = dir / "loud.wav";
    {
        std::vector<float> samples(48000, .25f);
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    ui::AudioImport import;
    bool placed = doc->prepareImport(media::pathUtf8(wav), 1, import);
    if (placed) {
        auto drop = ui::dropAudio(*doc->view().current(), 4, 0, "Loud", import);
        placed = drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise();
    }
    // Racks the Browser offered before this change, as a song made then holds them.
    const bool racks = doc->insertBuiltin("org.adidaw.rack.drum", 2, std::nullopt) &&
                       doc->insertBuiltin("org.adidaw.rack.midi-effect", 3, std::nullopt);
    check(placed && racks && !doc->store().db().tableExists("rack_drum_chains"),
          "SC-689: a clip on 3 Audio, an empty Drum Rack on 1 MIDI and a MIDI Effect Rack on 2 MIDI");
    const auto &problems = doc->session().problems();
    const auto says = [&](const char *kind) {
        return std::ranges::any_of(problems, [&](const std::string &line) {
            return line.find("unsupported rack kind") != std::string::npos && line.find(kind) != std::string::npos;
        });
    };
    check(says("drum") && says("midi_effect"), "SC-689: playback skips both racks and says so");
    const std::array main{render::Source{}};
    const auto named = render::unplayableForExport(doc->session(), main);
    check(named == std::vector<std::string>{"Drum Rack", "MIDI Effect Rack"},
          "SC-689: before Main's export starts, both racks are named");
    const std::array audioOnly{render::Source{4, engine::OfflineTap::PostFader}};
    check(render::unplayableForExport(doc->session(), audioOnly).empty(),
          "SC-689: a track the racks do not feed names neither");
    const auto exported = exportThroughPage(*doc, dir, "rack export");
    check(exported.state == render::JobState::Completed && audibleWav(dir / "rack export.wav"),
          ("SC-689: Main exports without the racks, as it plays: " + exported.error).c_str());
    const auto alone = exportThroughPage(*doc, dir, "audio alone", audioOnly.front());
    check(alone.state == render::JobState::Completed && audibleWav(dir / "audio alone.wav"),
          ("SC-689: one other track exports while the racks are in the song: " + alone.error).c_str());
    doc->release();
}

// SC-693: Freeze and the bounces beside a rack that cannot play yet, as the window starts them. Freeze
// Track and Bounce Track in Place call the document's freezeTrack and bounceTrackInPlace; Bounce to New
// Track, from the track menu or the command, calls bounceSelection with the selected range
// (AdiRootComponent::renderTrack). The window says the status the document gives back. As the export does
// (SC-689), they render as the song plays and leave the rack out, and the result names a rack on the
// track they render.
void unplayableRackFreeze(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "unplayable-rack-freeze.adi", true, device::withBuiltinDevices(), error);
    check(doc != nullptr, "SC-693: a new song");
    if (!doc)
        return;
    const auto wav = dir / "freeze-loud.wav";
    {
        std::vector<float> samples(48000, .25f);
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    ui::AudioImport import;
    bool placed = doc->prepareImport(media::pathUtf8(wav), 1, import);
    if (placed) {
        auto drop = ui::dropAudio(*doc->view().current(), 4, 0, "Loud", import);
        placed = drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise();
    }
    auto &db = doc->store().db();
    const auto clip = db.execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM clips").getInt64();
    std::vector<OpRequest> notes(2);
    notes[0].opType = "clip.create";
    notes[0].payload = {{"id", clip}, {"track", 2}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
    notes[1].opType = "note.insert";
    notes[1].payload = {{"clip", clip}, {"note", 1}, {"start", 0}, {"dur", textproj::kWhole / 2}, {"key", 36}};
    std::vector<OpRequest> second(notes);
    second[0].payload["id"] = second[1].payload["clip"] = clip + 1;
    second[0].payload["track"] = 3;
    placed = placed && doc->ops().submit(std::move(notes)).ok && doc->ops().submit(std::move(second)).ok &&
             doc->synchronise();
    // Racks the Browser offered before SC-689, as a song made then holds them. 1 MIDI also has an
    // instrument, so the selection bounce has an audio output. A Drum Rack replaces an instrument, so 2
    // MIDI has the rack alone.
    const bool racks = doc->insertBuiltin("org.adidaw.builtin.oneshot", 2, std::nullopt) &&
                       doc->insertBuiltin("org.adidaw.rack.midi-effect", 2, std::nullopt) &&
                       doc->insertBuiltin("org.adidaw.rack.drum", 3, std::nullopt);
    check(placed && racks && !db.tableExists("rack_drum_chains"),
          "SC-693: a clip on 3 Audio, OneShot and a MIDI Effect Rack on 1 MIDI, an empty Drum Rack on 2 MIDI, "
          "a MIDI clip on each MIDI track");
    std::int64_t now = 0;
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus().value_or(doc->error());
    };
    const auto frozen = [&](std::int64_t track) {
        return db.execAndGet("SELECT frozen FROM tracks WHERE id=" + std::to_string(track)).getInt() == 1;
    };
    const auto trackCount = [&] { return db.execAndGet("SELECT count(*) FROM tracks").getInt(); };
    // Bounce to New Track of the whole range of one track, as renderTrack asks it; then Undo, so the
    // source clips play again for the steps below.
    const auto bounceNew = [&](std::int64_t track) {
        const auto before = trackCount();
        const bool started = doc->bounceSelection({{track}, {1, 0}, {1, 1000000000}}, {});
        auto said = started ? finish() : doc->error();
        if (started && trackCount() != before + 1)
            said += " (no new track)";
        if (started && !(doc->ops().undo().ok && doc->synchronise() && trackCount() == before))
            said += " (Undo did not remove the new track)";
        return said;
    };
    const auto audioBounced = bounceNew(4);
    check(audioBounced == "Bounce to New Track complete.",
          ("SC-693: Bounce to New Track of 3 Audio goes on beside the racks, and names neither: " + audioBounced).c_str());
    const auto bounced = bounceNew(2);
    check(bounced == "Bounce to New Track complete. \"MIDI Effect Rack\" cannot play yet and is left out, as it is in playback.",
          ("SC-693: Bounce to New Track of 1 MIDI renders as it plays and names its rack: " + bounced).c_str());
    const bool freezing = doc->freezeTrack(4);
    const auto audioFrozen = freezing ? finish() : doc->error();
    check(freezing && audioFrozen == "Freeze Track complete." && frozen(4),
          ("SC-693: Freeze of 3 Audio goes on beside the racks, and names neither: " + audioFrozen).c_str());
    // 2 MIDI plays its clip with no instrument, and Freeze refuses that as on a MIDI track with no devices.
    const bool forwarding = doc->freezeTrack(3);
    const auto forwarded = forwarding ? finish() : doc->error();
    check(forwarded == "Freeze Track failed. freeze cannot discard a forwarded MIDI stream; add its instrument to the track",
          ("SC-693: Freeze of 2 MIDI with a clip and no instrument refuses as without the rack: " + forwarded).c_str());
    OpRequest mute;
    mute.opType = "clip.setMute";
    mute.payload = {{"id", clip + 1}, {"muted", true}};
    mute.label = "Mute Clip";
    const bool muted = doc->ops().submit(mute).ok && doc->synchronise();
    const bool freezingRack = muted && doc->freezeTrack(3);
    const auto rackFrozen = freezingRack ? finish() : doc->error();
    check(freezingRack &&
              rackFrozen == "Freeze Track complete. \"Drum Rack\" cannot play yet and is left out, as it is in playback." &&
              frozen(3),
          ("SC-693: Freeze of 2 MIDI with its clip muted renders as it plays and names its rack: " + rackFrozen).c_str());
    const bool inPlace = doc->bounceTrackInPlace(2);
    const auto placedBack = inPlace ? finish() : doc->error();
    check(inPlace && placedBack == "Bounce Track in Place complete. \"MIDI Effect Rack\" cannot play yet and is left out, as it is in playback.",
          ("SC-693: Bounce Track in Place of 1 MIDI renders as it plays and names its rack: " + placedBack).c_str());
    // A placeholder still refuses, as before.
    const auto next = [&](const char *table) {
        return db.execAndGet(std::string("SELECT COALESCE(MAX(id),0)+1 FROM ") + table).getInt64();
    };
    const auto ref = next("plugin_refs"), chain = next("device_chains"), device = next("devices");
    db.exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(" + std::to_string(ref) +
            ",'clap','test.unavailable','Unavailable')");
    std::vector<OpRequest> missing(2);
    missing[0].opType = "chain.create";
    missing[0].payload = {{"id", chain}, {"track", 4}, {"ord", 0}, {"name", "Devices"}};
    missing[1].opType = "device.insert";
    missing[1].payload = {{"id", device}, {"chain", chain}, {"ord", 0}, {"ref", ref}, {"name", "Unavailable"},
                          {"latency", 0}};
    const bool held = doc->unfreezeTrack(4) && doc->ops().submit(std::move(missing)).ok && doc->synchronise() &&
                      doc->session().stats().placeholders == 1;
    const bool refreezing = doc->freezeTrack(4);
    const auto refused = refreezing ? finish() : doc->error();
    check(held && refused.find("freeze requires a fully resolved project") != std::string::npos && !frozen(4),
          ("SC-693: a placeholder on 3 Audio still stops its Freeze: " + refused).c_str());
    doc->release();
#else
    (void)dir; // OneShot, which gives 1 MIDI its audio output, needs the Pure Data tier.
#endif
}
// SC-697: Bounce to New Track of a MIDI track whose only instrument is a Drum Rack goes on, as Bounce
// Track in Place does. The window's track menu and command call bounceSelection with the selected range
// (AdiRootComponent::renderTrack). An empty Drum Rack in a song without the drum storage, an empty one
// with it, and one with a sample on a pad. The refusal of a MIDI track with no instrument names the track
// as its header shows it ("2 MIDI"), not the stored "# MIDI".
void drumRackBounce(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "drum-rack-bounce.adi", true, device::withBuiltinDevices(), error);
    check(doc != nullptr, "SC-697: a new song");
    if (!doc)
        return;
    auto &db = doc->store().db();
    const auto clipId = db.execAndGet("SELECT COALESCE(MAX(id),0)+1 FROM clips").getInt64();
    std::vector<OpRequest> first(2);
    first[0].opType = "clip.create";
    first[0].payload = {{"id", clipId}, {"track", 2}, {"kind", "midi"}, {"pos", 0}, {"length", textproj::kWhole}};
    first[1].opType = "note.insert";
    first[1].payload = {{"clip", clipId}, {"note", 1}, {"start", 0}, {"dur", textproj::kPPQ}, {"key", 60}, {"vel", 127}};
    std::vector<OpRequest> other(first);
    other[0].payload["id"] = other[1].payload["clip"] = clipId + 1;
    other[0].payload["track"] = 3;
    const bool clips = doc->ops().submit(std::move(first)).ok && doc->ops().submit(std::move(other)).ok &&
                       doc->synchronise();
    // The rack the Browser offered before the drum storage, as a song made then holds it.
    const bool legacy = clips && doc->insertBuiltin("org.adidaw.rack.drum", 2, std::nullopt);
    check(legacy && !db.tableExists("rack_drum_chains") &&
              db.execAndGet("SELECT name FROM tracks WHERE id=3").getString() == "# MIDI",
          "SC-697: an empty Drum Rack and a MIDI clip on 1 MIDI, a MIDI clip and no devices on 2 MIDI (stored \"# MIDI\")");
    std::int64_t now = 0;
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus().value_or(doc->error());
    };
    const auto trackCount = [&] { return db.execAndGet("SELECT count(*) FROM tracks").getInt(); };
    // As renderTrack asks it: the whole range of one track.
    const auto bounce = [&](std::int64_t source) {
        const auto before = trackCount();
        const bool started = doc->bounceSelection({{source}, {1, 0}, {1, 1000000000}}, {});
        auto said = started ? finish() : doc->error();
        if (started && said.find(" complete.") != std::string::npos && trackCount() != before + 1)
            said += " (no new track)";
        return said;
    };
    // Undo a bounce that went on, so the source plays again for the next step.
    const auto undo = [&](const std::string &said) {
        return said.find(" complete.") == std::string::npos || (doc->ops().undo().ok && doc->synchronise());
    };
    const auto oldRack = bounce(2);
    check(oldRack == "Bounce to New Track complete. \"Drum Rack\" cannot play yet and is left out, as it is in playback.",
          ("SC-697: Bounce to New Track of 1 MIDI with an empty Drum Rack goes on: " + oldRack).c_str());
    const bool undone = undo(oldRack);
    const auto none = bounce(3);
    check(undone && none == "Bounce to New Track failed. Track \"2 MIDI\" cannot be bounced because it has no audio output.",
          ("SC-697: the refusal names 2 MIDI as its header shows it: " + none).c_str());
    if (!test::installDrumChains(doc->store()))
        return;
    const bool made = doc->insertBuiltin(kDrumRackUid, 3, std::nullopt);
    check(made, ("SC-697: an empty Drum Rack on 2 MIDI in a song with the drum storage. " + doc->error()).c_str());
    if (!made)
        return;
    const auto emptyRack = bounce(3);
    check(emptyRack == "Bounce to New Track complete.",
          ("SC-697: Bounce to New Track of 2 MIDI with an empty Drum Rack that can play goes on: " + emptyRack).c_str());
    const bool undoneAgain = undo(emptyRack);
    const auto tone = dir / "drum-bounce-tone.wav";
    {
        std::vector<float> samples(24000);
        for (std::size_t at = 0; at < samples.size(); ++at)
            samples[at] = static_cast<float>(.5 * std::sin(static_cast<double>(at) * .13));
        audio::WavWriter writer(tone, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto rack = db.execAndGet("SELECT COALESCE((SELECT d.id FROM devices d JOIN device_chains c ON c.id=d.chain_id "
                                    "WHERE c.track_id=3 AND d.is_rack=1 AND d.rack_kind='drum'),0)").getInt64();
    const std::array files{tone};
    const bool pad = undoneAgain && doc->loadDrumSamples(3, rack, 60, files, 7);
    check(pad, ("SC-697: a sample on the Drum Rack's pad for the clip's note. " + doc->error()).c_str());
    if (!pad)
        return;
    const auto playing = bounce(3);
    const auto mediaId = db.execAndGet("SELECT COALESCE((SELECT a.media_id FROM audio_clips a JOIN clips c "
                                       "ON c.id=a.clip_id ORDER BY c.id DESC LIMIT 1),0)").getInt64();
    std::string problem;
    const auto rendered = mediaId == 0 ? std::filesystem::path()
                          : media::resolveMedia(media::projectFolder(doc->store()), media::mediaRow(db, mediaId), problem);
    check(playing == "Bounce to New Track complete." && !rendered.empty() && audibleWav(rendered),
          ("SC-697: Bounce to New Track of 2 MIDI renders its Drum Rack's pad: " + playing + " " + problem).c_str());
    doc->release();
#else
    (void)dir; // The Drum Rack's pad plays OneShot, which needs the Pure Data tier.
#endif
}
// SC-691: a render counts the arm the Arm button shows. Two audio tracks, Voice and Guitar, take their
// input from the audio interface and monitor on Auto. Voice is armed in the song (a script's track.setArm,
// or a song saved that way) and the Arm button clicks it off: Export, Bounce to New Track and Freeze go on.
// Guitar is armed only with the button: playback hears its live input and a render cannot, so Export and
// Freeze refuse with its name.
void shownArmRenders(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "shown-arm.adi", true, {}, error);
    check(doc != nullptr, "SC-691: a new song");
    if (!doc)
        return;
    constexpr std::int64_t stored = 4, button = 5; // Voice, Guitar
    auto &db = doc->store().db();
    const auto wav = dir / "arm-loud.wav";
    {
        std::vector<float> samples(48000, .25f);
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto edit = [&](std::string type, Payload payload) {
        OpRequest request;
        request.opType = std::move(type);
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok && doc->synchronise();
    };
    bool placed = true;
    for (const auto track : {stored, button}) {
        ui::AudioImport import;
        placed = placed && doc->prepareImport(media::pathUtf8(wav), 1, import);
        if (!placed)
            break;
        auto drop = ui::dropAudio(*doc->view().current(), track, 0, "Loud", import);
        auto monitor = ui::setMonitor(doc->view().current()->tracks, doc->recordStates(), track, {track},
                                      ui::Monitor::Auto);
        placed = drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise() &&
                 edit("track.rename", {{"id", track}, {"name", track == stored ? "Voice" : "Guitar"}}) &&
                 edit("track.setInput", {{"id", track}, {"input", "ext:mono:1"}}) && monitor.refusal.empty() &&
                 doc->ops().submit(std::move(monitor.ops)).ok && doc->synchronise();
    }
    placed = placed && edit("track.setArm", {{"id", stored}, {"armed", true}}) &&
             doc->recordStates().at(stored).armed && !doc->recordStates().at(button).armed;
    check(placed, "SC-691: a clip on Voice and Guitar, both on Monitor Auto, Voice armed in the song");
    if (!placed)
        return;
    const auto click = [&](std::int64_t track) {
        auto arm = ui::armTracks(doc->view().current()->tracks, doc->recordStates(), track, {track}, true, false);
        return arm.refusal.empty() && doc->ops().submit(std::move(arm.ops)).ok && doc->synchronise();
    };
    check(click(stored) && !doc->recordStates().at(stored).armed &&
              db.execAndGet("SELECT record_armed FROM tracks WHERE id=4").getInt() == 1,
          "SC-691: the Arm button clicks Voice off; the song still stores it armed");
    std::int64_t now = 0;
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus().value_or(doc->error());
    };
    const auto exported = exportThroughPage(*doc, dir, "shown arm export");
    check(exported.state == render::JobState::Completed && audibleWav(dir / "shown arm export.wav"),
          ("SC-691: Export goes on with Voice's Arm button off: " + exported.error).c_str());
    const auto tracks = db.execAndGet("SELECT count(*) FROM tracks").getInt();
    const bool bouncing = doc->bounceTrackToNewTrack(stored);
    const auto bounced = bouncing ? finish() : doc->error();
    check(bouncing && bounced == "Bounce to New Track complete." &&
              db.execAndGet("SELECT count(*) FROM tracks").getInt() == tracks + 1,
          ("SC-691: Bounce to New Track goes on with Voice's Arm button off: " + bounced).c_str());

    check(click(button) && doc->recordStates().at(button).armed && !doc->recordStates().at(stored).armed &&
              db.execAndGet("SELECT record_armed FROM tracks WHERE id=5").getInt() == 0,
          "SC-691: the Arm button arms Guitar; the song stores it unarmed");
    const auto names = [](const std::string &message) {
        return message.find("Guitar monitors live audio input.") != std::string::npos &&
               message.find("Voice") == std::string::npos;
    };
    const auto refused = exportThroughPage(*doc, dir, "button arm export");
    check(refused.state != render::JobState::Completed && names(refused.error),
          ("SC-691: Export refuses Guitar, armed with the button: " + refused.error).c_str());
    const bool freezingButton = doc->freezeTrack(button);
    const auto frozenButton = freezingButton ? finish() : doc->error();
    check(names(frozenButton) && db.execAndGet("SELECT frozen FROM tracks WHERE id=5").getInt() == 0,
          ("SC-691: Freeze refuses Guitar, armed with the button: " + frozenButton).c_str());
    check(click(button) && !doc->recordStates().at(button).armed, "SC-691: the Arm button clicks Guitar off");
    const bool freezing = doc->freezeTrack(stored);
    const auto frozen = freezing ? finish() : doc->error();
    check(freezing && db.execAndGet("SELECT frozen FROM tracks WHERE id=4").getInt() == 1,
          ("SC-691: Freeze goes on with Voice's Arm button off: " + frozen).c_str());
    doc->release();

    // SC-691: offlineTracks follows each PluginOutput receiver's visible Arm button rather than its stored arm.
    auto poDoc = ui::ProjectDocument::open(dir / "shown-arm-plugin-output.adi", true, {}, error);
    check(poDoc != nullptr, "SC-691: a song for PluginOutput track arming");
    if (!poDoc)
        return;
    {
        std::ifstream schema(ADI_TRACK_ROUTING_SCHEMA);
        check(schema.good(), "SC-691: staged Track Audio From schema is readable");
        if (!schema) {
            poDoc->release();
            return;
        }
        poDoc->store().db().exec(std::string{std::istreambuf_iterator<char>(schema), std::istreambuf_iterator<char>()});
    }
    constexpr std::int64_t srcTrack = 2, storedOut = 4, buttonOut = 5;
    auto &poDb = poDoc->store().db();
    const auto poEdit = [&](std::string type, Payload payload) {
        OpRequest request;
        request.opType = std::move(type);
        request.payload = std::move(payload);
        return poDoc->ops().submit(request).ok && poDoc->synchronise();
    };
    bool poReady = poEdit("track.rename", {{"id", srcTrack}, {"name", "Drums"}}) &&
                   poEdit("track.setMonitorMode", {{"id", srcTrack}, {"mode", 1}}) &&
                   poDoc->insertBuiltin("org.adidaw.rack.drum", srcTrack, std::nullopt);
    const auto chainId = poReady ? poDb.execAndGet("SELECT id FROM device_chains WHERE track_id=2 LIMIT 1").getInt64() : 0;
    if (poReady) {
        poDb.exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(91,'vst3','missing.sc691.synth','Missing Synth','instrument')");
        poReady = poEdit("device.insert", {{"id", 91}, {"chain", chainId}, {"ord", 1}, {"ref", 91}, {"name", "Missing Synth"}});
    }
    for (const auto receiver : {storedOut, buttonOut}) {
        ui::AudioImport import;
        poReady = poReady && poDoc->prepareImport(media::pathUtf8(wav), 1, import);
        if (!poReady)
            break;
        auto drop = ui::dropAudio(*poDoc->view().current(), receiver, 0, "Loud", import);
        auto monitor = ui::setMonitor(poDoc->view().current()->tracks, poDoc->recordStates(), receiver, {receiver},
                                      ui::Monitor::Auto);
        poReady = drop.refusal.empty() && poDoc->ops().submit(std::move(drop.ops)).ok && poDoc->synchronise() &&
                  monitor.refusal.empty() && poDoc->ops().submit(std::move(monitor.ops)).ok && poDoc->synchronise() &&
                  poDoc->ops().submit(setTrackAudioInput(receiver, rows::TrackAudioInput{srcTrack, engine::Tap::PluginOutput, 91, 1})).ok &&
                  poDoc->synchronise();
    }
    poReady = poReady && poEdit("track.setArm", {{"id", storedOut}, {"armed", true}}) &&
              poEdit("track.setArm", {{"id", buttonOut}, {"armed", false}});
    const auto poClick = [&](std::int64_t track) {
        auto arm = ui::armTracks(poDoc->view().current()->tracks, poDoc->recordStates(), track, {track}, true, false);
        return arm.refusal.empty() && poDoc->ops().submit(std::move(arm.ops)).ok && poDoc->synchronise();
    };
    poReady = poReady && poClick(storedOut) && poClick(buttonOut);
    check(poReady && !poDoc->recordStates().at(storedOut).armed &&
              poDb.execAndGet("SELECT record_armed FROM tracks WHERE id=4").getInt() == 1 &&
              poDoc->recordStates().at(buttonOut).armed &&
              poDb.execAndGet("SELECT record_armed FROM tracks WHERE id=5").getInt() == 0,
          "SC-691: two PluginOutput receivers on Monitor Auto have opposite stored and button arms");
    if (poReady) {
        const std::array storedOnly{render::Source{storedOut, engine::OfflineTap::PostFader}};
        const std::array buttonOnly{render::Source{buttonOut, engine::OfflineTap::PostFader}};
        check(render::offlineAdmissionError(poDoc->session(), storedOnly).empty(),
              "SC-691: PluginOutput receiver with Arm button off does not pull its source into admission");
        check(render::unplayableForExport(poDoc->session(), storedOnly).empty(),
              "SC-691: PluginOutput receiver with Arm button off does not report its source's unplayable rack");
        check(render::unavailableForExport(poDoc->session(), storedOnly).empty(),
              "SC-691: PluginOutput receiver with Arm button off does not report its source's unavailable plug-in");
        const auto offExport = exportThroughPage(*poDoc, dir, "plugin-output-off", storedOnly.front());
        check(offExport.state == render::JobState::Completed && audibleWav(dir / "plugin-output-off.wav"),
              ("SC-691: PluginOutput receiver with Arm button off exports cleanly: " + offExport.error).c_str());

        const auto onAdmission = render::offlineAdmissionError(poDoc->session(), buttonOnly);
        check(onAdmission.find("Drums monitors live MIDI input.") != std::string::npos,
              ("SC-691: PluginOutput receiver armed with the button pulls its source into admission: " + onAdmission).c_str());
        const auto onRacks = render::unplayableForExport(poDoc->session(), buttonOnly);
        check(onRacks == std::vector<std::string>{"Drum Rack"},
              "SC-691: PluginOutput receiver armed with the button reports its source's unplayable rack");
        const auto onMissing = render::unavailableForExport(poDoc->session(), buttonOnly);
        check(onMissing.size() == 1 && onMissing.front().find("Missing Synth") != std::string::npos,
              "SC-691: PluginOutput receiver armed with the button reports its source's unavailable plug-in");
        const auto onExport = exportThroughPage(*poDoc, dir, "plugin-output-on", buttonOnly.front());
        check(onExport.state != render::JobState::Completed &&
                  onExport.error.find("Drums monitors live MIDI input.") != std::string::npos,
              ("SC-691: PluginOutput receiver armed with the button refuses export when source monitors live MIDI: " +
               onExport.error).c_str());

        // Selection-only arm (SC-700) does not pull the source track into offline admission or notices.
        check(poClick(buttonOut) && !poDoc->recordStates().at(buttonOut).armed &&
                  poDoc->session().setSelectionArmedTrack(buttonOut),
              "SC-691: clicking the button off and setting selection arm keeps buttonArmed off");
        check(render::offlineAdmissionError(poDoc->session(), buttonOnly).empty() &&
                  render::unplayableForExport(poDoc->session(), buttonOnly).empty() &&
                  render::unavailableForExport(poDoc->session(), buttonOnly).empty(),
              "SC-691: selection-only arm on a PluginOutput receiver does not pull its source into offline checks");
    }
    poDoc->release();
}

// SC-697: the check before a render names each track as its header shows it, not its stored template.
// The new song's first audio track holds a clip and is renamed "# Voice", which its header shows as
// "3 Voice" (Live 12 manual 18.2). It takes its input from the audio interface, monitors on Auto and is
// armed with the button. Bounce to New Track, Bounce Track in Place and Freeze each refuse it, as SC-691
// rules, and the sentence names "3 Voice".
void shownNameRefusals(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "shown-name-refusals.adi", true, {}, error);
    check(doc != nullptr, "SC-697: a new song for the shown names");
    if (!doc)
        return;
    constexpr std::int64_t audioTrack = 4;
    auto &db = doc->store().db();
    const auto wav = dir / "shown-name.wav";
    {
        std::vector<float> samples(48000, .25f);
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    ui::AudioImport import;
    bool placed = doc->prepareImport(media::pathUtf8(wav), 1, import);
    if (placed) {
        auto drop = ui::dropAudio(*doc->view().current(), audioTrack, 0, "Loud", import);
        OpRequest rename;
        rename.opType = "track.rename";
        rename.payload = {{"id", audioTrack}, {"name", "# Voice"}};
        OpRequest input;
        input.opType = "track.setInput";
        input.payload = {{"id", audioTrack}, {"input", "ext:mono:1"}};
        auto monitor = ui::setMonitor(doc->view().current()->tracks, doc->recordStates(), audioTrack, {audioTrack},
                                      ui::Monitor::Auto);
        placed = drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise() &&
                 doc->ops().submit(rename).ok && doc->synchronise() && doc->ops().submit(input).ok && doc->synchronise() && monitor.refusal.empty() &&
                 doc->ops().submit(std::move(monitor.ops)).ok && doc->synchronise();
    }
    if (placed) {
        auto arm = ui::armTracks(doc->view().current()->tracks, doc->recordStates(), audioTrack, {audioTrack}, true,
                                 false);
        placed = arm.refusal.empty() && doc->ops().submit(std::move(arm.ops)).ok && doc->synchronise() &&
                 doc->recordStates().at(audioTrack).armed;
    }
    const ui::SnapshotReader shown(doc->view().current());
    check(placed && db.execAndGet("SELECT name FROM tracks WHERE id=4").getString() == "# Voice" && shown.get() &&
              ui::shownTrackName(shown, audioTrack) == "3 Voice",
          "SC-697: a clip on 3 Voice (stored \"# Voice\"), its input from the interface, Monitor Auto, armed with the button");
    if (!placed)
        return;
    std::int64_t now = 0;
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus().value_or(doc->error());
    };
    const bool bouncingNew = doc->bounceTrackToNewTrack(audioTrack);
    const auto toNew = bouncingNew ? finish() : doc->error();
    check(toNew == "Bounce to New Track failed. 3 Voice monitors live audio input.",
          ("SC-697: Bounce to New Track names 3 Voice as its header shows it: " + toNew).c_str());
    const bool bouncingInPlace = doc->bounceTrackInPlace(audioTrack);
    const auto inPlace = bouncingInPlace ? finish() : doc->error();
    check(inPlace == "Bounce Track in Place failed. 3 Voice monitors live audio input.",
          ("SC-697: Bounce Track in Place names 3 Voice as its header shows it: " + inPlace).c_str());
    const bool freezing = doc->freezeTrack(audioTrack);
    const auto frozen = freezing ? finish() : doc->error();
    check(frozen == "Freeze Track failed. 3 Voice monitors live audio input.",
          ("SC-697: Freeze names 3 Voice as its header shows it: " + frozen).c_str());
    doc->release();
}

// SC-700 (the lead's ruling of 25 December on F15): an arm that only follows the selection never refuses.
// Auto-arm on select "All" arms the selected audio track through the call the window makes
// (Session::setSelectionArmedTrack, ui_main.cpp). The Export page's check, the export, both bounces and
// Freeze go on; the frozen track is not armed again. An arm set with the button still refuses.
void selectionArmRenders(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "selection-arm.adi", true, {}, error);
    check(doc != nullptr, "SC-700: a new song");
    if (!doc)
        return;
    constexpr std::int64_t voice = 4, guitar = 5;
    auto &db = doc->store().db();
    const auto wav = dir / "selection-arm-loud.wav";
    {
        std::vector<float> samples(48000, .25f);
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    const auto edit = [&](std::string type, Payload payload) {
        OpRequest request;
        request.opType = std::move(type);
        request.payload = std::move(payload);
        return doc->ops().submit(request).ok && doc->synchronise();
    };
    bool placed = true;
    for (const auto track : {voice, guitar}) {
        ui::AudioImport import;
        placed = placed && doc->prepareImport(media::pathUtf8(wav), 1, import);
        if (!placed)
            break;
        auto drop = ui::dropAudio(*doc->view().current(), track, 0, "Loud", import);
        auto monitor = ui::setMonitor(doc->view().current()->tracks, doc->recordStates(), track, {track},
                                      ui::Monitor::Auto);
        placed = drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise() &&
                 edit("track.rename", {{"id", track}, {"name", track == voice ? "Voice" : "Guitar"}}) &&
                 edit("track.setInput", {{"id", track}, {"input", "ext:mono:1"}}) && monitor.refusal.empty() &&
                 doc->ops().submit(std::move(monitor.ops)).ok && doc->synchronise();
    }
    placed = placed && doc->session().setSelectionArmedTrack(voice) && doc->recordStates().at(voice).armed &&
             !doc->recordStates().at(guitar).armed &&
             db.execAndGet("SELECT count(*) FROM tracks WHERE record_armed=1").getInt() == 0;
    check(placed, "SC-700: Voice and Guitar on Monitor Auto with a clip; Voice armed only by its selection");
    if (!placed)
        return;
    std::int64_t now = 0;
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                      [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                      std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus().value_or(doc->error());
    };
    // The Export page asks this of the playing session before it starts (ui_main.cpp, the Simple page
    // with the whole song, the advanced side with each track alone).
    const std::array<render::Source, 1> wholeSong{render::Source{}};
    const std::array<render::Source, 1> voiceAlone{render::Source{voice, engine::OfflineTap::PostFader}};
    const auto songCheck = render::offlineAdmissionError(doc->session(), wholeSong);
    const auto trackCheck = render::offlineAdmissionError(doc->session(), voiceAlone);
    check(songCheck.empty() && trackCheck.empty(),
          ("SC-700: the Export page does not refuse Voice, armed by its selection: " + songCheck + trackCheck).c_str());
    const auto exported = exportThroughPage(*doc, dir, "selection arm export");
    check(exported.state == render::JobState::Completed && audibleWav(dir / "selection arm export.wav"),
          ("SC-700: Export goes on with Voice armed by its selection: " + exported.error).c_str());
    const auto tracks = db.execAndGet("SELECT count(*) FROM tracks").getInt();
    const bool bouncing = doc->bounceSelection({{voice}, {1, 0}, {1, 500000000}}, {});
    const auto bounced = bouncing ? finish() : doc->error();
    check(bouncing && bounced == "Bounce to New Track complete." &&
              db.execAndGet("SELECT count(*) FROM tracks").getInt() == tracks + 1,
          ("SC-700: Bounce to New Track goes on with Voice armed by its selection: " + bounced).c_str());
    const bool inPlace = doc->bounceTrackInPlace(voice);
    const auto placedBounce = inPlace ? finish() : doc->error();
    check(inPlace && placedBounce == "Bounce Track in Place complete." && doc->recordStates().at(voice).armed,
          ("SC-700: Bounce Track in Place goes on, and Voice stays armed by its selection: " + placedBounce).c_str());
    const bool freezing = doc->freezeTrack(voice);
    const auto frozen = freezing ? finish() : doc->error();
    check(freezing && db.execAndGet("SELECT frozen FROM tracks WHERE id=4").getInt() == 1,
          ("SC-700: Freeze goes on with Voice armed by its selection: " + frozen).c_str());
    doc->tick(++now);
    check(!doc->recordStates().at(voice).armed && db.execAndGet("SELECT record_armed FROM tracks WHERE id=4").getInt() == 0,
          "SC-700: the frozen Voice, still selected, is not armed again");

    // An arm set with the Arm button still refuses, with the sentence SC-691 gives.
    auto arm = ui::armTracks(doc->view().current()->tracks, doc->recordStates(), guitar, {guitar}, true, false);
    check(arm.refusal.empty() && doc->ops().submit(std::move(arm.ops)).ok && doc->synchronise() &&
              doc->recordStates().at(guitar).armed,
          "SC-700: the Arm button arms Guitar");
    const auto names = [](const std::string &message) {
        return message.find("Guitar monitors live audio input.") != std::string::npos &&
               message.find("Voice") == std::string::npos;
    };
    check(names(render::offlineAdmissionError(doc->session(), wholeSong)),
          "SC-700: the Export page refuses Guitar, armed with the button");
    const auto refused = exportThroughPage(*doc, dir, "selection arm button export");
    check(refused.state != render::JobState::Completed && names(refused.error),
          ("SC-700: Export refuses Guitar, armed with the button: " + refused.error).c_str());
    const bool freezingGuitar = doc->freezeTrack(guitar);
    const auto frozenGuitar = freezingGuitar ? finish() : doc->error();
    check(names(frozenGuitar) && db.execAndGet("SELECT frozen FROM tracks WHERE id=5").getInt() == 0,
          ("SC-700: Freeze refuses Guitar, armed with the button: " + frozenGuitar).c_str());
    doc->release();
}


void trackRenderLifecycle(const std::filesystem::path &dir) {
    const auto project = dir / "freeze-document.adi";
    {
        StoreError error{};
        auto store = Store::create(project, error);
        check(store != nullptr, "SC-86: create the render lifecycle project");
        if (!store)
            return;
        // Use a project with no plug-in dependencies and a known clock.
        store->db().exec("UPDATE project SET sample_rate=48000; DELETE FROM tempo_map;"
                         "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                         "INSERT INTO tracks(id,kind,name,index_in_parent) "
                         "VALUES(1,'master','Main',1),(2,'audio','Source',0);"
                         "INSERT INTO mixer_strip(track_id) VALUES(1),(2);");
    }
    std::atomic<bool> hostRequested{false};
    std::string error;
    auto doc = ui::ProjectDocument::open(project, false, {}, error);
    check(doc != nullptr, "open the render lifecycle project");
    if (!doc)
        return;
    doc->prepare(48000, 128);
    doc->configureFreezeTail(0.015625); // 750 frames at 48 kHz.
    doc->configureTrackRenderDispatch([&hostRequested](std::function<void()>) {
        // Leave the worker's pending host call for the owner's next tick.
        hostRequested.store(true, std::memory_order_release);
    });
    const auto wav = dir / "source.wav";
    {
        std::vector<float> samples(6000, .25f);
        audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    ui::AudioImport import;
    if (!doc->prepareImport(media::pathUtf8(wav), 1'700'000'000'000'000, import)) {
        check(false, "import the source file to freeze");
        return;
    }
    auto drop = ui::dropAudio(*doc->view().current(), 2, 0, "Source", import);
    const auto clip = drop.clip;
    if (!drop.refusal.empty() || !doc->ops().submit(std::move(drop.ops)).ok || !doc->synchronise()) {
        check(false, "place the source clip to freeze");
        return;
    }
    auto &db = doc->store().db();
    std::int64_t now = 0;
    // A loaded machine can take far longer than usual; wait while the
    // render keeps advancing, and say which way the wait gave up.
    const auto finish = [&]() {
        const auto outcome = test::waitWhileAdvancing([&] { return doc->trackRenderRunning(); },
                                                   [&] { doc->tick(++now); }, std::chrono::seconds(30),
                                                   std::chrono::seconds(300));
        if (!outcome.finished)
            std::printf("Track render did not finish: %s\n", outcome.describe().c_str());
        return doc->takeTrackRenderStatus();
    };
    const auto hostPending = [&] {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!hostRequested.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return hostRequested.load(std::memory_order_acquire);
    };
    if (doc->consolidateAudio({{2}, {1, 0}, {1, 125000000}})) {
        const auto joined = finish();
        check(joined && *joined == "Consolidate complete." && doc->ops().nextUndo() &&
                  doc->ops().nextUndo()->label == "Consolidate" && doc->ops().undo().ok &&
                  doc->synchronise() && doc->view().current()->findTrack(2)->clips.front()->id == clip,
              joined ? joined->c_str() : "SC-178: worker lands Consolidate in one undo step");
    } else {
        check(false, doc->error().c_str());
    }
    if (doc->bounceSelection({{2}, {1, 25000000}, {1, 100000000}}, {})) {
        const auto bounced = finish();
        check(bounced && *bounced == "Bounce to New Track complete." &&
                  db.execAndGet("SELECT count(*) FROM clips WHERE track_id=2 AND muted=1").getInt() == 1 &&
                  doc->ops().undo().ok && doc->synchronise() &&
                  doc->view().current()->findTrack(2)->clips.size() == 1,
              bounced ? bounced->c_str() : "SC-532: a background range bounce splits and undoes");
        hostRequested.store(false, std::memory_order_release);
    } else {
        check(false, doc->error().c_str());
    }
    const auto preDragHead = OpJournal(doc->store()).headSeq();
    const gesture::RelativeScalarSelection fader{gesture::ScalarKind::TrackVolume, 2, {}, {-70, 6, -150}};
    const bool dragging = doc->beginMixerDrag(fader, -12, "Change Track Volume");
    const auto dragPreview = doc->view().current();
    check(dragging && doc->mixerDragging() && dragPreview->findTrack(2)->volumeDb == -12,
          "track render admission: a stopped source has an active fader preview");
    if (dragging) {
        for (auto startRender : {&ui::ProjectDocument::freezeTrack, &ui::ProjectDocument::bounceTrackInPlace,
                                 &ui::ProjectDocument::bounceTrackToNewTrack}) {
            const bool admitted = ((*doc).*startRender)(2);
            check(!admitted && doc->error().find("Finish") != std::string::npos &&
                      doc->error().find("edit") != std::string::npos && doc->mixerDragging() &&
                      doc->view().current() == dragPreview && OpJournal(doc->store()).headSeq() == preDragHead &&
                      db.execAndGet("SELECT volume_db FROM mixer_strip WHERE track_id=2").getDouble() == 0 &&
                      !render::currentHeavyJob(),
                  "track render admission: finish-edit refusal keeps the held fader preview and Undo head");
            if (admitted) {
                doc->cancelTrackRender();
                finish();
                return;
            }
        }
        check(doc->mixerDrag(-15) && doc->view().current()->findTrack(2)->volumeDb == -15,
              "track render admission: the held fader still moves after the refusal");
        doc->cancelMixerDrag();
        check(OpJournal(doc->store()).headSeq() == preDragHead && doc->view().current()->findTrack(2)->volumeDb == 0,
              "track render admission: cancelling the editor restores the original committed fader");
    }
    if (!doc->freezeTrack(2)) {
        check(false, ("start asynchronous Freeze: " + doc->error()).c_str());
        return;
    }
    check(hostPending() && doc->trackRenderRunning() && !doc->takeTrackRenderStatus(),
          "the render reaches its host handoff before it can land");
    check(!render::tryStartHeavyJob("Competing render"), "the track render holds the shared heavy-job slot");
    const bool exportAdmitted = doc->beginExport();
    check(!exportAdmitted && doc->trackRenderRunning(), "export gate: an existing track render can finish");
    if (exportAdmitted)
        doc->endExport();
    check(!doc->bounceTrackToNewTrack(2) && doc->error().find("already rendering") != std::string::npos,
          "a second track render cannot replace the pending one");
    OpRequest mute;
    mute.opType = "clip.setMute";
    mute.payload = {{"id", clip}, {"muted", true}};
    mute.label = "Mute Source Clip";
    check(doc->ops().submit(mute).ok, "an authored edit reaches the project while Freeze waits");
    const auto stale = finish();
    check(stale && stale->find("project changed") != std::string::npos && !doc->takeTrackRenderStatus(),
          "Freeze reports the stale capture once");
    check(db.execAndGet("SELECT frozen FROM tracks WHERE id=2").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM frozen_renders").getInt() == 0 &&
              db.execAndGet("SELECT count(*) FROM media_files").getInt() == 1 &&
              doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Mute Source Clip",
          "a stale Freeze publishes no cache, media row or history step");
    const auto hasPublishedFile = std::any_of(std::filesystem::directory_iterator(dir),
                                             std::filesystem::directory_iterator(), [](const auto &entry) {
        const auto name = media::pathUtf8(entry.path().filename());
        return name.starts_with("freeze-") && entry.path().extension() == ".wav";
    });
    check(!hasPublishedFile, "the stale render leaves no published freeze audio");
    mute.payload["muted"] = false;
    mute.label = "Unmute Source Clip";
    check(doc->ops().submit(mute).ok && doc->synchronise(), "restore the sample for a fresh Freeze");
    OpRequest monitor;
    monitor.opType = "track.setMonitorMode";
    monitor.payload = {{"id", 2}, {"mode", 1}};
    if (doc->ops().submit(monitor).ok && doc->synchronise() && doc->freezeTrack(2)) {
        const auto rejected = finish();
        check(rejected && rejected->find("Source monitors live audio input") != std::string::npos &&
                  db.execAndGet("SELECT frozen FROM tracks WHERE id=2").getInt() == 0,
              "background Freeze names the track that needs live audio input");
    } else {
        check(false, ("start a Freeze on the live input fixture: " + doc->error()).c_str());
    }
    monitor.payload["mode"] = 0;
    check(doc->ops().submit(monitor).ok && doc->synchronise(), "disable live monitoring for the fresh renders");
    constexpr int frames = 128;
    std::array<float, frames> left{}, right{};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.out = outputs;
    io.numOut = 2;
    io.frames = frames;
    const auto drive = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
    };
    const auto audible = [&] { return std::ranges::any_of(left, [](float value) { return std::abs(value) > .01f; }); };
    const auto command = [&](ui::TransportMailbox::Command transport, const char *type) {
        OpRequest audit;
        audit.opType = type;
        audit.payload = Payload::object();
        return doc->ops().submit(audit).ok && doc->mailbox().post(transport);
    };
    check(command(ui::TransportMailbox::Command::Play, "transport.play"), "queue Play before Freeze");
    for (int block = 0; block != 16 && !audible(); ++block) {
        drive();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(doc->mailbox().playing() && audible(), "the source track is audible in the real driver callback");
    struct TrackAction {
        bool (ui::ProjectDocument::*start)(std::int64_t);
        const char *name;
    };
    const auto before = OpJournal(doc->store()).headSeq();
    for (const auto &action : {TrackAction{&ui::ProjectDocument::freezeTrack, "Freeze"},
                               TrackAction{&ui::ProjectDocument::bounceTrackInPlace, "Bounce Track in Place"},
                               TrackAction{&ui::ProjectDocument::bounceTrackToNewTrack, "Bounce to New Track"}}) {
        const bool admitted = ((*doc).*action.start)(2);
        check(!admitted && doc->error().find("playback") != std::string::npos &&
                  !doc->trackRenderRunning() && !render::currentHeavyJob() &&
                  OpJournal(doc->store()).headSeq() == before,
              (std::string("stopped-only render: refuse ") + action.name + " while the source is sounding").c_str());
        if (admitted) {
            doc->cancelTrackRender();
            finish();
        }
    }
    check(doc->mailbox().playing() && doc->mailbox().desiredPlaying(),
          "stopped-only render: a refusal leaves playback running");
    check(command(ui::TransportMailbox::Command::Stop, "transport.stop"),
          "stopped-only render: request a real Stop");
    const bool beforeAck = doc->freezeTrack(2);
    check(!beforeAck && !doc->trackRenderRunning(),
          "stopped-only render: a queued Stop does not yet permit rendering");
    if (beforeAck) {
        doc->cancelTrackRender();
        finish();
    }
    drive();
    check(!doc->mailbox().playing() && doc->mailbox().settled(),
          "stopped-only render: the driver acknowledged Stop");
    if (!doc->freezeTrack(2)) {
        check(false, ("start the new Freeze: " + doc->error()).c_str());
        return;
    }
    const auto frozen = finish();
    if (!frozen || *frozen != "Freeze Track complete.")
        std::printf("Freeze completion: %s\n", frozen ? frozen->c_str() : "timed out");
    const auto snapshot = doc->view().current();
    const auto *track = snapshot ? snapshot->findTrack(2) : nullptr;
    check(frozen && *frozen == "Freeze Track complete." && track && track->frozen && track->freezeMediaId &&
              db.execAndGet("SELECT COALESCE(MAX(frames),0) FROM frozen_renders").getInt64() == 6750 &&
              doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Freeze Tracks",
          "a new Freeze publishes its cache and configured tail in one step");
    if (track && track->frozen) {
        const bool bounced = doc->bounceTrackInPlace(2);
        check(bounced && doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Bounce Track in Place" &&
              db.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                  "WHERE c.track_id=2 AND a.src_start_frames=0 AND a.src_len_frames=6000 "
                  "AND c.name='Source (Bounce)'").getInt() == 1 &&
              db.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
                  "WHERE c.track_id=2 AND a.src_start_frames=6000 AND a.src_len_frames=750 "
                  "AND c.name='Source (Bounce tail)'").getInt() == 1,
              "SC-534: Bounce Track in Place on a frozen track lands a named clip and a separate 750-frame tail");
        if (bounced)
            check(doc->ops().undo().ok && doc->synchronise() && doc->view().current()->findTrack(2)->frozen,
                  "SC-534: one Undo restores the frozen track before playback");
        check(command(ui::TransportMailbox::Command::Play, "transport.play"), "play the frozen track");
        for (int block = 0; block != 16 && !doc->mailbox().playing(); ++block) {
            drive();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(doc->mailbox().playing() && !doc->bounceTrackInPlace(2) &&
                  doc->error().find("playback") != std::string::npos && doc->view().current()->findTrack(2)->frozen,
              "Bounce in Place applies the stopped-transport rule even when it reuses frozen audio");
        // SC-684 (F8). The engine keeps the frozen tracks it plays until Stop. Unfreeze, Delete Track
        // on a frozen track, and an Undo or Redo that freezes or unfreezes are refused before the
        // commit, with one sentence, and the next edit is still heard.
        const auto stillFrozen = [&] {
            const auto shown = doc->view().current();
            const auto *node = shown ? shown->findTrack(2) : nullptr;
            return node && node->frozen &&
                   db.execAndGet("SELECT count(*) FROM frozen_renders WHERE track_id=2").getInt() == 1;
        };
        const auto playingHead = OpJournal(doc->store()).headSeq();
        check(!doc->unfreezeTrack(2) && doc->error() == "Stop playback first." && stillFrozen() &&
                  OpJournal(doc->store()).headSeq() == playingHead,
              "SC-684: Unfreeze Track while playing is refused before it is written");
        OpRequest volume;
        volume.opType = "mixer.setVolume";
        volume.payload = {{"id", 2}, {"db", -3.0}};
        volume.label = "Change Track Volume";
        const auto shownVolume = [&] { return doc->view().current()->findTrack(2)->volumeDb; };
        check(doc->ops().submit(volume).ok && doc->synchronise() && doc->error().empty() &&
                  std::abs(shownVolume() + 3.0) < 1e-9,
              "SC-684: after a refused Unfreeze the engine takes the next edit while playing");
        check(doc->ops().undo().ok && doc->synchronise() && std::abs(shownVolume()) < 1e-9 && stillFrozen(),
              "SC-684: an Undo that leaves the frozen tracks alone still runs while playing");
        OpRequest extra;
        extra.opType = "track.create";
        extra.payload = {{"id", 30}, {"kind", "audio"}, {"name", "Extra"}, {"index", 1}};
        extra.label = "Create Track";
        OpRequest dropExtra;
        dropExtra.opType = "track.delete";
        dropExtra.payload = {{"id", 30}};
        dropExtra.label = "Delete Track";
        const std::array<std::int64_t, 1> extraTrack{30};
        check(doc->ops().submit(extra).ok && doc->synchronise() && doc->requireTrackPluginState(extraTrack) &&
                  doc->ops().submit(dropExtra).ok && doc->synchronise() && doc->ops().undo().ok &&
                  doc->synchronise() && doc->view().current()->findTrack(30) && doc->ops().undo().ok &&
                  doc->synchronise() && !doc->view().current()->findTrack(30) && stillFrozen() &&
                  OpJournal(doc->store()).headSeq() == playingHead,
              "SC-684: a track without frozen audio is still deleted and brought back while playing");
        const std::array<std::int64_t, 1> frozenTrack{2};
        check(!doc->requireTrackPluginState(frozenTrack) && doc->error() == "Stop playback first." &&
                  stillFrozen() && OpJournal(doc->store()).headSeq() == playingHead,
              "SC-684: Delete Track on a frozen track while playing is refused before it is written");
        const auto undone = doc->ops().undo();
        check(!undone.ok && undone.error == "Stop playback first." && stillFrozen() &&
                  OpJournal(doc->store()).headSeq() == playingHead,
              "SC-684: an Undo that unfreezes while playing is refused before it is written");
        check(command(ui::TransportMailbox::Command::Stop, "transport.stop"), "stop the frozen track");
        drive();
        const auto playFrozen = [&] {
            if (!command(ui::TransportMailbox::Command::Play, "transport.play")) return false;
            for (int block = 0; block != 16 && !doc->mailbox().playing(); ++block) {
                drive();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return doc->mailbox().playing();
        };
        const auto stopFrozen = [&] {
            const bool stopped = command(ui::TransportMailbox::Command::Stop, "transport.stop");
            drive();
            return stopped && !doc->mailbox().playing();
        };
        OpRequest removal;
        removal.opType = "track.delete";
        removal.payload = {{"id", 2}};
        removal.label = "Delete Track";
        check(doc->ops().submit(removal).ok && doc->synchronise() && !doc->view().current()->findTrack(2),
              "SC-684: a stopped song deletes its frozen track");
        const auto deletedHead = OpJournal(doc->store()).headSeq();
        if (playFrozen()) {
            const auto restored = doc->ops().undo();
            check(!restored.ok && restored.error == "Stop playback first." && !doc->view().current()->findTrack(2) &&
                      OpJournal(doc->store()).headSeq() == deletedHead && doc->synchronise(),
                  "SC-684: an Undo that brings a frozen track back while playing is refused before it is written");
        } else {
            check(false, "SC-684: play the song without its frozen track");
        }
        check(stopFrozen() && doc->ops().undo().ok && doc->synchronise() && stillFrozen(),
              "SC-684: after Stop, Undo brings the frozen track back");
        check(doc->ops().undo().ok && doc->synchronise() && !doc->view().current()->findTrack(2)->frozen,
              "one Undo gives back the original unfrozen track");
        const auto unfrozenHead = OpJournal(doc->store()).headSeq();
        if (playFrozen()) {
            const auto redone = doc->ops().redo();
            check(!redone.ok && redone.error == "Stop playback first." &&
                      !doc->view().current()->findTrack(2)->frozen &&
                      OpJournal(doc->store()).headSeq() == unfrozenHead && doc->synchronise(),
                  "SC-684: a Redo that freezes while playing is refused before it is written");
        } else {
            check(false, "SC-684: play the unfrozen track");
        }
        check(stopFrozen(), "stop the unfrozen track");
        // SC-684 (Undo History multi-step jumps while playing): jumping to a step, opening state,
        // or snapshot that crosses a freeze change is refused with "Stop playback first." before
        // modifying the project; jumping across non-frozen edits while playing still succeeds.
        {
            const auto beforeFreezeSnap = doc->takeSnapshot("Before Freeze", 1000, 0);
            const auto unfrozenTxn = doc->ops().nextUndo() ? doc->ops().nextUndo()->txnId : 0;
            check(beforeFreezeSnap.ok && unfrozenTxn != 0 && doc->ops().redo().ok && doc->synchronise() && stillFrozen(),
                  "SC-684 jump: capture pre-freeze snapshot and re-apply freeze while stopped");
            OpRequest editA;
            editA.opType = "mixer.setVolume";
            editA.payload = {{"id", 2}, {"db", -4.0}};
            editA.label = "Volume A";
            OpRequest editB;
            editB.opType = "track.rename";
            editB.payload = {{"id", 2}, {"name", "Frozen Lead"}};
            editB.label = "Rename B";
            check(doc->ops().submit(editA).ok && doc->synchronise(), "SC-684 jump: commit edit A over freeze");
            const auto afterAHead = OpJournal(doc->store()).headSeq();
            check(doc->ops().submit(editB).ok && doc->synchronise(), "SC-684 jump: commit edit B over freeze");
            const auto afterBHead = OpJournal(doc->store()).headSeq();
            const auto afterFreezeSnap = doc->takeSnapshot("After Freeze", 2000, 0);
            check(afterFreezeSnap.ok, "SC-684 jump: capture post-freeze snapshot");
            if (playFrozen()) {
                // Positive: jumping back across non-frozen edit B -> afterAHead while playing still succeeds.
                const auto safeBack = doc->ops().restoreHistoryHead(afterAHead, 3000);
                check(safeBack.ok && doc->synchronise() && stillFrozen() &&
                          OpJournal(doc->store()).headSeq() == afterAHead,
                      "SC-684 jump: Undo History step jump across non-frozen edits succeeds while playing");
                // Re-jump forward to afterBHead (also non-frozen).
                const auto safeFwd = doc->ops().restoreHistoryHead(afterBHead, 3100);
                check(safeFwd.ok && doc->synchronise() && stillFrozen() &&
                          OpJournal(doc->store()).headSeq() == afterBHead,
                      "SC-684 jump: Undo History forward jump across non-frozen edits succeeds while playing");
                // Negative 1: restoreHistoryHead back across the freeze -> refused before writing.
                const auto backStep = doc->ops().restoreHistoryHead(unfrozenHead, 3200);
                check(!backStep.ok && backStep.error == "Stop playback first." && stillFrozen() &&
                          OpJournal(doc->store()).headSeq() == afterBHead && doc->synchronise(),
                      "SC-684 jump: restoreHistoryHead across freeze while playing is refused before writing");
                // Negative 2: restore(txnId) back across the freeze -> refused with zero partial undo.
                const auto backTxn = doc->ops().restore(unfrozenTxn);
                check(!backTxn.ok && backTxn.error == "Stop playback first." && stillFrozen() &&
                          OpJournal(doc->store()).headSeq() == afterBHead && doc->synchronise(),
                      "SC-684 jump: restore(txnId) across freeze while playing is refused without partial undo");
                // Negative 3: restoreHistoryHead(std::nullopt) (opening/origin) across freeze -> refused.
                const auto toOrigin = doc->ops().restoreHistoryHead(std::nullopt, 3300);
                check(!toOrigin.ok && toOrigin.error == "Stop playback first." && stillFrozen() &&
                          OpJournal(doc->store()).headSeq() == afterBHead && doc->synchronise(),
                      "SC-684 jump: restoreHistoryHead(origin) across freeze while playing is refused");
                // Negative 4: revertSnapshot to pre-freeze snapshot -> refused before writing.
                const auto toPreSnap = doc->ops().revertSnapshot(beforeFreezeSnap.id, 3400);
                check(!toPreSnap.ok && toPreSnap.error == "Stop playback first." && stillFrozen() &&
                          OpJournal(doc->store()).headSeq() == afterBHead && doc->synchronise(),
                      "SC-684 jump: revertSnapshot across freeze while playing is refused before writing");
            } else {
                check(false, "SC-684 jump: play frozen track for multi-step jump checks");
            }
            check(stopFrozen(), "SC-684 jump: stop before reverting to pre-freeze state");
            // Stopped: jumping to pre-freeze snapshot succeeds cleanly.
            const auto stoppedPre = doc->ops().revertSnapshot(beforeFreezeSnap.id, 3500);
            check(stoppedPre.ok && doc->synchronise() && !doc->view().current()->findTrack(2)->frozen,
                  "SC-684 jump: after Stop, revertSnapshot restores pre-freeze state");
            // Negative 5: playing while unfrozen, forward jump/snapshot across freeze -> refused.
            if (playFrozen()) {
                const auto headBefore = OpJournal(doc->store()).headSeq();
                const auto fwdHead = doc->ops().restoreHistoryHead(afterBHead, 3600);
                const auto fwdSnap = doc->ops().revertSnapshot(afterFreezeSnap.id, 3700);
                check(!fwdHead.ok && fwdHead.error == "Stop playback first." &&
                          !fwdSnap.ok && fwdSnap.error == "Stop playback first." &&
                          !doc->view().current()->findTrack(2)->frozen &&
                          OpJournal(doc->store()).headSeq() == headBefore && doc->synchronise(),
                      "SC-684 jump: forward restoreHistoryHead and revertSnapshot across freeze while playing are refused");
            } else {
                check(false, "SC-684 jump: play unfrozen track for forward jump checks");
            }
            check(stopFrozen(), "SC-684 jump: stop after forward jump checks");
            // Leave history back at unfrozenHead so the rest of trackRenderLifecycle runs unchanged.
            check(doc->ops().restoreHistoryHead(unfrozenHead, 3800).ok && doc->synchronise() &&
                      !doc->view().current()->findTrack(2)->frozen,
                  "SC-684 jump: restore unfrozenHead for remaining lifecycle checks");
        }
        auto arm = OpRequest{};
        arm.opType = "session.setTrackArm";
        arm.payload = {{"id", 2}, {"armed", true}};
        check(doc->ops().submit(arm).ok && doc->synchronise() && doc->recordStates().at(2).armed &&
                  doc->ops().redo().ok && doc->synchronise() && doc->view().current()->findTrack(2)->frozen &&
                  !doc->recordStates().at(2).armed && !doc->ops().submit(arm).ok &&
                  doc->ops().undo().ok && doc->synchronise() && doc->recordStates().at(2).armed,
              "ADR-0269 d13: a manual Arm cannot stale Freeze redo and is suppressed while frozen");
        arm.payload["armed"] = false;
        check(doc->ops().submit(arm).ok && doc->synchronise() && !doc->recordStates().at(2).armed,
              "restore the unarmed source before the remaining Bounce checks");
    }

    for (auto bounce : {&ui::ProjectDocument::bounceTrackToNewTrack, &ui::ProjectDocument::bounceTrackInPlace}) {
        hostRequested.store(false, std::memory_order_release);
        const auto tracks = db.execAndGet("SELECT count(*) FROM tracks").getInt64();
        const auto media = db.execAndGet("SELECT count(*) FROM media_files").getInt64();
        if (!((*doc).*bounce)(2)) {
            check(false, ("start the stale Bounce test: " + doc->error()).c_str());
            continue;
        }
        check(hostPending(), "the background Bounce starts loading from its pin before the source edit");
        mute.payload["muted"] = true;
        check(doc->ops().submit(mute).ok, "the user can edit the track while its Bounce is running");
        const auto authored = OpJournal(doc->store()).headSeq();
        const auto rejected = finish();
        check(rejected && rejected->find("project changed") != std::string::npos &&
                  authored == OpJournal(doc->store()).headSeq() &&
                  tracks == db.execAndGet("SELECT count(*) FROM tracks").getInt64() &&
                  media == db.execAndGet("SELECT count(*) FROM media_files").getInt64(),
              "a stale Bounce publishes no track, file row or Undo step");
        mute.payload["muted"] = false;
        check(doc->ops().submit(mute).ok && doc->synchronise(), "restore the source after stale Bounce");
    }
    hostRequested.store(false, std::memory_order_release);
    const auto rawEditHead = OpJournal(doc->store()).headSeq();
    if (doc->bounceTrackToNewTrack(2)) {
        check(hostPending(), "the Bounce holds its pin before an external SQL edit");
        SQLite::Database external(media::pathUtf8(project), SQLite::OPEN_READWRITE);
        external.exec("UPDATE clips SET muted=1 WHERE track_id=2");
        check(OpJournal(doc->store()).headSeq() == rawEditHead,
              "an external raw edit changes the source without advancing its Undo head");
        const auto rejected = finish();
        check(rejected && rejected->find("project changed") != std::string::npos &&
                  OpJournal(doc->store()).headSeq() == rawEditHead &&
                  db.execAndGet("SELECT count(*) FROM tracks WHERE name='Source (Bounce)'").getInt() == 0,
              "a raw source edit from another connection invalidates the pinned Bounce");
        external.exec("UPDATE clips SET muted=0 WHERE track_id=2");
        check(doc->synchronise(), "restore the source after the external SQL edit");
    } else {
        check(false, ("start the raw edit test: " + doc->error()).c_str());
    }
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 2}, {"armed", true}};
    check(doc->ops().submit(arm).ok && doc->synchronise(), "stopped-only render: arm a valid recording target");
    const auto beforeBounce = OpJournal(doc->store()).headSeq();
    hostRequested.store(false, std::memory_order_release);
    check(doc->bounceTrackToNewTrack(2), "start Bounce to New Track in the background");
    const auto commandsRefused = [&] {
        using Command = ui::TransportMailbox::Command;
        const bool play = doc->mailbox().post(Command::Play);
        const bool resume = doc->mailbox().post(Command::Continue);
        const bool record = doc->startRecording(0, 1, false);
        const bool recordCommand = doc->mailbox().post(Command::Record);
        check(!play && !resume && !recordCommand && !doc->mailbox().desiredPlaying() && doc->mailbox().settled(),
              "stopped-only render: Play, Continue and the Record mailbox command do not enqueue");
        check(!record && !doc->recording() && !doc->landingTake() && doc->error().find("render") != std::string::npos,
              "stopped-only render: Record is refused before opening a take");
        if (record)
            doc->stopRecording();
    };
    check(hostPending() && doc->trackRenderRunning() && render::currentHeavyJob(),
          "stopped-only render: the Bounce waits for actual owner host work");
    commandsRefused();
    drive();
    check(!doc->mailbox().playing(), "stopped-only render: playback stays stopped with a held render");
    doc->cancelTrackRender();
    check(doc->trackRenderRunning() && render::currentHeavyJob(),
          "stopped-only render: a Cancel request keeps the gate during worker cleanup");
    commandsRefused();
    const auto cancelled = finish();
    check(cancelled && cancelled->find("cancelled") != std::string::npos &&
              OpJournal(doc->store()).headSeq() == beforeBounce && !render::currentHeavyJob(),
          "cancelling the Bounce leaves the project unchanged and releases the heavy-job slot");
    drive();
    check(!doc->mailbox().playing() && !doc->mailbox().desiredPlaying() && !doc->recording(),
          "stopped-only render: cancellation does not replay a rejected transport command");
    check(doc->mailbox().post(ui::TransportMailbox::Command::Play), "queue Play before a different job wins admission");
    auto other = render::tryStartHeavyJob("Different render", render::HeavyJobPlayback::stoppedOnly);
    drive();
    check(other && doc->mailbox().settled() && !doc->mailbox().desiredPlaying(),
          "a queued Play that loses admission is consumed without starting playback");
    other.reset();
    drive();
    check(!doc->mailbox().playing(), "the lost Play is never replayed when the job releases admission");
    arm.payload["armed"] = false;
    check(doc->ops().submit(arm).ok && doc->synchronise(), "stopped-only render: disarm the recording target");
    check(command(ui::TransportMailbox::Command::Continue, "transport.play"),
          "stopped-only render: submit a fresh Continue after cleanup");
    drive();
    check(doc->mailbox().playing(), "stopped-only render: the new Continue reaches the driver");
    check(command(ui::TransportMailbox::Command::Stop, "transport.stop"),
          "stopped-only render: stop again before successful Bounce checks");
    drive();
    if (doc->bounceTrackToNewTrack(2)) {
        const auto bounced = finish();
        check(bounced && *bounced == "Bounce to New Track complete." &&
                  db.execAndGet("SELECT count(*) FROM tracks WHERE name='Source (Bounce)'").getInt() == 1 &&
                  doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Bounce to New Track",
              "Bounce to New Track applies automatically as one step");
        if (bounced && *bounced == "Bounce to New Track complete.")
            check(doc->ops().undo().ok && doc->synchronise() &&
                      db.execAndGet("SELECT count(*) FROM tracks WHERE name='Source (Bounce)'").getInt() == 0,
                  "one Undo removes the Bounced track");
    } else {
        check(false, ("start a fresh Bounce to New Track: " + doc->error()).c_str());
    }
    if (doc->bounceTrackInPlace(2)) {
        const auto bounced = finish();
        check(bounced && *bounced == "Bounce Track in Place complete." &&
                  db.execAndGet("SELECT count(*) FROM clips WHERE track_id=2 AND name='Source (Bounce)'").getInt() == 1 &&
                  doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Bounce in Place",
              "Bounce Track in Place applies automatically as one step");
        if (bounced && *bounced == "Bounce Track in Place complete.")
            check(doc->ops().undo().ok && doc->synchronise() &&
                      std::ranges::any_of(doc->view().current()->findTrack(2)->clips, [clip](const auto &item) { return item->id == clip; }),
                  "one Undo restores the original clip in place");
    } else {
        check(false, ("start Bounce Track in Place: " + doc->error()).c_str());
    }
    doc->release();
}
void peakSpans() {
    media::MediaPeaks p;
    p.channels = 2;
    p.framesPerBin = 256;
    p.frames = 4 * 256;
    // Channel 0: an ordinary bin, one wholly above full scale, one wholly below it, a quiet one.
    // Channel 1 holds other values, so a wrong channel index shows.
    p.bins = {{-.5f, .5f}, {9.f, 9.f}, {1.4f, 1.8f}, {9.f, 9.f}, {-1.8f, -1.4f}, {9.f, 9.f}, {-.1f, .2f}, {9.f, 9.f}};
    const auto span = [&p](double from, double to) { return ui::peakSpan(p, from, to, 0); };
    const auto is = [](const std::optional<media::PeakBin> &got, float low, float high) {
        return got && got->minimum == low && got->maximum == high;
    };
    check(is(span(0., 256.), -.5f, .5f), "peak span: one whole bin is that bin");
    check(is(span(256., 512.), 1.4f, 1.8f), "peak span: a bin wholly above full scale keeps its own lower edge");
    check(is(span(512., 768.), -1.8f, -1.4f), "peak span: a bin wholly below full scale keeps its own upper edge");
    check(is(span(0., 768.), -1.8f, 1.8f), "peak span: several bins give the lowest and the highest of them");
    check(is(span(256.2, 256.7), 1.4f, 1.8f), "peak span: a span inside one frame answers with its bin");
    check(is(span(768.5, 768.6), -.1f, .2f), "peak span: the same in the last bin");
    check(is(span(800., 5000.), -.1f, .2f) && is(span(600., 5000.), -1.8f, .2f),
          "peak span: a span running past the file stops at its last bin");
    check(is(span(-100., 10.), -.5f, .5f), "peak span: a span that starts before the file begins at its first bin");
    check(!span(-512., -256.) && !span(-10., 0.), "peak span: a span that ends at or before the first frame holds nothing");
    check(!span(1024., 2000.) && !span(1e300, 2e300), "peak span: a span past the last bin holds nothing");
    check(!span(10., 10.) && !span(20., 10.), "peak span: an empty or backwards span holds nothing");
    const double nan = std::nan("");
    check(!span(nan, 10.) && !span(0., nan) && !span(nan, nan), "peak span: a span that is not a number holds nothing");
    check(!ui::peakSpan(p, 0., 256., 2), "peak span: a channel the file does not have holds nothing");
    check(is(ui::peakSpan(p, 0., 256., 1), 9.f, 9.f), "peak span: the second channel reads its own bins");
}

void waveformSourceOffsets(const std::filesystem::path &dir) {
    constexpr auto quarter = textproj::kPPQ;
    StoreError error{};
    auto store = Store::create(dir / "offsets.adi", error);
    check(store != nullptr, "a project for clip waveform source offsets");
    if (!store)
        return;
    auto &db = store->db();
    db.exec("INSERT INTO tempo_map(pos_ticks,bpm) SELECT 0,120 WHERE NOT EXISTS (SELECT 1 FROM tempo_map WHERE pos_ticks=0);"
            "INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Waveforms');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
            "VALUES(1,'waveform-source','source.wav','wav',48000,1,96100);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) "
            "VALUES(7,21,'audio',0,23063040),(8,21,'audio',34594560,23063040);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
            "VALUES(7,1,100,96000),(8,1,100,96000);");
    const std::array markers{WarpMarker{0, 0}, WarpMarker{12000, quarter}, WarpMarker{96000, 4 * quarter}};
    const auto warp = audio::writeWarpMap(markers, 96000);
    SQLite::Statement attachWarp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='beats',warp_markers=? WHERE clip_id=8");
    attachWarp.bind(1, warp.bytes.data(), static_cast<int>(warp.bytes.size()));
    attachWarp.exec();

    auto snapshot = engine::SnapshotBuilder::fromStore(*store, {}, false);
    const auto refresh = [&] { snapshot = engine::SnapshotBuilder::fromStore(*store, *snapshot, {}, false); };
    const auto firstFrameIs = [&](std::int64_t id, double expected) {
        const auto *track = snapshot->findTrack(21);
        if (!track)
            return false;
        const auto it = std::find_if(track->clips.begin(), track->clips.end(),
                                     [id](const auto &clip) { return clip->id == id; });
        if (it == track->clips.end() || !(*it)->audio)
            return false;
        const auto &clip = **it;
        const auto frame = ui::ClipSourceMap(clip, snapshot->tempo.get(), 48000).frameAt(clip.posTicks);
        return frame && std::abs(*frame - expected) < .01;
    };
    const auto split = [&](std::int64_t id, std::int64_t right, std::int64_t at) {
        const auto edit = clip_edit::prepareSplit(*store, id, right, {0, at}, 48000);
        return edit.ok && clip_edit::commitPrepared(*store, edit).ok;
    };
    const auto changeStart = [&](std::int64_t id) {
        OpRequest r;
        r.opType = "clip.setStartMarker";
        r.payload = {{"id", id}, {"ticks", quarter / 2}};
        return OpJournal(*store).commit(r).ok;
    };

    check(split(7, 9, quarter) && split(8, 10, 7 * quarter), "split an unwarped clip and a warped clip");
    refresh();
    check(firstFrameIs(7, 100) && firstFrameIs(9, 24100), "unwarped split draws the source at each piece's own start");
    check(firstFrameIs(8, 100) && firstFrameIs(10, 12100), "warped split goes through the source warp markers");
    db.exec("UPDATE tempo_map SET bpm=240 WHERE pos_ticks=0;");
    refresh();
    check(snapshot->tempo->bpmAt(0) == 240 && firstFrameIs(9, 24100),
          "an unwarped split's pinned source offset survives a tempo change");
    check(changeStart(7) && changeStart(8), "move Start on the two left pieces in place");
    refresh();
    check(firstFrameIs(7, 6100), "unwarped Start updates the waveform from the new tick offset");
    check(firstFrameIs(8, 6100), "warped Start updates the waveform within a marker interval");
}
void punchedWaveformBounds() {
    engine::TempoMap tempo;
    tempo.events.push_back({0, 120, 0});
    constexpr std::uint32_t rate = 48000;
    constexpr std::int64_t start = 64, end = 192;
    const auto inverseFirst = tempo.secondsToTicks(static_cast<double>(start) / rate);
    const auto inverseLast = tempo.secondsToTicks(static_cast<double>(end) / rate);
    // The ticks intentionally differ from the sample clock's inverse but still
    // round to the same device samples. The landed clip keeps the authored ticks.
    using Boundary = engine::RecordingPunchWindow::Boundary;
    engine::AudioRecordingPreview::PunchedPlacement punch{start, 32,
        {Boundary{start, inverseFirst - 1}, Boundary{end, inverseLast + 1}}};
    const auto early = ui::punchedPreviewRange(punch, 128, rate, tempo);
    check(early && early->startTicks == punch.window.in->tick && early->sourceStartFrame == 32 &&
              early->sourceEndFrame == 128,
          "SC-26: preview uses the exact authored Punch-In tick and skips trimmed source frames");
    punch.offsetSamples = -32;
    const auto late = ui::punchedPreviewRange(punch, 128, rate, tempo);
    check(late && late->endTicks == punch.window.out->tick && late->sourceStartFrame == 0 &&
              late->sourceEndFrame == 96,
          "SC-26: preview uses the exact authored Punch-Out tick and stops at the trimmed source end");
    punch.offsetSamples = 256;
    check(!ui::punchedPreviewRange(punch, 128, rate, tempo), "SC-26: a fully clipped preview draws no take");
    const auto kept = ui::punchedPreviewRange(punch, 128, rate, tempo, 0);
    check(kept && kept->startTicks == punch.window.in->tick && kept->endTicks == punch.window.out->tick &&
              kept->sourceStartFrame == 0 && kept->sourceEndFrame == 128,
          "SC-255: an armed monitored lane previews its own unshifted interval");
}
void recordedWaveformHandoff() {
    auto clip = std::make_shared<engine::ClipNode>();
    clip->id = 21;
    clip->audio.emplace();
    auto &audio = *clip->audio;
    audio.mediaId = 0;
    audio.mediaInfo = engine::AudioMediaIdentity{"recorded-hash", 48000, 2, 4};
    auto track = std::make_shared<engine::TrackNode>();
    track->id = 4;
    track->clips.push_back(clip);
    engine::Snapshot snapshot;
    snapshot.tracks.push_back(track);

    engine::AudioRecordingPreview preview;
    preview.peaks = {{}, 48000, 3, 4, 2,
                     {{-.2f, .4f}, {-.1f, .1f}, {-.3f, .5f}, {-.4f, .6f}, {-.1f, .1f}, {-.5f, .7f}}};
    preview.tracks.push_back({track->id, {2, 0}});
    const std::array clips{clip->id};
    const media::MediaPeaks filePeaks{"recorded-hash", 48000, 2, 4, 4, {{-.5f, .7f}, {-.4f, .6f}}};
    std::atomic<bool> allowBuild{false};
    std::atomic<std::int64_t> requestedMedia{-1};
    ui::WaveformCache waves([&](std::optional<std::int64_t> mediaId, const std::string &stateHash,
                                std::stop_token stop) -> media::PeakResult {
        while (!allowBuild.load() && !stop.stop_requested())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (stop.stop_requested())
            return {media::PeakProblem::cancelled, {}, {}};
        if (!mediaId || !stateHash.empty()) return {media::PeakProblem::invalidSource, {}, {}};
        requestedMedia.store(*mediaId);
        return {media::PeakProblem::none, {}, filePeaks};
    });
    waves.seedRecording(snapshot, clips, preview);
    waves.follow(snapshot, 1);
    const auto provisional = waves.peaks(audio);
    const std::vector<media::PeakBin> trackBins{{-.3f, .5f}, {-.2f, .4f}, {-.5f, .7f}, {-.4f, .6f}};
    check(provisional && provisional->finest().channels == 2 && provisional->finest().frames == 4 &&
              provisional->finest().framesPerBin == 2 && provisional->finest().bins == trackBins,
          "the landed clip immediately uses the recording's bins in track channel order");
    allowBuild.store(true);
    for (int waited = 0; waited < 5000 && !waves.idle(); ++waited)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto built = waves.peaks(audio);
    check(requestedMedia.load() == audio.mediaId && waves.builds() == 1 && built && built->finest() == filePeaks,
          "SC-291: media row 0 builds a file waveform to replace the provisional recording waveform");
    waves.seedRecording(snapshot, clips, preview);
    check(waves.peaks(audio) == built && waves.builds() == 1,
          "landing another reference preserves the decoded waveform");
}

void reversedWaveform() {
    constexpr auto quarter = textproj::kPPQ;
    engine::ClipNode clip;
    clip.posTicks = 4 * quarter;
    clip.audio.emplace();
    clip.audio->sourceStartFrames = 10;
    clip.audio->sourceLengthFrames = 96000;
    clip.audio->reverse = true;
    const auto frameIs = [&](std::int64_t tick, double expected) {
        const auto frame = ui::ClipSourceMap(clip, nullptr, 48000).frameAt(clip.posTicks + tick);
        return frame && std::abs(*frame - expected) < .01;
    };
    check(frameIs(0, 96009.) && frameIs(quarter, 72009.), "unwarped reverse draws the source window tail first");
    clip.contentOffsetNs = 500'000'000;
    check(frameIs(0, 72009.), "unwarped reverse reflects the physical clip offset as well as its position");
    clip.contentOffsetNs.reset();
    const std::array markers{WarpMarker{0, 0}, WarpMarker{12000, quarter}, WarpMarker{96000, 4 * quarter}};
    clip.audio->warpEnabled = true;
    clip.audio->warpMarkers = audio::writeWarpMap(markers, 96000).bytes;
    check(frameIs(0, 96009.) && frameIs(quarter, 68009.), "warped reverse mirrors time before interpolating the map");
    clip.contentOffsetTicks = quarter;
    check(frameIs(0, 68009.) && ui::warpedWaveformFrame(markers, static_cast<double>(quarter), true) == 68000.,
          "arrangement offsets and the Sample Editor's source ruler agree on reverse Warp position");
}

void waveformLoopRepeats(const std::filesystem::path &dir) {
    constexpr auto beat = textproj::kPPQ;
    StoreError error{};
    auto store = Store::create(dir / "loop-waveforms.adi", error);
    check(store != nullptr, "a project for loop repeat waveforms");
    if (!store)
        return;
    auto &db = store->db();
    db.exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Loops');"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
            "VALUES(1,'loop-waveforms','source.wav','wav',48000,1,96100);"
            "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled,loop_start_ticks,loop_len_ticks) "
            "VALUES(7,21,'audio',0,46126080,1,5765760,5765760),(8,21,'audio',0,46126080,1,2882880,5765760);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) "
            "VALUES(7,1,100,96000),(8,1,100,96000);"
            "INSERT INTO clip_playback_details(clip_id,loop_begin_ns,loop_end_ns) VALUES(8,250000000,750000000);"
            "DELETE FROM tempo_map; INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120),(17297280,60);");
    const std::array markers{WarpMarker{0, 0}, WarpMarker{96000, 4 * beat}};
    const auto warp = audio::writeWarpMap(markers, 96000);
    SQLite::Statement attachWarp(db, "UPDATE audio_clips SET warp_enabled=1,warp_mode='beats',warp_markers=? WHERE clip_id=7");
    attachWarp.bind(1, warp.bytes.data(), static_cast<int>(warp.bytes.size()));
    attachWarp.exec();
    auto snapshot = engine::SnapshotBuilder::fromStore(*store, {}, false);
    const auto frameIs = [&](std::int64_t id, std::int64_t at, double expected) {
        const auto *track = snapshot->findTrack(21);
        if (!track)
            return false;
        for (const auto &clip : track->clips)
            if (clip->id == id && clip->audio) {
                const auto frame = ui::ClipSourceMap(*clip, snapshot->tempo.get(), 48000).frameAt(at);
                return frame && std::abs(*frame - expected) < .01;
            }
        return false;
    };
    check(frameIs(7, 0, 100) && frameIs(7, beat, 24100), "the initial material plays into the loop");
    check(frameIs(7, 2 * beat, 24100) && frameIs(7, 5 * beat / 2, 36100),
          "the warped waveform repeats the loop's own source region");
    check(frameIs(7, 7 * beat / 2, 24100), "a tempo change after the first repeat follows playback's rendered loop clock");
    check(frameIs(8, 5 * beat / 2, 12100), "the legacy unwarped waveform repeats its physical loop bounds");
    if (const auto *track = snapshot->findTrack(21); track && !track->clips.empty() && track->clips.front()->audio) {
        const auto &clip = *track->clips.front();
        const ui::ClipSourceMap map(clip, snapshot->tempo.get(), 48000);
        const auto seam = map.framesAcross(7 * beat / 4, 9 * beat / 4);
        const auto near = [](double a, double b) { return std::abs(a - b) < .01; };
        check(seam.repeats && near(seam.first.from, 42100) && near(seam.first.to, 48100) &&
                  near(seam.second.from, 24100) && near(seam.second.to, 30100),
              "the boundary pixel reads only the source tail and head it plays and marks the repeat");
        check(!map.framesAcross(3 * beat / 2, 7 * beat / 4).repeats,
              "pixels away from a loop boundary have no repeat mark");
    } else {
        check(false, "find waveform source ranges in the arrangement snapshot");
    }
    db.exec("UPDATE clips SET content_offset_ticks=20180160,pos_ticks=20180160 WHERE id=7");
    snapshot = engine::SnapshotBuilder::fromStore(*store, *snapshot, {}, false);
    check(frameIs(7, 7 * beat / 2, 24100), "the first pixel of a clip split at a repeat keeps its loop source position");
    db.exec("UPDATE audio_clips SET reverse=1 WHERE clip_id=7");
    snapshot = engine::SnapshotBuilder::fromStore(*store, *snapshot, {}, false);
    check(frameIs(7, 7 * beat / 2, 72099), "reversing a repeat reflects its source frame inside the file window");
    db.exec("UPDATE clip_playback_details SET loop_end_ns=3000000000 WHERE clip_id=8;"
            "UPDATE clips SET content_offset_ticks=46126080 WHERE id=8");
    snapshot = engine::SnapshotBuilder::fromStore(*store, *snapshot, {}, false);
    check(frameIs(8, 0, 100), "an invalid legacy loop draws the one-shot playback fallback at source zero");
}

// PD06-SAVEAS-GUARD: Save As during Record, or while a take's placement is pending, lands the take in
// the file it was recorded in first, as one undo step, and then switches; the saved file holds it.
void saveAsKeepsTheTake(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "guard.adi", true, {}, error);
    check(doc != nullptr, "a project to record into");
    if (!doc)
        return;
    doc->prepare(48000, 64);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    check(doc->ops().submit(arm).ok && doc->synchronise(), "3 Audio armed");
    std::array<float, 64> in{}, l{}, r{};
    const float *inputs[]{in.data()};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    std::int64_t stream = 0;
    const auto block = [&] {
        for (int i = 0; i < 64; ++i)
            in[static_cast<std::size_t>(i)] = static_cast<float>((stream + i) % 13) / 32.f - .2f;
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
    };
    const auto clipsIn = [](const std::filesystem::path &file) {
        SQLite::Database db(file.string(), SQLite::OPEN_READONLY);
        return db.execAndGet("SELECT count(*) FROM clips WHERE track_id = 4").getInt();
    };
    const auto clipsBefore = doc->store().db().execAndGet("SELECT count(*) FROM clips WHERE track_id = 4").getInt();
    // 1. During Record, the device still calling back on its own thread, as the app's does.
    check(doc->startRecording(0, 1, false) && doc->recording(), "Record");
    for (int b = 0; b < 16; ++b)
        block();
    std::atomic<bool> running{true};
    std::thread callback([&] {
        while (running.load()) {
            block();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    const auto first = dir / "guard-as.adi";
    using SaveKind = ui::ProjectDocument::SaveKind;
    using SavePhase = ui::ProjectDocument::SaveProgress::Phase;
    const bool requested = doc->startSave(first, SaveKind::as);
    auto progress = doc->saveProgress();
    check(requested && progress && progress->phase == SavePhase::waitingForRecording &&
              !doc->recording() && doc->landingTake(),
          "Save As returns while the take is still landing");
    for (int tick = 0; progress && tick < 5000 && progress->phase < SavePhase::succeeded; ++tick) {
        doc->tick(tick);
        progress = doc->saveProgress();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool saved = progress && progress->phase == SavePhase::succeeded && progress->switched;
    doc->clearSave();
    running = false;
    callback.join();
    const auto landed = doc->takeLanded();
    check(saved && !doc->recording() && !doc->landingTake() && landed && landed->ok && landed->clips.size() == 1,
          "Save As during Record stops it, lands the take, then saves");
    check(doc->store().path() == first && clipsIn(first) == clipsBefore + 1 && clipsIn(dir / "guard.adi") == clipsBefore + 1 &&
              doc->ops().nextUndo() && doc->ops().nextUndo()->label == "Record Audio" &&
              doc->warning().find("Recording stopped") != std::string::npos,
          "the take is one undo step in the file it was recorded in, and in the saved file; the Status Bar says so");
    // 2. While the take's placement is pending: stopped, the device gone, the take not yet landed. A
    // project of its own, so the clip counts start where the first one's did (a take recorded after
    // a Save As is `recordAfterSaveAs`).
    doc.reset();
    doc = ui::ProjectDocument::open(dir / "pending.adi", true, {}, error);
    check(doc != nullptr, "a second project to record into");
    if (!doc)
        return;
    doc->prepare(48000, 64);
    check(doc->ops().submit(arm).ok && doc->synchronise(), "3 Audio armed there");
    check(doc->startRecording(0, 1, false), "Record again");
    for (int b = 0; b < 16; ++b)
        block();
    doc->stopRecording();
    doc->release();
    for (int i = 0; i < 5000 && doc->session().recording().pending(); ++i) {
        doc->tick(i);
        if (doc->session().recording().pending())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(!doc->session().recording().pending() && doc->landingTake(),
          "the recorder finished and the take's publication is pending");
    const auto second = dir / "pending-as.adi";
    check(doc->saveAs(second) && !doc->landingTake() && clipsIn(second) == clipsBefore + 1 &&
              clipsIn(dir / "pending.adi") == clipsBefore + 1 && doc->warning().find("Recording stopped") == std::string::npos,
          "Save As with the take pending lands it first, in the file it was recorded in, then saves");
    const auto again = doc->takeLanded();
    check(again && again->ok && again->clips.size() == 1 && doc->ops().nextUndo() &&
              doc->ops().nextUndo()->label == "Record Audio",
          "as one undo step");
    // 3. Save As during a Record that recorded nothing (the device gone before a block): no take is kept, and
    // Save As does not say one was.
    doc->prepare(48000, 64);
    check(doc->startRecording(0, 1, false), "Record once more");
    doc->release();
    const auto third = dir / "nothing-as.adi";
    const bool savedThird = doc->saveAs(third);
    const auto dropped = doc->takeLanded();
    check(savedThird && dropped && !dropped->ok && dropped->message.find("not kept") != std::string::npos &&
              doc->warning().find("its take kept") == std::string::npos && clipsIn(third) == clipsBefore + 1,
          "Save As after a Record with nothing recorded: the take is not kept, says so, and Save As does not claim it");
}
// walk-A A18: a take recorded after Save As lands in the saved file. The session stamped every
// capture with the file it loaded, so each take after a Save As was refused as "a different project"
// and its audio removed.
void sharedStorageWarning(const std::filesystem::path &dir) {
    const auto sync = dir / "sync";
    std::filesystem::create_directory(sync);
    const test::ScopedOneDrive oneDrive(sync);
    const auto mentionsSharedStorage = [](const ui::ProjectDocument &doc) {
        return doc.warning().find("synced or network folder") != std::string::npos;
    };

    std::string error;
    const auto saved = sync / "saved.adi";
    auto doc = ui::ProjectDocument::open(dir / "local.adi", true, {}, error);
    check(doc != nullptr && !mentionsSharedStorage(*doc), "local project opens without a shared storage warning");
    if (!doc) return;
    check(doc->startSave(saved, ui::ProjectDocument::SaveKind::as), "start the window's Save As into a sync folder");
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    auto progress = doc->saveProgress();
    while (progress && progress->phase != Phase::succeeded && progress->phase != Phase::failed &&
           progress->phase != Phase::cancelled && std::chrono::steady_clock::now() < deadline) {
        doc->advanceSave();
        progress = doc->saveProgress();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(progress && progress->phase == Phase::succeeded && mentionsSharedStorage(*doc),
          "the window's Save As into a sync folder warns");
    doc.reset();
    doc = ui::ProjectDocument::open(saved, false, {}, error);
    check(doc != nullptr && mentionsSharedStorage(*doc), "opening a project in a sync folder warns");
    if (!doc) return;
    check(doc->saveAs(dir / "moved-local.adi") && !mentionsSharedStorage(*doc),
          "Save As to local storage clears the shared storage warning");

    const auto made = ui::ProjectDocument::open(sync / "new.adi", true, {}, error);
    check(made != nullptr && mentionsSharedStorage(*made), "creating a project in a sync folder warns");
}

void recordAfterSaveAs(const std::filesystem::path &dir) {
    std::string error;
    auto doc = ui::ProjectDocument::open(dir / "untitled.adi", true, {}, error);
    check(doc != nullptr, "an untitled project");
    if (!doc)
        return;
    doc->prepare(48000, 64);
    std::filesystem::create_directories(dir / "elsewhere");
    const auto saved = dir / "elsewhere" / "walk2.adi";
    check(doc->saveAs(saved) && doc->store().path() == saved && doc->name() == "walk2",
          "Save As to another folder: the document is walk2 there");
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    check(doc->ops().submit(arm).ok && doc->synchronise(), "3 Audio armed in the saved file");
    const auto clipsIn = [](const std::filesystem::path &file) {
        SQLite::Database db(file.string(), SQLite::OPEN_READONLY);
        return db.execAndGet("SELECT count(*) FROM clips WHERE track_id = 4").getInt();
    };
    const auto before = clipsIn(saved);
    check(doc->startRecording(0, 1, false) && doc->recording(), "Record after Save As");
    std::array<float, 64> in{}, l{}, r{};
    const float *inputs[]{in.data()};
    float *outputs[]{l.data(), r.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    std::int64_t stream = 0;
    for (int b = 0; b < 32; ++b) {
        for (int i = 0; i < 64; ++i)
            in[static_cast<std::size_t>(i)] = static_cast<float>((stream + i) % 11) / 32.f - .15f;
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
    }
    doc->stopRecording();
    std::optional<ui::ProjectDocument::TakeLanded> landed;
    for (int i = 0; i < 5000 && !landed; ++i) {
        io.streamTimeSamples = stream;
        doc->process(io);
        stream += 64;
        doc->tick(i);
        landed = doc->takeLanded();
        if (!landed)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (landed && !landed->ok)
        std::printf("take after Save As: %s\n", landed->message.c_str());
    check(landed && landed->ok && landed->clips.size() == 1 && landed->message == "Recorded one take.",
          "the take recorded after Save As lands");
    check(clipsIn(saved) == before + 1 && clipsIn(dir / "untitled.adi") == before && doc->ops().nextUndo() &&
              doc->ops().nextUndo()->label == "Record Audio",
          "as one Record Audio step in the saved file, the file it was saved from untouched");
    doc->release();
}
void defaultProjectTemplate(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    const auto templateFolder = dir / "Templates";
    const auto staging = dir / "Untitled";
    const auto savedFolder = dir / "Arrangement";
    fs::create_directory(templateFolder);
    fs::create_directory(staging);
    fs::create_directory(savedFolder);
    const auto templatePath = templateFolder / "Default.adi";
    const auto untitled = staging / "Untitled.adi";
    const auto sample = templateFolder / "Template sample.wav";
    {
        std::array<float, 1024> samples{};
        samples.fill(.125f);
        audio::WavWriter writer(sample, 48000, 1, audio::WavFormat::Float32);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
        writer.close();
    }
    constexpr std::int64_t audioTrack = 4;
    const auto uuid = [](Store &store) {
        return store.db().execAndGet("SELECT value FROM adi_meta WHERE key='project_uuid'").getString();
    };
    const auto projectName = [](Store &store) {
        return store.db().execAndGet("SELECT name FROM project WHERE id=1").getString();
    };
    const auto resolvedSample = [&](Store &store) {
        const auto id = store.db().execAndGet("SELECT media_id FROM audio_clips").getInt64();
        std::string problem;
        const auto resolved = media::resolveMedia(media::projectFolder(store), media::mediaRow(store.db(), id), problem);
        return !resolved.empty() && fs::equivalent(resolved, sample);
    };
    const auto renameTrack = [audioTrack](ui::ProjectDocument &doc, const char *name) {
        OpRequest rename;
        rename.opType = "track.rename";
        rename.payload = {{"id", audioTrack}, {"name", name}};
        return doc.ops().submit(rename).ok && doc.synchronise();
    };
    const auto trackName = [](ui::ProjectDocument &doc) {
        return doc.view().current()->findTrack(audioTrack)->name;
    };
    std::string problem;
    auto source = ui::ProjectDocument::open(templatePath, true, {}, problem);
    check(source != nullptr, "a saved project can be selected as the default template");
    if (!source)
        return;
    OpRequest renameProject;
    renameProject.opType = "project.setName";
    renameProject.payload = {{"name", "My Template"}};
    auto job = source->materialJob(media::pathUtf8(sample), audioTrack, 0, {}, 7);
    auto prepared = ui::ProjectDocument::prepareMaterial(job);
    const bool haveTemplate = source->commitMaterial(prepared, job) != 0 &&
        source->ops().submit(renameProject).ok && renameTrack(*source, "Template audio");
    check(haveTemplate, "the default template has its own track layout, imported media and Undo history");
    if (!haveTemplate)
        return;
    const auto sourceUuid = uuid(source->store());
    const auto sourceOps = OpJournal(source->store()).count();
    const auto userTemplate = templateFolder / "Writing.adi";
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    const bool started = source->startSave(userTemplate, ui::ProjectDocument::SaveKind::projectTemplate);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    auto saving = source->saveProgress();
    while (saving && saving->phase != Phase::succeeded && saving->phase != Phase::failed &&
           saving->phase != Phase::cancelled && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        source->advanceSave();
        saving = source->saveProgress();
    }
    check(started && saving && saving->phase == Phase::succeeded && source->store().path() == templatePath &&
              uuid(source->store()) == sourceUuid && OpJournal(source->store()).count() == sourceOps,
          "SC-161: the save worker leaves the current song and Undo intact");
    source->clearSave();
    StoreError templateStatus{};
    auto stored = Store::open(userTemplate, templateStatus, true);
    check(stored && stored->db().execAndGet("SELECT value FROM adi_meta WHERE key='project_template'").getString() == "1" &&
              resolvedSample(*stored), "SC-161: the published template is marked and its media resolves");

    auto doc = ui::ProjectDocument::open(untitled, true, {}, problem, nullptr, templatePath);
    check(doc != nullptr, "New opens an independent song from the configured template");
    if (!doc) {
        std::printf("Template open: %s\n", problem.c_str());
        return;
    }
    const auto untitledUuid = uuid(doc->store());
    check(untitledUuid != sourceUuid && doc->name() == "Untitled" && projectName(doc->store()) == "Untitled" &&
              trackName(*doc) == "Template audio" && resolvedSample(doc->store()) && !doc->ops().canUndo(),
          "New keeps the template state and media but starts with a distinct identity and fresh Undo history");
    check(renameTrack(*doc, "Arrangement audio") && doc->ops().undo().ok && doc->synchronise() &&
              trackName(*doc) == "Template audio" && !doc->ops().canUndo(),
          "Undo in the new song returns to the template state");

    const auto saved = savedFolder / "Arrangement.adi";
    const bool firstSave = doc->saveAs(saved, true);
    check(firstSave && doc->name() == "Arrangement" && uuid(doc->store()) == untitledUuid &&
              resolvedSample(doc->store()) && !fs::exists(untitled),
          "First Save As names the new song, keeps its media linked and retires the provisional file");
    check(projectName(source->store()) == "My Template" && uuid(source->store()) == sourceUuid &&
              trackName(*source) == "Template audio" && resolvedSample(source->store()) &&
              OpJournal(source->store()).count() == sourceOps && source->ops().canUndo(),
          "opening and saving a new song leaves the template itself untouched");

    fs::create_directory(staging);
    auto untouched = ui::ProjectDocument::open(untitled, true, {}, problem, nullptr, templatePath);
    std::error_code identityError;
    const auto identity = untouched ? media::readFileIdentity(untitled, identityError) : std::nullopt;
    untouched.reset();
    check(identity && discardUntouchedProject(untitled, *identity),
          "closing an untouched song made from a template can discard its provisional file");

    auto fallback = ui::ProjectDocument::open(dir / "Fallback.adi", true, {}, problem, nullptr,
                                               templateFolder / "Missing.adi");
    check(fallback && problem.find("built-in layout") != std::string::npos &&
              fallback->view().current()->tracks.size() == 5 && trackName(*fallback) == "# Audio",
          "an unavailable default template opens the shipped layout with a notice");
}

void defaultTemplateGraphFailure(const std::filesystem::path &dir) {
    const auto templatePath = dir / "Unusable.adi";
    const auto untitled = dir / "Untitled.adi";
    StoreError status{};
    {
        auto source = Store::createNewProject(templatePath, status);
        check(source != nullptr, "a template file for a late graph failure");
        if (!source)
            return;
        source->db().exec("UPDATE project SET sample_rate=32000 WHERE id=1;");
    }
    using Phase = ui::ProjectDocument::OpenJob::Phase;
    auto job = ui::ProjectDocument::startOpen(untitled, true, {}, nullptr, templatePath);
    job->advance();
    check(job->phase() == Phase::buildingGraph && std::filesystem::exists(untitled),
          "the default template copy succeeds before its audio graph is rejected");
    job->advance();
    check(job->phase() == Phase::preparing && !std::filesystem::exists(untitled),
          "a failed template graph releases and removes the provisional copy before retrying New");
    job->advance();
    job->advance();
    const auto recovered = job->takeDocument();
    check(recovered && recovered->store().path() == untitled && recovered->view().current()->sampleRate == 44100 &&
              recovered->view().current()->tracks.size() == 5 && !recovered->ops().canUndo() &&
              job->error().find("built-in layout") != std::string::npos,
          "the same New request opens the built-in song and explains the template failure");
    const auto original = Store::open(templatePath, status, true);
    check(original && original->db().execAndGet("SELECT sample_rate FROM project WHERE id=1").getInt() == 32000,
          "late fallback leaves the source template in place");
}

void firstSaveMovesTheTake(const std::filesystem::path &dir, bool replace = false) {
    namespace fs = std::filesystem;
    auto staging = dir / "Untitled";
#if defined(_WIN32)
    // SQLite keeps the spelling used to open the file. Windows canonical paths use the on-disk spelling.
    fs::create_directory(dir / "First Save Path");
    staging = dir / "first save path" / "Untitled";
#endif
    fs::create_directory(staging);
    const auto source = staging / "Untitled.adi";
    std::string error;
    auto doc = ui::ProjectDocument::open(source, true, {}, error);
    check(doc != nullptr, "first save starts with an unnamed project");
    if (!doc)
        return;

    doc->prepare(48000, 64);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 4}, {"armed", true}};
    check(doc->ops().submit(arm).ok && doc->synchronise(), "first-save fixture arms its audio track");
    if (!doc->startRecording(0, 1, false)) {
        check(false, "first-save fixture records");
        return;
    }
    std::array<float, 64> in{}, left{}, right{};
    in.fill(0.25f);
    const float *inputs[]{in.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = inputs;
    io.numIn = 1;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    for (int block = 0; block < 16; ++block) {
        io.streamTimeSamples = block * 64;
        doc->process(io);
    }
    doc->release();
    check(doc->settleRecording(), "the unnamed project's recording lands");
    const auto take = doc->takeLanded();
    check(take && take->ok, "the unnamed project has a recorded clip");
    if (!take || !take->ok)
        return;
    const auto id = doc->store().db().execAndGet("SELECT id FROM media_files").getInt64();
    const auto mediaPath = [&] {
        return media::resolveMedia(media::projectFolder(doc->store()), media::mediaRow(doc->store().db(), id), error);
    };
    const auto originalAudio = mediaPath();
    check(!originalAudio.empty(), "the take resolves in unnamed staging");
    if (originalAudio.empty())
        return;

    const auto nested = staging / "Nested";
    fs::create_directory(nested);
    const auto nestedProject = nested / "Nested.adi";
    const bool acceptedNested = doc->saveAs(nestedProject, true);
    check(!acceptedNested && doc->error().find("outside the temporary project folder") != std::string::npos &&
              fs::exists(source) && fs::is_empty(nested),
          "first save refuses a destination inside its temporary folder through an alias");
    if (acceptedNested)
        return;
    fs::remove(nested);

    const auto occupied = dir / "Occupied.adi";
    fs::create_directory(occupied);
    check(!doc->saveAs(occupied, true) && doc->store().path() == source && fs::exists(source) &&
              !originalAudio.empty() && fs::is_regular_file(originalAudio),
          "a refused first save retains the original project and its recording");

    const auto destination = dir / "Song";
    fs::create_directory(destination);
    const auto named = destination / "Song.adi";
    const auto relativeAudio = fs::weakly_canonical(originalAudio).lexically_relative(fs::canonical(staging));
    const bool relativeTake = !relativeAudio.empty() && !relativeAudio.is_absolute() && *relativeAudio.begin() != "..";
    check(relativeTake, "the replacement fixture writes a separate destination take");
    if (!relativeTake)
        return;
    const auto existingAudio = destination / relativeAudio;
    std::optional<media::FileIdentity> replacementIdentity;
    if (replace) {
        StoreError openError{};
        auto existing = Store::createNewProject(named, openError);
        check(existing && existing->close(), "the first-save replacement fixture is a closed project");
        if (!existing)
            return;
        existing.reset();
        fs::create_directories(existingAudio.parent_path());
        std::ofstream(existingAudio) << "An existing take in the destination folder";
        std::error_code identityError;
        replacementIdentity = media::readFileIdentity(named, identityError);
        const auto wrongIdentity = media::readFileIdentity(source, identityError);
        check(replacementIdentity && wrongIdentity, "identify both projects in the replacement fixture");
        if (!replacementIdentity || !wrongIdentity)
            return;
        check(!doc->saveAs(named, true) && fs::exists(originalAudio),
              "a named destination keeps the first save pending until replacement is confirmed");
        check(!doc->saveAs(named, true, StoreFileCollision::ReplaceConfirmed, &*wrongIdentity) &&
                  doc->store().path() == source && fs::exists(originalAudio) &&
                  media::readFileIdentity(named, identityError) == replacementIdentity &&
                  std::distance(fs::directory_iterator(existingAudio.parent_path()), fs::directory_iterator{}) == 1,
              "a stale confirmation leaves both projects and their media in place");
    }
    const auto existingHash = replace ? media::blake3File(existingAudio).hex : std::string{};
    bool saved = false;
    if (replacementIdentity) {
        saved = doc->saveAs(named, true, StoreFileCollision::ReplaceConfirmed, &*replacementIdentity);
    } else {
        using SaveKind = ui::ProjectDocument::SaveKind;
        using SavePhase = ui::ProjectDocument::SaveProgress::Phase;
        using namespace std::chrono_literals;
        if (doc->startSave(named, SaveKind::firstSave)) {
            // A guard against a hang, not a claim about speed: 30 s as in saveWhileTheWindowIsUsed. The 5 s it
            // had ran out on a build PC shared by eight checks while the save was still running, with no
            // failure reported (the test was wrong to time it; the save itself never failed).
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            do {
                doc->advanceSave();
                const auto progress = doc->saveProgress();
                if (!progress || progress->phase == SavePhase::failed || progress->phase == SavePhase::cancelled)
                    break;
                saved = progress->phase == SavePhase::succeeded && progress->switched;
                if (saved)
                    break;
                std::this_thread::sleep_for(1ms);
            } while (std::chrono::steady_clock::now() < deadline);
        }
        doc->clearSave();
    }
    check(saved && doc->name() == "Song" && doc->store().path() == named,
          "first save names the active project");
    if (!saved) {
        std::printf("first save: %s\n", doc->error().c_str());
        return;
    }
    const auto newAudio = mediaPath();
    const auto localAudio = newAudio.lexically_relative(media::projectFolder(doc->store()));
    check(!newAudio.empty() && newAudio != originalAudio && localAudio.parent_path() == relativeAudio.parent_path() &&
              (replace ? localAudio != relativeAudio : localAudio == relativeAudio),
          "first save keeps the take in the destination's media folder");
    if (replace)
        check(!existingHash.empty() && media::blake3File(existingAudio).hex == existingHash,
              "a first-save replacement leaves the other recording at the conflicting name intact");
    const auto undoStep = doc->ops().nextUndo();
    check(undoStep && undoStep->label == "Record Audio", "first save preserves the recording's undo step");
    const bool undone = doc->ops().undo().ok && doc->synchronise();
    check(undone, "the relocated project's recording can be undone");
    const bool redone = undone && doc->ops().redo().ok && doc->synchronise();
    check(redone && mediaPath() == newAudio, "redo restores the recording at its relocated path");
    check(doc->takeSnapshot("First snapshot", 1, 0).ok,
          "after naming, the project can take a snapshot");
    doc.reset();
    check(!fs::exists(source) && !fs::exists(staging) && fs::is_regular_file(newAudio),
          "the closed named project retains the take and leaves no unnamed copy");
    if (!redone)
        return;

    StoreError openError{};
    const auto reopened = Store::open(named, openError, true);
    engine::Session playback;
    engine::SessionSpec spec;
    spec.sampleRate = 48000;
    spec.maxFrames = 64;
    const bool loaded = reopened && playback.load(*reopened, {}, spec);
    check(loaded, "the named project reopens for playback");
    if (!loaded)
        return;
    playback.transport().locate(0);
    playback.transport().play();
    auto *clips = playback.clips();
    check(clips && clips->prime(), "the relocated take's audio is ready");
    io.in = nullptr;
    io.numIn = 0;
    io.streamTimeSamples = 0;
    left.fill(0);
    right.fill(0);
    playback.process(io);
    const auto renderedTake = [](float sample) { return std::abs(sample - 0.25f) < 0.01f; };
    check(std::all_of(left.begin(), left.end(), renderedTake) && std::all_of(right.begin(), right.end(), renderedTake),
          "the reopened, redone clip plays the recorded PCM with no audio input");
}
void projectBackupSchedule() {
    backup::Schedule schedule;
    const backup::Schedule::Clock::time_point opened;
    const backup::Schedule::Revision initial{3, 1}, localEdit{4, 1}, externalEdit{4, 2};
    const auto interval = backup::Schedule::interval;

    check(!schedule.due(opened), "backup scheduling starts disabled");
    schedule.arm(opened, true);
    check(schedule.due(opened) && schedule.claim(opened, initial), "opening an existing song is due immediately");
    schedule.recordSuccess(initial);
    check(!schedule.due(opened + interval - std::chrono::seconds(1)),
          "a scheduled backup waits for its interval");
    check(!schedule.claim(opened + interval, initial), "an unchanged song skips its scheduled copy");
    check(schedule.claim(opened + 2 * interval, localEdit), "a local change is backed up on schedule");
    check(schedule.claim(opened + 3 * interval, localEdit), "a failed backup can retry at the next interval");
    schedule.recordSuccess(localEdit);
    check(schedule.claim(opened + 4 * interval, externalEdit), "an external data version change is backed up");
    schedule.recordSuccess(externalEdit);

    schedule.arm(opened + 5 * interval, true);
    check(schedule.claim(opened + 5 * interval, externalEdit), "a saved destination gets its own initial backup");
    schedule.arm(opened + 6 * interval, false);
    check(!schedule.claim(opened + 7 * interval, externalEdit), "an ineligible project stays out of the schedule");
}

// The review of saving (N3 of the review of the three reviews): the schedule's revision was SQLite's count of
// changes, which a selection, Play or Stop also moves, so an hour of listening and clicking wrote six
// backups of one unchanged song and pushed distinct ones to the Recycle Bin.
void projectBackupRevision(const std::filesystem::path &dir) {
    StoreError error{};
    auto store = Store::create(dir / "Revision.adi", error);
    if (!store) {
        check(false, "backup revision: create a project");
        return;
    }
    auto &db = store->db();
    const auto commit = [&](const char *type, Payload payload) {
        OpRequest request;
        request.opType = type;
        request.payload = std::move(payload);
        return OpJournal(*store).commit(request).ok;
    };
    const auto opened = backup::revisionOf(db);
    db.exec("INSERT INTO session_state(key,value) VALUES('selection','{\"track\":1}') "
            "ON CONFLICT DO UPDATE SET value=excluded.value");
    check(backup::revisionOf(db) == opened, "backup revision: a selection change is not an edit");
    check(commit("transport.play", Payload::object()) && commit("transport.stop", Payload::object()) &&
              backup::revisionOf(db) == opened,
          "backup revision: Play and Stop are not edits");
    check(commit("project.setName", {{"name", "Renamed"}}), "backup revision: rename the project");
    const auto edited = backup::revisionOf(db);
    check(!(edited == opened), "backup revision: an edit is a new revision");
    History history(*store);
    check(history.undo().ok && !(backup::revisionOf(db) == edited), "backup revision: Undo is a new revision");
    check(history.redo().ok && backup::revisionOf(db) == edited,
          "backup revision: Redo comes back to the revision already backed up");
}

void firstSavePreservesLaterSourceEdits(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    const auto staging = dir / "Untitled";
    const auto song = dir / "Song";
    fs::create_directory(staging);
    fs::create_directory(song);
    const auto unnamed = staging / "Untitled.adi";
    StoreError error{};
    auto active = Store::create(unnamed, error);
    auto other = Store::open(unnamed, error);
    check(active && other, "first-save cleanup has an independent source writer");
    if (!active || !other)
        return;
    const auto named = song / "Song.adi";
    const auto result = active->saveUntitledAs(named);
    check(result.ok && active->path() == named && fs::exists(unnamed),
          "first save publishes the destination while the source writer's lease protects the original");
    if (!result.ok)
        return;
    OpRequest late;
    late.opType = "project.setName";
    late.payload = {{"name", "A later source edit"}};
    check(OpJournal(*other).commit(late).ok && other->close(), "the other writer commits and closes before cleanup");
    other.reset();
    active->finishUntitledSave();
    auto original = Store::open(unnamed, error, true);
    check(original && original->db().execAndGet("SELECT name FROM project").getString() == "A later source edit" &&
              active->db().execAndGet("SELECT name FROM project").getString() != "A later source edit",
          "first-save cleanup preserves a newer source revision after its writer closes");
}

#if !defined(_WIN32)
double callingThreadCpuMs() noexcept {
    struct timespec stamp{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &stamp) != 0)
        return 0.0;
    return static_cast<double>(stamp.tv_sec) * 1000.0 + static_cast<double>(stamp.tv_nsec) * 1e-6;
}
#endif

// DF-E121 review finding 1, Case A: an unwritable old Samples/Recorded folder must retire the entry
// without hashing the file, and ticks after First Save must stay short instead of freezing the UI.
void unwritableUntitledCleanupRetires(const std::filesystem::path &dir) {
#if defined(_WIN32)
    (void)dir;
#else
    if (::geteuid() == 0)
        return;
    namespace fs = std::filesystem;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    using namespace std::chrono_literals;
    const auto staging = dir / "Untitled";
    const auto song = dir / "Song";
    const auto rel = fs::path("Samples") / "Recorded" / "take.wav";
    const auto oldMedia = staging / rel;
    const auto mediaDir = oldMedia.parent_path();
    fs::create_directories(mediaDir);
    fs::create_directories(song);
    struct RestoreMode {
        fs::path path;
        ~RestoreMode() {
            if (!path.empty())
                (void)::chmod(path.c_str(), 0755);
        }
    } restore{mediaDir};
    {
        std::ofstream out(oldMedia, std::ios::binary | std::ios::trunc);
        std::array<char, 65536> block{};
        for (std::size_t chunk = 0; chunk < 32 * 16; ++chunk) {
            block.fill(static_cast<char>((chunk & 0x7f) + 1));
            out.write(block.data(), static_cast<std::streamsize>(block.size()));
        }
        check(out.good(), "DF-E121 Case A: write 32 MiB untitled media file");
    }
    std::string error;
    auto doc = ui::ProjectDocument::open(staging / "Untitled.adi", true, {}, error);
    check(doc != nullptr, "DF-E121 Case A: open untitled project");
    if (!doc)
        return;
    check(media::importMedia(doc->store(), rel, 10, 1).ok && doc->synchronise(),
          "DF-E121 Case A: register untitled media");
    std::error_code idError;
    const auto oldId = media::readFileIdentity(oldMedia, idError);
    check(oldId.has_value(), "DF-E121 Case A: identify untitled media");
    if (!oldId)
        return;
    const double hashStart = callingThreadCpuMs();
    const auto baselineHash = media::blake3FileNoBlock(oldMedia);
    const double hashCpuMs = callingThreadCpuMs() - hashStart;
    check(static_cast<bool>(baselineHash) && hashCpuMs > 0.0,
          "DF-E121 Case A: measure single-pass BLAKE3 CPU time");

    check(::chmod(mediaDir.c_str(), 0555) == 0, "DF-E121 Case A: make old Samples/Recorded read-only");
    // Passing a mismatched digest while the parent folder is read-only must fail with permission_denied
    // before reading/hashing the file (not state_not_recoverable after hashing).
    const std::string wrongDigest(64, '0');
    const auto directError = media::removePublishedFile(oldMedia, *oldId, wrongDigest);
    check(directError == std::errc::permission_denied,
          "DF-E121 Case A: unwritable parent folder fails before hashing");

    const auto named = song / "Song.adi";
    bool saved = false;
    if (doc->startSave(named, SaveKind::firstSave)) {
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (const auto progress = doc->saveProgress()) {
            if (progress->phase == Phase::succeeded && progress->switched) {
                saved = true;
                break;
            }
            if (progress->phase == Phase::failed || progress->phase == Phase::cancelled ||
                std::chrono::steady_clock::now() >= deadline)
                break;
            std::this_thread::sleep_for(1ms);
            doc->advanceSave();
        }
        doc->clearSave();
    }
    check(saved && fs::exists(named) && fs::exists(song / rel),
          "DF-E121 Case A: first save succeeds while old Samples/Recorded is read-only");
    if (!saved)
        return;

    const double tickStart = callingThreadCpuMs();
    for (int i = 0; i < 5; ++i)
        doc->tick(0);
    const double fiveTicksCpuMs = callingThreadCpuMs() - tickStart;
    check(fiveTicksCpuMs < hashCpuMs,
          "DF-E121 Case A: ticks after first save stay short and do not re-hash unwritable old media");

    // Restoring write permissions and ticking / calling finishUntitledSave must leave the file alone
    // because the unwritable entry was already retired.
    check(::chmod(mediaDir.c_str(), 0755) == 0, "DF-E121 Case A: restore permissions on old Samples/Recorded");
    restore.path.clear();
    const auto waitUntil = std::chrono::steady_clock::now() + 400ms;
    while (std::chrono::steady_clock::now() < waitUntil) {
        doc->tick(0);
        std::this_thread::sleep_for(10ms);
    }
    doc->store().finishUntitledSave();
    check(fs::exists(oldMedia),
          "DF-E121 Case A: unwritable old media entry is retired and not retried later");
    doc->release();
#endif
}

// DF-E121 review finding 1, Case B: when another handle holds Untitled.adi during retirement,
// the deferred cleanup retry after that handle closes must run on a background worker, never
// hashing on the UI thread inside ProjectDocument::tick().
void deferredUntitledCleanupRunsOffUiThread(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    using namespace std::chrono_literals;
    const auto staging = dir / "Untitled";
    const auto song = dir / "Song";
    const auto rel = fs::path("Samples") / "Recorded" / "take.wav";
    const auto oldProject = staging / "Untitled.adi";
    const auto oldMedia = staging / rel;
    fs::create_directories(oldMedia.parent_path());
    fs::create_directories(song);
    {
        std::ofstream out(oldMedia, std::ios::binary | std::ios::trunc);
        std::array<char, 65536> block{};
        for (std::size_t chunk = 0; chunk < 32 * 16; ++chunk) {
            block.fill(static_cast<char>((chunk & 0x7f) + 3));
            out.write(block.data(), static_cast<std::streamsize>(block.size()));
        }
        check(out.good(), "DF-E121 Case B: write 32 MiB untitled media file");
    }
    std::string error;
    auto doc = ui::ProjectDocument::open(oldProject, true, {}, error);
    check(doc != nullptr, "DF-E121 Case B: open untitled project");
    if (!doc)
        return;
    check(media::importMedia(doc->store(), rel, 10, 1).ok && doc->synchronise(),
          "DF-E121 Case B: register untitled media");

    StoreError holdError{};
    auto other = Store::open(oldProject, holdError);
    check(other != nullptr, "DF-E121 Case B: open second handle holding Untitled.adi");
    if (!other)
        return;

    const auto named = song / "Song.adi";
    bool saved = false;
    if (doc->startSave(named, SaveKind::firstSave)) {
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (const auto progress = doc->saveProgress()) {
            if (progress->phase == Phase::succeeded && progress->switched) {
                saved = true;
                break;
            }
            if (progress->phase == Phase::failed || progress->phase == Phase::cancelled ||
                std::chrono::steady_clock::now() >= deadline)
                break;
            std::this_thread::sleep_for(1ms);
            doc->advanceSave();
        }
        doc->clearSave();
    }
    check(saved && fs::exists(oldProject) && fs::exists(oldMedia) && fs::exists(song / rel),
          "DF-E121 Case B: first save succeeds while second handle keeps Untitled.adi alive");
    if (!saved)
        return;

#if !defined(_WIN32)
    const double hashStart = callingThreadCpuMs();
    const auto baselineHash = media::blake3FileNoBlock(oldMedia);
    const double hashCpuMs = callingThreadCpuMs() - hashStart;
    check(static_cast<bool>(baselineHash) && hashCpuMs > 0.0,
          "DF-E121 Case B: measure single-pass BLAKE3 CPU time");
#endif

    check(other->close(), "DF-E121 Case B: close second handle");
    other.reset();

#if !defined(_WIN32)
    const double firstTickStart = callingThreadCpuMs();
#endif
    doc->tick(0);
#if !defined(_WIN32)
    double maxTickCpuMs = callingThreadCpuMs() - firstTickStart;
#endif
    check(fs::exists(oldMedia),
          "DF-E121 Case B: first tick after handle closes does not synchronously clean up on the UI thread");

    const auto cleanupDeadline = std::chrono::steady_clock::now() + 10s;
    while (fs::exists(staging) && std::chrono::steady_clock::now() < cleanupDeadline) {
        std::this_thread::sleep_for(5ms);
#if !defined(_WIN32)
        const double tickBegin = callingThreadCpuMs();
#endif
        doc->tick(0);
#if !defined(_WIN32)
        maxTickCpuMs = std::max(maxTickCpuMs, callingThreadCpuMs() - tickBegin);
#endif
    }
    check(!fs::exists(oldProject) && !fs::exists(oldMedia) && !fs::exists(staging) && fs::exists(song / rel),
          "DF-E121 Case B: background worker completes deferred Untitled cleanup after second handle closes");
#if !defined(_WIN32)
    check(maxTickCpuMs < hashCpuMs * 0.5,
          "DF-E121 Case B: no UI tick hashes the old media on the calling thread");
#endif
    doc->release();
}

// Windows landing regression (PR #911 / run 49539875084): when First Save defers Untitled cleanup
// (on Windows because a retired Session graph still holds an open handle to the old take until
// ProjectDocument closes; reproduced cross-platform by holding a second handle during retirement),
// closing ProjectDocument must still complete the cleanup after internal readers close, both when
// closed immediately without ticking and when closed after tick() exhausts its bounded retries.
void closingAfterDeferredUntitledCleanupRemovesUnnamedCopy(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    using namespace std::chrono_literals;

    const auto exercise = [&](const char *tag, bool exhaustRetries) {
        const auto root = dir / tag;
        const auto staging = root / "Untitled";
        const auto song = root / "Song";
        const auto rel = fs::path("Samples") / "Recorded" / "take.wav";
        const auto oldProject = staging / "Untitled.adi";
        const auto oldMedia = staging / rel;
        fs::create_directories(oldMedia.parent_path());
        fs::create_directories(song);
        {
            std::ofstream out(oldMedia, std::ios::binary | std::ios::trunc);
            out << "recorded untitled take bytes";
            check(out.good(), "DF-E121 close-cleanup: write untitled media");
        }
        std::string openError;
        auto doc = ui::ProjectDocument::open(oldProject, true, {}, openError);
        check(doc != nullptr, "DF-E121 close-cleanup: open untitled project");
        if (!doc)
            return;
        check(media::importMedia(doc->store(), rel, 10, 1).ok && doc->synchronise(),
              "DF-E121 close-cleanup: register untitled media");

        StoreError holdError{};
        auto other = Store::open(oldProject, holdError);
        check(other != nullptr, "DF-E121 close-cleanup: open handle holding Untitled.adi");
        if (!other)
            return;

        const auto named = song / "Song.adi";
        bool saved = false;
        if (doc->startSave(named, SaveKind::firstSave)) {
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (const auto progress = doc->saveProgress()) {
                if (progress->phase == Phase::succeeded && progress->switched) {
                    saved = true;
                    break;
                }
                if (progress->phase == Phase::failed || progress->phase == Phase::cancelled ||
                    std::chrono::steady_clock::now() >= deadline)
                    break;
                std::this_thread::sleep_for(1ms);
                doc->advanceSave();
            }
            doc->clearSave();
        }
        check(saved && fs::exists(oldProject) && fs::exists(oldMedia) && fs::exists(song / rel),
              "DF-E121 close-cleanup: first save defers cleanup while handle stays open");
        if (!saved)
            return;

        if (exhaustRetries) {
            // Tick past the 8 x 250 ms bounded retry window while the handle stays open.
            const auto retryEnd = std::chrono::steady_clock::now() + 2500ms;
            while (std::chrono::steady_clock::now() < retryEnd) {
                doc->tick(0);
                std::this_thread::sleep_for(25ms);
            }
            doc->tick(0);
            check(fs::exists(oldProject) && fs::exists(oldMedia),
                  "DF-E121 close-cleanup: held Untitled stays intact across exhausted retries");
        }

        check(other->close(), "DF-E121 close-cleanup: release held handle");
        other.reset();
        doc->release();
        doc.reset();

        check(!fs::exists(oldProject) && !fs::exists(oldMedia) && !fs::exists(staging) &&
                  fs::is_regular_file(song / rel),
              exhaustRetries
                  ? "DF-E121 close-cleanup: closing after exhausted retries removes the unnamed copy"
                  : "DF-E121 close-cleanup: closing without ticking removes the unnamed copy");
    };

    exercise("immediate", false);
    exercise("after-exhausted-retries", true);
}
// A save copies on a worker while the window stays in use. What is written to the project meanwhile (a
// click that moves the selection, Play, an edit) must not fail the save: the copy is made again.
// N9: the first save is made again because a click moved the selection while it copied, and the repeat is
// cancelled. Whatever is left at the destination must reach its audio, and the Status Bar says "A copy was
// saved" only when a copy is there. The unnamed project stays active and still plays its sample.
void cancelledRepeatOfAFirstSave(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    using namespace std::chrono_literals;
    const auto staging = dir / "Untitled";
    const auto song = dir / "Song";
    for (const auto &folder : {staging, song})
        fs::create_directory(folder);
    std::string error;
    auto doc = ui::ProjectDocument::open(staging / "Untitled.adi", true, {}, error);
    check(doc != nullptr, "cancelled repeat: open an unnamed project");
    if (!doc)
        return;
    const auto sample = staging / "Samples" / "snare.wav";
    fs::create_directory(sample.parent_path());
    {
        std::array<float, 480> samples{};
        samples.fill(0.25f);
        audio::WavWriter writer(sample, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    ui::AudioImport import;
    const bool prepared = doc->prepareImport(media::pathUtf8(sample), 1'700'000'000'000'000, import);
    auto drop = ui::dropAudio(*doc->view().current(), 4, 0, "Snare", import);
    const bool placed = prepared && drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise();
    check(placed, "cancelled repeat: the unnamed project plays a sample from its own folder");
    if (!placed)
        return;
    const auto reaches = [](Store &store) {
        auto &db = store.db();
        std::string problem;
        return !media::resolveMedia(media::projectFolder(store),
                                    media::mediaRow(db, db.execAndGet("SELECT media_id FROM audio_clips").getInt64()),
                                    problem).empty();
    };

    // About 400 pages, so the repeat takes several of SQLite's backup steps (128 pages each), each of which
    // looks for the cancellation.
    doc->store().db().exec("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<300) "
                           "INSERT INTO session_state(key,value) SELECT 'test.ballast.'||i,hex(randomblob(1024)) FROM n");
    // The first copy is pinned by startSave; the click after it makes the owner refuse to adopt that copy.
    const auto named = song / "Song.adi";
    const bool started = doc->startSave(named, SaveKind::firstSave);
    auto selection = doc->sessionState().selection();
    selection.track = selection.track == 3 ? 2 : 3;
    std::string why;
    const bool selected = doc->sessionState().select(selection, why);
    // Wait until the first copy is published and its worker has returned (its stage folder is removed as it
    // returns), then let the owner find it stale and start the repeat, and cancel at once. On a loaded PC
    // the repeat may finish first, or the owner may not yet see the first copy: the checks below hold on
    // every timing, and the line printed says which one ran.
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    const auto staged = [&] {
        std::error_code listed;
        for (fs::directory_iterator entry(song, listed), end; !listed && entry != end; entry.increment(listed))
            if (entry->path().filename().string().starts_with(".adi-save-"))
                return true;
        return false;
    };
    while ((!fs::exists(named) || staged()) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    std::this_thread::sleep_for(20ms);
    doc->advanceSave();
    doc->cancelSave();
    std::optional<Phase> phase;
    while (const auto progress = doc->saveProgress()) {
        phase = progress->phase;
        if (*phase == Phase::succeeded || *phase == Phase::cancelled || *phase == Phase::failed ||
            std::chrono::steady_clock::now() >= deadline)
            break;
        std::this_thread::sleep_for(1ms);
        doc->advanceSave();
    }
    const auto said = doc->warning();
    doc->clearSave();
    check(started && selected && phase == Phase::cancelled, "cancelled repeat: the first save ends cancelled");
    std::error_code ignored;
    const bool left = fs::exists(fs::symlink_status(named, ignored));
    bool leftReaches = false;
    if (left) {
        StoreError opened{};
        auto copy = Store::open(named, opened, true);
        leftReaches = copy && reaches(*copy);
    }
    std::printf("cancelled repeat: %s at the destination, said '%s'\n", left ? "a copy" : "nothing", said.c_str());
    check(!left || leftReaches, "cancelled repeat: a copy left at the destination reaches its audio");
    check(left == (said.find("A copy was saved") != std::string::npos),
          "cancelled repeat: the Status Bar says a copy was saved exactly when one is there");
    check(fs::equivalent(doc->store().path(), staging / "Untitled.adi", ignored) && reaches(doc->store()) &&
              fs::is_regular_file(sample),
          "cancelled repeat: the unnamed project stays active and still reaches its sample");
}

// SC-678 (F2 of the whole-application check): a sample used where it lies, then changed by another
// program (a tag edit is enough). Live 12 saves the set. ADI refused the first save, Save As, Save a
// Copy and every timed backup with "media hash mismatch during rebase", naming no file. A changed
// sample inside the song folder stopped the timed backups too. They save now; a save names the file.
void changedSampleStillSaves(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    using namespace std::chrono_literals;
    const auto staging = dir / "Untitled";
    const auto outside = dir / "Library" / "beat.wav";
    for (const auto &folder : {staging, outside.parent_path(), dir / "Song", dir / "Other" / "Samples"})
        fs::create_directories(folder);
    const auto writeWav = [](const fs::path &path, float level) {
        std::array<float, 480> samples{};
        samples.fill(level);
        audio::WavWriter writer(path, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    };
    // Another program re-tags the file: a few bytes at its end.
    const auto retag = [](const fs::path &path) {
        std::ofstream tag(path, std::ios::binary | std::ios::app);
        tag << "LIST";
        return tag.good();
    };
    writeWav(outside, 0.25f);
    std::string error;
    auto doc = ui::ProjectDocument::open(staging / "Untitled.adi", true, {}, error);
    check(doc != nullptr, "SC-678: open an unnamed song");
    if (!doc)
        return;
    const auto place = [&](const fs::path &file, std::int64_t at) {
        ui::AudioImport import;
        if (!doc->prepareImport(media::pathUtf8(file), 1'700'000'000'000'000, import))
            return false;
        auto drop = ui::dropAudio(*doc->view().current(), 4, at, media::pathUtf8(file.stem()), import);
        return drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise();
    };
    check(place(outside, 0), "SC-678: the song plays a sample from outside its folder, where it lies");
    const auto hash = doc->store().db().execAndGet("SELECT hash_blake3 FROM media_files").getString();
    check(retag(outside), "SC-678: another program changes the sample");
    // The window's save: startSave, then advanceSave on each tick until it ends.
    const auto save = [&](const fs::path &path, SaveKind kind) {
        std::optional<Phase> phase;
        if (doc->startSave(path, kind)) {
            const auto deadline = std::chrono::steady_clock::now() + 60s;
            while (const auto progress = doc->saveProgress()) {
                phase = progress->phase;
                if (*phase == Phase::succeeded || *phase == Phase::cancelled || *phase == Phase::failed ||
                    std::chrono::steady_clock::now() >= deadline)
                    break;
                std::this_thread::sleep_for(1ms);
                doc->advanceSave();
            }
        }
        const bool saved = phase == Phase::succeeded;
        const std::string said = saved ? doc->warning() : doc->error();
        doc->clearSave();
        std::printf("SC-678: %s said '%s'\n", media::pathUtf8(path.filename()).c_str(), said.c_str());
        return std::pair{saved, said};
    };
    const auto namesTheFile = [](const std::string &said) {
        return said.find("changed") != std::string::npos && said.find("beat.wav") != std::string::npos;
    };
    const auto named = dir / "Song" / "Song.adi";
    const auto [firstSaved, firstSaid] = save(named, SaveKind::firstSave);
    check(firstSaved && fs::exists(named), "SC-678: the first save saves the song");
    check(namesTheFile(firstSaid), "SC-678: the first save says which sample changed");
    // The song still points at the file where it lies, under the hash it was taken in with.
    {
        StoreError opened{};
        auto copy = Store::open(named, opened, true);
        bool same = false;
        if (copy) {
            SQLite::Statement row(copy->db(), "SELECT rel_path,abs_path_hint,hash_blake3 FROM media_files");
            if (row.executeStep()) {
                const auto stored = row.getColumn(0).isNull()
                                        ? media::pathFromUtf8(row.getColumn(1).getString())
                                        : named.parent_path() / media::pathFromUtf8(row.getColumn(0).getString());
                std::error_code ignored;
                same = fs::equivalent(stored, outside, ignored) && row.getColumn(2).getString() == hash;
            }
        }
        check(same, "SC-678: the saved song keeps the sample's place and its hash");
    }
    const auto [copySaved, copySaid] = save(dir / "Copy.adi", SaveKind::copy);
    check(copySaved && namesTheFile(copySaid), "SC-678: Save a Copy saves and names the changed sample");
    const auto [siblingSaved, siblingSaid] = save(named.parent_path() / "Sibling.adi", SaveKind::copy);
    check(siblingSaved && namesTheFile(siblingSaid), "SC-678: a copy beside the song names the changed sample");
    const auto [renamed, renameSaid] = save(named.parent_path() / "Renamed.adi", SaveKind::as);
    check(renamed && namesTheFile(renameSaid), "SC-678: Save As in the same folder names the changed sample");
    const auto other = dir / "Other" / "Other.adi";
    const auto [asSaved, asSaid] = save(other, SaveKind::as);
    check(asSaved && namesTheFile(asSaid), "SC-678: Save As saves and names the changed sample");
    // The timed backup, as the window runs it: prepare on this thread, write on a worker.
    const auto timedBackup = [&](std::int64_t created) {
        backup::Job job;
        const auto pinned = backup::prepare(doc->store(), created, job);
        if (!pinned.ok)
            return pinned;
        return backup::write(job).file;
    };
    const auto first = timedBackup(1'700'000'000'000'000);
    std::printf("SC-678: the backup said '%s'\n", (first.ok ? first.warning : first.error).c_str());
    // No warning: one would stop the schedule's success and the rotation of old backups.
    check(first.ok && first.warning.empty(), "SC-678: the timed backup is saved with a changed outside sample");
    // A changed sample inside the song folder.
    const auto inside = other.parent_path() / "Samples" / "kick.wav";
    writeWav(inside, 0.5f);
    check(place(inside, 4 * 960) && doc->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 2 &&
              retag(inside),
          "SC-678: a second sample, inside the song folder, is changed");
    const auto second = timedBackup(1'700'000'060'000'000);
    std::printf("SC-678: the backup said '%s'\n", (second.ok ? second.warning : second.error).c_str());
    check(second.ok && second.warning.empty(), "SC-678: the timed backup is saved with a changed inside sample");
    // Drop a sample into a new song, change it, undo the import, then save. Only the Undo
    // history still holds the file, so the warning must not say that the song uses it.
    const auto undone = dir / "Undone";
    const auto loop = dir / "Library" / "loop.wav";
    fs::create_directories(undone / "Untitled");
    writeWav(loop, 0.75f);
    doc = ui::ProjectDocument::open(undone / "Untitled" / "Untitled.adi", true, {}, error);
    check(doc != nullptr, "SC-678: open a second unnamed song");
    if (!doc)
        return;
    check(place(loop, 0) && retag(loop), "SC-678: drop a sample into the second song, then change it");
    check(doc->ops().undo().ok && doc->synchronise() &&
              doc->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
          "SC-678: Undo takes the import back");
    const auto [undoneSaved, undoneSaid] = save(undone / "Song.adi", SaveKind::firstSave);
    check(undoneSaved && undoneSaid.find("loop.wav") != std::string::npos,
          "SC-678: after Undo, the first save saves and names the changed sample");
    check(undoneSaid.find("another program changed an audio file this song or its Undo history uses") !=
                  std::string::npos &&
              undoneSaid.find("the song uses") == std::string::npos,
          "SC-678: after Undo, the warning says this song or its Undo history uses the file");
}

void saveWhileTheWindowIsUsed(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    using SaveKind = ui::ProjectDocument::SaveKind;
    using Phase = ui::ProjectDocument::SaveProgress::Phase;
    using namespace std::chrono_literals;
    const auto staging = dir / "Untitled";
    const auto song = dir / "Song";
    const auto variation = dir / "Variation";
    for (const auto &folder : {staging, song, variation})
        fs::create_directory(folder);
    std::string error;
    auto doc = ui::ProjectDocument::open(staging / "Untitled.adi", true, {}, error);
    check(doc != nullptr, "save in use: open an unnamed project");
    if (!doc)
        return;
    const auto sample = staging / "Samples" / "snare.wav";
    fs::create_directory(sample.parent_path());
    {
        std::array<float, 480> samples{};
        samples.fill(0.25f);
        audio::WavWriter writer(sample, 48000, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    ui::AudioImport import;
    const bool prepared = doc->prepareImport(media::pathUtf8(sample), 1'700'000'000'000'000, import);
    auto drop = ui::dropAudio(*doc->view().current(), 4, 0, "Snare", import);
    const bool placed = prepared && drop.refusal.empty() && doc->ops().submit(std::move(drop.ops)).ok && doc->synchronise();
    check(placed, "save in use: the unnamed project plays a sample from its own folder");
    if (!placed)
        return;
    const auto settle = [&] {
        std::optional<Phase> phase;
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (const auto progress = doc->saveProgress()) {
            phase = progress->phase;
            if (*phase == Phase::succeeded || *phase == Phase::cancelled || *phase == Phase::failed ||
                std::chrono::steady_clock::now() >= deadline)
                break;
            std::this_thread::sleep_for(1ms);
            doc->advanceSave();
        }
        doc->clearSave();
        return phase;
    };
    const auto resolvedSample = [&] {
        auto &db = doc->store().db();
        std::string problem;
        return media::resolveMedia(media::projectFolder(doc->store()),
                                   media::mediaRow(db, db.execAndGet("SELECT media_id FROM audio_clips").getInt64()), problem);
    };

    // The first save: another track is clicked before the owner can adopt the worker's copy.
    const auto named = song / "Song.adi";
    const bool startedFirst = doc->startSave(named, SaveKind::firstSave);
    auto selection = doc->sessionState().selection();
    selection.track = selection.track == 3 ? 2 : 3;
    std::string why;
    const bool selected = doc->sessionState().select(selection, why);
    const auto first = settle();
    if (first != Phase::succeeded)
        std::printf("save in use, first save: %s\n", doc->error().c_str());
    std::error_code compared;
    check(startedFirst && selected && first == Phase::succeeded && fs::equivalent(doc->store().path(), named, compared),
          "save in use: a click that moves the selection while the first save copies does not fail it");
    if (first != Phase::succeeded)
        return;
    std::size_t sampleFiles = 0;
    for (const auto &entry : fs::recursive_directory_iterator(song))
        if (entry.path().extension() == ".wav")
            ++sampleFiles;
    const auto moved = resolvedSample();
    check(sampleFiles == 1 && !moved.empty() && fs::equivalent(moved, song / "Samples" / "snare.wav", compared),
          "save in use: the repeated first save leaves the sample once in the song's folder");
    const auto stored = Payload::parse(
        doc->store().db().execAndGet("SELECT value FROM session_state WHERE key='selection'").getString());
    check(stored.value("track", std::int64_t{0}) == selection.track,
          "save in use: the selection made while saving is in the saved project");

    // Save As: Play is pressed and a track is renamed while the worker copies.
    const auto other = variation / "Variation.adi";
    const auto ops = OpJournal(doc->store()).count();
    const bool startedAs = doc->startSave(other, SaveKind::as);
    OpRequest play;
    play.opType = "transport.play";
    play.payload = Payload::object();
    const bool played = doc->ops().submit(std::move(play)).ok;
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 4}, {"name", "Renamed while saving"}};
    const bool renamed = doc->ops().submit(std::move(rename)).ok && doc->synchronise();
    const auto second = settle();
    if (second != Phase::succeeded)
        std::printf("save in use, Save As: %s\n", doc->error().c_str());
    check(startedAs && played && renamed && second == Phase::succeeded &&
              fs::equivalent(doc->store().path(), other, compared),
          "save in use: Play and an edit while Save As copies do not fail it");
    if (second != Phase::succeeded)
        return;
    const auto name = [](Store &store) { return store.db().execAndGet("SELECT name FROM tracks WHERE id=4").getString(); };
    StoreError opened{};
    auto left = Store::open(named, opened, true);
    check(name(doc->store()) == "Renamed while saving" && OpJournal(doc->store()).count() > ops &&
              left && name(*left) == "Renamed while saving" && !resolvedSample().empty(),
          "save in use: the edit made while saving is in the new project and in the one left behind");
    check(doc->ops().undo().ok && doc->synchronise() && name(doc->store()) != "Renamed while saving",
          "save in use: Undo reaches that edit in the new project");
    for (const auto &folder : {song, variation}) {
        const bool clean = std::none_of(fs::directory_iterator(folder), fs::directory_iterator(), [](const auto &entry) {
            return entry.path().filename().string().starts_with(".adi-save-");
        });
        check(clean, "save in use: a repeated save leaves no staging folder");
    }
}
void newerProjectNotice(const std::filesystem::path &dir) {
    std::string error;
    const auto format = [](int version) {
        return std::to_string(version / 1000) + "." + std::to_string(version % 1000);
    };
    for (const bool major : {true, false}) {
        const auto path = dir / (major ? "NewerMajor.adi" : "NewerMinor.adi");
        const int version = major ? (kSchemaMajor + 1) * 1000 : kSchemaMajor * 1000 + 999;
        {
            auto made = ui::ProjectDocument::open(path, true, {}, error);
            check(made != nullptr, "SC-168: create a project to advance");
            if (!made)
                continue;
            if (!major) {
                made->store().db().exec("CREATE TABLE future_data(payload BLOB);"
                                        "INSERT INTO future_data VALUES(X'00FF4100FE');"
                                        "ALTER TABLE tracks ADD COLUMN future_field BLOB;"
                                        "UPDATE tracks SET future_field=X'8000FF7F00' WHERE id=4;");
            }
            made->store().db().exec("PRAGMA user_version = " + std::to_string(version));
        }
        auto doc = ui::ProjectDocument::open(path, false, {}, error);
        check(doc != nullptr, "SC-168: a project in a newer format still opens");
        if (!doc)
            continue;
        const auto &notice = doc->warning();
        check(notice.find("newer") != std::string::npos && notice.find(format(version)) != std::string::npos &&
                  notice.find(format(kUserVersion)) != std::string::npos,
              "SC-168: opening a newer project names both the found and supported formats");
        if (major)
            check(doc->store().readOnly() && notice.find("read-only") != std::string::npos &&
                      notice.find("write-protected") == std::string::npos,
                  "SC-168: a newer major explains its read-only state without blaming file permissions");
        if (major)
            continue;
        check(!doc->store().readOnly() && notice.find("cannot show") != std::string::npos &&
                  notice.find("kept") != std::string::npos && notice.find("read-only") == std::string::npos,
              "SC-168: a newer minor explains that unseen details are kept, and remains editable");
        OpRequest rename;
        rename.opType = "track.rename";
        rename.payload = {{"id", 4}, {"name", "New name"}};
        check(doc->ops().submit(rename).ok && doc->synchronise(), "SC-168: edit a row with an unknown column");
        const auto saved = dir / "Variation.adi";
        const bool copied = doc->saveAs(saved);
        check(copied, "SC-168: Save As a variation of a newer minor");
        if (!copied)
            continue;
        doc.reset();
        for (const auto &file : {path, saved}) {
            SQLite::Database db(media::pathUtf8(file), SQLite::OPEN_READONLY);
            check(db.execAndGet("PRAGMA user_version").getInt() == version &&
                      db.execAndGet("SELECT hex(payload) FROM future_data").getString() == "00FF4100FE" &&
                      db.execAndGet("SELECT hex(future_field) FROM tracks WHERE id=4 AND name='New name'").getString() ==
                          "8000FF7F00",
                  "SC-168: both the edited file and its copy keep the newer format and unknown bytes");
        }
    }
}
// A project file the system protects from writing opens read-only and says so; Save As keeps the work.
void writeProtectedProject(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    const auto path = dir / "Protected.adi";
    std::string error;
    {
        auto made = ui::ProjectDocument::open(path, true, {}, error);
        check(made != nullptr, "write-protected: make the project");
        if (!made)
            return;
    }
    struct Unprotect {
        fs::path path;
        ~Unprotect() {
            std::error_code ignored;
            fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ignored);
        }
    } unprotect{path};
    fs::permissions(path, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                    fs::perm_options::remove);
    if (std::ofstream(path, std::ios::binary | std::ios::app).is_open()) {
        std::printf("SKIP write-protected project checks: this user may write a protected file\n");
        return;
    }
    auto doc = ui::ProjectDocument::open(path, false, {}, error);
    check(doc != nullptr, "write-protected: the project opens");
    if (!doc) {
        std::printf("write-protected open: %s\n", error.c_str());
        return;
    }
    check(doc->store().readOnly() && doc->warning().find("write-protected") != std::string::npos,
          "write-protected: it opens read-only and the open notice says why");
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 4}, {"name", "Kept by Save As"}};
    check(!doc->ops().submit(rename).ok, "write-protected: an edit is refused");
    const auto saved = dir / "Saved" / "Saved.adi";
    fs::create_directory(saved.parent_path());
    check(doc->saveAs(saved) && !doc->store().readOnly() && doc->ops().submit(rename).ok && doc->synchronise(),
          "write-protected: Save As gives an editable project");
}
// An older song whose safety copy cannot be saved opens read-only; the notice says why and what helps.
void projectWithoutSafetyCopy(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    const auto path = dir / "Older.adi";
    std::string error;
    {
        auto made = ui::ProjectDocument::open(path, true, {}, error);
        check(made != nullptr, "no safety copy: make the project");
        if (!made)
            return;
    }
    {
        // The same song in format 1.24: without the Session View tables, the
        // 1.30 Warp tables and the 1.30 marker, named by the migration table.
        SQLite::Database db(media::pathUtf8(path), SQLite::OPEN_READWRITE);
        test::dropObjectsAddedAfter(db, 24);
        db.exec("UPDATE adi_meta SET value='24' WHERE key='schema_minor'; PRAGMA user_version=1024;");
    }
    struct Volume {
        Volume() {
            media::PublishHooks hooks;
            hooks.syncDirectory = [](const fs::path &) { return std::make_error_code(std::errc::io_error); };
            Store::setSafetyCopyVolumeForTest(hooks);
        }
        ~Volume() { Store::setSafetyCopyVolumeForTest({}); }
    } volume;
    auto doc = ui::ProjectDocument::open(path, false, {}, error);
    check(doc != nullptr, "no safety copy: the older project opens");
    if (!doc) {
        std::printf("no safety copy open: %s\n", error.c_str());
        return;
    }
    check(doc->store().readOnly() && doc->warning().find("safety copy") != std::string::npos &&
              doc->warning().find("Save As") != std::string::npos &&
              doc->warning().find("write-protected") == std::string::npos,
          "no safety copy: the open notice says why it is read-only, without blaming file permissions");
    OpRequest rename;
    rename.opType = "track.rename";
    rename.payload = {{"id", 4}, {"name", "Kept by Save As"}};
    check(!doc->ops().submit(rename).ok, "no safety copy: an edit is refused");
    const auto saved = dir / "Saved" / "Saved.adi";
    fs::create_directory(saved.parent_path());
    check(doc->saveAs(saved) && !doc->store().readOnly() && doc->ops().submit(rename).ok && doc->synchronise(),
          "no safety copy: Save As gives an editable project");
}
void closeChecksCheckpoint(const std::filesystem::path &dir) {
    for (const bool busy : {false, true}) {
        const auto path = dir / (busy ? "Busy.adi" : "Clean.adi");
        std::string error;
        auto document = ui::ProjectDocument::open(path, true, {}, error);
        if (!document) throw std::runtime_error(error);
        std::unique_ptr<SQLite::Database> reader;
        if (busy) {
            reader = std::make_unique<SQLite::Database>(media::pathUtf8(path), SQLite::OPEN_READONLY);
            reader->exec("BEGIN");
            (void)reader->execAndGet("SELECT count(*) FROM project").getInt();
        }
        OpRequest edit;
        edit.opType = "project.setName";
        edit.payload = {{"name", "Last edit"}};
        check(document->ops().submit(edit).ok && document->synchronise(), "publish an edit before closing");
        const auto warning = ui::ProjectDocument::close(std::move(document));
        auto wal = path;
        wal += "-wal";
        check(busy ? warning.find("-wal") != std::string::npos && std::filesystem::exists(wal)
                   : warning.empty() && !std::filesystem::exists(wal),
              "closing reports when the project still needs its sidecar");
        if (reader) reader->exec("ROLLBACK");
        StoreError why{};
        auto reopened = Store::open(path, why, true);
        check(reopened && reopened->db().execAndGet("SELECT name FROM project").getString() == "Last edit",
              "the edit reopens with the files left at close");
    }
}

struct SharedWindows {
    struct Knobs final : WindowStateKnobs {
        device::ParamValue getParam(const std::string &id) const noexcept override {
            const auto value = WindowStateKnobs::getParam(id);
            return device::ParamValue::fromNormalized(static_cast<double>(static_cast<float>(value.normalized)));
        }
        const device::DeviceIdentity &identity() const noexcept override { return info; }
        device::DeviceIdentity info = controls.identity();
        std::function<void()> onRecall;
        bool loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) override {
            if (onRecall) onRecall();
            return WindowStateKnobs::loadState(role, bytes);
        }
        bool defer = false;
        std::optional<device::ParamValue> pending;
        bool hasPendingParamChanges() const noexcept override { return pending.has_value(); }
        bool setParam(const std::string &key, const device::ParamValue &value) override {
            if (!defer || key != "gain") return WindowStateKnobs::setParam(key, value);
            pending = value;
            return true;
        }
        void processPending() {
            if (pending) WindowStateKnobs::setParam("gain", *pending);
            pending.reset();
        }
    };

    engine::DeviceLoader makeLoader() {
        return [this](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
            if (!request.ref || (request.ref->uid != "test.shared-knobs" && request.ref->uid != "test.new-knobs")) return {};
            if (auto callback = std::exchange(onLoad, {})) callback();
            return std::make_unique<Knobs>();
        };
    }
    explicit SharedWindows(const std::filesystem::path &path) {
        const auto loader = makeLoader();
        std::string error;
        first = ui::ProjectDocument::open(path, true, loader, error);
        rows::PluginRef plugin;
        plugin.format = "clap";
        plugin.uid = "test.shared-knobs";
        plugin.name = "Shared knobs";
        plugin.subtype = "effect";
        if (!first || !first->insertPlugin(plugin, 4))
            throw std::runtime_error("cannot prepare shared knobs");
        for (const auto &row : first->session().model().devices)
            if (row.name == plugin.name) id = row.id;
        other = ui::ProjectDocument::open(path, false, loader, error);
        if (!other || !instance(*first) || !instance(*other))
            throw std::runtime_error("missing shared knobs");
    }

    Knobs *instance(ui::ProjectDocument &doc) const {
        return dynamic_cast<Knobs *>(doc.session().instanceFor(id));
    }
    void turn(ui::ProjectDocument &doc, const std::string &key, double value) const {
        const auto old = instance(doc)->getParam(key).normalized;
        if (!doc.parameterGesture(id, key, engine::ParamEventKind::Begin, old) ||
            !doc.parameterGesture(id, key, engine::ParamEventKind::Value, value) ||
            !doc.parameterGesture(id, key, engine::ParamEventKind::End, value))
            throw std::runtime_error("could not turn " + key + " in shared project: " + doc.error());
    }
    bool follows(const std::string &key, double value) const {
        return std::abs(instance(*first)->getParam(key).normalized - value) < 1e-6;
    }
    bool savesCleanly() const {
        const auto head = History(other->store()).head();
        return first->requirePluginState() && first->pluginStateWarning().empty() && History(first->store()).head() == head;
    }

    std::int64_t id = 0;
    std::function<void()> onLoad;
    std::unique_ptr<ui::ProjectDocument> first, other;
};

void outsideAfterLocalKnob(const std::filesystem::path &dir) {
    for (const std::string key : {"gain", "cutoff"}) {
        SharedWindows pair(dir / (key + "-local.adi"));
        pair.turn(*pair.first, key, 0.6);
        pair.other->tick(100);
        pair.turn(*pair.other, key, 0.85);
        pair.first->tick(200);
        check(pair.follows(key, 0.85) && pair.savesCleanly(),
              "committed float controls and parameter bytes allow a later outside edit");
    }
    SharedWindows silent(dir / "silent-local.adi");
    silent.turn(*silent.first, "gain", 0.6);
    silent.other->tick(100);
    silent.instance(*silent.first)->patch = 8;
    silent.turn(*silent.other, "gain", 0.85);
    silent.first->tick(200);
    check(silent.follows("gain", 0.6) && silent.instance(*silent.first)->patch == 8 &&
              !silent.first->requirePluginState(),
          "a real silent patch remains protected even after a local knob move");

    SharedWindows automated(dir / "automated-local.adi");
    auto *local = automated.instance(*automated.first);
    local->info.format = "internal";
    automated.turn(*automated.other, "cutoff", 0.4);
    automated.first->tick(100);
    local->setParam("cutoff", device::ParamValue::fromNormalized(0.7));
    automated.turn(*automated.other, "gain", 0.8);
    automated.first->tick(200);
    check(automated.follows("cutoff", 0.7) && automated.follows("gain", 0.8),
          "a built-in follows another knob without replaying the static value over automation");
}

void outsideDeferredKnob(const std::filesystem::path &dir) {
    SharedWindows pair(dir / "queued-parameter.adi");
    auto *device = pair.instance(*pair.first);
    device->defer = true;
    pair.turn(*pair.other, "gain", 0.85);
    pair.first->tick(100);
    check(device->pending && pair.follows("gain", 0.25), "outside recall waits for an audio block");
    device->processPending();
    pair.first->tick(200);
    check(pair.follows("gain", 0.85) && pair.savesCleanly(),
          "settling queued parameter bytes adds no state step on Save");
    pair.turn(*pair.other, "gain", 0.4);
    pair.first->tick(300);
    device->processPending();
    pair.turn(*pair.other, "gain", 0.75);
    pair.first->tick(400);
    device->processPending();
    check(pair.follows("gain", 0.75) && pair.savesCleanly(),
          "a second outside edit can arrive before the first acknowledgement is drained");
}

void outsideWhenQuiet(const std::filesystem::path &dir) {
    for (const bool duringClone : {false, true}) {
        SharedWindows pair(dir / (duringClone ? "busy-clone.adi" : "busy-poll.adi"));
        auto *device = pair.instance(*pair.first);
        if (duringClone) {
            pair.turn(*pair.first, "gain", 0.6);
            pair.other->tick(100);
            pair.onLoad = [device] { device->pending = device->getParam("gain"); };
        } else {
            device->pending = device->getParam("gain");
        }
        pair.turn(*pair.other, "cutoff", 0.8);
        pair.first->tick(200);
        check(device->pending && pair.follows("cutoff", 0.5), "busy controls defer outside changes");
        device->processPending();
        pair.first->tick(300);
        check(pair.follows("cutoff", 0.8) && pair.savesCleanly(),
              "a quiet device catches up without another database change");
    }
}

void outsideBuiltinSample(const std::filesystem::path &dir) {
#if ADI_WITH_PD
    const auto path = dir / "shared-cab.adi";
    const auto wave = dir / "shared-cab.wav";
    std::array<float, 1024> impulse{};
    impulse[0] = 0.5f;
    audio::WavWriter writer(wave, 48000, 1, audio::WavFormat::Float32);
    writer.write(impulse.data(), static_cast<std::uint32_t>(impulse.size()));
    writer.close();
    std::string error;
    auto first = ui::ProjectDocument::open(path, true, device::withBuiltinDevices(), error);
    constexpr auto uid = "org.adidaw.builtin.color-cab";
    if (!first || !first->insertBuiltin(uid, 4, {})) throw std::runtime_error("insert a shared Color Cab");
    const auto shown = first->parameterFeed().current();
    const auto row = std::ranges::find_if(*shown, [&](const auto &item) { return item.uid == uid; });
    if (row == shown->end()) throw std::runtime_error("find the shared Color Cab");
    const auto id = row->id;
    auto other = ui::ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    auto *cab = first->session().instanceFor(id);
    if (!other || !cab || !cab->paramAt(0)) throw std::runtime_error("open a shared Color Cab");
    const auto empty = cab->saveState("sample:1");
    const auto key = cab->paramAt(0)->id;
    const auto opening = cab->getParam(key).normalized;
    const auto changed = opening < 0.5 ? 1.0 : 0.0;
    using K = engine::ParamEventKind;
    const auto start = History(other->store()).head();
    // Sample delivery must not adopt a live value of a never-recorded control.
    check(cab->setParam(key, device::ParamValue::fromNormalized(changed)) && other->assignSample(id, 1, wave, 7),
          "move a live knob while the second window assigns a sample");
    first->tick(10);
    check(cab->getParam(key).normalized == changed && cab->saveState("sample:1") != empty,
          "a sample arrives without disturbing the live knob");
    check(other->parameterGesture(id, key, K::Begin, opening) &&
              other->parameterGesture(id, key, K::Value, changed) &&
              other->parameterGesture(id, key, K::End, changed), "first touch after sample assignment");
    first->tick(20);
    check(other->ops().restoreHistoryHead(start, 30).ok && other->synchronise(), "undo the first touch and sample");
    first->tick(40);
    check(cab->getParam(key).normalized == opening && cab->saveState("sample:1") == empty,
          "a sample-only change keeps the unrecorded knob opening for outside Undo");
    check(other->parameterGesture(id, key, K::Begin, opening) &&
              other->parameterGesture(id, key, K::Value, changed) &&
              other->parameterGesture(id, key, K::End, changed), "change a built-in knob for the first time");
    first->tick(100);
    check(cab->getParam(key).normalized == changed, "follow the first built-in knob edit");
    check(cab->setParam(key, device::ParamValue::fromNormalized(opening)), "move a live knob independently");
    check(other->assignSample(id, 1, wave, 7), "the second window assigns a sample");
    first->tick(200);
    check(cab->saveState("sample:1") != empty, "the sample reaches the first window");
    check(cab->getParam(key).normalized == opening, "a sample alone must not replay an unchanged knob");
    check(cab->setParam(key, device::ParamValue::fromNormalized(changed)), "return to the authored knob");
    check(other->ops().restoreHistoryHead(start, 300).ok && other->synchronise(), "undo both sample and knob");
    first->tick(400);
    check(cab->saveState("sample:1") == empty, "outside Undo returns the built-in slot to empty");
    check(cab->getParam(key).normalized == opening, "restoring an empty slot also undoes the knob");
    check(first->requirePluginState(), "built-in state can be saved after outside Undo");
#else
    (void)dir;
#endif
}

void outsideUndoLocalFirstEdit(const std::filesystem::path &dir) {
    const auto exercise = [&](bool patch, bool queued) {
        SharedWindows pair(dir / (std::string(queued ? "queued-" : "jump-") + (patch ? "patch.adi" : "knob.adi")));
        const auto start = History(pair.first->store()).head();
        if (patch) {
            pair.instance(*pair.first)->patch = 9;
            check(pair.first->capturePluginState(), "save a first local patch");
        } else {
            pair.turn(*pair.first, "gain", 0.8);
        }
        const auto end = History(pair.first->store()).head();
        check(start != end, "the local edit created a history step");
        pair.other->tick(100);
        check(pair.other->ops().restoreHistoryHead(start, 200).ok && pair.other->synchronise(),
              "the other window steps back before the local first edit");
        pair.first->tick(300);
        check(pair.follows("gain", 0.25) && pair.instance(*pair.first)->patch == 1,
              patch ? "outside Undo restores the local opening patch" : "outside Undo restores the local opening knob");
        check(pair.savesCleanly(), "the original window can save after outside Undo");
        check(pair.other->ops().restoreHistoryHead(end, 400).ok && pair.other->synchronise(),
              "the other window steps forward to the local edit");
        pair.first->tick(500);
        check((patch ? pair.instance(*pair.first)->patch == 9 : pair.follows("gain", 0.8)) && pair.savesCleanly(),
              "outside Redo of a local edit follows without resaving");
        if (queued) {
            // Two receipts arrive before the first one has been replayed.
            History history(pair.first->store());
            check(history.undo().ok && history.redo().ok && pair.first->synchronise(),
                  "queue local Undo and Redo across the opening");
        } else {
            // Jumping across the opening between two local branches in one HistoryMove
            // batch must retain the witnessed opening for a later outside Undo.
            check(pair.first->ops().restoreHistoryHead(start, 600).ok && pair.first->synchronise(),
                  "return locally to the opening before forking a second local branch");
            if (patch) {
                pair.instance(*pair.first)->patch = 7;
                check(pair.first->capturePluginState(), "save a second local patch branch");
            } else {
                pair.turn(*pair.first, "gain", 0.6);
            }
            check(pair.first->ops().restoreHistoryHead(end, 700).ok && pair.first->synchronise(),
                  "jump locally across the opening back to the first branch");
        }
        pair.first->tick(750); // Synchronising the graph alone does not drain applied receipts.
        check(patch ? pair.instance(*pair.first)->patch == 9 : pair.follows("gain", 0.8),
              "local history restored the first edit before outside Undo");
        pair.other->tick(800);
        check(pair.other->ops().restoreHistoryHead(start, 900).ok && pair.other->synchronise(),
              "the other window undoes past the opening after local history replay");
        pair.first->tick(1000);
        check(pair.follows("gain", 0.25) && pair.instance(*pair.first)->patch == 1,
              queued ? (patch ? "queued Undo/Redo kept the opening patch" : "queued Undo/Redo kept the opening knob")
                     : (patch ? "branch jump kept the opening patch" : "branch jump kept the opening knob"));
        check(pair.savesCleanly(), "outside Undo allows Save after local history replay");
    };
    for (const bool patch : {false, true}) {
        exercise(patch, false);
        exercise(patch, true);
    }
}

void outsideReplacementDuringClone(const std::filesystem::path &dir) {
    SharedWindows pair(dir / "replace-during-clone.adi");
    // Keep the loaded session until after the conflict check. A document tick
    // would normally retire this device immediately after following the edit.
    auto &store = pair.first->store();
    engine::Session session;
    engine::ParamOps params;
    if (!session.load(store, pair.makeLoader(), pair.first->session().spec()) || !params.attachSession(session))
        throw std::runtime_error("attach the original device before the host changes");
    pair.turn(*pair.first, "gain", 0.6);
    check(params.retryApplied(100).state == engine::AppliedDeliveryState::Idle, "replay a local knob before cloning");
    pair.other->tick(100);
    pair.turn(*pair.other, "cutoff", 0.8);
    bool replaced = false;
    params.followOutsideEdits(store, 200, [&](std::int64_t id, std::string &) {
        pair.other->store().db().exec(
            "INSERT INTO remote_hosts(id,name,host,port,enabled) VALUES(7,'Offline','example.invalid',5000,0);"
            "UPDATE devices SET remote_host_id=7 WHERE id=" + std::to_string(id));
        replaced = true;
        return std::make_unique<SharedWindows::Knobs>();
    });
    check(replaced && session.instanceFor(pair.id)->getParam("cutoff").normalized == 0.5,
          "changing host while cloning leaves the previous device untouched");
    const auto result = params.snapshotDeviceState(pair.id, 300, engine::ParamOps::SnapshotGestures::Completed,
                                                   engine::ParamOps::EditorCapture::Open);
    check(result.ok(), ("no conflict for a replaced device before retirement: " + result.status.message).c_str());
    check(!params.hasReadyOutsideRetry() && result.journalOps == 0, "the old device needs no retry or state write");
}

void outsideDeviceReplacement(const std::filesystem::path &dir) {
    for (const bool host : {false, true}) {
        int oldRecalls = 0;
        SharedWindows pair(dir / (host ? "host-change.adi" : "replacement.adi"));
        pair.instance(*pair.first)->onRecall = [&] { ++oldRecalls; };
        if (!host) {
            const auto shown = pair.other->parameterFeed().current();
            const auto row = std::ranges::find_if(*shown, [&](const auto &r) { return r.id == pair.id; });
            rows::PluginRef replacement;
            replacement.format = "clap";
            replacement.uid = "test.new-knobs";
            replacement.name = "Replacement";
            replacement.subtype = "effect";
            if (row == shown->end() || !pair.other->removeDevices({&*row, 1}))
                throw std::runtime_error("remove the last device");
            // A window keeps retired IDs for Undo. Reopen the second window
            // before inserting so its allocator can reuse the vacant number.
            const auto path = pair.other->store().path();
            pair.other.reset();
            std::string error;
            pair.other = ui::ProjectDocument::open(path, false, pair.makeLoader(), error);
            if (!pair.other || !pair.other->insertPlugin(replacement, 4) || !pair.instance(*pair.other) ||
                pair.other->session().entryFor(pair.id)->resolvedUid != replacement.uid)
                throw std::runtime_error("replace the last device using the same number");
        }
        pair.instance(*pair.other)->patch = 9;
        check(pair.other->capturePluginState(), "save a different patch before the first window polls");
        if (host) {
            pair.other->store().db().exec(
                "INSERT INTO remote_hosts(id,name,host,port,enabled) VALUES(7,'Offline','example.invalid',5000,0);"
                "UPDATE devices SET remote_host_id=7 WHERE id=" + std::to_string(pair.id));
        }
        pair.first->tick(200);
        check(oldRecalls == 0, host ? "a host change cannot apply a patch to the local instance"
                                   : "a reused number cannot send a patch to the previous plug-in");
        if (!host) {
            const auto *current = pair.instance(*pair.first);
            check(current && current->patch == 9, "the replacement receives its own state");
        }
    }
}

void reopeningCloseWarning(const std::filesystem::path &dir) {
    for (const bool same : {true, false}) {
        std::string error;
        const auto path = dir / (same ? "reopening.adi" : "closing.adi");
        auto first = ui::ProjectDocument::open(path, true, {}, error);
        auto next = ui::ProjectDocument::open(same ? path : dir / "different.adi", !same, {}, error);
        auto reader = same ? nullptr : ui::ProjectDocument::open(path, false, {}, error);
        if (!first || !next || (!same && !reader)) throw std::runtime_error("open two songs for close warnings");
        const bool alert = !first->reopeningSameFile(*next);
        const auto warning = ui::ProjectDocument::close(std::move(first));
        check(!warning.empty(), "the open connection keeps the previous file in WAL mode");
        check((alert && !warning.empty()) == !same, "only leaving the file needs a checkpoint warning");
    }
}

void outsideFirstUndo(const std::filesystem::path &dir) {
    for (const bool patch : {false, true}) {
        SharedWindows pair(dir / (patch ? "patch-undo.adi" : "knob-undo.adi"));
        const auto changed = [&] {
            return patch ? pair.instance(*pair.first)->patch == 9 : pair.follows("gain", 0.8);
        };
        if (patch) {
            pair.instance(*pair.other)->patch = 9;
            check(pair.other->capturePluginState(), "save the first opaque patch");
        } else {
            pair.turn(*pair.other, "gain", 0.8);
        }
        pair.first->tick(100);
        check(changed(), "the first edit reaches the other window");
        check(pair.other->ops().undo().ok && pair.other->synchronise(), "undo the first device edit");
        pair.first->tick(200);
        check(pair.follows("gain", 0.25) && pair.instance(*pair.first)->patch == 1 && pair.savesCleanly(),
              "outside Undo restores the opening sound without recreating the removed row");
        check(pair.other->ops().redo().ok && pair.other->synchronise(), "redo the first device edit");
        pair.first->tick(300);
        check(changed() && pair.savesCleanly(), "outside Redo still restores the newer sound");
    }
}

void outsideDeviceEdits(const std::filesystem::path &path) {
    const auto loader = [](const engine::DeviceRequest &request, std::string &) -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && request.ref->uid == "test.outside-device")
            return std::make_unique<SilentStateKnobs>();
        return {};
    };
    std::string error;
    auto first = ui::ProjectDocument::open(path, true, loader, error);
    rows::PluginRef plugin;
    plugin.format = "clap";
    plugin.uid = "test.outside-device";
    plugin.name = "Shared effect";
    plugin.subtype = "effect";
    if (!first || !first->insertPlugin(plugin, 4) || !first->capturePluginState())
        throw std::runtime_error("cannot prepare two-window device fixture");
    const auto &devices = first->session().model().devices;
    const auto found = std::ranges::find_if(devices, [&](const auto &row) { return row.name == plugin.name; });
    if (found == devices.end()) throw std::runtime_error("missing shared device");
    const auto id = found->id;
    const auto instance = [id](ui::ProjectDocument &doc) {
        return dynamic_cast<SilentStateKnobs *>(doc.session().instanceFor(id));
    };
    auto other = ui::ProjectDocument::open(path, false, loader, error);
    if (!other || !instance(*first) || !instance(*other)) throw std::runtime_error("missing shared instance");
    for (const bool poll : {true, false}) {
        const auto patch = static_cast<std::uint8_t>(poll ? 4 : 7);
        const auto value = poll ? 0.85 : 0.2;
        const auto old = instance(*other)->getParam("cutoff").normalized;
        check(other->parameterGesture(id, "cutoff", engine::ParamEventKind::Begin, old) &&
                  other->parameterGesture(id, "cutoff", engine::ParamEventKind::Value, value) &&
                  other->parameterGesture(id, "cutoff", engine::ParamEventKind::End, value),
              "the second window changes a knob");
        instance(*other)->patch = patch;
        check(other->capturePluginState(), "the second window saves its plug-in state");
        const auto head = History(other->store()).head();
        if (poll) first->tick(1000);
        const auto captured = first->capturePluginState();
        check(captured && first->pluginStateWarning().empty() && instance(*first)->patch == patch &&
                  std::abs(instance(*first)->getParam("cutoff").normalized - value) < 1e-6,
              "the open device follows the newer mix without a stale warning");
        check((captured || !first->error().empty()) && History(first->store()).head() == head,
              "saving the stale window cannot overwrite newer device edits");
        auto reopened = ui::ProjectDocument::open(path, false, loader, error);
        auto *device = reopened ? instance(*reopened) : nullptr;
        check(device && device->patch == patch && std::abs(device->getParam("cutoff").normalized - value) < 1e-6,
              "reopening preserves the other window's knob and opaque state");
    }
    instance(*first)->patch = 9;
    instance(*other)->patch = 10;
    check(other->capturePluginState(), "the second window saves while the first has a silent edit");
    first->tick(2000);
    const auto head = History(other->store()).head();
    check(!first->capturePluginState(id) && !first->error().empty() && instance(*first)->patch == 9 &&
              History(first->store()).head() == head,
          "a conflicting local patch stays live and cannot silently replace the newer save");
}

void outsideProjectEdits(const std::filesystem::path &path) {
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    StoreError issue{};
    auto other = Store::open(path, issue);
    check(doc && other, "SC-166: open the same project on two connections");
    if (!doc || !other)
        return;
    const auto rename = [](const char *name) {
        OpRequest request;
        request.opType = "track.rename";
        request.payload = {{"id", 4}, {"name", name}};
        return request;
    };
    const auto shown = [&](std::string_view name) {
        for (const auto &track : doc->view().current()->tracks)
            if (track->id == 4)
                return track->name == name;
        return false;
    };
    auto &ops = doc->ops();
    check(ops.submit(rename("Local")).ok && doc->synchronise(), "SC-166: establish a local edit");
    doc->tick(0);
    other->db().exec("UPDATE tracks SET name='From another program' WHERE id=4");
    doc->tick(500);
    check(shown("From another program"), "SC-166: a commit without a local journal callback reaches the view");
    check(OpJournal(*other).commit(rename("Outside")).ok, "SC-166: commit from a different connection");
    const auto head = History(*other).head();
    doc->tick(1000);
    const auto &tracks = doc->session().model().tracks;
    check(std::any_of(tracks.begin(), tracks.end(), [](const auto &track) {
              return track.id == 4 && track.name == "Outside";
          }), "SC-166: playback follows the same project as the window");
    check(shown("Outside") && doc->view().storeCurrent(doc->store()),
          "SC-166: the next frame shows the outside change without a local edit");
    const auto generation = doc->view().generation();
    doc->tick(2000);
    check(generation == doc->view().generation(), "SC-166: an idle frame does not reload the project");
    check(!ops.canUndo() && !ops.nextUndo(), "SC-166: the outside step is not the window's Undo");
    check(ops.submit(rename("Later")).ok && ops.undo().ok && shown("Outside") && ops.canRedo(),
          "SC-166: Undo of a later local edit restores the outside change");
    check(!ops.undo().ok && History(*other).head() == head, "SC-166: Undo stops at the other writer's step");
    check(OpJournal(*other).commit(rename("Between frames")).ok && !ops.undo().ok,
          "SC-166: Undo cannot take an unseen step between frames");
    doc->tick(3000);
    other->db().exec("BEGIN IMMEDIATE");
    const auto start = std::chrono::steady_clock::now();
    const auto busy = ops.submit(rename("Blocked"));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    other->db().exec("ROLLBACK");
    check(!busy.ok && !busy.error.empty() && elapsed < std::chrono::seconds(1) && shown("Between frames"),
          "SC-166: a writer lock refuses the edit promptly without changing the view");
    check(ops.submit(rename("After release")).ok && shown("After release"),
          "SC-166: editing resumes after release");
    auto agent = rename("Agent");
    agent.actor = Actor::Agent;
    check(OpJournal(*other).commit(agent).ok && ops.submit(rename("Before the next frame")).ok,
          "SC-166: an agent edit arrives immediately before a local edit");
    doc->tick(4000);
    check(ops.undo().ok && shown("Agent") && !ops.canUndo() && !ops.undo().ok,
          "SC-166: an intervening local commit does not hide the outside Undo boundary");
    check(ops.redo().ok && shown("Before the next frame"), "SC-166: the local step can still be redone");
}
void automaticDailyVersions(const std::filesystem::path &path) {
    constexpr std::int64_t noon = 1'761'566'400'000'000; // 27 October 2025, noon UTC
    constexpr std::int64_t day = 86'400'000'000;
    std::int64_t now = noon;
    int clockReads = 0;
    const auto clock = [&] {
        ++clockReads;
        return std::pair<std::int64_t, int>{now, 120};
    };
    std::string error;
    auto doc = ui::ProjectDocument::open(path, true, {}, error);
    check(doc != nullptr, "SC-156: open the document with a daily version clock");
    if (!doc)
        return;
    doc->setDailyHistoryClock(clock);
    const auto rename = [](ui::ProjectDocument &target, const char *name) {
        OpRequest request;
        request.opType = "track.rename";
        request.payload = {{"id", 4}, {"name", name}};
        return target.ops().submit(request).ok;
    };
    History history(doc->store());
    doc->tick(0);
    check(history.listSnapshots().empty() && clockReads == 0,
          "SC-156: opening or ticking an unchanged project does not take a daily snapshot");
    check(rename(*doc, "Monday edit"), "SC-156: create a committed edit");
    const auto generation = doc->view().generation();
    const auto operations = OpJournal(doc->store()).count();
    check(doc->synchronise(), "SC-156: synchronise the first edit of the local day");
    const auto first = history.listSnapshots();
    check(first.size() == 1 && first.front().automatic && first.front().opSeq == history.head() &&
              first.front().createdUtc == noon && first.front().name.ends_with("2025-10-27 14:00") &&
              OpJournal(doc->store()).count() == operations && doc->view().generation() == generation &&
              doc->view().storeCurrent(doc->store()),
          "SC-156: the first edit takes one dated version without an Undo step or stale view");
    if (first.empty())
        return;
    now += 60'000'000;
    check(rename(*doc, "Later on Monday") && doc->synchronise(), "SC-156: another edit on the same day");
    const auto later = history.listSnapshots();
    check(later.size() == 1 && later.front().id == first.front().id &&
              later.front().opSeq == history.head() && later.front().createdUtc == now &&
              doc->view().storeCurrent(doc->store()),
          "SC-156: later edits move the same daily version to the new state");
    now += day;
    const int beforeIdle = clockReads;
    doc->tick(1);
    check(history.listSnapshots().size() == 1 && clockReads == beforeIdle,
          "SC-156: the day changing on its own does not take a snapshot");
    check(rename(*doc, "Tuesday edit"), "SC-156: edit on the next day");
    doc->tick(2);
    const auto twoDays = history.listSnapshots();
    check(twoDays.size() == 2 && twoDays.front().id == first.front().id &&
              twoDays.back().createdUtc == now && twoDays.back().opSeq == history.head(),
          "SC-156: yesterday's version survives today's edit");
    check(doc->ops().undo().ok && doc->synchronise(), "SC-156: reflect today's Undo in its version");
    const auto afterUndo = history.listSnapshots();
    check(afterUndo.size() == 2 && afterUndo.back().opSeq == history.head(),
          "SC-156: Undo updates the current day's version without taking another");
    check(rename(*doc, "Last edit before closing"), "SC-156: commit an edit before the next window update");
    doc->flushDailyHistory();
    const auto closedHead = history.head();
    doc.reset();
    auto reopened = ui::ProjectDocument::open(path, false, {}, error);
    check(reopened != nullptr, "SC-156: reopen the project the next day");
    if (!reopened)
        return;
    now += day;
    reopened->setDailyHistoryClock(clock);
    reopened->tick(3);
    const auto persisted = History(reopened->store()).listSnapshots();
    check(persisted.size() == 2 && persisted.front().id == first.front().id &&
              persisted.back().opSeq == closedHead && reopened->view().storeCurrent(reopened->store()),
          "SC-156: closing keeps the last edit and reopening without changes takes no new snapshot");
}
void midiRecoveryAfterMove() {
#if !defined(_WIN32)
    namespace fs = std::filesystem;
    test::TempDirectory temp("ui_document", "moved-midi");
    const auto folder = temp.path() / "Open";
    fs::create_directory(folder);
    std::string error;
    auto doc = ui::ProjectDocument::open(folder / "Song.adi", true, {}, error);
    OpRequest arm;
    arm.opType = "track.setArm";
    arm.payload = {{"id", 2}, {"armed", true}};
    if (!doc || !doc->ops().submit(arm).ok || !doc->synchronise()) throw std::runtime_error("moved MIDI fixture");
    doc->enableRecordingRecovery();
    doc->prepare(48000, 64);
    fs::rename(folder, temp.path() / "Moved");
    fs::create_directory(folder);
    const bool started = doc->startRecording(0, 0, false);
    check(!started && doc->error() == kProjectMoved && fs::is_empty(folder),
          "MIDI recovery cannot open take files in the replacement folder");
    if (started) doc->settleRecording();
    doc->release();
#endif
}
int crashMidiTakeChild(std::string_view mode, const std::filesystem::path &project,
                       const std::filesystem::path &workFolder) {
    std::string error;
    auto doc = ui::ProjectDocument::open(project, false, {}, error);
    if (!doc) {
        std::fprintf(stderr, "crashMidiTakeChild open failed: %s\n", error.c_str());
        return 2;
    }
    doc->enableRecordingRecovery();
    const bool mixed = mode == "mixed-linear";
    const bool loop = mode == "midi-loop";
    const bool lateRelease = mode == "midi-drop";
    const auto set = [&](const char *type, Payload payload) {
        OpRequest req;
        req.opType = type;
        req.payload = std::move(payload);
        return doc->ops().submit(req).ok;
    };
    bool ready = set("track.setArm", {{"id", 2}, {"armed", true}}) &&
                 set("track.setMonitorMode", {{"id", 2}, {"mode", lateRelease ? 0 : 1}});
    if (lateRelease)
        ready = ready && set("track.setRecordQuantize", {{"id", 2}, {"on", false}});
    if (mixed)
        ready = ready && set("track.setArm", {{"id", 4}, {"armed", true}});
    if (loop) {
        ready = ready && set("transport.setLoop", {{"on", true}, {"start", 0}, {"end", textproj::kPPQ}});
    }
    if (!ready || !doc->synchronise()) {
        std::fprintf(stderr, "crashMidiTakeChild setup failed\n");
        return 3;
    }
    doc->prepare(48000, 64);
    if (!doc->startRecording(0, mixed ? 1 : 0, false, 0, media::pathUtf8(workFolder))) {
        std::fprintf(stderr, "crashMidiTakeChild startRecording failed: %s\n", doc->error().c_str());
        return 4;
    }
    std::array<float, 64> input{}, left{}, right{};
    input.fill(0.25f);
    const float *channels[]{input.data()};
    float *outputs[]{left.data(), right.data()};
    engine::AudioIo io;
    io.in = mixed ? channels : nullptr;
    io.numIn = mixed ? 1 : 0;
    io.out = outputs;
    io.numOut = 2;
    io.frames = 64;
    const auto block = [&] {
        doc->process(io);
        io.streamTimeSamples += io.frames;
        doc->tick(io.streamTimeSamples);
    };
    if (lateRelease) {
        // Record starts at stream frame 64. The driver delivers the previous key's release
        // after key 64, so dropping key 60 changes the index used by the later NoteOff.
        io.streamTimeSamples = 64;
        (void)doc->session().enqueueMidiInput(80, {0, engine::EventType::NoteOn, 0, 60, 8, 0, .8}, 55, 0);
    } else {
        block();
    }
    // Released note (key 64) + MPE expression + Mod Wheel CC + still-held note (key 67)
    (void)doc->session().enqueueMidiInput(96, {0, engine::EventType::NoteOn, 0, 64, 9, 0, 0.75}, 96, 0);
    if (lateRelease)
        (void)doc->session().enqueueMidiInput(104, {0, engine::EventType::NoteOff, 0, 60, 8, 0, .5}, 60, 0);
    (void)doc->session().enqueueMidiInput(112, {0, engine::EventType::NoteExpression, 0,
                                                static_cast<std::uint16_t>(ExpressionDim::Pressure), 9, 0, 0.6}, 112, 0);
    (void)doc->session().enqueueMidiInput(120, {0, engine::EventType::Controller, 0, 0, 0, 1, 0.5}, 120, 0);
    block();
    (void)doc->session().enqueueMidiInput(160, {0, engine::EventType::NoteOff, 0, 64, 9, 0, 0.4}, 160, 0);
    (void)doc->session().enqueueMidiInput(176, {0, engine::EventType::NoteOn, 0, 67, 10, 0, 0.85}, 176, 0);
    block();
    if (loop) {
        // Run past 1 beat (24000 samples at 48 kHz / 120 BPM) into pass 2, then play a note on pass 2.
        while (io.streamTimeSamples < 24128)
            block();
        (void)doc->session().enqueueMidiInput(io.streamTimeSamples + 16,
                                              {0, engine::EventType::NoteOn, 0, 72, 11, 0, 0.9},
                                              io.streamTimeSamples + 16, 0);
        block();
        (void)doc->session().enqueueMidiInput(io.streamTimeSamples + 16,
                                              {0, engine::EventType::NoteOff, 0, 72, 11, 0, 0.25},
                                              io.streamTimeSamples + 16, 0);
        block();
    } else {
        for (int b = 0; b < 4; ++b)
            block();
    }
    if (mixed) {
        // The audio writer runs on its own thread. Crash only once recorded frames are in the file: its header
        // alone is longer than 44 bytes, and Windows may list an open file with an old size, so read the file.
        const auto audioArrived = [&] {
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(workFolder, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->path().filename() != "take-0.wav")
                    continue;
                std::ifstream in(it->path(), std::ios::binary);
                const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                const auto data = bytes.find("data", 12);
                if (data != std::string::npos && bytes.size() >= data + 8 + 64 * 4)
                    return true;
            }
            return false;
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!audioArrived()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(stderr, "crashMidiTakeChild: no recorded audio reached the disk in 20 seconds\n");
                std::_Exit(38);
            }
            doc->tick(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    // Simulate an immediate process crash before Stop: no destructors, no stopRecording().
    std::_Exit(37);
}

void midiCrashRecovery(const std::filesystem::path &dir, const std::filesystem::path &executable) {
    namespace fs = std::filesystem;
    const auto exe = fs::canonical(executable);
    const auto findTakeIn = [](const fs::path &workFolder) -> std::optional<engine::recording_recovery::LaunchTake> {
        if (!fs::is_directory(workFolder))
            return std::nullopt;
        const auto root = fs::canonical(workFolder);
        for (const auto &take : recording::discoverInterrupted()) {
            std::error_code ec;
            if (fs::canonical(take.directory.parent_path(), ec) == root && !ec)
                return take;
        }
        return std::nullopt;
    };
    const auto runCase = [&](const char *mode, const char *slug, bool mixed, bool loop, bool corruptTail,
                             bool emptyAudio = false) {
        std::string error;
        const auto project = dir / (std::string(slug) + ".adi");
        const auto workFolder = dir / (std::string(slug) + "-work");
        {
            auto init = ui::ProjectDocument::open(project, true, {}, error);
            check(init != nullptr, "SC-680: create project for crash recovery");
            if (!init)
                return;
        }
        const auto child = scan::runProcess(exe, {"--crash-midi-take", mode, media::pathUtf8(project), media::pathUtf8(workFolder)});
        check(child.status == scan::ProcessStatus::Exited && child.exitCode == 37,
              "SC-680: recording child crashed mid-take before Stop");
        if (child.status != scan::ProcessStatus::Exited || child.exitCode != 37)
            return;
        if (corruptTail && fs::is_directory(workFolder)) {
            for (const auto &entry : fs::directory_iterator(workFolder)) {
                const auto journal = entry.path() / "midi.jsonl";
                if (fs::is_regular_file(journal)) {
                    std::ofstream out(journal, std::ios::app | std::ios::binary);
                    out << "{\"schema\":1,\"trun";
                }
            }
        }
        if (emptyAudio) {
            // As if the crash came before the first audio block was written: only the file's header is there.
            bool emptied = false;
            for (const auto &entry : fs::recursive_directory_iterator(workFolder)) {
                if (entry.path().filename() != "take-0.wav")
                    continue;
                std::string bytes;
                {
                    std::ifstream in(entry.path(), std::ios::binary);
                    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                const auto data = bytes.find("data", 12);
                if (data != std::string::npos) {
                    fs::resize_file(entry.path(), data + 8);
                    emptied = true;
                }
            }
            check(emptied, "SC-680: the interrupted take's audio file is cut back to its header");
        }
        const auto found = findTakeIn(workFolder);
        const bool hasTrack2 = found && std::ranges::find(found->tracks, std::int64_t{2}) != found->tracks.end();
        const bool hasTrack4 = !mixed || (found && std::ranges::find(found->tracks, std::int64_t{4}) != found->tracks.end());
        check(found.has_value() && hasTrack2 && hasTrack4 && !found->projectName.empty() && !found->trackNames.empty(),
              mixed ? "SC-680: launch discovery finds interrupted mixed audio+MIDI take with both tracks"
                    : loop ? "SC-680: launch discovery finds interrupted MIDI loop take even with truncated tail"
                           : "SC-680: launch discovery finds interrupted MIDI-only take");
        if (!found)
            return;
        auto doc = ui::ProjectDocument::open(project, false, {}, error);
        check(doc != nullptr, "SC-680: reopen project for recovery");
        if (!doc)
            return;
        const auto clipsBefore = doc->store().db().execAndGet("SELECT count(*) FROM clips").getInt();
        const auto undoBefore = doc->ops().nextUndo() ? doc->ops().nextUndo()->txnId : 0;
        check(doc->startTakeRecovery(*found) && doc->settleRecording(),
              "SC-680: Recover Interrupted Recording runs and settles");
        const auto landed = doc->takeLanded();
        const int expectedClips = mixed && !emptyAudio ? 2 : 1;
        const int clipsAfter = doc->store().db().execAndGet("SELECT count(*) FROM clips").getInt();
        check(landed && landed->ok && clipsAfter == clipsBefore + expectedClips,
              (std::string(mixed ? "SC-680: mixed recovery places both audio and MIDI clips"
                                 : "SC-680: MIDI recovery places the interrupted MIDI clip") +
               " (" + std::to_string(clipsAfter - clipsBefore) + " new, " + (landed ? landed->message : "nothing landed") + ")")
                  .c_str());
        check((landed && landed->message.find("None of its audio") != std::string::npos) == emptyAudio,
              "SC-680: recovery says so when, and only when, the take's audio never reached the disk");
        // Verify MIDI clip contents: key 64 (released + pressure) + key 67 (held across crash) + CC 1 (+ key 72 for loop).
        std::int64_t midiClipId = 0;
        {
            SQLite::Statement q(doc->store().db(), "SELECT id FROM clips WHERE track_id = 2 AND kind = 'midi' ORDER BY id DESC LIMIT 1");
            if (q.executeStep())
                midiClipId = q.getColumn(0).getInt64();
        }
        const auto details = midiClipId != 0 ? engine::readClipDetails(doc->store(), midiClipId, true, true) : engine::ClipDetailsRead{};
        const bool has64 = details.clip && std::ranges::any_of(details.clip->notes, [](const auto &n) {
            return n.key == 64 && n.velocity > 0 && n.durationTicks >= 1;
        });
        const bool has67 = details.clip && std::ranges::any_of(details.clip->notes, [](const auto &n) {
            return n.key == 67 && n.velocity > 0 && n.durationTicks >= 1;
        });
        const bool has72 = !loop || (details.clip && std::ranges::any_of(details.clip->notes, [](const auto &n) {
            return n.key == 72 && n.velocity > 0;
        }));
        const bool hasExpr = details.clip && !details.clip->noteExpressions.curves.empty();
        bool hasCc = false;
        if (midiClipId != 0) {
            const auto controls = controllers::readLanes(doc->store(), midiClipId);
            hasCc = std::ranges::any_of(controls.lanes, [](const auto &lane) {
                return lane.controller == 1 && !lane.points.empty();
            });
        }
        check(has64 && has67 && has72 && hasExpr && hasCc,
              loop ? "SC-680: recovered MIDI loop clip keeps notes from both passes, held note, expression and CC"
                   : "SC-680: recovered MIDI clip keeps released note, held note closed at crash, expression and CC");
        if (std::string_view(mode) == "midi-drop") {
            const auto ticks = [](std::int64_t frames) { return (frames * textproj::kPPQ + 12000) / 24000; };
            check(details.clip && details.clip->notes.size() == 2 &&
                      std::ranges::any_of(details.clip->notes, [&](const auto &note) {
                          return note.key == 64 && note.startTicks == ticks(32) &&
                                 note.durationTicks == ticks(96) - ticks(32) && note.releaseVelocity == 51;
                      }),
                  "SC-680: after dropping the pre-take key, recovery keeps the next key's release time and velocity");
        }
        // One Undo step removes the entire recovered take (both audio & MIDI when mixed).
        const auto undoAfter = doc->ops().nextUndo() ? doc->ops().nextUndo()->txnId : 0;
        check(undoAfter != undoBefore && doc->ops().undo().ok && doc->synchronise() &&
                  doc->store().db().execAndGet("SELECT count(*) FROM clips").getInt() == clipsBefore &&
                  (doc->ops().nextUndo() ? doc->ops().nextUndo()->txnId : 0) == undoBefore,
              "SC-680: recovered take is one single Undo step");
        // Never placed twice (even after Undo!).
        const bool refusedSecond = doc->startTakeRecovery(*found) && doc->settleRecording();
        const auto secondOutcome = doc->takeLanded();
        check(!refusedSecond || (secondOutcome && !secondOutcome->ok &&
                                 secondOutcome->message.find("already") != std::string::npos),
              "SC-680: recovered MIDI take is never placed twice");
        check(!findTakeIn(workFolder).has_value(),
              "SC-680: launch discovery no longer offers an already-recovered MIDI take");
    };
    runCase("midi-linear", "sc680-midi-linear", false, false, false);
    runCase("midi-drop", "sc680-midi-drop", false, false, false);
    runCase("mixed-linear", "sc680-mixed-linear", true, false, false);
    runCase("mixed-linear", "sc680-mixed-empty-audio", true, false, false, true);
    runCase("midi-loop", "sc680-midi-loop", false, true, true);
}

static bool documentLifetime(test::TempDirectory &temp);

int main(int argc, char **argv) {
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 2 && std::string_view(argv[1]) == "--sc09-render-only") {
        test::TempDirectory dir("ui_document", "sc09-render");
        overriddenAutomationInOfflineRenders(dir.path());
        unannouncedPatchReachesExportAndFreeze(dir.path());
        pluginWindowStateUndo(dir.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 5 && std::string_view(argv[1]) == "--crash-midi-take") {
        return crashMidiTakeChild(argv[2], media::pathFromUtf8(argv[3]), media::pathFromUtf8(argv[4]));
    }
    if (argc == 2 && std::string_view(argv[1]) == "--midi-recovery-only") {
        test::TempDirectory dir("ui_document", "midi-recovery");
        midiCrashRecovery(dir.path(), media::pathFromUtf8(argv[0]));
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--sc170-compaction-only") {
        test::TempDirectory dir("ui_document", "sc170-compaction");
        historyFileCompactionRespectsTransportAndClose(dir.path() / "sc170.adi");
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--phase-nudge-only") {
        test::TempDirectory dir("ui_document", "phase-nudge");
        phaseNudgeDuringPlayback(dir.path() / "phase-nudge.adi");
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--swap-zone-only") {
        test::TempDirectory dir("ui_document", "swap-zone");
        hotSwapLiveState(dir.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--hanging-notes-only") {
        test::TempDirectory dir("ui_document", "hanging-notes");
        hangingNotes(dir.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--drum-kit-only") {
        test::TempDirectory dir("ui_document", "kit");
        playDrumKit(dir.path());
        extractDrumChain(dir.path());
        drumReturnMixerGating(dir.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--utility-reference-only") {
        test::TempDirectory dir("ui_document", "utility-reference");
        chainUtilityChannels(dir.path());
        songFolderDevicePresets(dir.path());
        std::printf("%d checks, %d failures (Utility reference)\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--rack-defaults-only") {
        test::TempDirectory dir("ui_document", "rack-defaults");
        lowHighPreset(dir.path());
        chainFilterTypes(dir.path());
        compareFilterTypes(dir.path());
        chainUtilityChannels(dir.path());
        rackChainPresets(dir.path());
        trackDefaults(dir.path());
        trackRackDefaults(dir.path());
        std::printf("%d checks, %d failures (rack defaults)\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--outside-edits-only") {
        test::TempDirectory dir("ui_document", "outside-edits");
        outsideBuiltinSample(dir.path());
        outsideUndoLocalFirstEdit(dir.path());
        outsideReplacementDuringClone(dir.path());
        outsideDeviceReplacement(dir.path());
        outsideProjectEdits(dir.path() / "outside.adi");
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--newer-project-only") {
        test::TempDirectory dir("ui_document", "newer-project");
        newerProjectNotice(dir.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--refused-take-midi-only") {
        try {
            test::TempDirectory plain("ui_document", "recording_publication_refused_midi");
            test::TempDirectory looped("ui_document", "loop-publication-refused-midi");
            refusedRecordingKeepsMidi(plain.path(), false);
            refusedRecordingKeepsMidi(looped.path(), true);
            test::TempDirectory silent("ui_document", "recording_publication_refused_silent_midi");
            test::TempDirectory loopedSilent("ui_document", "loop-publication-refused-silent-midi");
            refusedRecordingKeepsMidi(silent.path(), false, false);
            refusedRecordingKeepsMidi(loopedSilent.path(), true, false);
            test::TempDirectory both("ui_document", "mixed-refuse-both");
            test::TempDirectory bothLoop("ui_document", "mixed-refuse-both-loop");
            refusedRecordingKeepsMidi(both.path(), false, true, true);
            refusedRecordingKeepsMidi(bothLoop.path(), true, true, true);
            test::TempDirectory releaseOnly("ui_document", "refused-release-only");
            refusedRecordingKeepsMidi(releaseOnly.path(), false, true, true, true);
            test::TempDirectory bothPunch("ui_document", "refused-both-punch");
            mixedPunchKeepsMidi(bothPunch.path(), false, true);
            test::TempDirectory missingInput("ui_document", "refused-missing-input");
            recordMidiWhenAudioFallsBeforeSongStart(missingInput.path(), true);
            test::TempDirectory punched("ui_document", "mixed-punch-outside");
            mixedPunchKeepsMidi(punched.path());
            test::TempDirectory partlyPunched("ui_document", "mixed-punch-partly-outside");
            mixedPunchKeepsMidi(partlyPunched.path(), true);
            test::TempDirectory lostLinear("ui_document", "lost-take-audio-linear");
            lostTakeAudioWarns(lostLinear.path(), false, false, true);
            test::TempDirectory keptLinear("ui_document", "kept-take-audio-linear");
            lostTakeAudioWarns(keptLinear.path(), false, false, false);
            test::TempDirectory lostLoop("ui_document", "lost-take-audio-loop");
            lostTakeAudioWarns(lostLoop.path(), true, false, true);
            test::TempDirectory lostLoopMidi("ui_document", "lost-take-audio-loop-midi");
            lostTakeAudioWarns(lostLoopMidi.path(), true, true, true);
            test::TempDirectory keptLoop("ui_document", "kept-take-audio-loop");
            lostTakeAudioWarns(keptLoop.path(), true, false, false);
        } catch (const std::exception &error) {
            check(false, error.what());
        }
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--refused-block-only") {
        test::TempDirectory dir("ui_document", "refused-block");
        refusedDeviceBlockKeepsTakeTime(dir.path());
        refusedDeviceBlockKeepsTakeTime(dir.path(), DeviceGap::RefusedAtStop);
        refusedDeviceBlockKeepsTakeTime(dir.path(), DeviceGap::Unmeasured);
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--recording-review-latency-only") {
        test::TempDirectory songStart("ui_document", "latency-at-song-start");
        test::TempDirectory shortMixed("ui_document", "short-mixed-latency");
        test::TempDirectory loopLatency("ui_document", "loop-latency");
        test::TempDirectory loopPassCount("ui_document", "loop-pass-count");
        test::TempDirectory calibrated("ui_document", "calibrated-loop");
        calibratedOverdub(calibrated.path());
        recordWithDeviceLatency(songStart.path(), 0);
        recordMidiWhenAudioFallsBeforeSongStart(shortMixed.path());
        loopRecordWithDeviceLatency(loopLatency.path());
        loopRecordCountsAudiblePasses(loopPassCount.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--playing-commit-only") {
        test::TempDirectory directory("ui_document", "playing-commit");
        commitKeepsClipSounding(directory.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--midi-held-note-only") {
        test::TempDirectory directory("ui_document", "record-midi-held");
        arrangementMidiRecordHeldNote(directory.path() / "held.adi");
        arrangementMidiLateReleaseAcrossWrap(directory.path() / "late-wrap.adi");
        recordedControllerLayouts(directory.path() / "tuned-record.adi", true);
        recordedControllerLayouts(directory.path() / "tuned-capture.adi", false);
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--midi-loop-only") {
        test::TempDirectory directory("ui_document", "midi-loop");
        arrangementMidiLoopRecord(directory.path() / "midi-only.adi", false);
        arrangementMidiLoopRecord(directory.path() / "mixed.adi", true);
        arrangementMidiReleaseTiming(directory.path() / "late-release.adi");
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--recording-gap-only") {
        try {
            test::TempDirectory xrun("ui_document", "recording-gap-xrun");
            test::TempDirectory oversized("ui_document", "recording-gap-oversized");
            deviceRecordingGap(xrun.path(), false);
            deviceRecordingGap(oversized.path(), true);
        } catch (const std::exception &error) {
            check(false, error.what());
        }
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--export-gate-only") {
        test::TempDirectory directory("ui_document", "export-gate");
        exportDocumentGate(directory.path());
        devicePresetExportGate(directory.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--export-blocks-only") {
        test::TempDirectory directory("ui_document", "export-blocks");
        browserInstrumentRenders(directory.path());
        unplayableRackExport(directory.path());
        unplayableRackFreeze(directory.path());
        drumRackBounce(directory.path());
        shownArmRenders(directory.path());
        shownNameRefusals(directory.path());
        selectionArmRenders(directory.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--track-render-only") {
        test::TempDirectory directory("ui_document", "track-render");
        trackRenderLifecycle(directory.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--plugin-window-state-only") {
        test::TempDirectory directory("ui_document", "plugin-window-state");
        hotSwapLiveState(directory.path());
        pluginWindowStateUndo(directory.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--fixture") {
        std::string error;
        auto doc = ui::ProjectDocument::open(ui::pathFromUtf8(argv[2]), true, {}, error);
        if (!doc) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--large-song-speed-only") {
        test::TempDirectory speedDir("ui_document", "large-song");
        largeSongResponse(speedDir.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--slow-open-only") {
        test::TempDirectory speedDir("ui_document", "slow-open");
        slowProjectOpen(speedDir.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--many-device-speed-only") {
        test::TempDirectory speedDir("ui_document", "many-device-tick");
        manyDeviceTickSpeed(speedDir.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--instrument-awake-only") {
        test::TempDirectory awakeDir("ui_document", "instrument-awake");
        selectedOrArmedInstrumentStaysAwake(awakeDir.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--many-track-memory-only") {
        test::TempDirectory memoryDir("ui_document", "many-track-memory");
        manyTrackMemory(memoryDir.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--changed-sample-save-only") {
        test::TempDirectory changedSampleDir("ui_document", "changed-sample");
        changedSampleStillSaves(changedSampleDir.path());
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--large-project-save-only") {
        test::TempDirectory saveDir("ui_document", "large-project-save");
        largeProjectSaveResponse(saveDir.path());
        return failures != 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--long-take-speed-only") {
        test::TempDirectory speedDir("ui_document", "long-take");
        longTakeStopResponse(speedDir.path());
        return failures != 0;
    }
    test::Groups groups(argc, argv, checks);
    if (groups.begin("files", "waveforms-and-backup")) {
        {
            test::TempDirectory waveDir("ui_document", "wave-detail");
            waveformDetail(waveDir.path());
        }
        projectBackupSchedule();
        {
            test::TempDirectory revisionDir("ui_document", "backup-revision");
            projectBackupRevision(revisionDir.path());
        }
        {
            test::TempDirectory syncDir("ui_document", "shared-storage");
            sharedStorageWarning(syncDir.path());
        }
        peakSpans();
        punchedWaveformBounds();
        recordedWaveformHandoff();
        reversedWaveform();
        {
            test::TempDirectory offsetDir("ui_document", "wave-offsets");
            waveformSourceOffsets(offsetDir.path());
        }
        {
            test::TempDirectory loopDir("ui_document", "loop-waveforms");
            waveformLoopRepeats(loopDir.path());
        }
        {
            test::TempDirectory bitDepthDir("ui_document", "record-bit-depth");
            recordingBitDepth(bitDepthDir.path());
        }
    }
    if (groups.begin("record", "automation")) {
        test::TempDirectory automationDir("ui_document", "automation-record");
        arrangementAutomation(automationDir.path());
        recordedAutomationLinear(automationDir.path());
        recordedAutomationHoldsWhileStationary(automationDir.path());
        test::TempDirectory dragLaunchDir("ui_document", "sc549-drag-launch");
        mixerDragAfterSessionLaunchKeepsOverride(dragLaunchDir.path());
        test::TempDirectory captureAutomationDir("ui_document", "capture-automation");
        captureDuringAutomation(captureAutomationDir.path());
    }
    if (groups.begin("record", "record-midi-audio")) {
        test::TempDirectory recordDir("ui_document", "record");
        test::TempDirectory externalInputDir("ui_document", "external-input");
        externalInputRecording(externalInputDir.path());
        test::TempDirectory resamplingDir("ui_document", "resampling");
        resamplingRecording(resamplingDir.path());
        test::TempDirectory trackInputDir("ui_document", "track-input");
        trackAudioInputRecording(trackInputDir.path());
        arrangementRecord(recordDir.path());
        test::TempDirectory midiRecordingDir("ui_document", "record-midi");
        arrangementMidiRecord(midiRecordingDir.path() / "midi.adi", false);
        arrangementMidiRecordHeldNote(midiRecordingDir.path() / "held.adi");
        arrangementMidiLateReleaseAcrossWrap(midiRecordingDir.path() / "late-wrap.adi");
        recordedControllerLayouts(midiRecordingDir.path() / "tuned-record.adi", true);
        recordedControllerLayouts(midiRecordingDir.path() / "tuned-capture.adi", false);
        adi::test::TempDirectory midiFilterDir("ui_document", "midi-input-filter");
        arrangementMidiRecord(midiFilterDir.path() / "midi.adi", false, false, true);
        test::TempDirectory mixedRecordingDir("ui_document", "record-mixed");
        arrangementMidiRecord(mixedRecordingDir.path() / "mixed.adi", true);
        test::TempDirectory quantizedRecordingDir("ui_document", "record-quantized-mixed");
        arrangementMidiRecord(quantizedRecordingDir.path() / "quantized-mixed.adi", true, true);
        arrangementMidiAutoTiming(recordDir.path() / "midi-auto.adi", false);
        arrangementMidiAutoTiming(recordDir.path() / "midi-auto-overdub.adi", true);
    }
    if (groups.begin("record", "midi-loop")) {
        test::TempDirectory midiLoopDir("ui_document", "midi-loop");
        arrangementMidiLoopRecord(midiLoopDir.path() / "midi-only.adi", false);
        arrangementMidiLoopRecord(midiLoopDir.path() / "mixed.adi", true);
        arrangementMidiReleaseTiming(midiLoopDir.path() / "late-release.adi");
        test::TempDirectory tripletDir("ui_document", "record-quantize-triplets");
        arrangementMidiRecordTriplets(tripletDir.path(), false);
        arrangementMidiRecordTriplets(tripletDir.path(), true);
    }
    if (groups.begin("takes", "punch")) {
        test::TempDirectory punchRecoveryDir("ui_document", "mixed-punch-recovery");
        mixedPunchKeepsMidi(punchRecoveryDir.path());
        test::TempDirectory partialPunchDir("ui_document", "mixed-punch-partial");
        mixedPunchKeepsMidi(partialPunchDir.path(), true);
    }
    if (groups.begin("takes", "lost-takes")) {
        test::TempDirectory lostLinearDir("ui_document", "lost-take-audio-linear");
        lostTakeAudioWarns(lostLinearDir.path(), false, false, true);
        test::TempDirectory keptLinearDir("ui_document", "kept-take-audio-linear");
        lostTakeAudioWarns(keptLinearDir.path(), false, false, false);
        test::TempDirectory lostLoopDir("ui_document", "lost-take-audio-loop");
        lostTakeAudioWarns(lostLoopDir.path(), true, false, true);
        test::TempDirectory lostLoopMidiDir("ui_document", "lost-take-audio-loop-midi");
        lostTakeAudioWarns(lostLoopMidiDir.path(), true, true, true);
        test::TempDirectory keptLoopDir("ui_document", "kept-take-audio-loop");
        lostTakeAudioWarns(keptLoopDir.path(), true, false, false);
    }
    if (groups.begin("takes", "latency")) {
        test::TempDirectory latencyDir("ui_document", "latency");
        test::TempDirectory calibrated("ui_document", "calibrated-loop");
        calibratedOverdub(calibrated.path());
        recordWithDeviceLatency(latencyDir.path());
        test::TempDirectory songStartLatencyDir("ui_document", "latency-at-song-start");
        recordWithDeviceLatency(songStartLatencyDir.path(), 0);
        test::TempDirectory shortMixedDir("ui_document", "short-mixed-latency");
        recordMidiWhenAudioFallsBeforeSongStart(shortMixedDir.path());
        test::TempDirectory wholeTakeDir("ui_document", "whole-take");
        takeIsWholeWhileTheOwnerWorks(wholeTakeDir.path());
        test::TempDirectory refusedBlockDir("ui_document", "refused-block");
        refusedDeviceBlockKeepsTakeTime(refusedBlockDir.path());
        refusedDeviceBlockKeepsTakeTime(refusedBlockDir.path(), DeviceGap::RefusedAtStop);
        refusedDeviceBlockKeepsTakeTime(refusedBlockDir.path(), DeviceGap::Unmeasured);
        test::TempDirectory dropoutsDir("ui_document", "dropouts");
        dropoutsWhileRecordingAreSaid(dropoutsDir.path());
        test::TempDirectory recoveredGapsDir("ui_document", "recovered-gaps");
        recoveredTakeSaysItsGaps(recoveredGapsDir.path());
        test::TempDirectory mixedLatencyDir("ui_document", "mixed-latency");
        mixedRecordingLatency(mixedLatencyDir.path());
        test::TempDirectory refusedPublicationDir{"ui_document", "recording_publication_refused"};
        refusedRecordingKeepsAudio(refusedPublicationDir.path());
        test::TempDirectory refusedMidiDir{"ui_document", "recording_publication_refused_midi"};
        refusedRecordingKeepsMidi(refusedMidiDir.path(), false);
        test::TempDirectory refusedSilentMidiDir{"ui_document", "recording_publication_refused_silent_midi"};
        refusedRecordingKeepsMidi(refusedSilentMidiDir.path(), false, false);
    }
    if (groups.begin("record", "loop")) {
        test::TempDirectory loopClockDir("ui_document", "loop-clock-admission");
        loopClockAdmission(loopClockDir.path());
        test::TempDirectory xrunDir("ui_document", "recording-gap-xrun");
        deviceRecordingGap(xrunDir.path(), false);
        test::TempDirectory oversizedDir("ui_document", "recording-gap-oversized");
        deviceRecordingGap(oversizedDir.path(), true);
        test::TempDirectory loopDir("ui_document", "loop");
        loopRecord(loopDir.path());
        test::TempDirectory loopLatencyDir("ui_document", "loop-latency");
        loopRecordWithDeviceLatency(loopLatencyDir.path());
        test::TempDirectory loopPassCountDir("ui_document", "loop-pass-count");
        loopRecordCountsAudiblePasses(loopPassCountDir.path());
        test::TempDirectory changedLoopClockDir("ui_document", "changed-loop-clock");
        loopRecord(changedLoopClockDir.path(), true);
        test::TempDirectory refusedLoopDir("ui_document", "loop-publication-refused");
        refusedRecordingKeepsAudio(refusedLoopDir.path(), true);
        test::TempDirectory refusedLoopMidiDir("ui_document", "loop-publication-refused-midi");
        refusedRecordingKeepsMidi(refusedLoopMidiDir.path(), true);
        test::TempDirectory refusedLoopSilentMidiDir("ui_document", "loop-publication-refused-silent-midi");
        refusedRecordingKeepsMidi(refusedLoopSilentMidiDir.path(), true, false);
        test::TempDirectory bothRefusedDir("ui_document", "mixed-refuse-both");
        test::TempDirectory bothLoopRefusedDir("ui_document", "mixed-refuse-both-loop");
        refusedRecordingKeepsMidi(bothRefusedDir.path(), false, true, true);
        refusedRecordingKeepsMidi(bothLoopRefusedDir.path(), true, true, true);
        test::TempDirectory releaseOnly("ui_document", "refused-release-only");
        refusedRecordingKeepsMidi(releaseOnly.path(), false, true, true, true);
        test::TempDirectory bothPunch("ui_document", "refused-both-punch");
        mixedPunchKeepsMidi(bothPunch.path(), false, true);
        test::TempDirectory missingInput("ui_document", "refused-missing-input");
        recordMidiWhenAudioFallsBeforeSongStart(missingInput.path(), true);
        test::TempDirectory countInDir("ui_document", "count-in");
        countInPositionFeedback(countInDir.path());
    }
    if (groups.begin("files", "save")) {
        test::TempDirectory guardDir("ui_document", "guard");
        saveAsKeepsTheTake(guardDir.path());
        test::TempDirectory afterDir("ui_document", "after-save-as");
        recordAfterSaveAs(afterDir.path());
        test::TempDirectory templateDir("ui_document", "default-project-template");
        defaultProjectTemplate(templateDir.path());
        test::TempDirectory unusableTemplateDir("ui_document", "unusable-project-template");
        defaultTemplateGraphFailure(unusableTemplateDir.path());
        test::TempDirectory firstSaveDir("ui_document", "first-save");
        firstSaveMovesTheTake(firstSaveDir.path());
        test::TempDirectory firstSaveReplacement("ui_document", "first-save-replacement");
        firstSaveMovesTheTake(firstSaveReplacement.path(), true);
        test::TempDirectory firstSaveHeld("ui_document", "first-save-held");
        firstSavePreservesLaterSourceEdits(firstSaveHeld.path());
        test::TempDirectory firstSaveUnwritable("ui_document", "first-save-unwritable");
        unwritableUntitledCleanupRetires(firstSaveUnwritable.path());
        test::TempDirectory firstSaveDeferred("ui_document", "first-save-deferred");
        deferredUntitledCleanupRunsOffUiThread(firstSaveDeferred.path());
        test::TempDirectory firstSaveCloseCleanup("ui_document", "first-save-close-cleanup");
        closingAfterDeferredUntitledCleanupRemovesUnnamedCopy(firstSaveCloseCleanup.path());
        test::TempDirectory saveInUseDir("ui_document", "save-in-use");
        saveWhileTheWindowIsUsed(saveInUseDir.path());
        test::TempDirectory cancelledRepeatDir("ui_document", "cancelled-repeat");
        cancelledRepeatOfAFirstSave(cancelledRepeatDir.path());
        test::TempDirectory changedSampleDir("ui_document", "changed-sample");
        changedSampleStillSaves(changedSampleDir.path());
    }
    if (groups.begin("files", "read-only")) {
        test::TempDirectory newerDir("ui_document", "newer-project");
        newerProjectNotice(newerDir.path());
        test::TempDirectory protectedDir("ui_document", "write-protected");
        writeProtectedProject(protectedDir.path());
        test::TempDirectory noSafetyCopyDir("ui_document", "no-safety-copy");
        projectWithoutSafetyCopy(noSafetyCopyDir.path());
        test::TempDirectory refusedDir("ui_document", "refused");
        discardRefusalSaid(refusedDir.path());
    }
    if (groups.begin("record", "playback")) {
        test::TempDirectory dragDir("ui_document", "drag");
        mixerDragHeard(dragDir.path());
        test::TempDirectory commitDir("ui_document", "commit");
        commitKeepsClipSounding(commitDir.path());
        test::TempDirectory metronomeLoopDir("ui_document", "metronome-loop");
        metronomeAndLoopPlayback(metronomeLoopDir.path());
        test::TempDirectory stoppedDir("ui_document", "stopped-commit");
        playRightAfterAStoppedCommit(stoppedDir.path());
    }
    if (groups.begin("large", "large-song")) {
        test::TempDirectory speedDir("ui_document", "large-song");
        largeSongResponse(speedDir.path());
    }
    if (groups.begin("render", "render")) {
        test::TempDirectory renderDir("ui_document", "track-render");
        trackRenderLifecycle(renderDir.path());
        test::TempDirectory armDir("ui_document", "manual-arm-history");
        manualArmHistory(armDir.path() / "manual-arm.adi");
        test::TempDirectory exportDir("ui_document", "export-gate");
        exportDocumentGate(exportDir.path());
        test::TempDirectory exportBlocksDir("ui_document", "export-blocks");
        browserInstrumentRenders(exportBlocksDir.path());
        unplayableRackExport(exportBlocksDir.path());
        unplayableRackFreeze(exportBlocksDir.path());
        drumRackBounce(exportBlocksDir.path());
        shownArmRenders(exportBlocksDir.path());
        shownNameRefusals(exportBlocksDir.path());
        selectionArmRenders(exportBlocksDir.path());
    }
    test::TempDirectory temp("ui_document", "lifetime");
    if (groups.begin("takes", "document-lifetime") && !documentLifetime(temp))
        return 1;
    groups.run("devices", "deviceGraphWorkers", [&] { deviceGraphWorkers(temp.path()); });
    groups.run("devices", "unusableFormatSaid", [&] { unusableFormatSaid(temp.path()); });
    groups.run("devices", "newerSongKeepsMpeOutput", [&] { newerSongKeepsMpeOutput(temp.path()); });
    groups.run("devices", "refusedBeginOwnership", [&] { refusedBeginOwnership(temp.path()); });
    groups.run("devices", "playbackProblemProjection", [&] { playbackProblemProjection(); });
    groups.run("devices", "interruptedStartup", [&] { interruptedStartup(temp.path()); });
    groups.run("devices", "heldOffAfterACrash", [&] { heldOffAfterACrash(temp.path()); });
    groups.run("devices", "rememberedRouteStartsANewInstance", [&] { rememberedRouteStartsANewInstance(temp.path()); });
    groups.run("devices", "importWithChoices", [&] { importWithChoices(temp.path()); });
    groups.run("devices", "pluginTouchPublication", [&] {
        pluginTouchPublication(temp.path() / "plugin-touch.adi");
    });
    groups.run("devices", "moveOrdinaryDevice", [&] {
        moveOrdinaryDevice(temp.path() / "move-device.adi");
    });
    groups.run("devices", "deviceRangeEdits", [&] {
        deviceRangeEdits(temp.path() / "device-range.adi");
    });
    groups.run("devices", "extractRackChain", [&] { extractRackChain(temp.path()); });
    groups.run("devices", "extractDrumChain", [&] { extractDrumChain(temp.path()); });
    groups.run("devices", "dropDeviceOnNewTrack", [&] { dropDeviceOnNewTrack(temp.path()); });
    groups.run("devices", "playDrumKit", [&] { playDrumKit(temp.path()); });
    groups.run("devices", "drumReturnMixerGating", [&] { drumReturnMixerGating(temp.path()); });
    groups.run("devices", "dropSampleInstrument", [&] { dropSampleInstrument(temp.path()); });
    groups.run("devices", "colorDeviceUndo", [&] { colorDeviceUndo(temp.path()); });
    groups.run("devices", "devicePresetRoundTrip", [&] { devicePresetRoundTrip(temp.path()); });
    groups.run("devices", "devicePresetExportGate", [&] { devicePresetExportGate(temp.path()); });
    groups.run("devices", "hotSwapLiveState", [&] {
        test::TempDirectory hotSwapStateDir("ui_document", "hot-swap-state");
        hotSwapLiveState(hotSwapStateDir.path());
    });
    groups.run("devices", "hangingNotes", [&] {
        test::TempDirectory hangingNotesDir("ui_document", "hanging-notes");
        hangingNotes(hangingNotesDir.path());
    });
    groups.run("presets", "pluginWindowStateUndo", [&] {
        test::TempDirectory pluginWindowStateDir("ui_document", "plugin-window-state");
        pluginWindowStateUndo(pluginWindowStateDir.path());
    });
    groups.run("presets", "compareDeviceSettings", [&] { compareDeviceSettings(temp.path()); });
    groups.run("presets", "builtinDeviceControls", [&] { builtinDeviceControls(temp.path()); });
    groups.run("presets", "builtinEqPairedGesture", [&] { builtinEqPairedGesture(temp.path()); });
    groups.run("presets", "builtinEqNameOnReopen", [&] { builtinEqNameOnReopen(temp.path()); });
    groups.run("presets", "trackDefaults", [&] { trackDefaults(temp.path()); });
    groups.run("presets", "trackRackDefaults", [&] { trackRackDefaults(temp.path()); });
    groups.run("presets", "rackChainPresets", [&] { rackChainPresets(temp.path()); });
    groups.run("presets", "lowHighPreset", [&] { lowHighPreset(temp.path()); });
    groups.run("presets", "chainFilterTypes", [&] { chainFilterTypes(temp.path()); });
    groups.run("presets", "compareFilterTypes", [&] { compareFilterTypes(temp.path()); });
    groups.run("presets", "chainUtilityChannels", [&] { chainUtilityChannels(temp.path()); });
    groups.run("presets", "deviceDefaultPresets", [&] { deviceDefaultPresets(temp.path()); });
    groups.run("presets", "songFolderDevicePresets", [&] { songFolderDevicePresets(temp.path()); });
    groups.run("large", "mixSurfacePublication", [&] {
        mixSurfacePublication(temp.path() / "mix-surface.adi");
    });
    groups.run("large", "capturedPluginState", [&] { capturedPluginState(temp.path()); });
    groups.run("large", "unannouncedPatchReachesExportAndFreeze", [&] {
        unannouncedPatchReachesExportAndFreeze(temp.path());
    });
    groups.run("large", "overriddenAutomationInOfflineRenders", [&] {
        overriddenAutomationInOfflineRenders(temp.path());
    });
    groups.run("large", "keptRedoReload", [&] {
        keptRedoReload(temp.path() / "kept-redo-reload.adi");
    });
    groups.run("large", "historyCompactsBetweenEdits", [&] {
        historyCompactsBetweenEdits(temp.path() / "history-compacts-between-edits.adi");
    });
    groups.run("large", "historyFileCompactionRespectsTransportAndClose", [&] {
        historyFileCompactionRespectsTransportAndClose(temp.path() / "sc170-compaction.adi");
    });
    groups.run("record", "phaseNudgeDuringPlayback", [&] {
        phaseNudgeDuringPlayback(temp.path() / "phase-nudge.adi");
    });
    groups.run("takes", "reportedDeviceLatency", [&] { reportedDeviceLatency(temp.path()); });
    groups.run("large", "selectedOrArmedInstrumentStaysAwake", [&] {
        selectedOrArmedInstrumentStaysAwake(temp.path());
    });
    groups.run("large", "slowProjectOpen", [&] { slowProjectOpen(temp.path()); });
    groups.run("large", "backgroundWorkersOpenReadOnly", [&] { backgroundWorkersOpenReadOnly(temp.path()); });
    groups.run("large", "manyDeviceTickSpeed", [&] { manyDeviceTickSpeed(temp.path()); });
    groups.run("takes", "midiCrashRecovery", [&] {
        midiCrashRecovery(temp.path(), media::pathFromUtf8(argv[0]));
    });
    if (!groups.complete()) return 2;
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

static bool documentLifetime(test::TempDirectory &temp) {
    midiRecoveryAfterMove();
    std::string error;
    Tone tone;
    auto doc = ui::ProjectDocument::open(temp.path() / "project.adi", true, {}, error);
    check(doc != nullptr, "New creates a playable project");
    if (!doc) {
        std::printf("%s\n", error.c_str());
        return false;
    }
    // New is the store's project root: four source tracks and Main.
    const auto *made = doc->view().current().get();
    // Its tracks are numbered ones, "# MIDI" and "# Audio", shown 1 MIDI ... 4 Audio (walk-B B13).
    const auto shownNew = made != nullptr ? ui::shownTrackNames(ui::SnapshotReader(doc->view().current()))
                                          : std::map<std::int64_t, std::string>{};
    check(made != nullptr && made->tracks.size() == 5 && made->findTrack(1) != nullptr &&
              made->findTrack(1)->kind == "master" && made->findTrack(2)->name == "# MIDI" &&
              made->findTrack(3)->name == "# MIDI" && made->findTrack(4)->name == "# Audio" &&
              made->findTrack(5)->name == "# Audio" && shownNew.size() == 5 && shownNew.at(2) == "1 MIDI" &&
              shownNew.at(3) == "2 MIDI" && shownNew.at(4) == "3 Audio" && shownNew.at(5) == "4 Audio" &&
              shownNew.at(1) == "Main",
          "SC-437: New opens as 1 MIDI, 2 MIDI, 3 Audio, 4 Audio and Main");
    check(doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == 0,
          "as the history's root: no op, no undo step");
    check(!doc->ops().canUndo() && !doc->ops().undo().ok && doc->session().model().tracks.size() == 5,
          "creating the project cannot be undone (Live 5.4.2)");
    OpRequest add;
    add.opType = "track.create";
    add.payload = {{"id", 8}, {"kind", "audio"}, {"name", "Tone"}};
    check(doc->ops().submit(add).ok && doc->synchronise(), "edit reaches Session and ProjectView");
    doc->session().setSourcesFor([&](std::int64_t id) {
        return id == 8 ? std::vector<engine::Node *>{&tone} : std::vector<engine::Node *>{};
    });
    check(doc->session().rebuild(), "source enters the real graph");
    doc->prepare(48000, 64);
    std::array<float, 64> l{}, r{};
    float *channels[]{l.data(), r.data()};
    engine::AudioIo io;
    io.out = channels;
    io.numOut = 2;
    io.frames = 64;
    doc->process(io);
    check(doc->mailbox().position() == 0, "stopped transport does not advance");
    check(doc->mailbox().post(ui::TransportMailbox::Command::Play), "UI queues play");
    std::array<float, 2048> render{};
    for (int b = 0; b < 16; ++b) {
        io.streamTimeSamples = b * 64;
        doc->process(io);
        for (int i = 0; i < 64; ++i) {
            render[static_cast<std::size_t>(b * 64 + i) * 2] = l[static_cast<std::size_t>(i)];
            render[static_cast<std::size_t>(b * 64 + i) * 2 + 1] = r[static_cast<std::size_t>(i)];
        }
    }
    check(doc->mailbox().playing() && doc->mailbox().position() == 1024,
          "real Session driver advances and feeds back");
    {
        audio::WavWriter file(temp.path() / "render.wav", 48000, 2, audio::WavFormat::Float32);
        file.write(render.data(), 1024);
        file.close();
    }
    audio::WavReader file(temp.path() / "render.wav");
    std::array<float, 2048> decoded{};
    check(file.read(decoded.data(), 1024) == 1024 && decoded == render,
          "file-only float render round trips exactly");
    check(bin(decoded, 157) < 1e-6, "far bin at floor before trusting peak");
    check(bin(decoded, 16) > .05, "750 Hz reaches actual master");
    doc->mailbox().post(ui::TransportMailbox::Command::Stop);
    doc->process(io);
    check(!doc->mailbox().playing() && doc->mailbox().position() == 1024,
          "stop reaches driver without advancing");
    check(doc->ops().undo().ok && doc->synchronise(), "undo refreshes the real engine");
    check(doc->session().model().tracks.size() == 5, "undo removes the added track and keeps the rest");
    check(doc->ops().redo().ok && doc->synchronise(), "redo restores graph rows");
    // Ctrl/Cmd+S takes a named snapshot (ADR-0203 d6, d13): history metadata, no op.
    const std::int64_t noon = 1'761'566'400'000'000; // 2025-10-27 12:00 UTC, in microseconds
    const auto opsBefore = doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
    const auto generation = doc->view().generation();
    check(doc->snapshotName(noon, 120) == "project 2025-10-27 14:00",
          "the prompt is pre-filled with the project's name and the local time");
    const auto taken = doc->takeSnapshot("Verse idea", noon, 120);
    check(taken.ok && taken.name == "Verse idea", "Take Snapshot names the current point");
    check(doc->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == opsBefore &&
              doc->view().generation() == generation &&
              doc->ops().nextUndo()->label != "Verse idea",
          "a snapshot is not an op, an edit or an undo step");
    check(History(doc->store()).listSnapshots().size() == 1, "and the history lists it");
    {
        test::TempDirectory daily("ui_document", "daily-versions");
        automaticDailyVersions(daily.path() / "versions.adi");
        closeChecksCheckpoint(daily.path());
        outsideAfterLocalKnob(daily.path());
        outsideDeferredKnob(daily.path());
        outsideWhenQuiet(daily.path());
        outsideBuiltinSample(daily.path());
        outsideUndoLocalFirstEdit(daily.path());
        outsideReplacementDuringClone(daily.path());
        outsideDeviceReplacement(daily.path());
        reopeningCloseWarning(daily.path());
        outsideFirstUndo(daily.path());
        outsideDeviceEdits(daily.path() / "outside-devices.adi");
        outsideProjectEdits(daily.path() / "outside.adi");
    }
    auto invalid = ui::ProjectDocument::open(temp.path() / "missing.adi", false, {}, error);
    check(!invalid && doc->session().loaded(), "failed Open leaves current document intact");
    check(!ui::ProjectDocument::open(doc->store().path(), true, {}, error),
          "New refuses overwrite");
    doc->release();
    doc.reset();
    {
        auto reopen = ui::ProjectDocument::open(temp.path() / "project.adi", false, {}, error);
        check(reopen && reopen->view().current()->tracks.size() == 6,
              "every edit is in the file once it closes; there is nothing to save");
        check(reopen && reopen->ops().undo().ok, "a reopened project undoes its edits");
        check(reopen && !reopen->ops().canUndo() && !reopen->ops().undo().ok,
              "but never its creation");
        check(reopen && reopen->ops().redo().ok, "and redoes them");
    }
    {
        // A project an earlier build made began its history with a "New project" step that made
        // Main: undo still stops there.
        const auto earlier = temp.path() / "earlier.adi";
        {
            StoreError madeError{};
            auto st = Store::create(earlier, madeError);
            check(st != nullptr, "a project as an earlier build made it");
            if (st) {
                engine::ProjectView pv;
                pv.refresh(*st);
                ui::OpSubmitter sub(*st, pv);
                OpRequest main;
                main.opType = "track.create";
                main.payload = {{"id", 1}, {"kind", "master"}, {"name", "Main"}};
                main.label = ui::kNewProjectLabel;
                check(sub.submit(std::move(main)).ok, "with Main made by its first step");
            }
        }
        auto old = ui::ProjectDocument::open(earlier, false, {}, error);
        check(old && !old->ops().canUndo() && !old->ops().undo().ok && old->view().current()->tracks.size() == 1,
              "that step is still the floor undo stops at");
    }
    for (int i = 0; i < 12; ++i) {
        auto opened = ui::ProjectDocument::open(temp.path() / "project.adi", false, {}, error);
        check(opened != nullptr, "repeated open/close lifecycle");
        if (opened) {
            opened->prepare(48000, 64);
            opened->process(io);
            opened->release();
        }
    }
    {
        // A dropped audio file (#308, N5): the document reads it and captures its pool row without
        // writing anything; the window's batch adds the clip; one commit, one undo step. New makes
        // four source tracks and Main; this fixture places the drop on a separate audio track.
        {
            // A file imported AFTER Save As has its pool row in the new file only: the waveform
            // worker follows the document there (the outside review of 18 November; on main it kept
            // reading the file the document was opened from, and the clip drew empty).
            auto moved = ui::ProjectDocument::open(temp.path() / "wave-before.adi", true, {}, error);
            check(moved != nullptr, "a project to save under another name");
            if (moved) {
                OpRequest audioTrack;
                audioTrack.opType = "track.create";
                audioTrack.payload = {{"id", 8}, {"kind", "audio"}, {"name", "Drums"}};
                check(moved->ops().submit(audioTrack).ok && moved->synchronise(), "an audio track before the save");
                check(moved->saveAs(temp.path() / "wave-after.adi") && moved->error().empty(), "Save As to a new file");
                const auto wav = temp.path() / "after-save.wav";
                {
                    std::array<float, 12000> samples{};
                    for (std::size_t i = 0; i < samples.size(); ++i)
                        samples[i] = static_cast<float>(std::sin(static_cast<double>(i) * .07) * .5);
                    audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
                    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
                }
                ui::AudioImport import;
                check(moved->prepareImport(wav.string(), 1'700'000'000'000'000, import), "the file read after the save");
                auto edit = ui::dropAudio(*moved->view().current(), 8, 0, "after", import);
                check(edit.refusal.empty() && moved->ops().submit(std::move(edit.ops)).ok && moved->synchronise(),
                      "its clip committed into the new file");
                auto &waves = moved->waveforms();
                const auto snapshot = moved->view().current();
                const auto *track = snapshot->findTrack(8);
                const bool there = track != nullptr && track->clips.size() == 1 && track->clips[0]->audio.has_value();
                check(snapshot != nullptr, "a snapshot after the drop");
                check(there, "the clip is on the track");
                if (there) {
                    const auto &clip = *track->clips[0];
                    (void)waves.peaks(*clip.audio);
                    for (int i = 0; i < 2000 && !(waves.idle() && waves.builds() > 0); ++i)
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    const auto built = waves.peaks(*clip.audio);
                    check(built != nullptr && built->finest().frames == 12000 && !built->finest().bins.empty() && waves.problem().empty(),
                          "a file imported after Save As gets its waveform");
                }
            }
        }
        auto dropped = ui::ProjectDocument::open(temp.path() / "drop.adi", true, {}, error);
        check(dropped != nullptr, "a project for the drop");
        if (dropped) {
            OpRequest audioTrack;
            audioTrack.opType = "track.create";
            audioTrack.payload = {{"id", 8}, {"kind", "audio"}, {"name", "Drums"}};
            check(dropped->ops().submit(audioTrack).ok && dropped->synchronise(), "an audio track");
            const auto wav = temp.path() / "kick.wav";
            {
                std::array<float, 24000> samples{};
                for (std::size_t i = 0; i < samples.size(); ++i)
                    samples[i] = static_cast<float>(std::sin(static_cast<double>(i) * .05) * .5);
                audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
                writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
            }
            const auto opsBeforeDrop = dropped->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
            ui::AudioImport import;
            check(dropped->prepareImport(wav.string(), 1'700'000'000'000'000, import) && import.mediaId == 1 &&
                      import.sampleRate == 48000 && import.frames == 24000 && import.media.opType == "media.import" &&
                      dropped->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == opsBeforeDrop &&
                      dropped->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
                  "prepareImport reads the file and captures its row, writing nothing");
            auto edit = ui::dropAudio(*dropped->view().current(), 8, 0, "kick", import);
            check(edit.refusal.empty() && edit.ops.size() == 3 && dropped->ops().submit(std::move(edit.ops)).ok &&
                      dropped->synchronise(),
                  "the pool row, the clip and its audio commit together");
            const auto *track = dropped->view().current()->findTrack(8);
            check(track != nullptr && track->clips.size() == 1 && track->clips[0]->name == "kick" &&
                      dropped->ops().nextUndo() && dropped->ops().nextUndo()->opCount == 3 &&
                      dropped->ops().nextUndo()->label == "Insert Audio Clip",
                  "the clip is on the track, one undo step");
            dropped->prepare(48000, 64);
            check(dropped->mailbox().post(ui::TransportMailbox::Command::Play), "play");
            std::array<float, 64> left{}, right{};
            float *dropChannels[] = {left.data(), right.data()};
            engine::AudioIo out;
            out.out = dropChannels;
            out.numOut = 2;
            out.frames = 64;
            bool heard = false;
            for (int block = 0; block < 64 && !heard; ++block) {
                out.streamTimeSamples = block * 64;
                dropped->process(out);
                // The clip's reader fills on the message thread, as #308's own test primes it. A held
                // Play (DF-E64) leaves the transport stopped until its pages are in, so the pages primed
                // are the playing target's, which is what the held Play waits for.
                if (auto *clips = dropped->session().clips()) {
                    engine::Transport target = dropped->session().transport();
                    target.play();
                    (void)clips->primeAt(target);
                }
                for (const float v : left)
                    heard = heard || std::abs(v) > 1.e-4f;
            }
            check(heard, "and it plays");
            dropped->release();
            {
                // Its waveform (N40, #404): the first request queues the file and draws nothing; the
                // worker builds its peaks once, through its own read-only store; the second request is
                // served from memory; a new generation that still uses the file keeps them, and one
                // that no longer does drops them.
                auto &waves = dropped->waveforms();
                const auto snapshot = dropped->view().current();
                const auto &clip = *snapshot->findTrack(8)->clips[0];
                const auto hash = clip.audio && clip.audio->mediaInfo ? clip.audio->mediaInfo->contentHash : std::string{};
                const bool first = clip.audio && waves.peaks(*clip.audio) == nullptr;
                for (int i = 0; i < 2000 && !(waves.idle() && waves.builds() > 0); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                const auto built = clip.audio ? waves.peaks(*clip.audio) : nullptr;
                check(first && !hash.empty() && built != nullptr && built->finest().contentHash == hash &&
                          built->finest().sampleRate == 48000 && built->finest().channels == 1 && built->finest().frames == 24000 &&
                          !built->finest().bins.empty() && waves.builds() == 1 && waves.delivered() == 1 && waves.problem().empty(),
                      "the worker builds the file's peaks once: none drawn at the first request, there at the next");
                const auto again = waves.peaks(*clip.audio);
                for (int i = 0; i < 20; ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                check(again == built && waves.builds() == 1, "the second request is served from memory, nothing built");
                waves.follow(*snapshot, 1001);
                check(waves.holds(hash) && waves.peaks(*clip.audio) == built,
                      "a new generation that still uses the file keeps its peaks");
                OpRequest rename;
                rename.opType = "track.rename";
                rename.payload = {{"id", 8}, {"name", "Kick"}};
                check(dropped->ops().submit(rename).ok, "an edit elsewhere");
                waves.follow(*dropped->view().current(), 1002);
                check(waves.holds(hash), "and so does the edit's");
                check(dropped->ops().undo().ok && dropped->ops().undo().ok && dropped->synchronise(), "undo the drop");
                waves.follow(*dropped->view().current(), 1003);
                check(!waves.holds(hash) && waves.builds() == 1, "a generation without the clip drops its peaks");
                check(dropped->ops().redo().ok && dropped->synchronise(), "redo the drop");
            }
            check(dropped->ops().undo().ok && dropped->synchronise() &&
                      dropped->view().current()->findTrack(8)->clips.empty() &&
                      dropped->store().db().execAndGet("SELECT count(*) FROM media_files").getInt() == 0,
                  "one undo removes the clip, its audio and the new pool row");
            ui::AudioImport none;
            check(!dropped->prepareImport((temp.path() / "missing.wav").string(), 1, none) && !dropped->error().empty(),
                  "a file that can't be read is refused, with a reason");
        }
    }
    {
        // Save a Copy (Live 12 manual 5.4.1), Collect All and Save (5.7) and Collect and Export (ADI's,
        // MR 11.3) from the document (A4, N30). The copy opens and the open project stays where it is;
        // collecting brings an outside file into `audio/` beside the project and the view re-reads it;
        // the export runs on its own worker and leaves the project as it was. No ZIP is opened here.
        const auto home = temp.path() / "collect";
        std::filesystem::create_directories(home / "outside");
        auto copying = ui::ProjectDocument::open(home / "song.adi", true, {}, error);
        check(copying != nullptr, "a project to copy and collect");
        if (copying) {
            const auto wav = home / "outside" / "snare.wav";
            {
                std::array<float, 4800> samples{};
                for (std::size_t i = 0; i < samples.size(); ++i)
                    samples[i] = static_cast<float>(std::sin(static_cast<double>(i) * .1) * .4);
                audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Pcm16);
                writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
            }
            ui::AudioImport import;
            auto ok = copying->prepareImport(wav.string(), 1'700'000'000'000'000, import);
            auto edit = ui::dropAudio(*copying->view().current(), 4, 0, "snare", import);
            check(ok && edit.refusal.empty() && copying->ops().submit(std::move(edit.ops)).ok && copying->synchronise(),
                  "an outside file dropped on 3 Audio");
            const auto copy = home / "copy.adi";
            check(copying->saveCopy(copy) && copying->error().empty() && std::filesystem::exists(copy) &&
                      std::filesystem::equivalent(copying->store().path(), home / "song.adi") && copying->name() == "song",
                  "Save a Copy writes a second project, and the open one stays where it is");
            {
                StoreError opened{};
                auto copied = Store::open(copy, opened, true);
                check(copied && opened == StoreError::Ok &&
                          copied->db().execAndGet("SELECT count(*) FROM tracks").getInt() ==
                              copying->store().db().execAndGet("SELECT count(*) FROM tracks").getInt(),
                      "the copy opens, with the same tracks");
            }
            check(!copying->saveCopy(copy) && copying->error().find("already exists") != std::string::npos,
                  "a copy over an existing file is refused, with the name");
            const auto collectGeneration = copying->view().generation();
            check(copying->collectAllAndSave() && copying->error().empty() && copying->view().generation() > collectGeneration,
                  "Collect All and Save succeeds, and the view reads the project again");
            std::size_t collected = 0;
            if (std::filesystem::is_directory(home / "audio"))
                for ([[maybe_unused]] const auto &entry : std::filesystem::directory_iterator(home / "audio"))
                    ++collected;
            check(collected == 1 &&
                      copying->store().db().execAndGet("SELECT rel_path FROM media_files").getString().rfind("audio/", 0) == 0,
                  "the outside file is in audio/ beside the project, and the pool points at it there");
            const auto archive = home / "song.zip";
            const auto opsBeforeExport = copying->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
            ui::ProjectDocument::ExportJob job;
            check(copying->prepareCollectAndExport(archive, job) && copying->error().empty() && job.zip == archive &&
                      std::filesystem::equivalent(job.project, copying->store().path()),
                  "Collect and Export is prepared on the message thread: the project's file and the ZIP");
            // The app runs it on a worker of its own while the project stays open and writable.
            StoreFileResult exported;
            std::thread worker([&] { exported = ui::ProjectDocument::runCollectAndExport(job); });
            worker.join();
            if (!exported.ok)
                std::printf("export: %s\n", exported.error.c_str());
            check(exported.ok && std::filesystem::exists(archive) &&
                      copying->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == opsBeforeExport,
                  "run on a worker, it writes the ZIP and leaves the project unchanged");
            ui::ProjectDocument::ExportJob again;
            check(!copying->prepareCollectAndExport(archive, again) && copying->error().find("already exists") != std::string::npos,
                  "an export over an existing file is refused before it starts");
            copying->release();
        }
    }
    {
        // New captures the registry's recording defaults for its four tracks (#397, N31).
        const ui::RecordingDefaults defaults{"off", false};
        auto fresh = ui::ProjectDocument::open(temp.path() / "defaults.adi", true, {}, error, &defaults);
        check(fresh != nullptr, "a new project with recording defaults");
        if (fresh) {
            const auto options = readTrackRecordingOptions(fresh->store());
            bool all = options.size() >= 4;
            for (const auto &[id, o] : options)
                all = all && !o.recordEnabled && !o.keepMonitoringLatency;
            check(all && !fresh->ops().canUndo(), "New stores Rec-Q Free and Keep Monitoring Latency off on its tracks, in the root");
            fresh->release();
        }
    }
    {
        // SC-562 (ADR-0286 d7): while 1.32 is staged a song has no triplet table, so a triplet default
        // gives New and a new track its straight base instead of a refused step.
        const ui::RecordingDefaults triplets{"1/16T", true};
        auto fresh = ui::ProjectDocument::open(temp.path() / "triplets.adi", true, {}, error, &triplets);
        check(fresh != nullptr && readTrackRecordingOptions(fresh->store()).at(2).recordGrid == "1/16",
              "New with a 1/16T default records on straight 1/16 while 1.32 is staged");
        if (fresh)
            fresh->release();
        auto plain = ui::ProjectDocument::open(temp.path() / "drop-triplets.adi", true, {}, error);
        check(plain != nullptr, "a new project to drop a device into");
        // Every built-in instrument needs Pd; a build without it has no device to drop.
        const auto *oneShot = findBuiltin("org.adidaw.builtin.oneshot");
        if (plain && oneShot != nullptr && oneShot->available) {
            const ui::RecordingDefaults eighth{"1/8+1/8T", true};
            const bool added = plain->insertBuiltin("org.adidaw.builtin.oneshot", 0, {}, &eighth);
            const auto selected = plain->sessionState().selection().track;
            const auto options = readTrackRecordingOptions(plain->store());
            check(added && options.contains(selected) && options.at(selected).recordGrid == "1/8" &&
                      options.at(selected).recordEnabled,
                  "a device dropped with a 1/8+1/8T default makes its track on straight 1/8 while 1.32 is staged");
        }
        if (plain)
            plain->release();
    }
    {
        // Save As (Live 12 manual 5.4.1, 41.3; ADR-0203 d6; N3): the project carries on in the new
        // file, its history with it, and the old file keeps what it had. No audio media here:
        // relocating media is what fails on macOS, and this suite runs there.
        const auto before = temp.path() / "before.adi";
        auto saving = ui::ProjectDocument::open(before, true, {}, error);
        check(saving != nullptr, "a project to save as");
        if (saving) {
            OpRequest first;
            first.opType = "track.create";
            first.payload = {{"id", 8}, {"kind", "audio"}, {"name", "Before"}};
            check(saving->ops().submit(first).ok && saving->synchronise(), "an edit before Save As");
            const auto opsBeforeSave = saving->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
            const auto folder = temp.path() / "saved";
            std::filesystem::create_directories(folder);
            const auto after = folder / "after.adi";
            const auto generationBefore = saving->view().generation();
            check(saving->saveAs(after) && saving->error().empty() && saving->warning().empty() &&
                      std::filesystem::equivalent(saving->store().path(), after) && saving->name() == "after",
                  "Save As writes the new file and the document carries on in it, under its name");
            check(saving->snapshotName(noon, 120) == "after 2025-10-27 14:00",
                  "the Take Snapshot prompt is pre-filled with the new name");
            // The re-read the Store header asks for after a Save As: a new generation of the
            // view, which the session has already caught up with.
            check(saving->view().generation() > generationBefore && saving->synchronise() &&
                      saving->view().current()->findTrack(8) != nullptr &&
                      saving->session().model().tracks.size() == 6,
                  "the view and the session read the new file");
            OpRequest second;
            second.opType = "track.create";
            second.payload = {{"id", 9}, {"kind", "audio"}, {"name", "After"}};
            check(saving->ops().submit(second).ok && saving->synchronise() &&
                      saving->view().current()->tracks.size() == 7,
                  "the next edit lands in the new file");
            {
                StoreError opened{};
                auto old = Store::open(before, opened, true);
                check(old && opened == StoreError::Ok &&
                          old->db().execAndGet("SELECT count(*) FROM tracks").getInt() == 6 &&
                          old->db().execAndGet("SELECT count(*) FROM ops").getInt() == opsBeforeSave,
                      "and the old file is unchanged");
            }
            check(saving->ops().undo().ok && saving->synchronise() && saving->ops().undo().ok &&
                      saving->synchronise() && saving->view().current()->tracks.size() == 5 &&
                      saving->session().model().tracks.size() == 5,
                  "undo still reaches the edit made before Save As");
            check(!saving->saveAs(before) && saving->error().find("already exists") != std::string::npos &&
                      std::filesystem::equivalent(saving->store().path(), after) && saving->name() == "after",
                  "an existing destination is refused with its reason, and nothing moves");
            check(!saving->saveAs(temp.path() / "nowhere" / "lost.adi") && !saving->error().empty() &&
                      std::filesystem::equivalent(saving->store().path(), after),
                  "a folder that does not exist is refused with the store's reason");
            check(saving->ops().redo().ok && saving->synchronise() && saving->view().current()->tracks.size() == 6,
                  "and the history still redoes after a refusal");
            std::error_code identityError;
            const auto wrongTarget = media::readFileIdentity(after, identityError);
            const auto target = media::readFileIdentity(before, identityError);
            check(wrongTarget && target && !saving->saveAs(before, false, StoreFileCollision::ReplaceConfirmed, &*wrongTarget) &&
                      std::filesystem::equivalent(saving->store().path(), after) &&
                      media::readFileIdentity(before, identityError) == target,
                  "the dialog's approval cannot replace a different file at the chosen path");
            check(saving->ops().submit(second).ok && saving->synchronise(), "an edit to distinguish the replacement");
            check(target && saving->saveAs(before, false, StoreFileCollision::ReplaceConfirmed, &*target) &&
                      std::filesystem::equivalent(saving->store().path(), before) && saving->name() == "before" &&
                      saving->store().db().execAndGet("SELECT count(*) FROM tracks").getInt() == 7,
                  "confirmed Save As replaces the approved closed project and switches the current document");
        }
    }
    {
        // Color Cab's sample slot (D5; N28, #414): a fixture WAV assigned to Impulse is one undo step
        // and reads back; a moved file reads missing; Clear empties the slot. With Pd off the engine
        // refuses, with its reason.
        auto cab = ui::ProjectDocument::open(temp.path() / "color-cab.adi", true, {}, error);
        check(cab != nullptr, "a project for Color Cab's sample");
        if (cab) {
            const auto wav = temp.path() / "impulse.wav";
            {
                std::vector<float> silence(256);
                audio::WavWriter writer(wav, 48000, 1, audio::WavFormat::Float32);
                writer.write(silence.data(), 256);
            }
#if ADI_WITH_PD
            check(cab->insertBuiltin("org.adidaw.builtin.color-cab", 4, std::nullopt), "Color Cab on 3 Audio");
            const auto device = cab->store().db().execAndGet("SELECT id FROM devices WHERE name = 'Color Cab'").getInt64();
            const auto slotOf = [&]() -> const engine::SampleSlotNode * {
                for (const auto &slot : cab->view().current()->sampleSlots)
                    if (slot && slot->deviceId == device && slot->slot == 1)
                        return slot.get();
                return nullptr;
            };
            // Every outcome of `ParamOps::appliedState`: this document has no loader for built-ins, so
            // the device has no live instance here and the call lands on `unknownDevice`; in the app
            // the instance takes the state. What is checked is that the window hands it over.
            const auto handed = [&] {
                const auto &st = cab->parameterStats();
                return st.statesApplied + st.statesAppliedEqual + st.statesCleared + st.statesRefused + st.unknownDevice;
            };
            const auto appliedBefore = handed();
            cab->copyImportedMedia = [] { return false; }; // exercise missing media in an in-place slot
            check(cab->assignSample(device, 1, wav, 7) && cab->ops().nextUndo() &&
                      cab->ops().nextUndo()->label == "Assign device sample",
                  "a fixture WAV assigned to Impulse, one step named Assign device sample");
            check(slotOf() != nullptr && !slotOf()->empty && !slotOf()->missing && slotOf()->name == "Impulse",
                  "the snapshot reads it back: Impulse, holding a sample, its file present");
            check(handed() > appliedBefore,
                  "the new state is handed to the live device (ParamOps::appliedState), as the engine's contract asks");
            check(cab->ops().undo().ok && cab->synchronise() && (slotOf() == nullptr || slotOf()->empty),
                  "one undo empties the slot again");
            check(cab->ops().redo().ok && cab->synchronise() && slotOf() != nullptr && !slotOf()->empty, "redo assigns it again");
            std::filesystem::rename(wav, temp.path() / "impulse-moved.wav");
            cab->view().refresh(cab->store());
            check(slotOf() != nullptr && slotOf()->missing, "a moved file reads missing");
            check(cab->clearSample(device, 1) && slotOf() != nullptr && slotOf()->empty, "Clear empties the slot");
#else
            cab->store().db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(40,'internal',"
                                   "'org.adidaw.builtin.color-cab','Color Cab')");
            std::vector<OpRequest> make(2);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 40}, {"track", 4}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 40}, {"chain", 40}, {"ord", 0}, {"ref", 40}, {"name", "Color Cab"}, {"latency", 0}};
            check(cab->ops().submit(std::move(make)).ok && cab->synchronise(), "Color Cab's rows, with Pd off");
            check(!cab->assignSample(40, 1, wav, 7) && !cab->error().empty(),
                  "with Pd off the assignment is refused, with the engine's reason");
#endif
            cab->release();
        }
    }
    {
        // A built-in device from the browser (D4; N15, #395): Auto Filter onto a track with no chain
        // makes the plug-in reference, the chain and the device in one undo step, and undo removes
        // all three; with Pd off the load is refused with the catalogue's reason.
        auto built = ui::ProjectDocument::open(temp.path() / "builtin.adi", true, {}, error);
        check(built != nullptr, "a project for a built-in device");
        if (built) {
            const auto count = [&](const char *sql) { return built->store().db().execAndGet(sql).getInt(); };
            [[maybe_unused]] const auto refs = count("SELECT count(*) FROM plugin_refs");
            [[maybe_unused]] const auto chains = count("SELECT count(*) FROM device_chains");
            const auto devices = count("SELECT count(*) FROM devices");
#if ADI_WITH_PD
            check(count("SELECT count(*) FROM device_chains WHERE track_id = 2") == 0 &&
                      built->insertBuiltin("org.adidaw.builtin.auto-filter", 2, std::nullopt),
                  "Auto Filter loads onto 1 MIDI, which has no chain");
            check(count("SELECT count(*) FROM plugin_refs") == refs + 1 &&
                      count("SELECT count(*) FROM device_chains") == chains + 1 &&
                      count("SELECT count(*) FROM devices") == devices + 1 &&
                      built->ops().nextUndo()->label == "Insert Auto Filter",
                  "the reference, the chain and the device, in one step named Insert Auto Filter");
            check(built->ops().undo().ok && built->synchronise() && count("SELECT count(*) FROM plugin_refs") == refs &&
                      count("SELECT count(*) FROM device_chains") == chains &&
                      count("SELECT count(*) FROM devices") == devices,
                  "one undo removes all three");
#else
            check(!built->insertBuiltin("org.adidaw.builtin.auto-filter", 2, std::nullopt) &&
                      built->error().find("not available") != std::string::npos &&
                      count("SELECT count(*) FROM devices") == devices,
                  "with Pd off, the load is refused with the catalogue's reason");
#endif
            built->release();
        }
    }
    {
        auto external = ui::ProjectDocument::open(temp.path() / "external-plugin.adi", true, test::knobsLoader(), error);
        check(external != nullptr, "a fresh document for external insertion");
        if (external) {
            rows::PluginRef plugin;
            plugin.format = "clap";
            plugin.uid = test::kKnobsUid;
            plugin.name = "External knobs";
            plugin.subtype = "instrument";
            check(external->insertPlugin(plugin, 2), "the external insert entry point loads the resolved plug-in on MIDI");
            const auto& devices = external->session().model().devices;
            const auto found = std::find_if(devices.begin(), devices.end(),
                [](const rows::Device& row) { return row.name == "External knobs"; });
            const auto* instance = found == devices.end() ? nullptr : external->session().instanceFor(found->id);
            const auto undo = external->ops().nextUndo();
            check(instance && instance->loaded() && undo && undo->label == "Insert External knobs",
                  "the inserted instance is realized in the Session and offered as one Undo");
            check(external->ops().undo().ok && external->synchronise() &&
                  external->store().db().execAndGet("SELECT count(*) FROM plugin_refs WHERE uid='" +
                      std::string(test::kKnobsUid) + "'").getInt() == 0,
                  "one document Undo removes the external plug-in reference and instance");
            external->release();
        }
    }
    {
        // Live's load of a plug-in instrument (walk-A A26, DF-W52): onto a MIDI track only, and in place
        // of the track's instrument, in one undo step.
        auto live = ui::ProjectDocument::open(temp.path() / "load-plugin.adi", true, test::knobsLoader(), error);
        check(live != nullptr, "a fresh document for loading plug-ins as Live does");
        if (live) {
            auto &db = live->store().db();
            const auto onTrack = [&db](int track) {
                return db.execAndGet("SELECT count(*) FROM devices JOIN device_chains ON device_chains.id = "
                                     "devices.chain_id WHERE device_chains.track_id = " + std::to_string(track)).getInt();
            };
            const auto deviceOn = [&db](int track) {
                return db.execAndGet("SELECT COALESCE(MAX(devices.id), 0) FROM devices JOIN device_chains ON "
                                     "device_chains.id = devices.chain_id WHERE device_chains.track_id = " +
                                     std::to_string(track)).getInt64();
            };
            const auto setArmed = [&](std::int64_t track, bool armed) {
                OpRequest op;
                op.opType = "track.setArm";
                op.payload = {{"id", track}, {"armed", armed}};
                return live->ops().submit(std::move(op)).ok && live->synchronise();
            };
            rows::PluginRef synth;
            synth.format = "clap";
            synth.uid = test::kKnobsUid;
            synth.name = "First synth";
            synth.subtype = "instrument";
            const auto opsHeld = db.execAndGet("SELECT count(*) FROM ops").getInt();
            check(!live->loadPlugin(synth, 4, {}, nullptr, true) &&
                      live->error() == "First synth is an instrument: load it onto a MIDI track" && onTrack(4) == 0 &&
                      db.execAndGet("SELECT count(*) FROM ops").getInt() == opsHeld,
                  "a plug-in instrument is refused on an audio track, and nothing is written");
            check(!live->loadPlugin(synth, 1, {}, nullptr, true) && onTrack(1) == 0, "and on Main");
            check(setArmed(4, true), "arm the audio track before inserting the first instrument");
            check(live->loadPlugin(synth, 2, {}, nullptr, true) && onTrack(2) == 1 &&
                      live->recordStates().at(2).armed && !live->recordStates().at(4).armed &&
                      live->ops().nextUndo() && live->ops().nextUndo()->label == "Insert First synth",
                  "with Exclusive Arm, the first instrument arms its MIDI track and disarms the audio track in the insert step");
            check(live->ops().undo().ok && live->synchronise() && onTrack(2) == 0 &&
                      !live->recordStates().at(2).armed && live->recordStates().at(4).armed,
                  "one Undo removes the instrument and restores both arms");
            check(live->ops().redo().ok && live->synchronise() && onTrack(2) == 1 &&
                      live->recordStates().at(2).armed && !live->recordStates().at(4).armed,
                  "one Redo loads the instrument and restores its exclusive arm");
            const auto first = deviceOn(2);
            check(setArmed(2, false) && setArmed(4, true), "disarm the instrument to test its replacement");
            auto second = synth;
            second.name = "Second synth";
            check(live->loadPlugin(second, 2, {}, nullptr, true) && live->synchronise() && onTrack(2) == 1 && deviceOn(2) != first &&
                      !live->recordStates().at(2).armed && live->recordStates().at(4).armed &&
                      live->ops().nextUndo() && live->ops().nextUndo()->label == "Insert Second synth",
                  "replacing an instrument leaves Arm unchanged and keeps one step named for the replacement");
            check(live->ops().undo().ok && live->synchronise() && onTrack(2) == 1 && deviceOn(2) == first,
                  "one Undo brings the first instrument back");
            check(live->loadPlugin(synth, 3, {}, nullptr, false) && onTrack(3) == 1 &&
                      !live->recordStates().at(3).armed && live->recordStates().at(4).armed,
                  "with Exclusive Arm off, the first instrument leaves Arm unchanged");
            live->release();
        }
        auto fx = ui::ProjectDocument::open(temp.path() / "load-effect.adi", true, test::knobsLoader(), error);
        check(fx != nullptr, "a fresh document for loading an effect");
        if (fx) {
            rows::PluginRef effect;
            effect.format = "clap";
            effect.uid = test::kKnobsUid;
            effect.name = "An effect";
            effect.subtype = "effect";
            const bool loaded = fx->loadPlugin(effect, 4, {}, nullptr, true) && fx->loadPlugin(effect, 4, {}, nullptr, true);
            // Count only the effects on this track.
            check(loaded && fx->store().db().execAndGet(
                                "SELECT count(*) FROM devices JOIN device_chains ON device_chains.id = "
                                "devices.chain_id WHERE device_chains.track_id = 4").getInt() == 2 &&
                      !fx->recordStates().at(4).armed,
                  ("an effect loads onto an audio track, and a second one beside it, as before: " + fx->error()).c_str());
            fx->release();
        }
    }
    {
        // Live's device clipboard (manual 23.2.1; D2, N18, #394), on a device the project stores and
        // no plug-in loaded: Copy reads the stored rows only; Paste in front of a device is one undo
        // step with a new id and the source's stored parameters; Cut and Paste bring it back.
        auto clip = ui::ProjectDocument::open(temp.path() / "clipboard.adi", true, {}, error);
        check(clip != nullptr, "a project with no plug-in loader");
        if (clip) {
            clip->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'clap','") +
                                    test::kKnobsUid + "','UI knobs')");
            std::vector<OpRequest> make(3);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "UI knobs"}, {"latency", 0}};
            make[2].opType = "device.setParam";
            make[2].payload = {{"dev", 3}, {"param", "cutoff"}, {"norm", 0.75}};
            check(clip->ops().submit(std::move(make)).ok && clip->synchronise(), "a stored device with a parameter set");
            const auto chainOrder = [&] {
                std::vector<std::int64_t> out;
                SQLite::Statement q(clip->store().db(), "SELECT id FROM devices WHERE chain_id = 3 ORDER BY ord, id");
                while (q.executeStep())
                    out.push_back(q.getColumn(0).getInt64());
                return out;
            };
            DeviceCopy copied;
            check(clip->copyDevice(3, copied) && copied.ok && chainOrder() == std::vector<std::int64_t>{3},
                  "Copy reads the stored device, with no plug-in loaded, and writes nothing");
            check(clip->pasteDevice(copied, 2, 3), "Paste in front of the device");
            const auto order = chainOrder();
            DeviceCopy pasted;
            check(order.size() == 2 && order[1] == 3 && order[0] > 3 && clip->copyDevice(order[0], pasted) &&
                      pasted.insert.value("params", Payload::array()) == copied.insert.value("params", Payload::array()) &&
                      !copied.insert.value("params", Payload::array()).empty() &&
                      clip->ops().nextUndo()->label == "Paste Device",
                  "a new id in front of it, with the source's stored parameters, one step named Paste Device");
            check(clip->ops().undo().ok && clip->synchronise() && chainOrder() == std::vector<std::int64_t>{3},
                  "one undo takes it away");
            DeviceCopy cut;
            check(clip->copyDevice(3, cut) && clip->deviceAction("device.remove", {{"id", 3}}) && chainOrder().empty(),
                  "Cut: the copy kept, the device removed");
            check(clip->pasteDevice(cut, 2, std::nullopt) && chainOrder().size() == 1,
                  "Paste at the empty chain's end brings it back");
            DeviceCopy back;
            check(!chainOrder().empty() && clip->copyDevice(chainOrder()[0], back) &&
                      back.insert.value("params", Payload::array()) == cut.insert.value("params", Payload::array()) &&
                      back.insert.value("name", "") == "UI knobs",
                  "with its name and stored parameters");
            check(!clip->pasteDevice(cut, 999, std::nullopt) && clip->error()=="destination track is missing",
                  "a missing destination track is refused, with the reason");
            // A rack with a chain inside it: the engine cannot paste it yet, so Copy (and Cut) refuse.
            {
                // A plain effect cannot own a child chain. Insert the rack and its branch together.
                std::vector<OpRequest> nested(2);
                nested[0].opType = "device.insert";
                nested[0].payload = {{"id", 59}, {"chain", 3}, {"ord", 1}, {"rack", true},
                                     {"rackKind", "audio_effect"}, {"name", "Effects"}};
                nested[1].opType = "chain.create";
                nested[1].payload = {{"id", 60}, {"device", 59}, {"ord", 0}, {"name", "Nested"}};
                const bool inserted = clip->ops().submit(std::move(nested)).ok;
                DeviceCopy refused;
                check(inserted && clip->synchronise() && !clip->copyDevice(59, refused) &&
                          clip->error().find("nested chain") != std::string::npos,
                      "a rack with chains inside it is refused at Copy, with the engine's reason");
                check(inserted && clip->ops().undo().ok && clip->synchronise() && chainOrder().size() == 1,
                      "the nested chain and rack undone together");
            }
            // Save As: the same project under a new file; the app moves a held copy over to it.
            {
                DeviceCopy held;
                const auto before = clip->deviceCopyIdentity();
                check(!before.empty() && clip->copyDevice(chainOrder()[0], held) && held.sourceFile == before,
                      "a copy names its project by the engine's file identity");
                check(clip->saveAs(temp.path() / "clipboard-renamed.adi") && clip->deviceCopyIdentity() != before,
                      "Save As moves the project to a new file");
                check(!clip->pasteDevice(held, 2, std::nullopt) &&
                          clip->error().find("different project") != std::string::npos,
                      "a copy still keyed to the old file reads as another project");
                held.sourceFile = clip->deviceCopyIdentity();
                check(clip->pasteDevice(held, 2, std::nullopt) && chainOrder().size() == 2,
                      "moved over to the new file, as ui_main.cpp does after Save As, it pastes");
            }
            clip->release();
        }
    }
    {
        // A parameter drag in the device strip is one undo step (N7, worklist A3; ADR-0124 d4,
        // ADR-0181 d5; MR 9.1, audit row 110). The plug-in is the loader's headless Knobs; the
        // gesture is what ParameterControl sends (ui_devices.cpp): Begin, Values, End.
        using engine::ParamEventKind;
        auto strip = ui::ProjectDocument::open(temp.path() / "strip.adi", true, test::knobsLoader(), error);
        check(strip != nullptr, "a project whose plug-ins the loader makes");
        // An exception here is a failed check with its text, not a CRT dialog on a desktop.
        if (strip) try {
            // A chain on 1 MIDI and a device in it. The plug-in reference belongs to the catalogue.
            strip->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'clap','") +
                                     test::kKnobsUid + "','UI knobs')");
            std::vector<OpRequest> make(2);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "UI knobs"}, {"latency", 0}};
            check(strip->ops().submit(std::move(make)).ok && strip->synchronise(), "a device on track 2");
            strip->setParameterDemand(strip.get(), {3});
            strip->tick(0); // the timer's frame: the feed publishes the new device
            auto *knobs = dynamic_cast<test::Knobs *>(strip->session().instanceFor(3));
            const auto *entry = strip->session().entryFor(3);
            check(knobs != nullptr && entry != nullptr && !entry->placeholder && entry->name == "UI knobs",
                  "the loader made it and the session holds it under its name");
            // The feed's panel for it.
            auto panelOf = [&](std::int64_t device) -> const ui::DevicePanelData * {
                const auto feed = strip->parameterFeed().current();
                if (feed)
                    for (const auto &data : *feed)
                        if (data.id == device)
                            return &data;
                return nullptr;
            };
            const auto *panel = panelOf(3);
            check(panel != nullptr && panel->track == 2 && panel->records.size() == 2 &&
                      panel->records[0].id == "cutoff" && std::abs(panel->records[0].playing - .5) < 1e-9 &&
                      panel->records[0].text == "10.0 kHz" && panel->records[1].text == "-24.0 dB" &&
                      panel->defaultValues().size() == 2 &&
                      std::abs(panel->defaultValues().at("cutoff") - .5) < 1e-9 &&
                      std::abs(panel->defaultValues().at("gain") - .25) < 1e-9,
                  "the strip's feed lists the device on its track, its parameters by the plug-in's ids, in the "
                  "plug-in's own words, with their defaults (manual 41.6's Return to Default)");
            const auto opsBeforeDrag = strip->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
            auto headTxn = [&] {
                const auto head = strip->ops().nextUndo();
                return head ? head->txnId : std::int64_t{0};
            };
            const auto txnBefore = headTxn();
            bool moving = knobs != nullptr && strip->parameterGesture(3,"cutoff", ParamEventKind::Begin, .5);
            for (const double v : {.6, .7, .8})
                moving = moving && strip->parameterGesture(3,"cutoff", ParamEventKind::Value, v);
            check(moving && knobs != nullptr && std::abs(knobs->getParam("cutoff").normalized - .8) < 1e-9 &&
                      strip->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == opsBeforeDrag &&
                      headTxn() == txnBefore && strip->error().empty(),
                  "every value of the drag reaches the plug-in at once, and nothing is written before End");
            check(strip->parameterGesture(3,"cutoff", ParamEventKind::End, .8) && strip->error().empty(),
                  "End commits the gesture");
            const auto step = strip->ops().nextUndo();
            check(step && step->opCount == 2 && step->label == "UI knobs: Cutoff" && step->txnId != 0 &&
                      step->txnId != txnBefore,
                  "Begin, three Values and End are ONE undo step, named for the device and its control");
            if (step) {
                SQLite::Statement first(strip->store().db(),
                                        "SELECT op_type, payload FROM ops WHERE txn_id = ? ORDER BY seq LIMIT 1");
                first.bind(1, step->txnId);
                const bool found = first.executeStep();
                Payload opener;
                if (found) {
                    const auto column = first.getColumn(1); // the journal stores payloads as CBOR
                    const auto *bytes = static_cast<const std::uint8_t *>(column.getBlob());
                    opener = Payload::from_cbor(
                        std::vector<std::uint8_t>(bytes, bytes + static_cast<std::size_t>(column.getBytes())));
                }
                check(found && first.getColumn(0).getString() == "device.setParam" && opener.contains("norm") &&
                          std::abs(opener.at("norm").get<double>() - .5) < 1e-9 && opener.value("dev", 0) == 3,
                      "whose first op is the opener: the value the parameter had before the drag (ADR-0124 d4)");
            }
            // The project's own row for a parameter, as the session re-reads it on synchronise();
            // the snapshot carries lanes, not plug-in rows.
            auto rowOf = [&](const char *param) -> std::optional<double> {
                for (const auto &p : strip->session().model().pluginParams)
                    if (p.deviceId == 3 && p.paramId == param)
                        return p.normalized;
                return std::nullopt;
            };
            check(rowOf("cutoff") && std::abs(*rowOf("cutoff") - .8) < 1e-9 && panelOf(3) != nullptr &&
                      std::abs(panelOf(3)->records[0].stored - .8) < 1e-9,
                  "the project holds the final value and the strip's feed shows it stored");
            check(strip->ops().undo().ok && strip->synchronise() && !rowOf("cutoff") && headTxn() == txnBefore,
                  "one undo restores the value: the parameter is never touched again, as before the drag");
            check(strip->ops().redo().ok && strip->synchronise() && rowOf("cutoff") &&
                      std::abs(*rowOf("cutoff") - .8) < 1e-9,
                  "and one redo brings the whole drag back");
            // A value nothing brackets (a typed value, a key) closes on the drain's quiet timer.
            // An event the plug-in refuses after that still commits the older gesture: the
            // producer drains before it judges (docs/ENGINE-UI-PARAM-CAPTURE.md).
            check(strip->parameterGesture(3,"gain", ParamEventKind::Value, .9) && knobs != nullptr &&
                      std::abs(knobs->getParam("gain").normalized - .9) < 1e-9 && !rowOf("gain"),
                  "an unbracketed value sounds at once and waits for the quiet timer");
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            if (knobs)
                knobs->refuse = true;
            const auto refusedCount = strip->store().db().execAndGet("SELECT count(*) FROM ops").getInt();
            check(!strip->parameterGesture(3,"cutoff", ParamEventKind::Value, .3) &&
                      strip->error() == "The plug-in did not take the value." && rowOf("gain") &&
                      std::abs(*rowOf("gain") - .9) < 1e-9 && strip->ops().nextUndo() &&
                      strip->ops().nextUndo()->label == "UI knobs: Gain" && strip->ops().nextUndo()->opCount == 2 &&
                      strip->store().db().execAndGet("SELECT count(*) FROM ops").getInt() == refusedCount + 2,
                  "an event the plug-in refuses is refused with its reason, and the older gesture it drained commits");
            if (knobs)
                knobs->refuse = false;
            check(!strip->parameterGesture(99, "cutoff", ParamEventKind::Begin, .5) &&
                      strip->error() == "That device is not loaded, so its values cannot be edited." &&
                      !strip->parameterGesture(3,"nothing", ParamEventKind::Begin, .5) &&
                      strip->error() == "The plug-in has no parameter \"nothing\".",
                  "a device that is not loaded and a parameter the plug-in has not are refused, each with its reason");
            check(strip->parameterGesture(3,"cutoff", ParamEventKind::Begin, .8) &&
                      strip->parameterGesture(3,"cutoff", ParamEventKind::Value, .4) &&
                      strip->parameterGesture(3,"cutoff", ParamEventKind::End, .4) && strip->ops().nextUndo() &&
                      strip->ops().nextUndo()->opCount == 1 && strip->ops().nextUndo()->label == "UI knobs: Cutoff",
                  "a later gesture on the same parameter needs no opener: one op, one step");
            // DF-W29: an unbracketed value still in its quiet interval when Undo comes. Settled first,
            // it is its own step, and the undo takes that step back, not the one before it.
            const auto settledBefore = strip->ops().nextUndo() ? strip->ops().nextUndo()->txnId : 0;
            check(strip->parameterGesture(3, "gain", ParamEventKind::Value, .2) && rowOf("gain") &&
                      std::abs(*rowOf("gain") - .9) < 1e-9,
                  "a gain value waits in its quiet interval, not yet a step");
            check(strip->settleParameters() && rowOf("gain") && std::abs(*rowOf("gain") - .2) < 1e-9 &&
                      strip->ops().nextUndo() && strip->ops().nextUndo()->txnId != settledBefore &&
                      strip->ops().nextUndo()->label == "UI knobs: Gain",
                  "settled, it is a step of its own at once");
            check(strip->ops().undo().ok && strip->synchronise() && rowOf("gain") && std::abs(*rowOf("gain") - .9) < 1e-9 &&
                      strip->ops().nextUndo() && strip->ops().nextUndo()->txnId == settledBefore,
                  "the undo after it takes back that gain edit, and the step before stays");
            check(strip->settleParameters() && strip->ops().nextUndo()->txnId == settledBefore,
                  "with nothing held, settling commits nothing");
        } catch (const std::exception &e) {
            check(false, e.what());
        }
    }
    {
        // Re-Enable Automation lit, and Automation Arm (N26, worklist C1; Live 12 manual 25.1 and
        // 25.4; MR 6.1, audit rows 97 and 133). A3's device, its Cutoff under the numeric id a
        // lane's param_ref must parse as, and a lane on it: a strip gesture overrides the lane
        // (ADR-0162), the snapshot says so, and Re-Enable follows the envelope again. The
        // reference row says vst3 so the session's own re-read of a changed row finds the
        // override too (a clap row's ids are hex, which "7" is not); the loader goes by uid.
        using engine::ParamEventKind;
        auto armed = ui::ProjectDocument::open(temp.path() / "arm.adi", true, test::knobsLoader("7"), error);
        check(armed != nullptr, "a project for the automated device");
        if (armed) try {
            armed->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'vst3','") +
                                   test::kKnobsUid + "','UI knobs')");
            std::vector<OpRequest> make(2);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "UI knobs"}, {"latency", 0}};
            check(armed->ops().submit(std::move(make)).ok && armed->synchronise(), "a device on 1 MIDI");
            automation::LaneSpec spec;
            spec.id = 1;
            spec.ownerKind = "device";
            spec.ownerId = 3;
            spec.paramRef = "7";
            spec.paramName = "Cutoff";
            spec.defaultValue = .5;
            check(armed->ops().submit(automation::createLane(spec)).ok && armed->synchronise(),
                  "a lane on its Cutoff, with no points: the lane plays its default");
            armed->setParameterDemand(armed.get(), {3});
            armed->tick(0); // the timer's frame: the feed publishes the device
            auto *knobs = dynamic_cast<test::Knobs *>(armed->session().instanceFor(3));
            auto snapshot = [&] { return armed->view().current(); };
            auto laneOverridden = [&] {
                const auto *lane = snapshot()->findAutomationLane(1);
                return lane != nullptr && lane->overridden;
            };
            auto cutoffRecord = [&]() -> const panel::Record * {
                const auto feed = armed->parameterFeed().current();
                if (feed)
                    for (const auto &data : *feed)
                        if (data.id == 3 && !data.records.empty())
                            return &data.records[0];
                return nullptr;
            };
            auto opCount = [&] { return armed->store().db().execAndGet("SELECT count(*) FROM ops").getInt(); };
            auto headTxn = [&] {
                const auto head = armed->ops().nextUndo();
                return head ? head->txnId : std::int64_t{0};
            };
            check(knobs != nullptr && snapshot()->automationLanes.size() == 1 && !snapshot()->automationOverridden &&
                      !laneOverridden() && !armed->session().automationOverridden(),
                  "nothing is overridden: Re-Enable Automation is unlit");
            check(cutoffRecord() != nullptr && cutoffRecord()->id == "7" && cutoffRecord()->automated &&
                      !cutoffRecord()->overridden,
                  "the strip's feed marks Cutoff automated, not overridden");
            check(armed->automationArmed() && armed->session().automationArmed() && !armed->session().automationRecording(),
                  "Automation Arm is on in a new Set (manual 25.1), and the window never records");
            const auto generationBefore = armed->view().generation();
            const auto opsBeforeDrag = opCount();
            const auto txnBefore = headTxn();
            check(armed->parameterGesture(3, "7", ParamEventKind::Begin, .5) &&
                      armed->parameterGesture(3, "7", ParamEventKind::Value, .8) && armed->error().empty() &&
                      armed->session().overriddenLanes().contains(1) && snapshot()->automationOverridden &&
                      laneOverridden() && armed->view().generation() == generationBefore + 1 && opCount() == opsBeforeDrag &&
                      headTxn() == txnBefore,
                  "a value the plug-in takes overrides the lane at once, with no op: the snapshot says so "
                  "before any frame, under a new generation, and the undo list is untouched (ADR-0162)");
            check(armed->parameterGesture(3, "7", ParamEventKind::End, .8) && armed->error().empty() &&
                      opCount() == opsBeforeDrag + 2 && snapshot()->automationOverridden && laneOverridden(),
                  "End commits the gesture, and the override stands through the submitter's refresh");
            check(cutoffRecord() != nullptr && cutoffRecord()->overridden, "the strip's feed marks Cutoff overridden");
            const auto generationAfterEnd = armed->view().generation();
            armed->tick(0);
            check(armed->view().generation() == generationAfterEnd && snapshot()->automationOverridden,
                  "a frame that changes nothing rebuilds nothing, and the switch stays lit");
            check(armed->ops().undo().ok && armed->synchronise() && snapshot()->automationOverridden && laneOverridden() &&
                      armed->ops().redo().ok && armed->synchronise() && snapshot()->automationOverridden,
                  "undo and redo of the move edit the stored value, not the override: it stands (not an op)");
            // DF-W30 (b): Collect All and Save reads the rows again with the override standing: one
            // refresh, and the marks stay.
            const auto generationBeforeCollect = armed->view().generation();
            check(armed->collectAllAndSave() && snapshot()->automationOverridden && laneOverridden() &&
                      armed->view().generation() == generationBeforeCollect + 1,
                  "Collect All and Save keeps the override marks, in one refresh");
            const auto opsBeforeReenable = opCount();
            const auto txnBeforeReenable = headTxn();
            check(armed->reenableAutomation() && armed->error().empty() && !armed->session().automationOverridden() &&
                      !snapshot()->automationOverridden && !laneOverridden() && opCount() == opsBeforeReenable &&
                      headTxn() == txnBeforeReenable,
                  "Re-Enable Automation: every lane follows its envelope again, in the same call; not an op, "
                  "not an undo step (manual 25.4)");
            check(cutoffRecord() != nullptr && cutoffRecord()->automated && !cutoffRecord()->overridden,
                  "and the strip's feed marks Cutoff automated again at once");
            check(armed->reenableAutomation() && armed->error().empty() && !snapshot()->automationOverridden,
                  "with nothing overridden it succeeds and changes nothing");
            // An override the session finds on its own re-read of the rows (ADR-0162: an op, the
            // agent, anything that changes an automated value): the submitter refreshes before the
            // session re-reads, and synchronise() brings the snapshot up in the same call.
            OpRequest op;
            op.opType = "device.setParam";
            op.payload = {{"dev", 3}, {"param", "7"}, {"norm", .3}};
            const auto generationBeforeOp = armed->view().generation();
            check(armed->ops().submit(op).ok && !snapshot()->automationOverridden && armed->synchronise() &&
                      armed->session().overriddenLanes().contains(1) && snapshot()->automationOverridden &&
                      laneOverridden() && armed->view().generation() == generationBeforeOp + 2,
                  "an op on the automated parameter: the session finds the override when it re-reads, and "
                  "synchronise() puts it in the snapshot (one more generation, the rows unchanged)");
            check(armed->reenableAutomation() && !snapshot()->automationOverridden, "and Re-Enable clears that too");
            armed->setAutomationArmed(false);
            check(!armed->automationArmed() && !armed->session().automationArmed() && !armed->session().automationRecording(),
                  "Automation Arm off: the session is told, recording still never on");
            armed->setAutomationArmed(true);
            check(armed->automationArmed(), "and on again");
        } catch (const std::exception &e) {
            check(false, e.what());
        }
    }
    {
        // A CLAP plug-in spells its parameter ids in hex where its lanes' refs are decimal
        // (ADR-0165): the strip's feed finds the lane through the same spelling the session's
        // override uses, so Re-Enable lighting and the control's LED going off agree (C1 review).
        using engine::ParamEventKind;
        auto clap = ui::ProjectDocument::open(temp.path() / "clap-arm.adi", true, test::knobsLoader("0000001f", "clap"),
                                              error);
        check(clap != nullptr, "a project for a CLAP-spelled device");
        if (clap) try {
            clap->store().db().exec(std::string("INSERT INTO plugin_refs(id,format,uid,name) VALUES(3,'clap','") +
                                    test::kKnobsUid + "','UI knobs')");
            std::vector<OpRequest> make(2);
            make[0].opType = "chain.create";
            make[0].payload = {{"id", 3}, {"track", 2}, {"ord", 0}, {"name", "Devices"}};
            make[1].opType = "device.insert";
            make[1].payload = {{"id", 3}, {"chain", 3}, {"ord", 0}, {"ref", 3}, {"name", "UI knobs"}, {"latency", 0}};
            automation::LaneSpec spec;
            spec.id = 1;
            spec.ownerKind = "device";
            spec.ownerId = 3;
            spec.paramRef = "31"; // 0x1f
            spec.paramName = "Cutoff";
            spec.defaultValue = .5;
            make.push_back(automation::createLane(spec));
            check(clap->ops().submit(std::move(make)).ok && clap->synchronise(), "the device and a lane on its Cutoff");
            clap->setParameterDemand(clap.get(), {3});
            clap->tick(0);
            auto cutoffRecord = [&]() -> const panel::Record * {
                const auto feed = clap->parameterFeed().current();
                if (feed)
                    for (const auto &data : *feed)
                        if (data.id == 3 && !data.records.empty())
                            return &data.records[0];
                return nullptr;
            };
            check(cutoffRecord() != nullptr && cutoffRecord()->id == "0000001f" && cutoffRecord()->automated &&
                      !cutoffRecord()->overridden,
                  "the feed keeps the plug-in's hex id and finds the lane under its decimal ref");
            check(clap->parameterGesture(3, "0000001f", ParamEventKind::Begin, .5) &&
                      clap->parameterGesture(3, "0000001f", ParamEventKind::Value, .8) && clap->error().empty() &&
                      clap->session().overriddenLanes().contains(1) && clap->view().current()->automationOverridden &&
                      clap->parameterGesture(3, "0000001f", ParamEventKind::End, .8) && cutoffRecord() != nullptr &&
                      cutoffRecord()->overridden,
                  "a drag overrides the lane and the feed marks the control overridden: Re-Enable and the LED agree");
            check(clap->reenableAutomation() && cutoffRecord() != nullptr && cutoffRecord()->automated &&
                      !cutoffRecord()->overridden && !clap->view().current()->automationOverridden,
                  "and Re-Enable lights the LED again");
        } catch (const std::exception &e) {
            check(false, e.what());
        }
    }
    return true;
}
