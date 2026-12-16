// SPDX-License-Identifier: GPL-3.0-or-later
#include "session_schema_fixture.hpp"
#include "temp_directory.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/dsp/oneshot.hpp"
#include "adi/dsp/sampler.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/session.hpp"
#include "adi/media/blake3.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace {
using namespace adi;
using namespace adi::engine;

constexpr std::array<std::uint32_t, 5> kDeviceRates{44100, 48000, 88200, 96000, 192000};
constexpr double kTargetHz = 440.0;
constexpr double kOctaveUpHz = 880.0;
constexpr double kRePitchStretchedHz = kTargetHz / 1.5;
constexpr double kMetronomeDownbeatHz = 1760.0;
constexpr double kMetronomeUpbeatHz = 880.0;
constexpr double kMaxRelativePitchError = 0.005; // 0.5% (~8.6 cents)
constexpr std::int64_t kQuarterTicks = textproj::kPPQ;
constexpr auto kPrimeTimeout = std::chrono::seconds(60);

int gChecks = 0;
int gFailures = 0;

void check(bool passed, const std::string& label) {
    ++gChecks;
    if (!passed) {
        ++gFailures;
        std::printf("FAIL: %s\n", label.c_str());
    }
}

constexpr std::uint32_t otherSourceRate(std::uint32_t deviceRate) noexcept {
    return deviceRate == 44100 ? 48000u : 44100u;
}

std::vector<float> makeSine(double hz, std::uint32_t sampleRate, std::uint32_t frames, int channels = 1) {
    std::vector<float> pcm(static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels));
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const float sample = static_cast<float>(
            0.5 * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(frame) / static_cast<double>(sampleRate)));
        for (int ch = 0; ch < channels; ++ch)
            pcm[static_cast<std::size_t>(frame) * static_cast<std::size_t>(channels) + static_cast<std::size_t>(ch)] =
                sample;
    }
    return pcm;
}

// Estimate fundamental frequency using sub-sample linearly interpolated
// positive-going zero crossings with peak-relative hysteresis. Filtering out
// isolated outlier periods keeps tile-stitched R3 output accurate while
// preserving full multi-cycle precision on steady waveforms.
double measureFrequencyHz(std::span<const float> signal, double sampleRate) {
    if (signal.size() < 8)
        return 0.0;
    float peak = 0.0f;
    for (const float v : signal) {
        if (!std::isfinite(v))
            return 0.0;
        peak = std::max(peak, std::abs(v));
    }
    if (peak < 1e-3f)
        return 0.0;

    const float threshold = 0.05f * peak;
    bool armed = false;
    bool hasPending = false;
    double pendingCrossing = 0.0;
    std::vector<double> crossings;
    crossings.reserve(256);

    for (std::size_t i = 1; i < signal.size(); ++i) {
        const float prev = signal[i - 1];
        const float curr = signal[i];
        if (prev <= -threshold || curr <= -threshold) {
            armed = true;
            hasPending = false;
        }
        if (armed && prev <= 0.0f && curr > 0.0f) {
            const double denom = static_cast<double>(curr) - static_cast<double>(prev);
            const double frac = denom > 0.0 ? (-static_cast<double>(prev) / denom) : 0.0;
            pendingCrossing = static_cast<double>(i - 1) + frac;
            hasPending = true;
            armed = false;
        }
        if (hasPending && curr >= threshold) {
            crossings.push_back(pendingCrossing);
            hasPending = false;
        }
    }
    if (crossings.size() < 4)
        return 0.0;

    std::vector<double> periods;
    periods.reserve(crossings.size() - 1);
    for (std::size_t i = 1; i < crossings.size(); ++i)
        periods.push_back(crossings[i] - crossings[i - 1]);

    std::vector<double> sorted = periods;
    std::sort(sorted.begin(), sorted.end());
    const double median = sorted[sorted.size() / 2];
    if (median <= 0.0)
        return 0.0;

    double periodSum = 0.0;
    std::size_t kept = 0;
    for (const double period : periods) {
        if (std::abs(period - median) <= 0.05 * median) {
            periodSum += period;
            ++kept;
        }
    }
    if (kept < 3 || periodSum <= 0.0)
        return 0.0;
    return sampleRate * static_cast<double>(kept) / periodSum;
}

