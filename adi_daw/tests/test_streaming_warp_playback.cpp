// SPDX-License-Identifier: AGPL-3.0-or-later
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "replace_operator_new.hpp"
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/decode.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/audio/warp_render_cache.hpp"
#include "adi/clip_commands.hpp"
#include "adi/edit_plan.hpp"
#include "adi/engine/launcher.hpp"
#include "adi/engine/midi_clips.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/warp_arrangement_clock.hpp"
#include "adi/engine/warp_clip_player.hpp"
#include "adi/engine/warp_projection.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/window_state.hpp"
#include "adi/ui/project_document.hpp"
#include "juce/device_core.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <numbers>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#if defined(ADI_TEST_WARP_WRAP_CALLBACK)
#include <pthread.h>
#endif

namespace {
std::atomic<unsigned> allocations{0}, releases{0};
#if defined(ADI_TEST_WARP_WRAP_CALLBACK)
std::atomic<unsigned> cAllocations{0}, cReleases{0}, locks{0};
#endif
}

#if defined(ADI_TEST_WARP_WRAP_CALLBACK)
extern "C" {
void* __real_malloc(std::size_t size);
void* __real_calloc(std::size_t count, std::size_t size);
void* __real_realloc(void* memory, std::size_t size);
void __real_free(void* memory);
int __real_posix_memalign(void** result, std::size_t alignment, std::size_t size);
int __real_pthread_mutex_lock(pthread_mutex_t* mutex);
int __real_pthread_mutex_trylock(pthread_mutex_t* mutex);

void* __wrap_malloc(std::size_t size) {
    if (adi::audio::onAudioThread) cAllocations.fetch_add(1, std::memory_order_relaxed);
    return __real_malloc(size);
}
void* __wrap_calloc(std::size_t count, std::size_t size) {
    if (adi::audio::onAudioThread) cAllocations.fetch_add(1, std::memory_order_relaxed);
    return __real_calloc(count, size);
}
void* __wrap_realloc(void* memory, std::size_t size) {
    if (adi::audio::onAudioThread) cAllocations.fetch_add(1, std::memory_order_relaxed);
    return __real_realloc(memory, size);
}
void __wrap_free(void* memory) {
    if (memory && adi::audio::onAudioThread) cReleases.fetch_add(1, std::memory_order_relaxed);
    __real_free(memory);
}
int __wrap_posix_memalign(void** result, std::size_t alignment, std::size_t size) {
    if (adi::audio::onAudioThread) cAllocations.fetch_add(1, std::memory_order_relaxed);
    return __real_posix_memalign(result, alignment, size);
}
int __wrap_pthread_mutex_lock(pthread_mutex_t* mutex) {
    if (adi::audio::onAudioThread) locks.fetch_add(1, std::memory_order_relaxed);
    return __real_pthread_mutex_lock(mutex);
}
int __wrap_pthread_mutex_trylock(pthread_mutex_t* mutex) {
    if (adi::audio::onAudioThread) locks.fetch_add(1, std::memory_order_relaxed);
    return __real_pthread_mutex_trylock(mutex);
}
}
#endif

void adi::test::countReplacedNew() noexcept {
    if (adi::audio::onAudioThread) allocations.fetch_add(1, std::memory_order_relaxed);
}

void adi::test::countReplacedDelete(void* memory) noexcept {
    if (memory && adi::audio::onAudioThread) releases.fetch_add(1, std::memory_order_relaxed);
}

namespace {
using namespace adi;
using namespace adi::engine;

constexpr std::uint32_t sourceRate = 48000;
constexpr std::uint32_t framesPerBeat = sourceRate / 2;
constexpr std::int64_t quarter = textproj::kPPQ;
constexpr std::uint32_t sourceBeats = 8;
constexpr std::uint32_t arrangementBeats = 2 * sourceBeats;
constexpr std::uint32_t sourceFrames = framesPerBeat * sourceBeats;
constexpr std::int32_t maxFrames = 512;

int failures = 0;

void check(bool ok, const char* label) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", label);
    }
}

struct Project {
    test::TempDirectory temporary{"streaming_warp", "project"};
    std::filesystem::path source = temporary.path() / "source.wav";
    std::unique_ptr<Store> store;
    std::vector<WarpMarker> markers;

    explicit Project(std::string_view mode) {
        StoreError error{};
        store = Store::createEmpty(temporary.path() / "song.adi", error);
        if (!store) throw std::runtime_error(toString(error));
        std::vector<float> samples(sourceFrames * 2);
        constexpr auto pulseHalfWidth = 48u;
        for (std::uint32_t frame = 0; frame < sourceFrames - pulseHalfWidth; ++frame) {
            // Center each pulse on its source beat. The source contains no attack
            // before its end, so the final clip cutoff does not count as a beat.
            const auto distance = std::min(frame % framesPerBeat, framesPerBeat - frame % framesPerBeat);
            if (distance >= pulseHalfWidth) continue;
            const auto pulse = static_cast<float>(0.4 * (1 + std::cos(std::numbers::pi * distance / pulseHalfWidth)));
            samples[frame * 2] = pulse;
            samples[frame * 2 + 1] = -pulse;
        }
        {
            audio::WavWriter writer(source, sourceRate, 2, audio::WavFormat::Float32);
            writer.write(samples.data(), sourceFrames);
            writer.close();
        }
        const auto digest = media::blake3File(source);
        if (!digest) throw std::runtime_error("hash Warp proof fixture");
        auto& db = store->db();
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Warp proof',48000);"
                "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Warp'),(9,'master','Main')");
        SQLite::Statement mediaRow(db, "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                                        "VALUES(1,?,'source.wav','wav',48000,2,?)");
        mediaRow.bind(1, digest.hex);
        mediaRow.bind(2, sourceFrames);
        mediaRow.exec();
        SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,loop_enabled,loop_start_ticks,loop_len_ticks) "
                                    "VALUES(7,1,'audio',0,?,1,0,?)");
        clip.bind(1, arrangementBeats * quarter);
        clip.bind(2, sourceBeats * quarter);
        clip.exec();
        // Re-Pitch must track the entire ramp even with only two warp anchors.
        const auto beatsPerAnchor = mode == "re-pitch" ? sourceBeats : 1u;
        for (std::uint32_t beat = 0; beat <= sourceBeats; beat += beatsPerAnchor) {
            markers.push_back({beat * framesPerBeat, beat * quarter});
        }
        const auto map = audio::writeWarpMap(markers, sourceFrames);
        if (!map) throw std::runtime_error("write Warp proof markers");
        SQLite::Statement warp(db, "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                                    "VALUES(7,1,?,1,?,?)");
        warp.bind(1, sourceFrames);
        warp.bind(2, std::string(mode));
        warp.bind(3, map.bytes.data(), static_cast<int>(map.bytes.size()));
        warp.exec();
    }

    void tempo(int initialCurve, std::int64_t boundary, double bpm, double initialBpm = 120.0,
               double tension = 0.0) {
        auto& db = store->db();
        db.exec("DELETE FROM tempo_map");
        SQLite::Statement row(db, "INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(?,?,?,?)");
        row.bind(1, 0);
        row.bind(2, initialBpm);
        row.bind(3, initialCurve);
        row.bind(4, tension);
        row.exec();
        row.reset();
        row.bind(1, boundary);
        row.bind(2, bpm);
        row.bind(3, 0);
        row.bind(4, 0.0);
        row.exec();
    }

    void load(Session& session, Precision precision, std::uint32_t rate) {
        SessionSpec spec{2, static_cast<double>(rate), maxFrames};
        spec.precision = precision;
        session.graph().setFadeFrames(0);
        if (!session.load(*store, {}, spec)) throw std::runtime_error(session.error());
        session.transport().locate(0);
        session.transport().play();
    }
};

struct StereoFrame {
    float left = 0, right = 0;
    friend bool operator==(const StereoFrame&, const StereoFrame&) = default;
};

void render(Session& session, Precision width, std::span<StereoFrame> output, std::int32_t blockFrames,
            bool primeFirst = true) {
    std::array<float, maxFrames> left{}, right{};
    std::array<double, maxFrames> leftWide{}, rightWide{};
    float* channels[] = {left.data(), right.data()};
    double* channelsWide[] = {leftWide.data(), rightWide.data()};
    auto streamTime = session.transport().position();
    for (std::size_t first = 0; first < output.size();) {
        if ((first != 0 || primeFirst) && !session.clips()->prime(std::chrono::seconds(5))) {
            throw std::runtime_error("prime Warp proof source");
        }
        const auto frames = std::min(static_cast<std::size_t>(blockFrames), output.size() - first);
        AudioIo io;
        io.frames = static_cast<std::int32_t>(frames);
        io.numOut = 2;
        io.streamTimeSamples = streamTime;
        if (width == Precision::Float64) io.out64 = channelsWide;
        else io.out = channels;
        {
            const audio::CallbackScope callback;
            session.process(io);
        }
        for (std::size_t frame = 0; frame < frames; ++frame) {
            output[first + frame] = width == Precision::Float64
                ? StereoFrame{static_cast<float>(leftWide[frame]), static_cast<float>(rightWide[frame])}
                : StereoFrame{left[frame], right[frame]};
        }
        first += frames;
        streamTime += io.frames;
    }
}

template<class SecondsAtBeat>
std::int64_t beatLandmarks(std::span<const StereoFrame> output, std::uint32_t rate,
                          SecondsAtBeat secondsAtBeat, const char* label) {
    std::vector<std::int64_t> peaks;
    float peak = 0;
    std::int64_t last = -static_cast<std::int64_t>(rate), peakFrame = 0;
    bool coherent = true;
    for (std::size_t frame = 0; frame < output.size(); ++frame) {
        const auto& sample = output[frame];
        coherent = coherent && std::isfinite(sample.left) && std::isfinite(sample.right)
            && std::abs(sample.left + sample.right) < 1e-6f;
        const auto level = std::abs(sample.left);
        if (level < 0.05f) continue;
        const auto at = static_cast<std::int64_t>(frame);
        if (at - last > rate / 8) {
            if (peak > 0) peaks.push_back(peakFrame);
            peak = 0;
        }
        if (level > peak) {
            peak = level;
            peakFrame = at;
        }
        last = at;
    }
    if (peak > 0) peaks.push_back(peakFrame);
    auto worst = std::int64_t{0};
    for (std::size_t beat = 0; beat < std::min<std::size_t>(arrangementBeats, peaks.size()); ++beat) {
        const auto expected = std::llround(rate * secondsAtBeat(static_cast<double>(beat)));
        worst = std::max(worst, static_cast<std::int64_t>(std::abs(peaks[beat] - expected)));
    }
    std::printf("%s: %zu/%u beats, max grid error %lld samples (%.3f ms) at %u Hz\n",
                label, peaks.size(), arrangementBeats, static_cast<long long>(worst),
                1000.0 * static_cast<double>(worst) / rate, rate);
    check(coherent, "warped pulses stay finite and keep their stereo polarity");
    check(peaks.size() == arrangementBeats, "every beat plays once across the clip loop");
    return worst;
}

double rampSecondsAtBeat(double beat) {
    constexpr auto slope = 20.0 / arrangementBeats;
    return 60.0 / slope * std::log1p(slope * beat / 120.0);
}

constexpr auto bezierWarpTension = .72;
double bezierWarpSecondsAtBeat(double beat) {
    // Integrate the parametric curve using numerical quadrature. The
    // production clock uses its closed-form integral.
    constexpr auto shape = static_cast<long double>(bezierWarpTension);
    const auto position = static_cast<long double>(beat) / arrangementBeats;
    const auto initial = 1 + shape;
    const auto end = 2 * position / (initial + std::sqrt(initial * initial - 4 * shape * position));
    const auto integrand = [=](long double t) {
        const auto bpm = 120 + 20 * t * (1 - shape + shape * t);
        return (initial - 2 * shape * t) * 60 * arrangementBeats / bpm;
    };
    constexpr int subdivisions = 1024;
    const auto interval = end / subdivisions;
    auto sum = integrand(0) + integrand(end);
    for (int i=1; i<subdivisions; ++i)
        sum += (i % 2 ? 4 : 2) * integrand(i * interval);
    return static_cast<double>(sum * interval / 3);
}

void tempoRamp(std::string_view mode, Precision width, std::uint32_t rate, std::int64_t tolerance,
               bool bezier = false) {
    Project project(mode);
    project.tempo(bezier ? 2 : 1, arrangementBeats * quarter, 140, 120, bezier ? bezierWarpTension : 0);
    if (bezier) {
        const auto saved = project.temporary.path() / "ramp-reopened.adi";
        if (!project.store->saveAs(saved).ok) throw std::runtime_error("save the curved Warp loop");
        project.store.reset();
        StoreError error{};
        project.store = Store::open(saved,error);
        if (!project.store) throw std::runtime_error(toString(error));
    }
    const auto secondsAt = bezier ? bezierWarpSecondsAtBeat : rampSecondsAtBeat;
    Session session;
    project.load(session, width, rate);
    if (bezier) {
        auto block = session.beginRender();
        for (std::uint32_t beat=0; beat<=arrangementBeats; ++beat) {
            const auto expected = std::llround(rate * secondsAt(beat));
            check(block.sampleAtTick(beat*quarter)==expected,
                  "reopened Bézier loop uses the independently integrated sample at every beat");
        }
    }
    const auto frames = static_cast<std::size_t>(std::llround(rate * secondsAt(arrangementBeats))) + rate / 10;
    std::vector<StereoFrame> heard(frames);
    render(session, width, heard, 257);
    check(beatLandmarks(heard, rate, secondsAt, mode.data()) <= tolerance,
          "the warped loop follows the analytically integrated 120 to 140 BPM ramp");
    const auto end = static_cast<std::size_t>(std::llround(rate * secondsAt(arrangementBeats)));
    check(std::all_of(heard.begin() + static_cast<std::ptrdiff_t>(end), heard.end(),
                      [](const StereoFrame& sample) { return sample == StereoFrame{}; }),
          "the warped arrangement clip ends on its tempo-ramp boundary");
    const auto loopEdge = static_cast<std::size_t>(std::llround(rate * secondsAt(sourceBeats)));
    constexpr std::size_t leadIn = 512;
    std::array<StereoFrame, 2048> sought{};
    session.transport().play(false);
    session.transport().locate(static_cast<std::int64_t>(loopEdge - leadIn));
    session.transport().play();
    render(session, width, sought, 113);
    check(std::equal(sought.begin(), sought.end(), heard.begin() + static_cast<std::ptrdiff_t>(loopEdge - leadIn)),
          "stopping and seeking across the loop seam reproduces the same audio at a different callback partition");
    check(session.clips()->underrunSamples() == 0 && session.clips()->readErrors() == 0,
          "streaming warp reads the test loop without underruns or disk errors");
}

void typedTempo(std::string_view mode, std::int64_t changeFrame, std::int64_t tolerance) {
    Project project(mode);
    const auto changeTick = static_cast<std::int64_t>(std::llround(static_cast<double>(changeFrame) * quarter / framesPerBeat));
    const auto changeBeat = static_cast<double>(changeTick) / quarter;
    project.tempo(0, changeTick, 120);
    Session session;
    project.load(session, Precision::Float32, sourceRate);
    const auto delay = static_cast<std::size_t>(session.graph().currentGraph()->latencySamples());
    const auto secondsAtBeat = [changeBeat](double beat) {
        if (beat <= changeBeat) return beat / 2;
        return changeBeat / 2.0 + (beat - changeBeat) * 60.0 / 140.0;
    };
    const auto frames = static_cast<std::size_t>(std::llround(sourceRate * secondsAtBeat(arrangementBeats))) + sourceRate / 10 + delay;
    std::vector<StereoFrame> heard(frames);
    std::span<StereoFrame> output = heard;
    const auto switchAt = static_cast<std::size_t>(changeFrame);
    render(session, Precision::Float32, output.first(switchAt), 257);

    // The same journal batch the tempo field uses when replacing the event in force.
    std::array<OpRequest, 2> edit;
    edit[0].opType = "project.removeTempoEvent";
    edit[0].payload = {{"pos", changeTick}};
    edit[1].opType = "project.insertTempoEvent";
    edit[1].payload = {{"pos", changeTick}, {"bpm", 140.0}, {"curve", 0}};
    if (!OpJournal(*project.store).commit(edit).ok || !session.refresh(*project.store)) {
        throw std::runtime_error("publish a typed tempo edit while the transport plays");
    }
    check(session.transport().playing() && session.transport().position() == changeFrame,
          "a typed tempo edit preserves the running transport at the edit boundary");
    // At the R3 test position, the current output is still reading the
    // previous PCM page through the live compensation clock.
    render(session, Precision::Float32, output.subspan(switchAt, 257), 257, false);
    check(session.clips()->underrunSamples() == 0, "the first callback after a typed tempo has ready source audio");
    render(session, Precision::Float32, output.subspan(switchAt + 257), 257);
    const std::string label = "typed " + std::string(mode);
    check(beatLandmarks(output.subspan(delay), sourceRate, secondsAtBeat, label.c_str()) <= tolerance,
          "the typed tempo places each following beat without dropping a landmark");
    check(session.clips()->underrunSamples() == 0 && session.clips()->readErrors() == 0,
          "typed tempo playback has no missing source pages");
}

std::vector<StereoFrame> compensatedPlayback(Session& session, std::size_t frames, std::int32_t blockFrames) {
    const auto* graph = session.graph().currentGraph();
    if (!graph || graph->latencySamples() < 0) throw std::runtime_error("read Warp graph latency");
    const auto latency = static_cast<std::size_t>(graph->latencySamples());
    std::vector<StereoFrame> raw(frames + latency);
    render(session, Precision::Float32, raw, blockFrames);
    return {raw.begin() + static_cast<std::ptrdiff_t>(latency), raw.end()};
}

void r3UsesLocalTempoDomain() {
    for (const auto changeBeat : {arrangementBeats, arrangementBeats + 64}) {
        Project project("complex");
        project.tempo(0, changeBeat * quarter, 300);
        Session session;
        project.load(session, Precision::Float32, sourceRate);
        const auto latency = session.graph().currentGraph()->latencySamples();
        const auto heard = compensatedPlayback(session, framesPerBeat + 1024, maxFrames);
        const auto begin = heard.begin() + framesPerBeat - 4;
        const auto end = begin + 9;
        const auto peak = std::max_element(begin, end, [](const auto& a, const auto& b) { return a.left < b.left; });
        std::printf("Complex clip followed by 300 BPM at beat %u: graph latency %d samples, beat peak %.3f FS\n",
                    changeBeat, latency, static_cast<double>(peak->left));
        check(latency > 0 && peak->left > 0.5f && session.clips()->underrunSamples() == 0,
              "a tempo step at or after the placement end preserves audible streaming R3");
    }

    Project within("complex");
    within.tempo(0, 4 * quarter, 300);
    Session session;
    within.load(session, Precision::Float32, sourceRate);
    check(session.graph().currentGraph()->latencySamples() == 0,
          "a genuinely unsupported tempo step inside the placement retains the prepared fallback");
}

void steadyTempo(std::string_view mode, double bpm, float peakTolerance = 0.002f, double rmsTolerance = 0.0001) {
    Project project(mode);
    project.tempo(0, arrangementBeats * quarter, bpm, bpm);
    Session session;
    project.load(session, Precision::Float32, sourceRate);
    const auto outputFrames = static_cast<std::uint32_t>(std::llround(sourceFrames * 120.0 / bpm));
    const auto heard = compensatedPlayback(session, outputFrames, maxFrames);
    audio::WarpRenderPlan plan;
    plan.source = project.source;
    plan.workFolder = project.temporary.path() / "prepared";
    plan.sourceFrames = sourceFrames;
    plan.outputRate = sourceRate;
    plan.mode = *audio::parseWarpMode(mode);
    for (const auto& marker : project.markers) {
        const auto outputFrame = std::llround(static_cast<double>(marker.sourceFrame) * 120.0 / bpm);
        plan.anchors.push_back({static_cast<std::uint64_t>(marker.sourceFrame), static_cast<std::uint64_t>(outputFrame)});
    }
    const auto prepared = audio::prepareWarp(plan);
    if (!prepared) throw std::runtime_error("render the steady-tempo Warp reference");
    audio::WavReader reader(prepared.prepared->file);
    std::vector<float> reference(outputFrames * 2);
    if (reader.read(reference.data(), outputFrames) != outputFrames) {
        throw std::runtime_error("read the steady-tempo Warp reference");
    }
    double power = 0;
    float peakError = 0;
    // Ignore the clip's outer edge where the first and last filters can see
    // a different boundary. The source loop repeats the same interior.
    constexpr std::uint32_t edgeFrames = 2048;
    for (std::size_t frame = edgeFrames; frame < outputFrames - edgeFrames; ++frame) {
        const auto difference = heard[frame].left - reference[frame * 2];
        power += difference * difference;
        peakError = std::max(peakError, std::abs(difference));
    }
    const auto rms = std::sqrt(power / (outputFrames - 2 * edgeFrames));
    std::printf("steady %s at %.0f BPM: streamed/prepared peak difference %.6f, RMS %.6f\n",
                mode.data(), bpm, peakError, rms);
    check(peakError <= peakTolerance && rms <= rmsTolerance,
          "steady-tempo streaming matches the prepared reference within tolerance");
}

constexpr std::uint32_t reverseStart = 257;
constexpr std::uint32_t reverseLength = 72000;
constexpr std::array reverseOriginalMarkers{WarpMarker{0, 0}, WarpMarker{14000, quarter},
    WarpMarker{46000, 2 * quarter}, WarpMarker{reverseLength, 4 * quarter}};
constexpr std::array reverseExpectedMarkers{WarpMarker{0, 0}, WarpMarker{26000, 2 * quarter},
    WarpMarker{58000, 3 * quarter}, WarpMarker{reverseLength, 4 * quarter}};
