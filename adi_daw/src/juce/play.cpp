// SPDX-License-Identifier: GPL-3.0-or-later
//
// adi_play -- a project through a real audio device. ADR-0122's proof by ear.
//
//   adi_play project.adi                      load, open the default device, run 4 s
//   adi_play project.adi --tone --seconds 8   a 220 Hz tone into the first track's chain
//   adi_play project.adi --block 512 --resize 2048
//                                             change the block size half way through:
//                                             the graph is rebuilt on the same plugin
//                                             instances (ADR-0122 d6); nothing reloads
//   adi_play project.adi --dry                load and report; open nothing
//   adi_play --list [--search DIR]            what the loader can find
//
// What this proves that the headless suite cannot: a driver callback reaches
// `Session::process` at the size the driver granted; `prepare` and `release`
// arrive from the device's own start and stop; the 20 ms timer answers plugin
// restart requests and frees retired graphs; and a real plugin, found by its
// `plugin_refs` row, sits in the chain. "No audio device" is not a failure
// here, for the same reason as in `adi_audio_probe`: CI has none.
//
// It does not play clips. There is no clip reader yet (step 7's first engine
// piece, and a `sourcesFor` node when it arrives) -- so a project is silent
// unless `--tone` pushes something into a track, or a device makes sound of
// its own.

#include "adi/engine/param_ops.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "juce/device_bridge.hpp"
#include "juce/juce_device_loader.hpp"
#include "juce/play_edits.hpp"
#include "juce/play_diagnostics.hpp"
#include "juce/plugin_search_settings.hpp"
#include "juce/vst3_host.hpp"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

/// A sine at -18 dBFS: loud enough to hear a chain, quiet enough to leave on.
class SineNode final : public adi::engine::Node {
public:
    SineNode(double hz, float gain) : hz_(hz), gain_(gain) {}
    void process(const adi::engine::NodeIo& io) noexcept override {
        const double sr = io.sampleRate > 0.0 ? io.sampleRate : 48000.0;
        const double step = 2.0 * kPi * hz_ / sr;
        double ph = phase_;
        for (std::int32_t i = 0; i < io.frames; ++i) {
            const float v = gain_ * static_cast<float>(std::sin(ph));
            for (std::int32_t c = 0; c < io.channels; ++c)
                io.out[c][io.blockOffset + i] = v;
            ph += step;
            if (ph > 2.0 * kPi) ph -= 2.0 * kPi;
        }
        phase_ = ph;
    }
    [[nodiscard]] const char* name() const noexcept override { return "tone"; }
private:
    double hz_;
    float gain_;
    double phase_ = 0.0;
};

/// Wraps the session so the report can say what LEFT the master: a peak, in
/// dBFS, per phase. "The graph ran" and "audio came out" are different claims.
class MeteredSession final : public adi::engine::BlockProcessor {
public:
    explicit MeteredSession(adi::engine::Session& s) : s_(&s) {}
    void prepare(double sampleRate, std::int32_t maxFrames) override { s_->prepare(sampleRate, maxFrames); }
    void release() override { s_->release(); }
    void processDropout(std::int64_t streamStart, std::int32_t frames) noexcept override {
        s_->processDropout(streamStart, frames);
    }
    void process(const adi::engine::AudioIo& io) noexcept override {
        s_->process(io);
        float pk = 0.0f;
        for (std::int32_t c = 0; c < io.numOut; ++c) {
            const float* o = io.out != nullptr ? io.out[c] : nullptr;
            if (o == nullptr) continue;
            for (std::int32_t i = 0; i < io.frames; ++i) pk = std::max(pk, std::fabs(o[i]));
        }
        float cur = peak_.load(std::memory_order_relaxed);
        while (pk > cur && !peak_.compare_exchange_weak(cur, pk, std::memory_order_relaxed)) {}
    }
    /// Read and reset -- one phase's peak.
    float takePeak() noexcept { return peak_.exchange(0.0f, std::memory_order_relaxed); }
private:
    adi::engine::Session* s_;
    std::atomic<float> peak_{0.0f};
};

// Only --diagnostics uses this forwarding callback. Defaults keep the original
// bridge directly registered. Its fixed storage is consumed after removal.
class MeasuredCallback final : public juce::AudioIODeviceCallback {
public:
    MeasuredCallback(adi::device::DeviceBridge& bridge,adi::engine::Session& session,adi_play::CallbackTimings& timings)
        :bridge_(bridge),session_(session),timings_(timings){}
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        bridge_.audioDeviceAboutToStart(device);
        if(const auto* graph=session_.graph().currentGraph())workersAtStart=graph->renderWorkerCount();
    }
    void audioDeviceStopped() override {
        if(const auto* graph=session_.graph().currentGraph()){finalGraph=graph->stats();workersAtStop=graph->renderWorkerCount();}
        ++stops;bridge_.audioDeviceStopped();
    }
    void audioDeviceError(const juce::String& message) override {bridge_.audioDeviceError(message);}
    void audioDeviceIOCallbackWithContext(const float* const* in,int numIn,float* const* out,int numOut,int frames,
        const juce::AudioIODeviceCallbackContext& context) override {
        adi_play::CallbackTiming row;row.frames=frames;row.numIn=numIn;row.numOut=numOut;
        row.streamSample=bridge_.core().streamTime();row.sampleRate=bridge_.core().sampleRate();
        row.threadId=adi_play::measurementThread();row.cpuStart=adi_play::measurementCpu();
        row.startTicks=adi_play::measurementTicks();
        bridge_.audioDeviceIOCallbackWithContext(in,numIn,out,numOut,frames,context);
        row.endTicks=adi_play::measurementTicks();row.cpuEnd=adi_play::measurementCpu();timings_.record(row);
    }
    adi::engine::GraphStats finalGraph;
    std::uint32_t workersAtStart=0,workersAtStop=0;
    unsigned stops=0;
private:
    adi::device::DeviceBridge& bridge_;
    adi::engine::Session& session_;
    adi_play::CallbackTimings& timings_;
};

