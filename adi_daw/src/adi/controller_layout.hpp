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
} // namespace adi