constexpr std::array reverseAttacks{6500u, 42000u, 50000u, 65000u};
constexpr std::array reverseBeats{0.5, 2.5, 2.75, 3.5};

enum class ReverseSignal { Pulses, SingleAttacks, Sustained };

void reverseSource(Project& project, bool physicalReverse, bool ramp, ReverseSignal signal = ReverseSignal::Pulses) {
    constexpr auto fileFrames = reverseStart + reverseLength + 509;
    constexpr auto halfWidth = 96u;
    std::vector<float> pcm(fileFrames * 2, 0.7f);
    std::fill_n(pcm.data() + 2 * reverseStart, 2 * reverseLength, 0.0f);
    for (std::size_t attack = 0; attack < reverseAttacks.size(); ++attack) {
        const auto center = reverseAttacks[attack];
        if (signal == ReverseSignal::SingleAttacks) {
            // Each isolated pulse is exactly at the forward source position
            // corresponding to a known reversed fractional beat.
            const auto input = reverseStart + reverseLength - center;
            pcm[2*input] = 0.5f;
            pcm[2*input+1] = -0.2f;
            continue;
        }
        const auto scale = static_cast<float>(attack + 1) / 4.0f;
        for (auto frame = center - halfWidth; frame <= center + halfWidth; ++frame) {
            const auto distance = static_cast<double>(frame) - center;
            const auto pulse = static_cast<float>(0.25 * (1 + std::cos(std::numbers::pi * distance / halfWidth)));
            const auto input = reverseStart + (physicalReverse ? frame : reverseLength - 1 - frame);
            pcm[2 * input] = scale * pulse;
            pcm[2 * input + 1] = -0.2f * pulse;
        }
    }
    if (signal == ReverseSignal::Sustained) {
        for (std::uint32_t frame = 0; frame<reverseLength; ++frame) {
            const auto input = reverseStart + (physicalReverse ? frame : reverseLength-1-frame);
            const auto at = static_cast<double>(frame)/sourceRate;
            pcm[2*input] = static_cast<float>(0.3*std::sin(2*std::numbers::pi*167*at));
            pcm[2*input+1] = static_cast<float>(0.2*std::cos(2*std::numbers::pi*223*at));
        }
    }
    {
        audio::WavWriter writer(project.source, sourceRate, 2, audio::WavFormat::Float32);
        writer.write(pcm.data(), fileFrames);
        writer.close();
    }
    const auto digest = media::blake3File(project.source);
    if (!digest) throw std::runtime_error("hash reversed Warp source");
    const auto map = audio::writeWarpMap(physicalReverse ? reverseExpectedMarkers : reverseOriginalMarkers,
                                        reverseLength);
    if (!map) throw std::runtime_error("store the asymmetric Reverse Warp map");
    auto& db = project.store->db();
    SQLite::Statement mediaRow(db, "UPDATE media_files SET hash_blake3=?,frames=? WHERE id=1");
    mediaRow.bind(1, digest.hex);
    mediaRow.bind(2, fileFrames);
    mediaRow.exec();
    SQLite::Statement warp(db, "UPDATE audio_clips SET src_start_frames=?,src_len_frames=?,warp_markers=? WHERE clip_id=7");
    warp.bind(1, reverseStart);
    warp.bind(2, reverseLength);
    warp.bind(3, map.bytes.data(), static_cast<int>(map.bytes.size()));
    warp.exec();
    SQLite::Statement clip(db, "UPDATE clips SET length_ticks=?,loop_enabled=0,loop_len_ticks=NULL WHERE id=7");
    clip.bind(1, 4 * quarter);
    clip.exec();
    if (!physicalReverse) {
        constexpr std::array<std::int64_t, 1> clipIds{7};
        const auto edit = clip_edit::prepareReverse(*project.store, clipIds, std::nullopt, sourceRate);
        if (!edit.ok) throw std::runtime_error("prepare Reverse Warp: " + edit.error);
        const auto committed = clip_edit::commitPrepared(*project.store, edit);
        if (!committed.ok) throw std::runtime_error("commit Reverse Warp: " + committed.error);
        SQLite::Statement stored(db, "SELECT reverse,src_start_frames,warp_markers FROM audio_clips WHERE clip_id=7");
        if (!stored.executeStep()) throw std::runtime_error("read stored Reverse Warp clip");
        const auto blob = stored.getColumn(2);
        const auto bytes = std::span(static_cast<const std::byte*>(blob.getBlob()),
                                     static_cast<std::size_t>(blob.getBytes()));
        check(stored.getColumn(0).getInt() == 1 && stored.getColumn(1).getInt64() == reverseStart &&
              std::ranges::equal(bytes, map.bytes),
              "Reverse command keeps the physical start and authored AWRP bytes");
    }
    if (ramp) {
        SQLite::Statement loop(db, "UPDATE clips SET length_ticks=?,loop_enabled=1,loop_start_ticks=0,loop_len_ticks=? WHERE id=7");
        loop.bind(1, 8 * quarter);
        loop.bind(2, 4 * quarter);
        loop.exec();
    }
    project.tempo(ramp ? 1 : 0, 4 * quarter, ramp ? 140.0 : 100.0, ramp ? 120.0 : 100.0);
}

void comparePreparedReverse(const Project& project, std::span<const StereoFrame> output,
                            audio::WarpMode mode, float peakTolerance, double rmsTolerance) {
    // The prepared renderer stretches forward PCM through reflected anchors.
    // Reverse its output for the comparison, as the playback page reader did.
    audio::WarpRenderPlan plan;
    plan.source = project.source;
    plan.workFolder = project.temporary.path() / "prepared-reverse";
    plan.sourceStart = reverseStart;
    plan.sourceFrames = reverseLength;
    plan.outputRate = sourceRate;
    plan.mode = mode;
    plan.anchors = {{0, 0}, {14000, 28800}, {46000, 57600}, {reverseLength, output.size()}};
    const auto prepared = audio::prepareWarp(plan);
    if (!prepared) throw std::runtime_error("prepare reversed Warp reference");
    audio::WavReader reader(prepared.prepared->file);
    std::vector<float> pcm(output.size() * 2);
    if (reader.read(pcm.data(), static_cast<std::uint32_t>(output.size())) != output.size())
        throw std::runtime_error("read reversed Warp reference");
    double power = 0;
    float peak = 0;
    for (std::size_t frame = 0; frame < output.size(); ++frame) {
        const auto i = 2*(output.size()-1-frame);
        const auto left = output[frame].left - pcm[i];
        const auto right = output[frame].right - pcm[i+1];
        power += static_cast<double>(left)*left + static_cast<double>(right)*right;
        peak = std::max({peak,std::abs(left),std::abs(right)});
    }
    const auto rms = std::sqrt(power / (2.0*static_cast<double>(output.size())));
    std::printf("reverse %s against #830 steady: peak %.8f, RMS %.8f\n",
                audio::warpModeName(mode), static_cast<double>(peak), rms);
    check(peak <= peakTolerance && rms <= rmsTolerance,
          "steady reversed Warp follows the prepared result within measured tolerance");
}

void reverseRePitch(bool ramp) {
    Project reversed("re-pitch"), reflected("re-pitch");
    reverseSource(reversed, false, ramp);
    reverseSource(reflected, true, ramp);
    const auto rate = ramp ? 44100u : sourceRate;
    const auto width = ramp ? Precision::Float64 : Precision::Float32;
    const auto secondsAtBeat = [ramp](double beat) {
        if (!ramp) return 0.6 * beat;
        const auto firstLap = 12 * std::log1p(std::min(beat, 4.0) / 24.0);
        return firstLap + std::max(beat - 4.0, 0.0) * 60 / 140;
    };
    const auto outputEnd = static_cast<std::size_t>(std::llround(secondsAtBeat(ramp ? 8.0 : 4.0) * rate));
    std::vector<StereoFrame> output(outputEnd + maxFrames), reference(output.size());
    Session reverseSession, reflectedSession;
    reversed.load(reverseSession, width, rate);
    reflected.load(reflectedSession, width, rate);
    check(reverseSession.clips()->problems().empty(), "reversed Re-Pitch streams without a prepared render");
    render(reverseSession, width, output, 321);
    render(reflectedSession, width, reference, 470);
    check(output == reference, "physically reflected PCM and marker map match the Reverse command bit for bit");
    check(std::all_of(output.data() + outputEnd, output.data() + output.size(),
                      [](const StereoFrame& frame) { return frame == StereoFrame{}; }),
          "reversed Re-Pitch stops at the selected end of its audio");

    std::int64_t worst = 0;
    for (int lap = 0; lap < (ramp ? 2 : 1); ++lap) {
        for (std::size_t attack = 0; attack < reverseBeats.size(); ++attack) {
            const auto expected = static_cast<std::int64_t>(
                std::llround(rate * secondsAtBeat(4.0 * lap + reverseBeats[attack])));
            const auto* begin = output.data() + expected - 512;
            const auto* end = output.data() + expected + 512;
            const auto* peak = std::max_element(begin, end,
                [](const StereoFrame& a, const StereoFrame& b) { return a.left < b.left; });
            worst = std::max(worst, std::abs(static_cast<std::int64_t>(peak - output.data()) - expected));
            check(peak->left > 0.1f && peak->right < -0.09f, "reversed attacks keep their asymmetric stereo values");
        }
    }
    check(worst <= 1, "reversed attacks hit the independent tempo integral on every lap");

    if (!ramp)
        comparePreparedReverse(reversed,std::span(output).first(outputEnd),audio::WarpMode::RePitch,0.01f,0.001);

    // Start just before oriented source frame 40960, a PCM page boundary.
    const auto seek = static_cast<std::size_t>(std::llround(secondsAtBeat(ramp ? 6.5 : 2.5) * rate)) - 1200;
    Session cold;
    reversed.load(cold, width, rate);
    cold.transport().play(false);
    cold.transport().locate(static_cast<std::int64_t>(seek));
    cold.transport().play();
    std::array<StereoFrame, 2048> sought{};
    render(cold, width, sought, 243);
    check(std::equal(sought.begin(), sought.end(), output.data() + seek),
          "stop and cold seek restore the same reverse PCM across pages");
    check(reverseSession.clips()->underrunSamples() == 0 && cold.clips()->underrunSamples() == 0 &&
          reverseSession.clips()->readErrors() == 0 && cold.clips()->readErrors() == 0,
          "reverse PCM and cold seek each complete without page underruns or read errors");
    std::printf("reverse Re-Pitch %s: %d laps at %u Hz, max grid error %lld samples\n",
                ramp ? "ramp" : "steady", ramp ? 2 : 1, rate, static_cast<long long>(worst));
}

void reverseBeatsAttacks() {
    constexpr double firstBpm = 120, lastBpm = 140, slope = (lastBpm-firstBpm)/4;
    const auto sampleAtBeat = [&](double beat) {
        const auto seconds = 60/slope*std::log1p(slope*std::min(beat,4.0)/firstBpm) +
            std::max(0.0,beat-4)*60/lastBpm;
        return static_cast<std::size_t>(std::llround(seconds*sourceRate));
    };
    Project project("beats");
    reverseSource(project,false,true,ReverseSignal::SingleAttacks);
    Session session;
    project.load(session,Precision::Float32,sourceRate);
    std::vector<StereoFrame> heard(sampleAtBeat(8));
    render(session,Precision::Float32,heard,289);
    std::size_t worst = 0, attacks = 0;
    for (int lap = 0; lap < 2; ++lap) {
        for (const auto beat : reverseBeats) {
            // Each one-sample source onset is the first frame of its forward
            // slice and therefore the last frame before the reversed boundary.
            const auto expected = sampleAtBeat(4*lap+beat)-1;
            const auto* peak = std::max_element(heard.data()+expected-2,heard.data()+expected+3,
                [](const auto& a, const auto& b) { return a.left < b.left; });
            if (peak->left > 0.49f && peak->right < -0.19f) {
                const auto at = static_cast<std::size_t>(peak-heard.data());
                worst = std::max(worst, at > expected ? at-expected : expected-at);
                ++attacks;
            }
        }
    }
    const auto audibleFrames = std::count_if(heard.begin(),heard.end(),[](const auto& frame) { return frame.left>0.49f; });
    check(attacks == 8 && audibleFrames == 8 && worst <= 1,
          "the reversed Beats loop plays each analytic onset once across the ramp");
    check(session.clips()->problems().empty() && session.clips()->underrunSamples()==0 &&
          session.clips()->readErrors()==0,"reversed Beats streams without page failures or a prepared render");
    std::printf("reverse Beats ramp: %zu/8 attacks, worst grid error %zu samples\n", attacks, worst);
    const auto seek = sampleAtBeat(3.5)-50;
    session.transport().play(false);
    session.transport().locate(static_cast<std::int64_t>(seek));
    session.transport().play();
    std::vector<StereoFrame> sought(sampleAtBeat(4.5)+50-seek);
    render(session,Precision::Float32,sought,113);
    check(std::equal(sought.begin(),sought.end(),heard.data()+seek) && session.clips()->underrunSamples()==0,
          "a reverse Beats cold seek reproduces both attacks around the loop seam");


    Project steady("beats");
    reverseSource(steady,false,false);
    Session flat;
    steady.load(flat,Precision::Float32,sourceRate);
    constexpr std::size_t frames = 115200;
    std::vector<StereoFrame> native(frames);
    render(flat,Precision::Float32,native,313);
    comparePreparedReverse(steady,native,audio::WarpMode::Beats,0.002f,0.0001);
    check(flat.clips()->problems().empty(),"steady reversed Beats streams without a prepared render");
}

void reverseTexture() {
    for (const auto curve : {0,1}) {
        Project project("texture");
        reverseSource(project,false,true);
        const auto boundaryBeat = curve == 0 ? 2 : 4;
        project.tempo(curve, boundaryBeat * quarter, 140);
        const auto before = [&](double beat) {
            return curve == 0 ? beat/2 : 12*std::log1p(beat/24);
        };
        const auto sampleAtBeat = [&](double beat) {
            const auto seconds = before(std::min(beat, static_cast<double>(boundaryBeat))) +
                std::max(0.0, beat - boundaryBeat) * 60 / 140;
            return static_cast<std::size_t>(std::llround(seconds*sourceRate));
        };

        Session session;
        project.load(session,Precision::Float32,sourceRate);
        std::vector<StereoFrame> heard(sampleAtBeat(8));
        render(session,Precision::Float32,heard,311);
        std::size_t worst = 0, landmarks = 0;
        for (int lap = 0; lap<2; ++lap) {
            for (const auto beat : reverseBeats) {
                const auto expected = sampleAtBeat(4*lap+beat);
                const auto* peak = std::min_element(heard.data()+expected-1400,heard.data()+expected+1401,
                    [](const auto& a, const auto& b) { return a.right<b.right; });
                if (peak->right < -0.018f) {
                    const auto at = static_cast<std::size_t>(peak-heard.data());
                    worst = std::max(worst,at>expected ? at-expected : expected-at);
                    ++landmarks;
                }
            }
        }
        std::printf("reverse Texture %s: %zu/8 landmarks, worst %zu samples\n",
                    curve == 0 ? "step" : "ramp",landmarks,worst);
        check(landmarks==8 && worst<=1250,"reversed Texture follows the integrated clock through both loop laps");

        const auto seek = sampleAtBeat(3.5)-1400;
        session.transport().play(false);
        session.transport().locate(static_cast<std::int64_t>(seek));
        session.transport().play();
        std::vector<StereoFrame> sought(sampleAtBeat(4.5)+1400-seek);
        render(session,Precision::Float32,sought,201);
        check(std::equal(sought.begin(),sought.end(),heard.data()+seek),
              "a reverse Texture cold seek preserves grain phase across audible loop boundaries");
        check(session.clips()->problems().empty() && session.clips()->underrunSamples()==0 &&
              session.clips()->readErrors()==0,"reversed Texture plays and seeks with all source PCM available");

        if (curve == 1) {
            const auto saved = project.temporary.path()/"reopened.adi";
            if (!project.store->saveAs(saved).ok) throw std::runtime_error("save reversed Texture project");
            project.store.reset();
            StoreError error{};
            project.store = Store::open(saved,error);
            if (!project.store) throw std::runtime_error("reopen reversed Texture project");
            Session reopened;
            project.load(reopened,Precision::Float32,sourceRate);
            std::vector<StereoFrame> replay(heard.size());
            render(reopened,Precision::Float32,replay,217);
            check(replay==heard,"reopened reversed Texture renders identical PCM");
        }
    }

    Project steady("texture");
    reverseSource(steady,false,false);
    Session flat;
    steady.load(flat,Precision::Float32,sourceRate);
    std::vector<StereoFrame> native(115200);
    render(flat,Precision::Float32,native,313);
    comparePreparedReverse(steady,native,audio::WarpMode::Texture,0.002f,0.0001);
    check(flat.clips()->problems().empty(),"steady reversed Texture streams without a prepared render");
}

void reverseTextureTypedTempo() {
    // Start the edit inside a sounding grain and cross a source-page boundary
    // while the following callbacks use the new project clock.
    constexpr auto changeFrame = std::int64_t{3}*8192 + 64;
    constexpr auto changeTick = (changeFrame*quarter + framesPerBeat/2)/framesPerBeat;
    const auto end = static_cast<std::size_t>(std::llround(static_cast<double>(changeFrame) +
        static_cast<double>(8*quarter-changeTick)*60.0*sourceRate/(140.0*quarter)));
    Project typed("texture"), authored("texture");
    reverseSource(typed,false,true,ReverseSignal::Sustained);
    reverseSource(authored,false,true,ReverseSignal::Sustained);
    typed.tempo(0,changeTick,120);
    authored.tempo(0,changeTick,140);
    Session liveSession, referenceSession;
    typed.load(liveSession,Precision::Float32,sourceRate);
    authored.load(referenceSession,Precision::Float32,sourceRate);
    std::vector<StereoFrame> heard(end), reference(end);
    const auto switchAt = static_cast<std::size_t>(changeFrame);
    auto live = std::span(heard);
    render(liveSession,Precision::Float32,live.first(switchAt),257);

    std::array<OpRequest,2> edit;
    edit[0].opType = "project.removeTempoEvent";
    edit[0].payload = {{"pos",changeTick}};
    edit[1].opType = "project.insertTempoEvent";
    edit[1].payload = {{"pos",changeTick},{"bpm",140.0},{"curve",0}};
    if (!OpJournal(*typed.store).commit(edit).ok || !liveSession.refresh(*typed.store))
        throw std::runtime_error("type tempo while reversed Texture plays");
    check(liveSession.transport().playing() && liveSession.transport().position()==changeFrame,
          "typing a tempo preserves the reversed Texture playhead");
    render(liveSession,Precision::Float32,live.subspan(switchAt,257),257,false);
    render(liveSession,Precision::Float32,live.subspan(switchAt+257),257);
    render(referenceSession,Precision::Float32,reference,463);
    const auto changed = live.subspan(switchAt);
    check(std::any_of(changed.begin(),changed.begin()+257,[](const auto& frame) { return std::abs(frame.left)>0.05f; }),
          "the first new-clock callback contains audible reversed grains");
    check(std::equal(changed.begin(),changed.end(),reference.data()+switchAt),
          "typed and authored tempos produce the same reversed grain phase from the boundary callback");
    check(liveSession.clips()->problems().empty() && liveSession.clips()->underrunSamples()==0 &&
          liveSession.clips()->readErrors()==0, "typed reverse Texture plays immediately with ready source pages");
    const auto step = std::max(std::abs(heard[switchAt].left-heard[switchAt-1].left),
                              std::abs(heard[switchAt].right-heard[switchAt-1].right));
    float largestNearby = 0;
    for (auto i = switchAt-257; i<switchAt+257; ++i) {
        if (i == switchAt) continue;
        largestNearby = std::max({largestNearby,std::abs(heard[i].left-heard[i-1].left),
            std::abs(heard[i].right-heard[i-1].right)});
    }
    std::printf("reverse Texture typed at %lld: %zu exact frames, boundary %.6f vs nearby %.6f FS\n",
        static_cast<long long>(changeFrame), changed.size(), static_cast<double>(step),static_cast<double>(largestNearby));
    check(step <= largestNearby,"typed tempo seam stays within nearby waveform variation");
}

