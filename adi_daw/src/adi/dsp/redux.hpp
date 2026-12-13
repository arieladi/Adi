// SPDX-License-Identifier: MIT
// Original ADI implementation; no DeRez/Bespoke code is incorporated.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace adi::dsp {
// Parameters are owned by the audio thread (Pd delivers messages there).
class Redux {
  public:
    static constexpr double kRateMinHz = 20.0;
    static constexpr double kRateMaxActiveHz = 40000.0;
    static constexpr double kRateOffThreshold = 40500.0;
    static constexpr double kRateOffValue = 41000.0;
    static constexpr double kBitsMin = 1.0;
    static constexpr double kBitsMaxActive = 16.0;
    static constexpr double kBitsOffThreshold = 16.5;
    static constexpr double kBitsOffValue = 17.0;
    static constexpr double kCeilingLinear = 16.0; // +24 dBFS headroom ceiling
    // Fixed downsampler pipeline delay (2-sample Hermite history + 3-sample PolyBLEP4).
    static constexpr int kLatencySamples = 5;

    static bool isRateOff(double hz) noexcept {
        return !std::isfinite(hz) || hz > kRateOffThreshold;
    }
    static double activeRateHz(double hz) noexcept {
        return std::clamp(hz, kRateMinHz, kRateMaxActiveHz);
    }
    static bool isBitsOff(double bits) noexcept {
        return !std::isfinite(bits) || bits > kBitsOffThreshold;
    }
    static double activeBits(double bits) noexcept {
        return std::clamp(bits, kBitsMin, kBitsMaxActive);
    }

    int latency() const noexcept { return kLatencySamples; }
    void prepare(double sampleRate) noexcept;
    void setRate(double hz) noexcept;
    void setJitter(double percent) noexcept;
    void setBits(double bits) noexcept;
    void setShape(double percent) noexcept;
    void setPre(double enabled) noexcept;
    void setPost(double enabled) noexcept;
    void setOctave(double octaves) noexcept;
    void setDcShift(double enabled) noexcept;
    void setMix(double percent) noexcept;
    void process(const float *left, const float *right, float *outLeft, float *outRight,
                 std::size_t frames) noexcept;

  private:
    struct Ramp {
        double current = 0.0, target = 0.0, step = 0.0;
        std::size_t remaining = 0;
        void snap(double v) noexcept { current = target = v; step = 0.0; remaining = 0; }
        void retarget(double v, std::size_t samples, bool smooth) noexcept {
            if (v == target && (!smooth || remaining == 0)) return;
            target = v;
            if (!smooth || samples <= 1) {
                snap(v);
                return;
            }
            remaining = samples;
            step = (target - current) / static_cast<double>(samples);
        }
        double next() noexcept {
            if (remaining > 0) {
                if (--remaining == 0) current = target;
                else current += step;
            }
            return current;
        }
    };
    struct SvfStage {
        double ic1 = 0.0, ic2 = 0.0;
        double processLowpass(double x, double g, double k) noexcept;
        void reset() noexcept { ic1 = ic2 = 0.0; }
    };
    struct Lowpass6 {
        std::array<SvfStage, 3> stages{};
        double process(double x, double g) noexcept;
        void reset() noexcept {
            for (auto &s : stages) s.reset();
        }
    };
    struct Channel {
        Lowpass6 preFilter, postFilter;
        std::array<double, 6> hist{};
        std::array<double, 4> blep{};
        std::array<double, static_cast<std::size_t>(kLatencySamples)> dryDelay{};
        double held = 0.0;
    };

    std::array<Channel, 2> channels_{};
    double sampleRate_ = 48000.0;
    double remaining_ = 0.0;
    std::uint32_t random_ = 0x12345678u;
    bool processing_ = false;
    std::size_t rampSamples_ = 240;

    Ramp rateLogRamp_, rateWetRamp_, jitterRamp_, bitsRamp_, bitsWetRamp_;
    Ramp preRamp_, postRamp_, octaveRamp_, dcRamp_, mixRamp_;
    double shapeFrom_ = 0.0, shapeTo_ = 0.0, shapePending_ = 0.0, shapeFade_ = 1.0;
    bool initializedDefaults_ = false;

    void initDefaults() noexcept;
    double quantize(double input, double bitsVal, double shapeVal, double dcVal) const noexcept;
};
} // namespace adi::dsp
