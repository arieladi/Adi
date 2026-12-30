// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/audio/decode.hpp"
#include <cstdlib>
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
} // namespace adi::test