void reverseTextureRenderCursor() {
    const TempoMap tempo{{{0, 100, 2, 0.72}, {12 * quarter, 180, 0, 0}}};
    const WarpArrangementClock clock(tempo, sourceRate);
    constexpr auto origin = static_cast<double>(quarter / 3);
    constexpr auto loopStart = static_cast<double>(quarter / 2);
    constexpr auto loopLength = static_cast<double>(4 * quarter);
    std::vector<float> pcm(120000);
    for (std::size_t i = 0; i < pcm.size(); ++i)
        pcm[i] = static_cast<float>(std::sin(static_cast<double>(i) / 31));
    const std::vector<WarpMarker> markers{{0, 0}, {34000, 2 * quarter}, {120000, 5 * quarter}};
    struct ReadProbe {
        std::span<const float> source;
        std::array<std::int64_t, 12> reads{};
        std::size_t count = 0;
        static float sample(void* context, std::int64_t frame, std::uint16_t) noexcept {
            auto& self = *static_cast<ReadProbe*>(context);
            if (self.count < self.reads.size()) self.reads[self.count] = frame;
            ++self.count;
            return self.source[static_cast<std::size_t>(frame)];
        }
    };
    ReadProbe scalarReader{pcm}, cachedReader{pcm};
    const audio::WarpStreamInput scalarInput{&scalarReader, ReadProbe::sample};
    const audio::WarpStreamInput cachedInput{&cachedReader, ReadProbe::sample};
    const auto firstWrap = std::llround(clock.frameAtTick(origin + loopStart + loopLength));
    const auto secondWrap = std::llround(clock.frameAtTick(origin + loopStart + 2 * loopLength));
    for (const auto grain : {0.001, 0.065}) {
        audio::WarpRenderPlan plan;
        plan.mode = audio::WarpMode::Texture;
        plan.sourceFrames = pcm.size();
        plan.outputRate = sourceRate;
        plan.grainSeconds = grain;
        const WarpClipPlayer player(clock, plan, markers, sourceRate, 1, origin, 12 * quarter,
                                    loopStart, loopLength, true);
        WarpClipPlayer::RenderCursor cursor;
        bool matches = true, audible = false;
        {
            const audio::CallbackScope callback;
            // Keep the cursor through two wraps and an out-of-order seek.
            for (const auto begin : {firstWrap - 150, secondWrap - 89, secondWrap, firstWrap - 433}) {
                for (auto frame = begin; frame < begin + 513; ++frame) {
                    std::array<float, 1> scalar{}, cached{};
                    scalarReader.count = cachedReader.count = 0;
                    matches &= player.renderFrame(frame, scalarInput, scalar) &&
                               player.renderFrame(cursor, frame, cachedInput, cached) && scalar == cached;
                    matches &= scalarReader.count <= scalarReader.reads.size() &&
                               scalarReader.count == cachedReader.count &&
                               std::equal(scalarReader.reads.data(), scalarReader.reads.data() + scalarReader.count,
                                          cachedReader.reads.data());
                    audible |= std::abs(scalar[0]) > 0.1f;
                }
            }
        }
        check(audible && matches, "reversed Texture cursor preserves PCM and reads through wraps and a cold seek");
    }
}

constexpr double bezierTension = 0.72;

double bezierSecondsAtBeat(double beat) {
    // Independently integrate dseconds = 60 / bpm dbeats in the authored
    // quadratic Bezier parameter rather than using the engine's clock.
    const auto fraction = beat / arrangementBeats;
    auto lo = 0.0, hi = 1.0;
    for (int step = 0; step < 48; ++step) {
        const auto middle = (lo + hi) / 2;
        const auto x = middle + bezierTension * middle * (1 - middle);
        if (x < fraction) lo = middle;
        else hi = middle;
    }
    const auto integrand = [](double t) {
        const auto y = t - bezierTension * t * (1 - t);
        const auto dx = 1 + bezierTension * (1 - 2 * t);
        return 60 * arrangementBeats * dx / (120 + 20 * y);
    };
    constexpr int intervals = 256;
    const auto dt = (lo + hi) / (2 * intervals);
    auto sum = integrand(0) + integrand(dt * intervals);
    for (int i = 1; i < intervals; ++i) {
        sum += (i % 2 == 0 ? 2 : 4) * integrand(dt * i);
    }
    return dt * sum / 3;
}

std::vector<StereoFrame> exportWav(const std::filesystem::path& project, std::size_t frames) {
    render::Job job;
    job.project = project;
    job.directory = project.parent_path();
    job.endSample = static_cast<std::int64_t>(frames);
    job.session = SessionSpec{2, sourceRate, 179};
    job.encoding.format = audio::WavFormat::Float32;
    const auto result = render::renderMasterWav(job, {});
    if (result.state != render::JobState::Completed || result.framesWritten != frames) {
        throw std::runtime_error("export Warp proof WAV: " + result.error);
    }
    audio::WavReader reader(result.output);
    if (reader.frames() != frames || reader.channels() != 2 || reader.sampleRate() != sourceRate) {
        throw std::runtime_error("verify Warp proof WAV format and length");
    }
    std::vector<float> samples(frames * 2);
    if (reader.read(samples.data(), static_cast<std::uint32_t>(frames)) != frames) {
        throw std::runtime_error("read Warp proof WAV");
    }
    std::vector<StereoFrame> stereo(frames);
    for (std::size_t i = 0; i < frames; ++i) stereo[i] = {samples[2 * i], samples[2 * i + 1]};
    return stereo;
}

void preparedFallbackNotice() {
    Project project("complex");
    project.tempo(0, 4 * quarter, 300);
    project.store->db().exec("INSERT INTO mixer_strip(track_id) VALUES(1)");
    constexpr std::string_view notice = "clips#7: tempo changes need a new prepared Warp render";
    {
        Session session;
        project.load(session, Precision::Float32, sourceRate);
        const auto* clips = session.clips();
        const auto& diagnostics = clips->problems();
        check(std::find(diagnostics.begin(), diagnostics.end(), notice) != diagnostics.end(),
              "ClipPlayback names the Complex clip using prepared Warp audio");
        check(clips->fatalProblems().empty() && session.problems().empty(),
              "the prepared Warp notice leaves offline preflight resolved");
        const auto frames = 4 * framesPerBeat + sourceRate / 3;
        const auto playback = compensatedPlayback(session, frames, 257);
        const auto exported = exportWav(project.store->path(), frames);
        check(playback == exported && std::any_of(playback.begin(), playback.end(),
              [](const auto& frame) { return std::abs(frame.left) > 0.25f; }),
              "the fallback is audible and exports the same prepared PCM");
        GainStageOptions options;
        options.endSample = static_cast<std::int64_t>(frames);
        const auto gain = session.autoGainStage(*project.store, options);
        if (!gain.commit.ok) std::printf("prepared Warp gain stage: %s\n", gain.commit.error.c_str());
        else if (gain.tracks.size() == 1)
            std::printf("prepared Warp gain-stage RMS %.6f dBFS\n", gain.tracks.front().measuredDb);
        check(gain.commit.ok && gain.tracks.size() == 1 && !gain.tracks.front().silent,
              "auto gain measures the prepared Warp fallback");
    }

    project.store->db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) "
                             "VALUES(8,1,'audio',0,5765760)");
    Session session;
    project.load(session, Precision::Float32, sourceRate);
    const auto fatal = session.clips()->fatalProblems();
    check(fatal.size() == 1 && fatal.front().starts_with("clips#8:") &&
          session.problems().size() == 1 && session.problems().front() == fatal.front(),
          "missing audio remains fatal beside a prepared Warp notice");
}

void playbackExportAndReopen(std::string_view mode, bool bezier) {
    Project project(mode);
    if (bezier) project.tempo(2, arrangementBeats * quarter, 140, 120, bezierTension);
    const auto secondsAtBeat = bezier ? bezierSecondsAtBeat : +[](double beat) { return beat / 2; };
    const auto frames = static_cast<std::size_t>(std::llround(sourceRate * secondsAtBeat(arrangementBeats))) + sourceRate / 10;
    const auto seek = static_cast<std::size_t>(std::llround(sourceRate * secondsAtBeat(3))) - 137;
    const auto savedDirectory = project.temporary.path() / "saved";
    std::filesystem::create_directory(savedDirectory);
    const auto saved = savedDirectory / "copy.adi";
    std::vector<StereoFrame> original;
    bool seekMatches = false;
    {
        Session session;
        project.load(session, Precision::Float32, sourceRate);
        original = compensatedPlayback(session, frames, 257);
        check(mode != "complex" || session.graph().currentGraph()->latencySamples() > 0,
              "steady Complex playback goes through the latency-reporting streaming R3 path");
        const auto error = beatLandmarks(original, sourceRate, secondsAtBeat, mode.data());
        check(error <= (bezier ? 4 : 64), "native Warp acceptance fixture lands on its authored beat grid");

        // Jump back past the page cache's retained tail, then start a different
        // callback partition. The range crosses the pulse 137 frames after seek.
        session.transport().play(false);
        session.transport().locate(static_cast<std::int64_t>(seek));
        session.transport().play();
        const auto sought = compensatedPlayback(session, 4096, 113);
        seekMatches = std::equal(sought.begin(), sought.end(), original.begin() + static_cast<std::ptrdiff_t>(seek));
        check(seekMatches,
              "offline timeline and stop, cold seek, and play return the same compensated PCM");
        check(session.clips()->underrunSamples() == 0 && session.clips()->readErrors() == 0,
              "native playback and cold seek complete without underruns or read errors");
        const auto result = project.store->saveAs(saved);
        if (!result.ok) throw std::runtime_error("save Warp proof project: " + result.error);
    }
    project.store.reset();
    StoreError openError{};
    project.store = Store::open(saved, openError);
    if (!project.store) throw std::runtime_error(toString(openError));
    Session reopenedSession;
    project.load(reopenedSession, Precision::Float32, sourceRate);
    const auto reopened = compensatedPlayback(reopenedSession, frames, 311);
    const auto exported = exportWav(saved, frames);
    const auto reopenMatches = original == reopened;
    const auto exportMatches = original == exported;
    check(reopenMatches, "closing and reopening the saved Warp project preserves compensated PCM bit for bit");
    check(exportMatches, "queued Float32 WAV export equals compensated native playback bit for bit");
    std::printf("M2-A-WARP 7 %s: %zu stereo frames, graph latency %d samples, cold seek %s, reopen %s, export %s\n",
                mode.data(), frames, reopenedSession.graph().currentGraph()->latencySamples(),
                seekMatches ? "exact" : "different", reopenMatches ? "exact" : "different", exportMatches ? "exact" : "different");
}

constexpr std::uint32_t windowStart = 263, placementFrame = 1379;

void requireUnity(bool condition,const char* failure) {
    if (!condition) throw std::runtime_error(failure);
}

enum class UnityMarkerShape { Endpoints, IdentityInterior, ShiftedInterior };
struct TerminalRatio {
    std::uint32_t numerator, denominator, sourceTail, limit;
};
constexpr TerminalRatio terminalUnity{1,1,37,4096};
constexpr TerminalRatio terminalFiveFour{5,4,28,1259};
constexpr TerminalRatio terminalSevenFive{7,5,4684,1769};
constexpr TerminalRatio terminalSixFive{6,5,2734,1024};
constexpr TerminalRatio terminalFourFive{4,5,16389,2560};
constexpr std::uint32_t unityProbeMarker = 8393;
constexpr std::size_t unityInteriorMarkers = 9;

struct SavedWindow {
    test::TempDirectory directory{"arrangement-reversed-r3-unity","project"};
    std::unique_ptr<Store> store;
    const std::uint32_t rate, pageFrames, windowFrames, renderedFrames;

    std::int64_t tick(std::uint32_t at) const {
        return static_cast<std::int64_t>(std::llround(static_cast<double>(at)*quarter/(rate/2)));
    }

    SavedWindow(std::uint32_t sampleRate,audio::WarpMode mode,
                UnityMarkerShape shape=UnityMarkerShape::Endpoints,int channelMode=0,bool changedDiscarded=false,
                bool signedTerminal=false,TerminalRatio ratio=terminalUnity,std::uint32_t terminalPageTail=0)
        : rate(sampleRate),pageFrames((8192u*rate+47999u)/48000u),
          windowFrames((signedTerminal ? 4u : 8u)*pageFrames+(terminalPageTail != 0 ? terminalPageTail : ratio.sourceTail)),
          renderedFrames(windowFrames/ratio.denominator*ratio.numerator) {
        const auto song = directory.path()/"unity.adi";
        StoreError error{};
        store = Store::createEmpty(song,error);
        if (!store) throw std::runtime_error(toString(error));
        const auto path = directory.path()/"stereo.wav";
        const auto samples = windowStart+windowFrames+509;
        std::vector<float> input(2*samples,.94f);
        for (std::uint32_t frame=0;frame<windowFrames;++frame) {
            const auto t = static_cast<double>(frame)/rate;
            const auto section = static_cast<double>(frame/804);
            const auto phase = (995+section*315)*t*2*std::numbers::pi;
            const auto pulse = frame%pageFrames < 29 ? .15 : 0.0;
            for (std::size_t channel=0;channel<2;++channel) {
                const auto edge = channel == 0 ? frame : windowFrames-1-frame;
                double value = 0;
                if (signedTerminal)
                    value = channel == 0 ? .32*std::cos(.051*frame) : -.23*std::cos(.037*frame+.22);
                else if (edge < 257)
                    value = (1+std::cos(edge*std::numbers::pi/257))*.32;
                else if (edge > 2048 && edge < windowFrames-4096)
                    value = channel == 0 ? std::pow(std::sin(phase),3)*.6+pulse
                                         : std::pow(std::cos(phase/2),3)*-.8-pulse;
                if (changedDiscarded && channelMode != 0 && channel != static_cast<std::size_t>(channelMode-1))
                    value = .4*std::sin(phase+.2)+.16*std::cos(.037*static_cast<double>(frame));
                input[(windowStart+frame)*2+channel] = static_cast<float>(value);
            }
        }
        audio::WavWriter writer(path,rate,2,audio::WavFormat::Float32);
        writer.write(input.data(),samples);
        writer.close();
        const auto digest = media::blake3File(path);
        requireUnity(static_cast<bool>(digest),"hash the saved source");
        {
            auto& db = store->db();
            db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Reversed R3'," + std::to_string(rate) + ");"
                    "INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Reverse Wind'),(9,'master','Main');"
                    "DELETE FROM tempo_map;"
                    "INSERT INTO tempo_map(pos_ticks,bpm,curve) VALUES(0,120,0)");
            SQLite::Statement media(db,"INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                                       "VALUES(1,?,'stereo.wav','wav',?,2,?)");
            media.bind(1,digest.hex);
            media.bind(2,rate);
            media.bind(3,samples);
            media.exec();
            SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db) "
                                      "VALUES(7,1,'audio',?,?,-6.020599913279624)");
            clip.bind(1,tick(placementFrame));
            clip.bind(2,tick(renderedFrames));
            clip.exec();
            std::vector<WarpMarker> markers{{0,0}};
            if (shape != UnityMarkerShape::Endpoints) {
                const std::array<std::uint32_t,unityInteriorMarkers> frames{
                    1,4095,4096,4097,unityProbeMarker,16383,4*pageFrames+29,windowFrames-3,windowFrames-1};
                for (const auto frame : frames) {
                    const bool shifted = shape==UnityMarkerShape::ShiftedInterior && frame==unityProbeMarker;
                    markers.push_back({frame,tick(frame+static_cast<std::uint32_t>(shifted))});
                }
            }
            markers.push_back({windowFrames,tick(renderedFrames)});
            const auto blob = audio::writeWarpMap(markers,windowFrames);
            requireUnity(static_cast<bool>(blob),"encode the saved unity Warp fixture");
            SQLite::Statement audioRow(db,"INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,"
                                          "warp_enabled,warp_mode,warp_markers,reverse,channel_mode) VALUES(7,1,?,?,1,?,?,1,?)");
            audioRow.bind(1,windowStart);
            audioRow.bind(2,windowFrames);
            audioRow.bind(3,audio::warpModeName(mode));
            audioRow.bind(4,blob.bytes.data(),static_cast<int>(blob.bytes.size()));
            audioRow.bind(5,channelMode);
            audioRow.exec();
        }
        const auto saved = directory.path()/"reopened.adi";
        requireUnity(store->saveAs(saved).ok,"Save As keeps the reverse unity source");
        store.reset();
        store = Store::open(saved,error);
        if (!store) throw std::runtime_error(toString(error));
        requireUnity(store->db().execAndGet("SELECT channel_mode FROM audio_clips WHERE clip_id=7").getInt()==channelMode,
                     "the reopened unity clip keeps its saved channel row");
    }

    void verifyInteriorMarkers(bool shifted) const {
        SQLite::Statement row(store->db(),"SELECT warp_markers FROM audio_clips WHERE clip_id=7");
        requireUnity(row.executeStep(),"load the saved Warp markers");
        const auto packed=row.getColumn(0);
        const auto map=audio::readWarpMap({static_cast<const std::byte*>(packed.getBlob()),
                                         static_cast<std::size_t>(packed.getBytes())},windowFrames);
        requireUnity(map && map.markers.size()==unityInteriorMarkers+2,
                     "the saved AWRP reader keeps every authored interior point");
        TempoMap tempo;
        tempo.events={{0,120,0}};
        const auto projected=projectWarpAnchors(map.markers,tempo,tick(placementFrame),rate);
        requireUnity(projected.size()==map.markers.size(),"the steady projection keeps every authored interior point");
        for (const auto& anchor : projected)
            requireUnity(anchor.outputFrame==anchor.sourceFrame+(shifted && anchor.sourceFrame==unityProbeMarker ? 1u : 0u),
                         "the saved map projects to exact unity apart from the optional one-frame interior change");
    }

    void load(Session& session,bool prepared,std::uint32_t first=0) {
        SessionSpec spec{2,static_cast<double>(rate),maxFrames};
        spec.synchronousClipReads = prepared;
        session.graph().setFadeFrames(0);
        if (!session.load(*store,{},spec)) throw std::runtime_error(session.error());
        session.transport().locate(first);
        session.transport().play();
    }
};

bool bitEqual(std::span<const StereoFrame> a,std::span<const StereoFrame> b) {
    return std::equal(a.begin(),a.end(),b.begin(),b.end(),[](const auto& first,const auto& next) {
        return std::bit_cast<std::uint32_t>(first.left) == std::bit_cast<std::uint32_t>(next.left) &&
               std::bit_cast<std::uint32_t>(first.right) == std::bit_cast<std::uint32_t>(next.right);
    });
}

constexpr std::size_t r3ChannelTempoFrame = framesPerBeat;
constexpr std::size_t r3ChannelCaptureFrames = r3ChannelTempoFrame + 12288;

std::vector<StereoFrame> r3ChannelPlayback(int mode, bool otherAudible, bool changeTempo) {
    Project project("complex");
    std::vector<float> sourcePcm(sourceFrames * 2);
    const auto selected = mode == 2 ? 1u : 0u;
    for (std::size_t frame = 0; frame < sourceFrames; ++frame) {
        const auto radians = 2.0 * std::numbers::pi * static_cast<double>(frame) / sourceRate;
        sourcePcm[frame * 2 + selected] = static_cast<float>(0.25 * std::sin(440.0 * radians));
        if (otherAudible) {
            sourcePcm[frame * 2 + (1 - selected)] = static_cast<float>(-0.21 * std::sin(311.0 * radians));
        }
    }
    {
        audio::WavWriter writer(project.source, sourceRate, 2, audio::WavFormat::Float32);
        writer.write(sourcePcm.data(), sourceFrames);
        writer.close();
    }
    const auto digest = media::blake3File(project.source);
    if (!digest) throw std::runtime_error("hash the stereo channel-mode fixture");
    {
        auto& db = project.store->db();
        SQLite::Statement mediaRow(db, "UPDATE media_files SET hash_blake3=? WHERE id=1");
        mediaRow.bind(1, digest.hex);
        mediaRow.exec();
        SQLite::Statement clip(db, "UPDATE clips SET loop_enabled=0,loop_len_ticks=NULL,length_ticks=? WHERE id=7");
        clip.bind(1, sourceBeats * quarter);
        clip.exec();
        SQLite::Statement audioRow(db, "UPDATE audio_clips SET channel_mode=?,transpose_semis=3 WHERE clip_id=7");
        audioRow.bind(1, mode);
        audioRow.exec();
    }
    project.tempo(0, quarter, 120.0);

    const auto saved = project.temporary.path() / "channel-mode.adi";
    if (!project.store->saveAs(saved).ok) throw std::runtime_error("save the stereo channel-mode project");
    project.store.reset();
    StoreError openError{};
    project.store = Store::open(saved, openError);
    if (!project.store) throw std::runtime_error(toString(openError));

    Session session;
    project.load(session, Precision::Float32, sourceRate);
    constexpr int expectedLatency = 1723;
    check(session.graph().currentGraph()->latencySamples() == expectedLatency,
          "the reopened pitched stereo clip reports its native R3 delay");
    std::vector<StereoFrame> heard(r3ChannelCaptureFrames);
    auto output = std::span(heard);
    render(session, Precision::Float32, output.first(r3ChannelTempoFrame), 257);
    auto after = output.subspan(r3ChannelTempoFrame);
    if (changeTempo) {
        std::array<OpRequest, 2> edit;
        edit[0].opType = "project.removeTempoEvent";
        edit[0].payload = {{"pos", quarter}};
        edit[1].opType = "project.insertTempoEvent";
        edit[1].payload = {{"pos", quarter}, {"bpm", 140.0}, {"curve", 0}};
        if (!OpJournal(*project.store).commit(edit).ok || !session.refresh(*project.store))
            throw std::runtime_error("publish the typed tempo while the stereo clip plays");
        check(session.transport().playing() && session.transport().position() == r3ChannelTempoFrame,
              "the typed tempo retains the running stereo clip playhead");
        render(session, Precision::Float32, after.first(257), 257, false);
        check(session.clips()->underrunSamples() == 0, "the first new-clock callback has ready stereo PCM");
        after = after.subspan(257);
    }
    render(session, Precision::Float32, after, 257);
    check(session.graph().currentGraph()->latencySamples() == expectedLatency,
          "the active stereo graph retains its configured R3 delay");
    check(session.clips()->problems().empty() && session.clips()->readErrors() == 0 &&
          session.clips()->underrunSamples() == 0, "the reopened stereo clip plays without fallback or page errors");
    return heard;
}

