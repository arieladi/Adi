// SPDX-License-Identifier: MIT
#include "adi/dsp/redux.hpp"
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
using adi::dsp::Redux;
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
    Redux c;
    c.prepare(48000);
    c.setRate(8000);
    c.setBits(24);
    auto input = tone(7000);
    auto alias = render(c, input);
    check(bin(alias, 1234) < 1e-7, "alias measurement far bin first");
    check(bin(alias, 1000) > 0.35, "7 kHz folds to 1 kHz at an 8 kHz clock");
    c.prepare(48000);
    c.setRate(7500);
    input = tone(6500);
    auto fractional = render(c, input);
    check(bin(fractional, 1000) > 0.3, "fractional 6.4-sample hold folds 6.5 kHz to 1 kHz");
    c.prepare(48000);
    c.setRate(8000);
    c.setPre(1);
    input = tone(7000);
    auto pre = render(c, input);
    check(bin(pre, 1000) < bin(alias, 1000) * 0.4, "Pre limits alias input bandwidth");
    c.prepare(48000);
    c.setPre(0);
    c.setPost(1);
    input = tone(1000);
    auto post = render(c, input);
    c.prepare(48000);
    c.setPost(0);
    auto raw = render(c, input);
    check(bin(post, 7000) < bin(raw, 7000) * 0.4, "Post suppresses the 7 kHz image");
    c.prepare(48000);
    c.setPost(1);
    c.setOctave(-2);
    auto low = render(c, input);
    check(bin(low, 1000) < bin(post, 1000) * 0.7, "negative Octave lowers post cutoff");
    c.prepare(48000);
    c.setPost(0);
    c.setRate(48000);
    c.setBits(1);
    auto square = render(c, tone(1000, 0.8));
    check(std::all_of(square.begin(), square.end(),
                      [](float v) { return v == 0.f || v == 1.f || v == -1.f; }) &&
              std::any_of(square.begin(), square.end(), [](float v) { return v == 1.f; }) &&
              std::any_of(square.begin(), square.end(), [](float v) { return v == -1.f; }),
          "one bit DC Shift Off gives symmetric mid-tread levels {-1, 0, +1}");
    c.prepare(48000);
    c.setBits(4);
    input = tone(1000, 0.005);
    std::vector<float> aligned(input.size(), 0.f);
    const auto lat = static_cast<std::size_t>(c.latency());
    std::copy(input.begin(), input.end() - static_cast<std::ptrdiff_t>(lat),
              aligned.begin() + static_cast<std::ptrdiff_t>(lat));
    auto linear = render(c, input);
    c.prepare(48000);
    c.setShape(100);
    auto shaped = render(c, input);
    check(error(shaped, aligned) < error(linear, aligned) * 0.15 && bin(shaped, 1000) > 0.004,
          "Shape improves quiet-signal resolution");
    c.prepare(48000);
    c.setShape(0);
    c.setDcShift(1);
    auto offset = render(c, input);
    check(offset != linear, "DC Shift changes quantization before reduction");
    c.prepare(48000);
    c.setMix(0);
    auto dry = render(c, input);
    check(dry == aligned, "Dry/Wet zero is exact latency-aligned bypass");
    c.prepare(48000);
    c.setMix(100);
    auto wet = render(c, input);
    c.prepare(48000);
    c.setMix(50);
    auto half = render(c, input);
    check(error(half, dry) < error(wet, dry) * 0.251, "Dry/Wet interpolates amplitudes");
    std::printf("METRIC alias %.8f fractional %.8f pre %.8f post-image %.8f\n", bin(alias, 1000),
                bin(fractional, 1000), bin(pre, 1000), bin(post, 7000));
}
void continuity() {
    const auto input = tone(7311);
    std::vector<float> expected;
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        Redux c;
        c.prepare(48000);
        c.setRate(7333);
        c.setJitter(70);
        c.setShape(42);
        c.setBits(7.5);
        c.setPre(1);
        c.setPost(1);
        auto out = render(c, input, block);
        if (expected.empty())
            expected = out;
        check(out == expected, "all block partitions are sample-identical with jitter and filters");
    }
    Redux c;
    c.prepare(48000);
    c.setRate(8000);
    c.setJitter(80);
    c.setBits(24);
    std::vector<float> left(input.size()), right(input.size());
    allocations = 0;
    counting = true;
    c.process(input.data(), input.data(), left.data(), right.data(), input.size());
    counting = false;
    check(allocations == 0, "zero process allocations");
    check(error(left, right) > 0.01, "Jitter creates stereo differences");
    const double width = error(left, right);
    c.prepare(48000);
    c.setPre(1);
    c.process(input.data(), input.data(), left.data(), right.data(), input.size());
    check(error(left, right) < width * 0.4, "Pre reduces jitter width on high-frequency material");
    c.prepare(48000);
    c.setJitter(0);
    c.process(input.data(), input.data(), left.data(), right.data(), input.size());
    check(left == right, "zero jitter keeps stereo clocks locked");
    c.setRate(std::numeric_limits<double>::quiet_NaN());
    c.setBits(std::numeric_limits<double>::infinity());
    c.process(input.data(), input.data(), left.data(), right.data(), input.size());
    check(std::all_of(left.begin(), left.end(), [](float v) { return std::isfinite(v); }),
          "invalid parameter messages cannot poison audio");
}
double largestStep(const std::vector<float> &x, std::size_t start = 1) {
    double result = 0;
    for (std::size_t i = std::max<std::size_t>(1, start); i < x.size(); ++i)
        result = std::max(result, std::abs(static_cast<double>(x[i]) - x[i - 1]));
    return result;
}
void automation() {
    // A biased, quiet sine avoids the intentional 1-bit zero-crossing jump.
    // Constant-input probes below isolate automation itself from audio quantization.
    std::vector<float> input(48000), out(input.size()), right(input.size()), expected;
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<float>(
            0.37 + 0.001 * std::sin(2 * pi * 11 * static_cast<double>(i) / 48000));
    for (std::size_t block : {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u}) {
        Redux c;
        c.prepare(48000);
        c.setBits(24);
        c.setMix(0);
        allocations = 0;
        counting = true;
        std::size_t position = 0;
        while (position < input.size()) {
            // Events every 137 samples deliberately retarget before a 240-sample ramp ends.
            if (position % 137 == 0) {
                const auto event = position / 137;
                c.setBits(1. + 23. * static_cast<double>(event % 17) / 16.);
                c.setMix(static_cast<double>((event * 29) % 101));
            }
            const auto n = std::min({block, 137 - position % 137, input.size() - position});
            c.process(input.data() + position, input.data() + position, out.data() + position,
                      right.data() + position, n);
            position += n;
        }
        counting = false;
        check(allocations == 0, "automated ramps allocate nothing");
        if (expected.empty())
            expected = out;
        check(out == expected, "automated sweep is identical for blocks 32 through 4096");
        check(out == right, "both channels advance parameter ramps only once per frame");
    }
    const double sweepStep =
        largestStep(expected, static_cast<std::size_t>(Redux::kLatencySamples) + 1);
    check(sweepStep < 0.02, "automated sine sweep largest sample step stays below 0.02");
    std::ofstream file("redux-automation-render.wav", std::ios::binary);
    auto u16 = [&](std::uint16_t v) {
        for (unsigned i = 0; i < 2; ++i)
            file.put(static_cast<char>((v >> (8 * i)) & 255u));
    };
    auto u32 = [&](std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i)
            file.put(static_cast<char>((v >> (8 * i)) & 255u));
    };
    const auto bytes = static_cast<std::uint32_t>(expected.size() * sizeof(float));
    file.write("RIFF", 4);
    u32(36 + bytes);
    file.write("WAVEfmt ", 8);
    u32(16);
    u16(3);
    u16(1);
    u32(48000);
    u32(192000);
    u16(4);
    u16(32);
    file.write("data", 4);
    u32(bytes);
    for (float v : expected)
        u32(std::bit_cast<std::uint32_t>(v));
    file.flush();
    check(file.good(), "automated sweep saved as float WAV only");
    for (double sr : {48000., 96000.}) {
        const auto ramp = static_cast<std::size_t>(sr * 0.005);
        std::vector<float> dc(ramp, 0.37f), a(ramp), b(ramp);
        const std::vector<float> prime(static_cast<std::size_t>(Redux::kLatencySamples) + 1, 0.37f);
        std::vector<float> pl(prime.size()), pr(prime.size());
        Redux mix;
        mix.prepare(sr);
        mix.setRate(48000);
        mix.setBits(1);
        mix.setMix(0);
        float value = 0.37f, l = 0, r = 0;
        mix.process(prime.data(), prime.data(), pl.data(), pr.data(), prime.size());
        mix.setMix(100);
        mix.process(dc.data(), dc.data(), a.data(), b.data(), ramp);
        check(std::abs(a.front() - value) < 0.002, "Dry/Wet first ramp sample is continuous");
        check(a.back() == 0.0f, "Dry/Wet arrives exactly at its target after 5 ms");
        check(largestStep(a) < 0.002, "Dry/Wet DC automation largest step below 0.002");
        Redux bits;
        bits.prepare(sr);
        bits.setBits(24);
        bits.process(prime.data(), prime.data(), pl.data(), pr.data(), prime.size());
        l = pl.back();
        bits.setBits(1);
        bits.process(dc.data(), dc.data(), a.data(), b.data(), ramp);
        check(std::abs(a.front() - l) < 0.001, "Bits first ramp sample is continuous");
        check(a.back() == 0.0f, "Bits arrives exactly at one-bit mid-tread response after 5 ms");
        std::printf("METRIC Bits DC max step at %.0f Hz: %.9f\n", sr, largestStep(a));
        check(largestStep(a) < 0.04, "Bits DC automation largest step below 0.04");
        // An abrupt 24->1 transition is >0.12; the threshold fails without the ramp.
        check(std::abs(a.back() - l) > 0.12, "probe distinguishes the unsmoothed transition");
        bits.setBits(24);
        bits.process(dc.data(), dc.data(), a.data(), b.data(), ramp / 3);
        const float before = a[ramp / 3 - 1];
        bits.setBits(1);
        bits.process(&value, &value, &l, &r, 1);
        check(std::abs(l - before) < 0.025, "Bits retargets from the current value mid-ramp");
    }
    std::printf("METRIC Redux automated sweep largest step %.9f\n", sweepStep);
}

