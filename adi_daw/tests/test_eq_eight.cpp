// SPDX-License-Identifier: MIT
#include "adi/dsp/eq_eight.hpp"
#include "high_rate_tone.hpp"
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
using Core = adi::dsp::EqEight;
using C = Core;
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
std::vector<float> render(Core &c, const std::vector<float> &in, std::size_t block = 64) {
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
void band(C &c, int which, int type, double freq, double db = 0, double q = .70710678,
          int channel = 0) {
    const int i = channel * 40 + which * 5;
    c.set(static_cast<C::Param>(i), 1);
    c.set(static_cast<C::Param>(i + 1), type);
    c.set(static_cast<C::Param>(i + 2), freq);
    c.set(static_cast<C::Param>(i + 3), db);
    c.set(static_cast<C::Param>(i + 4), q);
}
// DEV-22: Live 12.4's EQ Eight browser default, per curve (A, B) and band:
// on, type (the menu's order, Live's own), frequency. Every gain 0 dB, every
// Q 0.7071; Stereo, Edit A, Adaptive Q on, Scale 100 %, Output 0 dB, HQ off.
struct LiveBand { int on, type; double hz; };
constexpr LiveBand kLiveDefault[2][8] = {
    {{1, 2, 30}, {1, 3, 200}, {1, 3, 1000}, {1, 5, 5000},
     {0, 3, 100}, {0, 3, 10000}, {0, 3, 5000}, {0, 6, 18000}},
    {{0, 1, 40}, {0, 2, 200}, {1, 3, 100}, {1, 3, 500},
     {1, 3, 2000}, {1, 3, 10000}, {0, 5, 5000}, {0, 6, 18000}},
};
constexpr double kLiveGlobal[7] = {0, 0, 1, 100, 0, 0, 0};
double liveDefault(int id) {
    if (id >= 80) return kLiveGlobal[id - 80];
    const auto& b = kLiveDefault[id / 40][(id % 40) / 5];
    switch (id % 5) {
    case 0: return b.on;
    case 1: return b.type;
    case 2: return b.hz;
    case 3: return 0;
    default: return .70710678;
    }
}
bool transparent(C& eq, const std::vector<float>& x) {
    const auto y = render(eq, x);
    return eq.latency() == 64 && std::equal(y.begin()+64, y.end(), x.begin());
}
void liveDefaults() {
    C eq;
    int wrong = 0;
    for (int id = 0; id < C::Count; ++id)
        if (std::abs(eq.value(static_cast<std::size_t>(id)) - liveDefault(id)) > 1e-6) {
            std::printf("  parameter %d: %g, Live %g\n", id, eq.value(static_cast<std::size_t>(id)), liveDefault(id));
            ++wrong;
        }
    check(wrong == 0, "every native default is Live 12.4's (DEV-22)");
    auto x = tone(1000, .1);
    C fresh;
    fresh.prepare(48000);
    check(transparent(fresh, x), "Live's default curve (all gains 0 dB) is bit-exact unity");
}
void rapidModes() {
    C eq;
    band(eq, 0, C::Peak, 220, 6);
    eq.set(C::Audition, 1);
    eq.prepare(48000);
    auto x = tone(220, .5);
    std::vector<float> l(x.size()), r(x.size()), zero(x.size());
    eq.process(x.data(), zero.data(), l.data(), r.data(), 12000);
    for (std::size_t block=0; block<12; ++block) {
        eq.set(C::Mode, block % 2 == 0 ? 2 : 0);
        const auto offset = 12000 + 64 * block;
        eq.process(x.data()+offset, zero.data(), l.data()+offset, r.data()+offset, 64);
    }
    double step = 0;
    for (std::size_t i=12000; i<12768; ++i)
        step = std::max(step, std::abs(double(r[i])-r[i-1]));
    check(step < .025, "repeated Mode edits keep the active crossfade continuous");
}
void liveEdits() {
    for (int quality : {0, 1}) {
        for (const auto type : {C::LowCut12, C::LowShelf, C::Peak, C::Notch, C::HighShelf, C::HighCut12}) {
            C eq;
            eq.set(C::HiQuality, quality);
            band(eq, 0, C::LowCut48, 220);
            eq.prepare(48000);
            const auto x = tone(220, .5);
            std::vector<float> l(x.size()), r(x.size());
            constexpr std::size_t at = 12000; // old cascade jumped 11 samples later
            eq.process(x.data(), x.data(), l.data(), r.data(), at);
            eq.set(static_cast<C::Param>(1), type);
            eq.process(x.data()+at, x.data()+at, l.data()+at, r.data()+at, 1200);
            double step = 0;
            for (std::size_t i = at; i < at + 1200; ++i)
                step = std::max({step, std::abs(double(l[i])-l[i-1]), std::abs(double(r[i])-r[i-1])});
            std::printf("HQ %d LowCut48 -> %d max step %.6f\n", quality, int(type), step);
            check(step < .029, "removing three active cut sections keeps the transition continuous");
        }
        for (const auto control : {static_cast<C::Param>(3), C::Audition, C::Scale, C::Mode, C::HiQuality}) {
            C eq;
            eq.set(C::HiQuality, quality);
            band(eq, 0, C::Peak, 220, control == C::Scale ? 12 : control == C::Audition ? 0 : 6);
            if (control == C::Mode) eq.set(C::Audition, 1);
            eq.prepare(48000);
            const auto x = tone(220, .5);
            std::vector<float> l(x.size()), r(x.size()), zero(x.size());
            const auto run = [&](std::size_t at, std::size_t count) {
                eq.process(x.data()+at, zero.data()+at, l.data()+at, r.data()+at, count);
            };
            run(0, 12055);
            const double target = control == C::HiQuality ? 1-quality : control == C::Mode ? 2 :
                                  control == C::Audition ? 1 : 0;
            eq.set(control, target);
            run(12055, 2400);
            const bool stable = eq.latency() == 64;
            eq.set(control, control == 3 ? .1 : control == C::Scale ? 100 : control == C::HiQuality ? quality : 0);
            run(14455, 2400);
            double step = 0;
            for (std::size_t i=12055; i<16855; ++i)
                step = std::max({step, std::abs(double(l[i])-l[i-1]), std::abs(double(r[i])-r[i-1])});
            std::printf("HQ %d control %d max step %.6f\n", quality, int(control), step);
            check(stable && eq.latency() == 64 && step < (control == C::Scale ? .075 : .045),
                  "live edit keeps latency constant and avoids a discontinuity");
        }
    }
}
void stackedCutoffs() {
    for (int quality : {0, 1}) {
        C eq;
        eq.set(C::HiQuality, quality);
        for (int i = 0; i < 8; ++i)
            band(eq, i, C::HighCut48, 1000, 0, 18);
        eq.prepare(48000);
        const auto out = render(eq, tone(1000, .5));
        check(std::all_of(out.begin(), out.end(), [](float v) { return std::isfinite(v); }),
              "stacked resonances cannot overflow the float output");
    }
}
void highQualityResponse() {
    auto db = [](C::Type type, double centre, double gain, double q, double hz) {
        C eq;
        eq.set(C::AdaptiveQ, 0);
        eq.set(C::HiQuality, 1);
        band(eq, 0, type, centre, gain, q);
        eq.prepare(48000);
        const double result = 20 * std::log10(bin(render(eq, tone(hz, .1)), hz) / .1);
        std::printf("HQ type %d at %.0f Hz: %.3f dB\n", int(type), hz, result);
        return result;
    };
    check(db(C::Notch, 18000, 0, 4, 18000) < -95, "18 kHz notch rejects its image");
    check(db(C::LowCut48, 16000, 0, .70710678, 1000) < -100, "HQ low cut rejects the deep stopband");
    check(db(C::LowCut48, 16000, 0, .70710678, 12000) < -22, "HQ low cut preserves its skirt");
    for (double gain : {-12., 12.})
        check(std::abs(db(C::Peak, 18000, gain, 2, 18000) - gain) < .05, "HQ peak centre gain");
    check(db(C::HighShelf, 16000, 12, .70710678, 22000) > 9., "HQ keeps the upper shelf");
}
void measurements() {
    auto x = tone(1000, .1);
    C flat;
    flat.prepare(48000);
    check(transparent(flat, x), "zero-gain EQ is bit-exact unity");
    C peak;
    peak.set(C::AdaptiveQ, 0);
    band(peak, 0, C::Peak, 1000, 6);
    peak.prepare(48000);
    auto boosted = render(peak, x);
    check(bin(boosted, 7011) < 1e-7, "EQ far floor first");
    check(std::abs(bin(boosted, 1000) - .1 * std::pow(10., 6. / 20)) < 1e-5,
          "Surge peak reaches specified centre gain");
    band(peak, 1, C::Peak, 1000, 6);
    peak.prepare(48000);
    check(std::abs(bin(render(peak, x), 1000) - .1 * std::pow(10., 12. / 20)) < 1e-5,
          "identical bands sum in dB");
    peak.set(C::Scale, 0);
    peak.prepare(48000);
    check(transparent(peak, x), "Scale zero neutralises gain bands");
    auto magnitude = [&](int type, double hz) {
        C c;
        c.set(C::AdaptiveQ, 0);
        band(c, 0, type, 1000, 6);
        c.prepare(48000);
        return bin(render(c, tone(hz, .1)), hz);
    };
    check(magnitude(C::LowShelf, 50) > .19 && magnitude(C::LowShelf, 10000) < .101,
          "low shelf boosts low end only");
    check(magnitude(C::HighShelf, 10000) > .19 && magnitude(C::HighShelf, 50) < .101,
          "high shelf boosts high end only");
    check(magnitude(C::Notch, 1000) < 1e-6, "notch rejects centre");
    const auto low12 = 20 * std::log10(magnitude(C::LowCut12, 200) / magnitude(C::LowCut12, 100));
    const auto low48 = 20 * std::log10(magnitude(C::LowCut48, 200) / magnitude(C::LowCut48, 100));
    const auto high12 =
        20 * std::log10(magnitude(C::HighCut12, 2000) / magnitude(C::HighCut12, 4000));
    const auto high48 =
        20 * std::log10(magnitude(C::HighCut48, 2000) / magnitude(C::HighCut48, 4000));
    std::printf("METRIC slopes low %.6f %.6f high %.6f %.6f\n", low12, low48, high12, high48);
    check(std::abs(low12 - 12) < .3 && std::abs(low48 - 48) < .4,
          "12/48 dB low-cut slopes measured one octave");
    check(high12 > 11 && high12 < 13 && high48 > 47 && high48 < 51,
          "12/48 dB high-cut slopes measured one octave");
    C stereo;
    stereo.set(C::Mode, 1);
    stereo.set(C::AdaptiveQ, 0);
    band(stereo, 0, C::Peak, 1000, 6);
    stereo.prepare(48000);
    std::vector<float> l(x.size()), r(x.size());
    stereo.process(x.data(), x.data(), l.data(), r.data(), x.size());
    check(bin(l, 1000) > bin(r, 1000) * 1.99, "LR curve affects only left");
    stereo.set(C::Mode, 2);
    stereo.prepare(48000);
    stereo.process(x.data(), x.data(), l.data(), r.data(), x.size());
    check(l == r && bin(l, 1000) > .199, "MS mid curve boosts correlated stereo");
    std::vector<float> anti = x;
    for (auto &v : anti)
        v = -v;
    stereo.prepare(48000);
    stereo.process(x.data(), anti.data(), l.data(), r.data(), x.size());
    check(std::abs(bin(l, 1000) - .1) < 1e-6, "MS side bypasses mid-only boost");
    C adapt;
    band(adapt, 0, C::Peak, 1000, 15, 1);
    adapt.set(C::AdaptiveQ, 0);
    adapt.prepare(48000);
    const auto wide = bin(render(adapt, tone(1500, .1)), 1500);
    adapt.set(C::AdaptiveQ, 1);
    adapt.prepare(48000);
    check(bin(render(adapt, tone(1500, .1)), 1500) < wide, "Adaptive Q tightens boosted peak");
    C controls;
    controls.set(C::AdaptiveQ, 0);
    band(controls, 0, C::Notch, 1000, 6);
    band(controls, 1, C::Peak, 1000, 6);
    controls.set(C::Audition, 1);
    controls.prepare(48000);
    check(std::abs(bin(render(controls, x), 1000) - .1) < 1e-5,
          "audition passes the selected centre even for a notch");
    check(bin(render(controls, tone(100, .1)), 100) < .02 &&
              bin(render(controls, tone(10000, .1)), 10000) < .02,
          "audition suppresses frequencies on both sides");
    controls.set(C::Mode, 1);
    controls.set(C::Edit, 1);
    band(controls, 0, C::HighCut12, 2000, 0, .70710678, 1);
    controls.prepare(48000);
    const auto editB = tone(2000, .1);
    controls.process(editB.data(), editB.data(), l.data(), r.data(), editB.size());
    check(bin(l, 2000) == 0 && std::abs(bin(r, 2000) - .1) < 1e-5,
          "L/R auditions the edited right channel alone");
    controls.set(C::Edit, 0);
    controls.prepare(48000);
    controls.process(x.data(), x.data(), l.data(), r.data(), x.size());
    check(bin(r, 1000) == 0 && bin(l, 1000) > .099, "L/R can solo the left channel");
    controls.set(C::Mode, 2);
    controls.set(C::Edit, 1);
    controls.prepare(48000);
    controls.process(editB.data(), editB.data(), l.data(), r.data(), editB.size());
    check(bin(l, 2000) == 0 && bin(r, 2000) == 0, "Side audition rejects pure Mid");
    controls.process(x.data(), anti.data(), l.data(), r.data(), x.size());
    check(bin(l, 1000) > .01 && l[48001] == -r[48001], "Side audition retains opposite polarity");
    controls.set(C::Edit, 0);
    controls.prepare(48000);
    controls.process(x.data(), anti.data(), l.data(), r.data(), x.size());
    check(bin(l, 1000) == 0 && bin(r, 1000) == 0, "Mid audition rejects pure Side");
    controls.set(C::Mode, 0);
    controls.set(static_cast<C::Param>(0), 0);
    controls.set(static_cast<C::Param>(5), 0);
    controls.prepare(48000);
    check(transparent(controls, x), "disabled audition band leaves dry signal");
    controls.set(C::Output, -6);
    controls.prepare(48000);
    check(std::abs(bin(render(controls, x), 1000) - .1 * std::pow(10., -6. / 20)) < 1e-5,
          "global output gain applies independently");

    C hq;
    hq.set(C::HiQuality, 1);
    hq.prepare(48000);
    std::vector<float> impulse(128);
    impulse[0] = 1;
    auto expected = impulse;
    expected[0] = 0;
    expected[64] = 1;
    check(hq.latency() == 64 && render(hq, impulse) == expected,
          "flat HQ is exactly the reported delay with no pre-echo");
    check(transparent(hq, tone(20000, .1)), "flat HQ preserves the top end");
    band(hq, 0, C::Peak, 1000, 6);
    hq.prepare(48000);
    auto delayed = render(hq, impulse);
    const auto at = std::max_element(delayed.begin(), delayed.end()) - delayed.begin();
    check(at == hq.latency() && at == 64, "non-flat HQ impulse aligns with the reported delay");
    check(std::abs(bin(render(hq, x), 1000) - .1 * std::pow(10., 6. / 20)) < .0002,
          "active HQ still applies the requested centre boost");
    hq.set(C::Scale, 0);
    (void)render(hq, x);
    check(hq.latency() == 64 && transparent(hq, impulse),
          "settled flat HQ is transparent");
    band(hq, 0, C::LowCut12, 1000);
    check(hq.latency() == 64, "a cut does not change HQ latency");
    C toggled;
    band(toggled, 0, C::Peak, 1000, 6);
    toggled.prepare(48000);
    (void)render(toggled, x);
    toggled.set(C::Scale, 0);
    toggled.set(C::HiQuality, 1);
    (void)render(toggled, x);
    check(transparent(toggled, impulse), "entering flat HQ settles to unity");
    toggled.set(C::HiQuality, 0);
    check(transparent(toggled, impulse), "leaving flat HQ does not replay old native filter history");
    for (int quality : {0, 1}) {
        C base;
        band(base, 0, C::Peak, 1200, 9);
        base.set(C::HiQuality, quality);
        base.prepare(48000);
        const auto reference = render(base, x, 32);
        for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
            C same;
            band(same, 0, C::Peak, 1200, 9);
            same.set(C::HiQuality, quality);
            same.prepare(48000);
            check(render(same, x, block) == reference, "EQ stream identical across all block sizes");
        }
    }
    std::vector<float> input(4096, .1f), out(4096), right(4096);
    allocations = 0;
    counting = true;
    hq.process(input.data(), input.data(), out.data(), right.data(), input.size());
    counting = false;
    check(allocations == 0, "HQ EQ process allocates zero");
    for (int type = 0; type < 8; ++type) {
        C edge;
        band(edge, 0, type, 22000, 15, 18);
        edge.prepare(48000);
        const auto v = render(edge, x);
        check(std::all_of(v.begin(), v.end(), [](float f) { return std::isfinite(f); }),
              "extreme response remains finite");
    }
}
} // namespace
int main() {
    stackedCutoffs();
    highQualityResponse();
    liveDefaults();
    rapidModes();
    liveEdits();
    measurements();
    {
        C eq;
        band(eq, 0, C::Peak, 4000, 12, 4.0);
        eq.prepare(768000);
        const double at4k = adi::test::tailRms(render(eq, adi::test::tone768(4000, 0.25)));
        eq.prepare(768000);
        const double at8k = adi::test::tailRms(render(eq, adi::test::tone768(8000, 0.25)));
        check(at4k > at8k * 2.5, "EQ Eight 768 kHz Peak centers at 4 kHz instead of an octave high at 8 kHz");
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
