// SPDX-License-Identifier: MIT
#include "adi/dsp/phaser_flanger.hpp"
#include <algorithm>
#include <bit>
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
using Redux = adi::dsp::PhaserFlanger;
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
    c.set(C::Notches, 1);
    c.set(C::Amount, 0);
    c.set(C::Center, 1000);
    c.set(C::Mix, 100);   // all wet: the classic phaser, (x + all-pass) / 2
    c.prepare(48000);
    auto x = tone(1000);
    auto notch = render(c, x);
    check(bin(notch, 7011) < 1e-7, "phaser floor first");
    check(bin(notch, 1000) < 1e-6, "the classic phaser sum notches the center exactly at 100 % wet");
    c.set(C::Mix, 50);
    c.prepare(48000);
    auto half = render(c, x);
    check(std::abs(bin(half, 1000) - .2) < 1e-6, "at 50 % the dry half fills the notch to half level");
    c.set(C::Mode, 1);
    c.set(C::Time, 2);
    c.set(C::Mix, 50);
    c.prepare(48000);
    auto comb = render(c, tone(250));
    check(bin(comb, 250) < 1e-6, "2 ms Flanger comb first notch is 250 Hz");
    c.set(C::Mode, 2);
    c.set(C::Time, 20);
    c.set(C::Mix, 100);
    c.prepare(48000);
    std::vector<float> impulse(4000), a(4000), b(4000);
    impulse[0] = 1;
    c.process(impulse.data(), impulse.data(), a.data(), b.data(), a.size());
    check(a[960] == 1, "Doubler delay is exactly 20 ms without modulation");
    c.set(C::Feedback, 50);
    c.set(C::Invert, 1);
    c.prepare(48000);
    c.process(impulse.data(), impulse.data(), a.data(), b.data(), a.size());
    check(a[1920] == 0, "Doubler has no feedback repeat");
    c.set(C::Amount, 40);
    c.set(C::Feedback, 0);
    c.set(C::Sync, 1);
    c.set(C::Beats, 2);
    c.tempo(90);
    c.prepare(48000);
    auto synced = render(c, x);
    c.set(C::Sync, 0);
    c.set(C::Rate, .75);
    c.prepare(48000);
    check(render(c, x) == synced, "90 BPM two-quarter-note sync equals 0.75 Hz");
    c.set(C::Lfo2Mix, 100);
    c.set(C::Sync2, 1);
    c.set(C::Beats2, 3);
    c.prepare(48000);
    auto sync2 = render(c, x);
    c.set(C::Sync2, 0);
    c.set(C::Rate2, .5);
    c.prepare(48000);
    check(render(c, x) == sync2, "second LFO sync equals expected Hz");
    c.set(C::Mode, 0);
    c.set(C::Amount, 0);
    c.set(C::Lfo2Mix, 0);
    c.set(C::SafeBassOn, 1);
    c.set(C::SafeBass, 3000);
    c.prepare(48000);
    auto bass = tone(10);
    check(error(render(c, bass), bass) < 1e-5,
          "Safe Bass protects sub-bass from allpass processing");
    c.set(C::SafeBassOn, 0);
    c.set(C::EnvOn, 1);
    c.set(C::EnvAmount, 100);
    c.prepare(48000);
    auto env = render(c, x);
    c.set(C::EnvOn, 0);
    c.prepare(48000);
    check(error(env, render(c, x)) > .001, "envelope follower changes the notch position");
    for (int wave = 0; wave < 10; ++wave) {
        c.set(C::Wave, wave);
        c.set(C::Amount, 100);
        c.set(C::Duty, 100);
        c.prepare(48000);
        auto y = render(c, x);
        check(std::all_of(y.begin(), y.end(), [](float v) { return std::isfinite(v); }),
              "all ten waveforms remain finite at duty endpoint");
    }
}
void liveRangesAndModes() {
    {
        auto renderNotches = [&](double notches) {
            C c;
            c.set(C::Notches, notches);
            c.set(C::Amount, 0);
            c.set(C::Center, 400);
            c.set(C::Spread, 0);
            c.set(C::Blend, 0);
            c.set(C::Mix, 100);
            c.prepare(48000);
            return render(c, tone(1000));
        };
        check(error(renderNotches(42), renderNotches(8)) > 1e-8,
              "Phaser reaches Live's 42 notches instead of stopping at eight");
    }
    {
        auto renderRate = [&](double rate) {
            C c;
            c.set(C::Mode, 1);
            c.set(C::Time, 2);
            c.set(C::Amount, 100);
            c.set(C::Feedback, 0);
            c.set(C::Wave, 0);
            c.set(C::Rate, rate);
            c.prepare(48000);
            return render(c, tone(440));
        };
        check(error(renderRate(40), renderRate(20)) > 1e-6,
              "the modulation rate reaches 40 Hz instead of stopping at 20 Hz");
    }
    {
        C c;
        c.set(C::Mode, 1);
        c.set(C::Time, 10);
        c.set(C::Amount, 0);
        c.set(C::Feedback, 99);
        c.set(C::Mix, 100);
        c.set(C::Wave, 0);
        c.prepare(48000);
        std::vector<float> impulse(48000), left(48000), right(48000);
        impulse[0] = 1;
        c.process(impulse.data(), impulse.data(), left.data(), right.data(), impulse.size());
        check(std::abs(left[24000]) > .5, "Feedback reaches Live's 99% instead of stopping at 95%");
    }
    {
        auto renderDoubler = [&](double feedback, double notches, double spread, double blend) {
            C c;
            c.set(C::Mode, 2);
            c.set(C::Time, 20);
            c.set(C::Amount, 0);
            c.set(C::Feedback, feedback);
            c.set(C::Invert, 1);
            c.set(C::Notches, notches);
            c.set(C::Spread, spread);
            c.set(C::Blend, blend);
            c.set(C::Wave, 0);
            c.set(C::Mix, 100);
            c.prepare(48000);
            std::vector<float> impulse(4000), left(4000), right(4000);
            impulse[0] = 1;
            c.process(impulse.data(), impulse.data(), left.data(), right.data(), impulse.size());
            return left;
        };
        const auto plain = renderDoubler(0, 2, 35, 0);
        const auto changed = renderDoubler(99, 42, 100, 1);
        check(plain[960] == 1, "Doubler keeps its own short 20 ms delay");
        check(plain[1920] == 0, "Doubler has no feedback repeat");
        check(plain == changed, "Doubler ignores Feedback, Notches, Spread and Blend");
    }
    {
        auto renderRight = [&](int wave, double spin) {
            C c;
            c.set(C::Mode, 0);
            c.set(C::Notches, 2);
            c.set(C::Amount, 100);
            c.set(C::Center, 400);
            c.set(C::Spread, 0);
            c.set(C::Blend, 0);
            c.set(C::Feedback, 0);
            c.set(C::Mix, 100);
            c.set(C::Wave, wave);
            c.set(C::Rate, 1);
            c.set(C::StereoMode, 1);
            c.set(C::Spin, spin);
            c.prepare(48000);
            const auto input = tone(440);
            std::vector<float> left(input.size()), right(input.size());
            for (std::size_t i = 0; i < input.size(); i += 64)
                c.process(input.data() + i, input.data() + i, left.data() + i, right.data() + i,
                          std::min<std::size_t>(64, input.size() - i));
            return right;
        };
        check(renderRight(8, 0) == renderRight(8, 50),
              "Spin is inert on the Random waveform, as Live's greyed control shows");
        check(renderRight(9, 0) == renderRight(9, 50),
              "Spin is inert on Random S&H, as Live's greyed control shows");
        check(renderRight(1, 0) != renderRight(1, 50),
              "Spin still detunes the two LFOs on a regular waveform");
    }
    for (const int mode : {1, 2}) {
        C c;
        c.set(C::Mode, mode);
        c.set(C::Time, 10.03);
        c.set(C::Amount, 0);
        c.set(C::Feedback, 0);
        c.set(C::Wave, 0);
        c.set(C::Mix, 100);
        c.prepare(48000);
        const auto output = render(c, tone(12000));
        const double ratio = bin(output, 12000) / .4;
        check(ratio > .85, mode == 1 ? "Flanger delay interpolation preserves swept highs"
                                     : "Doubler delay interpolation preserves swept highs");
        std::printf("METRIC Phaser-Flanger mode %d 12 kHz delay ratio %.9f\n", mode, ratio);
    }
}
void partitions() {
    const auto x = tone(731);
    std::vector<float> expected;
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        C c;
        c.set(C::Mode, 1);
        c.set(C::Wave, 8);
        c.set(C::Feedback, 65);
        c.set(C::Lfo2Mix, 33);
        c.set(C::EnvOn, 1);
        c.set(C::EnvAmount, 20);
        c.prepare(48000);
        auto y = render(c, x, block);
        if (expected.empty())
            expected = y;
        check(y == expected, "modulation partitions identical 32..4096");
    }
    C c;
    c.prepare(48000);
    std::vector<float> a(x.size()), b(x.size());
    allocations = 0;
    counting = true;
    c.process(x.data(), x.data(), a.data(), b.data(), x.size());
    counting = false;
    check(allocations == 0, "no process allocations");
}
} // namespace
// DEV-22: Live 12.4's Phaser-Flanger notches at its default 100 % wet: the
// research's render has its 997 Hz tone 8.5 dB down, averaged over the LFO's
// sweep (whose phase at capture is not known, so the depth is not compared).
// ADI's wet used to be the bare all-pass chain, which cannot notch at all;
// with the classic sum it does. Checked with the LFO held: at Live's default
// otherwise, the response dips more than 20 dB between 200 and 800 Hz.
void liveDefault() {
    double lowest = 0;
    for (double hz = 200; hz <= 800; hz += 10) {
        C c;
        c.set(C::Amount, 0);
        c.prepare(48000);
        const auto x = tone(hz, .1);
        const auto y = render(c, x);
        lowest = std::min(lowest, 20 * std::log10(bin(y, hz) / bin(x, hz)));
    }
    std::printf("Live default, LFO held: deepest point %.1f dB between 200 and 800 Hz\n", lowest);
    check(lowest < -20, "Live default: the phaser notches at 100 % wet");
}
void reviewRegressions() {
    // 1. All controls and switches must transition smoothly (~5 ms) on a 0.5-amp 220 Hz sine
    //    switched near peak, with zero process allocations and identical block partitions.
    {
        constexpr std::size_t kWarm = 12000;
        constexpr std::size_t kAfter = 2400;
        constexpr std::size_t kTotal = kWarm + kAfter;
        std::vector<float> sine(kTotal);
        for (std::size_t i = 0; i < kTotal; ++i)
            sine[i] = static_cast<float>(0.5 * std::sin(2 * pi * 220.0 * static_cast<double>(i) / 48000.0));
        // Switch right at a sine peak after warmup (~12055).
        std::size_t split = kWarm;
        for (std::size_t i = kWarm; i < kWarm + 300; ++i)
            if (sine[i] > sine[split]) split = i;

        auto measureClick = [&](auto setup, auto change, const char *label, double maxAllowed) {
            C c;
            c.set(C::Amount, 0);
            c.set(C::Mix, 100);
            setup(c);
            c.prepare(48000);
            std::vector<float> ol(kTotal), orr(kTotal);
            std::size_t pos = 0;
            while (pos < split) {
                const auto n = std::min<std::size_t>(64, split - pos);
                c.process(sine.data() + pos, sine.data() + pos, ol.data() + pos, orr.data() + pos, n);
                pos += n;
            }
            allocations = 0;
            counting = true;
            change(c);
            while (pos < kTotal) {
                const auto n = std::min<std::size_t>(64, kTotal - pos);
                c.process(sine.data() + pos, sine.data() + pos, ol.data() + pos, orr.data() + pos, n);
                pos += n;
            }
            counting = false;
            check(allocations == 0, label);
            double splitStep = std::max(std::abs(static_cast<double>(ol[split]) - ol[split - 1]),
                                        std::abs(static_cast<double>(orr[split]) - orr[split - 1]));
            double maxStep = splitStep;
            for (std::size_t i = split; i < split + 1200 && i < kTotal; ++i) {
                maxStep = std::max(maxStep, std::abs(static_cast<double>(ol[i]) - ol[i - 1]));
                maxStep = std::max(maxStep, std::abs(static_cast<double>(orr[i]) - orr[i - 1]));
            }
            std::printf("METRIC Phaser-Flanger click %-34s split=%.5f max=%.5f\n",
                        label, splitStep, maxStep);
            check(maxStep < maxAllowed, label);
        };

        for (const int mode : {0, 1, 2}) {
            const auto modulated = [mode](C &c) {
                c.set(C::Mode, mode);
                c.set(C::Time, 8);
                c.set(C::Amount, 90);
                c.set(C::Phase, 180);
                c.set(C::Spin, 35);
            };
            measureClick(modulated, [](C &c) { c.set(C::StereoMode, 1); }, "StereoMode Phase->Spin", .03);
            measureClick(modulated, [](C &c) { c.set(C::Wave, 7); }, "Wave triangle->square", .03);
        }
        measureClick([](C &c) { c.set(C::Mode, 1); c.set(C::Time, 2.5); c.set(C::Amount, 75); },
                     [](C &c) { c.set(C::Time, 20.0); },
                     "Time 2.5->20 ms (Flanger)", 0.05);
        measureClick([](C &c) { c.set(C::Mode, 0); },
                     [](C &c) { c.set(C::Mode, 1); },
                     "Mode Phaser->Flanger", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); },
                     [](C &c) { c.set(C::Mode, 2); },
                     "Mode Phaser->Doubler", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 1); c.set(C::Feedback, 60); },
                     [](C &c) { c.set(C::Mode, 0); },
                     "Mode Flanger->Phaser", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 1); c.set(C::Feedback, 60); },
                     [](C &c) { c.set(C::Mode, 2); },
                     "Mode Flanger->Doubler", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Mix, 100); },
                     [](C &c) { c.set(C::Mix, 0); },
                     "Mix 100->0%", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 1); c.set(C::Time, 2.5); c.set(C::Feedback, 0); },
                     [](C &c) { c.set(C::Feedback, 90); },
                     "Feedback 0->90% (Flanger)", 0.05);
        measureClick([](C &c) { c.set(C::Mode, 1); c.set(C::Time, 2.5); c.set(C::Feedback, 80); c.set(C::Invert, 0); },
                     [](C &c) { c.set(C::Invert, 1); },
                     "Invert 0->1 (Flanger)", 0.05);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Notches, 2); c.set(C::Center, 220); c.set(C::Feedback, 50); },
                     [](C &c) { c.set(C::Notches, 42); },
                     "Notches 2->42", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Output, 0); },
                     [](C &c) { c.set(C::Output, -24); },
                     "Output 0->-24 dB", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Warmth, 0); },
                     [](C &c) { c.set(C::Warmth, 100); },
                     "Warmth 0->100%", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Notches, 6); c.set(C::Center, 400); },
                     [](C &c) { c.set(C::Center, 4000); },
                     "Center 400->4000 Hz", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Notches, 6); c.set(C::Amount, 100); c.set(C::Blend, 0); },
                     [](C &c) { c.set(C::Blend, 1); },
                     "Blend 0->100%", 0.04);
        measureClick([](C &c) { c.set(C::Mode, 0); c.set(C::Center, 220); c.set(C::SafeBass, 1000); c.set(C::SafeBassOn, 0); },
                     [](C &c) { c.set(C::SafeBassOn, 1); },
                     "SafeBassOn 0->1", 0.04);
    }
    // 2. readDelay must never read unwritten ring[write] (300 ms stale sample) when 1 < delay < 2.
    for (const int mode : {1, 2}) {
        C c;
        c.set(C::Mode, mode);
        c.set(C::Time, 0.1);
        c.set(C::Amount, 100);
        c.set(C::Feedback, 0);
        c.set(C::Mix, 100);
        // Hold fractional delay in (1, 2) samples across frame 14404 (one ring wrap = 300 ms):
        // Flanger: d = 0.1 * (1 - 0.9*(mod+1)*0.5) * 48 -> mod = +0.6 gives d = 1.344 samples.
        // Doubler: d = 0.1 * (1 + 0.8*mod) * 48 -> mod = -0.85 gives d = 1.536 samples.
        c.set(C::Wave, 1);
        c.set(C::Rate, 0.01);
        c.set(C::LfoOffset, mode == 1 ? 144.0 : 12.0);
        c.prepare(48000);
        constexpr std::size_t kLen = 20000;
        std::vector<float> in(kLen, 0.f), ol(kLen), orr(kLen);
        for (std::size_t i = 0; i < 500; ++i)
            in[i] = static_cast<float>(0.5 * std::sin(2 * pi * 220.0 * static_cast<double>(i) / 48000.0));
        for (std::size_t pos = 0; pos < kLen; pos += 64) {
            const auto n = std::min<std::size_t>(64, kLen - pos);
            c.process(in.data() + pos, in.data() + pos, ol.data() + pos, orr.data() + pos, n);
        }
        float phantomPeak = 0.f;
        for (std::size_t i = 2000; i < kLen; ++i)
            phantomPeak = std::max({phantomPeak, std::abs(ol[i]), std::abs(orr[i])});
        std::printf("METRIC Phaser-Flanger mode %d phantom echo peak=%.6f\n",
                    mode, static_cast<double>(phantomPeak));
        check(phantomPeak < 1e-6f,
              mode == 1 ? "Flanger Time=0.1ms Amount=100% Feedback=0% emits no 300ms phantom echo"
                        : "Doubler Time=0.1ms Amount=100% Feedback=0% emits no 300ms phantom echo");
    }
    // 3. Mid-stream transitions stay bit-identical across block partitions 32..4096.
    {
        const auto x = tone(330);
        std::vector<float> expected;
        for (const std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
            C c;
            c.set(C::Mode, 0);
            c.set(C::Notches, 2);
            c.set(C::Time, 2.5);
            c.prepare(48000);
            std::vector<float> ol(x.size()), orr(x.size());
            std::size_t pos = 0;
            while (pos < x.size()) {
                if (pos == 4096) { c.set(C::Notches, 12); c.set(C::Center, 2400); c.set(C::Warmth, 80); }
                if (pos == 8192) { c.set(C::Mode, 1); c.set(C::Time, 15.0); c.set(C::Feedback, 70); }
                if (pos == 12288) { c.set(C::Invert, 1); c.set(C::Mix, 50); c.set(C::Output, -6); }
                const std::size_t nextEvent = pos < 4096 ? 4096 : (pos < 8192 ? 8192 : (pos < 12288 ? 12288 : x.size()));
                const auto n = std::min({block, nextEvent - pos, x.size() - pos});
                c.process(x.data() + pos, x.data() + pos, ol.data() + pos, orr.data() + pos, n);
                pos += n;
            }
            if (expected.empty()) expected = ol;
            check(ol == expected, "mid-stream transitions stay bit-identical across blocks 32..4096");
        }
    }
}
int main() {
    liveDefault();
    measurements();
    liveRangesAndModes();
    partitions();
    reviewRegressions();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
