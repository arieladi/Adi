// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/audio/decode.hpp"
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <vector>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <utility>

namespace adi::test {
// Set once at suite startup, before the process-wide cache root is resolved.
inline void useDecodeTestHome(const std::filesystem::path& folder) {
#if defined(_WIN32)
    if (_wputenv_s(L"ADI_HOME", folder.c_str()) != 0)
#else
    if (setenv("ADI_HOME", folder.c_str(), 1) != 0)
#endif
        throw std::runtime_error("cannot isolate decode cache");
}

// These fixtures run decoding synchronously and restore the hook before the
// captured stop source and counters leave scope.
class ScopedCheckpoint {
    std::function<void()> previous_;
public:
    explicit ScopedCheckpoint(std::function<void()> next)
        : previous_(audio::defaultDecodeCache().exchangeCheckpoint(std::move(next))) {}
    ~ScopedCheckpoint() { (void)audio::defaultDecodeCache().exchangeCheckpoint(std::move(previous_)); }
    ScopedCheckpoint(const ScopedCheckpoint&) = delete;
    ScopedCheckpoint& operator=(const ScopedCheckpoint&) = delete;
};

// A valid mono WAV that requires the cache decoder rather than WavReader.
inline void writeDecodeFixture(const std::filesystem::path& path, std::uint32_t frames) {
    std::vector<unsigned char> bytes;
    const auto put = [&](std::uint32_t value, int count) {
        for (int i = 0; i < count; ++i)
            bytes.push_back(static_cast<unsigned char>((value >> (8 * i)) & 0xffu));
    };
    const auto tag = [&](const char* text) { bytes.insert(bytes.end(), text, text + 4); };
    tag("RIFF"); put(36 + frames, 4); tag("WAVE");
    tag("fmt "); put(16, 4); put(1, 2); put(1, 2); put(48000, 4); put(48000, 4); put(1, 2); put(8, 2);
    tag("data"); put(frames, 4);
    for (std::uint32_t i = 0; i < frames; ++i)
        bytes.push_back(static_cast<unsigned char>((i % 12000 == 0) ? 250 : 128));
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("write 8-bit WAV fixture");
}
} // namespace adi::test
