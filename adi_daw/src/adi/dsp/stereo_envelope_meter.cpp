// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/dsp/stereo_envelope_meter.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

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
    if (s.sampleRate >= static_cast<double>(std::numeric_limits<std::int64_t>::max()) * .5) return false;
    peakDecay_ = decay;
    powerStep_ = powerStep;
    coincidenceStep_ = coincidenceStep;
    floor_ = s.coincidenceFloor;
    midSide_ = s.midSide;
    drStep_ = -std::expm1(-interval / .4);
    floatStep_ = -std::expm1(-interval / .7);
    holdSamples_ = static_cast<std::int64_t>(2. * s.sampleRate);
    prepared_ = true;
    reset();
    return true;
}

void StereoEnvelopeMeter::reset() noexcept {
    lanes_ = {};
    balance_ = coincidence_ = 0;
}

bool StereoEnvelopeMeter::process(std::span<const float> left, std::span<const float> right) noexcept {
    if (!prepared_ || left.size() != right.size()) return false;
    auto lanes = lanes_;
    double coincidence = coincidence_, balance = balance_;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const double l = left[i], r = right[i];
        if (!std::isfinite(l) || !std::isfinite(r)) return false;
        const double absL = std::abs(l), absR = std::abs(r);
        const double larger = std::max(absL, absR), smaller = std::min(absL, absR);
        const double sign = smaller > floor_ ? ((l < 0) == (r < 0) ? 1. : -1.) : 0.;
        coincidence += coincidenceStep_ * (sign - coincidence);
        const double offset = larger > floor_ ? std::clamp((absR - absL) / larger * (4. / 3.), -1., 1.) : 0.;
        balance += coincidenceStep_ * (offset - balance);
        const std::array amplitudes = midSide_ ? std::array{.5 * std::abs(l + r), .5 * std::abs(l - r)}
                                              : std::array{absL, absR};
        for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
            auto &m = lanes[lane];
            const double x = amplitudes[lane];
            m.maximum = std::max(m.maximum, x);
            m.peak = std::max(x, m.peak * peakDecay_);
            m.power += powerStep_ * (x * x - m.power);
            m.floatingPeak += floatStep_ * (m.peak - m.floatingPeak);
            const double ratio = m.peak > floor_ ? std::min(.5, m.power / (m.peak * m.peak)) : .5;
            m.ratio += drStep_ * (ratio - m.ratio);
            if (m.peak >= m.heldPeak) { m.heldPeak = m.peak; m.peakWait = holdSamples_; }
            else if (m.peakWait > 0) --m.peakWait;
            else m.heldPeak = std::max(m.peak, m.heldPeak * peakDecay_);
            if (m.power >= m.heldPower) { m.heldPower = m.power; m.rmsWait = holdSamples_; }
            else if (m.rmsWait > 0) --m.rmsWait;
            else m.heldPower = std::max(m.power, m.heldPower * (1. - powerStep_));
        }
    }
    lanes_ = lanes;
    coincidence_ = coincidence;
    balance_ = balance;
    return true;
}

StereoEnvelopeMeter::Reading StereoEnvelopeMeter::reading() const noexcept {
    Reading out;
    out.signCoincidence = coincidence_;
    out.balance = balance_;
    for (std::size_t i = 0; i < lanes_.size(); ++i) {
        const auto &m = lanes_[i];
        out.peak[i] = m.peak;
        out.sineReferencedRms[i] = std::sqrt(2. * m.power);
        out.maximumPeak[i] = m.maximum;
        out.peakHold[i] = m.heldPeak;
        out.rmsHold[i] = std::sqrt(2. * m.heldPower);
        out.floatingPeak[i] = m.floatingPeak;
        out.dynamicDb[i] = -10. * std::log10(std::max(2. * m.ratio, 1.e-30));
    }
    return out;
}
} // namespace adi::dsp
