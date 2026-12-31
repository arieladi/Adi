// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/launch_quantization.hpp"
#include "adi/textproj.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
namespace adi {
class Store;
enum class MetronomeSound : std::uint8_t { Classic, Wood, Click };
enum class MetronomeRhythm : std::uint8_t { Auto, Bar, Half, HalfTriplet, Quarter, QuarterTriplet,
                                           Eighth, EighthTriplet, Sixteenth, SixteenthTriplet };
struct MetronomeDivision { const char *name; std::int64_t ticks; };
inline constexpr std::array<MetronomeDivision, 10> metronomeDivisions{{
    {"Auto", 0}, {"1 Bar", 0}, {"1/2", textproj::kWhole/2}, {"1/2T", textproj::kWhole/3},
    {"1/4", textproj::kWhole/4}, {"1/4T", textproj::kWhole/6}, {"1/8", textproj::kWhole/8},
    {"1/8T", textproj::kWhole/12}, {"1/16", textproj::kWhole/16}, {"1/16T", textproj::kWhole/24}}};
[[nodiscard]] constexpr bool metronomeRhythmFits(MetronomeRhythm rhythm, std::int64_t barTicks) noexcept {
    const auto ticks = metronomeDivisions[static_cast<std::size_t>(rhythm)].ticks;
    return ticks == 0 || barTicks % ticks == 0;
}
inline constexpr double kMetronomeMinLevelDb = -70.0;
inline constexpr double kMetronomeMaxLevelDb = 12.0;
[[nodiscard]] constexpr bool validMetronomeLevelDb(double levelDb) noexcept {
    return levelDb >= kMetronomeMinLevelDb && levelDb <= kMetronomeMaxLevelDb;
}
/// The click's gain at a level. The floor is silence, -inf (ADR-0278 d12), not 70 dB down.
[[nodiscard]] inline double metronomeLevelGain(double levelDb) noexcept {
    return levelDb <= kMetronomeMinLevelDb ? 0. : std::pow(10., levelDb / 20.);
}
struct MetronomeOptions {
    bool recordingOnly = false;
    MetronomeRhythm rhythm = MetronomeRhythm::Auto;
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
    std::int64_t songStartEpoch = 0;            // bumped by ephemeral transport.setSongStart
    bool punchIn=false,punchOut=false;         // the loop brace's start and end, independent of Loop
    MetronomeOptions metronomeOptions;
    std::optional<LaunchQuantization> launchQuantization = std::nullopt;
    bool followActionsEnabled = true;
    friend bool operator==(const TransportSettings&,const TransportSettings&)=default;
};
TransportSettings readTransportSettings(const Store&);
}
