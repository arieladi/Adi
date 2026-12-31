// SPDX-License-Identifier: MIT
#include "test_groups.hpp"
#include "adi/dsp/auto_filter.hpp"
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
using Core = adi::dsp::AutoFilter;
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
// SC-480: the original Frequency is the high cut. The low cut is appended
// after all existing declarations, including sidechain controls.
void lowHigh() {
    constexpr auto lowCut = C::LowCut;
    const auto signal = tone(1000, .2);
    const auto side = tone(125, .45);
    const auto run = [&](int type, int circuit, double hz, double low, const std::vector<float> &input,
                         double amount, double envelope, std::size_t block) {
        C f;
        f.set(C::Type, type);
        f.set(C::Circuit, circuit);
        f.set(C::Frequency, hz);
        f.set(lowCut, low);
        f.set(C::LfoAmount, amount);
        f.set(C::External, 1);
        f.set(C::Envelope, envelope);
        f.prepare(48000);
        std::vector<float> out(input.size()), other(input.size());
        for (std::size_t i = 0; i < input.size(); i += block)
            f.process(input.data() + i, input.data() + i, out.data() + i, other.data() + i,
                      std::min(block, input.size() - i), side.data() + i, side.data() + i);
        return out;
    };
    const auto gain = [&](double low, double high) {
        return bin(run(C::LowHigh, 0, high, low, signal, 0, 0, 64), 1000);
    };
    const auto pass = gain(100, 10000);
    check(pass > .15 && gain(6000, 10000) < pass * .01 && gain(100, 150) < pass * .01,
          "SC-480: each cutoff independently removes the same midrange tone");
    for (int circuit = 0; circuit < 4; ++circuit) {
        const auto pair = run(C::LowHigh, circuit, 2100, 470, signal, 18, 22, 97);
        const auto hp = run(C::HP, circuit, 470, 20, signal, 18, 22, 64);
        const auto lp = run(C::LP, circuit, 2100, 20, hp, 18, 22, 64);
        double error = 0;
        for (std::size_t i = 0; i < lp.size(); ++i)
            error = std::max(error, std::abs(static_cast<double>(pair[i]) - lp[i]));
        check(error < 1.e-5, "SC-480: both cuts share the envelope and LFO across all circuits");
        check(pair == run(C::LowHigh, circuit, 2100, 470, signal, 18, 22, 4096),
              "SC-480: Low + High is independent of host block size");
    }
}
void liveControls() {
    const auto x = tone(1000,.2);
    for (const auto type : {C::DJ, C::Vowel}) {
        C filter;
        filter.set(C::Type,type);
        filter.set(C::Control,-40);
        filter.prepare(48000);
        const auto plain = render(filter,x);
        for (const auto param : {C::LfoAmount, C::Envelope, C::Resonance}) {
            filter.set(param,65);
            filter.prepare(48000);
            const auto changed = render(filter,x);
            double energy = 0;
            for (std::size_t i=48000; i<x.size(); ++i) {
                const double delta = changed[i]-plain[i];
                energy += delta*delta;
            }
            check(energy > .1, "DJ and Vowel respond to LFO, envelope and resonance");
            filter.set(param,0);
        }
    }
    C circuit;
    circuit.prepare(48000);
    const auto clean = render(circuit,x);
    circuit.set(C::Circuit,1);
    circuit.prepare(48000);
    check(bin(render(circuit,x),3000) > bin(clean,3000)+1e-5, "DFM has character with Drive at zero");
    C key;
    key.set(C::SCListen,1);
    key.set(C::SCFilter,1);
    key.set(C::SCFrequency,1000);
    key.set(C::SCType,4);
    key.prepare(48000);
    check(bin(render(key,x),1000)<1e-6 && bin(render(key,tone(100,.2)),100)>.19,
          "sidechain Notch rejects its centre and passes the lows");
    const auto sweep = [&](double rate, int steps) {
        C filter;
        filter.set(C::LfoAmount,70);
        filter.set(C::Frequency,1000);
        filter.set(C::LfoWave,2);
        filter.set(C::LfoRate,rate);
        filter.set(C::Quantize,1);
        filter.set(C::Steps,steps);
        filter.prepare(48000);
        return render(filter,x);
    };
    check(sweep(.01,32)==sweep(.1,32) && sweep(40,32)!=sweep(60,32), "engine LFO rate spans 0.1 to 60 Hz");
    check(sweep(1,1)==sweep(1,2) && sweep(1,32)!=sweep(1,64), "engine Steps spans 2 to 64");
}
void response() {
    auto x = tone(1000, .2);
    C dry;
    dry.set(C::Mix, 0);
    dry.prepare(48000);
    check(render(dry, x) == x, "zero wet is exact dry");
    auto magnitude = [&](int type, double hz, int slope = C::Twelve) {
        C c;
        c.set(C::Type, type);
        c.set(C::Slope, slope);
        c.set(C::Frequency, 1000);
        c.prepare(48000);
        return bin(render(c, tone(hz, .1)), hz);
    };
    check(magnitude(C::LP, 100) > magnitude(C::LP, 10000) * 50,
          "LP passes below and rejects above cutoff");
    check(magnitude(C::HP, 10000) > magnitude(C::HP, 100) * 50,
          "HP passes above and rejects below cutoff");
    check(magnitude(C::BP, 1000) > magnitude(C::BP, 100) * 5, "BP isolates cutoff region");
    check(magnitude(C::Notch, 1000) < 1e-6, "notch rejects cutoff");
    check(magnitude(C::LP, 8000, C::TwentyFour) < magnitude(C::LP, 8000, C::Twelve) * .1,
          "24 dB cascades attenuate more than 12");
    C dj;
    dj.set(C::Type, C::DJ);
    dj.prepare(48000);
    check(render(dj, x) == x, "DJ centre is exact pass-through");
    dj.set(C::Control, -100);
    dj.prepare(48000);
    check(bin(render(dj, x), 1000) < .001, "DJ negative end low-passes");
    C crush;
    crush.set(C::Type, C::Resampling);
    crush.set(C::Frequency, 8000);
    crush.prepare(48000);
    auto aliased = render(crush, tone(5000, .3));
    check(bin(aliased, 7011) < 1e-7, "resampling floor before folded peak");
    check(bin(aliased, 3000) > .1, "resampling folds 5 kHz across 8 kHz Nyquist to 3 kHz");
    C comb;
    comb.set(C::Type, C::Comb);
    comb.set(C::Frequency, 1000);
    comb.set(C::Resonance, 0);
    comb.prepare(48000);
    std::vector<float> impulse(128);
    impulse[0] = 1;
    auto delayed = render(comb, impulse);
    check(delayed[0] == .5f && std::abs(delayed[48] - .5f) < 1e-5,
          "comb delay is one cutoff period");
    comb.set(C::Morph, 100);
    comb.prepare(48000);
    check(render(comb, impulse)[48] < -.49f, "comb Morph flips delayed polarity");
    C lfo;
    lfo.set(C::LfoAmount, 50);
    lfo.set(C::LfoMode, 2);
    lfo.set(C::LfoBeats, 1);
    lfo.tempo(120);
    lfo.prepare(48000);
    auto mod = render(lfo, x);
    check(bin(mod, 7011) < 1e-7, "synced modulation far floor first");
    check(bin(mod, 998) > .001 && bin(mod, 1002) > .001,
          "one-beat 120 BPM LFO creates 2 Hz sidebands");
    lfo.tempo(60);
    lfo.prepare(48000);
    auto slower = render(lfo, x);
    check(bin(slower, 999) > .001 && bin(slower, 1001) > .001,
          "tempo change moves sidebands to 1 Hz");
    C env;
    env.set(C::Frequency, 300);
    env.set(C::Envelope, 100);
    env.set(C::External, 1);
    env.prepare(48000);
    std::vector<float> key(x.size(), 1), zero(x.size()), left(x.size()), right(x.size());
    env.process(x.data(), x.data(), left.data(), right.data(), x.size(), key.data(), key.data());
    const auto raised = bin(left, 1000);
    env.prepare(48000);
    env.process(x.data(), x.data(), left.data(), right.data(), x.size(), zero.data(), zero.data());
    check(raised > bin(left, 1000) * 5,
          "external envelope opens filter without mixing key into audio");
    env.set(C::SCListen, 1);
    env.prepare(48000);
    auto side = tone(250, .1);
    env.process(x.data(), x.data(), left.data(), right.data(), x.size(), side.data(), side.data());
    check(left == side, "sidechain Listen exposes trigger only");
    env.set(C::SCFilter, 1);
    env.set(C::SCType, 3);
    env.set(C::SCFrequency, 100);
    env.prepare(48000);
    env.process(x.data(), x.data(), left.data(), right.data(), x.size(), side.data(), side.data());
    check(bin(left, 250) < .03, "sidechain filter shapes trigger/listen bus");
}

