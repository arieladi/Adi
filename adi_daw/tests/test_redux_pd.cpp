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
void wav(const std::vector<float> &x, const char *path = "redux-pd-render.wav") {
    // Test artifact only: IEEE float mono, little endian, never an audio device.
    std::ofstream f(path, std::ios::binary);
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
    device::LibPdEngine engine(ADI_REDUX_PATCH_DIR, "Redux.pd", 2, 2, adi::device::LibPdEngine::Execution::PureData);
    engine.addSearchPath(ADI_PD_PATCH_DIR);
    device::PdLatencyReceiver latency;
    std::string error;
    const bool opened = engine.open(latency, error);
    check(opened, "Redux top-level patch opens");
    if (!opened)
        return;
    std::ifstream f(std::string(ADI_REDUX_PATCH_DIR) + "/Redux.pd");
    std::stringstream text;
    text << f.rdbuf();
    const auto declarations = device::parsePdDeclarations(text.str());
    check(declarations.problems.empty(), "Redux parameter declarations valid");
    const auto decl = [&](int id) -> const device::PdParamDecl * {
        for (const auto &d : declarations.params)
            if (d.id == id) return &d;
        return nullptr;
    };
    check(decl(1) && decl(1)->min == 20 && decl(1)->max == 41000 && decl(1)->def == 41000 &&
              decl(1)->curve == device::PdCurve::Log,
          "Redux.pd Rate runs 20 Hz..40 kHz + Off (41000) log, default Off");
    check(decl(3) && decl(3)->min == 1 && decl(3)->max == 17 && decl(3)->def == 17,
          "Redux.pd Bits runs 1..16 + Off (17), default Off");
    engine.prepare(48000, 64);
    engine.bindParameters(declarations);
    engine.requestLatencyReport();
    check(latency.latencySamples() == 5, "Redux reports 5-sample downsampler pipeline latency");
    // Silence with DC Shift off (default mid-tread) at 1 bit must output exact zero through real Redux.pd;
    // DC Shift on (mid-rise) holds +0.5 without a zero-gate snap.
    {
        std::array<float, 64> zl{}, zr{}, zol{}, zorr{};
        std::array<const float *, 2> zin{zl.data(), zr.data()};
        std::array<float *, 2> zout{zol.data(), zorr.data()};
        engine::NodeIo zio;
        zio.in = zin.data(); zio.out = zout.data(); zio.channels = 2; zio.frames = 64;
        engine.sendParameter(1, 41000);
        engine.sendParameter(3, 1);
        engine.sendParameter(8, 0);
        float peakOff = 0;
        for (int b = 0; b < 8; ++b) {
            engine.process(zio);
            for (std::size_t i = 0; i < 64; ++i) peakOff = std::max({peakOff, std::abs(zol[i]), std::abs(zorr[i])});
        }
        check(peakOff == 0.f, "Redux.pd DC Shift off on silence at 1 bit produces zero DC");
        engine.sendParameter(8, 1);
        for (int b = 0; b < 8; ++b)
            engine.process(zio);
        check(std::abs(zol[63] - 0.5f) < 1e-4f && std::abs(zorr[63] - 0.5f) < 1e-4f,
              "Redux.pd DC Shift on silence at 1 bit holds mid-rise +0.5");
        engine.sendParameter(8, 0);
    }
    check(engine.sendParameter(1, 8000), "Rate parameter routes to external");
    check(engine.sendParameter(3, 17), "Bits Off routes to external");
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
    check(allocations == 0, "LibPdEngine Redux processing allocates nothing");
    check(stereo, "stereo channels agree when jitter is zero");
    const double floor = bin(audio, 1234);
    check(floor < 1e-7, "far bin at floor BEFORE peak assertion");
    const double peak = bin(audio, 1000);
    check(peak > 0.35 && peak < 0.45,
          "real patch folds 7 kHz to audible 1 kHz (not bypass or silence)");
    std::printf("METRIC LibPd Redux peak %.9f far %.12f\n", peak, floor);
    wav(audio);
    for (int id = 1; id <= 9; ++id)
        check(engine.sendParameter(id, 0), "every declared control accepts a host update");
    block();
    // Exercise host parameter delivery during rendering, not just direct DSP setters.
    engine.sendParameter(1, 48000);
    engine.sendParameter(2, 0);
    engine.sendParameter(3, 24);
    engine.sendParameter(4, 0);
    engine.sendParameter(5, 0);
    engine.sendParameter(6, 0);
    engine.sendParameter(8, 0);
    engine.sendParameter(9, 0);
    l.fill(0.37f);
    r = l;
    // Flush the previous 20 Hz hold period before isolating parameter ramps.
    for (int i = 0; i < 100; ++i)
        engine.process(io);
    std::vector<float> sweep(64 * 400);
    allocations = 0;
    countAllocations = true;
    for (std::size_t i = 0; i < sweep.size(); i += 64) {
        const auto event = i / (64 * 8);
        engine.sendParameter(3,
                             static_cast<float>(1. + 23. * static_cast<double>(event % 17) / 16.));
        engine.sendParameter(9, static_cast<float>((event * 29) % 101));
        engine.process(io);
        std::copy(ol.begin(), ol.end(), sweep.begin() + static_cast<std::ptrdiff_t>(i));
    }
    countAllocations = false;
    double maxStep = 0;
    for (std::size_t i = 1; i < sweep.size(); ++i)
        maxStep = std::max(maxStep, std::abs(static_cast<double>(sweep[i]) - sweep[i - 1]));
    check(allocations == 0, "host automation and processing allocate nothing");
    check(maxStep < 0.025, "real-Pd automated sweep largest sample step below 0.025");
    const auto range = std::minmax_element(sweep.begin(), sweep.end());
    check(*range.second - *range.first > 0.005,
          "real-Pd automation changes output, not a static bypass");
    std::printf("METRIC LibPd Redux automation max step %.9f\n", maxStep);
    wav(sweep, "redux-pd-automation-render.wav");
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
