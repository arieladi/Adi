// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <array>
#include <span>
#include <cstdint>

namespace adi::dsp {

// Passive, unweighted analysis of contiguous stereo samples. One owner supplies new
// samples exactly once and may read the most recent result at any display cadence.
class StereoEnvelopeMeter {
  public:
    struct Settings {
        double sampleRate;
        double peakDecaySeconds;       // amplitude time constant after a peak
        double meanSquareSeconds;      // power integration time constant
        double coincidenceSeconds;     // time constant of signed coincidence
        double coincidenceFloor;       // linear magnitude, applied to both channels
        bool midSide = false;
    };

    struct Reading {
        std::array<double, 2> peak{};
        std::array<double, 2> sineReferencedRms{};
        double signCoincidence = 0, balance = 0;
        std::array<double, 2> maximumPeak{}, peakHold{}, rmsHold{}, floatingPeak{};
        std::array<double, 2> dynamicDb{};
        bool operator==(const Reading &) const = default;
    };

    // Starts a fresh stream. Invalid settings preserve the current stream.
    bool prepare(const Settings &) noexcept;
    // Clear history after a source discontinuity, keeping the configuration.
    void reset() noexcept;
    // Empty spans are a no-op. Invalid sizes or non-finite samples leave history intact.
    bool process(std::span<const float> left, std::span<const float> right) noexcept;
    Reading reading() const noexcept;

  private:
    struct Lane {
        double peak = 0, power = 0, maximum = 0, heldPeak = 0, heldPower = 0, floatingPeak = 0, ratio = .5;
        std::int64_t peakWait = 0, rmsWait = 0;
    };
    bool prepared_ = false, midSide_ = false;
    double peakDecay_ = 0, powerStep_ = 0, coincidenceStep_ = 0, floor_ = 0, drStep_ = 0, floatStep_ = 0;
    std::int64_t holdSamples_ = 0;
    std::array<Lane, 2> lanes_{};
    double coincidence_ = 0, balance_ = 0;
};

} // namespace adi::dsp
