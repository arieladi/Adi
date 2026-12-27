// SPDX-License-Identifier: GPL-3.0-or-later
// SC-479: exporting while the song plays harms neither the export nor the
// playback. The export is a second engine that renders the project on a worker
// with plug-ins of its own; these checks prove what the sanity check listed as
// not yet proved: an edit made during the export, two engines on one project
// file, a plug-in that cannot be loaded a second time, and the memory the
// second set of plug-ins and samples holds while the export runs.
#include "temp_directory.hpp"
#include "adi/render/queue.hpp"
#include "adi/render/freeze_capture.hpp"
#include "adi/render/host_dispatch.hpp"
#include "adi/audio/aac_codec.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/history.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/ops.hpp"
#include "adi/plugin_editor_save.hpp"
#include "adi/store.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <future>
#include <new>
#include <span>
#include <stdexcept>
#include <system_error>
#include <semaphore>
#include <thread>
#include <vector>

namespace {
using namespace adi;
using namespace adi::engine;
using namespace adi::render;
namespace fs = std::filesystem;
int checks = 0, failures = 0;
void check(bool ok, const char* name) {
    ++checks;
    if (!ok) {++failures; std::printf("FAIL: %s\n", name);}
}
float source(std::int64_t frame, int channel) {
    return static_cast<float>((frame % 191) - 95) / 128.0f + static_cast<float>(channel) / 16.0f;
}
struct Fixture {
    test::TempDirectory dir{"export_while_playing","project"};
    std::unique_ptr<Store> store;
    Fixture() {
        StoreError error{};
        store = Store::createEmpty(dir.path()/"project.adi", error);
        if (!store) throw std::runtime_error("fixture store");
        store->db().exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Song',48000);"
            "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
            "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Audio',0),(9,'master','Master',1);"
            "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'test','audio.wav','wav');"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(1,1,'audio',1,0,1000000000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(1,1,0,4096);");
        std::vector<float> samples(8192);
        for (int i = 0; i < 4096; ++i) for (int c = 0; c < 2; ++c)
            samples[static_cast<std::size_t>(2*i+c)] = source(i,c);
        audio::WavWriter wave(dir.path()/"audio.wav",48000,2,audio::WavFormat::Float32);
        wave.write(samples.data(),4096); wave.close();
        fs::create_directory(dir.path()/"out");
    }
    Job job(const std::string& name, const fs::path& project) const {
        Job j;
        j.project = project; j.directory = dir.path()/"out"; j.nameTemplate = name;
        j.beginSample = 137; j.endSample = 1003; j.session = {2,48000,64};
        j.encoding.format = audio::WavFormat::Float32;
        return j;
    }
    void parallel() {
        store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'audio','Parallel',2);"
            "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(2,2,'audio',1,0,1000000000);"
            "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(2,1,0,4096);");
    }
    void effect(std::int64_t device = 1, std::int64_t track = 1, const char* name = "Delay") {
        const auto id = std::to_string(device);
        store->db().exec("INSERT OR IGNORE INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.delay','Delay','effect');"
            "INSERT INTO device_chains(id,track_id) VALUES(" + id + "," + std::to_string(track) + ");"
            "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(" + id + "," + id + ",0,1,'" + name + "');");
    }
    // A saved device state of `bytes` bytes, as a sampler keeps its samples.
    void state(std::int64_t device, std::size_t bytes) {
        std::vector<std::byte> data(bytes);
        for (std::size_t i = 0; i < bytes; ++i) data[i] = static_cast<std::byte>((i * 131 + static_cast<std::size_t>(device)) & 0xff);
        const auto hash = media::blake3Bytes(data).hex;
        SQLite::Statement blob(store->db(),"INSERT INTO state_blobs(hash_blake3,data,size_bytes) VALUES(?,?,?)");
        blob.bind(1,hash);
        blob.bind(2,data.data(),static_cast<int>(bytes));
        blob.bind(3,static_cast<std::int64_t>(bytes));
        blob.exec();
        SQLite::Statement row(store->db(),
            "INSERT INTO plugin_state(device_id,stream_role,state_hash,format_hint) VALUES(?,'state',?,'opaque')");
        row.bind(1,device);
        row.bind(2,hash);
        row.exec();
    }
    void recordSourceHash() {
        const auto hash = media::blake3File(dir.path()/"audio.wav");
        if (!hash) throw std::runtime_error("fixture media hash");
        SQLite::Statement update(store->db(), "UPDATE media_files SET hash_blake3=? WHERE id=1");
        update.bind(1, hash.hex);
        update.exec();
    }
    bool clean() const {
        for (const auto& p : fs::directory_iterator(dir.path())) {
            const auto name = media::pathUtf8(p.path().filename());
            if (name.starts_with(".adi-export-") || name.starts_with(".adi-freeze-")) return false;
        }
        for (const auto& p : fs::directory_iterator(dir.path()/"out")) {
            const auto name = media::pathUtf8(p.path().filename());
            if (name.starts_with(".adi-render-") || name.starts_with(".adi-ni-")) return false;
        }
        return true;
    }
};
void edit(Store& store, std::int64_t track, bool muted) {
    OpRequest r;
    r.opType = "track.setMute";
    r.payload = {{"id", track}, {"muted", muted}};
    if (!OpJournal(store).commit(r).ok) throw std::runtime_error("fixture mute edit");
}
std::int64_t head(Store& store) {
    const auto value = store.db().execAndGet("SELECT head_seq FROM op_branches WHERE is_current=1");
    return value.isNull() ? 0 : value.getInt64();
}
// Latency 77, compensated by the export; a plug-in the test can count.
struct Probe {
    std::atomic<int> created{0}, exported{0}, destroyed{0};
    std::atomic<std::int64_t> stateBytes{0}, peakBytes{0};
    std::atomic<bool> exportOnLiveThread{false}, liveOffLiveThread{false};
    std::thread::id liveThread = std::this_thread::get_id();
    bool gainFromState = false;
};
struct Delay : device::DeviceInstance {
    Probe& probe;
    bool exporting;
    device::DeviceIdentity identity_;
    std::array<std::array<double,256>,2> ring{};
    int at = 0;
    std::vector<std::uint8_t> held;
    Delay(Probe& p, bool forExport) : probe(p), exporting(forExport) {
        ++probe.created;
        if (exporting) ++probe.exported;
    }
    ~Delay() override {
        probe.stateBytes -= static_cast<std::int64_t>(held.size());
        ++probe.destroyed;
    }
    const device::DeviceIdentity& identity() const noexcept override {return identity_;}
    bool loaded() const noexcept override {return true;}
    bool processesDouble() const noexcept override {return true;}
    std::int32_t latencySamples() const noexcept override {return 77;}
    std::int64_t tailSamples() const noexcept override {return 77;}
    bool loadState(const std::string&, const std::vector<std::uint8_t>& data) override {
        held = data;
        const auto now = probe.stateBytes += static_cast<std::int64_t>(held.size());
        auto peak = probe.peakBytes.load();
        while (now > peak && !probe.peakBytes.compare_exchange_weak(peak, now)) {}
        return true;
    }
    void process(const NodeIo& io) noexcept override {
        const bool live = std::this_thread::get_id() == probe.liveThread;
        if (exporting && live) probe.exportOnLiveThread = true;
        if (!exporting && !live) probe.liveOffLiveThread = true;
        const double gain = probe.gainFromState && held.size() == 1 ? held.front() * 0.25 : 1.0;
        for (int i = 0; i < io.frames; ++i) {
            for (int c = 0; c < io.channels; ++c) {
                const auto channel = static_cast<std::size_t>(c);
                const auto index = static_cast<std::size_t>(io.blockOffset+i);
                const double x = io.wide() ? io.in64[c][index] : static_cast<double>(io.in[c][index]);
                const double y = ring[channel][static_cast<std::size_t>((at+256-77)%256)];
                ring[channel][static_cast<std::size_t>(at)] = x * gain;
                if (io.wide()) io.out64[c][index] = y;
                else io.out[c][index] = static_cast<float>(y);
            }
            at = (at+1)%256;
        }
    }
};
DeviceLoader loaderFor(Probe& probe) {
    return [&probe](const DeviceRequest& request, std::string&) -> std::unique_ptr<device::DeviceInstance> {
        return std::make_unique<Delay>(probe, request.exporting);
    };
}
std::vector<float> read(const Result& result, std::uint64_t frames) {
    check(result.state==JobState::Completed, result.error.empty() ? "job completed" : result.error.c_str());
    if (result.state!=JobState::Completed) return {};
    audio::WavReader wave(result.output);
    check(wave.frames()==frames && wave.channels()==2, "published WAV has the range's frames in stereo");
    std::vector<float> samples(static_cast<std::size_t>(2*frames));
    check(wave.read(samples.data(),static_cast<std::uint32_t>(frames))==frames,"published samples decode");
    return samples;
}
bool matches(const std::vector<float>& samples, std::int64_t begin, double gain) {
    if (samples.empty()) return false;
    for (std::size_t i = 0; i < samples.size()/2; ++i) for (int c = 0; c < 2; ++c) {
        const auto at = begin + static_cast<std::int64_t>(i);
        const float expected = static_cast<float>(gain * source(at,c));
        if (samples[2*i+static_cast<std::size_t>(c)] != expected) return false;
    }
    return true;
}

