// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
namespace adi::dsp {
class Shifter {
public:
    enum Param { Mode, Coarse, Fine, Spread, Wide, Window, Delay, DelaySync, DelayRate,
        DelayBeats, Feedback, Tone, LfoShape, Duty, StereoMode, Phase, Spin, Width,
        LfoSync, Offset, LfoRate, LfoBeats, LfoAmount, EnvOn, Attack, Release,
        EnvAmount, DriveOn, Drive, Mix, MidiMode, Glide, BendRange, Count };
    struct Range { double low,high,initial; };
    static constexpr double kFreqMaxHz = 5000.0;
    static constexpr double kFreqKneeHz = 10.0;
    static constexpr double kFreqCurveBase = 501.0; // kFreqKneeHz * (501 - 1) == 5000 Hz
    static constexpr double kRingMinHz = 10.0;
    static constexpr double kRingMaxHz = 5000.0;
    static constexpr double kFineMaxHz = 500.0;

    static constexpr Range ranges[Count]={
        {0, 2, 0},
        {-24, 24, 0},
        {-50, 50, 0},
        {0, 100, 0},
        {0, 1, 0},
        {10, 350, 80},   // Window, ms: Live 12 range and default
        {0, 1, 0},
        {0, 1, 0},
        {1, 1000, 250},  // Unsynced delay time, ms (monotonic)
        {0.0625, 8, 1},
        {0, 95, 0},
        {20, 20000, 10000},
        {0, 9, 0},
        {1, 99, 50},
        {0, 2, 0},
        {0, 360, 0},
        {0, 20, 0},
        {0, 100, 0},
        {0, 1, 0},
        {0, 360, 0},
        {0.01, 40, 1},
        {0.0625, 16, 1},
        {0, 24, 0},
        {0, 1, 0},
        {0.1, 1000, 10},
        {1, 5000, 100},
        {-24, 24, 0},
        {0, 1, 0},
        {0, 36, 0},
        {0, 100, 100},
        {0, 1, 0},
        {0, 2000, 0},
        {0, 24, 2},
    };
    /// Mode 1 (Freq) Coarse [-24..+24] -> curved symmetric [-5000..+5000] Hz.
    static double freqCoarseHz(double coarse) noexcept {
        const double t = std::clamp(coarse / 24.0, -1.0, 1.0);
        return std::copysign(kFreqKneeHz * (std::pow(kFreqCurveBase, std::abs(t)) - 1.0), t);
    }
    static double freqCoarseFromHz(double hz) noexcept {
        const double clamped = std::clamp(hz, -kFreqMaxHz, kFreqMaxHz);
        return std::copysign(24.0 * std::log(1.0 + std::abs(clamped) / kFreqKneeHz) /
                                 std::log(kFreqCurveBase),
                             clamped);
    }
    /// Mode 2 (Ring) Coarse [-24..+24] -> log [10..5000] Hz.
    static double ringCoarseHz(double coarse) noexcept {
        const double u = std::clamp((coarse + 24.0) / 48.0, 0.0, 1.0);
        return kRingMinHz * std::pow(kRingMaxHz / kRingMinHz, u);
    }
    static double ringCoarseFromHz(double hz) noexcept {
        const double clamped = std::clamp(hz, kRingMinHz, kRingMaxHz);
        return -24.0 + 48.0 * std::log(clamped / kRingMinHz) / std::log(kRingMaxHz / kRingMinHz);
    }
    /// Mode 1 & 2 Fine [-50..+50] -> linear [-500..+500] Hz.
    static double fineHz(double fine) noexcept {
        return std::clamp(fine, -50.0, 50.0) * (kFineMaxHz / 50.0);
    }
    static double fineFromHz(double hz) noexcept {
        return std::clamp(hz / (kFineMaxHz / 50.0), -50.0, 50.0);
    }
    /// Mode 1 & 2 LFO Amount [0..24] -> curved [0..5000] Hz.
    static double freqLfoAmountHz(double amount) noexcept {
        const double u = std::clamp(amount / 24.0, 0.0, 1.0);
        return kFreqKneeHz * (std::pow(kFreqCurveBase, u) - 1.0);
    }
    static double freqLfoAmountFromHz(double hz) noexcept {
        const double clamped = std::clamp(hz, 0.0, kFreqMaxHz);
        return 24.0 * std::log(1.0 + clamped / kFreqKneeHz) / std::log(kFreqCurveBase);
    }
    /// Mode 1 & 2 Env Amount [-24..+24] -> curved symmetric [-5000..+5000] Hz.
    static double freqEnvAmountHz(double amount) noexcept { return freqCoarseHz(amount); }
    static double freqEnvAmountFromHz(double hz) noexcept { return freqCoarseFromHz(hz); }

    Shifter(); ~Shifter();
    Shifter(const Shifter&)=delete; Shifter& operator=(const Shifter&)=delete;
    void prepare(double rate);
    void set(Param parameter,double value) noexcept;
    void tempo(double bpm) noexcept;
    void note(double midiNote,double velocity) noexcept;
    void bend(double normalized) noexcept;
    int latency() const noexcept;
    void process(const float* l,const float* r,float* ol,float* orr,std::size_t n) noexcept;
private:
    struct State; std::unique_ptr<State> state_;
};
}