void forwardR3SelectedChannel() {
    for (const int mode : {1, 2}) {
        const auto isolated = r3ChannelPlayback(mode, false, true);
        const auto mixed = r3ChannelPlayback(mode, true, true);
        const auto held = r3ChannelPlayback(mode, true, false);
        const auto picked = std::span<const StereoFrame>(mixed);
        const auto expected = std::span<const StereoFrame>(isolated);
        check(bitEqual(picked.first(r3ChannelTempoFrame), expected.first(r3ChannelTempoFrame)),
              "discarded stereo input cannot affect the selected output at held tempo");
        check(bitEqual(picked.subspan(r3ChannelTempoFrame), expected.subspan(r3ChannelTempoFrame)),
              "discarded stereo input cannot affect the selected output through a typed tempo edit");
        const auto heldTempo = std::span<const StereoFrame>(held);
        check(bitEqual(picked.first(r3ChannelTempoFrame), heldTempo.first(r3ChannelTempoFrame)) &&
              !bitEqual(picked.last(4096), heldTempo.last(4096)),
              "the typed tempo is adopted by the playing selected channel");
        check(std::all_of(picked.begin(), picked.end(), [](const auto& sample) {
                  return std::bit_cast<std::uint32_t>(sample.left) == std::bit_cast<std::uint32_t>(sample.right);
              }), "the saved selection duplicates the processed channel exactly");
        check(std::any_of(picked.begin() + r3ChannelTempoFrame, picked.end(), [](const auto& sample) {
                  return std::abs(sample.left) > 0.1f;
              }), "the selected channel stays audible on the new tempo");
        float steadyPeak = 0, changedPeak = 0;
        for (std::size_t frame = 0; frame < picked.size(); ++frame) {
            auto& peak = frame < r3ChannelTempoFrame ? steadyPeak : changedPeak;
            peak = std::max(peak, std::abs(picked[frame].left - expected[frame].left));
        }
        std::printf("forward R3 channel mode %d at 120 and after 120 to 140: %zu/%zu frames, "
                    "discarded-input peak %.9f/%.9f FS\n", mode, r3ChannelTempoFrame,
                    picked.size() - r3ChannelTempoFrame, static_cast<double>(steadyPeak),
                    static_cast<double>(changedPeak));
    }

    const auto stereo = r3ChannelPlayback(0, true, true);
    const auto changed = std::span<const StereoFrame>(stereo);
    check(std::any_of(changed.begin() + r3ChannelTempoFrame, changed.end(), [](const auto& sample) {
              return std::abs(sample.left - sample.right) > 0.1f;
          }), "ordinary stereo retains distinct channel output on the new tempo");
}

namespace prepared_channel {
constexpr std::uint32_t inputFrames = 48000;
constexpr std::size_t preparedFrames = 19200;

struct SavedProject {
    test::TempDirectory folder{"prepared_channel", "project"};
    const std::filesystem::path projectPath = folder.path() / "saved.adi";

    SavedProject(audio::WarpMode warpMode, int selected, bool otherAudible, double transpose = 3) {
        const auto source = folder.path() / "source.wav";
        std::vector<float> pcm(inputFrames * 2);
        const auto channel = selected == 2 ? 1u : 0u;
        for (std::size_t frame = 0; frame < inputFrames; ++frame) {
            const auto phase = 2.0 * std::numbers::pi * static_cast<double>(frame) / sourceRate;
            const auto fade = std::min({1., static_cast<double>(frame) / 191.,
                static_cast<double>(inputFrames - 1 - frame) / 191.});
            pcm[2 * frame + channel] = static_cast<float>(
                (.25 * std::sin(440. * phase) + .032 * std::sin(523. * phase + .3)) * fade);
            if (otherAudible) {
                const auto moving = .36 * std::sin(444. * phase + .7 + .32 * std::sin(3. * phase));
                pcm[2 * frame + (1 - channel)] = static_cast<float>(
                    (moving + .13 * std::sin(432. * phase - .11) + .09 * std::sin(311. * phase)) * fade);
            }
        }
        {
            audio::WavWriter writer(source, sourceRate, 2, audio::WavFormat::Float32);
            writer.write(pcm.data(), inputFrames);
            writer.close();
        }
        const auto digest = media::blake3File(source);
        if (!digest) throw std::runtime_error("hash the prepared channel-mode source");
        StoreError error{};
        const auto seed = Store::createEmpty(folder.path() / "seed.adi", error);
        if (!seed) throw std::runtime_error(toString(error));
        {
            auto& db = seed->db();
            db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Prepared channel mode',48000);"
                    "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Warp',0),(9,'master','Main',1);"
                    "DELETE FROM tempo_map;");
            SQLite::Statement mediaRow(db, "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                                           "VALUES(1,?,'source.wav','wav',48000,2,?)");
            mediaRow.bind(1, digest.hex);
            mediaRow.bind(2, inputFrames);
            mediaRow.exec();
            SQLite::Statement clip(db, "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,1,'audio',0,?)");
            clip.bind(1, 2 * quarter);
            clip.exec();
            const auto map = audio::writeWarpMap(std::array{WarpMarker{0,0}, WarpMarker{inputFrames,2*quarter}}, inputFrames);
            if (!map) throw std::runtime_error("write prepared channel-mode source map");
            SQLite::Statement warp(db, "INSERT INTO audio_clips(clip_id,media_id,src_len_frames,warp_enabled,warp_mode,warp_markers,"
                                       "transpose_semis) VALUES(7,1,?,1,?,?,?)");
            warp.bind(1, inputFrames);
            warp.bind(2, audio::warpModeName(warpMode));
            warp.bind(3, map.bytes.data(), static_cast<int>(map.bytes.size()));
            warp.bind(4, transpose);
            warp.exec();
        }
        // A 120 BPM source at an authored 300 BPM has stretch ratio .4.
        // The real forward R3 admission falls back to prepared playback.
        OpRequest tempo;
        tempo.opType = "project.insertTempoEvent";
        tempo.payload = {{"pos",0},{"bpm",300.0},{"curve",0}};
        if (!OpJournal(*seed).commit(tempo).ok || !seed->saveAs(projectPath).ok)
            throw std::runtime_error("save the typed prepared fallback tempo");
    }

    std::vector<StereoFrame> hear(int mode, bool reversed = false) const {
        StoreError error{};
        {
            const auto editor = Store::open(projectPath, error);
            if (!editor) throw std::runtime_error(toString(error));
            SQLite::Statement channel(editor->db(), "UPDATE audio_clips SET channel_mode=?,reverse=? WHERE clip_id=7");
            channel.bind(1, mode);
            channel.bind(2, reversed ? 1 : 0);
            channel.exec();
        }
        const auto reopened = Store::open(projectPath, error);
        if (!reopened) throw std::runtime_error(toString(error));
        Session session;
        session.graph().setFadeFrames(0);
        if (!session.load(*reopened, {}, SessionSpec{2,sourceRate,maxFrames}))
            throw std::runtime_error(session.error());
        const auto& problems = session.clips()->problems();
        check(session.graph().currentGraph()->latencySamples() == 0 &&
              problems.size() == 1 && problems.front().find("new prepared Warp render") != std::string::npos &&
              session.clips()->fatalProblems().empty(), "the saved project selects actual prepared R3 with zero delay");
        if (!session.clips()->waitForWarp()) throw std::runtime_error("prepare the selected channel source");
        session.transport().locate(0);
        session.transport().play();
        std::vector<StereoFrame> heard(preparedFrames + 64);
        render(session, Precision::Float32, heard, maxFrames);
        check(std::all_of(heard.begin()+preparedFrames, heard.end(), [](const auto& sample) { return sample == StereoFrame{}; }) &&
              session.clips()->underrunSamples() == 0 && session.clips()->readErrors() == 0,
              "prepared channel-mode playback is ready and ends at the exact saved cutoff");
        heard.resize(preparedFrames);
        return heard;
    }
};

std::set<std::filesystem::path> cachedWaves() {
    std::set<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(audio::defaultDecodeCache().folder()))
        if (entry.path().extension() == ".wav") paths.insert(entry.path().filename());
    return paths;
}

bool copiedLane(std::span<const StereoFrame> stereo, std::span<const StereoFrame> copies, bool right) {
    return std::equal(stereo.begin(), stereo.end(), copies.begin(), copies.end(), [right](const auto& pair,const auto& copy) {
        const auto expected = std::bit_cast<std::uint32_t>(right ? pair.right : pair.left);
        return std::bit_cast<std::uint32_t>(copy.left) == expected && std::bit_cast<std::uint32_t>(copy.right) == expected;
    });
}

std::vector<StereoFrame> reflected(std::vector<StereoFrame> pcm) {
    std::ranges::reverse(pcm);
    return pcm;
}
}

void preparedR3SelectedChannel() {
    using namespace prepared_channel;
    for (const auto& [mode,transpose] : {std::pair{audio::WarpMode::Complex,0.0},
                                         std::pair{audio::WarpMode::Complex,3.0},
                                         std::pair{audio::WarpMode::Tones,3.0}}) {
        // One saved source keeps the media hash and resolved path throughout
        // Stereo -> Left -> Right -> Left -> Stereo.
        SavedProject project(mode,1,true,transpose);
        const auto before = cachedWaves();
        const auto stereo = project.hear(0);
        const auto afterStereo = cachedWaves();
        const auto left = project.hear(1);
        const auto afterLeft = cachedWaves();
        const auto right = project.hear(2);
        const auto afterRight = cachedWaves();
        check(afterStereo.size() == before.size()+1 && afterLeft.size() == afterStereo.size()+1 &&
              afterRight.size() == afterLeft.size()+1, "prepared Stereo, Left and Right use distinct cache recipes for the same saved WAV");
        check(!bitEqual(left,right) && std::ranges::any_of(stereo, [](const auto& pair) {
                  return std::abs(pair.left-pair.right) > 0.1f;
              }), "ordinary prepared Stereo and each selected side are audible and distinct");
        check(bitEqual(left,project.hear(1)) && bitEqual(stereo,project.hear(0)) && cachedWaves() == afterRight,
              "returning to a saved channel mode reuses its original prepared cache entry");
        const auto hash = media::blake3Bytes(std::as_bytes(std::span(stereo)));
        std::vector<std::filesystem::path> stereoKey;
        std::ranges::set_difference(afterStereo,before,std::back_inserter(stereoKey));
        std::printf("prepared %s Stereo PCM %s, cache %s\n", audio::warpModeName(mode),hash.hex.c_str(),
                    stereoKey.size()==1 ? stereoKey.front().string().c_str() : "missing");
        std::vector<std::filesystem::path> leftKey, rightKey;
        std::ranges::set_difference(afterLeft,afterStereo,std::back_inserter(leftKey));
        std::ranges::set_difference(afterRight,afterLeft,std::back_inserter(rightKey));
        std::printf("prepared cache Left %s, Right %s\n",
                    leftKey.size()==1 ? leftKey.front().string().c_str() : "shared",
                    rightKey.size()==1 ? rightKey.front().string().c_str() : "shared");
        check(bitEqual(reflected(stereo),project.hear(0,true)) &&
              bitEqual(reflected(left),project.hear(1,true)) && bitEqual(reflected(right),project.hear(2,true)) &&
              cachedWaves() == afterRight,
              "prepared reverse reflects each matching forward recipe without creating a new cache entry");
    }
    for (const auto mode : {audio::WarpMode::Complex, audio::WarpMode::ComplexPro, audio::WarpMode::Tones}) {
        for (const int direction : {1,2}) {
            const SavedProject quiet(mode,direction,false), mixed(mode,direction,true);
            const auto selected = mixed.hear(direction);
            const auto reference = quiet.hear(direction);
            check(bitEqual(selected,reference), "changing the discarded WAV lane leaves selected prepared R3 PCM bit exact");
            const auto reversed = mixed.hear(direction,true);
            check(bitEqual(reversed,quiet.hear(direction,true)) && bitEqual(reversed,reflected(selected)),
                  "changing the discarded WAV lane leaves reversed prepared R3 PCM bit exact");
            check(copiedLane(selected,selected,false) && std::ranges::any_of(selected, [](const auto& pair) {
                      return std::abs(pair.left) > 0.1f;
                  }), "prepared R3 duplicates the audible selected lane");
            float peak = 0;
            for (std::size_t frame = 0; frame < selected.size(); ++frame)
                peak = std::max(peak,std::abs(selected[frame].left-reference[frame].left));
            std::printf("prepared %s channel %d, %zu frames, discarded-input peak %.9f FS\n",
                audio::warpModeName(mode),direction,selected.size(),static_cast<double>(peak));
        }
    }
}

void reversedUnityPreparedParity(std::uint32_t rate,audio::WarpMode mode,
                                 UnityMarkerShape shape=UnityMarkerShape::Endpoints) {
    SavedWindow source(rate,mode,shape);
    if (shape==UnityMarkerShape::IdentityInterior) source.verifyInteriorMarkers(false);
    const auto windowFrames = source.windowFrames;
    Session native, reference;
    source.load(native,false);
    source.load(reference,true);
    requireUnity(native.graph().currentGraph()->latencySamples()==0 &&
                 reference.graph().currentGraph()->latencySamples()==0,"worker and prepared have zero graph delay");
    requireUnity(reference.clips()->problems().size()==1 && native.clips()->problems().empty(),
                 "only the synchronous reference uses whole-clip preparation");
    const auto count=placementFrame+windowFrames+513;
    const auto heard=compensatedPlayback(native,count,377);
    const auto golden=compensatedPlayback(reference,count,231);
    requireUnity(bitEqual(heard,golden),"all samples including true window edges match the historical reverse");
    // WindowShort and multi-window R3 put the edge transients at different
    // offsets. Keep the edge fixtures audible without pinning either phase.
    float headPeak = 0, tailPeak = 0;
    for (std::size_t edge = 0; edge < 2048; ++edge) {
        headPeak = std::max(headPeak,std::abs(heard[placementFrame+edge].right));
        tailPeak = std::max(tailPeak,std::abs(heard[placementFrame+windowFrames-1-edge].left));
    }
    requireUnity(headPeak > .015f && tailPeak > .015f,
                 "the exact match includes audible edge transients beside silent source channels");
    requireUnity(heard[placementFrame-1]==StereoFrame{} && heard[placementFrame+windowFrames]==StereoFrame{},
                 "the page producer emits nothing outside the saved window");

    {
        Session cold;
        const auto seek = placementFrame+3*source.pageFrames-79;
        source.load(cold,false,seek);
        const auto result=compensatedPlayback(cold,4511,311);
        requireUnity(bitEqual(result,std::span(golden).subspan(seek,result.size())),
                     "a fresh Session seeks across a reverse page boundary bit-exactly");
        requireUnity(cold.clips()->underrunSamples()==0 && cold.clips()->readErrors()==0,
                     "cold seek retrieves every exact page without errors");
    }
    requireUnity(native.clips()->underrunSamples()==0 && native.clips()->readErrors()==0,
                 "saved unity playback has no source errors or underruns");

    std::printf("reversed unity %s at %u Hz: %u saved frames with prefix %u, bit-exact prepared PCM and cold pages, "
                "graph latency 0\n",audio::warpModeName(mode),rate,windowFrames,windowStart);
    if (mode == audio::WarpMode::ComplexPro) {
        // This shift is intentionally smaller than the converted ratio's
        // precision, but the authored clip still changed its formant setting.
        source.store->db().exec("UPDATE audio_clips SET formant_shift=1e-17 WHERE clip_id=7");
        Session shifted;
        source.load(shifted,false);
        requireUnity(shifted.clips()->problems().size()==1 &&
                     shifted.graph().currentGraph()->latencySamples()==0,
                     "a nondefault stored formant setting takes the prepared fallback");
    }
    if (mode != audio::WarpMode::Complex) return;

    constexpr auto tempoStart=placementFrame+19003;
    native.transport().locate(tempoStart);
    OpRequest tempo;
    tempo.opType="project.insertTempoEvent";
    tempo.payload={{"pos",source.tick(tempoStart)},{"bpm",140},{"curve",0}};
    requireUnity(OpJournal(*source.store).commit(tempo).ok && native.refresh(*source.store),
                 "publish changed clock while the reversed clip is playing");
    requireUnity(native.transport().position()==tempoStart && native.transport().playing() &&
                 native.clips()->problems().size()==1 && native.graph().currentGraph()->latencySamples()==0,
                 "changed clock leaves the playhead and the legacy prepared path");
    Session fallback;
    source.load(fallback,true,tempoStart);
    const auto changed=compensatedPlayback(native,12000,467);
    const auto expected=compensatedPlayback(fallback,12000,239);
    requireUnity(bitEqual(changed,expected),"edited clock remains bit-exact to the legacy prepared generation");
    requireUnity(native.clips()->underrunSamples()==0 && native.clips()->readErrors()==0,
                 "prepared fallback renders the changed clock without source problems");
    std::printf("reversed Complex clock edit: bit-exact legacy prepared PCM\n");
}

void reversedUnitySelectedChannels(std::uint32_t rate,audio::WarpMode mode) {
    for (const int channelMode : {1,2}) {
        SavedWindow original(rate,mode,UnityMarkerShape::IdentityInterior,channelMode,false);
        SavedWindow changed(rate,mode,UnityMarkerShape::IdentityInterior,channelMode,true);
        const auto heard = [](SavedWindow& source,bool prepared) {
            Session session;
            source.load(session,prepared);
            requireUnity(session.clips()->problems().size()==static_cast<std::size_t>(prepared) &&
                         session.graph().currentGraph()->latencySamples()==0,
                         "the saved unity selector opens the requested page or prepared route at zero delay");
            std::vector<StereoFrame> result;
            for (const auto first : {placementFrame-1,placementFrame+source.pageFrames-73,
                                     placementFrame+source.windowFrames-129}) {
                session.transport().locate(first);
                const auto samples = compensatedPlayback(session,257,113);
                result.insert(result.end(),samples.begin(),samples.end());
            }
            requireUnity(session.clips()->underrunSamples()==0 && session.clips()->readErrors()==0,
                         "selected unity pages seek without missing source audio");
            return result;
        };
        const auto bounded = heard(original,false);
        const auto prepared = heard(original,true);
        const auto changedBounded = heard(changed,false);
        requireUnity(bitEqual(bounded,prepared) && bitEqual(bounded,changedBounded) &&
                     bitEqual(changedBounded,heard(changed,true)),
                     "selected reverse unity preserves signed PCM against both full prepared recipes");
        requireUnity(prepared_channel::copiedLane(bounded,bounded,false) &&
                     std::ranges::any_of(bounded,[](const auto& pair) { return std::abs(pair.left)>.025f; }),
                     "both output lanes reproduce the audible selected source through the unity page seam and edges");
        std::printf("saved reverse unity %s %u Hz channel %d: %zu exact inspected frames\n",
            audio::warpModeName(mode),rate,channelMode,bounded.size());
    }
}

void reversedUnityOneFrameKeepsPrepared() {
    SavedWindow source(48000,audio::WarpMode::Complex,UnityMarkerShape::ShiftedInterior);
    source.verifyInteriorMarkers(true);
    Session session, reference;
    source.load(session,false);
    source.load(reference,true);
    requireUnity(session.clips()->problems().size()==1 && session.graph().currentGraph()->latencySamples()==0,
                 "a one-frame interior Warp change keeps the historical prepared path");
    const auto frames=placementFrame+source.windowFrames+513;
    const auto heard=compensatedPlayback(session,frames,377);
    const auto golden=compensatedPlayback(reference,frames,231);
    requireUnity(bitEqual(heard,golden) && session.clips()->underrunSamples()==0 && session.clips()->readErrors()==0,
                 "the one-frame fallback retains exact historical playback without source errors");
    std::printf("reversed Complex with one nonunity interior frame: exact prepared fallback\n");
}

struct TonesPageHold {
    explicit TonesPageHold(std::int64_t page):blocked(page){}
    std::atomic<std::int64_t> blocked, waiting{-1};
    std::atomic<bool> attached{false};
    std::atomic<std::uint64_t> claims{0};
    ClipPlayback::RequestSnapshotProbeForTest probe{this,
        [](void* context,std::int64_t) noexcept { static_cast<TonesPageHold*>(context)->attached.store(true); },nullptr,
        [](void* context,std::int64_t,std::int64_t page) noexcept {
            auto& test = *static_cast<TonesPageHold*>(context);
            if (page != test.blocked.load()) return;
            test.waiting.store(page);
            test.blocked.wait(page);
        },
        [](void* context,std::int64_t,std::int64_t page,bool claimed) noexcept {
            if (claimed && page >= 0 && page < 64)
                static_cast<TonesPageHold*>(context)->claims.fetch_or(std::uint64_t{1}<<page);
        }};
    void blockAt(std::int64_t page) noexcept { blocked.store(page); blocked.notify_all(); }
    void unblock() noexcept { blockAt(-1); }
};

struct ReleaseTonesPageWorker {
    TonesPageHold& hold;
    ~ReleaseTonesPageWorker(){ hold.unblock(); }
};

