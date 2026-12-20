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

    // The limits have only been measured for 19-EDO.
    bool fits19Edo() const noexcept {
        return key >= 0 && key <= 127 && octave >= 0 && octave <= 6 && pitchClass >= 0 && pitchClass < 19 &&
               (mapTo == ControllerLayout::All || mapTo == ControllerLayout::Black || mapTo == ControllerLayout::White) &&
               skipEvery >= 1 && skipEvery <= 18 && octaveEvery >= 1 && octaveEvery <= 19;
    }
};
} // namespace adi
