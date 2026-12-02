// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/launch_quantization.hpp"
#include "adi/textproj.hpp"
#include <cmath>
#include <cstdint>
#include <optional>
namespace adi {
class Store;
enum class MetronomeSound : std::uint8_t { Classic, Wood, Bell };
inline constexpr auto kMetronomeEighthNoteTicks = textproj::kWhole / 8;
inline constexpr double kMetronomeMinLevelDb = -70.0;
inline constexpr double kMetronomeMaxLevelDb = 12.0;
[[nodiscard]] constexpr bool validMetronomeLevelDb(double levelDb) noexcept {
    return levelDb >= kMetronomeMinLevelDb && levelDb <= kMetronomeMaxLevelDb;
}
/// The click's gain at a level. The floor is silence, -inf (ADR-0278 d12), not 70 dB down.
[[nodiscard]] inline double metronomeLevelGain(double levelDb) noexcept {
    return levelDb <= kMetronomeMinLevelDb ? 0. : std::pow(10., levelDb / 20.);
}
[[nodiscard]] constexpr bool metronomeEighthNotesFit(std::int64_t barTicks) noexcept {
    return barTicks > 0 && barTicks % kMetronomeEighthNoteTicks == 0;
}
struct MetronomeOptions {
    bool recordingOnly = false;
    bool eighthNotes = false;
    MetronomeSound sound = MetronomeSound::Classic;
    double levelDb = 0.0;
    friend bool operator==(const MetronomeOptions&, const MetronomeOptions&) = default;
};
/// Saved transport settings in session_state. The shared loop and punch brace is undoable.
struct TransportSettings {
    bool metronome=false,loopEnabled=false,hasLoop=false; // a saved brace or an explicit Loop switch
    std::int64_t loopStartTicks=0,loopEndTicks=92252160; // four 4/4 bars
    std::int32_t countInBars = 0;               // none, 1, 2 or 4; applies only to a record start
    std::optional<std::int64_t> songStartTicks; // absent: insert marker/time selection
    bool punchIn=false,punchOut=false;         // the loop brace's start and end, independent of Loop
    MetronomeOptions metronomeOptions;
    std::optional<LaunchQuantization> launchQuantization = std::nullopt;
    bool followActionsEnabled = true;
    friend bool operator==(const TransportSettings&,const TransportSettings&)=default;
};
TransportSettings readTransportSettings(const Store&);
}
