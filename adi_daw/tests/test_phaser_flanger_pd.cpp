// SPDX-License-Identifier: GPL-3.0-or-later
#include "juce/pd_builtins.hpp"
#include "juce/pd_engine.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <new>
#include <numbers>
#include <sstream>
#include <thread>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif
namespace {
thread_local bool countAllocations = false;
thread_local std::size_t allocations = 0;
} // namespace
#if defined(_MSC_VER) && defined(_DEBUG)
int allocationHook(int kind, void *, std::size_t, int, long, const unsigned char *, int) {
    if (countAllocations && (kind == _HOOK_ALLOC || kind == _HOOK_REALLOC))
        ++allocations;
    return 1;
}
#endif
// Every form of operator new and delete is replaced, each new freed by its own delete: a suite that
// replaced only some of them freed the runtime's other forms with free (the alloc-dealloc mismatch of
// DF-E123). The suite counts through the header's hooks.
#include "replace_operator_new.hpp"
void adi::test::countReplacedNew() noexcept {
    if (countAllocations)
        ++allocations;
}
namespace {
int checks = 0, failures = 0;
void check(bool ok, const char *text) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", text);
    }
}
double bin(const std::vector<float> &x, double hz) {
    std::complex<double> sum = 0, phase = 1,
                         step = std::polar(1., -2 * std::numbers::pi * hz / 48000);
    for (float v : x) {
        sum += static_cast<double>(v) * phase;
        phase *= step;
    }
    return 2 * std::abs(sum) / static_cast<double>(x.size());
}
void wav(const std::vector<float> &x) {
    // Test artifact only: IEEE float mono, little endian, never an audio device.
    std::ofstream f("phaser-flanger-pd-render.wav", std::ios::binary);
    auto u16 = [&](std::uint16_t v) {
        for (unsigned i = 0; i < 2; ++i)
            f.put(static_cast<char>((v >> (8 * i)) & 255u));
    };
    auto u32 = [&](std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i)
            f.put(static_cast<char>((v >> (8 * i)) & 255u));
    };
    const auto bytes = static_cast<std::uint32_t>(x.size() * sizeof(float));
    f.write("RIFF", 4);
    u32(36 + bytes);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(3);
    u16(1);
    u32(48000);
    u32(192000);
    u16(4);
    u16(32);
    f.write("data", 4);
    u32(bytes);
    for (float v : x)
        u32(std::bit_cast<std::uint32_t>(v));
    f.flush();
    check(f.good(), "float WAV artifact written successfully");
}
void run() {
    using namespace adi;
    device::LibPdEngine engine(ADI_DEVICE_PATCH_DIR, "Phaser-Flanger.pd", 2, 2, adi::device::LibPdEngine::Execution::PureData);
    engine.addSearchPath(ADI_PD_PATCH_DIR);
    device::PdLatencyReceiver latency;
    std::string error;
    check(engine.open(latency, error), "top-level Phaser-Flanger patch opens");
    if (!error.empty())
        return;
    std::ifstream f(std::string(ADI_DEVICE_PATCH_DIR) + "/Phaser-Flanger.pd");
    std::stringstream text;
    text << f.rdbuf();
    const auto declarations = device::parsePdDeclarations(text.str());
    check(declarations.problems.empty(), "parameters parse cleanly");
    const auto *notches = declarations.param(2);
    const auto *rate = declarations.param(8);
    const auto *feedback = declarations.param(20);
    const auto *offset = declarations.param(31);
    check(notches && notches->max == 42 && rate && rate->max == 40 &&
          feedback && feedback->max == 99 && offset &&
          offset->name == "LFO 1 Offset" && offset->max == 360,
          "Live's 42-notch, 40 Hz, 99% feedback and LFO Offset ranges are declared");
    // DEV-22: each default where the control means the same as Live 12.4's,
    // the value read from Live's own default preset (0..1 scales as %).
    {
        struct Live { std::int32_t id; double value; };
        const Live live[] = {{2, 2},  {3, 400},  {4, 35.15625}, {6, 2.5},  {8, 0.1486274302}, {10, 1},
                             {12, 0}, {14, 10},  {17, 0.5},     {19, 75},  {20, 0},          {22, 1},
                             {24, 1}, {25, 120}, {27, 80},      {28, 0},   {30, 100}};
        bool all = true;
        for (const auto &l : live) {
            const auto *d = declarations.param(l.id);
            if (d == nullptr || std::abs(d->def - l.value) > 1e-9) {
                all = false;
                std::printf("default of param %d differs from Live's %.6g\n", static_cast<int>(l.id), l.value);
            }
        }
        check(all, "every comparable default is Live 12.4's");
    }
    engine.prepare(48000, 64);
    engine.bindParameters(declarations);
    engine.requestLatencyReport();
    check(latency.latencySamples() == 0, "zero intrinsic latency");
    check(engine.sendParameter(28, -6), "Gain host parameter reaches external");
    engine.sendParameter(1, 1);
    engine.sendParameter(6, 10);
    engine.sendParameter(19, 0);
    std::array<float, 64> l{}, r{}, ol{}, orr{};
    std::array<const float *, 2> in{l.data(), r.data()};
    std::array<float *, 2> out{ol.data(), orr.data()};
    engine::NodeIo io;
    io.in = in.data();
    io.out = out.data();
    io.channels = 2;
    io.frames = 64;
    std::size_t position = 0;
    auto block = [&] {
        for (std::size_t i = 0; i < 64; ++i) {
            l[i] = static_cast<float>(.4 * std::sin(2 * std::numbers::pi * 1000 *
                                                    static_cast<double>(position++) / 48000));
            r[i] = l[i];
        }
        engine.process(io);
    };
    for (int i = 0; i < 750; ++i)
        block();
    std::vector<float> audio(96000);
    bool stereo = true;
    allocations = 0;
    countAllocations = true;
    for (std::size_t i = 0; i < audio.size(); i += 64) {
        block();
        std::copy(ol.begin(), ol.end(), audio.begin() + static_cast<std::ptrdiff_t>(i));
        stereo &= ol == orr;
    }
    countAllocations = false;
    check(allocations == 0, "real-Pd process allocates nothing");
    check(stereo, "stereo defaults match");
    const double floor = bin(audio, 7011);
    check(floor < 1e-7, "far bin at floor before peak");
    const double peak = bin(audio, 1000);
    check(std::abs(peak - .4 * std::pow(10., -6. / 20)) < 1e-5,
          "real patch -6 dB gain makes sound, neither silence nor bypass");
    std::printf("METRIC Phaser-Flanger Pd peak %.9f far %.12f\n", peak, floor);
    wav(audio);
    for (int id = 1; id <= 31; ++id)
        check(engine.sendParameter(id, 0), "all controls route");
    block();
    const auto console = engine.consoleLines();
    for (const auto &line : console)
        std::printf("PD %s\n", line.c_str());
    check(console.empty(), "console hook clean");
}
} // namespace
int main() {
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtSetAllocHook(allocationHook);
#endif
    run();
    std::printf("%s -- %d checks, %d failure(s)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
