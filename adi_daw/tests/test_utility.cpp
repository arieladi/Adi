// SPDX-License-Identifier: MIT
#include "adi/dsp/utility.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numbers>
#include <vector>
namespace {
bool counting = false;
std::size_t allocs = 0;
int checks = 0, failures = 0;
} // namespace
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if (counting)
        ++allocs;
}
namespace {
using U = adi::dsp::Utility;
void check(bool ok, const char *what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", what);
    }
}
std::array<float, 2> point(U &u, float l = 0.6f, float r = 0.2f) {
    std::array<float, 2> o{};
    u.process(&l, &r, &o[0], &o[1], 1);
    return o;
}
bool near(double a, double b) { return std::abs(a - b) < 1e-6; }
void switches() {
    for (const auto param : {U::PhaseL, U::PhaseR, U::Width, U::Channel, U::Mono, U::BassMono,
                             U::BassAudition, U::MidSide, U::MidSideMode}) {
        U u;
        u.prepare(48000);
        if (param == U::BassAudition) u.set(U::BassMono, 1);
        if (param == U::MidSideMode) u.set(U::MidSide, 100);
        if (param == U::MidSide) u.set(U::MidSideMode, 1);
        const auto input = [param](int i) {
            return param == U::BassAudition ? static_cast<float>(.5 * std::cos(i * std::numbers::pi / 120)) : .5f;
        };
        std::array<float,2> last{};
        for (int i=0; i<2400; ++i) last = point(u, input(i), -.1f);
        const auto before = last;
        u.set(param, param == U::Channel ? 2 : param == U::Width ? 400 : param == U::MidSide ? 100 : 1);
        float step = 0;
        for (int i=0; i<240; ++i) {
            const auto now = point(u, input(i), -.1f);
            step = std::max({step, std::abs(now[0]-last[0]), std::abs(now[1]-last[1])});
            last = now;
        }
        check(step < .01f && std::abs(last[0]-before[0])+std::abs(last[1]-before[1]) > .09f,
              "Utility route changes move continuously over 5 ms");
    }
}
void channelSweep() {
    U u;
    u.prepare(48000);
    constexpr float expected[][2] = {{.6f,.6f}, {.6f,.2f}, {.2f,.2f}, {.2f,.6f}};
    for (int step = 0; step <= 6; ++step) {
        u.set(U::Channel, step / 2.);
        for (int i = 0; i < 240; ++i) point(u);
        const auto out = point(u);
        const auto &pair = expected[(step + 1) / 2];
        check(near(out[0], pair[0]) && near(out[1], pair[1]), "Left, Stereo, Right, Swap at 1/6, 1/2 and 5/6");
    }
}
void routing() {
    U u;
    u.prepare(48000);
    const auto settled = [&] {
        for (int i=0; i<239; ++i) point(u);
        return point(u);
    };
    auto o = settled();
    check(near(o[0], .6) && near(o[1], .2), "default exact stereo unity");
    u.set(U::Channel, 1);
    check(settled() == o, "default Channel is code 1, Stereo");
    u.set(U::PhaseL, 1);
    o = settled();
    check(near(o[0], -.6) && near(o[1], .2), "independent left polarity");
    u.set(U::PhaseL, 0);
    u.set(U::PhaseR, 1);
    o = settled();
    check(near(o[0], .6) && near(o[1], -.2), "independent right polarity");
    u.set(U::PhaseR, 0);
    u.set(U::Channel, 0);
    o = settled();
    check(near(o[0], .6) && o[0] == o[1], "Left copies left to both");
    u.set(U::Width, 0);
    u.set(U::MidSideMode, 1);
    u.set(U::MidSide, 100);
    o = settled();
    check(near(o[0], .6) && o[0] == o[1], "Left bypasses Width and MidSide");
    u.set(U::Channel, 2);
    o = settled();
    check(near(o[0], .2) && o[0] == o[1], "Right bypasses Width and MidSide");
    u.set(U::MidSideMode, 0);
    u.set(U::Width, 100);
    u.set(U::Channel, 3);
    o = settled();
    check(near(o[0], .2) && near(o[1], .6), "Swap exchanges channels");
    u.set(U::Channel, 1);
    u.set(U::Width, 0);
    o = settled();
    check(near(o[0], .4) && o[0] == o[1], "zero width sums mono");
    u.set(U::Width, 200);
    o = settled();
    check(near(o[0], .8) && near(o[1], 0), "200 percent doubles side only");
    u.set(U::MidSideMode, 1);
    u.set(U::MidSide, -100);
    o = settled();
    check(near(o[0], .4) && o[0] == o[1], "100M retains mid only");
    u.set(U::MidSide, 100);
    o = settled();
    check(near(o[0], .2) && near(o[1], -.2), "100S retains opposite-polarity side only");
    u.set(U::Mono, 1);
    o = settled();
    check(near(o[0], .4) && o[0] == o[1], "Mono overrides Width and Mid/Side");
    U gain;
    gain.set(U::Gain, 35);
    gain.prepare(48000);
    o = point(gain, .01f, .01f);
    check(near(o[0], .01 * std::pow(10., 35. / 20)), "gain reaches +35 dB");
    gain.set(U::Gain, -120);
    gain.prepare(48000);
    o = point(gain);
    check(o[0] == 0 && o[1] == 0, "negative infinity endpoint is exact silence");
    gain.set(U::Gain, 0);
    gain.set(U::Balance, 100);
    gain.prepare(48000);
    o = point(gain);
    check(o[0] == 0 && near(o[1], .2), "full right balance preserves right and mutes left");
    gain.set(U::Balance, -100);
    gain.prepare(48000);
    o = point(gain);
    check(near(o[0], .6) && o[1] == 0, "full left balance");
    gain.set(U::Mute, 1);
    o = point(gain);
    check(o[0] > .59f && o[0] < .6f && o[1] == 0, "Mute ramps down from the current level");
    for (int i = 0; i < 12000; ++i) o = point(gain);
    check(o[0] == 0 && o[1] == 0, "Mute settles at exact silence");
    gain.set(U::Mute, 0);
    o = point(gain);
    check(o[0] > 0 && o[0] < .01f && o[1] == 0, "Unmute ramps up from silence");
}
void filters() {
    for (double rate : {48000., 96000.}) {
        U u;
        u.prepare(rate);
        u.set(U::DC, 1);
        std::array<float, 2> o{};
        for (int i = 0; i < static_cast<int>(rate); ++i)
            o = point(u, .3f, .3f);
        check(std::abs(o[0]) < 1e-10, "DC offset decays at both sample rates");
        u.prepare(rate);
        u.set(U::DC, 0);
        u.set(U::BassMono, 1);
        u.set(U::BassFreq, 500);
        double low = 0, high = 0;
        for (int i = 0; i < static_cast<int>(rate); ++i) {
            const float x = static_cast<float>(.3 * std::sin(2 * std::numbers::pi * 5 * i / rate));
            o = point(u, x, -x);
            if (i > static_cast<int>(rate / 2))
                low += o[0] * o[0];
        }
        u.prepare(rate);
        for (int i = 0; i < static_cast<int>(rate); ++i) {
            const float x =
                static_cast<float>(.3 * std::sin(2 * std::numbers::pi * 8000 * i / rate));
            o = point(u, x, -x);
            if (i > static_cast<int>(rate / 2))
                high += o[0] * o[0];
        }
        check(low < high * .002, "Bass Mono rejects sub-bass side while preserving treble side");
        const auto sideGain = [&](double hz) {
            u.prepare(rate);
            double input = 0, output = 0;
            for (int i = 0; i < static_cast<int>(rate); ++i) {
                const float x = static_cast<float>(std::sin(2 * std::numbers::pi * hz * i / rate));
                const auto filtered = point(u, x, -x);
                if (i >= static_cast<int>(rate / 2)) {
                    input += x * x;
                    output += filtered[0] * filtered[0];
                }
            }
            return std::sqrt(output / input);
        };
        check(std::abs(sideGain(500) - std::numbers::sqrt2 / 2) < .001 &&
              sideGain(1000) < 1 && sideGain(2000) < 1,
              "Bass Mono has a monotonic high-pass side without a crossover bump");
        u.prepare(rate);
        bool exact = true;
        for (int i = 0; i < 10000; ++i) {
            float x = static_cast<float>(std::sin(i * .02));
            o = point(u, x, x);
            exact &= near(o[0], x) && near(o[1], x);
        }
        check(exact, "complementary split preserves the entire mid signal");
        u.set(U::BassAudition, 1);
        u.prepare(rate);
        double energy = 0;
        for (int i = 0; i < static_cast<int>(rate); ++i) {
            float x = static_cast<float>(.3 * std::sin(2 * std::numbers::pi * 8000 * i / rate));
            o = point(u, x, x);
            if (i > 1000)
                energy += o[0] * o[0];
        }
        check(energy / rate < 1e-5, "Bass audition isolates low band");
        u.set(U::Mono, 1);
        u.prepare(rate);
        check(point(u, .6f, .2f) == std::array{.4f, .4f},
              "Mono bypasses Bass Mono and its audition without changing their settings");
    }
}
void partitions() {
    std::vector<float> l(16384), r(l.size()), ol(l.size()), orr(l.size()), expected;
    for (std::size_t i = 0; i < l.size(); ++i) {
        l[i] = static_cast<float>(.3 * std::sin(static_cast<double>(i) * .017));
        r[i] = static_cast<float>(.2 * std::cos(static_cast<double>(i) * .037));
    }
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        U u;
        u.prepare(48000);
        u.set(U::BassMono, 1);
        u.set(U::DC, 1);
        u.set(U::Width, 170);
        allocs = 0;
        counting = true;
        for (std::size_t i = 0; i < l.size(); i += block)
            u.process(l.data() + i, r.data() + i, ol.data() + i, orr.data() + i,
                      std::min(block, l.size() - i));
        counting = false;
        check(allocs == 0, "zero process allocations");
        if (expected.empty())
            expected = ol;
        check(ol == expected, "identical blocks 32 through 4096");
    }
    U u;
    u.prepare(48000);
    u.set(U::Mute, 1);
    u.process(l.data(), r.data(), l.data(), r.data(), l.size());
    check(std::all_of(l.begin(), l.end(), [](float v) { return v == 0; }),
          "in-place processing handles Pd buffer reuse");
}
} // namespace
int main() {
    switches();
    channelSweep();
    routing();
    filters();
    partitions();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
