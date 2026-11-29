// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/foundry/wave.hpp"

#include "adi/audio/io_audit.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/media/blake3.hpp"
#include "adi/media/publish_file.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace adi::foundry {

std::uintmax_t waveStorageBytes(std::size_t sampleCount) {
    constexpr std::uintmax_t headerAllowance = 128;
    if (sampleCount > (std::numeric_limits<std::uintmax_t>::max() - headerAllowance) / 4)
        throw std::length_error("WAVE exceeds the session storage range");
    return headerAllowance + 4 * static_cast<std::uintmax_t>(sampleCount);
}

WaveFile writeWave(const std::filesystem::path& destination, std::span<const float> samples,
                   std::uint32_t rate, std::uint16_t channels, std::stop_token stop) {
    if (audio::onAudioThread || stop.stop_requested()) throw std::runtime_error("WAVE write cancelled");
    if (destination.empty() || !destination.has_parent_path() || rate == 0 || channels == 0 || samples.empty() ||
        samples.size() % channels != 0 || samples.size() / channels > std::numeric_limits<std::uint32_t>::max() ||
        !std::ranges::all_of(samples, [](float sample) { return std::isfinite(sample); }))
        throw std::invalid_argument("invalid Foundry PCM");

    auto stage = destination;
    stage += ".stage";
    if (!std::filesystem::create_directory(stage)) throw std::runtime_error("the Foundry WAVE stage already exists");
    const auto temporary = stage / "audio.wav";
    struct Cleanup {
        const std::filesystem::path& file;
        const std::filesystem::path& directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
            std::filesystem::remove(directory, ignored);
        }
    } cleanup{temporary, stage};

    audio::WavWriter out(temporary, rate, channels, audio::WavFormat::Float32);
    const auto totalFrames = static_cast<std::uint32_t>(samples.size() / channels);
    for (std::uint32_t offset = 0; offset != totalFrames;) {
        if (stop.stop_requested()) throw std::runtime_error("WAVE write cancelled");
        const auto frames = std::min<std::uint32_t>(4096, totalFrames - offset);
        out.write(samples.data() + static_cast<std::size_t>(offset) * channels, frames);
        offset += frames;
    }
    out.close();
    auto hash = media::blake3File(temporary, stop);
    if (!hash || stop.stop_requested()) throw std::runtime_error("cannot hash the Foundry WAVE");
    const auto bytes = std::filesystem::file_size(temporary);
    if (bytes > waveStorageBytes(samples.size())) throw std::runtime_error("Foundry WAVE exceeded its storage allowance");
    const auto published = media::publishFile(temporary, destination, {}, media::PublishPolicy::AtomicOnly);
    if (published.status != media::PublishStatus::published)
        throw std::runtime_error("cannot publish the Foundry WAVE: " + published.error);
    return {bytes, std::move(hash.hex)};
}

} // namespace adi::foundry