template<class Predicate>
void waitForTonesPages(const Predicate& ready) {
    const auto end = std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while (!ready()) {
        if (std::chrono::steady_clock::now()>=end) throw std::runtime_error("reverse Tones worker rendezvous");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

bool reverseTonesSourcesReady(Session& session,std::int64_t at,std::int32_t frames) {
    auto block = session.beginRender();
    return block.sourcesReadyAt(at,frames,false);
}

void renderTonesCallback(Session& session,ui::TransportMailbox& mailbox,std::span<StereoFrame> output) {
    std::array<float,maxFrames> left{},right{};
    float* channels[]{left.data(),right.data()};
    const auto frames = static_cast<std::int32_t>(output.size());
    {
        auto block = session.beginRender();
        mailbox.drain(session.transport(),[](std::int64_t) noexcept {},[&](std::int64_t from) noexcept {
            return block.sourcesReadyAt(from,frames,true);
        });
        (void)block.process(AudioIo{channels,nullptr,2,0,frames,0});
    }
    for (std::size_t i=0;i<output.size();++i) output[i]={left[i],right[i]};
}

constexpr std::int32_t delayedFrames = 257;

struct DelayedTonesDriver final : BlockProcessor {
    Session& session;
    ui::TransportMailbox mailbox;
    std::int32_t latency=0;
    bool rendered=false, direct=false;
    explicit DelayedTonesDriver(Session& owner):session(owner){}
    void prepare(double rate,std::int32_t frames) override { session.prepare(rate,frames); }
    void release() override { session.release(); }
    void process(const AudioIo& io) noexcept override {
        if (direct) {
            session.process(io);
            latency=session.graph().renderedLatency();
            rendered=true;
            return;
        }
        auto block=session.beginRender();
        latency=block.latencySamples();
        mailbox.drain(session.transport(),[](std::int64_t) noexcept {},[&](std::int64_t from) noexcept {
            return block.sourcesReadyAt(from,io.frames,true);
        });
        rendered=block.process(io);
    }
    static bool ready(const BlockProcessor& processor,double rate,std::int32_t frames) noexcept {
        return static_cast<const DelayedTonesDriver&>(processor).session.deviceFormatReady(rate,frames);
    }
};

struct DelayedTonesDevice {
    Session session;
    DelayedTonesDriver driver{session};
    device::DeviceCore core;
    const std::int32_t grant;
    std::vector<float> left,right;
    explicit DelayedTonesDevice(Store& source,std::int32_t frames=delayedFrames)
        : grant(frames),left(static_cast<std::size_t>(frames)),right(left.size()) {
        session.graph().setFadeFrames(0);
        requireUnity(session.load(source,{},SessionSpec{2,96000,grant}),"open positive-delay saved session");
        requireUnity(core.open(driver,96000,std::max(512,grant),grant,DelayedTonesDriver::ready).opened,"open exact DeviceCore grant");
    }
    ~DelayedTonesDevice() { core.close(); }
    void render(std::span<StereoFrame> output) {
        requireUnity(output.size()<=left.size(),"test callback fits the actual DeviceCore grant");
        float* channels[]{left.data(),right.data()};
        driver.rendered=false;
        {
            const audio::CallbackScope callback;
            core.process(channels,2,nullptr,0,static_cast<std::int32_t>(output.size()));
        }
        requireUnity(driver.rendered,"real DeviceCore processed the callback");
        for (std::size_t i=0;i<output.size();++i) output[i]={left[i],right[i]};
    }
    void renderRange(std::span<StereoFrame> output) {
        for (std::size_t n=0;n<output.size();) {
            const auto frames=std::min(left.size(),output.size()-n);
            render(output.subspan(n,frames));
            n+=frames;
        }
    }
};

struct TonesRunwayShape {
    std::int64_t clip;
    std::uint32_t origin,head,visibleAfter;
};

void reverseTonesColdRunway(std::int32_t grant) {
    using Command=ui::TransportMailbox::Command;
    SavedWindow source(96000,audio::WarpMode::Tones);
    constexpr auto offset=57399u, suffix=64u, quiet=17u;
    const auto width=static_cast<std::uint32_t>(grant);
    // At wide grants both the earlier control and exact initial tail
    // fit entirely in page 7, even at the 4096-frame upper bound.
    const auto loopEnd=grant==delayedFrames ? 118784u : 122880u;
    const std::array shapes{
        TonesRunwayShape{7,placementFrame,47785,grant==delayedFrames ? 12325u : 8192u},
        TonesRunwayShape{8,200000,65573,suffix},
    };
    constexpr std::uint64_t tailBit=1u<<7;
    const auto silent=[](const StereoFrame& x){return x==StereoFrame{};};
    {
        auto& db=source.store->db();
        SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,gain_db) "
                                  "SELECT 8,track_id,kind,?,length_ticks,gain_db FROM clips WHERE id=7");
        clip.bind(1,source.tick(shapes.back().origin));
        clip.exec();
        db.exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,warp_markers,reverse)"
                " SELECT 8,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,warp_markers,reverse FROM audio_clips WHERE clip_id=7");
    }
    const std::array<std::int64_t,1> tracks{1};
    const auto scope=edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,source.tick(700000)});
    edit_plan::Options options;
    options.policy.automationFollowsClips=false;
    for (const auto& shape:shapes) {
        const auto trim=edit_plan::prepareTrim(*source.store,scope,{shape.clip,{0,source.tick(shape.origin+offset)}},options);
        requireUnity(trim.ok && clip_edit::commitPrepared(*source.store,trim).ok,"per-clip authored Trim creates its nonzero source offset");
        const auto resize=edit_plan::prepareResizeEnd(*source.store,scope,
            {shape.clip,{0,source.tick(shape.origin+loopEnd+shape.visibleAfter)}},options);
        requireUnity(resize.ok && clip_edit::commitPrepared(*source.store,resize).ok,"per-clip visible End lands after its real wrap");
        OpRequest loop;
        loop.opType="clip.setLoop";
        loop.payload={{"id",shape.clip},{"on",true},{"start",source.tick(shape.head)},
                      {"length",source.tick(loopEnd)-source.tick(shape.head)}};
        requireUnity(OpJournal(*source.store).commit(loop).ok,"save the actual per-clip authored source loop");
    }
    const auto dryProject=source.directory.path()/"runway-no-carrier.adi";
    requireUnity(source.store->saveAs(dryProject).ok,"save both independent prepared controls");
    StoreError problem{};
    source.store.reset();
    source.store=Store::open(dryProject,problem);
    requireUnity(static_cast<bool>(source.store),"reopen saved stereo controls");
    std::array<std::vector<StereoFrame>,shapes.size()> golden;
    for (std::size_t i=0;i<shapes.size();++i) {
        Session dry;
        source.load(dry,true,shapes[i].origin+loopEnd-width);
        requireUnity(dry.graph().currentGraph()->latencySamples()==0,"prepared control has zero track latency");
        const auto extra=i==0 ? 0 : quiet;
        golden[i]=compensatedPlayback(dry,width+suffix+extra,std::min(grant,maxFrames));
        requireUnity(!silent(golden[i][width-1]) && !silent(golden[i][width]) &&
                     !silent(golden[i][width+suffix-1]),"independent signed prepared stereo runs through the exact wrap");
        if (i==1) requireUnity(std::ranges::all_of(std::span(golden[i]).last(quiet),silent),
                               "second saved visible End emits no physical successor");
    }
    {
        SQLite::Statement clip(source.store->db(),"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(9,1,'audio',?,?)");
        clip.bind(1,source.tick(600000));
        clip.bind(2,source.tick(source.windowFrames));
        clip.exec();
        source.store->db().exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,warp_markers,reverse)"
                                " SELECT 9,media_id,src_start_frames,src_len_frames,1,'complex',warp_markers,0 FROM audio_clips WHERE clip_id=7");
    }
    const auto saved=source.directory.path()/"runway.adi";
    requireUnity(source.store->saveAs(saved).ok,"save real delayed stereo and both reverse clips");
    source.store.reset();
    source.store=Store::open(saved,problem);
    requireUnity(static_cast<bool>(source.store),"reopen delayed stereo project");
    TonesPageHold first{2},second{4};
    DelayedTonesDevice device(*source.store,grant);
    ReleaseTonesPageWorker releaseFirst{first},releaseSecond{second};
    auto& session=device.session;
    auto& t=session.transport();
    auto& mailbox=device.driver.mailbox;
    auto* clips=session.clips();
    for (std::size_t i=0;i<shapes.size();++i) {
        const auto& shape=shapes[i];
        auto& hold=i==0 ? first : second;
        const auto headPage=static_cast<std::int64_t>(shape.head/source.pageFrames);
        const auto headBit=std::uint64_t{1}<<headPage;
        const auto resume=shape.origin+loopEnd-width;
        clips->setRequestSnapshotProbeForTest(&hold.probe);
        std::vector<StereoFrame> block(width);
        if (i==0) {
            requireUnity(mailbox.post(Command::Locate,resume-width) && mailbox.post(Command::Play),
                         "start earlier with the same cold page farther in ordinary read-ahead");
            device.render(block);
            waitForTonesPages([&]{return hold.waiting.load()==headPage;});
            requireUnity(t.playing() && t.streamedFrames()==grant && t.position()==resume &&
                         std::ranges::all_of(block,silent),"the later held page stays optional and playback begins silently");
            requireUnity(mailbox.post(Command::Stop),"stop the later-wrap control during silent lead-in");
            device.render(block);
            requireUnity(!t.playing() && std::ranges::all_of(block,silent) && !clips->underrunSamples(),
                         "stopping before the first audible sample produces no early audio or miss");
        }
        // The same real Device and reader generation handle the cold re-seek.
        requireUnity(mailbox.post(Command::Locate,resume) && mailbox.post(Command::Play),"post cold local Play with its actual locate");
        device.render(block);
        const auto latency=device.driver.latency;
        waitForTonesPages([&]{return hold.waiting.load()==headPage;});
        requireUnity(latency==4096 && hold.claims.load()==tailBit && clips->problems().empty() &&
                     mailbox.desiredPlaying() && !t.playing() && t.position()==resume && t.streamedFrames()==0 &&
                     std::ranges::all_of(block,silent) && !clips->underrunSamples(),
                     "a truly cold head holds the cursor while the worker has completed the first-audible page");
        constexpr std::size_t shortFrames=103;
        auto shortBlock=std::span(block).first(shortFrames);
        device.render(shortBlock);
        requireUnity(mailbox.desiredPlaying() && !t.playing() && t.position()==resume && t.streamedFrames()==0 &&
                     std::ranges::all_of(shortBlock,silent),
                     "a shorter physical retry still waits at the same deferred local Play coordinate");
        {
            auto ready=session.beginRender();
            auto target=t;
            target.play();
            requireUnity(ready.sourcesReady(target,grant,true),
                         "the ordinary range readiness used by Link still treats this physical slice as silence-ready");
        }
        if (i==1) {
            requireUnity(mailbox.post(Command::Stop),"cancel the truly pending cold re-seek");
            device.render(block);
            requireUnity(!mailbox.desiredPlaying() && !t.playing() && t.position()==resume && std::ranges::all_of(block,silent),
                         "Stop clears pending Play at the held locate");
            requireUnity(mailbox.post(Command::Play),"explicitly request the canceled cold re-seek again");
            device.render(shortBlock);
            requireUnity(mailbox.desiredPlaying() && !t.playing() && t.position()==resume,"fresh intent still waits at the cold head");
        }
        hold.blockAt(i==0 ? 3 : -1);
        if (i==0) waitForTonesPages([&]{return hold.waiting.load()==3;});
        else {
            auto requested=t;
            requested.play();
            requireUnity(clips->primeAt(requested,std::chrono::seconds(5),false),"finish the re-seek's actual head page");
        }
        requireUnity(hold.claims.load()==(tailBit|headBit),"both real pages are ready while optional page 3 remains genuinely cold");
        std::vector<StereoFrame> lead(static_cast<std::size_t>(latency));
        device.render(std::span(lead).first(shortFrames));
        requireUnity(t.playing() && t.streamedFrames()==static_cast<std::int64_t>(shortFrames),
                     "the pending Play begins in a short physical callback when its head arrives");
        device.renderRange(std::span(lead).subspan(shortFrames));
        requireUnity(std::ranges::all_of(lead,silent) && t.streamedFrames()==latency &&
                     t.delayedSample(0,latency)==resume && !clips->underrunSamples(),
                     "the full 4,096-frame silent track lead-in remains after successful Play");
        const auto pcm=std::span(golden[i]);
        device.render(shortBlock);
        requireUnity(mailbox.post(Command::Play),"exercise duplicate Play while the actual graph is rolling");
        device.render(std::span(block).subspan(shortFrames));
        requireUnity(t.playing() && bitEqual(block,pcm.first(width)),
                     "the already rolling graph and split callbacks match the prepared signed tail");
        std::vector<StereoFrame> after(pcm.size()-width);
        device.render(std::span(after).first(1));
        device.render(std::span(after).subspan(1));
        const auto total=static_cast<std::int64_t>(latency)+static_cast<std::int64_t>(pcm.size());
        requireUnity(t.playing() && t.streamedFrames()==total && t.position()==resume+total &&
                     bitEqual(after,pcm.subspan(width)) && !clips->underrunSamples() && !clips->readErrors(),
                     "Device advances without drift or early audio and matches the real head and exclusive End");
        requireUnity(mailbox.post(Command::Stop),"post actual Stop after wrapped samples");
        device.render(block);
        requireUnity(!t.playing() && std::ranges::all_of(block,silent),"Stop silences even resident deferred samples");
        hold.unblock();
        if (i==0) {
            auto oldTarget=t;
            oldTarget.play();
            requireUnity(clips->primeAt(oldTarget,std::chrono::seconds(5),false),"drain the first reader before attaching the re-seek probe");
        }
    }
}

void reverseTonesColdRunway() {
    for (const auto grant:{delayedFrames,512,1024,2048,4096})
        reverseTonesColdRunway(grant);
}

constexpr std::int32_t songLocalFrames=512;

void reverseTonesColdSongLoop(const std::filesystem::path& saved,std::uint32_t begin,std::uint32_t end,
                              std::int64_t headPage,std::span<const StereoFrame> pcm) {
    using Command=ui::TransportMailbox::Command;
    constexpr std::uint64_t tailBit=1u<<7;
    constexpr auto silent=[](const StereoFrame& frame){return frame==StereoFrame{};};
    const auto resume=end-songLocalFrames;
    const auto headBit=std::uint64_t{1}<<headPage;
    TonesPageHold hold{headPage};
    std::string error;
    auto document=ui::ProjectDocument::open(saved,false,{},error);
    if (!document) throw std::runtime_error(error);
    auto& session=document->session();
    auto& transport=session.transport();
    auto& mailbox=document->mailbox();
    session.graph().setFadeFrames(0);
    device::DeviceCore device;
    struct CloseDevice { device::DeviceCore& core; ~CloseDevice(){core.close();} } close{device};
    ReleaseTonesPageWorker release{hold};
    requireUnity(device.open(*document,96000,songLocalFrames,songLocalFrames).opened &&
                 session.deviceFormatReady(96000,songLocalFrames),"open the actual document's default Device grant");
    auto* clips=session.clips();
    const auto delay=session.graph().currentGraph()->latencySamples();
    requireUnity(delay==4096 && clips->problems().empty(),"real native Tones track has its measured same-track delay");
    clips->setRequestSnapshotProbeForTest(&hold.probe);
    const auto publications=session.graph().stats().published;
    const auto postFrom=[&](std::uint32_t at) {
        OpRequest play;
        play.opType="transport.play";
        play.payload=Payload::object();
        requireUnity(document->ops().submit(std::move(play)).ok && document->synchronise() &&
                     session.clips()==clips && session.graph().stats().published==publications &&
                     mailbox.post(Command::Locate,at) && mailbox.post(Command::Play),
                     "the ordinary local Play op and locate keep the same reader and graph");
    };
    const auto stop=[&] {
        OpRequest operation;
        operation.opType="transport.stop";
        operation.payload=Payload::object();
        requireUnity(document->ops().submit(std::move(operation)).ok && document->synchronise() &&
                     mailbox.post(Command::Stop),"submit and post the actual local Stop");
    };
    const auto render=[&](std::span<StereoFrame> output) {
        std::array<float,songLocalFrames> left{},right{};
        float* channels[]{left.data(),right.data()};
        {
            const audio::CallbackScope callback;
            device.process(channels,2,nullptr,0,static_cast<std::int32_t>(output.size()));
        }
        for (std::size_t i=0;i<output.size();++i) output[i]={left[i],right[i]};
    };
    std::array<StereoFrame,songLocalFrames> block{};
    postFrom(resume-songLocalFrames);
    render(block);
    waitForTonesPages([&]{return hold.waiting.load()==headPage;});
    requireUnity(transport.playing() && transport.streamedFrames()==songLocalFrames &&
                 transport.position()==resume && std::ranges::all_of(block,silent) && hold.claims.load()==tailBit,
                 "the same genuinely cold head stays optional for a later wrap during normal read-ahead");
    stop();
    render(block);
    requireUnity(!transport.playing() && std::ranges::all_of(block,silent),"actual Stop cancels the still silent lead-in");

    postFrom(resume);
    render(block);
    requireUnity(mailbox.desiredPlaying() && !transport.playing() && transport.position()==resume &&
                 transport.looping() && transport.loopBegin()==begin && transport.loopEnd()==end &&
                 transport.streamedFrames()==0 && std::ranges::all_of(block,silent),
                 "cold local Play holds the exact tail coordinate while the actual song head is unavailable");
    stop();
    render(block);
    requireUnity(!mailbox.desiredPlaying() && !transport.playing() && transport.position()==resume &&
                 std::ranges::all_of(block,silent),"Stop cancels the genuinely pending local start without relocating it");
    requireUnity(mailbox.post(Command::Locate,0),"post a real separate stopped seek");
    render(block);
    requireUnity(transport.position()==0 && !transport.playing(),"the re-seek starts away from the original pending coordinate");

    postFrom(resume);
    const auto shorter=std::span(block).first(103);
    render(shorter);
    requireUnity(mailbox.desiredPlaying() && !transport.playing() && transport.position()==resume &&
                 transport.streamedFrames()==0 && std::ranges::all_of(shorter,silent) && hold.claims.load()==tailBit,
                 "the real cold head holds a shorter retry at the exact song-loop boundary");
    {
        auto current=session.beginRender();
        auto launched=transport;
        launched.play();
        requireUnity(current.sourcesReady(launched,songLocalFrames,true),
                     "the separate current-block readiness used by Link stays silence-ready");
    }
    hold.blockAt(headPage+1);
    waitForTonesPages([&]{return hold.waiting.load()==headPage+1;});
    requireUnity(hold.claims.load()==(tailBit|headBit),"actual worker publishes the real song head while its optional next page stays cold");

    const auto lead=static_cast<std::size_t>(delay);
    std::vector<StereoFrame> captured(lead+pcm.size());
    auto audible=std::span(captured).subspan(lead);
    render(std::span(captured).first(shorter.size()));
    requireUnity(transport.playing() && transport.streamedFrames()==static_cast<std::int64_t>(shorter.size()),
                 "available head admits the stopped local transport in a shorter physical callback");
    for (std::size_t n=shorter.size();n<lead;) {
        const auto count=std::min(block.size(),lead-n);
        render(std::span(captured).subspan(n,count));
        n+=count;
    }
    requireUnity(std::ranges::all_of(std::span(captured).first(lead),silent) &&
                 transport.streamedFrames()==delay && transport.delayedSample(0,delay)==resume &&
                 transport.delayedSample(songLocalFrames-1,delay)==end-1 &&
                 transport.delayedSample(songLocalFrames,delay)==begin,
                 "normal silent track delay preserves the real exclusive End and wrapped Begin history");
    render(audible.first(songLocalFrames));
    render(audible.subspan(songLocalFrames));
    requireUnity(bitEqual(audible,pcm) && hold.claims.load()==(tailBit|headBit) &&
                 transport.position()==static_cast<std::int64_t>(begin)+delay+
                     static_cast<std::int64_t>(pcm.size())-songLocalFrames &&
                 !clips->underrunSamples() && !clips->readErrors(),
                 "signed stereo matches the independent prepared head with no optional reads or missed frames");
    stop();
    render(block);
    requireUnity(!transport.playing() && !mailbox.playing() && std::ranges::all_of(block,silent),
                 "ordinary local Stop silences the next physical callback");
}

enum class DelayedTonesWrap { Authored, VisibleEnd, Transport, CombinedTie };