std::span<const float> windowSeconds(const std::vector<float>& pcm, double sampleRate, double startSec, double endSec) {
    const auto begin = static_cast<std::size_t>(std::max<std::int64_t>(0, std::llround(startSec * sampleRate)));
    const auto end = std::min(pcm.size(), static_cast<std::size_t>(std::max<std::int64_t>(0, std::llround(endSec * sampleRate))));
    if (begin >= end)
        return {};
    return std::span<const float>(pcm.data() + begin, end - begin);
}

void checkPitch(const char* sourceLabel, std::uint32_t deviceRate, std::uint32_t sourceRate,
                double measuredHz, double expectedHz) {
    const double relError = expectedHz > 0.0 ? std::abs(measuredHz - expectedHz) / expectedHz : 1.0;
    const bool ok = std::isfinite(measuredHz) && measuredHz > 0.0 && relError <= kMaxRelativePitchError;
    if (sourceRate > 0) {
        std::printf("PITCH %-30s dev=%6u Hz src=%5u Hz  measured=%8.2f Hz  expected=%7.2f Hz  err=%+.2f%%  [%s]\n",
                    sourceLabel, deviceRate, sourceRate, measuredHz, expectedHz,
                    expectedHz > 0.0 ? 100.0 * (measuredHz - expectedHz) / expectedHz : 0.0,
                    ok ? "OK" : "FAIL");
    } else {
        std::printf("PITCH %-30s dev=%6u Hz              measured=%8.2f Hz  expected=%7.2f Hz  err=%+.2f%%  [%s]\n",
                    sourceLabel, deviceRate, measuredHz, expectedHz,
                    expectedHz > 0.0 ? 100.0 * (measuredHz - expectedHz) / expectedHz : 0.0,
                    ok ? "OK" : "FAIL");
    }
    check(ok, std::string(sourceLabel) + " at " + std::to_string(deviceRate) + " Hz");
}

void setOneShotParam(device::OneShot& dev, int paramIndex, double realValue) {
    const auto* desc = dev.paramAt(paramIndex);
    check(desc != nullptr, "OneShot param descriptor exists");
    if (!desc)
        return;
    const double norm = (realValue - desc->minReal) / (desc->maxReal - desc->minReal);
    check(dev.setParam(desc->id, device::ParamValue::fromNormalized(norm)),
          std::string("OneShot setParam ") + desc->id);
}

void configureOneShot(device::OneShot& dev, double mode) {
    setOneShotParam(dev, device::OneShot::Mode, mode);
    setOneShotParam(dev, device::OneShot::Attack, 0.1);
    setOneShotParam(dev, device::OneShot::Release, 1.0);
    setOneShotParam(dev, device::OneShot::Volume, 0.0);
    setOneShotParam(dev, device::OneShot::FadeIn, 0.0);
    setOneShotParam(dev, device::OneShot::FadeOut, 0.0);
    setOneShotParam(dev, device::OneShot::FilterOn, 0.0);
    setOneShotParam(dev, device::OneShot::Snap, 0.0);
    setOneShotParam(dev, device::OneShot::LoopOn, 0.0);
    setOneShotParam(dev, device::OneShot::VelToVol, 100.0);
}

template <class ProcessFn>
std::vector<float> renderNoteDevice(std::uint32_t deviceRate, int key, double durationSec, ProcessFn&& processBlock) {
    constexpr int block = 512;
    const int totalFrames = static_cast<int>(std::llround(static_cast<double>(deviceRate) * durationSec));
    std::vector<float> out(static_cast<std::size_t>(totalFrames));
    std::array<float, block> left{};
    std::array<float, block> right{};
    float* ptrs[]{left.data(), right.data()};
    for (int offset = 0; offset < totalFrames; offset += block) {
        const int count = std::min(block, totalFrames - offset);
        Event note{};
        NodeIo io{};
        io.out = ptrs;
        io.channels = 2;
        io.frames = count;
        if (offset == 0) {
            note = {0, EventType::NoteOn, 0, static_cast<std::uint16_t>(key), 1, 0, 1.0};
            io.events = {&note, 1};
        }
        processBlock(io);
        std::copy_n(left.begin(), count, out.begin() + offset);
    }
    return out;
}

