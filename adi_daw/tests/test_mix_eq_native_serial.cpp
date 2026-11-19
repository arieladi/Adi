// SPDX-License-Identifier: AGPL-3.0-or-later
// Own-core/provider contracts only. No native host, GUI, audio device or reference plug-in.
#include "adi/mix/eq/Backend.hpp"
#include "adi/mix/eq/Core.hpp"
#include "adi/mix/carve/Core.hpp"
#include "adi/mix/focus/Core.hpp"
#include "juce/mix_eq_host.hpp"
#include "juce/mix_function_host.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <numbers>
#include <thread>
#include <type_traits>

namespace {
thread_local bool audioCall = false, refuseAllocation = false;
std::atomic<std::uint64_t> audioAllocations{0}, audioDeallocations{0};
}
void *operator new(std::size_t bytes) {
    if (refuseAllocation) { refuseAllocation = false; throw std::bad_alloc(); }
    if (audioCall) audioAllocations.fetch_add(1, std::memory_order_relaxed);
    if (auto *memory = std::malloc(bytes ? bytes : 1)) return memory;
    throw std::bad_alloc();
}
void *operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void *memory) noexcept {
    if (audioCall && memory) audioDeallocations.fetch_add(1, std::memory_order_relaxed);
    std::free(memory);
}
void operator delete[](void *memory) noexcept { ::operator delete(memory); }
void operator delete(void *memory, std::size_t) noexcept { ::operator delete(memory); }
void operator delete[](void *memory, std::size_t) noexcept { ::operator delete(memory); }