void crossedInPlace() {
    constexpr std::size_t frames = 257;
    std::vector<float> left(frames), right(frames), expectedLeft(frames), expectedRight(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        left[i] = static_cast<float>(0.2 * std::sin(0.047 * static_cast<double>(i)));
        right[i] = static_cast<float>(0.3 * std::cos(0.071 * static_cast<double>(i)));
    }
    const auto configure = [](Redux& core) {
        core.prepare(48000);
        core.setRate(7800);
        core.setJitter(33);
        core.setBits(7);
        core.setMix(70);
    };
    Redux reference, crossed, same;
    configure(reference); configure(crossed); configure(same);
    reference.process(left.data(), right.data(), expectedLeft.data(), expectedRight.data(), frames);
    auto crossedLeft = left, crossedRight = right;
    // d_ugen.c frees inlet signal vectors before allocating outlet vectors;
    // the first outlet can therefore reuse the right inlet, and vice versa.
    crossed.process(crossedLeft.data(), crossedRight.data(), crossedRight.data(),
                    crossedLeft.data(), frames);
    check(crossedRight == expectedLeft && crossedLeft == expectedRight,
          "crossed Pd input/output buffers retain both channel inputs");
    same.process(left.data(), right.data(), left.data(), right.data(), frames);
    check(left == expectedLeft && right == expectedRight,
          "ordinary in-place buffers match separate output buffers");
}

