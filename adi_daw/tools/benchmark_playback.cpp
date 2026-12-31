// SPDX-License-Identifier: AGPL-3.0-or-later
// Exercise the same session, clip readers, mixer and instrument as playback.
// All project creation, page preparation and output checks are off the clock.
#include "benchmark_blocks.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/dsp/oneshot.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/session.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "../tests/temp_directory.hpp"
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "../tests/replace_operator_new.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace {
thread_local unsigned heapCalls = 0;
}
void adi::test::countReplacedNew() noexcept {
    if (adi::audio::onAudioThread) ++heapCalls;
}
void adi::test::countReplacedDelete(void* p) noexcept {
    if (p && adi::audio::onAudioThread) ++heapCalls;
}

namespace adi::bench {
namespace {
using namespace engine;

constexpr std::array<std::string_view, 10> workloads{
    "plain", "beats", "tones", "texture", "re-pitch", "complex", "complexPro",
    "short", "midi", "automation"};
constexpr std::array rates{44100, 48000, 96000};
constexpr std::array sizes{32, 128, 512};
constexpr std::array trackCounts{10, 50, 200};
constexpr auto lengthTicks = textproj::kPPQ * 2; // one second at 120 BPM
constexpr int warmup = 32;

struct Song {
    std::string_view kind;
    int tracks, rate, frames;
    unsigned seed;
    bool wide = false;
};

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void automation(Store& store, int track, bool pan, std::mt19937& rng) {
    const auto id = track * 2 + (pan ? 1 : 0);
    const std::string param = pan ? "pan" : "volume";
    SQLite::Statement row(store.db(),
        "INSERT INTO automation_lanes(id,owner_kind,owner_id,param_ref,time_base,value_domain,"
        "default_value) VALUES(?,'track',?,?,0,'real',0)");
    row.bind(1, id);
    row.bind(2, track);
    row.bind(3, param);
    row.exec();
    std::vector<AutomationPoint> points(513);
    for (std::size_t i = 0; i < points.size(); ++i) {
        auto& point = points[i];
        point.point_id = i + 1;
        point.time = static_cast<std::int64_t>(i) * lengthTicks / 512;
        point.curve = 1;
        const double x = static_cast<double>(rng() % 1001) / 1000;
        point.value = pan ? 1.8 * x - .9 : -24.0 + 18.0 * x;
    }
    require(store.putAutomationData(id, std::nullopt,
        writeStream<AutomationPoint>(FourCC::Automation, points, 1, StreamFlags::SortedByTime)),
        "could not store mixer automation");
}

void midi(Store& store, int track, int clip, std::mt19937& rng) {
    const auto id = std::to_string(track);
    store.db().exec("INSERT INTO device_chains(id,track_id) VALUES(" + id + "," + id + ");"
        "INSERT INTO devices(id,chain_id,ord,plugin_ref_id,name) VALUES(" + id + "," + id +
        ",0,1,'OneShot');INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(" +
        std::to_string(clip) + "," + id + ",'midi',0,0," + std::to_string(lengthTicks) + ")");
    std::vector<NoteRecord> notes(16);
    for (std::size_t i = 0; i < notes.size(); ++i) {
        auto& note = notes[i];
        note.note_id = i + 1;
        note.start_ticks = static_cast<std::int64_t>(i) * lengthTicks / 16;
        note.dur_ticks = lengthTicks / 16 - 1;
        note.key = static_cast<std::uint8_t>(48 + rng() % 25);
        note.vel_on = static_cast<std::uint8_t>(64 + rng() % 63);
        note.vel_off = 48;
        note.probability = 10000;
    }
    require(store.putEventStream(clip, "notes", writeStream<NoteRecord>(FourCC::Notes, notes)),
            "could not store notes");
}

void audioClips(Store& store, int track, int& next, std::string_view kind, int rate, bool stereo) {
    const bool warp = kind != "short" && kind != "plain";
    const int count = kind == "short" ? 32 : 1;
    const int sourceFrames = warp ? rate * 3 / 4 : rate;
    SQLite::Statement row(store.db(),
        "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(?,?,'audio',?,?)");
    SQLite::Statement detail(store.db(),
        "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers)"
        " VALUES(?,?,?,?,?,?)");
    for (int n = 0; n < count; ++n) {
        const auto id = next++;
        row.bind(1, id);
        row.bind(2, track);
        row.bind(3, n * lengthTicks / count);
        row.bind(4, lengthTicks / count);
        row.exec();
        row.reset();
        detail.bind(1, id);
        detail.bind(2, stereo ? 2 : 1);
        detail.bind(3, sourceFrames);
        detail.bind(4, warp ? 1 : 0);
        detail.bind(5, std::string(warp ? kind : "beats"));
        if (warp) {
            const std::array<WarpMarker, 2> anchors{{{0, 0}, {sourceFrames, lengthTicks}}};
            const auto map = audio::writeWarpMap(anchors, static_cast<std::uint64_t>(sourceFrames));
            require(static_cast<bool>(map), "invalid warp map");
            detail.bind(6, map.bytes.data(), static_cast<int>(map.bytes.size()));
        } else {
            detail.bind(6);
        }
        detail.exec();
        detail.reset();
    }
}

// Each group contains ten active tracks. Change the first source of every
// group for the warp, short-clip and instrument cases. The rest form a
// constant plain-audio bed. Automation drives both controls on every strip.
void populate(Store& store, const Song& song, std::mt19937& rng) {
    auto& db = store.db();
    SQLite::Transaction tx(db);
    db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Playback'," +
        std::to_string(song.rate) + ");"
        "INSERT INTO tempo_map(pos_ticks,bpm) VALUES(0,120);"
        "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
        "(901,'return','A',100),(902,'return','B',101),(999,'master','Main',102);"
        "INSERT INTO mixer_strip(track_id) VALUES(901),(902),(999);"
        "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames)"
        " VALUES(1,'play-" + std::to_string(song.seed) + "-" + std::to_string(song.rate) +
        "','source.wav','wav'," + std::to_string(song.rate) + ",1," + std::to_string(song.rate) + "),"
        "(2,'stereo-" + std::to_string(song.seed) + "-" + std::to_string(song.rate) +
        "','stereo.wav','wav'," + std::to_string(song.rate) + ",2," + std::to_string(song.rate) + ")");
    if (song.kind == "midi" || song.kind == "mixed")
        db.exec("INSERT INTO plugin_refs(id,format,uid,name,subtype) "
                "VALUES(1,'internal','adi.oneshot','OneShot','instrument')");
    int next = 1;
    for (int i = 0; i < song.tracks; ++i) {
        const auto group = std::to_string(500 + i / 10);
        if (i % 10 == 0)
            db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(" +
                group + ",'group','Bus'," + std::to_string(i / 10) +
                ");INSERT INTO mixer_strip(track_id) VALUES(" + group + ")");
        const auto id = std::to_string(i + 1);
        const bool mixed = song.kind == "mixed";
        const auto kind = mixed ? workloads[rng() % workloads.size()] :
            (i % 10 == 0 ? song.kind : std::string_view{"plain"});
        const bool notes = kind == "midi";
        const std::string source = notes ? "midi" : "audio";
        const auto send = std::to_string(901 + rng() % 2);
        const auto gain = std::to_string(-12 - static_cast<int>(rng() % 19));
        db.exec("INSERT INTO tracks(id,parent_id,kind,name,index_in_parent) VALUES(" + id +
            "," + group + ",'" + source + "','Part'," + std::to_string(i % 10) +
            ");INSERT INTO mixer_strip(track_id) VALUES(" + id +
            ");INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db) VALUES(" +
            id + ",'track'," + id + ",'track'," + send + ",'send'," + gain + ")");
        if (notes) midi(store, i + 1, next++, rng);
        else {
            const bool stereo = mixed ? rng() % 2 == 0 : (i + i / 10) % 2 != 0;
            audioClips(store, i + 1, next, kind == "automation" ? "plain" : kind, song.rate, stereo);
            if (mixed) db.exec("UPDATE clips SET gain_db=" + std::to_string(-static_cast<int>(rng() % 18)) +
                               " WHERE track_id=" + id);
        }
        if (song.kind == "automation" || (mixed && rng() % 3 == 0)) {
            automation(store, i + 1, false, rng);
            automation(store, i + 1, true, rng);
        }
    }
    tx.commit();
}

void run(const Song& song, int iterations, std::ofstream* rendered) {
    test::TempDirectory dir("benchmark_blocks", "playback");
    std::mt19937 rng(song.seed);
    const double hz = 120.0 + static_cast<double>(rng() % 401);
    const double amplitude = .25 / song.tracks;
    std::vector<float> pcm(static_cast<std::size_t>(song.rate));
    for (int i = 0; i < song.rate; ++i)
        pcm[static_cast<std::size_t>(i)] = static_cast<float>(amplitude *
            (std::sin(2 * std::numbers::pi * hz * i / song.rate) + (i % 997 == 0 ? .5 : 0.0)));
    {
        audio::WavWriter writer(dir.path() / "source.wav", static_cast<std::uint32_t>(song.rate),
                                1, audio::WavFormat::Float32);
        writer.write(pcm.data(), static_cast<std::uint32_t>(song.rate));
        writer.close();
    }
    {
        std::vector<float> stereo(pcm.size() * 2);
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            stereo[i * 2] = pcm[i];
            stereo[i * 2 + 1] = .75f * pcm[(i + 13) % pcm.size()];
        }
        audio::WavWriter writer(dir.path() / "stereo.wav", static_cast<std::uint32_t>(song.rate),
                                2, audio::WavFormat::Float32);
        writer.write(stereo.data(), static_cast<std::uint32_t>(song.rate));
        writer.close();
    }
    StoreError error{};
    auto store = Store::createEmpty(dir.path() / "session.adi", error);
    if (!store) throw std::runtime_error(toString(error));
    populate(*store, song, rng);