void reverseTonesDelayedWrap(DelayedTonesWrap shape,bool coldLocal=false) {
    using Command=ui::TransportMailbox::Command;
    SavedWindow source(96000,audio::WarpMode::Tones);
    constexpr std::uint32_t authoredHead=47785, authoredEnd=118784, offset=57399, afterWrap=64, quiet=17;
    const bool songLoop=shape==DelayedTonesWrap::Transport || shape==DelayedTonesWrap::CombinedTie;
    const bool clipLoop=shape!=DelayedTonesWrap::Transport;
    const bool visibleEnd=shape==DelayedTonesWrap::VisibleEnd;
    const auto wrap=placementFrame+(clipLoop ? authoredEnd : 131072u);
    const auto resume=wrap-delayedFrames;
    const auto songHead=shape==DelayedTonesWrap::CombinedTie ? 65573u : authoredHead;
    const auto nextTime=songLoop ? placementFrame+songHead : wrap;
    const auto cut=wrap+(visibleEnd ? 0u : afterWrap);
    const auto headPage=shape==DelayedTonesWrap::CombinedTie ? 4 : 2;
    const auto headBit=std::uint64_t{1}<<headPage;
    constexpr std::uint64_t tailBit=1u<<7;
    constexpr auto silent=[](const StereoFrame& x){return x==StereoFrame{};};
    std::vector<StereoFrame> hypothetical;
    if (coldLocal && shape==DelayedTonesWrap::CombinedTie) {
        Session authoredOnly;
        source.load(authoredOnly,true,placementFrame+authoredHead);
        hypothetical=compensatedPlayback(authoredOnly,1,1);
        requireUnity(!silent(hypothetical.front()),"the alternate authored head is audibly distinct");
    }
    const std::array<std::int64_t,1> tracks{1};
    const auto scope=edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,source.tick(500000)});
    edit_plan::Options options;
    options.policy.automationFollowsClips=false;
    const auto start=placementFrame+(clipLoop ? offset : songHead-257);
    const auto trim=edit_plan::prepareTrim(*source.store,scope,{7,{0,source.tick(start)}},options);
    requireUnity(trim.ok && clip_edit::commitPrepared(*source.store,trim).ok,"commit real content offset");
    if (clipLoop) {
        if (!songLoop) {
            const auto resize=edit_plan::prepareResizeEnd(*source.store,scope,{7,{0,source.tick(cut)}},options);
            requireUnity(resize.ok && clip_edit::commitPrepared(*source.store,resize).ok,"commit exact visible End");
        }
        OpRequest loop;
        loop.opType="clip.setLoop";
        loop.payload={{"id",7},{"on",true},{"start",source.tick(authoredHead)},
                      {"length",source.tick(authoredEnd)-source.tick(authoredHead)}};
        requireUnity(OpJournal(*source.store).commit(loop).ok,"commit the real authored clip loop");
    }
    if (songLoop) {
        OpRequest loop;
        loop.opType="transport.setLoop";
        loop.payload={{"on",true},{"start",source.tick(placementFrame+songHead)},{"end",source.tick(wrap)}};
        requireUnity(OpJournal(*source.store).commit(loop).ok,"commit the real saved transport loop");
    }
    StoreError problem{};
    const auto dryProject=source.directory.path()/"no-carrier.adi";
    requireUnity(source.store->saveAs(dryProject).ok,"save independent reverse Tones control");
    source.store.reset();
    source.store=Store::open(dryProject,problem);
    requireUnity(static_cast<bool>(source.store),"reopen independent reverse Tones control");
    std::vector<StereoFrame> expected;
    {
        Session dry;
        const auto grant=coldLocal ? songLocalFrames : delayedFrames;
        source.load(dry,true,wrap-static_cast<std::uint32_t>(grant));
        requireUnity(dry.graph().currentGraph()->latencySamples()==0,"independently prepared control has no track delay");
        expected=compensatedPlayback(dry,static_cast<std::size_t>(grant)+afterWrap+quiet,grant);
    }
    const auto pcm=std::span(expected);
    if (coldLocal) {
        requireUnity(!silent(pcm[songLocalFrames-1]) && !silent(pcm[songLocalFrames]),"the actual song tail and head are audible");
        if (!hypothetical.empty())
            requireUnity(!bitEqual(pcm.subspan(songLocalFrames,1),hypothetical),"the tie chooses the real song head over the authored head");
    } else {
        requireUnity(!silent(pcm[delayedFrames-1]),"prepared final tail is audible");
        if (visibleEnd) {
            requireUnity(std::ranges::all_of(pcm.subspan(delayedFrames),silent),"visible End excludes the authored wrap");
        } else {
            requireUnity(!silent(pcm[delayedFrames]) && !silent(pcm[delayedFrames+afterWrap-1]) &&
                         (songLoop || std::ranges::all_of(pcm.last(quiet),silent)),
                         "prepared control supplies signed wrapped stereo through the exact audible extent");
        }
    }
    {
        SQLite::Statement clip(source.store->db(),"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks)"
                                                " VALUES(8,1,'audio',?,?)");
        clip.bind(1,source.tick(400000));
        clip.bind(2,source.tick(source.windowFrames));
        clip.exec();
        source.store->db().exec("INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,warp_markers,reverse)"
                                " SELECT 8,media_id,src_start_frames,src_len_frames,1,'complex',warp_markers,0 FROM audio_clips WHERE clip_id=7");
    }
    const auto saved=source.directory.path()/"delayed.adi";
    requireUnity(source.store->saveAs(saved).ok,"save the later native Complex clip and reverse Tones");
    source.store.reset();
    source.store=Store::open(saved,problem);
    requireUnity(static_cast<bool>(source.store),"reopen the delayed stereo source");

    if (coldLocal) {
        source.store.reset();
        reverseTonesColdSongLoop(saved,nextTime,wrap,headPage,pcm);
        return;
    }

    TonesPageHold hold{visibleEnd ? -1 : headPage};
    DelayedTonesDevice playback(*source.store);
    Session candidate;
    ReleaseTonesPageWorker release{hold};
    auto& session=playback.session;
    auto& transport=session.transport();
    auto& mailbox=playback.driver.mailbox;
    std::array<StereoFrame,1> idle{};
    requireUnity(mailbox.post(Command::Locate,resume),"locate the stopped Device to the exact resume coordinate");
    playback.render(idle);
    const auto delay=playback.driver.latency;
    requireUnity(delay==4096 && silent(idle[0]) && transport.position()==resume && transport.looping()==songLoop &&
                 session.clips()->problems().empty(),"the granted graph adopts native same-track delay and the saved clock");
    auto* oldClips=session.clips();
    // This fixture keeps the outgoing clock warm while the later candidate is
    // cold. The local Play gate checks its first audible lap during lead-in.
    auto outgoing = transport;
    outgoing.play();
    outgoing.advance(delay);
    requireUnity(oldClips->primeAt(outgoing,std::chrono::seconds(5),false),
                 "warm the outgoing reader at its first audible callback");
    requireUnity(mailbox.post(Command::Play),"post real Device mailbox Play");
    std::vector<StereoFrame> lead(static_cast<std::size_t>(delay));
    playback.render(std::span(lead).first(delayedFrames));
    requireUnity(transport.playing() && transport.streamedFrames()==delayedFrames &&
                 transport.delayedSample(0,delay)<0,"fresh Play advances through the intentionally silent PDC lead-in");
    requireUnity(oldClips->primeAt(transport,std::chrono::seconds(5),false),"make original delayed pages resident");
    playback.renderRange(std::span(lead).subspan(delayedFrames));
    const auto direct=static_cast<std::int64_t>(nextTime)+delay-delayedFrames;
    requireUnity(std::ranges::all_of(lead,silent) && transport.position()==direct &&
                 transport.delayedSample(delayedFrames-1,delay)==wrap-1 &&
                 transport.delayedSample(delayedFrames,delay)==nextTime &&
                 playback.core.streamTime()==delay+1 && !oldClips->underrunSamples(),
                 "actual Device elapsed delay resolves the exact tail and real wrapped sample");

    if (visibleEnd) (void)session.graph().collect();
    const auto exactAdoption=[&] {
        requireUnity(transport.position()>cut,"ordinary owner priming sees the actual clock beyond visible End");
        OpRequest tempo;
        tempo.opType="project.insertTempoEvent";
        tempo.payload={{"pos",source.tick(200000)},{"bpm",120.0},{"curve",0}};
        requireUnity(OpJournal(*source.store).commit(tempo).ok && session.refresh(*source.store),
                     "publish a redundant held tempo via a real typed edit");
        requireUnity(session.clips()!=oldClips && transport.position()==direct && transport.playing(),
                     "the different source generation publishes without moving the running Device");
        return session.clips();
    };
    ClipPlayback* incoming=nullptr;
    if (songLoop) {
        requireUnity(candidate.load(*source.store,{},SessionSpec{2,96000,delayedFrames}),"load a cold saved candidate");
        incoming=candidate.clips();
    } else {
        incoming=exactAdoption();
    }
    incoming->setRequestSnapshotProbeForTest(&hold.probe);
    if (visibleEnd) {
        requireUnity(incoming->primeAt(transport,std::chrono::seconds(5),false),"prime the only audible tail at visible End");
        waitForTonesPages([&]{return hold.claims.load()==tailBit;});
    } else {
        requireUnity(!incoming->primeAt(transport,std::chrono::milliseconds(0),false),"the real delayed head is genuinely cold");
        waitForTonesPages([&]{return hold.waiting.load()==headPage;});
        requireUnity(hold.claims.load()==tailBit,"the actual tail is ready before the cold head");
    }
    const auto swaps=session.graph().stats().swaps;
    const auto previousHistory = session.graph().stats().historyCarried;
    if (visibleEnd) {
        const auto* previous = session.graph().renderedTransportState();
        const auto position = transport.position();
        const auto streamed = transport.streamedFrames();
        const auto revision = transport.revision();
        std::array<float,delayedFrames+1> left{},right{};
        std::array<double,delayedFrames+1> left64{},right64{};
        left.fill(1.f);
        right.fill(1.f);
        left64.fill(1.0);
        right64.fill(1.0);
        float* outputs[]{left.data(),right.data()};
        double* output64[]{left64.data(),right64.data()};
        AudioIo invalid{outputs,nullptr,2,0,delayedFrames+1,playback.core.streamTime()};
        invalid.out64 = output64;
        session.process(invalid);
        const auto collected = session.graph().collect();
        const auto zero = [](auto value) noexcept { return value==0; };
        const bool silentAtBothWidths = std::ranges::all_of(left,zero) && std::ranges::all_of(right,zero) &&
            std::ranges::all_of(left64,zero) && std::ranges::all_of(right64,zero);
        std::printf("malformed delayed authored callback: old clock %d, swaps %lld, PDC carries %lld, "
                    "collected %zu, physical position %lld/%lld, streamed %lld/%lld, silent %d\n",
                    session.graph().renderedTransportState()==previous,
                    static_cast<long long>(session.graph().stats().swaps-swaps),
                    static_cast<long long>(session.graph().stats().historyCarried-previousHistory),collected,
                    static_cast<long long>(position),static_cast<long long>(transport.position()),
                    static_cast<long long>(streamed),static_cast<long long>(transport.streamedFrames()),silentAtBothWidths);
        requireUnity(session.graph().renderedTransportState()==previous && session.graph().stats().swaps==swaps &&
                     session.graph().stats().historyCarried==previousHistory && collected==0 &&
                     transport.position()==position && transport.streamedFrames()==streamed &&
                     transport.revision()==revision && silentAtBothWidths,
                     "malformed input preserves the prior delayed graph before readiness, PDC transfer or retirement");
    }
    std::array<StereoFrame,delayedFrames> tail{};
    std::array<StereoFrame,afterWrap+quiet> next{};
    if (songLoop) {
        // Session owner priming always includes the active transport head.
        // Use an independent cold source and the actual Device's live delay
        // history to isolate the same low-level gate used by graph adoption.
        const auto ready=incoming->readiness(ClipPlayback::ReadinessScope::Delayed);
        requireUnity(static_cast<bool>(ready),"saved cold candidate has a real delayed gate");
        const auto admitted=[&] {
            const audio::CallbackScope callback;
            return ready(transport,delayedFrames,true);
        };
        requireUnity(!admitted(),"delayed gate waits for the actual transport head");
        hold.blockAt(headPage+1);
        waitForTonesPages([&]{return hold.waiting.load()==headPage+1;});
        requireUnity(hold.claims.load()==(tailBit|headBit) && admitted(),
                     "only actual tail and head are needed, excluding distant and hypothetical clip-loop pages");
    }
    playback.driver.direct=visibleEnd;
    playback.render(tail);
    playback.driver.direct=false;
    if (visibleEnd) {
        const auto carries=session.graph().stats().historyCarried-previousHistory;
        const auto collected=session.graph().collect();
        std::printf("valid delayed authored retry: PDC carries %lld, collected %zu\n",
                    static_cast<long long>(carries),collected);
        requireUnity(carries==2 && collected==1,
                     "the valid direct DeviceCore callback carries and retires both actual histories once");
    }
    requireUnity(session.graph().stats().swaps==swaps+(visibleEnd ? 1 : 0),
                 "actual graph adopts a terminal tail, otherwise keeps the outgoing source through the held wrap");
    playback.render(std::span(next).first(1));
    if (!songLoop && !visibleEnd) {
        requireUnity(session.graph().stats().swaps==swaps,"held head keeps the genuine old graph at the first wrapped frame");
        hold.unblock();
        requireUnity(incoming->primeAt(transport,std::chrono::seconds(5),false),"finish the real wrapped page");
    }
    playback.render(std::span(next).subspan(1));
    requireUnity(session.graph().stats().swaps==swaps+(songLoop ? 0 : 1) &&
                 bitEqual(tail,pcm.first(delayedFrames)) && bitEqual(next,pcm.subspan(delayedFrames)) &&
                 !incoming->underrunSamples() && !session.clips()->underrunSamples() && !incoming->readErrors() &&
                 transport.streamedFrames()==static_cast<std::int64_t>(delay)+delayedFrames+afterWrap+quiet,
                 "Device advances once, matches signed prepared audio through End and reports no missed frames");
    requireUnity(mailbox.post(Command::Stop),"post true delayed Stop");
    playback.render(idle);
    requireUnity(!transport.playing() && silent(idle[0]),"real Stop silences the next delayed callback");
}

void reversedTonesDelayedWraps() {
    for (const auto shape:{DelayedTonesWrap::Authored,DelayedTonesWrap::VisibleEnd,DelayedTonesWrap::Transport,
                           DelayedTonesWrap::CombinedTie})
        reverseTonesDelayedWrap(shape);
}

void reversedTonesKeepsColdSuccessorReady() {
    SavedWindow source(96000,audio::WarpMode::Tones);
    constexpr std::int32_t callbackFrames = 257, preceding = 3*callbackFrames;
    constexpr std::size_t finalFrames = 37, silenceFrames = 16;
    const auto lastPage = static_cast<std::int64_t>((source.windowFrames-1)/source.pageFrames);
    const auto seam = placementFrame+static_cast<std::uint32_t>(lastPage)*source.pageFrames;
    const auto resume = seam-static_cast<std::uint32_t>(preceding);
    const auto firstBit = std::uint64_t{1}<<(lastPage-1);
    const auto lastBit = std::uint64_t{1}<<lastPage;
    const auto silent = [](const StereoFrame& sample) { return sample==StereoFrame{}; };
    Session reference;
    source.load(reference,true,resume);
    const auto expected = compensatedPlayback(reference,preceding+finalFrames+silenceFrames,callbackFrames);
    const auto pcm = std::span<const StereoFrame>(expected);
    requireUnity(!reference.clips()->underrunSamples() && !reference.clips()->readErrors() &&
                 std::ranges::any_of(pcm.subspan(preceding,finalFrames),[&](const auto& frame){return !silent(frame);}) &&
                 std::ranges::all_of(pcm.last(silenceFrames),silent),
                 "independently prepared stereo reaches the naturally short final slot and its exclusive End");

    TonesPageHold hold{lastPage};
    Session playback;
    ReleaseTonesPageWorker release{hold};
    source.load(playback,false,resume);
    playback.transport().play(false);
    playback.clips()->setRequestSnapshotProbeForTest(&hold.probe);
    waitForTonesPages([&] { return hold.attached.load(); });
    ui::TransportMailbox mailbox;
    requireUnity(mailbox.post(ui::TransportMailbox::Command::Play),"post cold Arrangement Play before the last seam");
    std::array<StereoFrame,callbackFrames> shortBlock{};
    renderTonesCallback(playback,mailbox,shortBlock);
    waitForTonesPages([&] { return hold.waiting.load()==lastPage; });
    requireUnity(hold.claims.load()==firstBit && !reverseTonesSourcesReady(playback,playback.transport().position(),callbackFrames),
                 "short cold Play requires the actual successor while its page claim is held");
    playback.transport().loop(resume-1,static_cast<std::int64_t>(seam)+static_cast<std::int64_t>(finalFrames));
    requireUnity(reverseTonesSourcesReady(playback,playback.transport().position(),callbackFrames),"a transport loop retains its ordinary current-page admission");
    playback.transport().loop(0,0,false);
    renderTonesCallback(playback,mailbox,shortBlock);
    requireUnity(!playback.transport().playing() && playback.transport().position()==resume &&
                 std::ranges::all_of(shortBlock,silent) && !playback.clips()->underrunSamples(),
                 "blocked successor holds Play silently at the exact resume sample");
    hold.unblock();
    waitForTonesPages([&] { return reverseTonesSourcesReady(playback,playback.transport().position(),callbackFrames); });
    std::vector<StereoFrame> heard(expected.size());
    auto actual = std::span(heard);
    while (!actual.empty()) {
        const auto count = std::min(actual.size(),static_cast<std::size_t>(callbackFrames));
        renderTonesCallback(playback,mailbox,actual.first(count));
        actual = actual.subspan(count);
    }
    requireUnity(bitEqual(heard,pcm) && hold.claims.load()==(firstBit|lastBit) &&
                 playback.clips()->problems().empty() && !playback.clips()->readErrors() &&
                 !playback.clips()->underrunSamples(),
                 "ungated rolling callbacks use the two leased pages and match prepared stereo through exclusive End");

    TonesPageHold terminal{-1};
    Session tail;
    source.load(tail,false,seam);
    tail.transport().play(false);
    tail.clips()->setRequestSnapshotProbeForTest(&terminal.probe);
    waitForTonesPages([&] { return terminal.attached.load() && reverseTonesSourcesReady(tail,tail.transport().position(),callbackFrames); });
    ui::TransportMailbox tailMailbox;
    requireUnity(tailMailbox.post(ui::TransportMailbox::Command::Play),"post cold Play directly on the final physical slot");
    std::array<StereoFrame,finalFrames+silenceFrames> tailPcm{};
    renderTonesCallback(tail,tailMailbox,tailPcm);
    requireUnity(bitEqual(tailPcm,pcm.subspan(preceding)) && terminal.claims.load()==lastBit &&
                 !tail.clips()->readErrors() && !tail.clips()->underrunSamples(),
                 "cold natural End requests only its real 37-frame terminal page");
}

void reversedTonesKeepsExactWrapReady() {
    using Command = ui::TransportMailbox::Command;
    SavedWindow source(96000,audio::WarpMode::Tones);
    const auto head = placementFrame+2*source.pageFrames+17;
    const auto end = placementFrame+8*source.pageFrames;
    constexpr std::int32_t frames = 257;
    constexpr std::uint32_t afterWrap = 64;
    const auto resume = end-static_cast<std::uint32_t>(frames);
    constexpr std::uint64_t tailBit = 1u<<7, headBit = 1u<<2, followingBit = 1u<<3, ownerExtraBit = 1u<<4;
    const auto silent = [](const StereoFrame& sample){return sample==StereoFrame{};};
    OpRequest edit;
    edit.opType="transport.setLoop";
    edit.payload={{"on",true},{"start",source.tick(head)},{"end",source.tick(end)}};
    requireUnity(OpJournal(*source.store).commit(edit).ok,"save the real nonadjacent transport loop");
    const auto saved=source.directory.path()/"loop-reopened.adi";
    requireUnity(source.store->saveAs(saved).ok,"Save As keeps the loop and native stereo source");
    StoreError problem{};
    source.store.reset();
    source.store=Store::open(saved,problem);
    requireUnity(static_cast<bool>(source.store),"reopen the saved reverse Tones loop");
    const auto checkLoop = [&](Session& session) {
        auto block = session.beginRender();
        requireUnity(block.loopBeginTick()==source.tick(head) && block.loopEndTick()==source.tick(end) &&
                     session.transport().loopBegin()==head && session.transport().loopEnd()==end,
                     "the reopened loop projects its exact Start and exclusive End");
    };
    Session reference;
    source.load(reference,true,resume);
    checkLoop(reference);
    const auto expected=compensatedPlayback(reference,frames+afterWrap,frames);
    const auto pcm=std::span<const StereoFrame>(expected);
    Session atEnd;
    source.load(atEnd,true,end);
    checkLoop(atEnd);
    const auto excluded=compensatedPlayback(atEnd,1,1);
    requireUnity(!silent(pcm[frames]) && !bitEqual(pcm.subspan(frames,1),excluded),
                 "the actual head sample is audible and differs from the excluded physical sample at End");

    TonesPageHold hold{2};
    Session playback;
    ReleaseTonesPageWorker release{hold};
    source.load(playback,false,resume);
    playback.transport().play(false);
    playback.clips()->setRequestSnapshotProbeForTest(&hold.probe);
    checkLoop(playback);
    waitForTonesPages([&]{return hold.attached.load();});
    ui::TransportMailbox mailbox;
    requireUnity(mailbox.post(Command::Play),"queue cold Arrangement Play before the exact saved wrap");
    std::array<StereoFrame,frames> before{};
    renderTonesCallback(playback,mailbox,before);
    requireUnity(std::ranges::all_of(before,silent) && !playback.transport().playing(),"the actual initial cold callback stays parked");
    waitForTonesPages([&]{return hold.waiting.load()==2;});
    requireUnity(hold.claims.load()==tailBit &&
                 !reverseTonesSourcesReady(playback,resume,frames+1),
                 "an in-block wrap already requires the real nonadjacent page after the original page publishes");
    requireUnity(reverseTonesSourcesReady(playback,end-3*frames,frames),
                 "ordinary read-ahead leaves an unrelated later wrap optional");
    auto target=playback.transport();
    target.play();
    auto alternate=target;
    alternate.locate(head);
    requireUnity(!playback.clips()->primeAt(target,alternate,std::chrono::milliseconds(0),false),
                 "owner target plus loop-head priming refuses the truly held head");
    renderTonesCallback(playback,mailbox,before);
    requireUnity(!playback.transport().playing() && playback.transport().position()==resume &&
                 std::ranges::all_of(before,silent) && !playback.clips()->underrunSamples(),
                 "the short callback ending at the wrap waits while the actual head claim is held");

    hold.blockAt(3);
    waitForTonesPages([&]{return hold.waiting.load()==3;});
    requireUnity(hold.claims.load()==(tailBit|headBit) && reverseTonesSourcesReady(playback,resume,frames),
                 "pages 7 and 2 suffice while ordinary read-ahead page 3 is still held");
    renderTonesCallback(playback,mailbox,before);
    std::array<StereoFrame,afterWrap> after{};
    renderTonesCallback(playback,mailbox,after);
    requireUnity(bitEqual(before,pcm.first(frames)) && bitEqual(after,pcm.subspan(frames)) &&
                 playback.transport().position()==head+afterWrap && !playback.clips()->readErrors() &&
                 playback.clips()->problems().empty() && !playback.clips()->underrunSamples(),
                 "real rolling wraps exactly to the signed prepared head and skips the exclusive End sample");
    requireUnity(mailbox.post(Command::Stop) && mailbox.post(Command::Locate,head+19) && mailbox.post(Command::Play),
                 "queue a genuine stopped seek into the nonadjacent loop head");
    std::array<StereoFrame,17> sought{};
    renderTonesCallback(playback,mailbox,sought);
    requireUnity(bitEqual(sought,pcm.subspan(frames+19,sought.size())) && playback.transport().position()==head+36,
                 "stopped seek matches the independently prepared head while unrelated read-ahead is still held");
    hold.unblock();
    requireUnity(playback.clips()->primeAt(target,alternate,std::chrono::seconds(10),false) &&
                 hold.claims.load()==(tailBit|headBit|followingBit|ownerExtraBit),
                 "actual owner target/head mask reaches pages 7, 2, 3 and 4 and skips the unreachable physical page 8");
}

