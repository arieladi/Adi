// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/dsp/stereo_envelope_meter.hpp"
#include <algorithm>
#include <cmath>

namespace adi::dsp {
namespace {
bool positiveFinite(double value) noexcept { return std::isfinite(value) && value > 0; }
}

bool StereoEnvelopeMeter::prepare(const Settings &s) noexcept {
    if (!positiveFinite(s.sampleRate) || !positiveFinite(s.peakDecaySeconds) ||
        !positiveFinite(s.meanSquareSeconds) || !positiveFinite(s.coincidenceSeconds) ||
        !std::isfinite(s.coincidenceFloor) || s.coincidenceFloor < 0)
        return false;
    const double interval = 1.0 / s.sampleRate;
    const double decay = std::exp(-interval / s.peakDecaySeconds);
    const double powerStep = -std::expm1(-interval / s.meanSquareSeconds);
    const double coincidenceStep = -std::expm1(-interval / s.coincidenceSeconds);
    if (!std::isfinite(interval) || !(decay < 1) || !(powerStep > 0) || !(coincidenceStep > 0))
        return false;
    peakDecay_ = decay;
    powerStep_ = powerStep;
    coincidenceStep_ = coincidenceStep;
    floor_ = s.coincidenceFloor;
    prepared_ = true;
    reset();
    return true;
}

void StereoEnvelopeMeter::reset() noexcept {
    peak_ = {};
    power_ = {};
    coincidence_ = 0;
}

bool StereoEnvelopeMeter::process(std::span<const float> left, std::span<const float> right) noexcept {
    if (!prepared_ || left.size() != right.size()) return false;
    auto peak = peak_;
    auto power = power_;
    double coincidence = coincidence_;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const double l = left[i], r = right[i];
        if (!std::isfinite(l) || !std::isfinite(r)) return false;
        const double absL = std::abs(l), absR = std::abs(r);
        peak[0] = std::max(absL, peak[0] * peakDecay_);
        peak[1] = std::max(absR, peak[1] * peakDecay_);
        power[0] += powerStep_ * (l * l - power[0]);
        power[1] += powerStep_ * (r * r - power[1]);
        double target = 0;
        if (std::min(absL, absR) > floor_) target = (l < 0) == (r < 0) ? 1 : -1;
        coincidence += coincidenceStep_ * (target - coincidence);
    }
    peak_ = peak;
    power_ = power;
    coincidence_ = coincidence;
    return true;
}

StereoEnvelopeMeter::Reading StereoEnvelopeMeter::reading() const noexcept {
    return {peak_, {std::sqrt(2 * power_[0]), std::sqrt(2 * power_[1])}, coincidence_};
}

} // namespace adi::dsp