void blockSizes() {
    const auto x = tone(1000, .2);
    for (int type = 0; type < 10; ++type) {
        C base;
        base.set(C::Type, type);
        base.prepare(48000);
        auto expected = render(base, x, 32);
        check(
            std::all_of(expected.begin(), expected.end(), [](float v) { return std::isfinite(v); }),
            "each type stays finite");
        for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
            C other;
            other.set(C::Type, type);
            other.prepare(48000);
            check(render(other, x, block) == expected, "type output identical for all block sizes");
        }
    }
}

void silentTails() {
    // Into a silent tail: the vendored states settle at the same samples
    // whatever the host's blocks (a found defect: they settled at block ends,
    // so a 32-frame render and a 4,096-frame one parted in the tail).
    for (int circuit = 0; circuit < 4; ++circuit) {
        for (int type : {0, 1, 2, 9}) {
            std::vector<float> kick(96000);
            kick[0] = 1.f;
            std::vector<float> first;
            for (std::size_t block : {32u, 100u, 4096u}) {
                C c;
                c.set(C::Type, type);
                c.set(C::Circuit, circuit);
                c.set(C::Resonance, .5);
                c.prepare(48000);
                const auto out = render(c, kick, block);
                if (first.empty()) {
                    first = out;
                } else {
                    check(out == first, "into a silent tail, every circuit's output is identical for all block sizes");
                }
            }
        }
    }
}

