// SPDX-License-Identifier: MIT
#include "adi/dsp/saturator.hpp"
#include <algorithm>
#include <bit>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <new>
#include <numbers>
#include <vector>
namespace {
bool counting = false;
std::size_t allocations = 0;
} // namespace
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if (counting)
        ++allocations;
}

namespace {
using Redux = adi::dsp::Saturator;
using C = Redux;
int checks = 0, failures = 0;
void check(bool ok, const char *what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what);
    }
}
constexpr double pi = std::numbers::pi;
std::vector<float> tone(double hz, double amplitude = 0.4) {
    std::vector<float> x(96000);
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] =
            static_cast<float>(amplitude * std::sin(2 * pi * hz * static_cast<double>(i) / 48000));
    return x;
}
std::vector<float> render(Redux &c, const std::vector<float> &in, std::size_t block = 64) {
    std::vector<float> out(in.size()), right(in.size());
    for (std::size_t i = 0; i < in.size(); i += block)
        c.process(in.data() + i, in.data() + i, out.data() + i, right.data() + i,
                  std::min(block, in.size() - i));
    return out;
}
double bin(const std::vector<float> &x, double hz) {
    std::complex<double> sum = 0, phase = 1, step = std::polar(1., -2 * pi * hz / 48000);
    for (std::size_t i = 48000; i < x.size(); ++i) {
        sum += static_cast<double>(x[i]) * phase;
        phase *= step;
    }
    return 2 * std::abs(sum) / 48000;
}
double error(const std::vector<float> &a, const std::vector<float> &b) {
    double sum = 0;
    for (std::size_t i = 48000; i < a.size(); ++i)
        sum += std::pow(static_cast<double>(a[i]) - b[i], 2);
    return sum / 48000;
}

