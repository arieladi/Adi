// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include <map>

namespace adi {
enum class AutoFadeLaw { EqualPower, EqualGain };

struct AutoFadeSettings {
    bool fadeIn = false, fadeOut = false, crossfade = false;
    double inMilliseconds = 5.0, outMilliseconds = 5.0;
    AutoFadeLaw law = AutoFadeLaw::EqualPower;

    [[nodiscard]] bool enabled() const noexcept { return fadeIn || fadeOut || crossfade; }
    bool operator==(const AutoFadeSettings &) const = default;
};

struct AutoFadeConfiguration {
    AutoFadeSettings project;
    std::map<std::int64_t, AutoFadeSettings> tracks;

    [[nodiscard]] const AutoFadeSettings &forTrack(std::int64_t track) const noexcept {
        const auto found = tracks.find(track);
        return found == tracks.end() ? project : found->second;
    }
};

/// A project or track setting affects Arrangement playback, with no fade data written on clips.
/// An absent track override inherits the project setting. Old files have all switches off.
[[nodiscard]] AutoFadeConfiguration readAutoFades(const Store &);
[[nodiscard]] OpRequest setAutoFades(std::optional<std::int64_t> track, std::optional<AutoFadeSettings>);
[[nodiscard]] std::span<const OpDescriptor> autoFadeOps();
} // namespace adi