void drivenCircuits() {
    const auto x = tone(1000, .2);
    for (int circuit = 0; circuit < 4; ++circuit)
        for (int type = 0; type < 5; ++type) {
            C c;
            c.set(C::Circuit, circuit);
            c.set(C::Type, type);
            c.set(C::Resonance, 95);
            c.set(C::Drive, 80);
            c.prepare(48000);
            auto result = render(c, x);
            check(
                std::all_of(result.begin(), result.end(), [](float v) { return std::isfinite(v); }),
                "all circuit/type combinations finite under drive/resonance");
        }
}

void modulation() {
    const auto x = tone(1000, .2);
    std::vector<float> key(x.size(), 1), left(x.size()), right(x.size());
    for (int wave = 0; wave < 8; ++wave) {
        C a;
        a.set(C::LfoWave, wave);
        a.set(C::LfoAmount, 80);
        a.prepare(48000);
        const auto expected = render(a, x, 32);
        C other;
        other.set(C::LfoWave, wave);
        other.set(C::LfoAmount, 80);
        other.prepare(48000);
        check(render(other, x, 4096) == expected, "all LFO waveforms deterministic across blocks");
    }
    for (int circuit = 0; circuit < 4; ++circuit) {
        double last = 1;
        for (const auto slope : {C::LegacySix, C::Twelve, C::TwentyFour, C::LegacyFortyEight}) {
            C c;
            c.set(C::Type, C::MorphFilter);
            c.set(C::Circuit, circuit);
            c.set(C::Slope, slope);
            c.set(C::Frequency, 1000);
            c.set(C::Resonance, 0);
            c.prepare(48000);
            const double response = bin(render(c, tone(8000, .01)), 8000);
            check(response < last * .4, "each circuit's morph LP slopes get progressively steeper");
            last = response;
        }
    }
    C stereo;
    stereo.set(C::LfoAmount, 80);
    stereo.set(C::StereoMode, 1);
    stereo.set(C::Spin, 100);
    stereo.prepare(48000);
    stereo.process(x.data(), x.data(), left.data(), right.data(), x.size());
    check(left != right, "Spin detunes stereo modulation");
    stereo.set(C::StereoMode, 0);
    stereo.process(x.data(), x.data(), left.data(), right.data(), x.size());
    check(std::equal(left.begin() + 48000, left.end(), right.begin() + 48000),
          "returning to Phase zero reunites the LFOs after prior Spin");
    stereo.set(C::Phase, 180);
    stereo.process(x.data(), x.data(), left.data(), right.data(), x.size());
    check(left != right, "Phase 180 produces opposite stereo modulation");
    stereo.set(C::Phase, 0);
    stereo.set(C::StereoMode, 1);
    stereo.set(C::Spin, 0);
    stereo.process(x.data(), x.data(), left.data(), right.data(), x.size());
    check(std::equal(left.begin() + 48000, left.end(), right.begin() + 48000),
          "Spin zero reunites channels after automation");
    C quant;
    quant.set(C::LfoAmount, 100);
    quant.set(C::Quantize, 1);
    quant.set(C::Steps, 2); // Sine sampled at its two zero crossings.
    quant.prepare(48000);
    C constant;
    constant.prepare(48000);
    check(render(quant, x) == render(constant, x),
          "two-step sine quantization holds the zero crossings");
    C negative;
    negative.set(C::Frequency, 1000);   // the settings this oracle was written for
    negative.set(C::Slope, C::Twelve);
    negative.set(C::Resonance, 29.2893);
    negative.set(C::External, 1);
    negative.set(C::Envelope, -100);
    negative.prepare(48000);
    negative.process(x.data(), x.data(), left.data(), right.data(), x.size(), key.data(),
                     key.data());
    check(bin(left, 1000) < .001, "negative envelope closes cutoff");
    auto holdResponse = [&](bool hold) {
        C c;
        c.set(C::External, 1);
        c.set(C::Frequency, 300);
        c.set(C::Envelope, 100);
        c.set(C::Attack, 100);
        c.set(C::Release, 1);
        c.set(C::Hold, hold ? 1 : 0);
        c.prepare(48000);
        std::vector<float> pulse(x.size());
        std::fill_n(pulse.begin(), 48, 1.f);
        c.process(x.data(), x.data(), left.data(), right.data(), x.size(), pulse.data(),
                  pulse.data());
        double energy = 0;
        for (std::size_t i = 2400; i < 4800; ++i)
            energy += left[i] * left[i];
        return energy;
    };
    check(holdResponse(true) > holdResponse(false) * 3,
          "Hold completes attack on a short trigger instead of immediately releasing");
    for (int quantization = 0; quantization < 3; ++quantization) {
        C a, b;
        for (C *c : {&a, &b}) {
            c->set(C::LfoAmount, 80);
            c->set(C::Quantize, quantization);
            c->set(C::Envelope, 50);
            c->set(C::EnvSH, 1);
            c->prepare(48000);
        }
        check(render(a, x, 32) == render(b, x, 4096),
              "LFO and envelope quantization keep sample-accurate timing across blocks");
    }
    C realtime;
    realtime.set(C::Type, C::Comb);
    realtime.prepare(48000);
    std::vector<float> small(4096, .2f), out(4096), other(4096);
    allocations = 0;
    counting = true;
    realtime.process(small.data(), small.data(), out.data(), other.data(), small.size());
    counting = false;
    check(allocations == 0, "comb process allocates zero");
}
// DEV-22: Live 12.4's Auto Filter at its browser default (LP, 24 dB, 10 kHz,
// Resonance 0, Clean), measured by the director's research at 48 kHz: six
// tones' gain and phase, and the impulse's peak. The numbers are the
// measurement; the filter that fits them to four decimals is two cascaded
// TPT state-variable low-passes with k = 2, which is what ADI's Clean core
// already is -- what had differed was the default (1 kHz, 29 %, 12 dB).
void liveDefaultParity() {
    struct Tone { double hz, gainDb, phaseDeg; };
    const Tone live[] = {{71, -0.0006370902, -1.3879114}, {223, -0.0062846744, -4.3590204},
                         {997, -0.1255291100, -19.4702341}, {3001, -1.1305380208, -58.1494047},
                         {7001, -6.0076964014, -130.9280651}, {11003, -14.5235569717, 164.6960187}};
    C c;
    c.prepare(48000);
    std::vector<float> x(96000, 0.f);
    for (const auto& t : live)
        for (std::size_t i = 0; i < x.size(); ++i)
            x[i] += static_cast<float>(0.1 * std::sin(2 * pi * t.hz * static_cast<double>(i) / 48000));
    const auto y = render(c, x);
    bool gains = true, phases = true;
    double worstDb = 0, worstDeg = 0;
    for (const auto& t : live) {
        std::complex<double> in = 0, out = 0, ph = 1;
        const auto step = std::polar(1., -2 * pi * t.hz / 48000);
        for (std::size_t i = 0; i < x.size(); ++i) {
            if (i >= 48000) {
                in += static_cast<double>(x[i]) * ph;
                out += static_cast<double>(y[i]) * ph;
            }
            ph *= step;
        }
        const auto h = out / in;
        const double db = 20 * std::log10(std::abs(h));
        double deg = std::arg(h) * 180 / pi - t.phaseDeg;
        deg = std::remainder(deg, 360.0);
        worstDb = std::max(worstDb, std::abs(db - t.gainDb));
        worstDeg = std::max(worstDeg, std::abs(deg));
        gains = gains && std::abs(db - t.gainDb) < 0.01;
        phases = phases && std::abs(deg) < 0.1;
    }
    std::printf("Live default parity: worst gain %.5f dB, worst phase %.4f deg\n", worstDb, worstDeg);
    check(gains, "Live 12.4 default: six tones' gains within 0.01 dB");
    check(phases, "Live 12.4 default: six tones' phases within 0.1 degree");

    // The impulse: Live's peak is 2 samples late at 0.2942 of the input.
    C d;
    d.prepare(48000);
    std::vector<float> imp(256, 0.f);
    imp[0] = 1.f;
    const auto r = render(d, imp);
    const auto at = static_cast<std::size_t>(std::max_element(r.begin(), r.end()) - r.begin());
    check(at == 2 && std::abs(r[at] - 0.2942240834) < 1e-3, "Live 12.4 default: impulse peak at +2, 0.2942");
}
} // namespace
#include "control_sweep.hpp"
void controlSweep() {
    adi::test::sweepControls<C>("AutoFilter.pd", [](C& d, C::Param p, std::size_t&, std::size_t&) {
        if (p != C::Frequency) d.set(C::Frequency, 300);
        if (p == C::Circuit || p == C::Clip) d.set(C::Drive, 80);
        if (p == C::Pitch || p == C::Formant) d.set(C::Type, C::Vowel);
        if (p == C::Morph) d.set(C::Type, C::MorphFilter);
        if (p == C::LowCut) {
            d.set(C::Frequency, 10000);
            d.set(C::Type, C::LowHigh);
            return;
        }
        if (p >= C::SCMix) d.set(C::External, 1);
        if (p >= C::SCFilter) d.set(C::SCListen, 1);
        if (p >= C::SCType) d.set(C::SCFilter, 1);
        if (p >= C::LfoRate && p <= C::LfoSH) d.set(C::LfoAmount, 20);
    }, check);
}

