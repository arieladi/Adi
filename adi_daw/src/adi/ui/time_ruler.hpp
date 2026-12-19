// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace adi::ui {
inline constexpr std::array<const char *, 6> kTimeRulerFormats{
    "Time", "24 fps (Film)", "25 fps (PAL)", "30 fps", "29.97 fps (Drop Frame / NTSC-TV)", "29.97 fps (Non-Drop / NTSC)"};

inline std::string timeRulerText(double elapsed, int format, bool status = false) {
    const auto digits = [](std::int64_t n, std::size_t width = 2) {
        auto text = std::to_string(n);
        if (text.size() < width)
            text.insert(0, width - text.size(), '0');
        return text;
    };
    if (format > 0 && format <= 5) {
        const int nominal = format == 1 ? 24 : format == 2 ? 25 : 30;
        double rate = nominal;
        if (format >= 4)
            rate = 30000. / 1001.;
        // Live's Non-Drop ruler (18 December reading) applies the rate ratio twice at
        // the real-time marks. The point in the status bar uses the actual frame rate.
        if (format == 5 && !status)
            rate = 30000. / 1001. * (1000. / 1001.);
        auto frames = std::llround(elapsed * rate);
        if (format == 4) {
            // Live labels whole minutes at their first legal frame. Anchor each minute
            // before numbering frames so the nine short minutes do not accumulate drift.
            const auto minute = static_cast<std::int64_t>(elapsed / 60.);
            const auto inBlock = minute % 10;
            const auto first = (minute / 10) * 17982 + inBlock * 1798 + (inBlock == 0 ? 0 : 2);
            frames = first + std::llround(std::fmod(elapsed, 60.) * (inBlock == 0 ? 30. : rate));
            // Skip labels 00 and 01 at the start of each short minute.
            const auto within = frames % 17982;
            frames += 18 * (frames / 17982) + (within >= 2 ? 2 * ((within - 2) / 1798) : 0);
        }
        const auto seconds = frames / nominal;
        return digits(seconds / 3600) + ":" + digits(seconds / 60 % 60) + ":" +
               digits(seconds % 60) + ":" + digits(frames % nominal);
    }
    const auto ms = std::llround(elapsed * 1000.);
    return std::to_string(ms / 60000) + ":" + digits(ms / 1000 % 60) +
           (status ? ":" + digits(ms % 1000, 3) : "");
}
} // namespace adi::ui
