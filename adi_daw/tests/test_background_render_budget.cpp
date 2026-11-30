// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/media/blake3.hpp"
#include "adi/render/background_budget.hpp"
#include "adi/render/heavy_job.hpp"
#include "adi/render/host_dispatch.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace adi;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr std::int32_t rate = 48000, frames = 256, tracks = 12;
constexpr int callbacks = 240;
constexpr auto period = std::chrono::nanoseconds(1'000'000'000LL * frames / rate);

enum class Run { Alone, Proposal, Freeze, BounceInPlace, BounceToNew };
const char *label(Run run) {
    switch (run) {
    case Run::Alone: return "playback only";
    case Run::Proposal: return "proposal render";
    case Run::Freeze: return "Freeze";
    case Run::BounceInPlace: return "Bounce in Place";
    case Run::BounceToNew: return "Bounce to New Track";
    }
    throw std::logic_error("unknown pressure mode");
}

struct Pressure {
    std::atomic<std::uint64_t> renders{0};
    std::atomic<int> rounds{18000};
};

class LoadDevice final : public device::DeviceInstance {
public:
    LoadDevice(Pressure &pressure, bool offline) : pressure_(pressure), offline_(offline) {}
    const device::DeviceIdentity &identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool canProcessOnWorker() const noexcept override { return true; }
    void setOffline(bool offline) noexcept override { offline_ = offline; }
    void process(const engine::NodeIo &io) noexcept override {
        auto state = state_;
        const int rounds = pressure_.rounds.load(std::memory_order_relaxed);
        for (int work = 0; work < rounds; ++work) {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
        }
        state_ = state;
        const auto scale = 0.875f + static_cast<float>(state & 63U) / 512.f;
        for (int channel = 0; channel < io.channels; ++channel)
            for (int frame = 0; frame < io.frames; ++frame) {
                const int offset = io.blockOffset + frame;
                io.out[channel][offset] = io.in[channel][offset] * scale;
            }
        if (offline_)
            pressure_.renders.fetch_add(1, std::memory_order_relaxed);
    }
private:
    Pressure &pressure_;
    bool offline_;
    device::DeviceIdentity identity_{};
    std::uint32_t state_ = 971;
};

struct Fixture {
    test::TempDirectory scratch{"background_render_budget", "project"};
    fs::path project = scratch.path() / "pressure.adi";
    fs::path out = scratch.path() / "rendered";
    Pressure &pressure;
    engine::DeviceLoader loader;

    explicit Fixture(Pressure &shared) : pressure(shared), loader([this](const engine::DeviceRequest &request, std::string &) {
        return std::make_unique<LoadDevice>(pressure, request.exporting);
    }) {
        fs::create_directory(out);
        const auto mediaPath = scratch.path() / "input.wav";
        {
            audio::WavWriter writer(mediaPath, rate, 1, audio::WavFormat::Float32);
            std::array<float, rate> pcm{};
            for (std::size_t i = 0; i < pcm.size(); ++i)
                pcm[i] = static_cast<float>(static_cast<int>(i % 119) - 59) / 1024.f;
            for (int second = 0; second < 8; ++second)
                writer.write(pcm.data(), rate);
            writer.close();
        }
        StoreError error{};
        auto store = Store::createEmpty(project, error);
        if (!store)
            throw std::runtime_error("create pressure project");
        auto &db = store->db();
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Render pressure',48000);"
                "INSERT INTO tempo_map(id,pos_ticks,bpm) VALUES(1,0,120);"
                "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(100,'master','Main',12);"
                "INSERT INTO plugin_refs(id,format,uid,name,subtype) VALUES(1,'vst3','test.budget','Workload','effect');"
                "INSERT INTO media_files(id,hash_blake3,rel_path,format) VALUES(1,'" +
                media::blake3File(mediaPath).hex + "','input.wav','wav');");
        for (int track = 1; track <= tracks; ++track) {
            const auto id = std::to_string(track);
            db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(" + id + ",'audio','Workload " + id + "'," +
                    std::to_string(track - 1) + ");"
                    "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns) VALUES(" + id + "," + id +
                    ",'audio',1,0,8000000000);"
                    "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames) VALUES(" + id +
                    ",1,0,384000);"
                    "INSERT INTO device_chains(id,track_id) VALUES(" + id + "," + id + ");"
                    "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(" + id + "," + id + ",0,1,'Workload');");
        }
    }

    std::unique_ptr<ui::ProjectDocument> playing() {
        std::string error;
        auto document = ui::ProjectDocument::open(project, false, loader, error);
        if (!document)
            throw std::runtime_error(error);
        document->prepare(rate, frames);
        if (!document->session().setParallelRendering(3, frames, 4))
            throw std::runtime_error("configure the live render workers");
        document->session().graph().setFadeFrames(0);
        document->session().transport().play();
        if (!document->session().clips()->prime())
            throw std::runtime_error("prime playback");
        document->configureFreezeTail(0);
        return document;
    }
};