double correlation(const std::vector<float> &a, const std::vector<float> &b) {
    double num = 0, ea = 0, eb = 0;
    for (std::size_t i = 24000; i < a.size(); ++i) {
        const double x = a[i], y = b[i];
        num += x * y;
        ea += x * x;
        eb += y * y;
    }
    return num / std::max(std::sqrt(ea * eb), 1e-12);
}

void liveParityFaults() {
    // 1. Fractional resampling: no clock-rounding buzz at Jitter 0 for non-integer period (11025 Hz @ 48 kHz).
    {
        Redux c;
        c.prepare(48000);
        c.setRate(11025);
        c.setJitter(0);
        c.setBits(24);
        const auto in = tone(1000, 0.4);
        const auto out = render(c, in);
        const double sig = bin(out, 1000);
        const double img = bin(out, 10025);
        const double buzzLo = bin(out, 2900);
        const double buzzHi = bin(out, 4900);
        std::printf("METRIC Redux 1k@11025Hz: sig=%.5f img=%.5f buzz2900=%.6f buzz4900=%.6f\n",
                    sig, img, buzzLo, buzzHi);
        check(sig > 0.35 && img > 0.01 && buzzLo < 0.0005 && buzzHi < 0.0005,
              "fractional resampling eliminates ZOH clock-rounding buzz at Jitter 0 while preserving imaging");
    }
    // 2. Rate Off (above 40 kHz) bypasses downsampler/Pre/Post/Jitter; Bits Off (above 16) bypasses quantizer.
    {
        Redux c;
        c.prepare(48000);
        c.setRate(41000);
        c.setJitter(100);
        c.setPre(1);
        c.setPost(1);
        c.setOctave(-4);
        c.setBits(17);
        c.setShape(100);
        c.setDcShift(1);
        const auto in = tone(1000, 0.4);
        std::vector<float> aligned(in.size(), 0.f), l(in.size()), r(in.size());
        const auto lat = static_cast<std::size_t>(c.latency());
        std::copy(in.begin(), in.end() - static_cast<std::ptrdiff_t>(lat),
                  aligned.begin() + static_cast<std::ptrdiff_t>(lat));
        c.process(in.data(), in.data(), l.data(), r.data(), in.size());
        check(l == aligned && r == aligned,
              "Rate Off (>40 kHz) and Bits Off (>16) bypass cleanly at reported latency even with filters/Jitter/DC Shift on");
    }
    // 3. No hard-clipping above 0 dBFS below headroom ceiling (+12 dBFS = 4.0).
    {
        for (const double bits : {8.0, 16.0}) {
            for (const double shape : {0.0, 50.0}) {
                Redux c;
                c.prepare(48000);
                c.setRate(41000);
                c.setBits(bits);
                c.setShape(shape);
                const auto in = tone(1000, 4.0);
                const auto out = render(c, in);
                float peak = 0;
                for (std::size_t i = 24000; i < out.size(); ++i)
                    peak = std::max(peak, std::abs(out[i]));
                check(peak > 3.8f && peak < 4.2f,
                      "Bits quantizer does not hard-clip +12 dBFS signals below headroom ceiling");
            }
        }
    }
    // 4. Default DC Shift = Off keeps silence and quiet noise silent at 1 bit (symmetric mid-tread).
    {
        for (const double rate : {41000.0, 8000.0}) {
            Redux c;
            c.prepare(48000);
            c.setRate(rate);
            c.setBits(1);
            c.setDcShift(0);
            const std::vector<float> zeros(8192, 0.f);
            const auto out = render(c, zeros);
            float peak = 0;
            for (float v : out) peak = std::max(peak, std::abs(v));
            std::printf("METRIC Redux silence DC Shift=Off (rate %.0f, 1 bit): peak=%.6f\n", rate, peak);
            check(peak == 0.f, "DC Shift=Off keeps silence at exact 0 at 1 bit");
        }
    }
    // 5. Steep Pre and Post filters (>24 dB rejection at 7 kHz for 8 kHz rate, clean passband at 1 kHz).
    {
        Redux raw, pre, post;
        raw.prepare(48000); raw.setRate(8000); raw.setBits(17);
        pre.prepare(48000); pre.setRate(8000); pre.setBits(17); pre.setPre(1);
        const auto aliasIn = tone(7000, 0.4);
        const double rawAlias = bin(render(raw, aliasIn), 1000);
        const double preAlias = bin(render(pre, aliasIn), 1000);
        std::printf("METRIC Redux steep Pre 7k->1k alias: raw=%.5f pre=%.5f ratio=%.4f\n",
                    rawAlias, preAlias, preAlias / std::max(rawAlias, 1e-12));
        check(preAlias < rawAlias * 0.06, "Pre filter provides steep anti-aliasing (>24 dB at 7 kHz for 8 kHz rate)");

        raw.prepare(48000); raw.setRate(8000); raw.setBits(17); raw.setPost(0);
        post.prepare(48000); post.setRate(8000); post.setBits(17); post.setPost(1); post.setOctave(0);
        const auto imgIn = tone(1000, 0.4);
        const auto rawImgOut = render(raw, imgIn);
        const auto postImgOut = render(post, imgIn);
        const double rawImg = bin(rawImgOut, 7000);
        const double postImg = bin(postImgOut, 7000);
        std::printf("METRIC Redux steep Post 7k image: raw=%.5f post=%.5f ratio=%.4f pass1k=%.5f\n",
                    rawImg, postImg, postImg / std::max(rawImg, 1e-12), bin(postImgOut, 1000));
        check(postImg < rawImg * 0.06 && bin(postImgOut, 1000) > 0.37,
              "Post filter provides steep anti-imaging (>24 dB at 7 kHz) without passband droop");
    }
    // 6. Jitter uses a single shared clock stream (mono stays strongly correlated, not wide noise).
    {
        Redux c;
        c.prepare(48000);
        c.setRate(2000);
        c.setJitter(80);
        c.setBits(17);
        const auto mono440 = tone(440, 0.4);
        std::vector<float> l(mono440.size()), r(mono440.size());
        c.process(mono440.data(), mono440.data(), l.data(), r.data(), mono440.size());
        const double corr440 = correlation(l, r);
        std::printf("METRIC Redux Jitter mono 440 Hz @ 2 kHz corr=%.4f\n", corr440);
        check(corr440 > 0.95, "Jitter keeps mono audio tightly correlated (no drifting per-channel RNG streams)");

        c.prepare(48000);
        c.setRate(8000);
        c.setJitter(80);
        c.setBits(17);
        const auto mono7311 = tone(7311, 0.4);
        c.process(mono7311.data(), mono7311.data(), l.data(), r.data(), mono7311.size());
        const double corr7311 = correlation(l, r);
        std::printf("METRIC Redux Jitter mono 7311 Hz @ 8 kHz corr=%.4f\n", corr7311);
        check(corr7311 > 0.70, "Jitter preserves mono correlation even on aliased high frequencies");
    }
    // 7. Smoothing on every control (bounded max step when moving Rate, Pre, Post, Octave, Shape, DC Shift, Jitter).
    {
        const auto maxStepOnMove = [](const std::vector<float> &in, auto setup, auto move) {
            Redux c;
            c.prepare(48000);
            setup(c);
            std::vector<float> l(in.size()), r(in.size());
            c.process(in.data(), in.data(), l.data(), r.data(), 24000);
            move(c);
            c.process(in.data() + 24000, in.data() + 24000, l.data() + 24000, r.data() + 24000, 24000);
            double step = 0;
            for (std::size_t i = 24000; i < 32000; ++i)
                step = std::max({step, std::abs(static_cast<double>(l[i]) - l[i - 1]),
                                 std::abs(static_cast<double>(r[i]) - r[i - 1])});
            return step;
        };
        const auto probeSine = tone(137, 0.3);
        const auto probeLow = tone(200, 0.3);
        const std::vector<float> probeDc(48000, 0.37f);

        // Pre 0->1 at Rate=1000 Hz with Post=1 (clean 200 Hz wave, natural step ~0.008; unsmoothed jumps >0.25).
        const double preStep = maxStepOnMove(
            probeLow,
            [](Redux &c) { c.setRate(1000); c.setBits(17); c.setPre(0); c.setPost(1); c.setOctave(0); },
            [](Redux &c) { c.setPre(1); });
        std::printf("METRIC Redux smooth Pre 0->1: max step %.5f\n", preStep);
        check(preStep < 0.025, "Pre toggle is smoothed (no click)");

        // Post 0->1 at Rate=24000 Hz, Octave=-4 (675 Hz cutoff; unsmoothed jumps >0.15).
        const double postStep = maxStepOnMove(
            probeLow,
            [](Redux &c) { c.setRate(24000); c.setBits(17); c.setPost(0); c.setOctave(-4); },
            [](Redux &c) { c.setPost(1); });
        std::printf("METRIC Redux smooth Post 0->1: max step %.5f\n", postStep);
        check(postStep < 0.025, "Post toggle is smoothed (no click)");

        // Octave -4->0 at Rate=24000 Hz, Post=1 (cutoff 675->10800 Hz; unsmoothed jumps >0.15).
        const double octStep = maxStepOnMove(
            probeLow,
            [](Redux &c) { c.setRate(24000); c.setBits(17); c.setPost(1); c.setOctave(-4); },
            [](Redux &c) { c.setOctave(0); });
        std::printf("METRIC Redux smooth Octave -4->0: max step %.5f\n", octStep);
        check(octStep < 0.025, "Octave move is smoothed (no click)");

        const double shapeStep = maxStepOnMove(
            probeDc,
            [](Redux &c) { c.setRate(41000); c.setBits(3); c.setShape(0); },
            [](Redux &c) { c.setShape(100); });
        std::printf("METRIC Redux smooth Shape 0->100 (DC probe): max step %.5f\n", shapeStep);
        check(shapeStep < 0.015, "Shape move is smoothed (no click)");

        const double dcStep = maxStepOnMove(
            probeDc,
            [](Redux &c) { c.setRate(41000); c.setBits(2); c.setDcShift(0); },
            [](Redux &c) { c.setDcShift(1); });
        std::printf("METRIC Redux smooth DC Shift 0->1 (DC probe): max step %.5f\n", dcStep);
        check(dcStep < 0.01, "DC Shift toggle is smoothed (no click)");

        const double rateOffStep = maxStepOnMove(
            probeSine,
            [](Redux &c) { c.setRate(1200); c.setBits(17); c.setPost(1); c.setOctave(-2); },
            [](Redux &c) { c.setRate(41000); });
        std::printf("METRIC Redux smooth Rate 1200->Off: max step %.5f\n", rateOffStep);
        check(rateOffStep < 0.03, "Rate transition to Off is smoothed (no click)");
    }
}
void reviewRegressions() {
    // 1. Dry/Wet = 50% at Rate = 40 kHz must not comb-notch at 4.8 kHz due to uncompensated pipeline delay.
    {
        auto mixGainDb = [](double hz) {
            Redux c;
            c.prepare(48000);
            c.setRate(40000);
            c.setBits(17);
            c.setMix(50);
            const auto in = tone(hz, 0.4);
            const auto out = render(c, in);
            return 20.0 * std::log10(std::max(bin(out, hz) / 0.4, 1e-12));
        };
        const double g2400 = mixGainDb(2400.0);
        const double g4800 = mixGainDb(4800.0);
        const double g14400 = mixGainDb(14400.0);
        std::printf("METRIC Redux 40kHz Mix=50%%: 2.4k=%+.2f dB, 4.8k=%+.2f dB, 14.4k=%+.2f dB\n",
                    g2400, g4800, g14400);
        check(g2400 > -1.0, "40 kHz Dry/Wet 50% has no comb dip at 2.4 kHz");
        check(g4800 > -1.5, "40 kHz Dry/Wet 50% has no -14.7 dB comb notch at 4.8 kHz");
        check(g14400 > -5.5, "40 kHz Dry/Wet 50% stays aligned at 14.4 kHz");
    }
    // 2. Quantizer step size is exp2(1 - b):
    //    - DC Shift = Off (default): symmetric mid-tread (1-bit {-1,0,+1}, 2-bit {-1,-0.5,0,+0.5,+1})
    //    - DC Shift = On: mid-rise without hard zero gate (1-bit {-0.5,+0.5}, 2-bit {-0.75,-0.25,+0.25,+0.75}),
    //      bounded within [-1, 1] for |x| <= 1 (no overshoot).
    {
        std::vector<float> ramp(2049);
        for (std::size_t i = 0; i < ramp.size(); ++i)
            ramp[i] = static_cast<float>(-1.0 + 2.0 * static_cast<double>(i) / 2048.0);
        Redux c;
        c.prepare(48000);
        c.setRate(41000);
        c.setBits(1);
        c.setDcShift(0);
        const auto out1Off = render(c, ramp);
        bool midTread1 = true;
        for (float v : out1Off)
            midTread1 &= (v == 0.f || v == 1.f || v == -1.f);
        check(midTread1, "1-bit DC=0 on full-scale [-1, 1] is symmetric mid-tread {-1, 0, +1}");

        c.prepare(48000);
        c.setBits(2);
        c.setDcShift(0);
        const auto out2Off = render(c, ramp);
        bool midTread2 = true;
        for (float v : out2Off)
            midTread2 &= (v == 0.f || std::abs(v) == 0.5f || std::abs(v) == 1.f);
        check(midTread2, "2-bit DC=0 on full-scale [-1, 1] is symmetric mid-tread {-1, -0.5, 0, +0.5, +1}");

        c.prepare(48000);
        c.setBits(1);
        c.setDcShift(1);
        const auto out1On = render(c, ramp);
        bool midRise1 = true;
        float maxAbsOn = 0.f;
        for (std::size_t i = static_cast<std::size_t>(Redux::kLatencySamples); i < out1On.size(); ++i) {
            midRise1 &= (out1On[i] == 0.5f || out1On[i] == -0.5f);
            maxAbsOn = std::max(maxAbsOn, std::abs(out1On[i]));
        }
        std::printf("METRIC Redux 1-bit DC=1 full-scale maxAbs=%.4f\n", static_cast<double>(maxAbsOn));
        check(midRise1 && maxAbsOn <= 1.0001f,
              "1-bit DC=1 is mid-rise {-0.5, +0.5} bounded within [-1, 1] (no overshoot)");

        c.prepare(48000);
        c.setBits(2);
        c.setDcShift(1);
        const auto out2On = render(c, ramp);
        bool midRise2 = true;
        for (std::size_t i = static_cast<std::size_t>(Redux::kLatencySamples); i < out2On.size(); ++i)
            midRise2 &= (std::abs(out2On[i]) == 0.25f || std::abs(out2On[i]) == 0.75f);
        check(midRise2, "2-bit DC=1 is mid-rise {-0.75, -0.25, +0.25, +0.75}");
    }
    // 3. Shape = 100% must never blow up above 0 dBFS on 0 dBFS input or above +24 dBFS on +24 dBFS input,
    //    and DC=0 full-scale 1.0 must stay at 1.0 (not collapse to 0.0306).
    {
        const std::vector<float> fullScale(256, 1.0f);
        const std::vector<float> headroom(256, 16.0f);
        for (const double dc : {0.0, 1.0}) {
            Redux c;
            c.prepare(48000);
            c.setRate(41000);
            c.setBits(1);
            c.setDcShift(dc);
            c.setShape(100);
            const auto outFs = render(c, fullScale);
            float peakFs = 0.f;
            for (float v : outFs) peakFs = std::max(peakFs, std::abs(v));
            std::printf("METRIC Redux Shape=100%% 1-bit DC=%.0f on 1.0: peak=%.4f\n", dc, static_cast<double>(peakFs));
            check(peakFs <= 1.001f, "Shape=100% on 0 dBFS input never blows up above 0 dBFS");
            if (dc == 0.0)
                check(std::abs(peakFs - 1.0f) < 1e-4f,
                      "Shape=100% 1-bit DC=0 keeps full-scale 1.0 at 1.0 (not collapsed to 0.0306)");

            c.prepare(48000);
            const auto outHr = render(c, headroom);
            float peakHr = 0.f;
            for (float v : outHr) peakHr = std::max(peakHr, std::abs(v));
            std::printf("METRIC Redux Shape=100%% 1-bit DC=%.0f on +24 dBFS (16.0): peak=%.4f\n",
                        dc, static_cast<double>(peakHr));
            check(peakHr <= 16.01f, "Shape=100% on +24 dBFS input never blows up exponentially");
        }
    }
    // 4. Fading tail (1e-6 -> 0.0) at 1-bit:
    //    - DC Shift = Off (default) keeps quiet tails silent (peak == 0, maxStep == 0, no -6 dBFS gate pop).
    //    - DC Shift = On (mid-rise) holds continuous +0.5 across 1e-6 -> 0.0 with no hard zero-gate snap.
    {
        std::vector<float> tail(512, 0.f);
        for (std::size_t i = 0; i < 256; ++i)
            tail[i] = static_cast<float>(1e-6 * (1.0 - static_cast<double>(i) / 256.0));
        {
            Redux c;
            c.prepare(48000);
            c.setRate(41000);
            c.setBits(1);
            c.setDcShift(0);
            const auto out = render(c, tail);
            float peak = 0.f;
            for (float v : out) peak = std::max(peak, std::abs(v));
            const double step = largestStep(out);
            std::printf("METRIC Redux 1-bit DC=0 tail 1e-6->0 peak=%.6f maxStep=%.6f\n",
                        static_cast<double>(peak), step);
            check(peak == 0.f && step == 0.0,
                  "DC Shift=Off keeps -120 dBFS fading tail silent (no -6 dBFS boost/gate pop)");
        }
        {
            Redux c;
            c.prepare(48000);
            c.setRate(41000);
            c.setBits(1);
            c.setDcShift(1);
            const auto out = render(c, tail);
            const double step = largestStep(out, static_cast<std::size_t>(Redux::kLatencySamples) + 1);
            std::printf("METRIC Redux 1-bit DC=1 tail 1e-6->0 end=%.4f maxStep=%.6f\n",
                        static_cast<double>(out.back()), step);
            check(out.back() == 0.5f && step < 1e-5,
                  "DC Shift=On mid-rise holds +0.5 across 1e-6->0 without a hard zero-gate pop");
        }
    }
}
} // namespace
int main() {
    measurements();
    continuity();
    automation();
    crossedInPlace();
    liveParityFaults();
    reviewRegressions();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
