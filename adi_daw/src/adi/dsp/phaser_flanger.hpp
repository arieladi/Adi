// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
namespace adi::dsp {
class PhaserFlanger {
  public:
    enum Param {
        Mode,
        Notches,
        Center,
        Spread,
        Blend,
        Time,
        Sync,
        Rate,
        Beats,
        Wave,
        StereoMode,
        Phase,
        Spin,
        Duty,
        Lfo2Mix,
        Sync2,
        Rate2,
        Beats2,
        Amount,
        Feedback,
        Invert,
        EnvOn,
        EnvAmount,
        Attack,
        Release,
        SafeBassOn,
        SafeBass,
        Output,
        Warmth,
        Mix,
        LfoOffset,
        Count
    };
    void prepare(double);
    void set(Param, double) noexcept;
    void tempo(double) noexcept;
    void process(const float *, const float *, float *, float *, std::size_t) noexcept;

  private:
    struct Ramp {
        double current = 0, target = 0, step = 0;
        std::size_t left = 0;
        void snap(double v) noexcept { current = target = v; step = 0; left = 0; }
        void retarget(double v, std::size_t samples, bool smooth) noexcept {
            target = v;
            if (!smooth || samples == 0 || std::abs(v - current) <= 1e-12) {
                snap(v);
                return;
            }
            step = (v - current) / static_cast<double>(samples);
            left = samples;
        }
        double next() noexcept {
            if (left == 0)
                return current;
            if (--left == 0) {
                current = target;
                step = 0;
            } else {
                current += step;
            }
            return current;
        }
    };
    struct Lane {
        std::array<std::array<double, 2>, 42> ap{};
        std::array<std::array<double, 2>, 42> apPrev{};
        double phase = 0, phase2 = 0, env = 0, low = 0, warm = 0, feedback = 0, feedbackPrev = 0,
               randomFrom = 0, randomTo = 0, analog = 0, lastLfo = 0, heldLfo = 0;
        std::uint32_t random = 1;
        std::vector<float> ring;
    };
    void snapAll() noexcept;
    void startModeFade(int target) noexcept;
    void startNotchesFade(int target) noexcept;
    double runPhaser(std::array<std::array<double, 2>, 42> &ap, double &feedback, int stages,
                     double x, double fb, double center, double spread, double blend,
                     double mod) const noexcept;
    std::array<Lane, 2> lane_;
    // Live 12.4's Phaser-Flanger default (DEV-22, read from its default preset):
    // 2 notches at 400 Hz, Spread 35 %, LFO 0.149 Hz triangle at 75 %, duty 10 %,
    // envelope on (1 ms / 120 ms), Safe Bass 80 Hz, all wet.
    std::array<double, Count> p_{0, 2,   400, 35.15625, 0, 2.5, 0, 0.1486274302, 4, 1, 0, 0, 0, 10, 0,
                                 0, 0.5, 8,   75,       0, 0,   1, 0,            1, 120, 0, 80, 0, 0, 100, 0};
    double rate_ = 48000, bpm_ = 120;
    std::size_t write_ = 0, rampSamples_ = 240, timeRampSamples_ = 720;
    bool primed_ = false;
    Ramp centerLog_, spread_, blend_, time_, amount_, fb_, envAmt_, lfo2Mix_, duty_, phase_, spin_,
        lfoOffset_, safeBassOn_, safeBassLog_, gain_, warmth_, mix_;
    int wave_ = 0;
    bool spinMode_ = false;
    Ramp lfoFade_, spinWeight_;
    int modeFrom_ = 0, modeTo_ = 0, modePending_ = 0;
    double modeFade_ = 1;
    int notchesFrom_ = 2, notchesTo_ = 2, notchesPending_ = 2;
    double notchesFade_ = 1;
};
} // namespace adi::dsp