std::string dbfs(float peak) {
    if (peak <= 0.0f) return "silence";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f dBFS", 20.0 * std::log10(static_cast<double>(peak)));
    return buf;
}

struct Options {
    std::string file;
    int block = 512;
    double rate = 0.0;      // 0: the project's
    int seconds = 4;
    int resize = 0;
    bool tone = false;
    std::int64_t toneTrack = 0;
    bool dry = false;
    bool list = false;
    bool cacheOnly = false;
    bool refresh = false;
    bool searchOnly = false;
    unsigned scanWorkers = 0; // 0 means the discovery default
    int workers = -1;
    std::string diagnostics;
    std::size_t diagnosticCapacity = 262144;
    bool diagnosticCapacitySet = false;
    bool fixture = false;
    /// ADR-0011 keeps a plug-in that will not load as a bypassed stand-in, so
    /// a render through a missing plug-in is a SUCCESS: the project played,
    /// it just played without the plug-in. That is right for a musician and
    /// useless for CI, which is checking that hosting works at all.
    bool requireDevices = false;
    /// A floor in dBFS the master peak must clear, or the render fails.
    ///
    /// `--require-devices` proves a plug-in LOADED. It does not prove the
    /// graph made a sound, and those are different claims -- `dbfs()` twelve
    /// lines up says so in as many words. A plug-in that loads and outputs
    /// nothing passes every device count there is.
    ///
    /// Unset is the old behaviour: report the peak and gate nothing.
    double requirePeak = 0.0;
    bool requirePeakSet = false;
    bool saveState = false;   // ADR-0142
    double from = 0.0;        // seconds; where the transport starts (ADR-0151)
    bool noPlay = false;      // leave the transport stopped: devices and the tone only
    double render = 0.0;      // seconds rendered offline, no audio device
    std::string renderOutput; // publish a float WAV only after every render gate passes
    std::string deviceType;   // "Windows Audio (Exclusive Mode)", "DirectSound", "CoreAudio"...
    std::string deviceName;
    std::vector<std::string> searchDirs;
    bool expectNoEdits = false;   // 27a: exit 4 if a plug-in sent a parameter change back (ADR-0162)
    /// ADR-0207 d2: the Processing Precision the session runs at.
    adi::engine::Precision precision = adi::engine::Precision::Float32;
    /// Exit 2 unless the graph hands every loaded device double, and every
    /// VST3 among them is set up at kSample64. Needs --precision 64.
    bool requireDouble = false;
};

int usage() {
    std::printf(
        "adi_play <project.adi> [--block N] [--rate HZ] [--seconds S] [--resize M]\n"
        "                       [--tone [TRACK]] [--type DEVICE-TYPE] [--device NAME]\n"
        "                       [--search DIR]... [--fixture] [--require-devices]\n"
        "                       [--require-peak DBFS] [--precision 32|64] [--require-double]\n"
        "                       [--dry] [--save-state]\n"
        "                       [--from SECONDS] [--no-play] [--render SECONDS]\n"
        "                       [--render-output WAV] (requires --render; 32-bit float)\n"
        "adi_play --list [--cache-only | --refresh] [--scan-workers 1..4] [--search DIR]... [--search-only DIR]... [--fixture]\n"
        "  --list performs explicit incremental discovery; --cache-only reads only\n"
        "  validated stored metadata. --refresh reprobes successes/rejections, preserving\n"
        "  blocks. Workers apply to incremental/refresh only. --search-only excludes defaults.\n"
        "  --workers N (0..16) forces the worker thresholds to 1 frame / 2 nodes.\n"
        "  --diagnostics PREFIX [--diagnostic-capacity N] writes PREFIX.callbacks.csv\n"
        "  and PREFIX.json after device close. --search-only can scope playback too.\n"
        "  Opens a project, resolves its devices, plays it through the default audio\n"
        "  device at the granted block size. --resize changes the block size half way\n"
        "  through the run without reloading a plugin (ADR-0122). --tone pushes a 220 Hz\n"
        "  sine into TRACK's chain (default: the first non-master track). --type picks a\n"
        "  device type: ASIO (Windows, ADR-0137), \"Windows Audio (Exclusive Mode)\" or\n"
        "  \"DirectSound\" exercise a real block-size change; WASAPI shared grants its own period.\n"
        "  --save-state opens the project for writing and, after the run, writes every\n"
        "  loaded plugin's chunk the project lacks or that differs, as one undoable\n"
        "  transaction (ADR-0142); the next run reports it under 'states'.\n"
        "  The project's audio clips play from --from (default 0) through the transport" "\n"
        "  (ADR-0151); --no-play leaves it stopped. --render renders that many seconds" "\n"
        "  offline with no audio device and prints the master's peak per second." "\n"
        "  While it plays, the parameter-op glue watches every device and reports what" "\n"
        "  plug-ins sent back (ADR-0124); --expect-no-edits fails the run with exit code 4" "\n"
        "  if anything did: an automation value that returns as an edit overrides its" "\n"
        "  own lane (ADR-0162)." "\n"
        "  --precision 64 runs the graph at 64-bit (ADR-0207 d2): every buffer, sum and" "\n"
        "  delay line in double, and double handed to each plug-in that takes it." "\n"
        "  --require-double exits 2 unless every loaded device is handed double." "\n");
    return 2;
}