    auto session = std::make_unique<Session>();
    const DeviceLoader loader = [](const DeviceRequest& request, std::string& message)
        -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && request.ref->format == "internal" && request.ref->uid == "adi.oneshot")
            return std::make_unique<device::OneShot>();
        message = "unexpected benchmark device";
        return nullptr;
    };
    SessionSpec spec;
    spec.sampleRate = song.rate;
    spec.maxFrames = song.frames;
    spec.precision = song.wide ? Precision::Float64 : Precision::Float32;
    if (!session->load(*store, loader, spec)) throw std::runtime_error(session->error());
    if (!session->problems().empty()) throw std::runtime_error(session->problems().front());
    session->graph().setFadeFrames(0);
    const auto* graph = session->graph().currentGraph();
    require(graph != nullptr, "missing graph");
    for (const auto& entry : session->model().devices) {
        auto* inst = dynamic_cast<device::OneShot*>(session->instanceFor(entry.id));
        require(inst && inst->loaded() && inst->publishSample(pcm, 1, song.rate),
                "instrument did not load");
    }
    if (song.kind == "midi")
        require(!session->model().devices.empty(), "missing instrument");
    auto* clips = session->clips();
    session->transport().loop(0, song.rate);
    session->transport().play();
    std::array<float, 1024> narrow{};
    std::array<double, 1024> wide{};
    float* out[]{narrow.data(), narrow.data() + 512};
    double* out64[]{wide.data(), wide.data() + 512};
    AudioIo io;
    io.numOut = 2;
    io.frames = song.frames;
    if (song.wide) io.out64 = out64;
    else io.out = out;
    const auto stats = graph->stats();
    const auto initialHeapCalls = heapCalls;
    std::vector<double> times(static_cast<std::size_t>(iterations));
    double peak = 0.0;
    for (int block = rendered ? 0 : -warmup; block < iterations; ++block) {
        // Prime before the clock but leave the normal asynchronous reader
        // and the callback's page requests enabled, including at loop wraps.
        if (clips && !clips->prime(std::chrono::seconds(60)))
            throw std::runtime_error("clip preparation failed");
        const auto start = std::chrono::steady_clock::now();
        {
            const audio::CallbackScope callback;
            session->process(io);
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        io.streamTimeSamples += song.frames;
        if (block < 0) continue;
        times[static_cast<std::size_t>(block)] = std::chrono::duration<double, std::micro>(elapsed).count();
        for (int ch = 0; ch < 2; ++ch) {
            for (int i = 0; i < song.frames; ++i) {
                const double x = song.wide ? out64[ch][i] : static_cast<double>(out[ch][i]);
                if (!std::isfinite(x)) throw std::runtime_error("nonfinite playback");
                peak = std::max(peak, std::abs(x));
            }
            if (rendered) {
                const char* data = song.wide ? reinterpret_cast<const char*>(out64[ch]) :
                                               reinterpret_cast<const char*>(out[ch]);
                rendered->write(data, static_cast<std::streamsize>(song.frames) *
                    static_cast<std::streamsize>(song.wide ? sizeof(double) : sizeof(float)));
            }
        }
    }
    require(peak > 0.0, "silent playback");
    require(initialHeapCalls == heapCalls, "callback allocated or released memory");
    require(graph == session->graph().currentGraph(), "graph changed");
    require(stats.eventsDropped == graph->stats().eventsDropped, "event loss");
    require(!clips || (!clips->underrunSamples() && !clips->readErrors()), "clip data loss");
    if (rendered) return;
    const auto summary = summarize(std::move(times), 1e6 * song.frames / song.rate);
    std::printf("%s,%d,%d,%d,%zu,%zu,%d,%.3f,%.3f,%.3f,%zu,%.9g\n",
        song.kind.data(), song.tracks, song.rate, song.frames, session->model().clips.size(),
        graph->nodeCount(), iterations, summary.p50, summary.p99, summary.maximum,
        summary.deadlineMisses, peak);
    std::fflush(stdout);
}

