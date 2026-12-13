// SPDX-License-Identifier: MIT
// Original ADI fractional-resampling decimator and companding quantizer.
#include "adi/dsp/redux.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace adi::dsp {
namespace {
constexpr double pi = std::numbers::pi;
// 6th-order Butterworth stage damping factors k = 1 / Q = 2 * cos((2m + 1) * pi / 12).
constexpr std::array<double, 3> kButterworth6K{
    1.9318516525781366,
    1.4142135623730951,
    0.5176380902050415,
};
// Standard mu-law compander max mu (Shape = 100%).
constexpr double kShapeMaxLogMu = 6.908755278982137; // ln(1001.0)

double clean(double x) noexcept { return std::abs(x) < 1e-25 ? 0.0 : x; }

double hermite(double ym1, double y0, double y1, double y2, double t) noexcept {
    const double c1 = 0.5 * (y1 - ym1);
    const double c2 = ym1 - 2.5 * y0 + 2.0 * y1 - 0.5 * y2;
    const double c3 = 0.5 * (y2 - ym1) + 1.5 * (y0 - y1);
    return ((c3 * t + c2) * t + c1) * t + y0;
}

double readHistory(const std::array<double, 6> &h, double delay) noexcept {
    // h[5] is current sample; delay in [1.0, 4.0] maps pos = 5 - delay in [1.0, 4.0].
    const double pos = std::clamp(5.0 - delay, 1.0, 3.999999999);
    const auto i0 = static_cast<std::size_t>(std::floor(pos));
    const double t = pos - static_cast<double>(i0);
    return hermite(h[i0 - 1], h[i0], h[i0 + 1], h[i0 + 2], t);
}

// Integrated 4-point cubic B-spline step kernel (PolyBLEP4) on s in [-2, +2].
double bspline4Cdf(double s) noexcept {
    if (s <= -2.0) return 0.0;
    if (s >= 2.0) return 1.0;
    if (s < -1.0) {
        const double u = s + 2.0;
        const double u2 = u * u;
        return (u2 * u2) / 24.0;
    }
    if (s < 0.0) {
        const double u = s + 1.0;
        const double u2 = u * u;
        return (1.0 + 4.0 * u + 6.0 * u2 + 4.0 * u2 * u - 3.0 * u2 * u2) / 24.0;
    }
    if (s < 1.0) {
        const double u = 1.0 - s;
        const double u2 = u * u;
        return 1.0 - (1.0 + 4.0 * u + 6.0 * u2 + 4.0 * u2 * u - 3.0 * u2 * u2) / 24.0;
    }
    const double u = 2.0 - s;
    const double u2 = u * u;
    return 1.0 - (u2 * u2) / 24.0;
}

double nextNoise(std::uint32_t &state) noexcept {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return 2.0 * static_cast<double>(state) / 4294967295.0 - 1.0;
}
} // namespace

double Redux::SvfStage::processLowpass(double x, double g, double k) noexcept {
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    const double a3 = g * a2;
    const double v3 = x - ic2;
    const double v1 = a1 * ic1 + a2 * v3;
    const double v2 = ic2 + a2 * ic1 + a3 * v3;
    ic1 = clean(2.0 * v1 - ic1);
    ic2 = clean(2.0 * v2 - ic2);
    return v2;
}

double Redux::Lowpass6::process(double x, double g) noexcept {
    double y = x;
    for (std::size_t i = 0; i < 3; ++i)
        y = stages[i].processLowpass(y, g, kButterworth6K[i]);
    return y;
}

void Redux::initDefaults() noexcept {
    if (initializedDefaults_) return;
    rateLogRamp_.snap(std::log(kRateMaxActiveHz));
    rateWetRamp_.snap(0.0); // Rate default: Off
    jitterRamp_.snap(0.0);
    bitsRamp_.snap(kBitsMaxActive);
    bitsWetRamp_.snap(0.0); // Bits default: Off
    shapeFrom_ = shapeTo_ = shapePending_ = 0.0;
    shapeFade_ = 1.0;
    preRamp_.snap(0.0);
    postRamp_.snap(0.0);
    octaveRamp_.snap(0.0);
    dcRamp_.snap(0.0);
    mixRamp_.snap(1.0);
    initializedDefaults_ = true;
}