bool parse(int argc, char** argv, Options& o) {
    const auto bounded=[](const char* text,int minimum,int maximum,int& value) {
        if(!text)return false;
        const auto length=std::char_traits<char>::length(text);
        const auto result=std::from_chars(text,text+length,value);
        return result.ec==std::errc{} && result.ptr==text+length && value>=minimum && value<=maximum;
    };
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](int& idx) -> const char* { return idx + 1 < argc ? argv[++idx] : nullptr; };
        if (a == "--block")        { const char* v = next(i); if (!v) return false; o.block = std::atoi(v); }
        else if (a == "--rate")    { const char* v = next(i); if (!v) return false; o.rate = std::atof(v); }
        else if (a == "--seconds") { const char* v = next(i); if (!v) return false; o.seconds = std::atoi(v); }
        else if (a == "--resize")  { const char* v = next(i); if (!v) return false; o.resize = std::atoi(v); }
        else if (a == "--search")  { const char* v = next(i); if (!v) return false; o.searchDirs.emplace_back(v); }
        else if (a == "--search-only") { const char* v = next(i); if (!v || !*v) return false; o.searchOnly=true; o.searchDirs.emplace_back(v); }
        else if (a == "--scan-workers") {
            const char* value = next(i);
            if (!value || o.scanWorkers != 0) return false;
            const std::string_view number(value);
            const auto end = number.data() + number.size();
            const auto parsed = std::from_chars(number.data(), end, o.scanWorkers);
            if (parsed.ec != std::errc{} || parsed.ptr != end ||
                o.scanWorkers == 0 || o.scanWorkers > adi::scan::kMaximumProbeWorkers)
                return false;
        }
        else if (a == "--workers") { if(!bounded(next(i),0,16,o.workers))return false; }
        else if (a == "--diagnostics") { const char* v=next(i);if(!v || !*v)return false;o.diagnostics=v; }
        else if (a == "--diagnostic-capacity") { int value=0;if(!bounded(next(i),1,1000000,value))return false;
            o.diagnosticCapacity=static_cast<std::size_t>(value);o.diagnosticCapacitySet=true; }
        else if (a == "--type")    { const char* v = next(i); if (!v) return false; o.deviceType = v; }
        else if (a == "--device")  { const char* v = next(i); if (!v) return false; o.deviceName = v; }
        else if (a == "--expect-no-edits") o.expectNoEdits = true;
        else if (a == "--precision") {
            const char* v = next(i); if (!v) return false;
            const std::string w = v;
            if (w == "64") o.precision = adi::engine::Precision::Float64;
            else if (w == "32") o.precision = adi::engine::Precision::Float32;
            else return false;
        }
        else if (a == "--require-double") o.requireDouble = true;
        else if (a == "--tone") {
            o.tone = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') o.toneTrack = std::atoll(argv[++i]);
        }
        else if (a == "--dry")     o.dry = true;
        else if (a == "--list")    o.list = true;
        else if (a == "--cache-only") o.cacheOnly = true;
        else if (a == "--refresh") o.refresh = true;
        else if (a == "--fixture") o.fixture = true;
        else if (a == "--require-devices") o.requireDevices = true;
        else if (a == "--require-peak") {
            const char* v = next(i); if (!v) return false;
            o.requirePeak = std::atof(v); o.requirePeakSet = true;
        }
        else if (a == "--save-state") o.saveState = true;
        else if (a == "--no-play") o.noPlay = true;
        else if (a == "--from") { const char* v = next(i); if (!v) return false; o.from = std::atof(v); }
        else if (a == "--render") { const char* v = next(i); if (!v) return false; o.render = std::atof(v); }
        else if (a == "--render-output") { const char* v = next(i); if (!v || !*v) return false; o.renderOutput = v; }
        else if (a == "--help" || a == "-h") return false;
        else if (!a.empty() && a[0] == '-') { std::printf("unknown option %s\n", a.c_str()); return false; }
        else o.file = a;
    }
    if (o.block <= 0 || o.seconds <= 0) return false;
    if ((o.cacheOnly || o.refresh) && !o.list) return false;
    if (o.cacheOnly && o.refresh) return false;
    if (o.scanWorkers != 0 && (!o.list || o.cacheOnly)) return false;
    if(o.diagnosticCapacitySet && o.diagnostics.empty())return false;
    if(!o.diagnostics.empty() && (o.list || o.dry || o.render>0 || o.seconds>3600))return false;
    if (o.requireDouble && o.precision != adi::engine::Precision::Float64) return false;
    if (!o.renderOutput.empty() && (!(o.render > 0.0) || !std::isfinite(o.render) || o.list)) return false;
    return o.list || !o.file.empty();
}

std::string n(std::int64_t v) { return std::to_string(v); }

std::int64_t firstNonMaster(const adi::rows::Model& m) {
    for (const adi::rows::Track& t : m.tracks) {
        if (t.kind == "audio" || t.kind == "midi" || t.kind == "instrument" ||
            t.kind == "group" || t.kind == "return")
            return t.id;
    }
    return 0;
}

void report(const adi::engine::Session& s, const adi::device::JuceDeviceLoader& loader,
            const adi::rows::Model& m) {
    std::printf("  project  \"%s\"  %s tracks, %s device rows, %s chains, project rate %s\n",
                m.project.name.c_str(), n(static_cast<std::int64_t>(m.tracks.size())).c_str(),
                n(static_cast<std::int64_t>(m.devices.size())).c_str(),
                n(static_cast<std::int64_t>(m.deviceChains.size())).c_str(),
                n(m.project.sampleRate).c_str());
    const auto& st = s.stats();
    std::printf("  devices  %s loaded, %s placeholders, %s skipped  (loader: %s vst3, %s clap, "
                "%s unhosted, %s not found, %s failed, %s scans)\n",
                n(st.loaded).c_str(), n(st.placeholders).c_str(), n(st.skipped).c_str(),
                n(loader.stats().vst3).c_str(), n(loader.stats().clap).c_str(),
                n(loader.stats().unhosted).c_str(), n(loader.stats().notFound).c_str(),
                n(loader.stats().failed).c_str(), n(loader.stats().scans).c_str());
    std::printf("  states   %s loaded; parameter rows %s applied on top, %s already matched (ADR-0142)\n",
                n(st.statesLoaded).c_str(), n(st.paramsApplied).c_str(), n(st.paramsMatched).c_str());
    for (std::size_t i = 0; i < s.entryCount(); ++i) {
        const adi::engine::Session::Entry& e = s.entryAt(i);
        std::printf("    devices#%s  track %s  %-24s %s%s\n", n(e.deviceId).c_str(),
                    n(e.trackId).c_str(), e.name.c_str(),
                    e.placeholder ? "PLACEHOLDER" : "loaded",
                    e.error.empty() ? "" : ("  -- " + e.error).c_str());
    }
    if (!s.problems().empty()) {
        std::printf("  problems (%s):\n", n(static_cast<std::int64_t>(s.problems().size())).c_str());
        for (const std::string& p : s.problems()) std::printf("    - %s\n", p.c_str());
    }
}

