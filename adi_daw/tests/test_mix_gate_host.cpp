// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/mix/gate/Core.hpp"
#include "adi/mix/gate/detail/ThresholdRamp.hpp"
#include "adi/mix/deesser/Core.hpp"
#include "adi/mix/deesser/ControlMapping.hpp"
#include "juce/builtin_host.hpp"
#include "juce/mix_function_host.hpp"
#include "adi/ui/project_document.hpp"
#include "temp_directory.hpp"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <type_traits>

namespace {
thread_local bool inAudio = false;
unsigned allocations = 0, frees = 0;
} // namespace
void *operator new(std::size_t size) {
    allocations += inAudio ? 1u : 0u;
    if (auto *p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *p) noexcept {
    frees += inAudio && p ? 1u : 0u;
    std::free(p);
}
void operator delete[](void *p) noexcept { ::operator delete(p); }
void operator delete(void *p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void *p, std::size_t) noexcept { ::operator delete(p); }

namespace {
using namespace adi;
namespace g = mix::gate;
int checks = 0, failures = 0;
void check(bool value, const char *name) {
    ++checks;
    if (!value) {
        ++failures;
        std::printf("FAIL %s\n", name);
    }
}
std::unique_ptr<device::DeviceInstance> make(int channels, const char *uid = "org.adidaw.mix.gate") {
    rows::PluginRef ref;
    ref.format = "internal";
    ref.uid = uid;
    ref.name = uid;
    engine::DeviceRequest r;
    r.ref = &ref;
    r.channels = channels;
    std::string error;
    return device::withBuiltinDevices()(r, error);
}
template <class T>
void exercise(int channels, bool external, int rate) {
    auto device = make(channels);
    check(device && device->loaded() && device->latencySamples() == 0, "builtin Gate loads");
    if (!device) return;
    const auto *param = device->paramAt(0);
    check(param && param->id == "0" && param->automatable && param->hasRealRange &&
          param->minReal == -60 && param->maxReal == 0 && device->paramCount() == 1, "Threshold declaration");
    check(device->sidechainInputChannels() == channels && device->configureSidechain(external), "key layout");
    check(device->paramText("0", .5) == "-30.00 dB", "initial Threshold");
    device->prepare(rate, 64);
    g::Core core;
    g::Settings settings;
    settings.keySource = external ? g::KeySource::External : g::KeySource::Internal;
    check(core.prepare({static_cast<double>(rate), 64, 2, g::ProcessingContract::CompleteRequests}, settings)
          == g::Status::Ok, "direct comparison prepared");
    auto saved = device->saveState("state");
    bool exact = true, open = false, attenuated = false;
    float threshold = -30;
    for (int block = 0; block < 600; ++block) {
        std::array<std::array<T, 64>, 2> in{}, out{}, key{}, compare{};
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 64; ++i) {
                const auto c = static_cast<std::size_t>(ch), n = static_cast<std::size_t>(i);
                in[c][n] = static_cast<T>((external || (block >= 200 && block < 450) ? .5 : .001)
                                  * std::cos((i + block * 64) * (.03 + ch * .013)));
                key[c][n] = static_cast<T>(std::sin((i + block * 64) * (.05 + ch * .021)));
            }
        compare = in;
        if (channels == 1) compare[1] = compare[0];
        const bool keyPresent = external && block >= 200 && block < 450;
        engine::Event event{};
        if (block == 250) {
            event.type = engine::EventType::ParamValue;
            event.paramId = 0;
            event.value = 1;
            event.frame = 17;
        }
        if (block == 258) {
            check(device->setParam("0", device::ParamValue::fromNormalized(.25)), "running knob write");
            threshold = -45;
        }
        if (block == 260) {
            check(device->loadState("state", saved), "restore during ramp");
            threshold = -30;
        }
        const T *inputs[]{in[0].data(), in[1].data()}, *keys[]{key[0].data(), key[channels == 1 ? 0u : 1u].data()};
        T *outputs[]{out[0].data(), out[1].data()};
        engine::NodeIo io;
        io.channels = channels;
        io.frames = 64;
        if constexpr (std::is_same_v<T, float>) {
            io.in = inputs; io.out = outputs; io.sidechain = keyPresent ? keys : nullptr;
        } else {
            io.in64 = inputs; io.out64 = outputs; io.sidechain64 = keyPresent ? keys : nullptr;
        }
        if (block == 250) io.events = {&event, 1};
        inAudio = true;
        device->process(io);
        inAudio = false;
        const auto reference = [&](int offset, int count) {
            T *signal[]{compare[0].data()+offset, compare[1].data()+offset};
            const T *sc[]{keys[0]+offset, keys[1]+offset};
            exact = exact && core.processThresholdRequest(count, signal, sc, keyPresent ? 2 : 0, threshold)
                    == g::Status::Ok;
        };
        if (block == 250) {
            reference(0, 17);
            threshold = 0;
            reference(17, 47);
        } else reference(0, 64);
        exact = exact && compare[0] == out[0] && (channels == 1 || compare[1] == out[1]);
        if (block > 370 && block < 450)
            open |= std::abs(out[0][0]) > .4;
        if (block < 200)
            attenuated |= std::abs(out[0][0]) < .01 * std::abs(in[0][0]);
    }
    check(exact, "all programme samples match core through edit, interrupted automation and state recall");
    check(open && attenuated, "gate passes strong signal and attenuates quiet signal");
    check(!device->setParam("0", device::ParamValue::fromNormalized(std::numeric_limits<double>::quiet_NaN()))
          && !device->loadState("state", {0xff}) && device->getParam("0").real == -30,
          "invalid state/value preserve readback");
}
template <class T>
void deesser(int channels, bool external, int rate) {
    namespace ds = mix::deesser;
    auto device = make(channels, "org.adidaw.mix.deesser");
    check(device && device->loaded() && device->paramAt(0)->minReal == -180, "de-esser factory and descriptor");
    if (!device)
        return;
    check(device->configureSidechain(external), "de-esser accepts key configuration");
    device->prepare(rate, 64);
    const auto saved = device->saveState("state");
    ds::Settings s;
    s.keySource = external ? ds::KeySource::External : ds::KeySource::Internal;
    s.highPassHz = *ds::frequencyFromNormalized(.176091372966766f);
    s.lowPassHz = *ds::frequencyFromNormalized(.845098376274109f);
    ds::Core core;
    check(core.prepare({static_cast<double>(rate), 64, 2}, s) == ds::Status::Ok, "reference de-esser prepares");
    bool exact = true, reducing = false;
    float target = .5f;
    constexpr double tau = 6.283185307179586;
    for (int b = 0; b < 256; ++b) {
        std::array<T, 64> left{}, right{}, outL{}, outR{}, refL{}, refR{}, key{};
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto t = (64. * b + static_cast<double>(i)) / rate;
            left[i] = static_cast<T>(.8 * std::cos(tau * 6400 * t));
            right[i] = static_cast<T>(.1 * std::cos(tau * 6800 * t));
            key[i] = static_cast<T>(.9 * std::sin(tau * 6100 * t));
        }
        refL = left;
        refR = channels == 1 ? left : right;
        const T *input[]{left.data(), right.data()}, *keys[]{key.data(), key.data()};
        T *output[]{outL.data(), outR.data()};
        const bool present = external && b >= 16;
        engine::Event e{};
        e.type = engine::EventType::ParamValue;
        e.frame = 17;
        e.paramId = 0;
        e.value = .1;
        engine::NodeIo io;
        io.frames = 64; io.channels = channels;
        if (b == 53) io.events = {&e, 1};
        if (b == 55) {
            check(device->loadState("state", saved), "restore de-esser threshold during a running ramp");
            target = .5f;
        }
        if constexpr (std::is_same_v<T, float>) {
            io.in = input; io.out = output; io.sidechain = present ? keys : nullptr;
        } else {
            io.in64 = input; io.out64 = output; io.sidechain64 = present ? keys : nullptr;
        }
        inAudio = true;
        device->process(io);
        inAudio = false;
        const auto render = [&](int offset, int n) {
            T *audio[]{refL.data() + offset, refR.data() + offset};
            const T *sc[]{key.data() + offset, key.data() + offset};
            const auto block = core.beginBlock(n);
            return core.processThreshold(block, 0, n, audio, present ? sc : nullptr,
                                         present ? 2 : 0, *ds::thresholdFromNormalized(target)) == ds::Status::Ok;
        };
        if (b == 53) {
            exact &= render(0, 17);
            target = .1f;
            exact &= render(17, 47);
        } else {
            exact &= render(0, 64);
        }
        exact &= refL == outL && (channels == 1 || refR == outR);
        reducing |= b > 180 && std::abs(outL[0]) < .8 * std::abs(left[0]);
    }
    check(exact && reducing, "de-esser matches the running core and attenuates high-frequency programme");
}
void documentPipeline(mix::Function kind, const char *uid) {
    test::TempDirectory temp("mix_gate_host", "project");
    std::string error;
    const auto path = temp.path() / "gate.adi";
    auto doc = ui::ProjectDocument::open(path, true, device::withBuiltinDevices(), error);
    if (!doc || !doc->addMixFunction(kind, 2)) {
        std::printf("Gate project insertion failed: %s\n", error.c_str());
        check(false, "project insertion"); return;
    }
    doc->tick(0);
    const auto pub = doc->parameterFeed().current();
    const auto row = std::find_if(pub->begin(), pub->end(), [&](const auto &d) {
        return d.available && d.uid == uid;
    });
    if (row == pub->end()) { check(false, "published device"); return; }
    const auto id = row->id;
    doc->setParameterDemand(doc.get(), {id});
    doc->tick(1);
    const auto read = [&] { return doc->session().instanceFor(id)->getParam("0").normalized; };
    const auto preset = temp.path() / "threshold.adifunction";
    check(doc->saveFunctionPreset(*row, preset), "save Gate preset through project");
    using K = engine::ParamEventKind;
    check(doc->parameterGesture(id, "0", K::Begin, .5) && doc->parameterGesture(id, "0", K::Value, .25)
          && doc->parameterGesture(id, "0", K::End, .25) && read() == .25,
          "common Gate gesture edits active device");
    const bool undoEdit = doc->ops().undo().ok && doc->synchronise();
    doc->tick(2);
    check(undoEdit && read() == .5, "one undo restores gesture");
    const bool redoEdit = doc->ops().redo().ok && doc->synchronise();
    doc->tick(3);
    check(redoEdit && read() == .25, "redo restores authored threshold");
    const auto current = doc->parameterFeed().current();
    const auto live = std::find_if(current->begin(), current->end(), [&](const auto &d) { return d.id == id; });
    const bool loaded = live != current->end() && doc->loadFunctionPreset(*live, preset);
    doc->tick(4);
    check(loaded && read() == .5, "load Gate preset");
    const bool undoPreset = doc->ops().undo().ok && doc->synchronise();
    doc->tick(5);
    check(undoPreset && read() == .25, "one undo restores pre-preset value");
    doc.reset();
    doc = ui::ProjectDocument::open(path, false, device::withBuiltinDevices(), error);
    check(doc && doc->session().instanceFor(id) && read() == .25, "Gate project reopens at saved threshold");
}
} // namespace
int main() {
    check(device::mixFunctionAvailability(mix::Function::Gate).ready && !make(6), "catalog and unsupported layout");
    g::detail::ThresholdRamp ramp;
    ramp.settle(-30);
    ramp.demanded = true;
    ramp.admit(-6, 48000);
    check(ramp.length == 1653 && ramp.current() == -30, "24 dB running threshold ramp");
    ramp.index = 257;
    const auto position = ramp.current();
    ramp.admit(-6, 48000);
    check(ramp.index == 257 && ramp.current() == position, "unchanged target preserves ramp");
    ramp.admit(-12, 48000);
    check(ramp.index == 0 && ramp.current() == position, "reversal rebases at current interpolant");
    for (const int rate : {44100, 48000, 192000})
        for (int channels : {1, 2})
            for (bool external : {false, true}) {
                exercise<float>(channels, external, rate);
                exercise<double>(channels, external, rate);
            }
    check(!allocations && !frees, "callback allocation/free counts zero");
    documentPipeline(mix::Function::Gate, "org.adidaw.mix.gate");
    documentPipeline(mix::Function::Deesser, "org.adidaw.mix.deesser");
    for (int rate : {44100, 48000, 96000}) for (int channels : {1, 2}) for (bool key : {false, true}) {
        deesser<float>(channels, key, rate);
        deesser<double>(channels, key, rate);
    }
    check(!allocations && !frees, "both native dynamics callbacks allocate and free nothing");
    std::printf("%d checks, %d failures. Callback allocations %u frees %u.\n", checks, failures, allocations, frees);
    return failures != 0;
}