// An edit made while the export runs reaches the song and never the files.
void editDuringExport() {
    {
        // The finding, kept as the control: without a pinned copy each file of
        // a batch reads the project when its own render starts, so an edit made
        // during the first file reaches the second.
        Fixture f; f.parallel();
        Queue queue;
        queue.add(f.job("unpinned-first", f.store->path()));
        queue.add(f.job("unpinned-second", f.store->path()));
        Control control;
        bool edited = false;
        control.wavProgress = [&](JobId id, double) {
            if (id == 1 && !edited) { edited = true; edit(*f.store, 2, true); }
        };
        queue.run({}, control);
        const auto entries = queue.snapshot();
        check(edited && matches(read(entries[0].result,866),137,2) && matches(read(entries[1].result,866),137,1),
              "control: without a pinned copy the second file of a batch takes an edit made during the first");
    }
    Fixture f; f.parallel();
    const auto before = head(*f.store);
    auto pinned = PinnedProject::capture(*f.store);
    // The copy's folder comes from SQLite, which resolves symbolic links in a
    // database's path (macOS temporary folders sit under /var, a link to
    // /private/var), so the two folders are compared as places, not as text.
    std::error_code sameFolderError;
    const bool besideProject = pinned && fs::exists(pinned->path()) &&
        fs::equivalent(pinned->path().parent_path(), f.store->path().parent_path(), sameFolderError);
    check(besideProject, "the export's copy of the song is a file beside the project");
    if (!besideProject && pinned)
        std::printf("  copy %s, project %s\n", pinned->path().string().c_str(), f.store->path().string().c_str());
    // An edit between the press of Export and the worker's start.
    edit(*f.store, 1, true);
    Queue queue;
    queue.add(f.job("pinned-first", pinned->path()));
    queue.add(f.job("pinned-second", pinned->path()));
    Control control;
    bool edited = false;
    control.wavProgress = [&](JobId id, double) {
        if (id == 1 && !edited) { edited = true; edit(*f.store, 2, true); }
    };
    queue.run({}, control);
    const auto entries = queue.snapshot();
    check(edited && matches(read(entries[0].result,866),137,2) && matches(read(entries[1].result,866),137,2),
          "edits made after Export was pressed, before and during the render, reach no file of the batch");
    check(entries[0].result.snapshot && entries[1].result.snapshot &&
          entries[0].result.snapshot->journalHead == before && entries[1].result.snapshot->journalHead == before &&
          head(*f.store) != before,
          "every file of the export records the one revision of the press, while the song moved on");
    check(f.store->db().execAndGet("SELECT muted FROM tracks WHERE id=2").getInt() == 1,
          "the edit made during the export is in the song");
    pinned.reset();
    check(f.clean(), "the export's copy of the song is removed when the export lets go of it");
}

