// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "control_fade.hpp"
#include "surge_auto_filters.hpp"
#include "surge_eq_coefficients.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
namespace adi::dsp {
class AutoFilterPath {
  public:
    enum Param {
        Type,
        Slope,
        Frequency,
        Resonance,
        Morph,
        Control,
        Pitch,
        Formant,
        Circuit,
        Drive,
        LfoAmount,
        LfoRate,
        LfoMode,
        LfoBeats,
        LfoWave,
        LfoShape,
        StereoMode,
        Phase,
        Spin,
        PhaseOffset,
        Quantize,
        Steps,
        LfoSH,
        Envelope,
        Attack,
        Hold,
        Release,
        EnvSH,
        EnvBeats,
        Clip,
        Output,
        Mix,
        External,
        SCMix,
        SCGain,
        SCListen,
        SCFilter,
        SCType,
        SCFrequency,
        SCQ,
        SCFilterGain,
        SCMono,
        LowCut,
        Count
    };
    // The last two values are only addressed by v1 Morph automation.
    enum SlopeChoice { Twelve, TwentyFour, LegacySix, LegacyFortyEight };
    enum Filter { LP, HP, BP, Notch, MorphFilter, DJ, Comb, Resampling, NotchLP, Vowel, LowHigh };
    void prepare(double);
    void set(Param, double) noexcept;
    void tempo(double) noexcept;
    int latency() const noexcept { return 0; }
    void process(const float *, const float *, float *, float *, std::size_t,
                 const float *scLeft = nullptr, const float *scRight = nullptr) noexcept;

  protected:
    void beginTransition(const AutoFilterPath& old) noexcept {
        for (auto& lane : lane_) {
            if (p_[Type] == double(Comb) && old.p_[Type] != double(Comb)) lane.combFade = 0;
            if (target_[SCFrequency] != old.target_[SCFrequency] || p_[SCType] != old.p_[SCType])
                lane.sc1 = lane.sc2 = 0;
        }
        p_[Morph] = target_[Morph];
        p_[Pitch] = target_[Pitch];
        p_[SCFrequency] = target_[SCFrequency];
    }

  private:
    struct FilterState {
        std::array<surge_auto::SVF, 4> svf;
        std::array<surge_auto::K35, 4> k35Low, k35High;
        std::array<surge_auto::Ladder, 2> ladder;
        double feedback = 0, onePole = 0, onePoleBand = 0;
        void settle() noexcept;
    };
    struct Lane : FilterState {
        FilterState lowCut;
        std::vector<double> comb;
        std::size_t write = 0;
        double combFade = 1, phase = 0, env = 0, envHeld = 0, holdPeak = 0, holdSamples = 0, quantLfo = 0,
               randomSmooth = 0, lastLfoSlot = -1, lastEnvSlot = -1, holdPhase = 1, held = 0,
               sc1 = 0, sc2 = 0;
    };
    std::array<Lane, 2> lane_;
    // Live 12.4's Auto Filter default (DEV-22): LP, 24 dB, 10 kHz, no resonance,
    // Clean; envelope 1 ms / 250 ms; sidechain EQ at 200 Hz.
    std::array<double, Count> target_{0,   1, 10000, 0,  0,   0,    0,         0, 0, 0,   0,
                                      1,   0, 1,     0,  50,  0,    0,         0, 0, 0,   8,
                                      .25, 0, 1,     0,  250, 0,    .25,       0, 0, 100, 0,
                                      100, 0, 0,     0,  4,   200,  .70710678, 0, 1, 120},
        p_ = target_;
    double rate_ = 48000, bpm_ = 120, smooth_ = 0, beats_ = 0;
    /// Samples since prepare: the vendored filter states are settled on
    /// every 64th, a grid of absolute positions, so where the host cuts its
    /// blocks never changes a sample.
    std::uint64_t clock_ = 0;
    void settle() noexcept;
    static double random(std::uint64_t) noexcept;
    double lfo(Lane &, std::size_t) noexcept;
    double filter(Lane &, double, double, double) noexcept;
    double filterSection(FilterState &, double, double, int, int) const noexcept;
};
class AutoFilter : public ControlFade<AutoFilterPath> {};
} // namespace adi::dsp