/// ADR-0207 d2: which devices a graph at 64 hands double. A device that does
/// not take it is handed float, converted at its seam; a VST3 that does is
/// set up at kSample64 when it is activated, and says whether it was. True
/// when every loaded device is handed double and every such VST3 is set up
/// at 64, and there is at least one.
bool reportPrecision(adi::engine::Session& s) {
    const bool wide = s.spec().precision == adi::engine::Precision::Float64;
    std::int64_t loaded = 0, doubles = 0, vst3 = 0, vst3At64 = 0;
    for (std::size_t i = 0; i < s.entryCount(); ++i) {
        const adi::engine::Session::Entry& e = s.entryAt(i);
        if (e.placeholder || e.retired) continue;
        ++loaded;
        adi::device::DeviceNode& node = s.devices().nodeAt(e.hostIndex);
        // What the graph decided when it was built, and only while the device
        // still takes it: a CLAP's answer can move at an activation, and the
        // graph keeps the old width until its next rebuild.
        const bool handed = wide && node.handed() == adi::engine::Precision::Float64 && node.processesDouble();
        if (handed) ++doubles;
        if (const auto* v3 = dynamic_cast<const adi::device::Vst3Device*>(&node.instance())) {
            ++vst3;
            if (v3->processingDouble()) ++vst3At64;
        }
    }
    std::printf("  precision %s-bit: %s of %s loaded device(s) handed double; %s of %s VST3 set up at kSample64\n",
                wide ? "64" : "32", n(doubles).c_str(), n(loaded).c_str(), n(vst3At64).c_str(), n(vst3).c_str());
    return loaded > 0 && doubles == loaded && vst3At64 == vst3;
}

}  // namespace

/// ADR-0142: --save-state. Every loaded device's chunk, where the project has
/// none or the plugin's now differs, written as ONE transaction of
/// `device.loadState` -- the save a UI will do, through the same glue.
int saveStates(adi::engine::Session& session, adi::Store& store) {
    adi::engine::ParamOps ops;   // after the session: its devices outlive the glue
    ops.attachSession(session);
    std::vector<adi::OpRequest> out;
    for (std::size_t i = 0; i < session.entryCount(); ++i) {
        const adi::engine::Session::Entry& e = session.entryAt(i);
        if (ops.isAttached(e.deviceId)) ops.snapshot(e.deviceId, 0, out);
    }
    std::int64_t chunks = 0;
    for (const adi::OpRequest& r : out)
        if (r.opType == "device.loadState") ++chunks;
    if (out.empty()) {
        std::printf("  state    nothing to save: every chunk is already in the project\n");
        return 0;
    }
    std::string err;
    if (!ops.writeBlobs(store, err)) {
        std::printf("\nFAILED -- writing state_blobs: %s\n", err.c_str());
        return 1;
    }
    adi::OpJournal journal(store);
    const adi::CommitResult res = journal.commit(out);
    if (!res.ok) {
        std::printf("\nFAILED -- committing the state: %s\n", res.error.c_str());
        return 1;
    }
    std::printf("  state    saved %s chunk(s) in one transaction (%s op(s)); the next run loads them\n",
                n(chunks).c_str(), n(static_cast<std::int64_t>(out.size())).c_str());
    return 0;
}

/// ADR-0151: render `seconds` of the session offline, with no audio device, and
/// print the master's peak for each second. This is the headless proof that a
/// project's clips reach the master; it waits for the disk between blocks
/// (`prime`), which only an offline driver may do.
int renderOffline(adi::engine::Session& session, int channels, double rate, int block, double seconds,
                  bool requirePeakSet, double requirePeak, juce::AudioBuffer<float>* capture = nullptr) {
    if (auto* clips = session.clips(); clips && !clips->waitForWarp()) {
        std::printf("FAILED -- Warp preparation failed\n");
        for (const auto& problem : clips->decodeProblems()) std::printf("  %s\n", problem.c_str());
        return 1;
    }
    if (capture != nullptr) {
        const double frames = seconds * rate;
        if (channels < 1 || !std::isfinite(frames) || frames < 1 || frames > std::numeric_limits<int>::max()) {
            std::printf("FAILED -- render output exceeds the capture frame limit\n"); return 1;
        }
        try { capture->setSize(channels, static_cast<int>(frames)); }
        catch (const std::bad_alloc&) {
            std::printf("FAILED -- insufficient memory for render output\n"); return 1;
        }
    }
    std::vector<std::vector<float>> buf(static_cast<std::size_t>(channels), std::vector<float>(static_cast<std::size_t>(block)));
    std::vector<float*> ptrs;
    for (auto& b : buf) ptrs.push_back(b.data());
    const auto total = static_cast<std::int64_t>(seconds * rate);
    const auto perSecond = static_cast<std::int64_t>(rate);
    std::int64_t done = 0, stream = 0;
    float secondPeak = 0.0f, overall = 0.0f;
    std::int64_t secondStart = 0;
    while (done < total) {
        const auto frames = static_cast<std::int32_t>(std::min<std::int64_t>(block, total - done));
        if (auto* clips = session.clips()) clips->prime();
        adi::engine::AudioIo io;
        io.out = ptrs.data();
        io.numOut = channels;
        io.frames = frames;
        io.streamTimeSamples = stream;
        if (const auto error = session.renderOfflineBlock(io); !error.empty()) {
            std::printf("FAILED -- %s\n", error.c_str());
            return 1;
        }
        if (capture != nullptr)
            for (int c = 0; c < channels; ++c)
                capture->copyFrom(c, static_cast<int>(done), ptrs[static_cast<std::size_t>(c)], frames);
        for (int c = 0; c < channels; ++c)
            for (std::int32_t i = 0; i < frames; ++i)
                secondPeak = std::max(secondPeak, std::fabs(buf[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)]));
        done += frames;
        stream += frames;
        if (done - secondStart >= perSecond || done == total) {
            std::printf("  render    %6.2f s  peak %s\n", static_cast<double>(secondStart) / rate,
                        dbfs(secondPeak).c_str());
            overall = std::max(overall, secondPeak);
            secondPeak = 0.0f;
            secondStart = done;
        }
    }
    const auto* clips = session.clips();
    std::printf("  clips     %s underrun frame(s), %s read error(s)\n",
                n(clips ? static_cast<std::int64_t>(clips->underrunSamples()) : 0).c_str(),
                n(clips ? static_cast<std::int64_t>(clips->readErrors()) : 0).c_str());
    // --require-peak: "the graph ran" and "audio came out" are different
    // claims, and only the first one has a gate without this.
    //
    // A FLOOR, not "is it the word silence". `dbfs()` calls a peak silence
    // only when it is EXACTLY zero, and a render past the end of the content
    // measured -142.1 dBFS here -- a plug-in idling on denormals, which any
    // word-match would have called a pass.
    if (requirePeakSet) {
        if (overall <= 0.0f) {
            std::printf("\nFAILED -- --require-peak %.1f dBFS: the master was SILENT\n",
                        requirePeak);
            return 3;
        }
        const double db = 20.0 * std::log10(static_cast<double>(overall));
        if (db < requirePeak) {
            std::printf("\nFAILED -- --require-peak: master peak %.1f dBFS is below the "
                        "%.1f dBFS floor; the devices loaded but nothing was heard\n",
                        db, requirePeak);
            return 3;
        }
    }
    std::printf("\nok -- %.2f s rendered offline; master peak %s\n", seconds, dbfs(overall).c_str());
    return 0;
}