void Redux::prepare(double sr) noexcept {
    initDefaults();
    sampleRate_ = std::isfinite(sr) && sr > 0.0 ? sr : 48000.0;
    channels_ = {};
    remaining_ = 0.0;
    random_ = 0x12345678u;
    processing_ = false;
    rampSamples_ = static_cast<std::size_t>(std::max<long>(1L, std::lround(sampleRate_ * 0.005)));
    rateLogRamp_.snap(rateLogRamp_.target);
    rateWetRamp_.snap(rateWetRamp_.target);
    jitterRamp_.snap(jitterRamp_.target);
    bitsRamp_.snap(bitsRamp_.target);
    bitsWetRamp_.snap(bitsWetRamp_.target);
    shapeFrom_ = shapeTo_ = shapePending_;
    shapeFade_ = 1.0;
    preRamp_.snap(preRamp_.target);
    postRamp_.snap(postRamp_.target);
    octaveRamp_.snap(octaveRamp_.target);
    dcRamp_.snap(dcRamp_.target);
    mixRamp_.snap(mixRamp_.target);
}

void Redux::setRate(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    if (isRateOff(v)) {
        rateWetRamp_.retarget(0.0, rampSamples_, processing_);
    } else {
        const double hz = activeRateHz(v);
        rateLogRamp_.retarget(std::log(hz), rampSamples_, processing_);
        rateWetRamp_.retarget(1.0, rampSamples_, processing_);
    }
}

void Redux::setJitter(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    jitterRamp_.retarget(std::clamp(v, 0.0, 100.0) / 100.0, rampSamples_, processing_);
}

void Redux::setBits(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    if (isBitsOff(v)) {
        bitsRamp_.retarget(kBitsMaxActive, rampSamples_, processing_);
        bitsWetRamp_.retarget(0.0, rampSamples_, processing_);
    } else {
        bitsRamp_.retarget(activeBits(v), rampSamples_, processing_);
        bitsWetRamp_.retarget(1.0, rampSamples_, processing_);
    }
}

void Redux::setShape(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    const double target = std::clamp(v, 0.0, 100.0) / 100.0;
    shapePending_ = target;
    if (!processing_) {
        shapeFrom_ = shapeTo_ = target;
        shapeFade_ = 1.0;
    } else if (shapeFade_ >= 1.0 && target != shapeTo_) {
        shapeFrom_ = shapeTo_;
        shapeTo_ = target;
        shapeFade_ = 0.0;
    }
}

void Redux::setPre(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    preRamp_.retarget(v >= 0.5 ? 1.0 : 0.0, rampSamples_, processing_);
}

void Redux::setPost(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    postRamp_.retarget(v >= 0.5 ? 1.0 : 0.0, rampSamples_, processing_);
}

void Redux::setOctave(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    octaveRamp_.retarget(std::clamp(v, -4.0, 4.0), rampSamples_, processing_);
}

void Redux::setDcShift(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    dcRamp_.retarget(v >= 0.5 ? 1.0 : 0.0, rampSamples_, processing_);
}

void Redux::setMix(double v) noexcept {
    initDefaults();
    if (!std::isfinite(v)) return;
    mixRamp_.retarget(std::clamp(v, 0.0, 100.0) / 100.0, rampSamples_, processing_);
}