// A copy left by an export that never ended (the app was killed, the power
// went) holds the whole song beside the project. The next export in that
// folder removes it, and never a copy that a running export holds.
void staleCopies() {
    Fixture f;
    const auto stale = f.dir.path() / ".adi-export-1-0.adi";
    auto staleJournal = stale;
    staleJournal += "-journal";
    { std::ofstream(stale, std::ios::binary) << "left by an export that never ended"; }
    { std::ofstream(staleJournal, std::ios::binary) << "its journal"; }
    const auto unrelated = f.dir.path() / ".adi-export-notes.txt";
    { std::ofstream(unrelated, std::ios::binary) << "not a copy of the song"; }
    auto held = PinnedProject::capture(*f.store);
    check(held && !fs::exists(stale) && !fs::exists(staleJournal),
          "a copy no export holds is removed, with its journal, when the next export starts");
    auto second = PinnedProject::capture(*f.store);
    check(second && fs::exists(held->path()) && fs::exists(second->path()) && held->path() != second->path(),
          "a copy that a running export holds is never removed by another export's start");
    check(fs::exists(unrelated), "a file that is not an export's copy of the song is left alone");
    fs::remove(unrelated);
    held.reset();
    second.reset();
    check(f.clean(), "both exports' copies are removed when they end");
}

