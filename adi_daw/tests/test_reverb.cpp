// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/dsp/live_reverb.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numbers>
#include <string>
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
using R = adi::dsp::LiveReverb;
int checks = 0, failures = 0;
void check(bool v, const char *s) {
    ++checks;
    if (!v) {
        ++failures;
        std::printf("FAIL %s\n", s);
    }
}
std::vector<float> render(R &r, const std::vector<float> &in, std::size_t block = 64) {
    std::vector<float> l(in.size()), right(in.size());
    for (std::size_t i = 0; i < in.size(); i += block)
        r.process(in.data() + i, in.data() + i, l.data() + i, right.data() + i,
                  std::min(block, in.size() - i));
    return l;
}
double energy(const std::vector<float> &a, std::size_t first = 0) {
    double e = 0;
    for (std::size_t i = first; i < a.size(); ++i)
        e += static_cast<double>(a[i]) * a[i];
    return e;
}
double rt60(const std::vector<float> &x, double sr) {
    std::vector<double> decay(x.size());
    double e = 0;
    for (std::size_t i = x.size(); i > 0; --i) {
        e += static_cast<double>(x[i - 1]) * x[i - 1];
        decay[i - 1] = e;
    }
    double sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0;
    for (std::size_t i = 0; i < x.size(); i += 64) {
        const double db = 10 * std::log10(std::max(decay[i] / decay[0], 1e-30));
        if (db > -5 || db < -35)
            continue;
        const double t = static_cast<double>(i) / sr;
        sx += t;
        sy += db;
        sxx += t * t;
        sxy += t * db;
        ++n;
    }
    // No fit (fewer than two points in the window, or a flat decay) gives 0, which fails the caller's
    // check, rather than a division by zero (C4723 in an optimised build; walk-A A25).
    const double spread = n * sxx - sx * sx;
    const double slope = spread != 0 ? (n * sxy - sx * sy) / spread : 0;
    return slope < 0 ? -60 / slope : 0;
}
void decay() {
    for (double sr : {48000., 96000.})
        for (double seconds : {0.5, 1.5, 3.}) {
            R r;
            r.prepare(sr);
            r.set(R::Mix, 100);
            r.set(R::Reflect, -60);
            r.set(R::Decay, seconds);
            std::vector<float> in(static_cast<std::size_t>(sr * (seconds * 3 + 1)));
            in[0] = 1;
            const auto out = render(r, in);
            const double measured = rt60(out, sr);
            std::printf("METRIC RT60 %.0f Hz requested %.2f measured %.5f s\n", sr, seconds,
                        measured);
            check(std::abs(measured / seconds - 1) < 0.15,
                  "Schroeder -5 to -35 dB RT60 within 15 percent");
        }
}
// The mechanism tests below start from the plain tank, as they did before
// Live's defaults (DEV-22) turned the input Lo Cut, Spin, Chorus and the
// high shelf on: each test turns on what it is about.
void plain(R& r) {
    for (auto p : {R::LowCutOn, R::SpinOn, R::ChorusOn, R::HighShelfOn}) r.set(p, 0);
}
void liveSound() {
    R r;
    plain(r);
    r.set(R::Mix, 100);
    r.set(R::Stereo, 120);
    r.set(R::Predelay, 0);
    r.set(R::Diffuse, -120);
    std::vector<float> x(48000), z(x.size()), l(x.size()), right(x.size());
    x[0] = 1;
    r.prepare(48000);
    r.process(x.data(), z.data(), l.data(), right.data(), x.size());
    check(l[0] > right[0] && energy(right) == 0, "left input keeps its position in early reflections");
    r.prepare(48000);
    r.process(z.data(), x.data(), l.data(), right.data(), x.size());
    check(right[0] > l[0] && energy(l) == 0, "right input keeps its position in early reflections");
    r.set(R::Reflect, -120);
    r.prepare(48000);
    check(energy(render(r,x)) == 0, "both wet level floors are exact silence");
    check(R::ranges[R::Scale].low == .1 && R::ranges[R::Scale].high == 8 &&
          R::ranges[R::Size].low == .22 && R::ranges[R::Size].high == 500, "Live Scale and Size limits");
    r.set(R::Diffuse, 0);
    r.set(R::Decay, 60);
    r.prepare(8000);
    std::vector<float> impulse(480000);
    impulse[0] = 1;
    const auto seconds = rt60(render(r, impulse), 8000);
    std::printf("METRIC long decay %.3f s\n", seconds);
    check(std::abs(seconds-60) < 3, "60 second decay reaches the tank");
    r.set(R::Decay, 1.2);
    const auto tail = [&](double density) {
        r.set(R::Density, density);
        r.prepare(48000);
        return render(r,x);
    };
    check(tail(40) != tail(40.5), "fractional Density changes the tank independently of Quality");
    r.set(R::LowCutOn,1);
    r.set(R::HighCutOn,1);
    r.set(R::Freq, 1000);
    r.set(R::Width, 1);
    r.set(R::Reflect,0);
    r.set(R::Diffuse,-120);
    const auto response = [&](double hz) {
        for (std::size_t i=0; i<x.size(); ++i)
            x[i]=static_cast<float>(std::sin(2*std::numbers::pi*hz*static_cast<double>(i)/48000));
        r.prepare(48000);
        return energy(render(r,x),24000);
    };
    const auto centre = response(1000);
    check(centre > 100 && response(100) < centre*.01 && response(10000) < centre*.01,
          "one-octave input band-pass rejects signals on both sides of Freq");
}
void controls() {
    std::vector<float> in(96000);
    in[0] = 1;
    R r;
    plain(r);
    r.prepare(48000);
    r.set(R::Mix, 100);
    r.set(R::Predelay, 50);
    auto out = render(r, in);
    check(std::all_of(out.begin(), out.begin() + 2400, [](float v) { return v == 0; }),
          "Predelay keeps first 50 ms silent");
    check(out[2400] != 0, "first reflection starts at Predelay");
    r.prepare(48000);
    r.set(R::HighShelfOn, 1);
    r.set(R::HighShelfDecay, 0.1);
    auto damp = render(r, in);
    check(energy(damp, 24000) < energy(out, 24000), "high shelf reduces late energy");
    r.prepare(48000);
    r.set(R::HighShelfOn, 0);
    r.set(R::Stereo, 0);
    std::vector<float> l(in.size()), right(in.size());
    r.process(in.data(), in.data(), l.data(), right.data(), in.size());
    check(l == right, "zero Stereo folds wet image to mono");
    for (int density = 0; density < 3; ++density) {
        r.prepare(48000);
        r.set(R::Quality, density);
        auto tail = render(r, in);
        check(energy(tail, 4800) > 1e-5, "every Quality has a late tail");
    }
    r.prepare(48000);
    r.set(R::Reflect, -60);
    r.set(R::Freeze, 0);
    r.process(in.data(), in.data(), l.data(), right.data(), 4800);
    r.set(R::Freeze, 1);
    r.set(R::Cut, 1);
    r.set(R::Flat, 1);
    std::vector<float> silence(192000);
    auto frozen = render(r, silence);
    const double e1 = energy(std::vector<float>(frozen.begin() + 48000, frozen.begin() + 96000)),
                 e2 = energy(std::vector<float>(frozen.begin() + 144000, frozen.end()));
    check(e2 > e1 * 0.8 && e2 < e1 * 1.2, "Freeze Flat sustains late energy");
}
void freezeAndFilters() {
    std::vector<float> impulse(4800);
    impulse[0] = 1;
    std::vector<float> silence(96000), ones(96000, 0.25f);
    R a, b;
    plain(a);
    plain(b);
    a.prepare(48000);
    b.prepare(48000);
    for (auto *r : {&a, &b}) {
        r->set(R::Mix, 100);
        r->set(R::Reflect, -60);
        (void)render(*r, impulse);
        r->set(R::Freeze, 1);
        r->set(R::Cut, 1);
    }
    const auto quiet = render(a, silence), cut = render(b, ones);
    double difference = 0;
    for (std::size_t i = 0; i < quiet.size(); ++i)
        difference = std::max(difference, std::abs(static_cast<double>(quiet[i]) - cut[i]));
    check(difference < 0.001,
          "Freeze Cut rejects new diffuse input (early path remains at -60 dB)");
    b.set(R::Cut, 0);
    auto fed = render(b, ones);
    check(energy(fed) > energy(cut) * 2, "Freeze without Cut admits new diffuse input");
    a.set(R::Flat, 0);
    a.set(R::HighShelfOn, 1);
    a.set(R::HighShelfDecay, 0.1);
    a.set(R::LowShelfOn, 1);
    a.set(R::LowShelfDecay, 0.1);
    auto absorbed = render(a, silence);
    check(energy(absorbed, 48000) < energy(quiet, 48000) * 0.9,
          "Flat off applies decay shelves while frozen");
    std::vector<float> input(48000);
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<float>(
            0.2 * std::sin(2 * std::numbers::pi * 10000 * static_cast<double>(i) / 48000));
    R r;
    r.prepare(48000);
    r.set(R::Mix, 100);
    auto unfiltered = render(r, input);
    r.prepare(48000);
    r.set(R::HighCutOn, 1);
    r.set(R::Freq, 500);
    r.set(R::Width, 2);
    auto filtered = render(r, input);
    check(energy(filtered) < energy(unfiltered) * 0.03,
          "input high cut rejects high frequency before wet paths");
}
void partition() {
    std::vector<float> in(32768);
    for (std::size_t i = 0; i < in.size(); ++i)
        in[i] = static_cast<float>(
            0.2 * std::sin(2 * std::numbers::pi * 733 * static_cast<double>(i) / 48000));
    std::vector<float> expected;
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        R r;
        r.prepare(48000);
        r.set(R::SpinOn, 1);
        r.set(R::ChorusOn, 1);
        r.set(R::HighShelfOn, 1);
        r.set(R::LowShelfOn, 1);
        auto out = render(r, in, block);
        if (expected.empty())
            expected = out;
        check(out == expected, "modulated reverb identical for all block sizes");
    }
    R r;
    r.prepare(48000);
    std::vector<float> l(in.size()), right(in.size());
    allocations = 0;
    counting = true;
    r.process(in.data(), in.data(), l.data(), right.data(), in.size());
    counting = false;
    check(allocations == 0, "reverb process allocates nothing");
}
} // namespace
// DEV-22: Live 12.4's Reverb at its browser default (Dry/Wet 55 %) puts the
// dry impulse out at 0.64945 of the input -- cos(0.55 pi/2); the square-root
// law would give 0.6708. Pre-delay keeps the wet out of that first sample.
void liveDefault() {
    R r;
    r.prepare(48000);
    std::vector<float> in(256, 0.f), l(256), rr(256);
    in[0] = 1.f;
    r.process(in.data(), in.data(), l.data(), rr.data(), in.size());
    check(std::abs(l[0] - 0.6494480371) < 2e-6, "Live default: the dry impulse is 0.64945 (sin/cos at 55 %)");
}
// DEV-22: the rest of Live 12.4's Reverb browser default, each where ADI's
// control means what Live's does (the same unit and range). Spin's amount,
// the input band, the diffusion network and Density map onto ADI controls of
// another shape and wait for the director's reading.
void liveDefaultControls() {
    struct Expect { R::Param p; double value; const char* name; };
    const Expect expected[] = {
        {R::LowCutOn, 1, "Lo Cut on"},          {R::HighCutOn, 0, "Hi Cut off"},
        {R::SpinOn, 1, "Spin on"},              {R::SpinRate, 0.2977000177, "Spin rate 0.30 Hz"},
        {R::HighShelfOn, 1, "High shelf on"},   {R::HighShelfFreq, 4500.00146, "High shelf 4.5 kHz"},
        {R::HighShelfDecay, 0.6999999881, "High shelf 0.70"},
        {R::LowShelfOn, 0, "Low shelf off"},    {R::LowShelfFreq, 90.0000076, "Low shelf 90 Hz"},
        {R::LowShelfDecay, 0.75, "Low shelf 0.75"},
        {R::ChorusOn, 1, "Chorus on"},          {R::ChorusAmount, 0.01999999955, "Chorus amount 0.02"},
        {R::ChorusRate, 0.02000000142, "Chorus rate 0.02 Hz"},
        {R::Predelay, 2.49999976, "Predelay 2.5 ms"}, {R::Size, 99.9999924, "Size 100"},
        {R::Decay, 1.20000012, "Decay 1.2 s"},  {R::Freeze, 0, "Freeze off"},
        {R::Flat, 1, "Flat on"},                {R::Cut, 1, "Cut on"},
        {R::Stereo, 100, "Stereo 100"},         {R::Reflect, 0, "Reflect 0 dB"},
        {R::Diffuse, 0, "Diffuse 0 dB"},        {R::Mix, 55.00000119, "Dry/Wet 55 %"},
    };
    for (const auto& e : expected)
        check(std::abs(R::ranges[e.p].initial - e.value) < 1e-5 * std::max(1.0, std::abs(e.value)),
              (std::string("Live default: ") + e.name).c_str());
}
void parameterChangeConsistency() {
    std::vector<float> in(2048);
    for (std::size_t i = 0; i < in.size(); ++i)
        in[i] = static_cast<float>(0.3 * std::sin(2 * std::numbers::pi * 431.0 * static_cast<double>(i) / 48000.0));
    auto runWithChange = [&](std::size_t block) {
        R r;
        r.set(R::LowShelfOn, 1);
        r.set(R::Smooth, 1);
        r.prepare(48000);
        std::vector<float> l(in.size()), rr(in.size());
        for (std::size_t i = 0; i < in.size(); i += block) {
            if (i == 512) {
                r.set(R::Size, 180);
                r.set(R::Decay, 2.4);
                r.set(R::HighShelfDecay, 0.35);
                r.set(R::LowShelfDecay, 0.4);
                r.set(R::Mix, 75);
                r.set(R::Stereo, 40);
            }
            const auto n = std::min(block, in.size() - i);
            r.process(in.data() + i, in.data() + i, l.data() + i, rr.data() + i, n);
        }
        return std::pair{l, rr};
    };
    const auto [refL, refR] = runWithChange(1);
    for (std::size_t block : {16u, 64u, 256u}) {
        const auto [l, rr] = runWithChange(block);
        check(l == refL && rr == refR, "LiveReverb stays bit-identical across block sizes and mid-stream parameter changes");
    }
}
#include "control_sweep.hpp"
int main() {
    adi::test::sweepControls<R>("Reverb.pd", [](R& d, R::Param p, std::size_t& warm, std::size_t& watch) {
        warm = 36000;
        watch = 18000;
        if (p == R::Freq || p == R::Width) d.set(R::HighCutOn, 1);
        if (p == R::Flat || p == R::Cut) d.set(R::Freeze, 1);
        if (p == R::LowShelfFreq || p == R::LowShelfDecay) d.set(R::LowShelfOn, 1);
    }, check);
    liveSound();
    liveDefault();
    liveDefaultControls();
    decay();
    controls();
    freezeAndFilters();
    partition();
    parameterChangeConsistency();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