static void highSampleRate() {
    {
        // Switch from dry input to a silent external sidechain. The control
        // crossfade must last five milliseconds even above 384 kHz.
        C filter;
        filter.set(C::Mix, 0);
        filter.set(C::External, 1);
        filter.set(C::SCMix, 100);
        filter.set(C::SCFilter, 0);
        filter.prepare(768000);
        const std::vector<float> input(3841, 1.f);
        (void)render(filter, input);
        filter.set(C::SCListen, 1);
        const auto transition = render(filter, input);
        check(transition.front() == 1.f && transition[1920] == .5f && transition[3840] == 0.f,
              "Auto Filter Listen fades to the external input over 3840 samples at 768 kHz");
    }
    {
        C af;
        af.set(C::Type, C::LP);
        af.set(C::Slope, C::TwentyFour);
        af.set(C::Frequency, 1000);
        af.prepare(768000);
        const double at2k = adi::test::tailRms(render(af, adi::test::tone768(2000, 0.25)));
        const double ref = 0.25 / std::sqrt(2.0);
        check(at2k < ref * 0.2, "Auto Filter 768 kHz 1 kHz 24 dB LP cuts 2 kHz cleanly instead of shifting cutoff to 2 kHz");
    }
}

int main(int argc, char **argv) {
    adi::test::Groups groups(argc, argv, checks);
    groups.run("controls", "controlSweep", controlSweep);
    groups.run("controls", "lowHigh", lowHigh);
    groups.run("controls", "liveControls", liveControls);
    groups.run("response", "response", response);
    groups.run("blocks", "blockSizes", blockSizes);
    groups.run("tails", "silentTails", silentTails);
    groups.run("tails", "drivenCircuits", drivenCircuits);
    groups.run("response", "modulation", modulation);
    groups.run("response", "liveDefaultParity", liveDefaultParity);
    groups.run("response", "highSampleRate", highSampleRate);
    if (!groups.complete()) return 2;
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