namespace {
namespace eq = adi::mix::eq;
constexpr int frames = 64;
int checks = 0, failures = 0;
std::uint64_t samplePairs = 0;
void check(bool okay, const char *label) {
    ++checks;
    if (!okay) { ++failures; std::printf("FAIL %s\n", label); }
}
struct AudioScope {
    AudioScope() { audioCall = true; }
    ~AudioScope() { audioCall = false; }
};
template<class Sample> struct Audio {
    std::array<std::array<Sample, frames>, 2> samples{};
    void signal(std::uint64_t block, double rate, bool key = false) {
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < frames; ++i) {
                const auto t = static_cast<double>(block * frames + i) / rate;
                samples[ch][i] = static_cast<Sample>(key ? .08 + .19 * std::cos(2 * std::numbers::pi * 1600 * t + static_cast<double>(ch))
                    : .3 * std::sin(2 * std::numbers::pi * 1000 * t + .3 * static_cast<double>(ch)));
            }
    }
    std::array<Sample *, 2> pointers(int offset = 0) { return {samples[0].data() + offset, samples[1].data() + offset}; }
    std::array<const Sample *, 2> keyPointers(int offset = 0) const { return {samples[0].data() + offset, samples[1].data() + offset}; }
    bool operator==(const Audio &other) const { return std::memcmp(samples.data(), other.samples.data(), sizeof(samples)) == 0; }
};
eq::Settings settingsFor(int mode) {
    eq::Settings s; auto &band = s.bands[0];
    band.status = eq::Status::On; band.frequencyHz = 1000; band.q = 1.3f;
    band.gainDb = mode == 0 ? 5.f : 1.f;
    band.targetGainDb = -9.f; band.thresholdDb = -35.f;
    band.attackMs = 2; band.releaseMs = 35;
    band.dynamicOn = mode != 0;
    band.spectralOn = mode == 2;
    band.spectralAutomaticThreshold = false;
    band.spectralDensityPercent = 65;
    s.spectralResolution = eq::Resolution::Low;
    s.externalSidechain = true;
    return s;
}
template<class Sample>
void run(adi::mix::EqProcessingBackend &backend, Audio<Sample> &audio, const Audio<Sample> *key,
         int keyChannels, const eq::Settings &s, std::uint64_t block, int configured,
         int offset = 0, int count = frames) {
    auto main = audio.pointers(offset);
    const auto side = key ? key->keyPointers(offset) : std::array<const Sample *, 2>{};
    AudioScope scope;
    backend.process(main.data(), key ? side.data() : nullptr, keyChannels, count, s, block, configured);
}
template<class Sample>
bool reference(eq::Core &core, Audio<Sample> &audio, const Audio<Sample> *key, int keyChannels,
               const eq::Settings &s, eq::BlockContext context, int offset = 0, int count = frames) {
    auto main = audio.pointers(offset);
    static constexpr std::array<Sample, frames> zeros{};
    const std::array<const Sample *, 2> silence{zeros.data(), zeros.data()};
    const auto side = key ? key->keyPointers(offset) : std::array<const Sample *, 2>{};
    AudioScope scope;
    // An explicit zero bus is the detector oracle even with the older direct core.
    if (s.externalSidechain && keyChannels == 0)
        return core.process(main.data(), silence.data(), 2, count, s, context);
    return core.process(main.data(), key ? side.data() : nullptr, keyChannels, count, s, context);
}
template<class Sample> void exactMatrix(double rate, int channels, int mode) {
    const auto settings = settingsFor(mode), stored = settings;
    auto backend = eq::makeBackend(); eq::Core direct;
    backend->prepare(rate, frames, channels, settings); direct.prepare({rate, frames, channels}, settings);
    bool exact = backend->supportsDouble() && backend->advertisedLatency() == direct.latencySamples();
    // No bus, a real silent bus, then a real active bus. This keeps the same
    // prepared logical layout and exercises its connection transitions.
    for (int phase = 0; phase < 3; ++phase)
        for (int repeat = 0; repeat < 24; ++repeat) {
            const auto block = static_cast<std::uint64_t>(phase * 24 + repeat + 1);
            Audio<Sample> actual, key; actual.signal(block, rate);
            if (phase == 2) key.signal(block, rate, true);
            auto expected = actual;
            const auto *bus = phase == 0 ? nullptr : &key;
            const int width = bus ? channels : 0;
            const auto configured = backend->advertisedLatency();
            const auto context = direct.beginBlock(block, configured, settings);
            run(*backend, actual, bus, width, settings, block, configured, 0, 17);
            exact = reference(direct, expected, bus, width, settings, context, 0, 17) && exact;
            run(*backend, actual, bus, width, settings, block, configured, 17, 47);
            exact = reference(direct, expected, bus, width, settings, context, 17, 47) && exact;
            exact = (actual == expected) && exact;
            samplePairs += static_cast<std::uint64_t>(frames * channels);
            backend->pumpMainThread();
        }
    check(exact && backend->processingIssue().empty() && settings == stored,
          "serial EQ provider preserves exact float/double mono/stereo static/dynamic/spectral audio for absent, silent and active keys");
    backend->release();
}
template<class Sample> void missingKeyMatchesSilence() {
    auto settings = settingsFor(1); settings.bands[0].gainDb = 0;
    auto absent = eq::makeBackend(), silent = eq::makeBackend();
    absent->prepare(48000, frames, 2, settings); silent->prepare(48000, frames, 2, settings);
    bool exact = true;
    for (std::uint64_t block = 1; block <= 64; ++block) {
        Audio<Sample> a, key; a.signal(block, 48000); auto b = a;
        const bool connected = block > 16 && block <= 32;
        if (connected) key.signal(block, 48000, true);
        run(*absent, a, connected ? &key : nullptr, connected ? 2 : 0, settings, block, 0);
        run(*silent, b, &key, 2, settings, block, 0);
        exact = (a == b) && exact;
    }
    check(exact, "missing and connected silent external keys give identical audio before connection and after removal");
}
template<class Sample> void malformedPlanes() {
    const auto settings = settingsFor(1); auto backend = eq::makeBackend(); backend->prepare(48000, frames, 2, settings);
    Audio<Sample> actual, key; actual.signal(1, 48000); key.signal(1, 48000, true); const auto before = actual;
    auto main = actual.pointers(); const auto side = key.keyPointers();
    std::array<const Sample *, 2> partial{side[0], nullptr};
    {
        AudioScope scope;
        backend->process(main.data(), partial.data(), 2, frames, settings, 1, 0);
        backend->process(main.data(), nullptr, 1, frames, settings, 1, 0);
        backend->process(main.data(), side.data(), 3, frames, settings, 1, 0);
        backend->process(main.data(), side.data(), 2, frames + 1, settings, 1, 0);
    }
    check(actual == before, "malformed positive-width/partial-null keys and oversized spans retain the legacy safe rejection");
}
template<class Sample> void spectralKeyIsDistinct() {
    auto settings = settingsFor(2);
    settings.bands[0].gainDb = 0;
    settings.bands[0].targetGainDb = -18;
    settings.bands[0].thresholdDb = -65;
    settings.bands[0].spectralDensityPercent = 100;
    auto active = eq::makeBackend(), silent = eq::makeBackend();
    eq::Core directActive, directSilent;
    active->prepare(48000, frames, 2, settings); silent->prepare(48000, frames, 2, settings);
    directActive.prepare({48000, frames, 2}, settings); directSilent.prepare({48000, frames, 2}, settings);
    bool exact = true; double difference = 0;
    for (std::uint64_t block = 1; block <= 128; ++block) {
        Audio<Sample> a, key, zero; a.signal(block, 48000); auto b = a, expectedActive = a, expectedSilent = a;
        for (std::size_t ch = 0; ch < 2; ++ch) for (std::size_t i = 0; i < frames; ++i) {
            const auto t = static_cast<double>(block * frames + i) / 48000.;
            key.samples[ch][i] = static_cast<Sample>(.75 * std::cos(2 * std::numbers::pi * 1000 * t + .3 * static_cast<double>(ch)));
        }
        const auto latency = active->advertisedLatency();
        const auto activeContext = directActive.beginBlock(block, latency, settings);
        const auto silentContext = directSilent.beginBlock(block, latency, settings);
        run(*active, a, &key, 2, settings, block, latency);
        run(*silent, b, &zero, 2, settings, block, latency);
        exact = reference(directActive, expectedActive, &key, 2, settings, activeContext) && exact;
        exact = reference(directSilent, expectedSilent, &zero, 2, settings, silentContext) && exact;
        exact = (a == expectedActive && b == expectedSilent) && exact;
        for (std::size_t ch = 0; ch < 2; ++ch) for (std::size_t i = 0; i < frames; ++i)
            difference = std::max(difference, std::abs(static_cast<double>(a.samples[ch][i]) - static_cast<double>(b.samples[ch][i])));
    }
    check(exact && difference > 1.e-5,
          "active spectral gain/key response differs from a connected silent key and remains exact against the authored cores");
}
template<class Sample> void continuation() {
    auto settings = settingsFor(1); settings.bands[0].dynamicLearn = true;
    settings.externalSidechain = false;
    auto backend = eq::makeBackend(); eq::Core direct;
    backend->prepare(48000, frames, 2, settings); direct.prepare({48000, frames, 2}, settings);
    bool exact = true;
    const auto render = [&](double rate, std::uint64_t block) {
        Audio<Sample> actual; actual.signal(block, rate); auto expected = actual;
        const auto context = direct.beginBlock(block, direct.latencySamples(), settings);
        run(*backend, actual, static_cast<const Audio<Sample> *>(nullptr), 0, settings, block, backend->advertisedLatency());
        exact = reference(direct, expected, static_cast<const Audio<Sample> *>(nullptr), 0, settings, context) && exact;
        exact = (actual == expected) && exact;
    };
    for (std::uint64_t block = 1; block <= 128; ++block) render(48000, block);
    const auto threshold = direct.learnedThreshold(0), knee = direct.learnedKnee(0);
    check(exact && std::isfinite(threshold) && std::isfinite(knee) && knee >= 2., "learning fixture reaches a real authored learned state");
    backend->release(); backend->prepare(96000, 128, 2, settings); direct.prepare({96000, 128, 2}, settings);
    check(direct.learnedThreshold(0) == threshold && direct.learnedKnee(0) == knee, "standalone authored reprepare preserves learned detector state");
    for (std::uint64_t block = 129; block <= 160; ++block) render(96000, block);
    settings.bands[0].dynamicLearn = false;
    backend->release(); backend->prepare(96000, frames, 2, settings); direct.prepare({96000, frames, 2}, settings);
    for (std::uint64_t block = 161; block <= 192; ++block) render(96000, block);
    settings.bands[0].dynamicLearn = true;
    backend->prepare(44100, frames, 2, settings); direct.prepare({44100, frames, 2}, settings);
    for (std::uint64_t block = 193; block <= 224; ++block) render(44100, block);
    check(exact && backend->processingIssue().empty(),
          "release/rate/capacity and learn-edge reprepare keep exact audio against the same retained authored EQ object");
}
template<class Sample> void asynchronousPdc() {
    auto settings = settingsFor(0); auto backend = eq::makeBackend(); eq::Core direct;
    backend->prepare(48000, frames, 2, settings); direct.prepare({48000, frames, 2}, settings);
    std::uint64_t physical = 0; int configured = backend->advertisedLatency();
    bool exact = true, complete = true;
    for (int stage = 0; stage < 4; ++stage) {
        settings.lookaheadMs = stage == 0 ? 2.f : stage == 2 ? 4.f : 0.f;
        settings.bands[0].spectralOn = stage == 1 || stage == 2;
        settings.spectralResolution = stage == 2 ? eq::Resolution::Medium : eq::Resolution::Low;
        direct.requestConfiguration(settings);
        const auto target = direct.pendingLatencyChange().samples;
        int admittedBlocks = 0; bool arrived = false;
        for (int attempt = 0; attempt < 2000 && admittedBlocks < 8; ++attempt) {
            backend->pumpMainThread();
            const auto advertised = backend->advertisedLatency();
            complete = complete && (advertised == configured || advertised == target);
            if (advertised == target) { configured = target; arrived = true; }
            Audio<Sample> actual; actual.signal(++physical, 48000); auto expected = actual;
            const auto context = direct.beginBlock(physical, configured, settings);
            run(*backend, actual, static_cast<const Audio<Sample> *>(nullptr), 0, settings, physical, configured, 0, 17);
            exact = reference(direct, expected, static_cast<const Audio<Sample> *>(nullptr), 0, settings, context, 0, 17) && exact;
            backend->pumpMainThread(); // owner readiness may land between segments
            run(*backend, actual, static_cast<const Audio<Sample> *>(nullptr), 0, settings, physical, configured, 17, 47);
            exact = reference(direct, expected, static_cast<const Audio<Sample> *>(nullptr), 0, settings, context, 17, 47) && exact;
            exact = (actual == expected) && exact;
            if (arrived) ++admittedBlocks;
            // Bounded functional waiting for real owner progress, never a CPU/time assertion.
            if (!arrived) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        check(arrived && admittedBlocks == 8 && backend->processingIssue().empty(), "real owner readiness reaches each complete PDC target through Main pumps and audio callbacks");
    }
    check(exact && complete, "pending lookahead/spectral plans preserve exact split audio and only whole advertised PDC totals");
}
void parkedFailure() {
    const auto initial = settingsFor(0); auto desired = initial; desired.lookaheadMs = 2.f;
    auto backend = eq::makeBackend(); backend->prepare(48000, frames, 2, initial);
    Audio<float> audio; audio.signal(1, 48000);
    run(*backend, audio, static_cast<const Audio<float> *>(nullptr), 0, desired, 1, 0);
    check(backend->processingIssue().empty(), "ordinary pending configuration is not reported as a failure");
    refuseAllocation = true; backend->pumpMainThread(); refuseAllocation = false;
    check(!backend->processingIssue().empty() && backend->advertisedLatency() == 0,
          "worker start failure is a nonfatal processing issue without fabricated PDC admission");
    eq::Core direct; direct.prepare({48000, frames, 2}, initial);
    audio.signal(2, 48000); auto expected = audio;
    // Use a fresh pair after stopped retry to prove the explicit failure clears.
    backend->release(); backend->prepare(48000, frames, 2, desired); direct.prepare({48000, frames, 2}, desired);
    const auto configured = backend->advertisedLatency();
    const auto context = direct.beginBlock(2, configured, desired);
    run(*backend, audio, static_cast<const Audio<float> *>(nullptr), 0, desired, 2, configured);
    const bool okay = reference(direct, expected, static_cast<const Audio<float> *>(nullptr), 0, desired, context);
    check(okay && audio == expected && backend->processingIssue().empty(), "stopped retry clears the parked issue and returns to exact prepared audio");
}
void nativeIdentityAndDuplicatePrepare() {
    adi::rows::PluginRef ref; ref.format = "internal"; ref.uid = "org.adidaw.mix.eq"; ref.name = "EQ";
    adi::engine::DeviceRequest request; request.ref = &ref; request.channels = 2; std::string error;
    auto a = adi::device::makeMixFunction(request, error), b = adi::device::makeMixFunction(request, error);
    check(a && b && a->paramCount() == 843 && a->processesDouble() && a->identity().uid == ref.uid,
          "existing native factory keeps the same identity, legacy EQ and additional Carve parameters and double capability");
    if (!a || !b) return;
    a->setParam("9", adi::device::ParamValue::fromNormalized(1));
    a->setParam("14", adi::device::ParamValue::fromNormalized(.7));
    a->setParam("17", adi::device::ParamValue::fromNormalized(1));
    const auto state = a->saveState("state");
    check(!state.empty() && b->loadState("state", state) && b->saveState("state") == state,
          "existing physical-float state roundtrips unchanged through the provider replacement");
    a->prepare(48000, frames); b->prepare(48000, frames); bool exact = true;
    for (std::uint64_t block = 1; block <= 48; ++block) {
        if (block == 33) b->prepare(48000, frames);
        Audio<double> first; first.signal(block, 48000); auto second = first;
        auto process = [&](adi::device::DeviceInstance &device, Audio<double> &audio) {
            auto out = audio.pointers(); const auto in = audio.keyPointers();
            adi::engine::NodeIo io; io.in64 = in.data(); io.out64 = out.data(); io.channels = 2;
            io.frames = frames; io.renderBlock = block; io.configuredLatency = device.latencySamples();
            AudioScope scope; device.process(io);
        };
        process(*a, first); process(*b, second); exact = (first == second) && exact;
    }
    check(exact, "native same-format duplicate prepare preserves continuous detector/filter history exactly");
}
void precisionHandoff() {
    adi::rows::PluginRef ref; ref.format="internal";ref.uid="org.adidaw.mix.eq";ref.name="EQ";
    adi::engine::DeviceRequest request;request.ref=&ref;request.channels=2;std::string error;
    auto device=adi::device::makeMixFunction(request,error);
    if (!device) { check(false,"precision fixture creates EQ"); return; }
    device->setParam("9",adi::device::ParamValue::fromNormalized(1));
    device->setParam("14",adi::device::ParamValue::fromNormalized(.8));
    const auto process = [&]<class Sample>(std::uint64_t block) {
        Audio<Sample> audio;audio.signal(block,48000);const auto dry=audio;
        auto out=audio.pointers();const auto in=audio.keyPointers();
        adi::engine::NodeIo io;io.channels=2;io.frames=frames;io.renderBlock=block;
        io.configuredLatency=device->latencySamples();
        if constexpr(std::is_same_v<Sample,float>) {io.in=in.data();io.out=out.data();}
        else {io.in64=in.data();io.out64=out.data();}
        { AudioScope scope;device->process(io); }
        return !(audio==dry);
    };
    device->willBeHanded(adi::engine::Precision::Float32);device->prepare(48000,frames);
    check(process.template operator()<float>(1),"float EQ processes before precision handoff");
    device->willBeHanded(adi::engine::Precision::Float64);device->prepare(48000,frames);
    check(process.template operator()<double>(2),"same-format float to double rebuild keeps EQ active");
    device->willBeHanded(adi::engine::Precision::Float32);device->prepare(48000,frames);
    check(process.template operator()<float>(3),"same-format double to float rebuild keeps EQ active");
}
template<class Sample> void nativeCarveKey() {
    adi::rows::PluginRef ref; ref.format="internal"; ref.uid="org.adidaw.mix.eq"; ref.name="EQ";
    adi::engine::DeviceRequest req; req.ref=&ref; req.channels=2; std::string error;
    auto device=adi::device::makeMixFunction(req,error);
    const auto set=[&](const char* id,double v){return device->setParam(id,adi::device::ParamValue::fromNormalized(v));};
    check(device && set("800",1) && set("801",1), "native Carve stage and amount are authorable");
    if (!device) return;
    if constexpr(std::is_same_v<Sample,double>) device->willBeHanded(adi::engine::Precision::Float64);
    device->prepare(48000,frames);
    adi::mix::carve::Core direct;
    const auto source=adi::device::carveReductionSource(*device);
    auto meter=adi::mix::carve::ReductionMailbox::observe(source);
    check(meter && !meter.read(),"fresh Carve lease has no reduction from earlier audio");
    adi::mix::carve::Settings settings; settings.amount=1;
    // Match the native physical state (including its float log-mapping round trip).
    settings.attackMs=static_cast<float>(device->getParam("803").real);
    settings.releaseMs=static_cast<float>(device->getParam("804").real);
    settings.lowHz=device->getParam("805").real;settings.highHz=device->getParam("806").real;
    direct.prepare({48000,frames,2},settings);
    bool exact=true, dry=true, measured=false, cleared=false; double inEnergy=0,outEnergy=0;
    for (int block=0;block<500;++block) {
        const bool connected=block>=32 && block<448;
        const bool changedSource=block==32 || block==310;
        if(changedSource) direct.reset(settings);
        Audio<Sample> actual,key;
        for(int i=0;i<frames;++i) {
            const auto sine=std::sin(2*std::numbers::pi*1000*(block*frames+i)/48000.);
            for (std::size_t ch=0;ch<2;++ch) {
                actual.samples[ch][i]=static_cast<Sample>(.18*sine);
                key.samples[ch][i]=static_cast<Sample>(block<310 ? .8*sine : 0.);
            }
        }
        const auto original=actual;
        auto expected=actual; auto ep=expected.pointers(); const auto kp=key.keyPointers();
        if(connected) exact=direct.process(ep.data(),kp.data(),2,frames,settings)&&exact;
        auto out=actual.pointers(); const auto in=actual.keyPointers();
        adi::engine::NodeIo io;io.channels=2;io.frames=frames;io.renderBlock=static_cast<std::uint64_t>(block+1);
        if(connected) io.keySource={block<310?2:3,9,1};
        if constexpr(std::is_same_v<Sample,double>){io.in64=in.data();io.out64=out.data();io.sidechain64=connected?kp.data():nullptr;}
        else {io.in=in.data();io.out=out.data();io.sidechain=connected?kp.data():nullptr;}
        {AudioScope scope;device->process(io);}
        exact=exact && actual==expected;
        if (block==250) {
            const auto snapshot=meter.read();
            const auto reference=direct.reductionSnapshot();
            measured=snapshot && snapshot->renderBlock==251 && snapshot->keyRoute==9 &&
                     snapshot->reduction && snapshot->reduction->active() &&
                     snapshot->reduction->magnitude(1000,0)<1. &&
                     snapshot->reduction->magnitude(1000,0)==reference.magnitude(1000,0);
        }
        if (block==448) {
            const auto snapshot=meter.read();
            cleared=snapshot && snapshot->renderBlock==449 && snapshot->keyRoute==0 && !snapshot->reduction;
        }
        if (!connected || block>=310) dry=dry && actual==original;
        if(block>250 && block<300)
            for(std::size_t i=0;i<frames;++i) { inEnergy+=std::pow(double(original.samples[0][i]),2); outEnergy+=std::pow(double(actual.samples[0][i]),2); }
    }
    check(exact,"native EQ then Carve matches the prepared direct Carve on every sample");
    check(measured && cleared,"Carve observes the running stage and withdraws its response on route loss");
    check(dry,"absent, retargeted silent, and disconnected keys pass the original samples");
    check(outEnergy>0 && outEnergy<inEnergy*.8,"active 1 kHz external key measurably reduces programme");
    set("809",1); Audio<Sample> a; a.signal(501,48000);auto original=a;auto out=a.pointers();const auto in=a.keyPointers();
    adi::engine::NodeIo io;io.channels=2;io.frames=frames;io.renderBlock=502;
    if constexpr(std::is_same_v<Sample,double>){io.in64=in.data();io.out64=out.data();}
    else {io.in=in.data();io.out=out.data();}
    {AudioScope scope;device->process(io);}
    check(a==original && device->latencySamples()==0,"arming key audition without a route leaves programme exact and adds zero latency");
}
template<class Sample> void nativeFocusKey(bool difference) {
    namespace focus=adi::mix::focus;
    adi::rows::PluginRef ref;ref.format="internal";ref.uid="org.adidaw.mix.eq";ref.name="EQ";
    adi::engine::DeviceRequest request;request.ref=&ref;request.channels=2;
    std::string error;auto device=adi::device::makeMixFunction(request,error);
    if(!device){check(false,"native Focus factory available");return;}
    auto set=[&](const char* id,double n){return device->setParam(id,adi::device::ParamValue::fromNormalized(n));};
    check(set("1000",1)&&set("1003",1)&&set("1001",difference?1:0)&&set("1006",.4),
          "Focus stage and detector node are authorable");
    if constexpr(std::is_same_v<Sample,double>) device->willBeHanded(adi::engine::Precision::Float64);
    device->prepare(48000,frames);
    focus::Settings settings;settings.detector=difference?focus::Detector::Difference:focus::Detector::SideChain;
    settings.nodes[0].enabled=true;settings.nodes[0].thresholdDb=device->getParam("1006").real;
    focus::Core direct;direct.prepare({48000,frames,2},settings);
    double activeDryEnergy=0,activeWetEnergy=0,firstReleasedDifference=0,lastReleasedDifference=0;
    bool exact=true;double dryPeakError=0;
    for(int block=0;block<1700;++block) {
        const bool connected=block>=32 && block<550;
        const bool replacement=block>=240 && block<300;
        if(block==32 || block==240 || block==300) direct.restartIirKey();
        Audio<Sample> actual,key;
        for(int i=0;i<frames;++i) {
            const double tone=std::sin(2*std::numbers::pi*1000*(block*frames+i)/48000.);
            actual.samples[0][i]=actual.samples[1][i]=static_cast<Sample>(.18*tone);
            key.samples[0][i]=key.samples[1][i]=static_cast<Sample>(replacement?0.:(difference?.012:.8)*tone);
        }
        const auto dry=actual;auto expected=dry;
        const auto kp=key.keyPointers(); auto ep=expected.pointers();
        const auto serial=static_cast<std::uint64_t>(block+1);
        const auto context=direct.beginBlock(serial,0,settings);
        exact=direct.process(ep.data(),connected?kp.data():nullptr,connected?2:0,frames,settings,context)&&exact;
        auto out=actual.pointers();const auto in=actual.keyPointers();
        adi::engine::NodeIo io;io.channels=2;io.frames=frames;io.renderBlock=serial;
        if(connected) io.keySource={replacement?3:2,9,1};
        // A raw buffer alone is not a realised native key.
        const bool hasPlane = connected || block < 32;
        if constexpr(std::is_same_v<Sample,double>) {io.in64=in.data();io.out64=out.data();io.sidechain64=hasPlane?kp.data():nullptr;}
        else {io.in=in.data();io.out=out.data();io.sidechain=hasPlane?kp.data():nullptr;}
        {AudioScope guard;device->process(io);}
        exact=exact && actual==expected; samplePairs+=2*frames;
        for(int i=0;i<frames;++i) {
            const auto before=static_cast<double>(dry.samples[0][i]),after=static_cast<double>(actual.samples[0][i]);
            if(block<32 || replacement) dryPeakError=std::max(dryPeakError,std::abs(after-before));
            if(block>=500 && block<550) {activeDryEnergy+=before*before;activeWetEnergy+=after*after;}
            if(block==550) firstReleasedDifference=std::max(firstReleasedDifference,std::abs(after-before));
            if(block>=1650) lastReleasedDifference=std::max(lastReleasedDifference,std::abs(after-before));
        }
    }
    const double attenuation=10*std::log10(activeWetEnergy/activeDryEnergy);
    std::printf("Native Focus %s/%s: gain %.5f dB, first release %.8g, settled %.8g, fresh/retarget error %.8g\n",
        difference?"Difference":"Side Chain",std::is_same_v<Sample,double>?"f64":"f32",
        attenuation,firstReleasedDifference,lastReleasedDifference,dryPeakError);
    check(exact,"native Focus equals the direct IIR on every sample over key changes in both detectors");
    check(dryPeakError<1e-12,"unrouted key planes and replacement silent routes preserve input within double-filter rounding");
    check(attenuation < -1 && firstReleasedDifference > .005 && lastReleasedDifference<1e-7,
          "external key audibly reduces, removal releases over time and settles to programme");
    check(device->latencySamples()==0 && device->processingIssue().empty(),"IIR-only stage adds zero samples of PDC");
}
void enableCarveDuringPlayback() {
    adi::rows::PluginRef ref; ref.format="internal"; ref.uid="org.adidaw.mix.eq"; ref.name="EQ";
    adi::engine::DeviceRequest req; req.ref=&ref;req.channels=2;std::string error;
    auto device=adi::device::makeMixFunction(req,error);
    device->prepare(48000,frames);
    device->setParam("801",adi::device::ParamValue::fromNormalized(1));
    const auto render=[&](int n){
        Audio<float> a,k;
        for(int i=0;i<frames;++i) {
            const float sine=static_cast<float>(std::sin(2*std::numbers::pi*1000*(n*frames+i)/48000.));
            a.samples[0][i]=a.samples[1][i]=.18f*sine;
            k.samples[0][i]=k.samples[1][i]=.8f*sine;
        }
        const auto dry=a; auto out=a.pointers(); const auto in=a.keyPointers(), key=k.keyPointers();
        adi::engine::NodeIo io;io.channels=2;io.frames=frames;io.renderBlock=static_cast<std::uint64_t>(n+1);
        io.in=in.data();io.out=out.data();io.sidechain=key.data();io.keySource={2,9,1};
        {AudioScope guard;device->process(io);}
        float change=0;
        for(int i=0;i<frames;++i)change=std::max(change,std::abs(a.samples[0][i]-dry.samples[0][i]));
        return change;
    };
    check(render(0)==0,"with a routed key Carve starts disabled and bit-exact dry");
    device->setParam("800",adi::device::ParamValue::fromNormalized(1));
    bool reducing=false;
    for(int block=1;block<300 && !reducing;++block) {
        const auto diff=render(block);
        device->pumpMainThread();
        reducing=diff>.02f;
        if (!reducing) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(reducing && device->latencySamples()==0 && device->processingIssue().empty(),
          "enabling Carve on a running native EQ arms its event-driven owner and audibly reduces");
    device->setParam("800",adi::device::ParamValue::fromNormalized(0));
    check(render(301)==0,"turning Carve off passes the same key and input dry immediately");
}
template<class Sample> void offlinePlanEdits() {
    const auto initial=settingsFor(0);auto wanted=initial;
    auto backend=eq::makeBackend(true), replay=eq::makeBackend(true);eq::Core direct;
    backend->prepare(48000,frames,2,initial);direct.prepare({48000,frames,2},initial);
    replay->prepare(48000,frames,2,initial);
    bool exact=true, changed=false, repeated=true;
    for(std::uint64_t block=1;block<=48;++block) {
        if(block==5) wanted.structure=eq::Structure::SVF;
        if(block==17) wanted.structure=eq::Structure::Parallel;
        if(block==33) wanted.structure=eq::Structure::Minimum;
        Audio<Sample> actual;actual.signal(block,48000);auto expected=actual;const auto dry=actual;
        auto main=actual.pointers();
        // Explicit offline service may allocate; never label it a live callback.
        backend->process(main.data(),nullptr,0,frames,wanted,block,0);
        auto second=dry;
        if(block%2) replay->pumpMainThread();
        auto firstPart=second.pointers(),lastPart=second.pointers(17);
        replay->process(firstPart.data(),nullptr,0,17,wanted,block,0);
        replay->process(lastPart.data(),nullptr,0,47,wanted,block,0);
        repeated=repeated&&(actual==second);
        // The direct core's ordinary begin considers a new request after its
        // admission check. Give the reference the same pre-begin request as
        // the explicit offline owner, rather than comparing different blocks.
        direct.requestConfiguration(wanted);
        const auto context=direct.beginBlock(block,0,wanted);
        exact=reference(direct,expected,static_cast<const Audio<Sample>*>(nullptr),0,wanted,context)&&exact;
        exact=(actual==expected)&&exact;changed=changed||!(actual==dry);
        // Deliberately no Main pump or scheduler wait: the export owns service.
    }
    check(exact&&changed&&backend->processingIssue().empty(),"offline latency-neutral structure edits match direct core on the requested block without worker scheduling");
    check(repeated,"fresh offline replays are bit-identical across whole/split blocks and different Main pump schedules");
}
} // namespace
int main() {
    for (bool difference : {false,true}) { nativeFocusKey<float>(difference);nativeFocusKey<double>(difference); }
    nativeCarveKey<float>();nativeCarveKey<double>();enableCarveDuringPlayback();
    for (double rate : {44100., 48000., 96000.}) for (int channels : {1, 2}) for (int mode = 0; mode < 3; ++mode) {
        exactMatrix<float>(rate, channels, mode); exactMatrix<double>(rate, channels, mode);
    }
    missingKeyMatchesSilence<float>(); missingKeyMatchesSilence<double>();
    spectralKeyIsDistinct<float>(); spectralKeyIsDistinct<double>();
    malformedPlanes<float>(); malformedPlanes<double>();
    continuation<float>(); continuation<double>();
    asynchronousPdc<float>(); asynchronousPdc<double>();
    parkedFailure(); nativeIdentityAndDuplicatePrepare();precisionHandoff();
    offlinePlanEdits<float>();offlinePlanEdits<double>();
    check(audioAllocations.load() == 0 && audioDeallocations.load() == 0, "native serial provider performs no callback allocation or free");
    std::printf("Native EQ serial: %d checks, %d failures, %llu sample pairs, %llu/%llu audio allocations/deallocations\n",
                checks, failures, static_cast<unsigned long long>(samplePairs),
                static_cast<unsigned long long>(audioAllocations.load()), static_cast<unsigned long long>(audioDeallocations.load()));
    return failures ? 1 : 0;
}