void curveBehaviour() {
    C c;
    c.set(C::HiQuality, 0);
    c.set(C::ColorOn, 0);
    c.set(C::CurveType, 2);
    auto third = [&](double hz, double threshold) {
        c.set(C::BassThreshold, threshold);
        c.prepare(48000);
        return bin(render(c, tone(hz, .8)), 3 * hz);
    };
    const double bass = third(71, -50), treble = third(3001, -50);
    std::printf("METRIC Bass Shaper third at 71 Hz %.7f, 3001 Hz %.7f\n", bass, treble);
    check(bass > .005 && treble < bass * .05, "Bass Shaper adds harmonics principally in the bass");
    check(third(71, 0) < 1e-7 && third(71, -70) == bass, "Bass threshold covers -50 to 0 dB");
    auto sample = [&](int curve, float input) {
        c.set(C::CurveType, curve);
        c.prepare(48000);
        float l, r;
        c.process(&input, &input, &l, &r, 1);
        return l;
    };
    check(sample(1, 2) < sample(1, 4) && sample(1, 4) < 1 && sample(1, -4) == -sample(1, 4),
          "Soft Sine rounds off without a flat top");
    check(sample(5, 1.5f) < -.9f && std::abs(sample(5, 40) - sample(5, 40.5f)) < .001f &&
              sample(5, 40) > .9f && sample(5, -40) == -sample(5, 40),
          "Sinoid keeps its fold and soft limits extreme drive symmetrically");
}
void transitions() {
    const std::vector<float> input(4096, .72f);
    constexpr double targets[C::Count] = {5, 18, -50, 2, 0, 20, -18, 6000, 4, -36,
                                          0, 0, 100, 100, 100, 70, 2, 1, 1};
    for (int i = 0; i < C::Count; ++i) {
        C c;
        c.set(C::HiQuality, 0);
        c.set(C::CurveType, i == C::BassThreshold ? 2 : i >= C::ShaperDrive ? 7 : 0);
        c.set(C::BassThreshold, 0);
        c.set(C::Depth, 30);
        if (i == C::Mix)
            c.set(C::Drive, -18);
        if (i == C::PostClip) {
            c.set(C::Drive, 6);
            c.set(C::CurveType, 7);
        }
        if (i == C::ColorOn)
            c.set(C::AmtLo, 12);
        c.prepare(48000);
        const auto before = render(c, input).back();
        c.set(static_cast<C::Param>(i), targets[i]);
        const auto after = render(c, input, 17);
        double jump = std::abs(after.front() - before);
        for (std::size_t j = 1; j < after.size(); ++j)
            jump = std::max(jump, std::abs(double(after[j]) - after[j - 1]));
        if (jump >= .025)
            std::printf("parameter %d jump %.6f\n", i, jump);
        check(jump < .025, "a live parameter change does not step the output");
    }
}
void rapidChanges() {
    C c;
    c.prepare(48000);
    std::vector<float> x(1024, .5f);
    render(c, x);
    c.set(C::Output, -36);
    x.resize(80);
    auto y = render(c, x);
    c.set(C::Output, -6);
    std::array<float, 512> l{}, r{};
    l.fill(.5f);
    r.fill(.5f);
    allocations = 0;
    counting = true;
    c.process(l.data(), r.data(), l.data(), r.data(), l.size());
    counting = false;
    check(!allocations && l == r && std::abs(y.back() - l.front()) < .005 &&
              std::abs(l.back() - .5 * std::pow(10., -.3)) < 1e-4,
          "retargeting in-place during a fade reaches the last value without a jump or allocation");
}
void measurements() {
    auto x = tone(1000);
    C c;
    // The curves at the base rate with Color off: Live's default preset has
    // High Quality and Color on, which the exactness checks below do not test.
    c.set(C::HiQuality, 0);
    c.set(C::ColorOn, 0);
    c.prepare(48000);
    check(render(c, x) == x, "Analog stays exactly linear below its knee");
    c.set(C::CurveType, 6);
    c.set(C::Drive, 18);
    c.prepare(48000);
    auto hard = render(c, x);
    check(*std::max_element(hard.begin(), hard.end()) == 1, "Digital clips exactly at unity");
    check(bin(hard, 7011) < 1e-7, "harmonic floor first");
    check(bin(hard, 3000) > .1, "driven hard clipping creates odd harmonics");
    c.set(C::CurveType, 2);
    c.set(C::Drive, 0);
    c.set(C::BassThreshold, -6);
    c.prepare(48000);
    check(render(c, x) == x, "Bass Shaper is linear below threshold");
    c.set(C::BassThreshold, -30);
    c.prepare(48000);
    check(error(render(c, x), x) > .00001, "lower Bass threshold softens response");
    c.set(C::CurveType, 5);
    c.prepare(48000);
    float in1 = .5f, in2 = 1.f, l = 0, r = 0;
    c.process(&in1, &in1, &l, &r, 1);
    check(std::abs(l - 1) < 1e-6, "Sinoid reaches its first crest");
    c.process(&in2, &in2, &l, &r, 1);
    check(std::abs(l) < 1e-6, "Sinoid folds back as input increases");
    c.set(C::CurveType, 7);
    c.set(C::ShaperDrive, 0);
    c.prepare(48000);
    check(render(c, x) == x, "custom drive zero removes custom shaping");
    c.set(C::ShaperDrive, 100);
    for (auto param : {C::Curve, C::Depth, C::Linear, C::Damp, C::Period}) {
        C a;
        a.set(C::HiQuality, 0);
        a.set(C::CurveType, 7);
        a.set(C::ShaperDrive, 100);
        a.set(C::Depth, 30);
        a.prepare(48000);
        auto base = render(a, x);
        a.set(param, param == C::Period ? 7 : 90);
        a.prepare(48000);
        check(error(base, render(a, x)) > 1e-5, "each custom control changes the curve");
    }
    c.set(C::CurveType, 0);
    c.set(C::ColorOn, 1);
    c.set(C::AmtLo, 18);
    c.set(C::AmtHi, -18);
    c.set(C::Frequency, 1000);
    c.prepare(48000);
    auto tiny = tone(173, .0001);
    check(error(render(c, tiny), tiny) < 1e-15,
          "inverse Color cancels pre-emphasis in linear region");
    c.set(C::CurveType, 7);
    c.set(C::Depth, 100);
    c.set(C::Curve, 100);
    c.set(C::Drive, 24);
    c.set(C::Output, -6);
    for (int clip : {1, 2}) {
        c.set(C::PostClip, clip);
        c.prepare(48000);
        auto y = render(c, x);
        check(std::all_of(y.begin(), y.end(), [](float v) { return std::abs(v) <= .501188f; }),
              "post clipping limits output even after Color boost");
    }
    C dc;
    dc.set(C::HiQuality, 0);
    dc.set(C::PreDC, 1);
    dc.prepare(48000);
    std::vector<float> constant(96000, .3f);
    auto zero = render(dc, constant);
    check(std::abs(zero.back()) < 1e-10, "Pre-DC rejects constant input");
    C hq;
    hq.set(C::HiQuality, 0);
    hq.set(C::CurveType, 6);
    hq.set(C::Drive, 18);
    hq.prepare(48000);
    auto high = tone(11000, .7), raw = render(hq, high);
    hq.set(C::HiQuality, 1);
    hq.prepare(48000);
    auto filtered = render(hq, high);
    const double before = bin(raw, 15000), after = bin(filtered, 15000);
    check(after < before * .2, "4x HiQuality suppresses folded third harmonic by more than 14 dB");
    check(bin(filtered, 11000) > .2, "HiQuality keeps wanted energy");
    check(hq.latency() == 3, "HQ reports 3 samples, as Live 12.4 does for its default preset");
    std::printf("METRIC alias raw %.9f HQ %.9f\n", before, after);
    hq.set(C::Mix, 0);
    hq.prepare(48000);
    auto dry = render(hq, x);
    bool aligned = true;
    for (std::size_t i = 3; i < x.size(); ++i)
        aligned &= dry[i] == x[i - 3];
    check(aligned, "HQ dry signal aligned by the reported 3 samples");
    // DEV-22: the minimum-phase resampling filter (saturator.cpp) has unity DC
    // gain, the windowed sinc's magnitude, and 7.12 taps of low-frequency group
    // delay a pass: 3.56 samples for both passes at the base rate.
    const auto &h = C::resamplingFilter();
    double sum = 0, moment = 0;
    for (std::size_t i = 0; i < h.size(); ++i) {
        sum += h[i];
        moment += static_cast<double>(i) * h[i];
    }
    check(std::abs(sum - 1) < 1e-12, "resampling filter has unity DC gain");
    check(std::abs(moment / sum - 7.1213620078788935) < 1e-9,
          "resampling filter is minimum phase: 7.12 taps of DC group delay a pass");
    auto magnitude = [](auto taps, double f) {
        std::complex<double> z{};
        for (std::size_t i = 0; i < taps.size(); ++i)
            z += taps[i] * std::polar(1., -2 * std::numbers::pi * f * static_cast<double>(i));
        return std::abs(z);
    };
    std::array<double, 65> linear{};
    double linearSum = 0;
    for (std::size_t i = 0; i < 65; ++i) {
        const double t = static_cast<double>(i) - 32;
        linear[i] = (t == 0 ? .225 : std::sin(std::numbers::pi * .225 * t) / (std::numbers::pi * t)) *
                    (.5 - .5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / 64));
        linearSum += linear[i];
    }
    for (auto &v : linear) v /= linearSum;
    double worst = 0;
    for (double f = 0; f <= .1; f += .001)   // the passband at the 4x rate
        worst = std::max(worst, std::abs(magnitude(h, f) - magnitude(linear, f)));
    check(worst < 1e-6, "and the windowed sinc's magnitude through the passband");
}
// DEV-22: Live 12.4's default Saturator preset, read from the file that build
// ships (the director's research, 19 November): Bass Shaper threshold
// -50 dB, Color on, Waveshaper Drive 100 %, Oversampling (High Quality) on;
// Amt Lo -36..36 dB, Frequency 30..18500 Hz, Output -36..0 dB.
void liveDefaults() {
    C c;
    check(c.latency() == 3, "the default device reports Live's 3 samples (High Quality on)");
    c.prepare(48000);
    auto x = tone(1000, .01);
    const auto y = render(c, x);
    check(std::abs(bin(y, 1000) - .01) < 1e-5 && bin(y, 3000) < 1e-7,
          "and a quiet tone passes at its level, nothing added (Color flat at zero amounts)");
    c.set(C::Output, -60);
    c.set(C::AmtLo, 40);
    c.set(C::Frequency, 10);
    c.prepare(48000);
    C top;
    top.set(C::Output, -36);
    top.set(C::AmtLo, 36);
    top.set(C::Frequency, 30);
    top.prepare(48000);
    check(render(c, x) == render(top, x), "Output, Amt Lo and Frequency stop at Live's limits");
}
// DF-E37 (a): with High Quality on (the default), a partial Dry/Wet must not
// comb-filter. The wet path runs the minimum-phase 4x filters, whose group
// delay rises from 3.56 samples to 7.8 at 18 kHz; a plain 3-sample dry path
// against it cut 6.3 dB at 15 kHz and 13.9 at 18 kHz at Mix 50 %. Written to
// hold for any filter later fitted to Live's impulse: at any Dry/Wet the
// response follows the 100 %-wet one -- the dry and the wet share one phase
// response, and the resampler's own roll-off (0.9 dB at 18 kHz) is all that
// is left.
void partialMix() {
    const double freqs[] = {1000., 10000., 15000., 18000.};
    double full[4];
    for (std::size_t k = 0; k < 4; ++k) {
        C c;
        c.set(C::Mix, 100);
        c.prepare(48000);
        full[k] = bin(render(c, tone(freqs[k], .3)), freqs[k]);
    }
    std::printf("HQ 100 %% wet at 18 kHz: %.2f dB (the resampler's roll-off)\n", 20 * std::log10(full[3] / .3));
    for (double mix : {10., 50., 90.}) {
        double worst = 0;
        for (std::size_t k = 0; k < 4; ++k) {
            C c;
            c.set(C::Mix, mix);
            c.prepare(48000);
            const double db = 20 * std::log10(bin(render(c, tone(freqs[k], .3)), freqs[k]) / full[k]);
            worst = std::max(worst, std::abs(db));
        }
        std::printf("HQ at Mix %.0f %%: worst %.3f dB from the 100 %%-wet response, 1 to 18 kHz\n", mix, worst);
        check(worst < 0.5, "HQ at a partial Dry/Wet follows the 100 %-wet response within 0.5 dB to 18 kHz");
    }
}
void partitions() {
    auto x = tone(731);
    x.resize(8192);
    std::vector<float> expected;
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        C c;
        c.set(C::HiQuality, 1);
        c.set(C::Drive, 18);
        c.set(C::ColorOn, 1);
        c.set(C::AmtLo, 6);
        c.prepare(48000);
        auto y = render(c, x, block);
        if (expected.empty())
            expected = y;
        check(y == expected, "HQ partition identity 32..4096");
    }
    C c;
    c.set(C::HiQuality, 1);
    c.prepare(48000);
    std::vector<float> a(x.size()), b(x.size());
    allocations = 0;
    counting = true;
    c.process(x.data(), x.data(), a.data(), b.data(), x.size());
    counting = false;
    check(allocations == 0, "HQ process allocates nothing");
}
void parameterChangeConsistency() {
    auto x = tone(613, 0.6);
    x.resize(2048);
    auto run = [&](std::size_t block) {
        C c;
        c.set(C::HiQuality, 1);
        c.set(C::CurveType, 2);
        c.set(C::BassThreshold, -18);
        c.set(C::Mix, 50);
        c.set(C::Drive, 12);
        c.set(C::ColorOn, 1);
        c.set(C::AmtLo, 6);
        c.set(C::AmtHi, -4);
        c.prepare(48000);
        std::vector<float> l(x.size()), r(x.size());
        for (std::size_t i = 0; i < x.size(); i += block) {
            if (i == 512) {
                c.set(C::BassThreshold, -6);
                c.set(C::Drive, 20);
                c.set(C::Mix, 100);
                c.set(C::AmtHi, 8);
                c.set(C::Output, -3);
            }
            const auto n = std::min(block, x.size() - i);
            c.process(x.data() + i, x.data() + i, l.data() + i, r.data() + i, n);
        }
        return std::pair{l, r};
    };
    const auto [refL, refR] = run(1);
    for (std::size_t block : {16u, 64u, 256u}) {
        const auto [l, r] = run(block);
        check(l == refL && r == refR, "Saturator stays bit-identical across block sizes and mid-stream parameter changes");
    }
}
} // namespace
#include "control_sweep.hpp"
int main() {
    adi::test::sweepControls<C>("Saturator.pd", [](C& d, C::Param p, std::size_t& warm, std::size_t& watch) {
        if (p >= C::ShaperDrive && p <= C::Period) {
            d.set(C::CurveType, 7);
            d.set(C::Depth, 30);
        }
        if (p == C::BassThreshold) d.set(C::CurveType, 2);
        if (p == C::ColorOn) d.set(C::AmtLo, 12);
        if (p == C::Frequency || p == C::Width) d.set(C::AmtHi, 12);
        if (p == C::PostClip || p == C::Mix) d.set(C::Drive, 12);
    }, check);
    curveBehaviour();
    transitions();
    rapidChanges();
    liveDefaults();
    partialMix();
    measurements();
    partitions();
    parameterChangeConsistency();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