void reversedTonesKeepsAuthoredWrapReady(bool endsAtWrap) {
    using Command = ui::TransportMailbox::Command;
    SavedWindow source(96000,audio::WarpMode::Tones);
    const auto head = 2*source.pageFrames+15017;
    const auto loopEnd = 7*source.pageFrames+4096;
    constexpr std::uint32_t offset = 57399;
    const auto placed = placementFrame+offset;
    const auto wrap = placed+loopEnd-offset;
    constexpr std::int32_t frames=257;
    constexpr std::uint32_t afterWrap=64;
    const auto resume=wrap-static_cast<std::uint32_t>(frames);
    constexpr std::uint64_t tailBit=1u<<7,headBit=1u<<2;
    const auto silent=[](const StereoFrame& sample){return sample==StereoFrame{};};
    std::vector<StereoFrame> excluded;
    if (!endsAtWrap) {
        Session atEnd;
        source.load(atEnd,true,wrap);
        excluded=compensatedPlayback(atEnd,1,1);
    }
    const std::array<std::int64_t,1> tracks{1};
    const auto scope=edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,source.tick(300000)});
    edit_plan::Options options;
    options.policy.automationFollowsClips=false;
    const auto trim=edit_plan::prepareTrim(*source.store,scope,{7,{0,source.tick(placementFrame)+source.tick(offset)}},options);
    requireUnity(trim.ok && clip_edit::commitPrepared(*source.store,trim).ok,"commit real nonzero source offset through Trim");
    if (endsAtWrap) {
        const auto resize=edit_plan::prepareResizeEnd(*source.store,scope,
            {7,{0,source.tick(placementFrame)+source.tick(loopEnd)}},options);
        requireUnity(resize.ok && clip_edit::commitPrepared(*source.store,resize).ok,"commit visible End exactly at the would-be authored wrap");
    }
    OpRequest loop;
    loop.opType="clip.setLoop";
    loop.payload={{"id",7},{"on",true},{"start",source.tick(head)},{"length",source.tick(loopEnd)-source.tick(head)}};
    requireUnity(OpJournal(*source.store).commit(loop).ok,"commit the actual authored clip Loop Begin and End");
    const auto saved=source.directory.path()/"clip-loop.adi";
    requireUnity(source.store->saveAs(saved).ok,"save a new native project with the authored clip Loop");
    StoreError problem{};
    source.store.reset();
    source.store=Store::open(saved,problem);
    requireUnity(static_cast<bool>(source.store),"reopen the saved authored clip Loop");
    {
        SQLite::Statement row(source.store->db(),"SELECT pos_ticks,length_ticks,content_offset_ticks,loop_enabled,loop_start_ticks,loop_len_ticks FROM clips WHERE id=7");
        requireUnity(row.executeStep() && row.getColumn(0).getInt64()==source.tick(placementFrame)+source.tick(offset) &&
                     row.getColumn(2).getInt64()==source.tick(offset) && row.getColumn(3).getInt()==1 &&
                     row.getColumn(4).getInt64()==source.tick(head) && row.getColumn(5).getInt64()==source.tick(loopEnd)-source.tick(head),
                     "reopened saved rows retain real Loop Begin, End and nonzero trimmed content offset");
        requireUnity(row.getColumn(0).getInt64()+row.getColumn(1).getInt64()==
                         source.tick(placementFrame)+source.tick(endsAtWrap ? loopEnd : source.windowFrames),
                     "saved placed End is independent from the authored source loop boundary");
    }
    Session reference;
    source.load(reference,true,resume);
    const auto expected=compensatedPlayback(reference,frames+afterWrap,frames);
    const auto pcm=std::span<const StereoFrame>(expected);
    requireUnity(!silent(pcm[frames-1]),"the true final pre-wrap source frame is audible");
    if (endsAtWrap) {
        requireUnity(std::ranges::all_of(pcm.subspan(frames),silent),"the clipped visible End excludes every would-be wrapped sample");
    } else {
        requireUnity(!silent(pcm[frames]) && !bitEqual(pcm.subspan(frames,1),excluded),
                     "the true authored Loop Begin is audible and differs from the excluded Loop End sample");
    }
    TonesPageHold hold{2};
    Session playback;
    ReleaseTonesPageWorker release{hold};
    source.load(playback,false,resume);
    playback.transport().play(false);
    playback.clips()->setRequestSnapshotProbeForTest(&hold.probe);
    {
        auto graph=playback.beginRender();
        requireUnity(!graph.loopBeginTick() && !playback.transport().looping() && graph.latencySamples()==0,
                     "this is a clip-authored loop on the straight zero-delay Arrangement transport");
    }
    waitForTonesPages([&]{return hold.attached.load();});
    ui::TransportMailbox mailbox;
    requireUnity(mailbox.post(Command::Play),"queue actual cold Arrangement Play before a saved clip wrap");
    std::array<StereoFrame,frames> before{};
    renderTonesCallback(playback,mailbox,before);
    requireUnity(std::ranges::all_of(before,silent) && !playback.transport().playing(),"cold first callback is initially parked");
    if (endsAtWrap) {
        waitForTonesPages([&]{return reverseTonesSourcesReady(playback,resume,frames);});
        auto target=playback.transport();
        target.play();
        requireUnity(playback.clips()->primeAt(target,std::chrono::milliseconds(0),false) &&
                     hold.claims.load()==tailBit && hold.waiting.load()<0,
                     "visible Trim End needs only page 7 even when the actual head is held");
    } else {
        waitForTonesPages([&]{return hold.waiting.load()==2;});
        requireUnity(hold.claims.load()==tailBit && !reverseTonesSourcesReady(playback,resume,frames+1),
                     "an in-block authored wrap already requires the head after the tail publishes");
        requireUnity(reverseTonesSourcesReady(playback,wrap-3*frames,frames),
                     "a later authored wrap leaves its head outside the immediate readiness requirement");
        renderTonesCallback(playback,mailbox,before);
        requireUnity(std::ranges::all_of(before,silent) && !playback.transport().playing() &&
                     playback.transport().position()==resume && !playback.clips()->underrunSamples(),
                     "the exact authored wrap keeps cold Play silent and parked while the head is held");
        hold.blockAt(3);
        waitForTonesPages([&]{return hold.waiting.load()==3;});
        requireUnity(hold.claims.load()==(tailBit|headBit) && reverseTonesSourcesReady(playback,resume,frames),
                     "the unrelated ordinary page 3 can stay genuinely cold while pages 7 and 2 admit playback");
    }
    renderTonesCallback(playback,mailbox,before);
    std::array<StereoFrame,afterWrap> after{};
    renderTonesCallback(playback,mailbox,after);
    requireUnity(bitEqual(before,pcm.first(frames)) && bitEqual(after,pcm.subspan(frames)) &&
                 playback.transport().position()==wrap+afterWrap && !playback.clips()->readErrors() &&
                 playback.clips()->problems().empty() && !playback.clips()->underrunSamples(),
                 "rolling uses exact signed prepared PCM across the clip-local wrap or exclusive placed End");
    if (!endsAtWrap) {
        requireUnity(mailbox.post(Command::Stop) && mailbox.post(Command::Locate,wrap+19) && mailbox.post(Command::Play),
                     "post a stopped seek within the wrapped authored phase");
        std::array<StereoFrame,17> sought{};
        renderTonesCallback(playback,mailbox,sought);
        requireUnity(bitEqual(sought,pcm.subspan(frames+19,sought.size())) && hold.claims.load()==(tailBit|headBit),
                     "the stopped seek matches prepared head PCM while optional page 3 is held");
    }
}

struct CombinedTonesWrap {
    std::uint32_t transportBegin,transportEnd,resumeBoundary,nextSource;
    std::int64_t heldPage,optionalPage;
    std::uint64_t demand;
    bool visibleEnd=false, tie=false;
};

void reversedTonesCombinedWrap(const CombinedTonesWrap& c) {
    using Command=ui::TransportMailbox::Command;
    SavedWindow source(96000,audio::WarpMode::Tones);
    constexpr std::uint32_t offset=57399, loopBegin=47785, loopEnd=118784;
    constexpr auto placed=placementFrame+offset, firstClipWrap=placementFrame+loopEnd;
    constexpr std::int32_t frames=257;
    constexpr std::uint32_t afterWrap=64;
    constexpr std::uint64_t tailBit=1u<<7, oldClipHead=1u<<2;
    const auto headBit=std::uint64_t{1}<<c.heldPage;
    const auto resume=c.resumeBoundary-static_cast<std::uint32_t>(frames);
    const auto nextTimeline=c.resumeBoundary==c.transportEnd ? c.transportBegin : c.resumeBoundary;
    const auto zero=[](const StereoFrame& sample){return sample==StereoFrame{};};
    requireUnity(source.pageFrames==16384,"actual 96 kHz Tones page width");
    std::vector<StereoFrame> physical, authoredHead;
    if (!c.visibleEnd) {
        Session oneShot;
        source.load(oneShot,true,placementFrame+c.nextSource);
        physical=compensatedPlayback(oneShot,1,1);
    }
    if (c.tie) {
        Session oneShot;
        source.load(oneShot,true,placementFrame+loopBegin);
        authoredHead=compensatedPlayback(oneShot,1,1);
    }
    const std::array<std::int64_t,1> tracks{1};
    const auto scope=edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,{0,source.tick(320000)});
    edit_plan::Options options;
    options.policy.automationFollowsClips=false;
    const auto trim=edit_plan::prepareTrim(*source.store,scope,{7,{0,source.tick(placementFrame)+source.tick(offset)}},options);
    requireUnity(trim.ok && clip_edit::commitPrepared(*source.store,trim).ok,"commit nonzero physical Trim");
    if (c.visibleEnd) {
        const auto resize=edit_plan::prepareResizeEnd(*source.store,scope,
            {7,{0,source.tick(placementFrame)+source.tick(loopEnd)}},options);
        requireUnity(resize.ok && clip_edit::commitPrepared(*source.store,resize).ok,"visible End clips the hypothetical authored wrap");
    }
    OpRequest clipLoop;
    clipLoop.opType="clip.setLoop";
    clipLoop.payload={{"id",7},{"on",true},{"start",source.tick(loopBegin)},
                      {"length",source.tick(loopEnd)-source.tick(loopBegin)}};
    requireUnity(OpJournal(*source.store).commit(clipLoop).ok,"commit the actual clip-authored Loop");
    OpRequest songLoop;
    songLoop.opType="transport.setLoop";
    songLoop.payload={{"on",true},{"start",source.tick(c.transportBegin)},{"end",source.tick(c.transportEnd)}};
    requireUnity(OpJournal(*source.store).commit(songLoop).ok,"commit the actual transport loop");
    const auto saved=source.directory.path()/"combined-loops.adi";
    requireUnity(source.store->saveAs(saved).ok,"save both loops and actual stereo source");
    StoreError problem{};
    source.store.reset();
    source.store=Store::open(saved,problem);
    requireUnity(static_cast<bool>(source.store),"reopen the saved combined-loop fixture");
    {
        SQLite::Statement row(source.store->db(),"SELECT pos_ticks,length_ticks,content_offset_ticks,loop_enabled,loop_start_ticks,loop_len_ticks FROM clips WHERE id=7");
        requireUnity(row.executeStep() && row.getColumn(0).getInt64()==source.tick(placementFrame)+source.tick(offset) &&
                     row.getColumn(2).getInt64()==source.tick(offset) && row.getColumn(3).getInt()==1 &&
                     row.getColumn(4).getInt64()==source.tick(loopBegin) && row.getColumn(5).getInt64()==source.tick(loopEnd)-source.tick(loopBegin),
                     "the reopened rows retain the exact clip loops and nonzero offset");
        if (c.visibleEnd)
            requireUnity(row.getColumn(0).getInt64()+row.getColumn(1).getInt64()==source.tick(placementFrame)+source.tick(loopEnd),
                         "visible Trim End is exactly at the coincident wrap");
    }
    const auto checkLoop=[&](Session& session) {
        auto graph=session.beginRender();
        requireUnity(graph.loopBeginTick()==source.tick(c.transportBegin) && graph.loopEndTick()==source.tick(c.transportEnd) &&
                     session.transport().looping() && session.transport().loopEnd()==c.transportEnd && graph.latencySamples()==0,
                     "the actual active transport loop and zero delay are in force");
        requireUnity(graph.sampleAtTick(source.tick(placementFrame)+source.tick(offset))==placed &&
                     graph.sampleAtTick(source.tick(placementFrame)+source.tick(loopEnd))==firstClipWrap,
                     "the source offsets project exact placed and authored wrap samples at 96 kHz");
    };
    Session prepared;
    source.load(prepared,true,resume);
    checkLoop(prepared);
    const auto expected=compensatedPlayback(prepared,frames+afterWrap,frames);
    const auto pcm=std::span<const StereoFrame>(expected);
    requireUnity(!zero(pcm[frames-1]),"independent prepared tail has real signed PCM");
    if (c.visibleEnd) {
        requireUnity(std::ranges::all_of(pcm.subspan(frames),zero),"a wrapped transport head outside visible clip emits only silence");
    } else {
        requireUnity(!zero(pcm[frames]) && bitEqual(pcm.subspan(frames,1),physical),
                     "first wrapped sample equals its independently prepared actual source coordinate");
        if (c.tie) requireUnity(!bitEqual(pcm.subspan(frames,1),authoredHead),"the coincident authored head is a different real sample");
    }

    TonesPageHold hold{c.heldPage};
    Session playback;
    ReleaseTonesPageWorker release{hold};
    source.load(playback,false,resume);
    playback.transport().play(false);
    playback.clips()->setRequestSnapshotProbeForTest(&hold.probe);
    checkLoop(playback);
    auto target=playback.transport();
    target.play();
    waitForTonesPages([&]{return hold.attached.load();});
    ui::TransportMailbox mailbox;
    requireUnity(mailbox.post(Command::Play),"post real cold Play before combined boundaries");
    std::array<StereoFrame,frames> prefix{};
    renderTonesCallback(playback,mailbox,prefix);
    requireUnity(!playback.transport().playing() && std::ranges::all_of(prefix,zero),"initial genuinely cold Play holds");
    if (c.visibleEnd) {
        waitForTonesPages([&]{return reverseTonesSourcesReady(playback,resume,frames);});
        requireUnity(playback.clips()->primeAt(target,std::chrono::milliseconds(0),false) &&
                     hold.claims.load()==tailBit && hold.waiting.load()<0,
                     "visible End and the next silent timeline sample require only the tail page");
    } else {
        waitForTonesPages([&]{return hold.waiting.load()==c.heldPage;});
        requireUnity(hold.claims.load()==tailBit && !reverseTonesSourcesReady(playback,resume,frames+1),
                     "the in-block planner already requires this real combined-loop head");
        requireUnity(reverseTonesSourcesReady(playback,c.resumeBoundary-3*frames,frames),
                     "a later combined wrap stays within ordinary optional read-ahead");
        renderTonesCallback(playback,mailbox,prefix);
        requireUnity(!playback.transport().playing() && playback.transport().position()==resume &&
                     std::ranges::all_of(prefix,zero),
                     "cold Play ending at the wrap stays parked while its actual composed head is held");
        hold.blockAt(c.optionalPage);
        waitForTonesPages([&]{return hold.waiting.load()==c.optionalPage;});
        requireUnity(hold.claims.load()==(tailBit|headBit) && reverseTonesSourcesReady(playback,resume,frames),
                     "the next ordinary read-ahead page remains genuinely cold while both necessary slots admit Play");
    }
    renderTonesCallback(playback,mailbox,prefix);
    std::array<StereoFrame,afterWrap> suffix{};
    renderTonesCallback(playback,mailbox,suffix);
    requireUnity(bitEqual(prefix,pcm.first(frames)) && bitEqual(suffix,pcm.subspan(frames)) &&
                 playback.transport().position()==nextTimeline+afterWrap && !playback.clips()->readErrors() &&
                 playback.clips()->problems().empty() && !playback.clips()->underrunSamples(),
                 "rolling uses the correct signed prepared source through the exclusive composed boundary");
    if (!c.visibleEnd) {
        requireUnity(mailbox.post(Command::Stop) && mailbox.post(Command::Locate,nextTimeline+19) && mailbox.post(Command::Play),
                     "post a genuine stopped seek to the actual combined loop phase");
        std::array<StereoFrame,17> sought{};
        renderTonesCallback(playback,mailbox,sought);
        requireUnity(bitEqual(sought,pcm.subspan(frames+19,sought.size())) && hold.claims.load()==(tailBit|headBit),
                     "the stopped seek hears prepared head PCM with the next read-ahead slot still held");
        requireUnity(!playback.clips()->primeAt(target,std::chrono::milliseconds(0),false),
                     "ordinary owner look-ahead still includes the held optional page");
        hold.unblock();
        requireUnity(playback.clips()->primeAt(target,std::chrono::seconds(10),false) && hold.claims.load()==c.demand,
                     "the actual completed worker mask contains only the planned current and read-ahead pages");
        if (c.tie) requireUnity((hold.claims.load()&headBit)!=0 && !(hold.claims.load()&oldClipHead),
                               "the tie uses transport-selected page 4 and never requests authored-only page 2");
    }
}

void reversedTonesKeepsCombinedWrapReady() {
    constexpr auto tail = 1u<<7;
    for (const auto& shape : {
        CombinedTonesWrap{62874,124259,120163,47785,2,3,tail|4u|8u|16u|32u},
        CombinedTonesWrap{62874,118115,118115,61495,3,4,tail|8u|16u|32u},
        CombinedTonesWrap{66952,120163,120163,65573,4,5,tail|16u|32u,false,true},
        CombinedTonesWrap{0,120163,120163,0,2,3,tail,true},
    }) reversedTonesCombinedWrap(shape);
}

void reversedComplexModesKeepPreparedAt96k() {
    audio::WarpRenderPlan plan;
    plan.outputRate = 96000;
    plan.sourceFrames = 131109;
    plan.anchors = {{0,0},{plan.sourceFrames,plan.sourceFrames}};
    for (const auto mode : {audio::WarpMode::Complex,audio::WarpMode::ComplexPro}) {
        plan.mode = mode;
        requireUnity(!audio::reversedUnityR3PageFrames(plan,96000,2),
                     "96 kHz reversed Complex and Complex Pro use the prepared PCM path");
    }
}

struct TerminalLatencyNode final : Node {
    int preparations = 0;
    void prepare(double,std::int32_t) override { ++preparations; }
    std::int32_t latencySamples() const noexcept override { return 256; }
    void process(const NodeIo&) noexcept override {}
};

enum class TerminalOwnerChange { Unchanged, ScheduledStop, ReplaceBacking, EmptyBacking, AddExternalSource };

