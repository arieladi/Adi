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
    std::ofstream f("delay-pd-render.wav", std::ios::binary);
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
    device::LibPdEngine engine(ADI_DELAY_PATCH_DIR, "Delay.pd", 2, 2, adi::device::LibPdEngine::Execution::PureData);
    engine.addSearchPath(ADI_PD_PATCH_DIR);
    device::PdLatencyReceiver latency;
    std::string error;
    const bool opened = engine.open(latency, error);
    check(opened, "Delay top-level patch opens");
    if (!opened)
        return;
    std::ifstream f(std::string(ADI_DELAY_PATCH_DIR) + "/Delay.pd");
    std::stringstream text;
    text << f.rdbuf();
    const auto declarations = device::parsePdDeclarations(text.str());
    check(declarations.problems.empty(), "Delay parameter declarations valid");
    engine.prepare(48000, 64);
    engine.bindParameters(declarations);
    engine.requestLatencyReport();
    check(latency.latencySamples() == 0, "Delay reports zero intrinsic latency");
    check(engine.sendParameter(1, 10), "Time parameter routes to external");
    check(engine.sendParameter(10, 0) && engine.sendParameter(25, 100),
          "Feedback and Mix route to external");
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
            l[i] = static_cast<float>(0.4 * std::sin(2 * std::numbers::pi * 7000 *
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
    check(allocations == 0, "LibPdEngine Delay processing allocates nothing");
    check(stereo, "stereo channels agree when jitter is zero");
    const double floor = bin(audio, 1234);
    check(floor < 1e-7, "far bin at floor BEFORE peak assertion");
    const double peak = bin(audio, 7000);
    check(peak > 0.35 && peak < 0.45, "real delayed sine remains audible");
    std::printf("METRIC LibPd Delay peak %.9f far %.12f\n", peak, floor);
    wav(audio);
    for (double bpm : {90., 120.}) {
        engine.prepare(48000, 64);
        // Filter off: this oracle times an unfiltered impulse (the default
        // filter is Live's, on since DEV-22).
        check(engine.sendParameter(3, 1) && engine.sendParameter(5, 4) &&
                  engine.sendParameter(23, 2) && engine.sendParameter(12, 0),
              "select quarter-note synced Jump delay, filter off");
        engine::TransportInfo transport;
        transport.bpm = bpm;
        transport.playing = true;
        io.transport = &transport;
        // The open Pd instance just switched off its loop filter.
        // Let the 5 ms bypass fade finish before timing a dry impulse.
        l.fill(0);
        r.fill(0);
        for (int frame = -256; frame < 0; frame += 64) {
            transport.timelineSample = frame;
            engine.process(io);
        }
        std::vector<float> impulse(40064);
        for (std::size_t start = 0; start < impulse.size(); start += 64) {
            l.fill(0);
            r.fill(0);
            if (start == 0)
                l[0] = r[0] = 1;
            transport.timelineSample = static_cast<std::int64_t>(start);
            engine.process(io);
            std::copy(ol.begin(), ol.end(), impulse.begin() + static_cast<std::ptrdiff_t>(start));
        }
        const auto expected = static_cast<std::size_t>(48000 * 60 / bpm) +
                              static_cast<std::size_t>(engine.adapterLatencySamples());
        std::printf("METRIC transport %.0f BPM impulse %zu value %.6f\n", bpm, expected,
                    impulse[expected]);
        check(impulse[expected] == 1,
              "io.transport BPM determines exact synced arrival including adapter latency");
        check(std::count(impulse.begin(), impulse.end(), 1.f) == 1,
              "synced patch has a single impulse");
    }
    io.transport = nullptr;

    for (int id = 1; id <= 27; ++id)
        check(engine.sendParameter(id, 0), "every declared control accepts a host update");
    block();
    const auto console = engine.consoleLines();
    for (const auto &line : console)
        std::printf("PD %s\n", line.c_str());
    check(console.empty(), "console hook clean through creation, parameter messages and process");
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
