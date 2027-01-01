// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <vector>
namespace adi::dsp {
// The card observes the existing split and gain computer without affecting audio.
struct MultibandMonitor {
    static_assert(std::atomic<float>::is_always_lock_free);
    std::array<std::atomic<float>, 3> level{}, gainChangeDb{};
};
// Ableton Live's Multiband Dynamics, rebuilt from measurements of Live 11.2.7
// (collab/mac/2026-10-03-multiband-dynamics-pd.md). Everything runs at twice the
// host rate between a polyphase IIR half-band upsampler and downsampler.
class MultibandDynamics {
  public:
    // Live's own parameter order (its LOM list without Device On), then the six
    // switches Live keeps in the set but does not automate.
    enum Param {
        LowMidCrossover,
        MidHighCrossover,
        SoftKnee,
        PeakMode,
        MasterOutput,
        Amount,
        TimeScaling,
        OutputGainLow,
        OutputGainMid,
        OutputGainHigh,
        InputGainLow,
        InputGainMid,
        InputGainHigh,
        ActiveLow,
        ActiveMid,
        ActiveHigh,
        AboveThresholdLow,
        AboveThresholdMid,
        AboveThresholdHigh,
        BelowThresholdLow,
        BelowThresholdMid,
        BelowThresholdHigh,
        AboveRatioLow,
        AboveRatioMid,
        AboveRatioHigh,
        BelowRatioLow,
        BelowRatioMid,
        BelowRatioHigh,
        AttackLow,
        AttackMid,
        AttackHigh,
        ReleaseLow,
        ReleaseMid,
        ReleaseHigh,
        SidechainOn,
        SidechainGain,
        SidechainMix,
        LowBandOn,
        HighBandOn,
        SoloLow,
        SoloMid,
        SoloHigh,
        SidechainListen,
        Count
    };
    // Units: Hz, 0/1, 0 = RMS 1 = Peak, dB, percent, percent of the set times,
    // dB, dB, 0/1, dB, dB, Live's ratio value, Live's ratio value, ms, ms,
    // 0/1, dB, percent, 0/1, 0/1, 0/1 x3, 0/1. A fresh Live device's values.
    static constexpr std::array<double, Count> kDefaults{
        120, 2500, 1, 0,   0,   100, 100, 0,   0,   0,   0,   0,   0, 1, 1,
        1,   -20,  -20, -20, -60, -60, -60, 0, 0,   0,   0,   0,   0, 50, 10,
        5,   300,  200, 100, 0,   0,   100, 1, 1,   0,   0,   0,   0};

    MultibandDynamics();
    void attachMonitor(MultibandMonitor *monitor) noexcept { monitor_ = monitor; }
    void prepare(double sampleRate);
    void reset() noexcept;
    // For the host's device On switch, which Live handles outside the device
    // (devsw_sine at 44.1, 48 and 96 kHz, devsw_dc_short, auto_devon_*). A switch
    // crossfades from its own sample over 1 ms in whole samples (44, 48, 96):
    // out = g*wet + (1 - g)*dry in float, g = 0.5*(1 + cos(pi*k/length)) rounded to
    // float towards Off, 1 minus that towards On (an ulp or two off Live on a fifth of
    // the fade samples). The device runs through a fade; after a fade to Off it is not
    // processed at all (its state freezes) and the output is the dry input. A switch
    // that comes during a fade waits for its end, then the fade back starts at once.
    // Switching On after at least one skipped sample, call this before the next
    // process(): it puts the detectors back to their start and clears the crossover
    // filters but keeps the 2x resampler state (exact on a sine after 1 s off; keeping
    // the detectors or clearing the resampler is not). With no sample skipped there is
    // no call (devsw_dc_short is back fully compressed at once).
    void resumeAfterBypass() noexcept;
    void set(Param, double) noexcept;
    [[nodiscard]] double get(Param p) const noexcept { return value_[p]; }
    [[nodiscard]] int latency() const noexcept { return 0; }
    void process(const float *inL, const float *inR, float *outL, float *outR, std::size_t n,
                 const float *scL = nullptr, const float *scR = nullptr) noexcept;

