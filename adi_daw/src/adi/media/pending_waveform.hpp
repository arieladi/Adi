// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/audio/wav_file.hpp"
#include "adi/media/publish_file.hpp"
#include <memory>

namespace adi::media {
struct PendingWaveform {
    std::filesystem::path path;
    FileRevision revision{};
    std::uint64_t frames = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t channels = 0;
    audio::WavFormat format = audio::WavFormat::Pcm16;
};

// Off-callback. Read only the native WAV header from a provable revision.
[[nodiscard]] std::optional<PendingWaveform> capturePendingWaveform(const std::filesystem::path&,
    std::error_code&, std::stop_token = {});
// Open the captured file and revision without searching other locations.
[[nodiscard]] std::unique_ptr<audio::WavReader> openPendingWaveform(const PendingWaveform&, std::error_code&);
// Background verification returns a digest only for the captured revision.
[[nodiscard]] FileRevisionDigest verifyPendingWaveform(const PendingWaveform&, std::stop_token = {}) noexcept;
} // namespace adi::media