std::vector<StereoFrame> reverseTerminalOwnerTick(audio::WarpMode mode,TerminalOwnerChange change,
    std::uint32_t visible=77,TerminalRatio ratio=terminalUnity,std::uint32_t terminalPageTail=0,
    int channelMode=0,bool changedDiscarded=false) {
    constexpr std::int32_t grant=512;
    constexpr auto silent=[](const StereoFrame& frame) { return frame==StereoFrame{}; };
    SavedWindow saved(96000,mode,UnityMarkerShape::Endpoints,channelMode,changedDiscarded,true,ratio,terminalPageTail);
    const auto limit = ratio.limit;
    const auto first = placementFrame + saved.renderedFrames - visible;
    const std::array<std::int64_t,1> tracks{1};
    const auto scope=edit_plan::materialScope(tracks,edit_plan::PlacementClock::Ticks,
        {0,saved.tick(placementFrame+saved.renderedFrames+4096)});
    edit_plan::Options options;
    options.policy.automationFollowsClips=false;
    const auto trim=edit_plan::prepareTrim(*saved.store,scope,{7,{0,saved.tick(first)}},options);
    requireUnity(trim.ok && clip_edit::commitPrepared(*saved.store,trim).ok,"save the real reverse terminal Trim");
    if (channelMode!=0) {
        const auto path=saved.directory.path()/"terminal-reopened.adi";
        requireUnity(saved.store->saveAs(path).ok,"save the selected input with the exact terminal crop");
        saved.store.reset();
        StoreError error{};
        saved.store=Store::open(path,error);
        requireUnity(saved.store &&
                     saved.store->db().execAndGet("SELECT channel_mode FROM audio_clips WHERE clip_id=7").getInt()==channelMode,
                     "reopen the trimmed terminal with its saved input mode");
    }
    const bool beyondLimit=visible>limit;
    const bool exactFiveFour=ratio.numerator==5 && ratio.denominator==4;
    const bool ordinaryChannel=channelMode==3 ||
        (channelMode!=0 && ratio.numerator!=ratio.denominator && !exactFiveFour);
    if (beyondLimit || terminalPageTail) {
        SQLite::Statement row(saved.store->db(),
            "SELECT c.content_offset_ticks,c.length_ticks,a.src_start_frames,a.src_len_frames,a.warp_markers "
            "FROM clips c JOIN audio_clips a ON c.id=a.clip_id WHERE c.id=7");
        requireUnity(row.executeStep(),"read the exact saved terminal crop and original source");
        const auto offset=projectFixedTempoFrame(row.getColumn(0).getInt64(),96000,120);
        const auto length=projectFixedTempoFrame(row.getColumn(1).getInt64(),96000,120);
        const auto savedSourceFrames=row.getColumn(3).getInt64();
        requireUnity(savedSourceFrames==saved.windowFrames,"the Trim retains the original WAV range");
        const auto packed=row.getColumn(4);
        const auto map=audio::readWarpMap({static_cast<const std::byte*>(packed.getBlob()),
                                         static_cast<std::size_t>(packed.getBytes())},saved.windowFrames);
        requireUnity(offset && offset->rounded>0 && length && length->rounded==visible && map && map.markers.size()==2 &&
                     map.markers.front()==WarpMarker{0,0} &&
                     map.markers.back()==WarpMarker{savedSourceFrames,saved.tick(saved.renderedFrames)},
                     "the persisted crop has its expected length and original Warp endpoints");
        audio::WarpRenderPlan selector;
        selector.mode=mode;
        selector.outputRate=96000;
        selector.sourceStart=static_cast<std::uint64_t>(row.getColumn(2).getInt64());
        selector.sourceFrames=saved.windowFrames;
        selector.anchors={{0,0},{saved.windowFrames,saved.renderedFrames}};
        const auto crop=static_cast<std::uint64_t>(offset->rounded);
        const auto count=static_cast<std::uint64_t>(length->rounded);
        requireUnity(!audio::canRenderReversedAffineR3Prefix(selector,96000,2,crop,count),
                     "the terminal-only bounds do not admit general 96 kHz reverse streaming");
        requireUnity(!audio::reverseTerminalSpan(selector,96000,2,crop-1,count),
                     "an otherwise matching crop one frame before natural End stays ordinary");
        if (beyondLimit)
            requireUnity(!audio::reverseTerminalSpan(selector,96000,2,crop,count) &&
                         audio::reverseTerminalSpan(selector,96000,2,crop+1,count-1).has_value(),
                         "the saved over-limit aperture refuses while its one-frame-smaller twin qualifies");
    }
    {
        auto& db=saved.store->db();
        if (change==TerminalOwnerChange::ScheduledStop) test::applySessionSchema(db);
        db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(2,'midi','Held',2);"
                "INSERT INTO session_state(key,value) VALUES('transport.launchQuantization','0')");
        if (change==TerminalOwnerChange::ScheduledStop) db.exec("INSERT INTO scenes(id,ord) VALUES(10,0)");
        SQLite::Statement clip(db,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(8,2,'midi',?,?)");
        clip.bind(1,saved.tick(first-1024));
        clip.bind(2,saved.tick(8192));
        clip.exec();
    }
    NoteRecord note{};
    note.dur_ticks=saved.tick(std::max(4096u,visible+2048));
    note.note_id=42; note.key=60; note.channel=1; note.vel_on=100; note.vel_off=40; note.probability=10000;
    requireUnity(saved.store->putEventStream(8,"notes",writeStream<NoteRecord>(FourCC::Notes,std::array{note})),
                 "save an Arrangement MIDI note that is held across the source exchange");

    SessionSpec spec{2,96000,grant};
    auto fullSpec=spec;
    fullSpec.synchronousClipReads=true;
    Session ordinary;
    ordinary.graph().setFadeFrames(0);
    requireUnity(ordinary.load(*saved.store,{},fullSpec) && ordinary.clips()->waitForWarp(),
                 "open an independent ordinary full Warp reader");
    ordinary.transport().locate(first-1);
    ordinary.transport().play();
    const auto captured=std::max(static_cast<std::uint32_t>(grant),visible+2);
    std::vector<StereoFrame> reference(captured);
    render(ordinary,Precision::Float32,reference,grant);
    requireUnity(silent(reference[0]) && reference[1].left!=0 && reference[1].right!=0 && reference[visible].left!=0 &&
                 reference[visible].right!=0 &&
                 std::ranges::all_of(std::span(reference).subspan(visible+1),silent),
                 "the independent stereo reference has signed first and last frames and exclusive End");
    if (channelMode==1 || channelMode==2)
        requireUnity(std::ranges::all_of(reference,[](const auto& frame) {
            return std::bit_cast<std::uint32_t>(frame.left)==std::bit_cast<std::uint32_t>(frame.right);
        }),"independent prepared Warp duplicates the selected audible input across both output lanes");
    if (terminalPageTail) {
        const auto crop=saved.renderedFrames-visible;
        requireUnity(crop%saved.pageFrames>0 && crop/saved.pageFrames==(saved.renderedFrames-1)/saved.pageFrames,
                     "the whole saved terminal crop fits inside one existing page");
    } else if (visible==limit) {
        const auto seam=1+visible-(saved.renderedFrames%saved.pageFrames);
        requireUnity(seam>1 && seam<visible && (seam-1)/grant==seam/grant && !silent(reference[seam-1]) &&
                     !silent(reference[seam]) && (limit%grant!=0 || captured%grant==2),
                     "one physical callback crosses both pages and the final slice observes last PCM and exclusive End");
    }

    const auto raw=saved.directory.path()/"stereo.wav";
    const auto replacement=saved.directory.path()/"replacement.wav";
    if (change==TerminalOwnerChange::ReplaceBacking) {
        const auto frames=windowStart+saved.windowFrames+509;
        std::vector<float> different(static_cast<std::size_t>(frames)*2,-0.5f);
        {
            audio::WavWriter writer(replacement,96000,2,audio::WavFormat::Float32);
            writer.write(different.data(),frames);
            writer.close();
        }
        std::filesystem::last_write_time(replacement,std::filesystem::last_write_time(raw));
    }
    TerminalLatencyNode external;
    Session actual;
    const Graph* incumbent=nullptr;
    const ClipPlayback* priorClips=nullptr;
    const MidiClips* priorMidi=nullptr;
    bool armed=false;
    int attempts=0;
    actual.setSourcesFor([&](std::int64_t track) {
        if (track!=1) return std::vector<Node*>{};
        if (armed) {
            ++attempts;
            requireUnity(actual.graph().currentGraph()==incumbent && actual.clips()==priorClips &&
                         actual.midiClips()==priorMidi,"the installed supplier sees its ordinary owner bindings during realization");
            if (change==TerminalOwnerChange::ReplaceBacking) std::filesystem::rename(replacement,raw);
            if (change==TerminalOwnerChange::EmptyBacking) std::filesystem::resize_file(raw,0);
            if (change==TerminalOwnerChange::AddExternalSource) return std::vector<Node*>{&external};
        }
        return std::vector<Node*>{};
    });
    actual.graph().setFadeFrames(0);
    const auto isPrepared=[](const ClipPlayback& clips) {
        return std::ranges::any_of(clips.problems(),[](const auto& issue) {
            return issue.find("tempo changes need a new prepared Warp render") != std::string::npos;
        });
    };
    requireUnity(actual.load(*saved.store,{},spec) && isPrepared(*actual.clips()) &&
                 actual.clips()->waitForWarp(),"the first real load owns the full ordinary fallback");
    incumbent=actual.graph().currentGraph();
    priorClips=actual.clips();
    auto* const midi=actual.midiClips();
    priorMidi=midi;
    const auto incarnation=actual.launchIncarnation();
    const auto noteSources=midi->sourcesFor(2);
    const auto publications=actual.graph().stats().published;
    actual.transport().locate(first-grant-1);
    actual.transport().play();
    std::vector<StereoFrame> output(captured);
    const auto approach=std::span(output).first(grant);
    render(actual,Precision::Float32,approach,grant);
    const auto held=midi->noteActivity(2);
    requireUnity((incarnation!=0)==(change==TerminalOwnerChange::ScheduledStop),
                 "a default blank scene has a launch runtime while a project without scenes does not");
    requireUnity(noteSources.size()==1,"the saved Arrangement MIDI track realizes one source");
    requireUnity(held.held && held.onsets==1,"the adopted ordinary graph holds one Arrangement note");
    requireUnity(std::ranges::all_of(approach,silent),"the approach before the terminal region is silent");

    const bool refused = change==TerminalOwnerChange::ReplaceBacking || change==TerminalOwnerChange::EmptyBacking ||
                         change==TerminalOwnerChange::AddExternalSource;
    armed=refused;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    std::int64_t now=1;
    while (!beyondLimit && !ordinaryChannel && attempts==0 && actual.graph().currentGraph()==incumbent &&
           std::chrono::steady_clock::now()<deadline) {
        (void)actual.tick(now++);
        if (attempts==0 && actual.graph().currentGraph()==incumbent)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (beyondLimit || ordinaryChannel) {
        (void)actual.tick(now);
        requireUnity(actual.graph().currentGraph()==incumbent && actual.clips()==priorClips && isPrepared(*actual.clips()),
                     "the excluded saved crop keeps its ready ordinary Warp graph at the owner cut");
    } else if (refused) {
        requireUnity(attempts==1 && actual.graph().currentGraph()==incumbent && actual.clips()==priorClips &&
                     actual.graph().stats().published==publications && isPrepared(*actual.clips()) && external.preparations==0,
                     "refuse changed backing or external latency during actual realization and keep the ordinary graph");
        for (int extra=0;extra<4;++extra) (void)actual.tick(now++);
        requireUnity(attempts==1 && actual.graph().stats().published==publications,
                     "later ticks do not realize the refused candidate again");
    } else {
        requireUnity(actual.graph().currentGraph()!=incumbent && actual.clips()!=priorClips &&
                     actual.graph().stats().published==publications+1 && !isPrepared(*actual.clips()),
                     "a later matching owner tick publishes the complete native terminal once");
        if (terminalPageTail || channelMode!=0) {
            const auto pages=terminalPageTail ? 1u : 2u;
            requireUnity(actual.clips()->pageBytesCeiling()==pages*saved.pageFrames*2*sizeof(float) &&
                         actual.graph().currentGraph()->latencySamples()==0,
                         "the adopted terminal owns the exact stereo page count without added latency");
        }
        actual.clips()->stallForTest(true);
    }
    std::span<StereoFrame> audible=output;
    std::span<const StereoFrame> expected=reference;
    if (change==TerminalOwnerChange::ScheduledStop) {
        const std::array stop{LaunchRequest{LaunchRequestKind::StopTrack,1,{},{},incarnation}};
        requireUnity(actual.postLaunchGesture(stop),"the ready exchange still accepts the default driver's Stop Track");
        std::array<StereoFrame,2> stopped{};
        render(actual,Precision::Float32,stopped,2,false);
        std::array<LaunchTrackStatus,2> status{};
        LaunchStatusHeader header;
        requireUnity(std::ranges::all_of(stopped,silent) && actual.readLaunchStatus(status,header) &&
                     header.incarnation==incarnation && status[0].track==1 && status[0].source==LaunchTrackSource::Silence,
                     "the still-current driver suppresses signed Arrangement PCM on its first new graph callback");
        const std::array back{LaunchRequest{LaunchRequestKind::BackToArrangement,1,{},{},incarnation}};
        requireUnity(actual.postLaunchGesture(back),"the matching Back command uses the same driver");
        audible = audible.subspan(stopped.size());
        expected = expected.subspan(stopped.size());
    }
    render(actual,Precision::Float32,audible,grant,false);
    const auto after=midi->noteActivity(2);
    check(bitEqual(audible,expected) && actual.clips()->underrunSamples()==0 && actual.clips()->readErrors()==0,
          "audible signed terminal PCM and exclusive End match the independent full render");
    check(actual.midiClips()==midi && midi->sourcesFor(2)==noteSources && after.held && after.onsets==held.onsets &&
          actual.launchIncarnation()==incarnation,"the owner cut retains the live MIDI note and launcher identity");
    if (terminalPageTail) {
        const auto probe=visible/2;
        actual.transport().locate(first+probe);
        std::array<StereoFrame,3> replay{};
        render(actual,Precision::Float32,replay,3);
        requireUnity(bitEqual(replay,std::span(reference).subspan(probe+1,replay.size())) &&
                     !silent(reference[probe+1+replay.size()]),
                     "a physical seek replays the interior with more signed PCM still ahead of Stop");
    }
    actual.transport().play(false);
    render(actual,Precision::Float32,approach,grant,false);
    check(std::ranges::all_of(approach,silent),"Stop silences the retained source on the following callback");
    return reference;
}

void reverseTerminalSelectedInputs(TerminalRatio ratio,std::uint32_t onePageTail) {
    for (const auto mode : {audio::WarpMode::Complex,audio::WarpMode::ComplexPro}) {
        for (const auto tail : {0u,onePageTail}) {
            const auto left=reverseTerminalOwnerTick(mode,TerminalOwnerChange::Unchanged,
                ratio.limit,ratio,tail,1);
            const auto changedLeft=reverseTerminalOwnerTick(mode,TerminalOwnerChange::Unchanged,
                ratio.limit,ratio,tail,1,true);
            const auto right=reverseTerminalOwnerTick(mode,TerminalOwnerChange::Unchanged,
                ratio.limit,ratio,tail,2);
            const auto changedRight=reverseTerminalOwnerTick(mode,TerminalOwnerChange::Unchanged,
                ratio.limit,ratio,tail,2,true);
            requireUnity(bitEqual(left,changedLeft) && bitEqual(right,changedRight) && !bitEqual(left,right),
                         "changing either discarded raw lane preserves its exact selected terminal through End");
        }
    }
}

void reverseTerminalSelectedUnityControls(std::uint32_t onePageTail) {
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::ReplaceBacking,
        terminalUnity.limit,terminalUnity,0,1);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::EmptyBacking,
        terminalUnity.limit,terminalUnity,onePageTail,2);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::ScheduledStop,
        terminalUnity.limit,terminalUnity,onePageTail,2);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
        terminalUnity.limit+1,terminalUnity,0,1);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
        terminalUnity.limit,terminalUnity,onePageTail,3);
}

void reverseTerminalSelectedFiveFourControls(std::uint32_t onePageTail) {
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::ReplaceBacking,
        terminalFiveFour.limit,terminalFiveFour,0,1);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::ScheduledStop,
        terminalFiveFour.limit,terminalFiveFour,onePageTail,2);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
        terminalFiveFour.limit+1,terminalFiveFour,0,1);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
        terminalFiveFour.limit+1,terminalFiveFour,onePageTail,2);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
        terminalFiveFour.limit,terminalFiveFour,onePageTail,3);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
        terminalSevenFive.limit,terminalSevenFive,0,1);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
        terminalSixFive.limit,terminalSixFive,0,2);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
        terminalFourFive.limit,terminalFourFive,0,1);
}

void reverseTerminalOwnerTicks() {
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::ScheduledStop);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::ReplaceBacking);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::EmptyBacking);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::AddExternalSource);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,terminalUnity.limit);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,terminalUnity.limit+1);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,terminalFiveFour.limit,terminalFiveFour);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,terminalFiveFour.limit,terminalFiveFour);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,terminalFiveFour.limit+1,terminalFiveFour);
    constexpr auto onePageTail=terminalUnity.limit+117;
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,terminalUnity.limit,terminalUnity,onePageTail);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::ReplaceBacking,terminalUnity.limit,terminalUnity,onePageTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,terminalUnity.limit,terminalUnity,onePageTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,terminalUnity.limit+1,terminalUnity,onePageTail);
    // At 5:4, a 1,052-frame source tail puts 1,315 output frames on the last page.
    constexpr std::uint32_t affineSourceTail=1052;
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,terminalFiveFour.limit,terminalFiveFour,affineSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,terminalFiveFour.limit,terminalFiveFour,affineSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,terminalFiveFour.limit+1,terminalFiveFour,affineSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
                             terminalSevenFive.limit,terminalSevenFive);
    constexpr std::uint32_t sevenFiveSourceTail=4;
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
                             terminalSevenFive.limit,terminalSevenFive,sevenFiveSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
                             terminalSevenFive.limit+1,terminalSevenFive,sevenFiveSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
                             terminalSixFive.limit,terminalSixFive);
    // This 6:5 source tail leaves 2,344 frames on the last output page.
    constexpr std::uint32_t sixFiveSourceTail=4684;
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
                             terminalSixFive.limit,terminalSixFive,sixFiveSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
                             terminalSixFive.limit+1,terminalSixFive,sixFiveSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
                             terminalFourFive.limit,terminalFourFive);
    reverseTerminalOwnerTick(audio::WarpMode::Complex,TerminalOwnerChange::Unchanged,
                             terminalFourFive.limit+1,terminalFourFive);
    // At 4:5, this source tail leaves 7,024 frames on the last output page.
    constexpr std::uint32_t fourFiveSourceTail=4684;
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
                             terminalFourFive.limit,terminalFourFive,fourFiveSourceTail);
    reverseTerminalOwnerTick(audio::WarpMode::ComplexPro,TerminalOwnerChange::Unchanged,
                             terminalFourFive.limit+1,terminalFourFive,fourFiveSourceTail);
    reverseTerminalSelectedInputs(terminalUnity,onePageTail);
    reverseTerminalSelectedUnityControls(onePageTail);
    reverseTerminalSelectedInputs(terminalFiveFour,affineSourceTail);
    reverseTerminalSelectedFiveFourControls(affineSourceTail);
}
}

int main(int argc,char** argv) {
    try {
        test::TempDirectory cache{"streaming_warp", "cache"};
#if defined(_WIN32)
        if (_wputenv_s(L"ADI_HOME", cache.path().c_str()) != 0) throw std::runtime_error("set Warp test cache");
#else
        if (setenv("ADI_HOME", cache.path().c_str(), 1) != 0) throw std::runtime_error("set Warp test cache");
#endif
        if (argc == 2 && std::string_view(argv[1]) == "--reverse-terminal-owner") {
            reverseTerminalOwnerTicks();
        } else if (argc == 2 && std::string_view(argv[1]) == "--reverse-tones-song-loop-only") {
            reverseTonesDelayedWrap(DelayedTonesWrap::Transport,true);
            reverseTonesDelayedWrap(DelayedTonesWrap::CombinedTie,true);
        } else if (argc == 2 && std::string_view(argv[1]) == "--reverse-tones-runway-only") {
            reverseTonesColdRunway();
        } else if (argc == 2 && std::string_view(argv[1]) == "--broken-first-authored-callback") {
            reverseTonesDelayedWrap(DelayedTonesWrap::VisibleEnd);
        } else if (argc == 2 && std::string_view(argv[1]) == "--reverse-tones-delayed-wrap-only") {
            reversedTonesDelayedWraps();
        } else {
        tempoRamp("beats", Precision::Float32, sourceRate, 4);
        tempoRamp("re-pitch", Precision::Float64, 44100, 4);
        // Texture moves individual grains on purpose. Its default 65 ms grain
        // and 25% fluctuation allow around 16 ms of displacement before stretch.
        tempoRamp("texture", Precision::Float32, sourceRate, 1024);
        tempoRamp("beats", Precision::Float32, sourceRate, 4,true);
        tempoRamp("re-pitch", Precision::Float64, 44100, 4,true);
        tempoRamp("texture", Precision::Float32, 96000, 2048,true);
        typedTempo("beats", 4 * framesPerBeat, 4);
        typedTempo("complex", 12 * 8192 + 64, 160);
        forwardR3SelectedChannel();
        preparedR3SelectedChannel();
        r3UsesLocalTempoDomain();
        steadyTempo("beats", 120.0);
        steadyTempo("re-pitch", 100.0);
        reverseRePitch(false);
        reverseRePitch(true);
        reverseBeatsAttacks();
        reverseTexture();
        reverseTextureTypedTempo();
        reverseTextureRenderCursor();
        for (const auto rate : {44100u,48000u})
            for (const auto mode : {audio::WarpMode::Complex,audio::WarpMode::ComplexPro})
                reversedUnitySelectedChannels(rate,mode);
        for (const auto rate : {44100u,48000u,96000u})
            reversedUnitySelectedChannels(rate,audio::WarpMode::Tones);
        reversedUnityPreparedParity(44100,audio::WarpMode::ComplexPro);
        reversedUnityPreparedParity(48000,audio::WarpMode::Complex,UnityMarkerShape::IdentityInterior);
        reversedUnityOneFrameKeepsPrepared();
        reversedUnityPreparedParity(96000,audio::WarpMode::Tones);
        reversedTonesKeepsColdSuccessorReady();
        reversedTonesDelayedWraps();
        reverseTonesDelayedWrap(DelayedTonesWrap::Transport,true);
        reverseTonesDelayedWrap(DelayedTonesWrap::CombinedTie,true);
        reverseTonesColdRunway();
        reversedTonesKeepsExactWrapReady();
        reversedTonesKeepsAuthoredWrapReady(false);
        reversedTonesKeepsAuthoredWrapReady(true);
        reversedTonesKeepsCombinedWrapReady();
        reversedComplexModesKeepPreparedAt96k();
        reverseTerminalOwnerTicks();
        steadyTempo("texture", 120.0);
        // Real-time and offline R3 use different spectral histories around
        // transients. Compare at -22 dBFS peak and -48 dBFS RMS error.
        steadyTempo("complex", 120.0, 0.08f, 0.004);
        preparedFallbackNotice();
        playbackExportAndReopen("complex", false);
        playbackExportAndReopen("beats", true);
        }
    } catch (const std::exception& error) {
        check(false, error.what());
    }
    std::printf("callback C++ allocations %u, releases %u, file I/O calls %u\n",
                allocations.load(), releases.load(), audio::callbackFileIo.load());
    check(allocations.load() == 0 && releases.load() == 0 && audio::callbackFileIo.load() == 0,
          "streaming warp callbacks have no C++ allocation, release, or file I/O");
#if defined(ADI_TEST_WARP_WRAP_CALLBACK)
    std::printf("callback C allocations %u, releases %u, mutex calls %u\n",
                cAllocations.load(), cReleases.load(), locks.load());
    check(cAllocations.load() == 0 && cReleases.load() == 0 && locks.load() == 0,
          "streaming warp callbacks have no linked C allocation, release, or mutex calls");
#endif
    return failures == 0 ? 0 : 1;
}