    // The pieces, public so the tests can hold each one against Live's numbers.
    // HIIR-style first-order allpass chain: y = (x - y1) * a + x1, in float.
    struct AllpassChain {
        std::array<float, 4> c{}, x{}, y{};
        float step(float v) noexcept;
    };
    struct HalfbandUp {
        AllpassChain even, odd;
        void step(float in, float &first, float &second) noexcept;
    };
    struct HalfbandDown {
        AllpassChain even, odd;
        float held = 0;
        float step(float first, float second) noexcept;
    };
    // Direct form I uses the original float order through 200 kHz internal.
    // Higher rates need double precision to resolve the lowest splits.
    struct Biquad {
        enum class Kind { LowPass, HighPass, AllPass };
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        bool wide = false;
        double db0 = 1, db1 = 0, db2 = 0, da1 = 0, da2 = 0, dx1 = 0, dx2 = 0, dy1 = 0, dy2 = 0;
        void design(float frequency, float rate, Kind kind) noexcept;
        float step(float v) noexcept;
        void clear() noexcept { x1 = x2 = y1 = y2 = 0; dx1 = dx2 = dy1 = dy2 = 0; }
    };
    struct Lr4 {
        std::array<Biquad, 2> stage;
        void design(float frequency, float rate, bool high) noexcept;
        float step(float v) noexcept { return stage[1].step(stage[0].step(v)); }
        void clear() noexcept;
    };
    struct BandSplit {
        Lr4 lowL, highL, lowOfHigh, highOfAllpass, lowH, highH;
        Biquad allpassOfLow, allpassL;
        float midGain = 1;
        // Live keeps a crossover as a float log10 and filters at 10^that.
        static float liveFrequency(double hz) noexcept;
        void design(double low, double high, double rate) noexcept;
        void clear() noexcept;
        // low/mid/high of one sample, for the current switch state
        void step(float v, bool lowOn, bool highOn, bool crossed, float &low, float &mid,
                  float &high) noexcept;
    };
    static const std::array<float, 8> kHalfbandCoefficients;
    // The gain computer runs in log2 units of amplitude, in float, with Live's own
    // approximations of log2 and 2^x (see the .cpp for how each was measured).
    // A threshold in dB becomes T * (1 / kDbPerOctave), in float: Live's factor is
    // 6.02, not 20*log10(2) = 6.0206.
    static constexpr float kDbPerOctave = 6.02f;
    static float fastLog2(float v) noexcept;
    static float fastExp2(float x) noexcept;
    // The amplitude Live reads off an RMS detector's mean square (its sqrt estimate).
    static float rmsAmplitude(float meanSquare) noexcept;
    // Dynamic gain in log2 units for a level in log2 units: thresholds in log2 units,
    // ratios already scaled by Amount, capped at 6 (64x, +36.12 dB).
    static float staticGainLog2(float level, float aboveThreshold, float aboveRatio,
                                float belowThreshold, float belowRatio, bool knee) noexcept;
    static double envelopeCoefficient(double ms, double rate) noexcept;
    // A gain knob in dB (band input and output gains, Master) as the factor Live applies.
    static float knobGain(double db) noexcept;

  private:
    // Live softens every parameter jump with a short S-curve (a triangle kernel,
    // two boxcars of ~2 ms); this is its causal twin.
    struct Smoother {
        double target = 0, out = 0, sum1 = 0, sum2 = 0;
        std::vector<double> ring1, ring2;
        std::size_t pos = 0, quiet = 0;
        bool active = false;
        void resize(std::size_t length);
        void jump(double v) noexcept;
        void retarget(double v) noexcept;
        double step() noexcept;
    };
    struct Detector {
        float env = 0.01f; // Live's starting level (see reset())
    };
    void derive() noexcept;
    void designFilters() noexcept;
    [[nodiscard]] bool smoothed(Param) const noexcept;

    std::array<double, Count> value_{};
    std::array<Smoother, Count> smooth_{};
    std::array<HalfbandUp, 2> up_{}, upSc_{};
    std::array<HalfbandDown, 2> down_{};
    std::array<BandSplit, 2> split_{}, splitSc_{};
    std::array<Detector, 3> detector_{};
    MultibandMonitor *monitor_ = nullptr;
    double rate_ = 48000, designedLow_ = -1, designedHigh_ = -1;
    std::size_t smoothing_ = 94, activeSmoothers_ = 0;
    int redesignCountdown_ = 0;
    // Switching S/C On moves the detector's trigger between the main input and the
    // sidechain mix along a smoothstep over 1.5 ms (see process()): the ramp's length
    // in samples, the samples it has run (== the length when settled), its float
    // position and step, and the state it is heading for.
    int sidechainRampLength_ = 72;
    int sidechainRamp_ = 72;
    float sidechainFade_ = 0, sidechainStep_ = 1.0f / 72.0f;
    bool sidechainOn_ = false;
    // derived, refreshed when a parameter moves
    std::array<float, 3> inGain_{}, outGain_{};
    std::array<float, 3> aboveT_{}, aboveR_{}, belowT_{}, belowR_{}; // T in log2 units
    std::array<float, 3> attack_{}, release_{};
    float master_ = 1, scGain_ = 1, scDry_ = 0, scWet_ = 1, scWetGain_ = 1;
};
} // namespace adi::dsp
