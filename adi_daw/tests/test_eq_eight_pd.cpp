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
    std::ofstream f("eq_eight-pd-render.wav", std::ios::binary);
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
    device::LibPdEngine engine(ADI_DEVICE_PATCH_DIR, "EQEight.pd", 2, 2, adi::device::LibPdEngine::Execution::PureData);
    engine.addSearchPath(ADI_PD_PATCH_DIR);
    device::PdLatencyReceiver latency;
    std::string error;
    check(engine.open(latency, error), "top-level EQEight patch opens");
    if (!error.empty())
        return;
    std::ifstream f(std::string(ADI_DEVICE_PATCH_DIR) + "/EQEight.pd");
    std::stringstream text;
    text << f.rdbuf();
    const auto declarations = device::parsePdDeclarations(text.str());
    check(declarations.problems.empty(), "parameters parse cleanly");
    {
        int wrong = 0;
        for (const auto& p : declarations.params)
            if (std::abs(p.def - liveDefault(p.id - 1)) > 1e-6) {
                std::printf("  canvas parameter %d %s: %g, Live %g\n", p.id, p.name.c_str(), p.def, liveDefault(p.id - 1));
                ++wrong;
            }
        check(declarations.params.size() == 87 && wrong == 0, "every canvas default is Live 12.4's (DEV-22)");
    }
    engine.prepare(48000, 64);
    engine.bindParameters(declarations);
    engine.requestLatencyReport();
    check(latency.latencySamples() == 64, "fixed 64-sample latency");
    // Band 1 is a low shelf in Live's default: make it the peak this measures.
    check(engine.sendParameter(2, 3), "band type routes");
    check(engine.sendParameter(3, 1000), "band frequency routes");
    engine.sendParameter(4, 6);
    engine.sendParameter(83, 0);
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
    check(std::abs(peak - .4 * std::pow(10., 6. / 20)) < 1e-4,
          "real EQ patch has measured +6 dB gain, not bypass");
    std::printf("METRIC EQEight Pd peak %.9f far %.12f\n", peak, floor);
    wav(audio);
    engine.sendParameter(87, 1);
    block(); // DEV-09: a parameter reaches Pd in the next locked tick, before its block
    engine.requestLatencyReport();
    check(latency.latencySamples() == 64, "2x stays on time at the host");
    engine.sendParameter(4, 0);
    block();
    engine.requestLatencyReport();
    check(latency.latencySamples() == 64, "flat HQ keeps host latency unchanged");
    for (int id = 1; id <= 87; ++id)
        check(engine.sendParameter(id, 0), "all band and global controls route");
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
