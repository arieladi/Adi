// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/warp.hpp"
#include "adi/audio/warp_map.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/render/queue.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace {
namespace fs = std::filesystem;
using namespace adi;

constexpr auto sampleRate = 48000u;
constexpr auto beats = std::int64_t{16};
constexpr auto sourceFrames = beats * sampleRate / 2;
constexpr auto endTick = beats * textproj::kPPQ;

std::int64_t integer(const fs::path& argument) {
    const auto value = media::pathUtf8(argument);
    std::int64_t converted = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), converted);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
        throw std::runtime_error("expected an integer argument");
    return converted;
}

double processMilliseconds() {
#ifdef _WIN32
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        throw std::runtime_error("cannot read process CPU time");
    const auto ticks = [](const FILETIME& stamp) {
        return (static_cast<std::uint64_t>(stamp.dwHighDateTime) << 32) + stamp.dwLowDateTime;
    };
    return static_cast<double>(ticks(kernel) + ticks(user)) / 10000.0;
#else
    timespec stamp{};
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &stamp) != 0)
        throw std::runtime_error("cannot read process CPU time");
    return static_cast<double>(stamp.tv_sec) * 1000.0 + static_cast<double>(stamp.tv_nsec) / 1e6;
#endif
}

void saveProject(const fs::path& projectPath, const fs::path& sourcePath, audio::WarpMode mode,
                 std::int64_t firstTempo, std::int64_t lastTempo) {
    audio::WavReader source(sourcePath);
    const auto sourceChannels = source.channels();
    if (source.sampleRate() != sampleRate || (sourceChannels != 1 && sourceChannels != 2) ||
        source.frames() != static_cast<std::uint64_t>(sourceFrames))
        throw std::runtime_error("expected a 16-beat mono or stereo source at 120 BPM and 48 kHz");
    const auto digest = media::blake3File(sourcePath);
    if (!digest) throw std::runtime_error("cannot hash the source WAV");
    const auto relative = fs::relative(sourcePath, projectPath.parent_path());
    if (relative.empty() || relative.is_absolute())
        throw std::runtime_error("source and project must share a drive");
    const auto storedPath = media::pathUtf8(relative);

    StoreError storeError{};
    auto store = Store::createEmpty(projectPath, storeError);
    if (!store) throw std::runtime_error(toString(storeError));
    auto& database = store->db();
    SQLite::Transaction transaction(database);
    database.exec("INSERT INTO project(id,name,sample_rate) VALUES(1,'Warp comparison',48000);"
                  "INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                  "(1,'audio','Source',0),(9,'master','Main',1);"
                  "DELETE FROM tempo_map;");
    SQLite::Statement tempo(database,"INSERT INTO tempo_map(pos_ticks,bpm,curve,tension) VALUES(?,?,?,0)");
    tempo.bind(1, std::int64_t{0});
    tempo.bind(2, firstTempo);
    tempo.bind(3, firstTempo == lastTempo ? 0 : 1);
    tempo.exec();
    if (firstTempo != lastTempo) {
        tempo.reset();
        tempo.bind(1, endTick);
        tempo.bind(2, lastTempo);
        tempo.bind(3, 0);
        tempo.exec();
    }

    SQLite::Statement mediaFile(database,
        "INSERT INTO media_files(id,hash_blake3,rel_path,format,sample_rate,channels,frames) "
        "VALUES(1,?,?,'wav',48000,?,?)");
    mediaFile.bind(1, digest.hex);
    mediaFile.bind(2, storedPath);
    mediaFile.bind(3, static_cast<int>(sourceChannels));
    mediaFile.bind(4, sourceFrames);
    mediaFile.exec();
    SQLite::Statement clip(database,"INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) "
                                    "VALUES(1,1,'audio',0,?)");
    clip.bind(1, endTick);
    clip.exec();
    SQLite::Statement exportRegion(database,
        "INSERT INTO markers(id,time_base,pos_ticks,length_ticks,name,kind) "
        "VALUES(1,0,0,?,'Four bars','cycle')");
    exportRegion.bind(1, endTick);
    exportRegion.exec();
    const auto markers = audio::writeWarpMap(std::array{WarpMarker{0,0}, WarpMarker{sourceFrames,endTick}},
                                            sourceFrames);
    if (!markers) throw std::runtime_error("cannot encode the two Warp endpoints");
    SQLite::Statement audioClip(database,
        "INSERT INTO audio_clips(clip_id,media_id,src_start_frames,src_len_frames,warp_enabled,warp_mode,warp_markers) "
        "VALUES(1,1,0,?,1,?,?)");
    audioClip.bind(1, sourceFrames);
    audioClip.bind(2, audio::warpModeName(mode));
    audioClip.bind(3, markers.bytes.data(), static_cast<int>(markers.bytes.size()));
    audioClip.exec();
    transaction.commit();
}