double Redux::quantize(double input, double bitsVal, double shapeVal, double dcVal) const noexcept {
    const double clamped = std::clamp(input, -kCeilingLinear, kCeilingLinear);
    const bool useShape = shapeVal > 1e-6;
    const double logMuPlus1 = useShape ? kShapeMaxLogMu * shapeVal : 0.0;
    const double mu = useShape ? std::expm1(logMuPlus1) : 0.0;
    // Standard mu-law companding on [-1, 1] with continuous linear extension above 0 dBFS
    // so headroom signals up to +24 dBFS never trigger exponential mu-law expansion blow-ups.
    const double absClamped = std::abs(clamped);
    const double compressed = useShape
        ? std::copysign(absClamped <= 1.0
                            ? std::min(1.0, std::log1p(mu * absClamped) / logMuPlus1)
                            : absClamped,
                        clamped)
        : clamped;

    const double absComp = std::abs(compressed);
    const auto quantizeInt = [&](double b) noexcept -> double {
        const double step = std::exp2(1.0 - b);
        const double halfStep = 0.5 * step;
        // DC Shift off: symmetric mid-tread quantizer (silence and quiet noise
        // below half a step stay exact 0; bounded within [-1, 1] for |x| <= 1).
        // DC Shift on: mid-rise quantizer without a hard zero gate (2^b levels
        // in [-1, 1], bounded within [-1, 1] for |x| <= 1 and continuous across 0).
        const double qOff = std::round(compressed / step) * step;
        double qOn = (std::floor(compressed / step) + 0.5) * step;
        if (absComp <= 1.0 && qOn > 1.0 - halfStep)
            qOn = 1.0 - halfStep;
        else if (qOn > kCeilingLinear)
            qOn = kCeilingLinear - halfStep;
        const double q = qOff + (qOn - qOff) * dcVal;
        if (!useShape) return q;
        const double absQ = std::abs(q);
        return std::copysign(absQ <= 1.0
                                 ? std::min(1.0, std::expm1(absQ * logMuPlus1) / mu)
                                 : absQ,
                             q);
    };

    const double lower = std::floor(bitsVal);
    const double frac = bitsVal - lower;
    const double a = quantizeInt(lower);
    if (frac > 0.0) {
        return a + frac * (quantizeInt(std::min(kBitsMaxActive, lower + 1.0)) - a);
    }
    return a;
}