struct Driver {
    std::array<float, frames> left{}, right{};
    std::array<float *, 2> outputs{left.data(), right.data()};
    engine::AudioIo io;
    float peak = 0;

    Driver() {
        io.out = outputs.data();
        io.numOut = static_cast<std::int32_t>(outputs.size());
        io.frames = frames;
    }

    void callback(ui::ProjectDocument &document) {
        document.process(io);
        io.streamTimeSamples += frames;
        for (const float sample : left)
            peak = std::max(peak, std::abs(sample));
    }
};

void calibrate(Pressure &pressure) {
    Fixture fixture(pressure);
    auto document = fixture.playing();
    Driver driver;
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::array<double, 48> times{};
        for (auto &value : times) {
            const auto start = Clock::now();
            driver.callback(*document);
            value = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        }
        std::sort(times.begin(), times.end());
        const double median = times[times.size() / 2];
        const double target = std::chrono::duration<double, std::micro>(period).count() * 0.55;
        if (median > 0.85 * target && median < 1.15 * target)
            break;
        pressure.rounds = static_cast<int>(std::clamp(pressure.rounds.load() * target / median, 600., 1'000'000.));
    }
    document->release();
}

struct Measurement {
    int late = 0;
    std::uint32_t underruns = 0;
    double p99 = 0, longest = 0;
    std::uint64_t renderDeviceBlocks = 0;
    double secondsAfterStop = 0;
};

const char *phaseName(render::HeavyJobPhase phase) {
    switch (phase) {
    case render::HeavyJobPhase::preparing: return "preparing";
    case render::HeavyJobPhase::loadingDevices: return "loading devices";
    case render::HeavyJobPhase::buildingGraph: return "building the graph";
    case render::HeavyJobPhase::rendering: return "rendering";
    case render::HeavyJobPhase::finalizing: return "finalizing";
    }
    return "unknown";
}

// What a job that did not finish was doing, so a failure on a machine nobody
// can watch says whether the job was slow or stuck.
std::string jobState(double waitedSeconds) {
    std::string text = " (waited " + std::to_string(waitedSeconds) + " s; ";
    const auto job = render::currentHeavyJob();
    if (!job)
        return text + "no heavy job admitted)";
    return text + "job '" + job->label + "' " + phaseName(job->phase) + ", devices " +
           std::to_string(job->completedDevices) + "/" + std::to_string(job->totalDevices) + ", progress " +
           (job->fraction < 0 ? std::string("unknown") : std::to_string(job->fraction)) +
           (job->cancelling ? ", cancelling)" : ")");
}

