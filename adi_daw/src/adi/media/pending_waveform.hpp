// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/audio/wav_file.hpp"
#include "adi/media/publish_file.hpp"
#include <memory>
#include <span>

namespace adi::media {
struct PendingPcmPrefix;
struct PendingWaveform {
    std::filesystem::path path;
    FileRevision revision{};
    // WAV uses its full length. Other native codecs expose only the available
    // preview interval. The regular import still determines durable bounds.
    std::uint64_t frames = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t channels = 0;
    audio::WavFormat format = audio::WavFormat::Pcm16;
    std::shared_ptr<const PendingPcmPrefix> decodedPrefix{};
};

// Off-callback. Read a native WAV header or a bounded native PCM prefix
// from a provable revision. No verified cache or source digest is used.
[[nodiscard]] std::optional<PendingWaveform> capturePendingWaveform(const std::filesystem::path&,
    std::error_code&, std::stop_token = {});
// Open the captured file and revision without searching other locations.
[[nodiscard]] std::unique_ptr<audio::WavReader> openPendingWaveform(const PendingWaveform&, std::error_code&);
// A bounded prefix is tied to the exact path and revision that opened it.
[[nodiscard]] bool currentPendingPcm(const PendingWaveform&) noexcept;
[[nodiscard]] bool readPendingPcm(const PendingWaveform&, std::uint64_t first, std::span<float>) noexcept;
// Background verification returns a digest only for the captured revision.
[[nodiscard]] FileRevisionDigest verifyPendingWaveform(const PendingWaveform&, std::stop_token = {}) noexcept;
} // namespace adi::media