std::vector<float> renderOneShot(device::OneShot& dev, std::uint32_t deviceRate, int key,
                                 double durationSec, bool releaseFirst = true) {
    if (releaseFirst)
        dev.release();
    dev.prepare(static_cast<double>(deviceRate), 512);
    return renderNoteDevice(deviceRate, key, durationSec, [&](const NodeIo& io) { dev.process(io); });
}

void testOneShotRates() {
    test::TempDirectory temp{"pitch_rates", "oneshot"};
    for (const std::uint32_t deviceRate : kDeviceRates) {
        const std::uint32_t srcRate = otherSourceRate(deviceRate);
        const std::uint32_t srcFrames = static_cast<std::uint32_t>(std::llround(static_cast<double>(srcRate) * 0.40));
        const auto pcm = makeSine(kTargetHz, srcRate, srcFrames, 1);

        {
            device::OneShot dev;
            configureOneShot(dev, 0.0); // Classic
            check(dev.publishSample(pcm, 1, static_cast<double>(srcRate)), "OneShot publishSample");
            checkPitch("OneShot Classic key60", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderOneShot(dev, deviceRate, 60, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
            checkPitch("OneShot Classic key72", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderOneShot(dev, deviceRate, 72, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kOctaveUpHz);
        }
        {
            device::OneShot dev;
            configureOneShot(dev, 1.0); // 1-Shot
            check(dev.publishSample(pcm, 1, static_cast<double>(srcRate)), "OneShot 1-Shot publishSample");
            checkPitch("OneShot 1-Shot key60", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderOneShot(dev, deviceRate, 60, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
        }
        {
            device::OneShot dev;
            configureOneShot(dev, 2.0); // Slice
            setOneShotParam(dev, device::OneShot::SliceBy, 0.0);
            setOneShotParam(dev, device::OneShot::Regions, 1.0);
            check(dev.publishSample(pcm, 1, static_cast<double>(srcRate)), "OneShot Slice publishSample");
            checkPitch("OneShot Slice key36", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderOneShot(dev, deviceRate, 36, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
        }
        {
            const auto wavPath = temp.path() / ("oneshot_" + std::to_string(deviceRate) + ".wav");
            {
                audio::WavWriter writer(wavPath, srcRate, 1, audio::WavFormat::Float32);
                writer.write(pcm.data(), srcFrames);
                writer.close();
            }
            device::OneShot dev;
            configureOneShot(dev, 0.0);
            std::string loadError;
            check(dev.loadSample(wavPath, loadError), "OneShot loadSample " + loadError);
            checkPitch("OneShot loadSample key60", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderOneShot(dev, deviceRate, 60, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
        }
    }

    // Dynamic rate switch on one OneShot instance without release().
    {
        constexpr std::uint32_t srcRate = 44100;
        const auto pcm = makeSine(kTargetHz, srcRate, srcRate / 2, 1);
        device::OneShot dev;
        configureOneShot(dev, 0.0);
        check(dev.publishSample(pcm, 1, static_cast<double>(srcRate)), "OneShot rate-switch publishSample");
        for (const std::uint32_t deviceRate : kDeviceRates) {
            checkPitch("OneShot rate-switch key60", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderOneShot(dev, deviceRate, 60, 0.14, false),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
        }
    }
}

void setSamplerParam(device::Sampler& dev, const std::string& paramId, double realValue) {
    for (int i = 0; i < dev.paramCount(); ++i) {
        const auto* desc = dev.paramAt(i);
        if (desc && desc->id == paramId) {
            const double norm = (realValue - desc->minReal) / (desc->maxReal - desc->minReal);
            check(dev.setParam(paramId, device::ParamValue::fromNormalized(norm)),
                  "Sampler setParam " + paramId);
            return;
        }
    }
    check(false, "Sampler param found: " + paramId);
}

void configureSampler(device::Sampler& dev) {
    setSamplerParam(dev, "attack", 0.1);
    setSamplerParam(dev, "release", 1.0);
    setSamplerParam(dev, "volume", 0.0);
    setSamplerParam(dev, "filter_on", 0.0);
    setSamplerParam(dev, "vel_to_vol", 100.0);
}

std::vector<float> renderSamplerZones(device::Sampler& dev, std::uint32_t deviceRate, int key,
                                      double durationSec, bool releaseFirst = true) {
    if (releaseFirst)
        dev.release();
    dev.prepare(static_cast<double>(deviceRate), 512);
    return renderNoteDevice(deviceRate, key, durationSec, [&](const NodeIo& io) { dev.process(io); });
}

std::vector<float> renderSamplerSlots(device::Sampler& dev, const device::OneShot::PreparedSample& prepared,
                                      std::uint32_t deviceRate, int key, double durationSec,
                                      bool releaseFirst = true) {
    if (releaseFirst)
        dev.release();
    dev.prepare(static_cast<double>(deviceRate), 512);
    std::array<device::Sampler::SlotSample, device::Sampler::kSlots> slots{};
    slots[0] = {&prepared, 1};
    return renderNoteDevice(deviceRate, key, durationSec,
                            [&](const NodeIo& io) { dev.processSlots(io, slots); });
}

void testSamplerRates() {
    for (const std::uint32_t deviceRate : kDeviceRates) {
        const std::uint32_t srcRate = otherSourceRate(deviceRate);
        const std::uint32_t srcFrames = static_cast<std::uint32_t>(std::llround(static_cast<double>(srcRate) * 0.40));
        const auto pcm = makeSine(kTargetHz, srcRate, srcFrames, 1);

        {
            device::Sampler dev;
            configureSampler(dev);
            device::Sampler::Zone zone;
            zone.root = 60;
            zone.channels = 1;
            zone.sampleRate = static_cast<double>(srcRate);
            zone.samples = pcm;
            check(dev.publishZones(std::span(&zone, 1)), "Sampler publishZones");

            checkPitch("Sampler Zone key60", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderSamplerZones(dev, deviceRate, 60, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
            checkPitch("Sampler Zone key72", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderSamplerZones(dev, deviceRate, 72, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kOctaveUpHz);
        }
        {
            device::Sampler dev(device::Sampler::slotBacked);
            configureSampler(dev);
            const auto prepared = device::OneShot::prepareSample(pcm, 1, static_cast<double>(srcRate));
            check(prepared != nullptr, "Sampler prepareSample");
            if (!prepared)
                continue;

            checkPitch("Sampler Slot key60", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderSamplerSlots(dev, *prepared, deviceRate, 60, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
            checkPitch("Sampler Slot key72", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderSamplerSlots(dev, *prepared, deviceRate, 72, 0.14),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kOctaveUpHz);
        }
    }

    // Dynamic rate switch on single Sampler instances without release().
    {
        constexpr std::uint32_t srcRate = 44100;
        const auto pcm = makeSine(kTargetHz, srcRate, srcRate / 2, 1);

        device::Sampler zoneDev;
        configureSampler(zoneDev);
        device::Sampler::Zone zone;
        zone.root = 60;
        zone.channels = 1;
        zone.sampleRate = static_cast<double>(srcRate);
        zone.samples = pcm;
        check(zoneDev.publishZones(std::span(&zone, 1)), "Sampler rate-switch publishZones");

        device::Sampler slotDev(device::Sampler::slotBacked);
        configureSampler(slotDev);
        const auto prepared = device::OneShot::prepareSample(pcm, 1, static_cast<double>(srcRate));
        check(prepared != nullptr, "Sampler rate-switch prepareSample");

        for (const std::uint32_t deviceRate : kDeviceRates) {
            checkPitch("Sampler Zone rate-switch", deviceRate, srcRate,
                       measureFrequencyHz(windowSeconds(renderSamplerZones(zoneDev, deviceRate, 60, 0.14, false),
                                                        static_cast<double>(deviceRate), 0.02, 0.12),
                                          static_cast<double>(deviceRate)),
                       kTargetHz);
            if (prepared) {
                checkPitch("Sampler Slot rate-switch", deviceRate, srcRate,
                           measureFrequencyHz(windowSeconds(renderSamplerSlots(slotDev, *prepared, deviceRate, 60, 0.14, false),
                                                            static_cast<double>(deviceRate), 0.02, 0.12),
                                              static_cast<double>(deviceRate)),
                           kTargetHz);
            }
        }
    }
}

std::vector<float> renderSessionMono(Session& session, std::size_t frames, bool primeClips) {
    constexpr int block = 1024;
    const auto* graph = session.graph().currentGraph();
    const auto delay = graph ? graph->latencySamples() : 0;
    const auto preroll = static_cast<std::size_t>(std::max<std::int64_t>(0, delay - session.transport().streamedFrames()));
    const std::size_t rawFrames = frames + preroll;

    std::vector<float> out(frames);
    std::array<float, block> left{};
    std::array<float, block> right{};
    float* ptrs[]{left.data(), right.data()};

    for (std::size_t rendered = 0; rendered < rawFrames;) {
        const int count = static_cast<int>(std::min<std::size_t>(block, rawFrames - rendered));
        if (primeClips) {
            auto* clips = session.clips();
            check(clips != nullptr, "Session has clip playback");
            if (!clips || !clips->prime(kPrimeTimeout)) {
                std::string detail = "prime timeout";
                if (clips) {
                    const auto probs = clips->decodeProblems();
                    if (!probs.empty())
                        detail = probs.front();
                }
                check(false, "prime clip pages: " + detail);
                return out;
            }
        }
        AudioIo io{};
        io.out = ptrs;
        io.numOut = 2;
        io.frames = count;
        {
            const audio::CallbackScope scope;
            session.process(io);
        }
        for (int frame = 0; frame < count; ++frame) {
            const std::size_t pos = rendered + static_cast<std::size_t>(frame);
            if (pos >= preroll)
                out[pos - preroll] = left[static_cast<std::size_t>(frame)];
        }
        rendered += static_cast<std::size_t>(count);
    }
    return out;
}

struct ClipProjectSpec {
    std::uint32_t srcRate = 48000;
    double durationSec = 0.30;
    bool warped = false;
    const char* warpMode = "";
    double warpSpeedRatio = 1.0; // timeline duration / source duration
    bool sessionSlot = false;
};

std::unique_ptr<Store> createClipStore(const std::filesystem::path& folder, const ClipProjectSpec& spec) {
    const std::uint32_t srcFrames = static_cast<std::uint32_t>(std::llround(static_cast<double>(spec.srcRate) * spec.durationSec));
    const std::int64_t srcNs = static_cast<std::int64_t>(std::llround(spec.durationSec * 1e9));
    const auto wavPath = folder / "tone.wav";
    {
        const auto pcm = makeSine(kTargetHz, spec.srcRate, srcFrames, 2);
        audio::WavWriter writer(wavPath, spec.srcRate, 2, audio::WavFormat::Float32);
        writer.write(pcm.data(), srcFrames);
        writer.close();
    }
    const auto digest = media::blake3File(wavPath);
    check(static_cast<bool>(digest), "hash clip WAV");
    if (!digest)
        return nullptr;

    StoreError error{};
    auto store = Store::createEmpty(folder / "song.adi", error);
    check(static_cast<bool>(store), "create clip project");
    if (!store)
        return nullptr;

    auto& db = store->db();
    if (spec.sessionSlot) {
        test::applySessionSchema(db);
        db.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Slot Pitch',48000);"
                "INSERT INTO scenes(id,ord) VALUES(10,0);");
    }
    db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(1,'audio','Audio',0),(9,'master','Main',1);"
            "INSERT INTO mixer_strip(track_id) VALUES(1),(9);"
            "INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,120,0);");
    {
        SQLite::Statement mediaStmt(
            db, "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
                "VALUES(1,?,'tone.wav','wav',?,2,?)");
        mediaStmt.bind(1, digest.hex);
        mediaStmt.bind(2, static_cast<std::int64_t>(spec.srcRate));
        mediaStmt.bind(3, static_cast<std::int64_t>(srcFrames));
        mediaStmt.exec();
    }

    const int clipId = spec.sessionSlot ? 101 : 7;
    if (!spec.warped) {
        SQLite::Statement clipStmt(
            db, "INSERT INTO clips(id,track_id,kind,time_base,pos_ns,length_ns,loop_enabled) "
                "VALUES(?,1,'audio',1,0,?,0)");
        clipStmt.bind(1, clipId);
        clipStmt.bind(2, srcNs);
        clipStmt.exec();

        SQLite::Statement audioStmt(
            db, "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled) "
                "VALUES(?,1,0,?,0)");
        audioStmt.bind(1, clipId);
        audioStmt.bind(2, static_cast<std::int64_t>(srcFrames));
        audioStmt.exec();

        if (spec.sessionSlot) {
            SQLite::Statement details(
                db, "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns) "
                    "VALUES(?,0,?,0,?)");
            details.bind(1, clipId);
            details.bind(2, srcNs);
            details.bind(3, srcNs);
            details.exec();
        }
    } else {
        // At 120 BPM, 1 second = 2 quarter notes.
        const std::int64_t lengthTicks = static_cast<std::int64_t>(
            std::llround(spec.durationSec * 2.0 * spec.warpSpeedRatio * static_cast<double>(kQuarterTicks)));
        {
            SQLite::Statement clipStmt(
                db, "INSERT INTO clips(id,track_id,kind,time_base,pos_ticks,length_ticks,loop_enabled,loop_len_ticks) "
                    "VALUES(?,1,'audio',0,0,?,0,?)");
            clipStmt.bind(1, clipId);
            clipStmt.bind(2, lengthTicks);
            clipStmt.bind(3, lengthTicks);
            clipStmt.exec();
        }
        const auto markers = audio::writeWarpMap(
            std::array<WarpMarker, 2>{{{0, 0}, {static_cast<std::int64_t>(srcFrames), lengthTicks}}}, srcFrames);
        check(static_cast<bool>(markers), "encode warp map");
        if (!markers)
            return nullptr;
        {
            SQLite::Statement audioStmt(
                db, "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,warp_markers) "
                    "VALUES(?,1,0,?,1,?,?)");
            audioStmt.bind(1, clipId);
            audioStmt.bind(2, static_cast<std::int64_t>(srcFrames));
            audioStmt.bind(3, spec.warpMode);
            audioStmt.bind(4, markers.bytes.data(), static_cast<int>(markers.bytes.size()));
            audioStmt.exec();
        }
        if (!spec.sessionSlot) {
            SQLite::Statement details(
                db, "INSERT INTO clip_playback_details(clip_id,content_offset_ns,source_end_ns,loop_begin_ns,loop_end_ns) "
                    "VALUES(?,0,?,0,?)");
            details.bind(1, clipId);
            details.bind(2, srcNs);
            details.bind(3, srcNs);
            details.exec();
        }
    }

    if (spec.sessionSlot) {
        db.exec("INSERT INTO clip_slots(track_id,scene_id,clip_id) VALUES(1,10,101);"
                "INSERT INTO clip_launch(clip_id,legato,ram_mode,clip_fade) VALUES(101,0,1,0);");
    }
    return store;
}

void runClipCase(const char* label, std::uint32_t deviceRate, const ClipProjectSpec& clipSpec, double expectedHz) {
    test::TempDirectory temp{"pitch_rates", "clip"};
    auto store = createClipStore(temp.path(), clipSpec);
    if (!store)
        return;

    Session session;
    session.graph().setFadeFrames(0);
    SessionSpec sessionSpec{};
    sessionSpec.channels = 2;
    sessionSpec.sampleRate = static_cast<double>(deviceRate);
    sessionSpec.maxFrames = 1024;
    const bool loaded = session.load(*store, {}, sessionSpec);
    check(loaded, std::string("Session load ") + label + " (" + session.error() + ")");
    if (!loaded)
        return;

    if (clipSpec.sessionSlot) {
        OpRequest launchOp;
        launchOp.opType = "session.launchScene";
        launchOp.payload = {{"scene", 10}, {"incarnation", session.launchIncarnation()}};
        check(OpJournal(*store).commit(launchOp).ok && session.refresh(*store),
              std::string("launch session scene ") + label);
    }

    session.transport().locate(0);
    session.transport().play();
    const double renderSec = clipSpec.warped ? 0.26 : 0.20;
    const auto rendered = renderSessionMono(
        session, static_cast<std::size_t>(std::llround(static_cast<double>(deviceRate) * renderSec)),
        !clipSpec.sessionSlot);
    if (!clipSpec.sessionSlot) {
        check(session.clips()->underrunSamples() == 0,
              std::string(label) + " underrun-free at " + std::to_string(deviceRate) + " Hz");
    }

    const double winStart = clipSpec.warped ? 0.06 : 0.03;
    const double winEnd = clipSpec.warped ? 0.24 : 0.18;
    const double measured = measureFrequencyHz(
        windowSeconds(rendered, static_cast<double>(deviceRate), winStart, winEnd),
        static_cast<double>(deviceRate));
    checkPitch(label, deviceRate, clipSpec.srcRate, measured, expectedHz);
}

void testClipRates() {
    for (const std::uint32_t deviceRate : kDeviceRates) {
        const std::uint32_t srcRate = otherSourceRate(deviceRate);
        runClipCase("Clip Unwarped", deviceRate, {srcRate, 0.26, false, "", 1.0, false}, kTargetHz);
        runClipCase("Clip Warped (re-pitch 1:1)", deviceRate, {srcRate, 0.30, true, "re-pitch", 1.0, false}, kTargetHz);
        runClipCase("Clip Warped (re-pitch 1.5x)", deviceRate, {srcRate, 0.30, true, "re-pitch", 1.5, false}, kRePitchStretchedHz);
        runClipCase("Clip Warped (beats 1:1)", deviceRate, {srcRate, 0.30, true, "beats", 1.0, false}, kTargetHz);
        runClipCase("Clip Warped (complex 1.5x)", deviceRate, {srcRate, 0.30, true, "complex", 1.5, false}, kTargetHz);
        runClipCase("Session Slot Unwarped", deviceRate, {srcRate, 0.26, false, "", 1.0, true}, kTargetHz);
        runClipCase("Session Slot Warped (re-pitch)", deviceRate, {srcRate, 0.30, true, "re-pitch", 1.0, true}, kTargetHz);
    }

    // Also check >2x downsampling (96 kHz source played at 44.1 kHz).
    runClipCase("Clip Unwarped (96k->44.1k)", 44100, {96000, 0.26, false, "", 1.0, false}, kTargetHz);
    runClipCase("Clip Warped complex (96->44.1)", 44100, {96000, 0.30, true, "complex", 1.5, false}, kTargetHz);

    // Dynamic Session::prepare() rate switch on live unwarped and warped projects.
    for (const bool warped : {false, true}) {
        test::TempDirectory temp{"pitch_rates", warped ? "switch_warped" : "switch_unwarped"};
        const ClipProjectSpec clipSpec{44100, 0.30, warped, warped ? "re-pitch" : "", 1.0, false};
        auto store = createClipStore(temp.path(), clipSpec);
        if (!store)
            continue;
        Session session;
        session.graph().setFadeFrames(0);
        check(session.load(*store, {}, SessionSpec{2, 48000.0, 1024}), "load rate-switch session");
        for (const std::uint32_t deviceRate : kDeviceRates) {
            session.prepare(static_cast<double>(deviceRate), 1024);
            session.transport().locate(0);
            session.transport().play();
            const auto rendered = renderSessionMono(
                session, static_cast<std::size_t>(std::llround(static_cast<double>(deviceRate) * 0.20)), true);
            const double measured = measureFrequencyHz(
                windowSeconds(rendered, static_cast<double>(deviceRate), 0.03, 0.18),
                static_cast<double>(deviceRate));
            checkPitch(warped ? "Session prepare() Warped" : "Session prepare() Unwarped",
                       deviceRate, clipSpec.srcRate, measured, kTargetHz);
        }
    }
}

void testMetronomeRates() {
    test::TempDirectory temp{"pitch_rates", "metronome"};
    StoreError error{};
    auto store = Store::create(temp.path() / "click.adi", error);
    check(static_cast<bool>(store), "create metronome project");
    if (!store)
        return;

    // 480 BPM => beat 1 at 0.000 s (1760 Hz accent), beat 2 at 0.125 s (880 Hz upbeat).
    store->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES(9,'master','Main',0);"
                     "INSERT INTO mixer_strip(track_id) VALUES(9);"
                     "INSERT INTO tempo_map(id,pos_ticks,bpm,curve) VALUES(1,0,480,0);");
    OpRequest clickOn;
    clickOn.opType = "transport.setMetronome";
    clickOn.payload = {{"on", true}};
    check(OpJournal(*store).commit(clickOn).ok, "enable metronome");

    for (const std::uint32_t deviceRate : kDeviceRates) {
        Session session;
        session.graph().setFadeFrames(0);
        SessionSpec spec{};
        spec.channels = 2;
        spec.sampleRate = static_cast<double>(deviceRate);
        spec.maxFrames = 1024;
        const bool loaded = session.load(*store, {}, spec);
        check(loaded, "load metronome session");
        if (!loaded)
            continue;

        session.transport().locate(0);
        session.transport().play();
        const auto rendered = renderSessionMono(
            session, static_cast<std::size_t>(std::llround(static_cast<double>(deviceRate) * 0.14)), false);

        checkPitch("Metronome Beat 1 (accent)", deviceRate, 0,
                   measureFrequencyHz(windowSeconds(rendered, static_cast<double>(deviceRate), 0.0002, 0.0080),
                                      static_cast<double>(deviceRate)),
                   kMetronomeDownbeatHz);
        checkPitch("Metronome Beat 2 (upbeat)", deviceRate, 0,
                   measureFrequencyHz(windowSeconds(rendered, static_cast<double>(deviceRate), 0.1252, 0.1330),
                                      static_cast<double>(deviceRate)),
                   kMetronomeUpbeatHz);
    }

    // Dynamic Session::prepare() rate switch on a live metronome session.
    Session live;
    live.graph().setFadeFrames(0);
    if (live.load(*store, {}, SessionSpec{2, 48000.0, 1024})) {
        for (const std::uint32_t deviceRate : kDeviceRates) {
            live.prepare(static_cast<double>(deviceRate), 1024);
            live.transport().locate(0);
            live.transport().play();
            const auto rendered = renderSessionMono(
                live, static_cast<std::size_t>(std::llround(static_cast<double>(deviceRate) * 0.14)), false);
            checkPitch("Metronome prepare() Beat 1", deviceRate, 0,
                       measureFrequencyHz(windowSeconds(rendered, static_cast<double>(deviceRate), 0.0002, 0.0080),
                                          static_cast<double>(deviceRate)),
                       kMetronomeDownbeatHz);
        }
    } else {
        check(false, "load live metronome session");
    }
}
} // namespace

int main() {
    testOneShotRates();
    testSamplerRates();
    testClipRates();
    testMetronomeRates();
    std::printf("%d checks, %d failures\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