void renderSongs(const std::filesystem::path& file) {
    require(!std::filesystem::exists(file), "choose a new render output file");
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(file, std::ios::binary);
    std::mt19937 rng(0x414449u);
    for (int i = 0; i < 200; ++i) {
        const auto rate = rates[rng() % rates.size()];
        const auto frames = sizes[rng() % sizes.size()];
        const int tracks = 3 + static_cast<int>(rng() % 18);
        const auto seed = static_cast<unsigned>(rng());
        try {
            run({"mixed", tracks, rate, frames, seed, i % 2 != 0}, (rate + frames - 1) / frames, &out);
        } catch (const std::exception& e) {
            throw std::runtime_error("song " + std::to_string(i) + " seed " +
                std::to_string(seed) + " failed: " + e.what());
        }
    }
    out.close();
    std::puts("200 seeded stereo songs rendered");
}

int number(std::string_view value) {
    int n = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || n < 1 || n > 1000000)
        throw std::runtime_error("expected an integer from 1 to 1000000");
    return n;
}
} // namespace

int playback(int argc, char** argv) {
    try {
        if (std::string_view(argv[1]) == "--render-songs") {
            require(argc == 3, "specify one new file for the 200 renders");
            renderSongs(argv[2]);
            return 0;
        }
        int iterations = 1000, tracks = 0, rate = 0, frames = 0;
        std::string_view selection;
        for (int i = 2; i < argc; i += 2) {
            require(i + 1 < argc, "missing playback option value");
            const std::string_view key(argv[i]), value(argv[i + 1]);
            if (key == "--case" && !value.empty()) selection = value;
            else if (key == "--iterations") iterations = number(value);
            else if (key == "--tracks") tracks = number(value);
            else if (key == "--rate") rate = number(value);
            else if (key == "--frames") frames = number(value);
            else throw std::runtime_error("unknown playback option");
        }
        std::puts("project,tracks,rate,frames,clips,nodes,callbacks,p50_us,p99_us,max_us,dropouts,peak");
        int rows = 0;
        for (auto kind : workloads) {
            if (!selection.empty() && selection != kind) continue;
            for (int count : trackCounts) {
                if (tracks && tracks != count) continue;
                for (int hz : rates) {
                    if (rate && rate != hz) continue;
                    for (int size : sizes) {
                        if (frames && frames != size) continue;
                        try {
                            run({kind, count, hz, size, 42}, iterations, nullptr);
                        } catch (const std::exception&) {
                            std::fprintf(stderr, "%s, %d tracks, %d Hz, %d frames: ",
                                         kind.data(), count, hz, size);
                            throw;
                        }
                        ++rows;
                    }
                }
            }
        }
        require(rows > 0, "no matching playback scenario");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "playback benchmark failed: %s\n", e.what());
        return 1;
    }
}
} // namespace adi::bench
