// SPDX-License-Identifier: MIT
#include "adi/dsp/echo.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <new>
#include <numbers>
#include <vector>
#if (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)) && !defined(_M_ARM64EC)
#include <xmmintrin.h>
#endif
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
using Redux = adi::dsp::Echo;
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

void measurements() {
    C c;
    c.set(C::TimeL, 100);
    c.set(C::Feedback, 0);
    c.set(C::Mix, 100);
    c.prepare(48000);
    std::vector<float> impulse(96000), zero(96000), a(96000), b(96000);
    impulse[0] = 1;
    auto run = [&] {
        c.prepare(48000);
        c.process(impulse.data(), zero.data(), a.data(), b.data(), a.size());
    };
    run();
    check(a[4800] == 1 && b[4800] == 0, "Stereo preserves input channel with 100 ms delay");
    c.set(C::Mode, 1);
    c.set(C::Feedback, 50);
    c.prepare(48000);
    c.process(impulse.data(), impulse.data(), a.data(), b.data(), a.size());
    check(a[4800] == 1 && b[4800] == 0 && b[9600] == .5f && a[14400] == .25f,
          "PingPong mono impulse starts on Left and alternates with measured feedback");
    c.prepare(48000);
    c.process(zero.data(), impulse.data(), a.data(), b.data(), a.size());
    check(a[4800] == .5f && b[4800] == 0 && b[9600] == .25f && a[14400] == .125f,
          "PingPong sums R-only input to mono and starts on Left");
    run();
    check(a[4800] == .5f && b[4800] == 0 && b[9600] == .25f && a[14400] == .125f,
          "PingPong sums L-only input to mono and starts on Left");
    c.set(C::Invert, 1);
    c.prepare(48000);
    c.process(impulse.data(), impulse.data(), a.data(), b.data(), a.size());
    check(b[9600] == -.5f, "inverted ping-pong feedback");
    c.set(C::Mode, 2);
    c.set(C::Feedback, 0);
    run();
    check(a[4800] == 1 && b[4800] == 0, "equal M/S delays decode back to original stereo");
    c.set(C::Mode, 0);
    c.set(C::SyncL, 1);
    c.set(C::BeatsL, 1);
    c.tempo(90);
    for (int mode = 0; mode < 4; ++mode) {
        c.set(C::SyncModeL, mode);
        run();
        double sum = 0, moment = 0;
        for (std::size_t i = 0; i < a.size(); ++i) {
            sum += a[i];
            moment += a[i] * static_cast<double>(i);
        }
        const std::array<double, 4> factors{1, 2. / 3, 1.5, .25};
        check(std::abs(sum - 1) < 1e-6 &&
                  std::abs(moment / sum - 32000 * factors[static_cast<std::size_t>(mode)]) < .001,
              "synced note mode impulse centroid matches exact time");
    }
    c.set(C::SyncL, 0);
    c.set(C::TimeR, 80);
    run();
    check(a[3840] == 1, "linked right edit changes both delay times");
    {
        C snapshot;
        snapshot.set(C::Feedback, 0);
        snapshot.set(C::Mix, 100);
        snapshot.set(C::TimeL, 20);
        snapshot.set(C::TimeR, 60);
        snapshot.set(C::Link, 1);
        snapshot.prepare(48000);
        std::vector<float> imp(4096), l(4096), r(4096);
        imp[0] = 1;
        snapshot.process(imp.data(), imp.data(), l.data(), r.data(), imp.size());
        check(l[960] == 1 && r[960] == 1 && l[2880] == 0,
              "linked Echo ascending snapshot keeps Left TimeL over stale TimeR");
        snapshot.set(C::Link, 0);
        snapshot.prepare(48000);
        snapshot.process(imp.data(), imp.data(), l.data(), r.data(), imp.size());
        check(l[960] == 1 && r[2880] == 1,
              "Echo preserves independent TimeL and TimeR when Link returns off");
    }
    c.set(C::Link, 0);
    c.set(C::TimeL, 100);
    c.set(C::OffsetL, 25);
    run();
    check(a[6000] == 1, "offset scales only its channel time");
    c.set(C::OffsetL, 0);
    auto x = tone(1000);
    c.set(C::Link, 1);
    c.set(C::TimeL, 10);
    c.set(C::FilterOn, 1);
    c.set(C::LP, 100);
    c.prepare(48000);
    auto dark = render(c, x);
    check(bin(dark, 1000) < .01, "lowpass attenuates echo above cutoff");
    c.set(C::FilterOn, 0);
    c.set(C::GateOn, 1);
    c.set(C::GateThreshold, -6);
    c.prepare(48000);
    auto gated = render(c, x);
    check(std::all_of(gated.begin(), gated.end(), [](float v) { return v == 0; }),
          "gate rejects input below threshold");
    c.set(C::GateOn, 0);
    c.set(C::DuckOn, 1);
    c.set(C::DuckThreshold, -30);
    c.prepare(48000);
    auto ducked = render(c, x);
    c.set(C::DuckOn, 0);
    c.prepare(48000);
    auto plain = render(c, x);
    check(bin(ducked, 1000) < bin(plain, 1000) * .2,
          "ducking reduces wet level while input is present");
    c.set(C::NoiseOn, 1);
    c.set(C::NoiseAmount, 50);
    c.prepare(48000);
    auto noise = render(c, zero);
    check(error(noise, zero) > 1e-6, "Noise creates nonzero wet character");
    c.prepare(48000);
    check(render(c, zero) == noise, "Noise deterministic after prepare");
    c.set(C::NoiseOn, 0);
    c.set(C::WobbleOn, 1);
    c.set(C::WobbleAmount, 100);
    c.prepare(48000);
    auto wobble = render(c, x);
    check(error(wobble, plain) > .001, "Floaty-derived wobble changes delayed pitch");
    c.set(C::WobbleMorph, 100);
    c.prepare(48000);
    check(error(render(c, x), wobble) > .001,
          "Wobble Morph changes periodic versus irregular character on left too");
    c.set(C::WobbleOn, 0);
    c.set(C::ModDelay, 80);
    c.set(C::LfoSync, 1);
    c.set(C::LfoBeats, 2);
    c.prepare(48000);
    auto sync = render(c, x);
    c.set(C::LfoSync, 0);
    c.set(C::LfoRate, .75);
    c.prepare(48000);
    check(render(c, x) == sync, "LFO tempo sync matches 90 BPM / two quarter notes");
    c.set(C::Wave, 5);
    c.set(C::LfoRate, 1);
    c.prepare(48000);
    auto slowNoise = render(c, x);
    c.set(C::LfoRate, 2);
    c.prepare(48000);
    check(error(render(c, x), slowNoise) > 1e-5, "noise waveform rate changes with LFO Rate");
    c.set(C::ModDelay, 0);
    c.set(C::Reverb, 50);
    for (int location = 0; location < 3; ++location) {
        c.set(C::ReverbLocation, location);
        c.set(C::Feedback, 50);
        run();
        check(std::count_if(a.begin() + 10000, a.end(),
                            [](float v) { return std::abs(v) > 1e-8f; }) > 100,
              "every reverb position creates a diffuse tail");
    }
}
void transitions() {
    const auto input = tone(911);
    std::vector<float> a(input.size()), b(input.size());
    for (int repitch : {0, 1}) {
        C c;
        c.set(C::TimeL, 30);
        c.set(C::Feedback, 0);
        c.set(C::Mix, 100);
        c.set(C::Repitch, repitch);
        c.prepare(48000);
        c.process(input.data(), input.data(), a.data(), b.data(), 48000);
        c.set(C::TimeL, 70.13);
        c.process(input.data() + 48000, input.data() + 48000, a.data() + 48000, b.data() + 48000,
                  48000);
        double step = 0;
        for (std::size_t j = 48000; j < 49000; ++j)
            step = std::max(step, std::abs(static_cast<double>(a[j]) - a[j - 1]));
        check(std::isfinite(step), "time edits remain finite");
        if (repitch == 0)
            check(step < .055, "crossfade time edit avoids discontinuous read-head jump");
        std::printf("METRIC Echo repitch %d max edit step %.9f\n", repitch, step);
    }
}
void liveRangesAndSelfOscillation() {
    {
        C c;
        c.set(C::TimeL, 20);
        c.set(C::Feedback, 150);
        c.set(C::Mix, 100);
        c.prepare(48000);
        std::vector<float> in(96000), left(96000), right(96000);
        in[0] = 1;
        c.process(in.data(), in.data(), left.data(), right.data(), in.size());
        double peak = 0, tail = 0;
        for (std::size_t i = 0; i < left.size(); ++i) {
            peak = std::max(peak, std::abs(static_cast<double>(left[i])));
            if (i >= 72000)
                tail = std::max(tail, std::abs(static_cast<double>(left[i])));
        }
        check(tail > .1, "feedback reaches 150% and sustains a soft-limited oscillation");
        check(std::isfinite(peak) && peak < 8, "150% feedback stays soft-clipped and bounded");
        std::printf("METRIC Echo feedback 150 peak %.9f tail %.9f\n", peak, tail);
    }
    {
        C c;
        c.set(C::TimeL, 10);
        c.set(C::Feedback, 0);
        c.set(C::Mix, 100);
        c.set(C::Input, 39);
        c.prepare(48000);
        std::vector<float> in(960), left(960), right(960);
        in[0] = 1;
        c.process(in.data(), in.data(), left.data(), right.data(), in.size());
        const double expected = std::pow(10., 39. / 20);
        check(std::abs(left[480] - expected) < .02,
              "input gain reaches +39 dB without the old +24 dB ceiling");
        c.set(C::Input, -100);
        c.prepare(48000);
        std::fill(left.begin(), left.end(), 0.f);
        c.process(in.data(), in.data(), left.data(), right.data(), in.size());
        check(left[480] == 0, "the input range's -inf dB endpoint is silence");
    }
    {
        const auto input = tone(997);
        auto renderAt = [&](double rate) {
            C c;
            c.set(C::TimeL, 120);
            c.set(C::Feedback, 0);
            c.set(C::Mix, 100);
            c.set(C::Wave, 4);
            c.set(C::ModDelay, 100);
            c.set(C::LfoSync, 0);
            c.set(C::LfoRate, rate);
            c.prepare(48000);
            return render(c, input);
        };
        check(error(renderAt(40), renderAt(20)) > 1e-5,
              "the modulation rate reaches 40 Hz instead of stopping at 20 Hz");
    }
}
void liveDynamicsAreClickFree() {
    {
        C c;
        c.set(C::TimeL, 10);
        c.set(C::Feedback, 0);
        c.set(C::Mix, 100);
        c.set(C::GateOn, 1);
        c.set(C::GateThreshold, -6);
        c.set(C::GateRelease, 100);
        c.prepare(48000);
        std::vector<float> in(4800, 1.f), left(4800), right(4800);
        c.process(in.data(), in.data(), left.data(), right.data(), in.size());
        double step = 0;
        for (std::size_t i = 1; i < left.size(); ++i)
            step = std::max(step, std::abs(static_cast<double>(left[i]) - left[i - 1]));
        check(step < .05, "a Gate threshold crossing opens without a sample-step click");
        std::printf("METRIC Echo gate opening max step %.9f\n", step);
    }
    {
        C c;
        c.set(C::TimeL, 10);
        c.set(C::Feedback, 0);
        c.set(C::Mix, 100);
        c.set(C::DuckOn, 1);
        c.set(C::DuckThreshold, -20);
        c.set(C::DuckRelease, 200);
        c.prepare(48000);
        std::vector<float> leftInput(9600, .05f), rightInput(9600), left(9600), right(9600);
        std::fill(rightInput.begin() + 4800, rightInput.end(), .5f);
        c.process(leftInput.data(), rightInput.data(), left.data(), right.data(), left.size());
        double step = 0;
        for (std::size_t i = 4790; i < 6000; ++i)
            step = std::max(step, std::abs(static_cast<double>(left[i]) - left[i - 1]));
        check(step < .02, "a Ducking threshold crossing lowers wet gain without a click");
        std::printf("METRIC Echo ducking crossing max step %.9f\n", step);
    }
}
void liveFilterModulationStaysBounded() {
    C c;
    c.set(C::TimeL, 10);
    c.set(C::Feedback, 0);
    c.set(C::Mix, 100);
    c.set(C::FilterOn, 1);
    c.set(C::HP, 80);
    c.set(C::HPRes, 100);
    c.set(C::LP, 4000);
    c.set(C::LPRes, 100);
    c.set(C::Wave, 4);
    c.set(C::LfoSync, 0);
    c.set(C::LfoRate, 40);
    c.set(C::ModFilter, 100);
    c.prepare(48000);
    const auto output = render(c, tone(441));
    double peak = 0, step = 0;
    for (std::size_t i = 48000; i < output.size(); ++i) {
        peak = std::max(peak, std::abs(static_cast<double>(output[i])));
        step = std::max(step, std::abs(static_cast<double>(output[i]) - output[i - 1]));
    }
    check(std::isfinite(peak) && peak < 8, "fast resonant HP/LP modulation stays bounded");
    check(step < .25, "fast resonant HP/LP modulation has no coefficient-step clicks");
    std::printf("METRIC Echo modulated filter peak %.9f max step %.9f\n", peak, step);
}
void resonantLowPassSweepStaysBounded() {
    const auto input = tone(220, .4);
    for (double fb : {0., 35.}) {
        for (double res : {80., 100.}) {
            C c;
            c.set(C::TimeL, 20);
            c.set(C::Feedback, fb);
            c.set(C::Mix, 100);
            c.set(C::FilterOn, 1);
            c.set(C::HP, 20);
            c.set(C::HPRes, 0);
            c.set(C::LP, 20000);
            c.set(C::LPRes, res);
            c.prepare(48000);
            constexpr std::size_t warm = 4855;
            std::vector<float> l(warm + 19200), r(warm + 19200);
            c.process(input.data(), input.data(), l.data(), r.data(), warm);
            c.set(C::LP, 200);
            c.process(input.data() + warm, input.data() + warm, l.data() + warm, r.data() + warm, 9600);
            c.set(C::LP, 20000);
            c.process(input.data() + warm + 9600, input.data() + warm + 9600,
                      l.data() + warm + 9600, r.data() + warm + 9600, 9600);
            double peak = 0, step = 0;
            for (std::size_t i = warm; i < l.size(); ++i) {
                peak = std::max(peak, std::abs(static_cast<double>(l[i])));
                step = std::max(step, std::abs(static_cast<double>(l[i]) - l[i - 1]));
            }
            check(std::isfinite(peak) && peak < 6.0 && step < .35,
                  "resonant LP sweep 20 kHz <-> 200 Hz stays stable and bounded");
            std::printf("METRIC Echo resonant LP sweep fb %.0f res %.0f peak %.5f maxStep %.5f\n",
                        fb, res, peak, step);
        }
    }
}
void controlMovesAreClickFree() {
    const auto sineL = tone(220, .4);
    std::vector<float> sineR(sineL.size());
    for (std::size_t i = 0; i < sineR.size(); ++i)
        sineR[i] = static_cast<float>(.4 * std::cos(2 * pi * 220 * static_cast<double>(i) / 48000));
    // Switch at sample 24055 (peak of the 220 Hz sine, NOT a zero crossing).
    constexpr std::size_t warm = 24055, measure = 24000;
    auto measureMove = [&](auto setup, auto change, bool stereoDiff = false, std::size_t *worstAt = nullptr) {
        C c;
        c.set(C::TimeL, 20);
        c.set(C::Feedback, 35);
        c.set(C::Mix, 50);
        setup(c);
        c.prepare(48000);
        const float *inR = stereoDiff ? sineR.data() : sineL.data();
        std::vector<float> l(warm + measure), r(warm + measure);
        c.process(sineL.data(), inR, l.data(), r.data(), warm);
        change(c);
        c.process(sineL.data() + warm, inR + warm, l.data() + warm, r.data() + warm, measure);
        double maxStep = 0;
        std::size_t at = warm;
        for (std::size_t i = warm; i < warm + measure; ++i) {
            const double s = std::max(std::abs(static_cast<double>(l[i]) - l[i - 1]),
                                      std::abs(static_cast<double>(r[i]) - r[i - 1]));
            if (s > maxStep) {
                maxStep = s;
                at = i;
            }
        }
        if (worstAt) *worstAt = at - warm;
        return maxStep;
    };
    auto verify = [&](const char *label, double maxStep, double limit, std::size_t at = 0) {
        std::printf("METRIC Echo move %-28s maxStep %.5f @+%zu (limit %.3f)\n", label, maxStep, at, limit);
        check(std::isfinite(maxStep) && maxStep < limit, label);
    };
    std::size_t at = 0;
    const auto modulated = [](C &c) {
        c.set(C::Mix, 100);
        c.set(C::Feedback, 0);
        c.set(C::ModDelay, 100);
        c.set(C::Phase, 0);
    };
    verify("Wave sine -> saw", measureMove(modulated, [](C &c) { c.set(C::Wave, 2); }), .024);
    verify("Phase 0 -> 180", measureMove(modulated, [](C &c) { c.set(C::Phase, 180); }), .024);
    verify("Feedback 35 -> 140%",
           measureMove([](C &c) { c.set(C::Mix, 100); }, [](C &c) { c.set(C::Feedback, 140); }, false, &at),
           .30, at);
    verify("Input 0 -> +18 dB",
           measureMove([](C &c) { c.set(C::Mix, 0); }, [](C &c) { c.set(C::Input, 18); }, false, &at),
           .15, at);
    verify("Input 0 -> -100 dB",
           measureMove([](C &c) { c.set(C::Mix, 0); }, [](C &c) { c.set(C::Input, -100); }, false, &at),
           .04, at);
    verify("Distort 0 -> 1",
           measureMove([](C &c) { c.set(C::Mix, 0); c.set(C::Input, 18); },
                       [](C &c) { c.set(C::Distort, 1); }, false, &at),
           .15, at);
    verify("Mode Stereo -> MidSide",
           measureMove([](C &c) { c.set(C::Mix, 100); }, [](C &c) { c.set(C::Mode, 2); }, true, &at),
           .06, at);
    verify("Mode Stereo -> PingPong",
           measureMove([](C &c) { c.set(C::Mix, 100); }, [](C &c) { c.set(C::Mode, 1); }, true, &at),
           .06, at);
    verify("Mix 0 -> 100%",
           measureMove([](C &c) { c.set(C::Mix, 0); }, [](C &c) { c.set(C::Mix, 100); }, false, &at),
           .04, at);
    verify("GateOn 0 -> 1",
           measureMove([](C &c) { c.set(C::Mix, 100); c.set(C::GateThreshold, -6); },
                       [](C &c) { c.set(C::GateOn, 1); }, false, &at), .04, at);
    verify("Invert 0 -> 1",
           measureMove([](C &c) { c.set(C::Mix, 100); c.set(C::Feedback, 50); },
                       [](C &c) { c.set(C::Invert, 1); }, false, &at), .05, at);
    verify("TimeL 20 -> 200 ms Repitch",
           measureMove([](C &c) { c.set(C::Mix, 100); c.set(C::Feedback, 0); c.set(C::Repitch, 1); },
                       [](C &c) { c.set(C::TimeL, 200); }, false, &at), .05, at);
    verify("Reverb 0 -> 50%",
           measureMove([](C &c) { c.set(C::Mix, 100); }, [](C &c) { c.set(C::Reverb, 50); }, false, &at),
           .05, at);
    verify("FilterOn 0 -> 1",
           measureMove([](C &c) { c.set(C::Mix, 100); c.set(C::LP, 400); },
                       [](C &c) { c.set(C::FilterOn, 1); }, false, &at), .05, at);
    verify("DuckOn 0 -> 1",
           measureMove([](C &c) { c.set(C::Mix, 100); c.set(C::DuckThreshold, -30); },
                       [](C &c) { c.set(C::DuckOn, 1); }, false, &at), .05, at);
    verify("Output 0 -> -12 dB",
           measureMove([](C &c) { c.set(C::Mix, 0); }, [](C &c) { c.set(C::Output, -12); }, false, &at),
           .04, at);
    verify("EqualLoudness 0 -> 1",
           measureMove([](C &) {}, [](C &c) { c.set(C::EqualLoudness, 1); }, false, &at), .04, at);
    verify("ReverbLocation Post -> Pre",
           measureMove([](C &c) { c.set(C::Mix, 100); c.set(C::Reverb, 50); c.set(C::ReverbLocation, 1); },
                       [](C &c) { c.set(C::ReverbLocation, 0); }, false, &at), .05, at);
}
void partitions() {
    auto x = tone(731);
    x.resize(16384);
    std::vector<float> expected;
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        C c;
        c.set(C::TimeL, 10);
        c.set(C::ModDelay, 50);
        c.set(C::NoiseOn, 1);
        c.set(C::NoiseAmount, 10);
        c.set(C::WobbleOn, 1);
        c.set(C::WobbleAmount, 35);
        c.set(C::Reverb, 30);
        c.prepare(48000);
        auto y = render(c, x, block);
        if (expected.empty())
            expected = y;
        check(y == expected, "noise/wobble/reverb partitions identical 32..4096");
    }
    C c;
    c.prepare(48000);
    std::vector<float> a(x.size()), b(x.size());
    allocations = 0;
    counting = true;
    c.process(x.data(), x.data(), a.data(), b.data(), x.size());
    counting = false;
    check(allocations == 0, "Echo process allocates nothing");
}
} // namespace
// The room (the Reverb's 4-line tank) settles on exact 0 after silence: a
// found gap, its float lines decayed through float's subnormals for some 6 s
// from about 24 s into the silence at the default Decay. Read on x86's
// denormal-operand flag, with flush-to-zero off.
void roomSettles() {
#if (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)) && !defined(_M_ARM64EC)
    C c;
    c.set(C::Reverb, 100);
    c.set(C::Feedback, 0);   // with feedback, Reverb 100 % holds the loop above unity: no tail to settle
    c.prepare(48000);
    const unsigned saved = _mm_getcsr();
    _mm_setcsr(saved & ~0x8040u);
    std::vector<float> in(256), l(256), r(256);
    std::uint32_t seed = 2026u;
    bool read = false;
    for (int b = 0; b < 48000 * 40 / 256; ++b) {
        const bool signal = b < 48000 * 8 / 256;
        for (auto &v : in) {
            seed = seed * 1664525u + 1013904223u;
            v = signal ? static_cast<float>(static_cast<double>(seed >> 8) / 16777216.0 - .5) : 0.f;
        }
        const bool watched = b >= 48000 * 20 / 256;   // 12 to 32 s into the silence (the gap read 17 to 22)
        if (watched) {
            _mm_setcsr(_mm_getcsr() & ~0x3Fu);
        }
        c.process(in.data(), in.data(), l.data(), r.data(), in.size());
        read = read || (watched && (_mm_getcsr() & 0x2u) != 0);
    }
    _mm_setcsr(saved);
    check(!read, "the Reverb's room settles on exact 0 after silence (no subnormal read)");
#endif
}
// A default Echo with its Reverb at 100 % (Post, the default location) stays
// bounded and dies away after its input stops: Post colours the output and
// is not fed back (a found defect: it ran away and held near 15).
void postReverbDecays() {
    C c;
    c.set(C::Reverb, 100);
    c.prepare(48000);
    std::vector<float> in(256), l(256), r(256);
    std::uint32_t seed = 2026u;
    double loudest = 0, last = 0;
    for (int b = 0; b < 48000 * 31 / 256; ++b) {
        const bool signal = b < 48000 / 256;
        for (auto &v : in) {
            seed = seed * 1664525u + 1013904223u;
            v = signal ? static_cast<float>(static_cast<double>(seed >> 8) / 16777216.0 - .5) : 0.f;
        }
        c.process(in.data(), in.data(), l.data(), r.data(), in.size());
        const bool final = b >= 48000 * 30 / 256;
        for (float v : l) {
            loudest = std::max(loudest, static_cast<double>(std::abs(v)));
            if (final) {
                last = std::max(last, static_cast<double>(std::abs(v)));
            }
        }
    }
    check(loudest < 2 && last < 1e-3, "a default Echo with Reverb 100 % stays bounded and dies away");
}
int main() {
    roomSettles();
    postReverbDecays();
    measurements();
    transitions();
    liveRangesAndSelfOscillation();
    liveDynamicsAreClickFree();
    liveFilterModulationStaysBounded();
    resonantLowPassSweepStaysBounded();
    controlMovesAreClickFree();
    partitions();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