void openEditorState() {
    Fixture f;
    f.effect();
    f.state(1, 1);
    auto& db = f.store->db();
    db.exec("INSERT INTO plugin_params(device_id,param_id,normalized_value) VALUES(1,'level',0.25)");
    const auto originalHash = db.execAndGet("SELECT state_hash FROM plugin_state WHERE device_id=1").getString();
    const auto originalHead = head(*f.store);
    const auto originalOps = OpJournal(*f.store).count();
    const engine::ParamOps::PluginEditorState pending{
        1, {{{"level", 0.25}}, {{"state", {std::byte{1}}}}},
           {{{"level", 0.75}}, {{"state", {std::byte{2}}}}}};
    const auto capture = plugin_editor_save::prepare(*f.store, std::span(&pending, 1));
    const auto saved = History(*f.store).takeSnapshot("Open editor", 100, 0, false, {}, &capture);
    if (!saved.ok) throw std::runtime_error(saved.error);
    auto pinned = PinnedProject::capture(*f.store);
    {
        SQLite::Database snapshot(media::pathUtf8(pinned->path()), SQLite::OPEN_READONLY);
        check(snapshot.execAndGet("SELECT normalized_value FROM plugin_params WHERE device_id=1").getDouble() == 0.75 &&
              plugin_editor_save::hasSnapshot(snapshot, saved.id),
              "the private render uses the open editor's mirror and preserves its named snapshot");
    }
    Probe probe;
    probe.gainFromState = true;
    const auto result = renderWav(f.job("open-editor", pinned->path()), loaderFor(probe));
    check(matches(read(result, 866), 137, 0.5), "offline audio uses the open editor's current opaque chunk");
    check(head(*f.store) == originalHead && OpJournal(*f.store).count() == originalOps &&
          db.execAndGet("SELECT state_hash FROM plugin_state WHERE device_id=1").getString() == originalHash &&
          db.execAndGet("SELECT normalized_value FROM plugin_params WHERE device_id=1").getDouble() == 0.25 &&
          db.execAndGet("SELECT count(*) FROM session_state WHERE key='devices.saved_open_editor.1'").getInt() == 1,
          "render preparation leaves the source editor pending with its original Undo history and saved baseline");
}

// A plug-in that plays but cannot be loaded a second time is named.
void secondInstance() {
    Fixture f; f.effect();
    f.recordSourceHash();
    auto pinned = PinnedProject::capture(*f.store);
    auto refusing = [](const DeviceRequest& request, std::string& error) -> std::unique_ptr<device::DeviceInstance> {
        if (request.exporting) error = "only one instance may run on this computer";
        return nullptr;
    };
    auto job = f.job("single-instance", pinned->path());
    job.playingDevices = {1};
    const auto refused = renderWav(job, refusing);
    check(refused.state == JobState::Failed && refused.error.find("Delay") != std::string::npos &&
          refused.error.find("second time") != std::string::npos &&
          refused.error.find("only one instance may run on this computer") != std::string::npos &&
          !fs::exists(f.dir.path()/"out"/"single-instance.wav"),
          "a playing plug-in that refuses a second instance stops the export, named with its reason");
    job.playingDevices.clear();
    const auto unavailable = [](const Result& result, const fs::path& output) {
        return result.state == JobState::Failed && result.error.find("Delay") != std::string::npos &&
               result.error.find("only one instance may run on this computer") != std::string::npos &&
               result.framesWritten == 0 && !fs::exists(output);
    };
    job.nameTemplate = "missing-without-warning";
    check(unavailable(renderWav(job, refusing), job.directory/"missing-without-warning.wav"),
          "direct foreground WAV refuses an unavailable plug-in by name without a warning observer");
    if (audio::aacEncoderAvailable()) {
        auto ni = job;
        ni.nameTemplate = "missing-without-warning-ni";
        ni.endSample = 3977;
        ni.niStems = NiStems{{{{1, OfflineTap::PostFader}, "Audio", ""}}, 256000};
        check(unavailable(renderNiStems(ni, refusing), ni.directory/"missing-without-warning-ni.stem.mp4"),
              "direct foreground NI Stems refuses an unavailable plug-in by name without a warning observer");
    } else {
        std::puts("NI unavailable-plug-in case skipped because the native AAC encoder is unavailable");
    }
    job.nameTemplate = "missing-in-playback";
    Control observed;
    std::vector<std::string> warnings;
    observed.onWarning = [&](const std::string& warning) { warnings.push_back(warning); };
    const auto missing = renderWav(job, refusing, observed);
    check(missing.state == JobState::Completed && matches(read(missing,866),137,1) &&
          warnings.size() == 1 && warnings.front().find("Delay") != std::string::npos,
          "a plug-in missing in playback too can be bypassed in the file with a named warning (SC-395)");
    job.playingDevices = {1};
    job.nameTemplate = "out-of-memory";
    const auto full = renderWav(job, [](const DeviceRequest& request, std::string&) -> std::unique_ptr<device::DeviceInstance> {
        if (request.exporting) throw std::bad_alloc();
        return nullptr;
    });
    check(full.state == JobState::Failed && full.error.find("Delay: there is not enough memory") != std::string::npos &&
          !fs::exists(f.dir.path()/"out"/"out-of-memory.wav"),
          "a second set that does not fit in memory stops the export and names the device");
    pinned.reset();
    check(f.clean(), "refused exports leave no copy and no stage");
}

