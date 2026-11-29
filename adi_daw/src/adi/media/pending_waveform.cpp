// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/pending_waveform.hpp"
#include "adi/audio/pcm_stream.hpp"
#include "adi/audio/io_audit.hpp"
#include <algorithm>
#include <limits>
#include <vector>
#include <stdexcept>
#include <utility>

namespace adi::media {
struct PendingPcmPrefix {
    std::filesystem::path path;
    FileRevision revision;
    std::uint32_t sampleRate, channels;
    std::vector<float> samples;
};

namespace {
std::unique_ptr<audio::WavReader> openWave(const std::filesystem::path& path, const FileRevision& revision,
                                          std::error_code& error) {
    auto input = openReadStreamAtRevision(path, revision, error);
    if (!input) return {};
    try {
        auto reader = std::make_unique<audio::WavReader>(std::move(input));
        if (readFileRevision(path, error) != revision) {
            error = std::make_error_code(std::errc::state_not_recoverable);
            return {};
        }
        return reader;
    } catch (const std::ios_base::failure&) {
        error = std::make_error_code(std::errc::io_error);
    } catch (const std::runtime_error&) {
        error = std::make_error_code(std::errc::not_supported);
    }
    return {};
}
std::optional<PendingWaveform> capturePrefix(const std::filesystem::path& source, const FileRevision& revision,
                                              std::error_code& error, std::stop_token stop) {
    auto opened = audio::openCapturedPcmStream(source, revision, stop);
    if (!opened.ready()) {
        error = std::make_error_code(stop.stop_requested() ? std::errc::operation_canceled : std::errc::not_supported);
        return {};
    }
    const auto& info = opened.stream->info();
    if (info.channels > 2) {
        error = std::make_error_code(std::errc::not_supported);
        return {};
    }
    constexpr std::uint64_t maxFrames = 16384;
    constexpr std::uint64_t blockFrames = 4096;
    const auto limit = std::min(info.frames.value_or(maxFrames), maxFrames);
    auto prefix = std::make_shared<PendingPcmPrefix>(PendingPcmPrefix{
        source, revision, info.sampleRate, info.channels,
        std::vector<float>(static_cast<std::size_t>(limit * info.channels))});
    std::uint64_t frames = 0;
    while (frames < limit) {
        const auto count = std::min(limit - frames, blockFrames);
        const auto target = std::span(prefix->samples).subspan(static_cast<std::size_t>(frames * info.channels),
                                                               static_cast<std::size_t>(count * info.channels));
        const auto read = opened.stream->read(target, stop);
        if (read.status == audio::PcmReadStatus::End) break;
        if (read.status != audio::PcmReadStatus::Frames) {
            error = std::make_error_code(stop.stop_requested() ? std::errc::operation_canceled : std::errc::io_error);
            return {};
        }
        frames += read.frames;
    }
    if (stop.stop_requested() || !frames) {
        error = std::make_error_code(stop.stop_requested() ? std::errc::operation_canceled : std::errc::not_supported);
        return {};
    }
    prefix->samples.resize(static_cast<std::size_t>(frames * info.channels));
    error.clear();
    return PendingWaveform{source, revision, frames, info.sampleRate, static_cast<std::uint16_t>(info.channels),
                           audio::WavFormat::Float32, std::move(prefix)};
}
} // namespace

std::optional<PendingWaveform> capturePendingWaveform(const std::filesystem::path& source,
                                                     std::error_code& error, std::stop_token stop) {
    if (audio::onAudioThread) {
        error = std::make_error_code(std::errc::operation_not_permitted);
        return {};
    }
    if (stop.stop_requested()) {
        error = std::make_error_code(std::errc::operation_canceled);
        return {};
    }
    auto path = std::filesystem::canonical(source, error);
    if (error) return {};
    const auto revision = readFileRevision(path, error);
    if (!revision) return {};
    const auto reader = openWave(path, *revision, error);
    if (!reader) {
        if (error != std::errc::not_supported) return {};
        return capturePrefix(path, *revision, error, stop);
    }
    if (stop.stop_requested()) {
        error = std::make_error_code(std::errc::operation_canceled);
        return {};
    }
    if (!reader->frames() || reader->frames() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        reader->sampleRate() > audio::kMaxDecodeRate || reader->channels() > audio::kMaxDecodeChannels) {
        error = std::make_error_code(std::errc::not_supported);
        return {};
    }
    return PendingWaveform{std::move(path), *revision, reader->frames(), reader->sampleRate(), reader->channels(),
                           reader->format()};
}

std::unique_ptr<audio::WavReader> openPendingWaveform(const PendingWaveform& pending, std::error_code& error) {
    if (pending.decodedPrefix) {
        error = std::make_error_code(std::errc::not_supported);
        return {};
    }
    auto reader = openWave(pending.path, pending.revision, error);
    if (reader && (reader->frames() != pending.frames || reader->sampleRate() != pending.sampleRate ||
                   reader->channels() != pending.channels || reader->format() != pending.format)) {
        error = std::make_error_code(std::errc::state_not_recoverable);
        return {};
    }
    return reader;
}

bool currentPendingPcm(const PendingWaveform& pending) noexcept {
    const auto& prefix = pending.decodedPrefix;
    if (audio::onAudioThread || !prefix || !pending.channels || prefix->path != pending.path ||
        prefix->revision != pending.revision || prefix->sampleRate != pending.sampleRate ||
        prefix->channels != pending.channels || prefix->samples.size() / pending.channels != pending.frames)
        return false;
    std::error_code error;
    return readFileRevision(pending.path, error) == pending.revision;
}

bool readPendingPcm(const PendingWaveform& pending, std::uint64_t first, std::span<float> output) noexcept {
    if (!currentPendingPcm(pending) || first > pending.frames || output.size() % pending.channels != 0 ||
        output.size() / pending.channels > pending.frames - first) return false;
    const auto offset = static_cast<std::size_t>(first * pending.channels);
    std::copy_n(pending.decodedPrefix->samples.data() + offset, output.size(), output.data());
    return true;
}

FileRevisionDigest verifyPendingWaveform(const PendingWaveform& pending, std::stop_token stop) noexcept {
    return blake3FileAtRevision(pending.path, pending.revision, stop);
}
} // namespace adi::media
