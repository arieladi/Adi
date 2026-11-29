// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/render/queue.hpp"

#include <stdexcept>

namespace adi::render::detail {

struct BackgroundDiskRefusal : std::runtime_error { using std::runtime_error::runtime_error; };

// Call after validating the job's sample rate and channel/encoding fields.
void checkBackgroundTimeline(std::int64_t endSample, double sampleRate);
[[nodiscard]] std::uint64_t backgroundPcmBytes(std::uint64_t frames, std::int32_t channels, audio::WavFormat);
[[nodiscard]] std::uint64_t backgroundImageBytes(const Store&);
void checkBackgroundDisk(const std::filesystem::path&, std::uint64_t peakBytes, std::uint64_t workBytes,
                         std::uint64_t alreadyStaged = 0);
// A region's bounds are read from the pinned model, never the job's provisional range.
void checkBackgroundOutput(const Job&, const rows::Model* = nullptr, std::uint64_t privateBytes = 0);

} // namespace adi::render::detail