void offlineOutOfMemory() {
    Fixture f;
    f.effect(1, 1, "Restored Sampler");
    f.state(1, 32);
    f.recordSourceHash();
    struct StateFailure final : Delay {
        int& attempts;
        StateFailure(Probe& events, bool forExport, int& loads)
            : Delay(events, forExport), attempts(loads) {}
        bool loadState(const std::string& role, const std::vector<std::uint8_t>& data) override {
            if (role != "state" || data.size() != 32)
                throw std::runtime_error("unexpected fixture state");
            ++attempts;
            throw std::bad_alloc();
        }
    };
    Probe probe;
    int attempts = 0, progress = 0;
    const DeviceLoader loader = [&](const DeviceRequest& request, std::string&) {
        return std::make_unique<StateFailure>(probe, request.exporting, attempts);
    };
    Control control;
    control.progress = [&](JobId, std::uint64_t, std::uint64_t) { ++progress; };
    const auto named = [](const std::string& error) {
        return error.find("Restored Sampler") != std::string::npos && error.find("memory") != std::string::npos &&
               error.find("state") != std::string::npos;
    };

    auto job = f.job("state-restore-oom", f.store->path());
    job.playingDevices = {1};
    const auto exported = renderWav(job, loader, control);
    check(exported.state == JobState::Failed && named(exported.error),
          "Export names the plug-in that ran out of memory restoring its state");
    check(attempts == 1 && probe.created == 1 && probe.destroyed == 1 && progress == 0 &&
              exported.framesWritten == 0 && !fs::exists(job.directory/"state-restore-oom.wav") && f.clean(),
          "failed export state restoration releases the plug-in before any audio is written");

    FreezeCaptureSpec spec;
    spec.tracks = {1};
    spec.endSample = 1003;
    spec.session = {2,48000,64};
    const auto frozen = captureFreezeAudio(*f.store, spec, loader, control);
    check(!frozen.ready() && !frozen.cancelled() && named(frozen.error()),
          "Freeze names the plug-in that ran out of memory restoring its state");
    check(attempts == 2 && probe.created == 2 && probe.destroyed == 2 && progress == 0 && f.clean(),
          "failed freeze state restoration releases the plug-in and removes its private capture");

    bool freezeLoad = false;
    const auto loaderFailed = captureFreezeAudio(*f.store, spec,
        [&](const DeviceRequest& request, std::string&) -> std::unique_ptr<device::DeviceInstance> {
            freezeLoad = request.offline && !request.exporting;
            throw std::bad_alloc();
        }, control);
    check(freezeLoad && !loaderFailed.ready() && !loaderFailed.cancelled() &&
              loaderFailed.error().find("Restored Sampler") != std::string::npos &&
              loaderFailed.error().find("memory") != std::string::npos && progress == 0 && f.clean(),
          "Freeze names the plug-in that ran out of memory before loading its state");
}