void Redux::process(const float *left, const float *right, float *outLeft, float *outRight,
                    std::size_t n) noexcept {
    initDefaults();
    if (n > 0) processing_ = true;

    const double maxCutoff = sampleRate_ * 0.48;
    const double piOverSr = pi / sampleRate_;
    const double shapeFadeStep = 1.0 / static_cast<double>(std::max<std::size_t>(1, rampSamples_));
    const auto sanitize = [](float v) noexcept -> double {
        return std::isfinite(v) ? std::clamp(static_cast<double>(v), -1e6, 1e6) : 0.0;
    };

    for (std::size_t i = 0; i < n; ++i) {
        const double rateHz = std::exp(rateLogRamp_.next());
        const double rateWet = rateWetRamp_.next();
        const double jitterVal = jitterRamp_.next();
        const double bitsVal = bitsRamp_.next();
        const double bitsWet = bitsWetRamp_.next();
        const double preVal = preRamp_.next();
        const double postVal = postRamp_.next();
        const double octaveVal = octaveRamp_.next();
        const double dcVal = dcRamp_.next();
        const double mixVal = mixRamp_.next();

        if (shapeFade_ < 1.0) {
            shapeFade_ = std::min(1.0, shapeFade_ + shapeFadeStep);
        } else if (shapePending_ != shapeTo_) {
            shapeFrom_ = shapeTo_;
            shapeTo_ = shapePending_;
            shapeFade_ = std::min(1.0, shapeFadeStep);
        }
        const double shapeBlend = shapeFade_;

        // Pd may recycle either inlet's signal vector for either outlet.
        // Capture both inputs before a crossed output overwrites one of them.
        const std::array<double, 2> rawIn{sanitize(left[i]), sanitize(right[i])};

        const double preCut = std::clamp(std::min(rateHz, sampleRate_) * 0.45, 10.0, maxCutoff);
        const double postCut = std::clamp(preCut * std::exp2(octaveVal), 10.0, maxCutoff);
        const double preG = std::tan(piOverSr * preCut);
        const double postG = std::tan(piOverSr * postCut);

        // Delay-align dry with the fixed 5-sample downsampler pipeline (2 Hermite + 3 PolyBLEP4)
        // and update Pre filters and fractional resampling history buffers for both channels.
        std::array<double, 2> dry{};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &ch = channels_[c];
            dry[c] = ch.dryDelay[0];
            for (std::size_t k = 0; k + 1 < static_cast<std::size_t>(kLatencySamples); ++k)
                ch.dryDelay[k] = ch.dryDelay[k + 1];
            ch.dryDelay[static_cast<std::size_t>(kLatencySamples - 1)] = rawIn[c];

            const double preFiltered = ch.preFilter.process(rawIn[c], preG);
            const double preOut = rawIn[c] + (preFiltered - rawIn[c]) * preVal;
            for (std::size_t k = 0; k < 5; ++k) ch.hist[k] = ch.hist[k + 1];
            ch.hist[5] = preOut;
        }

        // Shift PolyBLEP4 output pipelines and run the shared fractional resampling clock.
        std::array<double, 2> dsOut{};
        for (std::size_t c = 0; c < 2; ++c) {
            auto &ch = channels_[c];
            dsOut[c] = ch.blep[0];
            ch.blep[0] = ch.blep[1];
            ch.blep[1] = ch.blep[2];
            ch.blep[2] = ch.blep[3];
            ch.blep[3] = ch.held;
        }

        const double period = sampleRate_ / std::min(rateHz, sampleRate_);
        // Single shared clock and single RNG stream across channels: prevents unbounded
        // per-channel clock drift (mono becoming wide noise) while allowing subtle bounded
        // stereo phase jitter (+/-0.55 samples) on high-frequency aliasing as Live describes.
        while (remaining_ <= 0.0) {
            const double alpha = std::clamp(-remaining_, 0.0, 1.0);
            const double nCommon = nextNoise(random_);
            const double nStereo = nextNoise(random_);
            const double stereoOffset = 0.55 * jitterVal * nStereo;
            const std::array<double, 2> delays{
                2.0 + alpha + stereoOffset,
                2.0 + alpha - stereoOffset,
            };
            const double w0 = bspline4Cdf(alpha - 2.0);
            const double w1 = bspline4Cdf(alpha - 1.0);
            const double w2 = bspline4Cdf(alpha);
            const double w3 = bspline4Cdf(alpha + 1.0);
            for (std::size_t c = 0; c < 2; ++c) {
                auto &ch = channels_[c];
                const double sampled = readHistory(ch.hist, delays[c]);
                const double dh = sampled - ch.held;
                ch.held = sampled;
                ch.blep[0] += dh * w0;
                ch.blep[1] += dh * w1;
                ch.blep[2] += dh * w2;
                ch.blep[3] += dh * w3;
            }
            const double stepPeriod = std::max(1.0, period * (1.0 + 0.55 * jitterVal * nCommon));
            remaining_ += stepPeriod;
        }
        remaining_ -= 1.0;

        for (std::size_t c = 0; c < 2; ++c) {
            auto &ch = channels_[c];
            const double postFiltered = ch.postFilter.process(dsOut[c], postG);
            const double downAndPost = dsOut[c] + (postFiltered - dsOut[c]) * postVal;
            // When Rate is Off (rateWet == 0), downsampler, Jitter, Pre and Post bypass cleanly.
            const double afterRate = rateWet == 0.0
                ? dry[c]
                : dry[c] + (downAndPost - dry[c]) * rateWet;
            // When Bits is Off (bitsWet == 0), quantizer, Shape and DC Shift bypass cleanly.
            double wet = afterRate;
            if (bitsWet > 0.0) {
                double q = quantize(afterRate, bitsVal, shapeTo_, dcVal);
                if (shapeBlend < 1.0) {
                    const double qPrev = quantize(afterRate, bitsVal, shapeFrom_, dcVal);
                    q = qPrev + (q - qPrev) * shapeBlend;
                }
                wet = afterRate + (q - afterRate) * bitsWet;
            }
            const double mixed = dry[c] + (wet - dry[c]) * mixVal;
            if (c == 0) outLeft[i] = static_cast<float>(mixed);
            else outRight[i] = static_cast<float>(mixed);
        }
        if (shapeFade_ >= 1.0) shapeFrom_ = shapeTo_;
    }
}
} // namespace adi::dsp