void renderComparison(const fs::path& projectPath, const fs::path& outputPath, std::int64_t expectedFrames) {
    render::Job job;
    job.project = projectPath;
    job.directory = outputPath.parent_path();
    job.exactPcmFilename = media::pathUtf8(outputPath.filename());
    job.regionId = 1;
    job.session = {2, sampleRate, 512};
    job.encoding.format = audio::WavFormat::Float32;
    job.encoding.dither = audio::WavDither::None;
    render::Queue queue;
    queue.add(std::move(job));
    const auto startCpu = processMilliseconds();
    const auto startWall = std::chrono::steady_clock::now();
    queue.run();
    const auto wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startWall).count();
    const auto cpu = processMilliseconds() - startCpu;

    const auto entries = queue.snapshot();
    const auto& result = entries.at(0).result;
    if (result.state != render::JobState::Completed)
        throw std::runtime_error("export queue: " + result.error);
    if (!result.snapshot || result.snapshot->beginSample != 0 || result.snapshot->endSample != expectedFrames ||
        result.framesWritten != static_cast<std::uint64_t>(expectedFrames))
        throw std::runtime_error("the exported musical region differs from the independent frame count");
    audio::WavReader exportFile(result.output);
    if (exportFile.frames() != result.framesWritten || exportFile.sampleRate() != sampleRate ||
        exportFile.channels() != 2)
        throw std::runtime_error("exported WAV does not match the render receipt");
    std::cout << sampleRate << ',' << expectedFrames << ',' << result.framesWritten << ',' << wall << ',' << cpu << '\n';
}

template<class Char>
int run(int argc, Char** argv) {
    try {
        if (argc != 8) throw std::runtime_error(
            "usage: adi_warp_compare_render SOURCE.wav PROJECT.adi OUTPUT.wav MODE FIRST_BPM LAST_BPM FRAMES");
        const auto sourcePath = fs::absolute(fs::path(argv[1]));
        const auto projectPath = fs::absolute(fs::path(argv[2]));
        const auto outputPath = fs::absolute(fs::path(argv[3]));
        const auto mode = audio::parseWarpMode(media::pathUtf8(fs::path(argv[4])));
        const auto firstTempo = integer(fs::path(argv[5]));
        const auto lastTempo = integer(fs::path(argv[6]));
        const auto deliveredFrames = integer(fs::path(argv[7]));
        if (!mode || firstTempo < 20 || firstTempo > 999 || lastTempo < 20 || lastTempo > 999 ||
            deliveredFrames <= 0 || deliveredFrames > 3000000)
            throw std::runtime_error("invalid comparison mode, tempo or duration");
        if (fs::exists(projectPath) || fs::exists(outputPath))
            throw std::runtime_error("comparison project and render destinations must be empty");
        fs::create_directories(projectPath.parent_path());
        fs::create_directories(outputPath.parent_path());
        saveProject(projectPath, sourcePath, *mode, firstTempo, lastTempo);
        renderComparison(projectPath, outputPath, deliveredFrames);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) { return run(argc, argv); }
#else
int main(int argc, char** argv) { return run(argc, argv); }
#endif
