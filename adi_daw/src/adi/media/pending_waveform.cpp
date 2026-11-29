// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/media/pending_waveform.hpp"
#include "adi/audio/decode.hpp"
#include "adi/audio/io_audit.hpp"
#include <limits>
#include <stdexcept>
#include <utility>

namespace adi::media {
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
    if (!reader) return {};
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
    auto reader = openWave(pending.path, pending.revision, error);
    if (reader && (reader->frames() != pending.frames || reader->sampleRate() != pending.sampleRate ||
                   reader->channels() != pending.channels || reader->format() != pending.format)) {
        error = std::make_error_code(std::errc::state_not_recoverable);
        return {};
    }
    return reader;
}

FileRevisionDigest verifyPendingWaveform(const PendingWaveform& pending, std::stop_token stop) noexcept {
    return blake3FileAtRevision(pending.path, pending.revision, stop);
}
} // namespace adi::media
