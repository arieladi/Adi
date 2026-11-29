// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace adi::foundry {

enum class QualityRejection { None, InvalidAudio, Silence, Clipping, Click, DcOffset, NearDuplicate };

struct QualityFingerprint {
    std::array<float, 1024> waveform{};
    std::array<float, 16> envelope{};
    double audibleSeconds = 0;
};

struct QualityResult {
    QualityRejection rejection = QualityRejection::InvalidAudio;
    std::optional<QualityFingerprint> fingerprint;
    std::optional<std::size_t> duplicateOf; // Index into kept, in acceptance order.

    [[nodiscard]] explicit operator bool() const noexcept { return rejection == QualityRejection::None; }
};

[[nodiscard]] std::string_view qualityReason(QualityRejection) noexcept;

// Check an unquantized offline render before it can be written or admitted to
// the kept set. At most eight channels, eight seconds and 128 kept signatures.
[[nodiscard]] QualityResult assessOneShot(std::span<const float> interleaved, std::uint32_t sampleRate,
                                          std::uint16_t channels, std::span<const QualityFingerprint> kept = {});

} // namespace adi::foundry
