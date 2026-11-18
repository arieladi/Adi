// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>

namespace adi::ui::design {
// Six shared roles from the approved language sheet. Track identity and meter
// signal colours belong to their own domains and are independent of the theme.
enum class Theme { Dark, MixDark, MidGrey, Light };
enum class Density { Compact, Open };

struct Appearance {
    Theme theme = Theme::Dark;
    Density density = Density::Compact;
    constexpr bool operator==(const Appearance&) const = default;
};

struct Palette {
    std::uint32_t win, panel, ctl, text, acc, val;
};

constexpr Palette palette(Theme theme) noexcept {
    switch (theme) {
        case Theme::MixDark: return {0xff131316, 0xff202027, 0xff30303a, 0xffd9d9de, 0xffffb13b, 0xff5ec8ff};
        case Theme::MidGrey: return {0xff7d7d7d, 0xff8e8e8e, 0xffa5a5a5, 0xff111111, 0xffffb532, 0xff62d0f3};
        case Theme::Light:   return {0xffe9e9e9, 0xfff6f6f6, 0xffffffff, 0xff1c1c1c, 0xffff9d1c, 0xff1fa3d1};
        case Theme::Dark:    break;
    }
    return {0xff1b1b1b, 0xff2b2b2b, 0xff3d3d3d, 0xffdcdcdc, 0xffffad3b, 0xff4fc3ea};
}

// Logical points at 100% zoom. The panel sizes are the example Compressor's
// reference footprint; a host remains free to lay a panel out responsively.
struct Metrics {
    int panelWidth, panelHeight, graphToDialCentre, dialRadius;
    float labelSize;
    int keyWidth, listenWidth, pillHeight, pillBottomOffset;
};

constexpr Metrics metrics(Density density) noexcept {
    if (density == Density::Open) return {316, 290, 34, 16, 11.f, 92, 52, 19, 30};
    return {270, 236, 24, 11, 9.5f, 80, 44, 16, 24};
}
} // namespace adi::ui::design