// Rendering and the edit guard must succeed before any file is opened.
// A failed writer/rename leaves the previous destination untouched.
bool writeRender(const std::string& path, double rate, const juce::AudioBuffer<float>& capture) {
    const auto target = juce::File::getCurrentWorkingDirectory().getChildFile(juce::String(path));
    juce::TemporaryFile temporary(target);
    auto file = temporary.getFile().createOutputStream();
    if (!file || file->failedToOpen()) {
        std::printf("FAILED -- cannot create temporary render output\n"); return false;
    }
    auto* status = file.get();
    std::unique_ptr<juce::OutputStream> stream(std::move(file));
    juce::WavAudioFormat format;
    const auto options = juce::AudioFormatWriterOptions().withSampleRate(rate)
        .withNumChannels(capture.getNumChannels()).withBitsPerSample(32)
        .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    auto writer = format.createWriterFor(stream, options);
    if (!writer || !writer->writeFromAudioSampleBuffer(capture, 0, capture.getNumSamples()) ||
        !writer->flush() || status->getStatus().failed()) {
        std::printf("FAILED -- could not write complete float WAV\n"); return false;
    }
    writer.reset(); // finish header and close before replacing the destination
    if (!temporary.overwriteTargetFileWithTemporary()) {
        std::printf("FAILED -- could not publish render output\n"); return false;
    }
    std::printf("  output    %s (32-bit float WAV)\n", path.c_str());
    return true;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Options o;
    if (!parse(argc, argv, o)) return usage();

    juce::ScopedJuceInitialiser_GUI juceInit;
    std::printf("adi_play -- %s\n\n", juce::SystemStats::getJUCEVersion().toRawUTF8());

    adi::device::JuceDeviceLoader loader(!o.searchOnly);
    if (!o.list && !o.searchOnly) {
        // A song's plug-ins load only from the user's folders, which are the application's settings.
        std::string settingsError;
        if (!adi::device::configurePluginSearchPaths(loader, adi::settings::AppSettings::forApp(adi::appdata::App::Daw), settingsError))
            std::printf("  plug-in folders from the settings not used: %s\n", settingsError.c_str());
    }
    for (const std::string& d : o.searchDirs) {
        const juce::String s(d);
        loader.addSearchPath(juce::File::isAbsolutePath(s)
                                 ? juce::File(s)
                                 : juce::File::getCurrentWorkingDirectory().getChildFile(s));
    }
#if defined(ADI_TEST_VST3)
    if (o.fixture) loader.addSearchPath(juce::File(ADI_TEST_VST3).getParentDirectory());
#else
    if (o.fixture) std::printf("  (no fixture VST3 in this build; --fixture ignored)\n");
#endif

    if (o.list) {
        if (o.scanWorkers != 0) {
            adi::scan::Config config;
            config.workers = o.scanWorkers;
            loader.setScanConfig(config);
            std::printf("  scanner workers requested: %u\n", config.workers);
        }
        const auto mode=o.cacheOnly?adi::device::DiscoveryMode::CacheOnly:
            o.refresh?adi::device::DiscoveryMode::Refresh:adi::device::DiscoveryMode::Incremental;
        const auto discovery=loader.discover(mode);
        if(!discovery)return 1;
        for(const auto& failure:discovery->report.failures)
            std::printf("  discovery issue: %s -- %s\n",failure.path.c_str(),failure.error.c_str());
        if(discovery->outcome!=adi::device::DiscoveryOutcome::Published) {
            std::printf("FAILED -- plug-in discovery: %s\n",discovery->error.c_str());return 1;
        }
        const std::vector<std::string> lines = loader.knownPlugins();
        for (const std::string& l : lines) std::printf("  %s\n", l.c_str());
        std::printf("\n%s plugins (validated metadata; %s)\n",n(static_cast<std::int64_t>(lines.size())).c_str(),
            o.cacheOnly?"cache only":o.refresh?"explicit refresh":"incremental discovery");
        return 0;
    }

    adi::StoreError se = adi::StoreError::Ok;
    std::string catalogueError;
    (void)loader.hydrateCatalogue(catalogueError); // metadata only; instance diagnostics retain any error
    auto store = adi::Store::open(o.file, se, /*readOnly=*/!o.saveState);
    if (!store) {
        std::printf("FAILED -- cannot open %s (store error %d)\n", o.file.c_str(), static_cast<int>(se));
        return 1;
    }
    const adi::rows::Model peek = adi::rows::readModel(*store);
    const double rate = o.rate > 0.0 ? o.rate : static_cast<double>(peek.project.sampleRate);

    adi::engine::Session session;
    if(o.workers>=0 && !session.setParallelRendering(static_cast<std::uint32_t>(o.workers),1,2)) {
        std::printf("FAILED -- graph worker override refused\n");return 1;
    }
    // No watchClapGlue. ADR-0179 gave every CLAP instance its own glue, owned
    // by its ClapDevice, and `DeviceHost::add` now registers that device's
    // latency, port and restart epochs through the device CONTRACT -- three
    // sources per device rather than three per host, and without asking what
    // format a device is (ADR-0052 d4).
    //
    // This line watched a host-wide glue, so one plug-in's port rescan
    // rebuilt the graph for every plug-in on the host.
    SineNode tone(220.0, 0.125f);
    std::int64_t toneTrack = 0;
    if (o.tone) {
        toneTrack = o.toneTrack > 0 ? o.toneTrack : firstNonMaster(peek);
        session.setSourcesFor([&](std::int64_t id) {
            return id == toneTrack ? std::vector<adi::engine::Node*>{&tone}
                                   : std::vector<adi::engine::Node*>{};
        });
        std::printf("  tone     220 Hz at -18 dBFS into tracks#%s\n", n(toneTrack).c_str());
    }

    adi::engine::SessionSpec spec;
    spec.sampleRate = rate;
    spec.maxFrames = o.block;
    spec.precision = o.precision;
    spec.offline = o.render > 0;
    spec.performanceState = !spec.offline;
    const bool loaded = session.load(*store, loader.fn(), spec);
    report(session, loader, peek);
    if (!loaded) {
        std::printf("\nFAILED -- %s\n", session.error().c_str());
        return 1;
    }
    const bool allDouble = reportPrecision(session);
    if(o.workers>=0)std::printf("  workers  requested %d, allocated %u; forced minimum frames 1 / eligible nodes 2\n",
        o.workers,session.graph().currentGraph()?session.graph().currentGraph()->renderWorkerCount():0);

    // --require-devices: a stand-in is a FAILURE, not a note in the log.
    //
    // This is an exit code rather than a string for CI to grep, because the
    // string is a report meant for a person and the gate is a fact. A grep
    // for "PLACEHOLDER" passes the day someone rewords the line, and passes
    // silently -- which is the shape of every CI check that stops checking.
    if (o.requireDevices) {
        const auto& st = session.stats();
        if (st.placeholders > 0 || st.skipped > 0) {
            std::printf("\nFAILED -- --require-devices: %s placeholder(s) and %s skipped "
                        "device(s); every device in this project was supposed to load\n",
                        n(st.placeholders).c_str(), n(st.skipped).c_str());
            return 2;
        }
        if (st.loaded == 0) {
            // Zero loaded and zero missing is a project with no devices at
            // all, which passes every count above and proves nothing. CI
            // asked for a render THROUGH a plug-in.
            std::printf("\nFAILED -- --require-devices: no devices in this project at all\n");
            return 2;
        }
    }
    // --require-double: the same as a fact. A device the graph converts at
    // its seam still plays, and a render at 64 through it passes every other
    // gate, so "it played at 64" says nothing about whether the plug-in did.
    if (o.requireDouble && !allDouble) {
        std::printf("\nFAILED -- --require-double: a loaded device is not handed double\n");
        return 2;
    }
    // ADR-0151: a player plays. The transport belongs to the driver, and its
    // commands go in between callbacks -- here, before any device is open.
    // The first pages are read before the first callback, so the opening
    // block is not an underrun.
    if (!o.noPlay) {
        session.transport().locate(static_cast<std::int64_t>(std::llround(o.from * rate)));
        session.transport().play(true);
        if (auto* clips = session.clips(); clips && o.render <= 0.0)
            clips->primeAt(session.transport(), std::chrono::seconds(10), false);
        std::printf("  transport playing from %.3f s%s\n", o.from,
                    session.clips() != nullptr ? "" : "  (no audio clips in this project)");
    }
    if (o.render > 0.0) {
        adi_play::EditWatch edits(session);   // after the session: destroyed before it
        juce::AudioBuffer<float> capture;
        const int rc = edits.finish(renderOffline(session, spec.channels, rate, o.block, o.render, o.requirePeakSet,
                                                  o.requirePeak, o.renderOutput.empty() ? nullptr : &capture),
                                    o.expectNoEdits);
        // In particular, preserve EditWatch's exit 4 and publish nothing for it.
        if (rc != 0 || o.renderOutput.empty()) return rc;
        return writeRender(o.renderOutput, rate, capture) ? 0 : 1;
    }
    if (o.dry) {
        if (o.saveState && saveStates(session, *store) != 0) return 1;
        std::printf("\nok -- loaded and reported; --dry opens no device.\n");
        return 0;
    }

    if(!o.diagnostics.empty()) {
        try {
            for(const auto* suffix:{".callbacks.csv",".json"}) {
                const auto path=adi_play::diagnosticPath(o.diagnostics,suffix);
                if(std::filesystem::exists(path))throw std::runtime_error("diagnostic output already exists");
                if(!path.parent_path().empty())std::filesystem::create_directories(path.parent_path());
            }
        }catch(const std::exception& error){std::printf("FAILED -- diagnostic destination: %s\n",error.what());return 1;}
    }
    juce::AudioDeviceManager mgr;
    if (!o.deviceType.empty()) {
        bool known = false;
        std::string types;
        for (auto* t : mgr.getAvailableDeviceTypes()) {
            types += (types.empty() ? "" : ", ") + t->getTypeName().toStdString();
            if (t->getTypeName() == juce::String(o.deviceType)) known = true;
        }
        if (!known) {
            std::printf("\nFAILED -- no device type '%s'; this build offers: %s\n",
                        o.deviceType.c_str(), types.c_str());
            return 1;
        }
        mgr.setCurrentAudioDeviceType(juce::String(o.deviceType), true);
    }
    const juce::String initErr = mgr.initialiseWithDefaultDevices(0, 2);   // no inputs; CI has no mic
    if (initErr.isNotEmpty() || mgr.getCurrentAudioDevice() == nullptr) {
        std::printf("\nno audio device on this machine -- loaded and reported; nothing to open.%s%s\n",
                    initErr.isNotEmpty() ? " " : "", initErr.toRawUTF8());
        if (o.saveState && saveStates(session, *store) != 0) return 1;
        return o.diagnostics.empty()?0:1;
    }
    juce::AudioDeviceManager::AudioDeviceSetup setup = mgr.getAudioDeviceSetup();
    if (!o.deviceName.empty()) setup.outputDeviceName = juce::String(o.deviceName);
    setup.bufferSize = o.block;
    setup.sampleRate = rate;
    const juce::String setErr = mgr.setAudioDeviceSetup(setup, true);
    if (setErr.isNotEmpty()) {
        std::printf("\nFAILED -- device setup: %s\n", setErr.toRawUTF8());
        return 1;
    }
    juce::AudioIODevice* dev = mgr.getCurrentAudioDevice();
    if (dev == nullptr) {
        std::printf("\nFAILED -- the device vanished after setup\n");
        return 1;
    }
    std::printf("\n  device   %s (%s)\n  granted  %d frames at %.0f Hz  (asked %d at %.0f)\n",
                dev->getName().toRawUTF8(), dev->getTypeName().toRawUTF8(),
                dev->getCurrentBufferSizeSamples(), dev->getCurrentSampleRate(), o.block, rate);

    // Made here, not earlier: the paths above may run --save-state, whose own
    // glue would take the one sink each device has (DeviceInstance::setParamSink).
    adi_play::EditWatch edits(session);
    MeteredSession metered(session);
    adi::device::DeviceBridge bridge(metered);
    bridge.setRequestedBlockSize(o.block);
    adi_play::CallbackTimings timings(o.diagnostics.empty()?0:o.diagnosticCapacity);
    MeasuredCallback measured(bridge,session,timings);
    auto* callback=o.diagnostics.empty()?static_cast<juce::AudioIODeviceCallback*>(&bridge):static_cast<juce::AudioIODeviceCallback*>(&measured);
    adi::device::DeviceHostTimer timer(session.devices());
    timer.start(20);
    edits.start(50);
    mgr.addAudioCallback(callback);

    juce::MessageManager* mm = juce::MessageManager::getInstance();
    nlohmann::json receipt;std::int64_t readyTicks=0;int nativeXrunsAtReady=-1,managerXrunsAtReady=-1;
    if(!o.diagnostics.empty()) {
        const auto deadline=adi_play::measurementTicks()+2*juce::Time::getHighResolutionTicksPerSecond();
        while(timings.observed()==0 && adi_play::measurementTicks()<deadline)mm->runDispatchLoopUntil(10);
        readyTicks=adi_play::measurementTicks();nativeXrunsAtReady=dev->getXRunCount();managerXrunsAtReady=mgr.getXRunCount();
        receipt={{"status",timings.observed()>0?"MEASURED":"NOT RUN"},{"process_id",adi_play::measurementPid()},
            {"executable",juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName().toStdString()},
            {"project",o.file},{"build",
#if defined(NDEBUG)
            "Release"
#else
            "Debug"
#endif
            },{"requested",{{"type",o.deviceType},{"device",o.deviceName},{"sample_rate",rate},{"buffer",o.block},
                {"workers",o.workers},{"worker_override",o.workers>=0}}},
            {"granted",{{"type",dev->getTypeName().toStdString()},{"device",dev->getName().toStdString()},
                {"sample_rate",dev->getCurrentSampleRate()},{"buffer",dev->getCurrentBufferSizeSamples()},
                {"bit_depth",dev->getCurrentBitDepth()},{"input_channels",dev->getActiveInputChannels().countNumberOfSetBits()},
                {"output_channels",dev->getActiveOutputChannels().countNumberOfSetBits()},
                {"input_latency_samples",dev->getInputLatencyInSamples()},{"output_latency_samples",dev->getOutputLatencyInSamples()},
                {"workers_allocated",measured.workersAtStart}}},
            {"ready",{{"ticks",readyTicks},{"ticks_per_second",juce::Time::getHighResolutionTicksPerSecond()},
                {"observed_callbacks",timings.observed()},{"stream_playing",dev->isPlaying()}}},
            {"worker_policy",{{"initializer","none"},{"mmcss_verified",false},{"minimum_frames",o.workers>=0?1:256},
                {"minimum_eligible_nodes",o.workers>=0?2:4}}}};
        std::printf("%s %s\n",timings.observed()>0?"ADI_PLAY_READY":"ADI_PLAY_NOT_READY",receipt.dump().c_str());std::fflush(stdout);
    }
    const int totalMs=!o.diagnostics.empty() && timings.observed()==0?0:o.seconds*1000;
    bool resizeExercised = false;
    bool resizeMissed = false;
    float peakFirst = 0.0f;
    if (o.resize > 0) {
        mm->runDispatchLoopUntil(totalMs / 2);
        peakFirst = metered.takePeak();
        const std::int64_t callbacksBefore = bridge.core().callbacks();
        const std::int64_t publishedBefore = session.graph().stats().published;
        const std::int64_t changesBefore = session.stats().formatChanges;
        const int grantedBefore = dev->getCurrentBufferSizeSamples();
        setup.bufferSize = o.resize;
        const juce::String reErr = mgr.setAudioDeviceSetup(setup, true);
        dev = mgr.getCurrentAudioDevice();
        const int grantedAfter = dev != nullptr ? dev->getCurrentBufferSizeSamples() : 0;
        std::printf("  resized  %d -> %d frames (asked %d)%s%s   after %s callbacks; graphs published %s -> %s\n",
                    grantedBefore, grantedAfter, o.resize,
                    reErr.isNotEmpty() ? "  ERROR " : "", reErr.toRawUTF8(),
                    n(callbacksBefore).c_str(), n(publishedBefore).c_str(),
                    n(session.graph().stats().published).c_str());
        if (grantedAfter != grantedBefore) {
            resizeExercised = true;
            resizeMissed = session.stats().formatChanges == changesBefore;
        } else {
            std::printf("  note     the driver kept %d frames, so the block-size change was NOT exercised "
                        "(WASAPI shared mode grants its own period; try --type \"Windows Audio "
                        "(Exclusive Mode)\" or DirectSound)\n", grantedBefore);
        }
        mm->runDispatchLoopUntil(totalMs - totalMs / 2);
    } else {
        mm->runDispatchLoopUntil(totalMs);
    }
    const float peakLast = metered.takePeak();

    const auto runningProblem = bridge.takeDeviceProblem();
    mgr.removeAudioCallback(callback);
    timer.stop();
    const auto nativeXrunsAtStop=dev?dev->getXRunCount():-1;
    const auto managerXrunsAtStop=mgr.getXRunCount();const auto managerCpuAtStop=mgr.getCpuUsage();
    mgr.closeAudioDevice();
    // Removing our callback deliberately stops its bridge.
    bridge.acknowledgeDeviceSetup();
    const auto closingProblem = bridge.takeDeviceProblem();
    const auto& deviceProblem = runningProblem.isNotEmpty() ? runningProblem : closingProblem;

    const adi::device::DeviceCore& core = bridge.core();
    const adi::engine::Session::Stats& ss = session.stats();
    const adi::engine::GraphHost::Stats& gs = session.graph().stats();
    std::printf("\n  callbacks %s since the device last started; %s blocks through the graph in all "
                "(reconfigurations %d, oversize refusals %s)\n",
                n(core.callbacks()).c_str(), n(gs.blocks).c_str(), core.reconfigurations(),
                n(core.oversizeRefusals()).c_str());
    std::printf("  session   prepares %s, format changes %s, rebuilds %s; graphs published %s, "
                "swaps %s, reclaimed %s\n",
                n(ss.prepares).c_str(), n(ss.formatChanges).c_str(), n(ss.rebuilds).c_str(),
                n(gs.published).c_str(), n(gs.swaps).c_str(), n(gs.reclaimed).c_str());
    std::printf("  timer     %s ticks, %s retaps, %s plugin-driven rebuilds (%s failed)\n",
                n(timer.ticks()).c_str(), n(timer.retaps()).c_str(),
                n(session.devices().stats().rebuilds).c_str(),
                n(session.devices().stats().rebuildsFailed).c_str());
    if (o.resize > 0)
        std::printf("  master    peak %s before the resize, %s after\n", dbfs(peakFirst).c_str(), dbfs(peakLast).c_str());
    else
        std::printf("  master    peak %s\n", dbfs(peakLast).c_str());
    if (o.tone && std::max(peakFirst, peakLast) < 0.001f)
        std::printf("  note      the tone did not reach the master -- is tracks#%s's chain an instrument? "
                    "(an instrument replaces its input; use --tone <track> on an effect chain)\n",
                    n(toneTrack).c_str());
    if (const auto* clips = session.clips())
        std::printf("  clips     %s underrun frame(s), %s read error(s)\n",
                    n(static_cast<std::int64_t>(clips->underrunSamples())).c_str(),
                    n(static_cast<std::int64_t>(clips->readErrors())).c_str());
    const juce::String mismatch = bridge.mismatchReport();
    if (mismatch.isNotEmpty()) std::printf("  note      %s\n", mismatch.toRawUTF8());
    // Before --save-state, which attaches its own glue: finish detaches ours.
    const int editsRc = edits.finish(0, o.expectNoEdits);
    if(!o.diagnostics.empty()) {
        receipt["closed_ticks"]=adi_play::measurementTicks();
        receipt["callbacks"]={{"device_core",core.callbacks()},{"graph_host_blocks",gs.blocks},
            {"oversize_refusals",core.oversizeRefusals()},{"device_reconfigurations",core.reconfigurations()},
            {"stop_notifications",measured.stops},{"device_error",bridge.lastError().toStdString()}};
        receipt["graph"]={{"published",gs.published},{"worker_count_before_release",measured.workersAtStop},
            {"blocks",measured.finalGraph.blocks},{"parallel_levels",measured.finalGraph.parallelLevels},
            {"worker_node_blocks",measured.finalGraph.workerNodeBlocks},{"worker_fallbacks",measured.finalGraph.workerFallbacks}};
        receipt["driver_reports"]={{"device_xruns_at_ready",nativeXrunsAtReady},{"device_xruns_before_close",nativeXrunsAtStop},
            {"manager_xruns_at_ready",managerXrunsAtReady},{"manager_xruns_before_close",managerXrunsAtStop},
            {"manager_cpu_fraction_before_close",managerCpuAtStop},
            {"device_xrun_meaning","ASIO: JUCE kAsioOverload notifications; -1 means unsupported"},
            {"manager_xrun_meaning","native if supported, otherwise JUCE callback-duration estimate"}};
        if(const auto* clips=session.clips())receipt["clips"]={{"underrun_frames",clips->underrunSamples()},{"read_errors",clips->readErrors()}};
        std::string error;
        if(!adi_play::writeDiagnostics(o.diagnostics,timings,receipt,readyTicks,error)) {
            std::printf("FAILED -- diagnostic output: %s\n",error.c_str());return 1;
        }
    }

    if (core.callbacks() == 0) {
        std::printf("\nFAILED -- the device opened but produced no callbacks.\n");
        return 1;
    }
    if (deviceProblem.isNotEmpty()) {
        std::printf("\nFAILED -- device error: %s\n", deviceProblem.toRawUTF8());
        return 1;
    }
    if (resizeMissed) {
        std::printf("\nFAILED -- the driver changed its block size and the session saw no format change.\n");
        return 1;
    }
    if (editsRc != 0) return editsRc;
    if (o.saveState && saveStates(session, *store) != 0) return 1;
    if (o.resize > 0 && resizeExercised)
        std::printf("  resize    exercised: a new graph at the new size on the same instances (ADR-0122 d6)\n");
    std::printf("\nok -- %s blocks through the session, %s graph(s), nothing reloaded.\n",
                n(gs.blocks).c_str(), n(gs.published).c_str());
    return 0;
}
