// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/io_audit.hpp"
#include "adi/media/pending_waveform.hpp"
#include "temp_directory.hpp"
#include <array>
#include <cstdio>
#include <fstream>
#include <future>
#include <stdexcept>

namespace {
using namespace adi;
namespace fs = std::filesystem;
int failures = 0;
void check(bool valid, const char* name) {
    if (!valid) {
        std::printf("FAIL %s\n", name);
        ++failures;
    }
}
void writeWave(const fs::path& path, float sample) {
    audio::WavWriter writer(path, 48000, 1, audio::WavFormat::Float32);
    const std::array<float, 3> samples{sample, -sample, 0};
    writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    writer.close();
}
#if defined(__linux__)
std::optional<std::uint64_t> processReadBytes() {
    std::ifstream input("/proc/self/io");
    std::string label;
    std::uint64_t count = 0;
    if (input >> label >> count && label == "rchar:") return count;
    return {};
}
void headerOnly(const fs::path& path) {
    // Little-endian PCM16, mono, 48000 Hz, with a sparse 32 MiB data chunk.
    constexpr std::uint64_t dataBytes = 32U * 1024U * 1024U;
    constexpr std::array<unsigned char, 44> wav{
        'R','I','F','F',36,0,0,2,'W','A','V','E','f','m','t',' ',16,0,0,0,
        1,0,1,0,128,187,0,0,0,119,1,0,2,0,16,0,'d','a','t','a',0,0,0,2};
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(wav.data()), static_cast<std::streamsize>(wav.size()));
        if (!out) throw std::runtime_error("write sparse WAV header");
    }
    fs::resize_file(path, wav.size() + dataBytes);
    std::error_code error;
    const auto start = processReadBytes();
    const auto pending = media::capturePendingWaveform(path, error);
    const auto end = processReadBytes();
    check(pending && !error && pending->frames == dataBytes / 2, "admission reads an exact sparse WAV header");
    if (start && end)
        check(*end >= *start && *end - *start < 256U * 1024U, "admission does not read or hash the PCM body");
}
#endif
void pendingLifecycle(const fs::path& folder) {
    fs::create_directory(folder / "source");
    const auto path = folder / "source" / "Original.wav";
    writeWave(path, 0.25f);
    std::error_code error;
    const auto pending = media::capturePendingWaveform(folder / "source" / ".." / "source" / "Original.wav", error);
    check(pending && !error, "header-known native WAV is admitted without a digest");
    if (!pending) return;
    check(pending->path == fs::canonical(path) && pending->revision == media::readFileRevision(pending->path, error) &&
              pending->frames == 3 && pending->sampleRate == 48000 && pending->channels == 1 &&
              pending->format == audio::WavFormat::Float32,
          "admission captures the canonical path, native file revision and exact dimensions");

    {
        auto reader = media::openPendingWaveform(*pending, error);
        std::array<float, 3> output{};
        check(reader && !error && reader->read(output.data(), static_cast<std::uint32_t>(output.size())) == output.size() &&
                  output == std::array<float, 3>{0.25f, -0.25f, 0},
              "pending playback opens and reads exact PCM before any verification job");
        if (reader) {
            reader->seek(1);
            check(reader->read(output.data(), 1) == 1 && output.front() == -0.25f,
                  "the revision-bound native reader retains random access");
        }
    }
    const auto expected = media::blake3File(path);
    auto job = std::async(std::launch::async, [pending] { return media::verifyPendingWaveform(*pending); });
    const auto digest = job.get();
    check(expected && digest.hash && digest.hash.hex == expected.hex && digest.revision == pending->revision,
          "the worker verifies the pending native revision and returns its BLAKE3");

    std::stop_source cancelled;
    cancelled.request_stop();
    const auto stopped = media::verifyPendingWaveform(*pending, cancelled.get_token());
    check(stopped.hash.error == media::HashError::cancelled && stopped.hash.hex.empty() && !stopped.revision,
          "cancelled verification returns no identity");
    check(!media::capturePendingWaveform(path, error, cancelled.get_token()) &&
              error == std::errc::operation_canceled,
          "cancelled admission returns without probing a file");
    {
        audio::CallbackScope callback;
        check(!media::openPendingWaveform(*pending, error) && error == std::errc::operation_not_permitted &&
                  !media::capturePendingWaveform(path, error) && error == std::errc::operation_not_permitted &&
                  !media::verifyPendingWaveform(*pending).hash,
              "file admission and verification refuse audio callback work");
    }

    const auto modified = fs::last_write_time(path);
    const auto bytes = fs::file_size(path);
    const auto replacement = folder / "Other.wav";
    writeWave(replacement, 0.5f);
    fs::last_write_time(replacement, modified);
    fs::remove(path);
    fs::rename(replacement, path);
    check(fs::file_size(path) == bytes && fs::last_write_time(path) == modified,
          "the replacement preserves the original name, byte size and modification time");
    check(!media::openPendingWaveform(*pending, error) && error,
          "playback rejects a same-size, same-time replacement under the original spelling");
    const auto stale = media::verifyPendingWaveform(*pending);
    check(!stale.hash && stale.hash.hex.empty() && !stale.revision,
          "verification never publishes the replacement's digest as the captured identity");
    const auto capturedReplacement = media::capturePendingWaveform(path, error);
    check(capturedReplacement && capturedReplacement->revision != pending->revision && !error,
          "an explicit new admission may accept the replacement under its own revision");

    const auto impostor = folder / "Not.wav";
    std::ofstream(impostor) << "not a waveform";
    check(!media::capturePendingWaveform(impostor, error) && error,
          "invalid native headers do not yield a pending playback token");
}
} // namespace

int main() {
    try {
        adi::test::TempDirectory temp{"pending_waveform", "project"};
#if defined(__linux__)
        headerOnly(temp.path() / "Sparse.wav");
#endif
        pendingLifecycle(temp.path());
    } catch (const std::exception& error) {
        std::printf("FAIL %s\n", error.what());
        ++failures;
    }
    if (!failures) std::puts("PASS pending waveform admission");
    return failures ? 1 : 0;
}