Measurement run(Pressure &pressure, Run kind) {
    Fixture fixture(pressure);
    auto document = fixture.playing();
    render::HostDispatch host;
    render::Job proposal;
    std::stop_source stop;
    std::future<render::Result> preview;
    struct SettlePreview {
        render::HostDispatch &owner;
        std::stop_source &stop;
        std::future<render::Result> &result;
        ~SettlePreview() {
            if (result.valid()) {
                stop.request_stop();
                owner.wait(result);
            }
        }
    } settle{host, stop, preview};
    std::atomic<bool> playing{false};
    std::atomic<bool> done{false};
    Driver driver;
    driver.callback(*document); // publish the running transport before job admission
    const auto initialUnderruns = document->session().clips()->underrunSamples();
    std::array<double, callbacks> times{};
    Measurement result;
    std::jthread audio([&] {
        auto next = Clock::now() + 20ms;
        playing.store(true, std::memory_order_release);
        std::this_thread::sleep_until(next);
        const auto before = pressure.renders.load(std::memory_order_relaxed);
        for (auto &value : times) {
            std::this_thread::sleep_until(next);
            const auto start = Clock::now();
            driver.callback(*document);
            const auto end = Clock::now();
            next += period;
            if (end > next)
                ++result.late;
            value = std::chrono::duration<double, std::micro>(end - start).count();
        }
        result.renderDeviceBlocks = pressure.renders.load(std::memory_order_relaxed) - before;
        done.store(true, std::memory_order_release);
    });
    while (!playing.load(std::memory_order_acquire))
        std::this_thread::yield();
    const auto start = [&] {
        switch (kind) {
        case Run::Alone: return false;
        case Run::Freeze: return document->freezeTrack(1);
        case Run::BounceInPlace: return document->bounceTrackInPlace(1);
        case Run::BounceToNew: return document->bounceTrackToNewTrack(1);
        case Run::Proposal: break;
        }
        auto lease = render::tryStartHeavyJob("Budget proposal", render::HeavyJobPlayback::stoppedOnly);
        if (!lease)
            return false;
        proposal.project = fixture.project;
        proposal.directory = fixture.out;
        proposal.nameTemplate = "proposal";
        proposal.session = {2, rate, frames};
        proposal.encoding.format = audio::WavFormat::Float32;
        proposal.endSample = 8 * rate;
        auto pinned = render::PinnedProject::capture(document->store());
        preview = std::async(std::launch::async, [&, lease = std::move(lease), pinned = std::move(pinned)] {
            if (!render::lowerCurrentWorkerPriority())
                throw std::runtime_error("lower the proposal worker priority");
            render::Control control;
            control.stop = stop.get_token();
            control.onHost = [&](auto action) { host.invoke(std::move(action)); };
            control.offlineAdmission = render::OfflineAdmission::Background;
            control.heavyJob = lease;
            control.pinnedProject = pinned;
            return render::renderWav(proposal, fixture.loader, std::move(control));
        });
        return true;
    };
    const bool startedWhilePlaying = start();
    const auto ownerStart = Clock::now();
    while (!done.load(std::memory_order_acquire)) {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ownerStart).count();
        document->tick(now);
        if (!host.service())
            std::this_thread::sleep_for(200us);
    }
    audio.join();
    if (startedWhilePlaying || result.renderDeviceBlocks != 0 || driver.peak <= 0)
        throw std::runtime_error(std::string(label(kind)) + " bypassed stopped-transport admission");
    result.underruns = document->session().clips()->underrunSamples() - initialUnderruns;
    if (!document->mailbox().post(ui::TransportMailbox::Command::Stop))
        throw std::runtime_error("acknowledge the benchmark Stop");
    driver.callback(*document);
    const auto stopped = Clock::now();
    if (kind != Run::Alone && !start())
        throw std::runtime_error("start after Stop: " + document->error());
    if (preview.valid()) {
        host.wait(preview);
        const auto proposalResult = preview.get();
        if (proposalResult.state != render::JobState::Completed)
            throw std::runtime_error(proposalResult.error);
    }
    const auto end = Clock::now() + 30s;
    while (document->trackRenderRunning() && Clock::now() < end) {
        document->tick(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ownerStart).count());
        std::this_thread::sleep_for(200us);
    }
    const auto waited = std::chrono::duration<double>(Clock::now() - stopped).count();
    if (document->trackRenderRunning())
        throw std::runtime_error(std::string(label(kind)) + " did not finish after Stop" + jobState(waited));
    result.secondsAfterStop = waited;
    if (kind != Run::Alone && kind != Run::Proposal) {
        const auto status = document->takeTrackRenderStatus();
        if (!status || !status->ends_with("complete."))
            throw std::runtime_error(status.value_or(std::string(label(kind)) + " produced no completion"));
    }
    document->release();
    std::sort(times.begin(), times.end());
    result.p99 = times[times.size() * 99 / 100];
    result.longest = times.back();
    return result;
}
} // namespace

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        Pressure pressure;
        if (argc == 3 && std::string(argv[1]) == "--rounds") {
            const auto rounds = std::stoi(argv[2]);
            if (rounds < 600 || rounds > 1'000'000)
                throw std::runtime_error("benchmark rounds out of range");
            pressure.rounds = rounds;
        } else if (argc == 1) {
            calibrate(pressure);
        } else {
            throw std::runtime_error("usage: adi_background_render_budget_tests [--rounds N]");
        }
        std::printf("%d tracks, %d frames at %d Hz, %d callbacks/run, DSP iterations/node %d\n",
                    tracks, frames, rate, callbacks, pressure.rounds.load());
        for (Run kind : {Run::Proposal, Run::Freeze, Run::BounceInPlace, Run::BounceToNew}) {
            const auto alone = run(pressure, Run::Alone);
            const auto attempted = run(pressure, kind);
            std::printf("%s: late %d/%d alone, %d/%d with job refused while playing; p99 process %.1f / %.1f us; "
                        "maximum %.1f / %.1f us; underrun frames %u / %u; completed %.2f s after Stop\n",
                        label(kind), alone.late, callbacks, attempted.late, callbacks, alone.p99, attempted.p99,
                        alone.longest, attempted.longest, alone.underruns, attempted.underruns,
                        attempted.secondsAfterStop);
        }
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Background playback measurement failed: %s\n", error.what());
        return 1;
    }
}
