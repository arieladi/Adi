// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace adi {
enum class ControllerLayout : std::uint8_t { All, Black, White, Closest };
inline constexpr std::array<std::string_view, 4> kControllerLayouts{"all", "black", "white", "closest"};

inline std::optional<ControllerLayout> controllerLayout(std::string_view key) noexcept {
    for (std::size_t i = 0; i < kControllerLayouts.size(); ++i)
        if (key == kControllerLayouts[i]) return static_cast<ControllerLayout>(i);
    return {};
}

// SC-242. Keep the pinned source key separate from the destination tuning degree.
struct CustomControllerLayout {
    std::int64_t key = 60, octave = 2, pitchClass = 0;
    ControllerLayout mapTo = ControllerLayout::All;
    std::int64_t skipEvery = 1, octaveEvery = 12;
    bool following = false;
    bool operator==(const CustomControllerLayout&) const = default;

    // The octave list was measured separately for each tuning.
    static int firstOctave(int edo) noexcept { return edo == 7 ? -7 : 0; }
    static int lastOctave(int edo) noexcept { return edo == 7 ? 12 : 6; }
    static int maxInterval(int edo) noexcept { return edo < 12 ? 12 : edo; }
    bool fits(int edo) const noexcept {
        return (edo == 7 || edo == 19) && key >= 0 && key <= 127 &&
               octave >= firstOctave(edo) && octave <= lastOctave(edo) && pitchClass >= 0 && pitchClass < edo &&
               (mapTo == ControllerLayout::All || mapTo == ControllerLayout::Black || mapTo == ControllerLayout::White) &&
               skipEvery >= 1 && skipEvery < edo && octaveEvery >= 1 && octaveEvery <= maxInterval(edo);
    }
};
} // namespace adi