// Two engines on one project file: the playing one is not touched.
std::vector<float> play(Session& session, int blocks, const std::function<void()>& between) {
    constexpr int frames = 64;
    std::vector<float> heard;
    std::array<std::array<float,frames>,2> out{};
    float* channels[] = {out[0].data(), out[1].data()};
    for (int b = 0; b < blocks; ++b) {
        if (between) between();
        if (!session.clips()->prime(std::chrono::seconds(10))) throw std::runtime_error("live prime");
        AudioIo io; io.out = channels; io.numOut = 2; io.frames = frames;
        {
            audio::CallbackScope callback;
            session.process(io);
        }
        for (int i = 0; i < frames; ++i) for (std::size_t c = 0; c < 2; ++c)
            heard.push_back(out[c][static_cast<std::size_t>(i)]);
    }
    return heard;
}
void twoEngines() {
    constexpr int blocks = 400;
    Fixture f; f.effect();
    Probe alone;
    std::vector<float> reference;
    {
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*f.store, loaderFor(alone), {2,48000,64})) throw std::runtime_error(session.error());
        session.transport().play();
        reference = play(session, blocks, {});
    }
    auto pinned = PinnedProject::capture(*f.store);
    auto job = f.job("export-alone", pinned->path());
    job.beginSample = 0; job.endSample = 24000;
    job.playingDevices = {1};
    const auto exportedAlone = read(renderWav(job, loaderFor(alone)), 24000);
    job.nameTemplate = "while-playing";
    Probe probe;
    Session live;
    live.graph().setFadeFrames(0);
    if (!live.load(*f.store, loaderFor(probe), {2,48000,64})) throw std::runtime_error(live.error());
    live.transport().play();
    const auto liveInstance = live.instanceFor(1);
    HostDispatch host;
    Control control;
    control.onHost = [&](std::function<void()> action) { host.invoke(std::move(action)); };
    int serviced = 0;
    std::packaged_task<Result()> task([&] { return renderWav(job, loaderFor(probe), control); });
    auto done = task.get_future();
    std::jthread worker(std::move(task));
    // The message thread services the export between the playing engine's
    // blocks, as the app's does between driver callbacks. Wait for the worker's
    // first host request before finishing playback so both engines truly overlap
    // even when playback blocks run faster than SQLite/thread startup.
    const auto overlapDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    const auto heard = play(live, blocks, [&] {
        while (host.service()) ++serviced;
        while (serviced == 0 && done.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready &&
               std::chrono::steady_clock::now() < overlapDeadline) {
            if (host.service()) ++serviced;
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    host.wait(done);
    const auto result = done.get();
    const auto file = read(result, 24000);
    std::vector<float> opening;
    if (file.size() >= 2 * 4000) opening.assign(file.begin(), file.begin() + 2 * 4000);
    check(!file.empty() && file == exportedAlone && matches(opening, 0, 1) && serviced > 0,
          "the file exported beside playback is identical to the file exported alone");
    check(heard == reference, "the playing engine's output is identical with and without an export running beside it");
    check(probe.created == 2 && probe.exported == 1 && probe.destroyed == 1 && live.instanceFor(1) == liveInstance,
          "the export loads its own instance and frees it; the playing instance stays the same one");
    check(!probe.exportOnLiveThread && !probe.liveOffLiveThread,
          "the export's plug-ins never process on the playing thread, the playing ones never on the export's");
    pinned.reset();
    check(f.clean(), "the export beside playback leaves no copy and no stage");
}

// Read complete PCM for independently admitted render jobs.
std::vector<float> wave(const fs::path& path) {
    audio::WavReader reader(path);
    const auto frames = static_cast<std::uint64_t>(reader.frames());
    std::vector<float> samples(static_cast<std::size_t>(frames * static_cast<std::uint64_t>(reader.channels())));
    if (frames == 0 || reader.read(samples.data(), static_cast<std::uint32_t>(frames)) != frames) return {};
    return samples;
}
void freezeDuringExport() {
    Fixture f; f.effect();
    f.recordSourceHash();
    FreezeCaptureSpec spec;
    spec.tracks = {1};
    spec.endSample = 24000;
    spec.session = {2,48000,64};
    Probe alone;
    std::vector<float> frozenAlone;
    {
        auto capture = captureFreezeAudio(*f.store, spec, loaderFor(alone));
        check(capture.ready() && capture.streams().size() == 1,
              capture.error().empty() ? "a freeze alone captures one stream" : capture.error().c_str());
        if (capture.ready() && capture.streams().size() == 1) frozenAlone = wave(capture.streams().front().postFx);
    }
    auto pinned = PinnedProject::capture(*f.store);
    auto job = f.job("beside-freeze-alone", pinned->path());
    job.beginSample = 0; job.endSample = 24000;
    job.playingDevices = {1};
    const auto exportedAlone = read(renderWav(job, loaderFor(alone)), 24000);
    job.nameTemplate = "beside-freeze";
    Probe exporting, freezing;
    std::binary_semaphore entered{0}, resume{0};
    bool firstProgress = true;
    Control control;
    control.progress = [&](JobId, std::uint64_t, std::uint64_t) {
        if (firstProgress) {
            firstProgress = false;
            entered.release();
            (void)resume.try_acquire_for(std::chrono::seconds(5));
        }
    };
    std::packaged_task<Result()> task([&] { return renderWav(job, loaderFor(exporting), control); });
    auto done = task.get_future();
    std::jthread exporter(std::move(task));
    const bool running = entered.try_acquire_for(std::chrono::seconds(5));
    if (running) {
        auto refused = captureFreezeAudio(*f.store, spec, loaderFor(freezing));
        check(!refused.ready() && refused.error().find("Audio render") != std::string::npos && freezing.created == 0,
              "a direct Freeze refuses before loading a plug-in while a render holds the job slot");
    } else {
        check(false, "the export holds the job slot before Freeze is requested");
    }
    resume.release();
    const auto file = read(done.get(), 24000);
    check(!file.empty() && file == exportedAlone, "refusing Freeze preserves the current export's PCM");
    std::vector<float> frozen;
    {
        auto capture = captureFreezeAudio(*f.store, spec, loaderFor(freezing));
        if (capture.ready() && capture.streams().size() == 1) frozen = wave(capture.streams().front().postFx);
    }
    check(!frozen.empty() && frozen == frozenAlone, "retrying Freeze after the export preserves its PCM");
    check(exporting.created == 1 && exporting.destroyed == 1 && freezing.created == 1 && freezing.destroyed == 1,
          "each admitted render loads and frees its own plug-in instance");
    pinned.reset();
    check(f.clean(), "the export beside a freeze leaves no copy and no stage");
}

// The director's question of 28 November: is a huge project twice as heavy?
// Yes, while the export runs: its own plug-ins hold their states (a sampler's
// samples) a second time. Measured here, and freed when the export ends.
void secondSetMemory() {
    constexpr std::size_t perDevice = std::size_t{4} << 20;
    Fixture f;
    f.effect(1, 1, "Sampler A"); f.effect(2, 9, "Sampler B");
    f.state(1, perDevice); f.state(2, perDevice);
    Probe probe;
    Session live;
    if (!live.load(*f.store, loaderFor(probe), {2,48000,64})) throw std::runtime_error(live.error());
    const auto playing = probe.stateBytes.load();
    auto pinned = PinnedProject::capture(*f.store);
    auto job = f.job("memory", pinned->path());
    job.playingDevices = {1, 2};
    std::int64_t during = 0;
    Control control;
    control.wavProgress = [&](JobId, double) { during = (std::max)(during, probe.stateBytes.load()); };
    const auto started = std::chrono::steady_clock::now();
    const auto result = renderWav(job, loaderFor(probe), control);
    const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("SC-479 second set: playing %lld bytes, during export %lld bytes, after %lld bytes, export %.3f s\n",
                static_cast<long long>(playing), static_cast<long long>(during),
                static_cast<long long>(probe.stateBytes.load()), seconds);
    check(result.state == JobState::Completed, result.error.empty() ? "memory export completes" : result.error.c_str());
    check(playing == static_cast<std::int64_t>(2 * perDevice) && during == 2 * playing,
          "while the export runs, its plug-ins hold the song's device states a second time");
    check(probe.stateBytes.load() == playing && probe.exported == 2 && probe.created == 4 && probe.destroyed == 2,
          "the second set is freed when the export ends");
    pinned.reset();
    check(f.clean(), "the memory export leaves no copy and no stage");
}
} // namespace

int main() {
    try {
        editDuringExport();
        staleCopies();
        openEditorState();
        secondInstance();
        offlineOutOfMemory();
        twoEngines();
        freezeDuringExport();
        secondSetMemory();
    } catch (const std::exception& e) {
        check(false, e.what());
    }
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
