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
int main() {
    liveDefault();
    measurements();
    liveRangesAndModes();
    partitions();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
