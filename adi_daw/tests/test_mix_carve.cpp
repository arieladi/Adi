// SPDX-License-Identifier: AGPL-3.0-or-later
// Authored processing contracts with generated signals and no host dependency.
#include "adi/mix/carve/Core.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace {
bool inAudio = false;
std::size_t allocations = 0, deallocations = 0;
}
void *operator new(std::size_t size) {
    if (inAudio)
        ++allocations;
    if (void *memory = std::malloc(size ? size : 1))
        return memory;
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *memory) noexcept {
    if (inAudio && memory)
        ++deallocations;
    std::free(memory);
}
void operator delete[](void *memory) noexcept { ::operator delete(memory); }
void operator delete(void *memory, std::size_t) noexcept { ::operator delete(memory); }
void operator delete[](void *memory, std::size_t) noexcept { ::operator delete(memory); }

namespace {
namespace carve = adi::mix::carve;
constexpr std::size_t frames = 256;
constexpr double pi = 3.14159265358979323846;
int checks = 0, failures = 0;
void check(bool condition, const char *label) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}
struct AudioCall {
    bool previous = inAudio;
    AudioCall() { inAudio = true; }
    ~AudioCall() { inAudio = previous; }
};
template <class Sample = float> struct Audio {
    std::array<std::array<Sample, frames>, 2> samples{};
    std::array<Sample *, 2> pointers{samples[0].data(), samples[1].data()};
    std::array<const Sample *, 2> keyPointers{samples[0].data(), samples[1].data()};
    void tone(std::size_t offset, double frequency = 1000., double amplitude = .2,
              double rate = 48000., bool independent = false) {
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < frames; ++i) {
                const double f = independent && c == 1 ? frequency * 1.37 : frequency;
                // Use common source precision to test both audio port types.
                samples[c][i] = static_cast<Sample>(static_cast<float>(
                    amplitude * std::sin(2. * pi * f * static_cast<double>(offset + i) / rate)));
            }
    }
    void silence() { samples = {}; }
    bool finite() const {
        for (const auto &channel : samples)
            for (Sample value : channel)
                if (!std::isfinite(value))
                    return false;
        return true;
    }
    double energy(std::size_t channel) const {
        double sum = 0;
        for (Sample value : samples[channel])
            sum += static_cast<double>(value) * static_cast<double>(value);
        return sum;
    }
};
template <class Sample>
bool same(const Audio<Sample> &a, const Audio<Sample> &b) {
    return std::memcmp(a.samples.data(), b.samples.data(), sizeof(a.samples)) == 0;
}
template <class Sample>
bool process(carve::Core &core, Audio<Sample> &main, const Audio<Sample> *key,
             int keyChannels, const carve::Settings &settings, int count = static_cast<int>(frames)) {
    AudioCall call;
    return core.process(main.pointers.data(), key ? key->keyPointers.data() : nullptr,
                        keyChannels, count, settings);
}
bool noKey(carve::Core &core, Audio<float> &main, const carve::Settings &settings) {
    return process(core, main, static_cast<const Audio<float> *>(nullptr), 0, settings);
}

void reductionSnapshot() {
    constexpr double rate = 48000.;
    constexpr double frequency = rate / 32.;
    carve::Settings settings;
    settings.lowHz = 100.;
    settings.highHz = 10000.;
    settings.amount = .24f;
    settings.pan = 0;
    carve::Core shown, hidden;
    for (auto *core : {&shown, &hidden})
        core->prepare({rate, static_cast<int>(frames), 2}, settings);

    auto snapshot = shown.reductionSnapshot();
    check(!snapshot.active() && snapshot.lanes() == 2 &&
              snapshot.bandGain(0, 0) == 1.f && snapshot.magnitude(frequency, 0) == 1.,
          "a freshly prepared Carve stage has a neutral reduction snapshot");

    Audio<float> main, twin, key;
    bool unchanged = true;
    for (std::size_t block = 0; block < 48; ++block) {
        const auto offset = block * frames;
        key.tone(offset, frequency, .4, rate);
        main.tone(offset, frequency, .16, rate);
        twin.samples = main.samples;
        const bool accepted = process(shown, main, &key, 2, settings) &
                              process(hidden, twin, &key, 2, settings);
        unchanged &= accepted && same(main, twin);
        const AudioCall call;
        snapshot = shown.reductionSnapshot();
    }
    check(unchanged, "requesting visible Carve snapshots leaves every output sample unchanged");
    check(snapshot.active() && snapshot.wet() == 1.f && snapshot.mode() == carve::Mode::Stereo &&
              snapshot.magnitude(frequency, 0) < .9 && snapshot.magnitude(frequency, 1) > .999,
          "the left Pan endpoint cuts only the reported left response");
    check(snapshot.bandGain(carve::ReductionSnapshot::bandCount, 0) == 1.f &&
              snapshot.bandGain(0, 2) == 1.f && snapshot.magnitude(25000., 0) == 1. &&
              snapshot.magnitude(std::numeric_limits<double>::quiet_NaN(), 0) == 1.,
          "out-of-domain display queries return neutral gain");

    settings.freeze = true;
    settings.mode = carve::Mode::MidSide;
    settings.pan = 1;
    bool accepted = true;
    double expectedEnergy = 0;
    for (std::size_t block = 0; block < 48; ++block) {
        main.tone(block * frames, frequency, .16, rate);
        for (std::size_t i = 0; i < frames; ++i)
            main.samples[1][i] = -main.samples[0][i];
        expectedEnergy = main.energy(0);
        accepted &= noKey(shown, main, settings);
    }
    const auto frozen = shown.reductionSnapshot();
    check(accepted && frozen.active() && frozen.mode() == carve::Mode::MidSide &&
              frozen.magnitude(frequency, 0) > .999 && frozen.magnitude(frequency, 1) < .9,
          "a frozen curve retains its cut through key loss and follows Mid/Side placement");
    check(std::abs(frozen.magnitude(frequency, 1) - std::sqrt(main.energy(0) / expectedEnergy)) < .002,
          "the projected frozen side response matches steady measured programme reduction");
    check(snapshot.mode() == carve::Mode::Stereo && snapshot.magnitude(frequency, 0) < .9,
          "a retained display snapshot owns its data through later processing");

    settings.audition = true;
    key.tone(0, frequency, .4, rate);
    check(process(shown, main, &key, 2, settings) && shown.activity() == carve::Activity::Active &&
              !shown.reductionSnapshot().active(),
          "key audition can produce audio while the programme reduction snapshot stays neutral");
    settings.audition = false;
    settings.freeze = false;
    settings.enabled = false;
    check(noKey(shown, main, settings) && !shown.reductionSnapshot().active(),
          "an admitted disable clears the reported curve");
    settings.enabled = true;
    shown.reset(settings);
    check(!shown.reductionSnapshot().active(), "reset clears all reported reduction");
}

void monoReductionSnapshotRelease() {
    constexpr double rate = 96000.;
    constexpr double frequency = rate / 32.;
    carve::Settings settings;
    settings.mode = carve::Mode::MidSide;
    settings.pan = 1.f;
    settings.amount = .2f;
    carve::Core core;
    core.prepare({rate, static_cast<int>(frames), 1}, settings);
    Audio<float> main, key;
    bool accepted = true;
    for (std::size_t block = 0; block < 48; ++block) {
        key.tone(block * frames, frequency, .4, rate);
        main.tone(block * frames, frequency, .16, rate);
        accepted &= process(core, main, &key, 1, settings);
    }
    const auto active = core.reductionSnapshot();
    check(accepted && active.active() && active.lanes() == 1 && active.mode() == carve::Mode::Stereo &&
              active.magnitude(frequency, 0) < .9 && active.magnitude(frequency, 1) == 1.,
          "mono reduction uses the real-rate programme filter with no second lane or Pan scaling");

    for (std::size_t block = 0; block < 640; ++block) {
        main.tone(block * frames, frequency, .16, rate);
        accepted &= noKey(core, main, settings);
    }
    const auto settled = core.reductionSnapshot();
    check(accepted && core.activity() == carve::Activity::Sleeping && !settled.active() &&
              settled.magnitude(frequency, 0) == 1.,
          "normal release ends at the same neutral state as the audio engine");
}

void settingsAndAdmission() {
    carve::Settings settings;
    check(carve::valid(settings) && settings.enabled && settings.amount == .15f &&
              settings.pan == .5f && settings.mode == carve::Mode::Stereo,
          "default controls are complete and valid");
    auto edge = settings;
    edge.amount = 0;
    edge.pan = 1;
    edge.attackMs = .01f;
    edge.releaseMs = 700;
    edge.lowHz = edge.highHz = 20000;
    check(carve::valid(edge), "legal endpoint and coincident cutoff controls are accepted");
    std::array<carve::Settings, 9> invalid{};
    invalid.fill(settings);
    invalid[0].amount = -.01f;
    invalid[1].pan = 1.01f;
    invalid[2].attackMs = 0;
    invalid[3].releaseMs = 701;
    invalid[4].lowHz = 19;
    invalid[5].highHz = 20001;
    invalid[6].amount = std::numeric_limits<float>::quiet_NaN();
    invalid[7].lowHz = std::numeric_limits<double>::infinity();
    invalid[8].mode = static_cast<carve::Mode>(9);
    for (const auto &bad : invalid)
        check(!carve::valid(bad), "invalid continuous or discrete control rejected");

    carve::Core core;
    Audio main, key;
    main.tone(0);
    key.tone(0, 1000, .6);
    const auto untouched = main.samples;
    check(!process(core, main, &key, 2, settings) && main.samples == untouched,
          "unprepared core rejects audio without mutation");
    const std::array<carve::PrepareSpec, 6> invalidSpecs{{
        {0, 256, 2}, {44099, 256, 2}, {384001, 256, 2},
        {48000, 0, 2}, {48000, 256, 0}, {48000, 256, 3}}};
    for (const auto spec : invalidSpecs) {
        bool rejected = false;
        try {
            core.prepare(spec, settings);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        check(rejected, "unsupported preparation rejected explicitly");
    }
    core.prepare({48000, 256, 2}, settings);
    check(core.latencySamples() == 0, "Carve adds no latency");
    for (const auto &bad : invalid)
        check(!process(core, main, &key, 2, bad) && main.samples == untouched,
              "invalid runtime control leaves all audio untouched");
    check(!process(core, main, &key, 2, settings, -1) && main.samples == untouched,
          "negative frame count is rejected without mutation");
    check(!process(core, main, &key, 2, settings, 257) && main.samples == untouched,
          "over-capacity frame count is rejected without mutation");
    check(!process(core, main, &key, 3, settings) && main.samples == untouched,
          "unsupported key layout rejected without mutation");
    check(!process(core, main, static_cast<const Audio<float> *>(nullptr), 2, settings) &&
              main.samples == untouched,
          "missing declared key buffers rejected without mutation");
    {
        AudioCall call;
        check(core.process(static_cast<float *const *>(nullptr), nullptr, 0, 0, settings),
              "empty call permits absent buffers");
        check(!core.process(static_cast<float *const *>(nullptr), key.keyPointers.data(), 2, 1, settings),
              "nonempty call requires main buffers");
        std::array<float *, 2> incomplete{main.pointers[0], nullptr};
        check(!core.process(incomplete.data(), key.keyPointers.data(), 2, 1, settings) &&
                  main.samples == untouched,
              "all main channels validated before processing");
    }
}

void inactiveAndDisabled() {
    carve::Settings settings;
    carve::Core silent, absent, zero;
    silent.prepare({48000, 256, 2}, settings);
    absent.prepare({48000, 256, 2}, settings);
    auto noAmount = settings;
    noAmount.amount = 0;
    zero.prepare({48000, 256, 2}, noAmount);
    Audio<double> main, reference, key;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = 0; i < frames; ++i)
            reference.samples[c][i] = i % 3 == 0 ? -0. : .123456789012345 +
                                                        static_cast<double>(i + c) * 1.e-12;
    main.samples = reference.samples;
    check(process(silent, main, &key, 2, settings) && same(main, reference),
          "fresh silent-key double path preserves every input bit including signed zero");
    main.samples = reference.samples;
    check(process(absent, main, static_cast<const Audio<double> *>(nullptr), 0, settings) &&
              same(main, reference),
          "fresh missing-key double path preserves every input bit");
    key.tone(0, 1000, .6);
    main.samples = reference.samples;
    check(process(zero, main, &key, 2, noAmount) && same(main, reference),
          "fresh zero-amount path is exactly dry even with an active key");

    carve::Core paused, control;
    paused.prepare({48000, 256, 2}, settings);
    control.prepare({48000, 256, 2}, settings);
    Audio<float> a, b, floatKey;
    for (std::size_t block = 0; block < 12; ++block) {
        a.tone(block * frames, 733, .2, 48000, true);
        b.samples = a.samples;
        floatKey.tone(block * frames, 733, .6, 48000, true);
        process(paused, a, &floatKey, 2, settings);
        process(control, b, &floatKey, 2, settings);
    }
    const auto priorActivity = paused.activity();
    auto disabled = settings;
    disabled.enabled = false;
    disabled.lowHz = 900;
    disabled.highHz = 4100;
    bool bypassExact = true;
    for (std::size_t block = 0; block < 16; ++block) {
        a.tone(block * frames, 1511, .2, 48000, true);
        a.samples[0][0] = -0.f;
        b.samples = a.samples;
        bypassExact &= process(paused, a, &floatKey, 2, disabled) && same(a, b);
    }
    check(bypassExact && priorActivity == carve::Activity::Active &&
              paused.activity() == carve::Activity::Sleeping,
          "disabling reports sleeping after an active block and preserves every sample");
    a.tone(12 * frames, 733, .2, 48000, true);
    b.samples = a.samples;
    floatKey.tone(12 * frames, 733, .6, 48000, true);
    process(paused, a, &floatKey, 2, settings);
    process(control, b, &floatKey, 2, settings);
    check(same(a, b), "disabled calls preserve continuation history exactly");
}

void keyLayoutsAndRouting() {
    carve::Settings settings;
    settings.amount = .4f;
    carve::Core mono, stereo;
    mono.prepare({48000, 256, 2}, settings);
    stereo.prepare({48000, 256, 2}, settings);
    Audio a, b, key;
    bool equal = true;
    for (std::size_t block = 0; block < 40; ++block) {
        a.tone(block * frames, 819, .2, 48000, true);
        b.samples = a.samples;
        key.tone(block * frames, 819, .6);
        equal &= process(mono, a, &key, 1, settings) &&
                 process(stereo, b, &key, 2, settings) && same(a, b);
    }
    check(equal, "mono key broadcasts identically to duplicated stereo key");

    carve::Core forward, swapped;
    auto reverse = settings;
    settings.pan = .25f;
    reverse.pan = .75f;
    forward.prepare({48000, 256, 2}, settings);
    swapped.prepare({48000, 256, 2}, reverse);
    equal = true;
    Audio reverseKey;
    for (std::size_t block = 0; block < 32; ++block) {
        a.tone(block * frames, 617, .2, 48000, true);
        b.samples[0] = a.samples[1];
        b.samples[1] = a.samples[0];
        key.tone(block * frames, 617, .7, 48000, true);
        reverseKey.samples[0] = key.samples[1];
        reverseKey.samples[1] = key.samples[0];
        process(forward, a, &key, 2, settings);
        process(swapped, b, &reverseKey, 2, reverse);
        equal &= a.samples[0] == b.samples[1] && a.samples[1] == b.samples[0];
    }
    check(equal, "swapping channels and complementing Pan swaps the output");

    auto energyAt = [](carve::Mode mode, float pan, bool antiphase) {
        carve::Settings s;
        s.amount = .4f;
        s.mode = mode;
        s.pan = pan;
        carve::Core core;
        core.prepare({48000, 256, 2}, s);
        Audio programme, sidechain;
        for (std::size_t block = 0; block < 80; ++block) {
            programme.tone(block * frames);
            if (antiphase)
                for (auto &v : programme.samples[1])
                    v = -v;
            sidechain.tone(block * frames, 1000, .7);
            process(core, programme, &sidechain, 2, s);
        }
        return std::array<double, 2>{programme.energy(0), programme.energy(1)};
    };
    const auto left = energyAt(carve::Mode::Stereo, 0, false);
    const auto right = energyAt(carve::Mode::Stereo, 1, false);
    check(left[0] < left[1] * .8 && right[1] < right[0] * .8,
          "L/R Pan endpoints assign reduction to the intended channel");
    const auto mid = energyAt(carve::Mode::MidSide, 0, false);
    const auto commonProtected = energyAt(carve::Mode::MidSide, 1, false);
    check(mid[0] < commonProtected[0] * .8 && mid[0] == mid[1] &&
              commonProtected[0] == commonProtected[1],
          "M/S Pan distinguishes common programme from the side component");
    const auto side = energyAt(carve::Mode::MidSide, 1, true);
    const auto differenceProtected = energyAt(carve::Mode::MidSide, 0, true);
    check(side[0] < differenceProtected[0] * .8 && side[0] == side[1],
          "M/S side reduction preserves channel antisymmetry");
}

void releaseFreezeAndAmount() {
    carve::Settings settings;
    settings.amount = .4f;
    carve::Core missing, connected, frozen;
    missing.prepare({48000, 256, 2}, settings);
    connected.prepare({48000, 256, 2}, settings);
    frozen.prepare({48000, 256, 2}, settings);
    Audio a, b, held, key, dry;
    for (std::size_t block = 0; block < 80; ++block) {
        a.tone(block * frames);
        b.samples = held.samples = a.samples;
        key.tone(block * frames, 1000, .7);
        process(missing, a, &key, 2, settings);
        process(connected, b, &key, 2, settings);
        process(frozen, held, &key, 2, settings);
    }
    auto freeze = settings;
    freeze.freeze = true;
    key.silence();
    bool equalRelease = true, bounded = true;
    for (std::size_t block = 80; block < 680; ++block) {
        dry.tone(block * frames);
        a.samples = b.samples = held.samples = dry.samples;
        equalRelease &= noKey(missing, a, settings) &&
                        process(connected, b, &key, 2, settings) && same(a, b);
        noKey(frozen, held, freeze);
        bounded &= a.finite() && held.finite();
    }
    check(equalRelease, "key disconnection and connected zero key have identical release");
    check(bounded && missing.activity() == carve::Activity::Sleeping && same(a, dry),
          "key loss releases to a finite exact dry state");
    check(frozen.activity() == carve::Activity::Active && held.energy(0) < dry.energy(0) * .8,
          "explicit Freeze retains its audible curve after key disconnection");
    for (std::size_t block = 680; block < 1280; ++block) {
        held.tone(block * frames);
        dry.samples = held.samples;
        noKey(frozen, held, settings);
    }
    check(frozen.activity() == carve::Activity::Sleeping && same(held, dry),
          "releasing Freeze after key loss reaches exact dry");

    carve::Core amount;
    amount.prepare({48000, 256, 2}, settings);
    for (std::size_t block = 0; block < 80; ++block) {
        a.tone(block * frames);
        key.tone(block * frames, 1000, .7);
        process(amount, a, &key, 2, settings);
    }
    auto zero = settings;
    zero.amount = 0;
    for (std::size_t block = 80; block < 100; ++block) {
        a.tone(block * frames);
        dry.samples = a.samples;
        key.tone(block * frames, 1000, .7);
        process(amount, a, &key, 2, zero);
    }
    check(same(a, dry), "zero amount settles to exact dry while the key remains active");

    carve::Core retainedHold;
    retainedHold.prepare({48000, 256, 2}, settings);
    for (std::size_t block = 0; block < 80; ++block) {
        a.tone(block * frames);
        key.tone(block * frames, 1000, .7);
        process(retainedHold, a, &key, 2, settings);
    }
    auto silentHold = settings;
    silentHold.freeze = true;
    silentHold.amount = 0;
    key.silence();
    for (std::size_t block = 80; block < 680; ++block) {
        a.tone(block * frames);
        dry.samples = a.samples;
        process(retainedHold, a, &key, 2, silentHold);
    }
    check(same(a, dry) && retainedHold.activity() == carve::Activity::Sleeping,
          "zero amount permits exact dry sleep while a deliberate curve is held");
    silentHold.amount = settings.amount;
    for (std::size_t block = 680; block < 700; ++block) {
        a.tone(block * frames);
        dry.samples = a.samples;
        noKey(retainedHold, a, silentHold);
    }
    check(a.finite() && retainedHold.activity() == carve::Activity::Active &&
              a.energy(0) < dry.energy(0) * .8,
          "restoring amount recalls the held curve after sleep without a new key");
}

void auditionAndLifecycle() {
    carve::Settings settings;
    settings.audition = true;
    carve::Core first, second;
    first.prepare({48000, 256, 2}, settings);
    second.prepare({48000, 256, 2}, settings);
    Audio a, b, key;
    bool independent = true;
    for (std::size_t block = 0; block < 40; ++block) {
        a.tone(block * frames, 333, .9, 48000, true);
        b.tone(block * frames, 1493, .1, 48000, true);
        key.tone(block * frames, 1000, .6, 48000, true);
        independent &= process(first, a, &key, 2, settings) &&
                       process(second, b, &key, 2, settings) && same(a, b);
    }
    check(independent && a.energy(0) > 0 && a.samples[0] != a.samples[1],
          "audition follows each key channel independently of the main signal");
    key.silence();
    for (std::size_t block = 0; block < 800; ++block) {
        a.tone(block * frames);
        process(first, a, &key, 2, settings);
    }
    check(a.energy(0) == 0 && a.energy(1) == 0 && first.activity() == carve::Activity::Sleeping,
          "audition releases its filter tail to silence, not dry programme");

    settings.audition = false;
    for (const double rate : {44100., 48000., 96000.}) {
        carve::Core changed, fresh;
        changed.prepare({rate, 256, 2}, settings);
        for (std::size_t block = 0; block < 20; ++block) {
            a.tone(block * frames, 991, .2, rate, true);
            key.tone(block * frames, 991, .6, rate, true);
            process(changed, a, &key, 2, settings);
        }
        auto narrow = settings;
        narrow.lowHz = 450;
        narrow.highHz = 4200;
        fresh.prepare({rate, 256, 2}, narrow);
        a.tone(20 * frames, 991, .2, rate, true);
        b.samples = a.samples;
        key.tone(20 * frames, 991, .6, rate, true);
        process(changed, a, &key, 2, narrow);
        process(fresh, b, &key, 2, narrow);
        check(a.finite() && b.finite(), "live cutoff update and fresh preparation remain finite");
        changed.reset(narrow);
        fresh.prepare({rate, 256, 2}, narrow);
        a.tone(0, 991, .2, rate, true);
        b.samples = a.samples;
        key.tone(0, 991, .6, rate, true);
        process(changed, a, &key, 2, narrow);
        process(fresh, b, &key, 2, narrow);
        check(same(a, b), "reset reproduces a fresh prepared instance at each supported rate");
        auto invalid = narrow;
        invalid.pan = std::numeric_limits<float>::quiet_NaN();
        changed.reset(invalid);
        a.tone(frames, 991, .2, rate, true);
        b.samples = a.samples;
        key.tone(frames, 991, .6, rate, true);
        process(changed, a, &key, 2, narrow);
        process(fresh, b, &key, 2, narrow);
        check(same(a, b), "invalid reset leaves continuation state unchanged");
    }
    carve::Core mono;
    mono.prepare({48000, 256, 1}, settings);
    a.tone(0, 1000, .2, 48000, true);
    const auto untouchedRight = a.samples[1];
    key.tone(0, 1000, .6);
    check(process(mono, a, &key, 1, settings) && a.finite() && a.samples[1] == untouchedRight,
          "mono programme processes only its declared channel");

    carve::Core floatPort, doublePort;
    floatPort.prepare({48000, 256, 2}, settings);
    doublePort.prepare({48000, 256, 2}, settings);
    Audio<double> wide, wideKey;
    bool precision = true;
    for (std::size_t block = 0; block < 32; ++block) {
        a.tone(block * frames, 1301, .2, 48000, true);
        wide.tone(block * frames, 1301, .2, 48000, true);
        key.tone(block * frames, 1301, .6, 48000, true);
        wideKey.tone(block * frames, 1301, .6, 48000, true);
        process(floatPort, a, &key, 2, settings);
        process(doublePort, wide, &wideKey, 2, settings);
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < frames; ++i)
                precision &= static_cast<double>(a.samples[c][i]) == wide.samples[c][i];
    }
    check(precision, "both audio ports honor the declared common float DSP boundary");
}

void segmentationAndLiveControls() {
    carve::Settings settings;
    carve::Core whole, segmented;
    whole.prepare({48000, 256, 2}, settings);
    segmented.prepare({48000, 256, 2}, settings);
    Audio a, b, key;
    double maximumError = 0;
    bool accepted = true;
    for (std::size_t block = 0; block < 40; ++block) {
        if (block == 12) {
            settings.lowHz = 300;
            settings.highHz = 5000;
        }
        if (block == 24) {
            settings.attackMs = 13;
            settings.releaseMs = 170;
        }
        a.tone(block * frames, 713, .2, 48000, true);
        b.samples = a.samples;
        key.tone(block * frames, 997, .2, 48000, true);
        for (auto &channel : key.samples)
            for (auto &sample : channel)
                sample += .4f;
        accepted &= process(whole, a, &key, 2, settings);
        std::size_t offset = 0;
        for (const int count : {17, 113, 126}) {
            std::array<float *, 2> mainPointers{b.pointers[0] + offset, b.pointers[1] + offset};
            std::array<const float *, 2> keyPointers{key.keyPointers[0] + offset,
                                                   key.keyPointers[1] + offset};
            {
                AudioCall call;
                accepted &= segmented.process(mainPointers.data(), keyPointers.data(), 2, count, settings);
            }
            offset += static_cast<std::size_t>(count);
        }
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < frames; ++i)
                maximumError = std::max(maximumError, std::abs(static_cast<double>(a.samples[c][i]) -
                                                             static_cast<double>(b.samples[c][i])));
    }
    check(accepted && maximumError < 1.e-6,
          "continuously active key tolerates nonuniform call segmentation and live coefficient edits");
}

void bufferAliasingAndRejectedCalls() {
    for (const bool audition : {false, true})
        for (const int keyChannels : {1, 2}) {
            carve::Settings settings;
            settings.audition = audition;
            settings.mode = keyChannels == 1 ? carve::Mode::MidSide : carve::Mode::Stereo;
            carve::Core aliased, separate;
            aliased.prepare({48000, 256, 2}, settings);
            separate.prepare({48000, 256, 2}, settings);
            Audio a, b, key;
            bool equal = true;
            for (std::size_t block = 0; block < 32; ++block) {
                a.tone(block * frames, 829, .4, 48000, true);
                b.samples = key.samples = a.samples;
                {
                    AudioCall call;
                    equal &= aliased.process(a.pointers.data(), a.keyPointers.data(), keyChannels,
                                             static_cast<int>(frames), settings);
                }
                equal &= process(separate, b, &key, keyChannels, settings) && same(a, b);
            }
            check(equal, "exact main/key buffer alias preserves normal and audition results");
        }

    carve::Settings settings;
    carve::Core checked, uninterrupted;
    checked.prepare({48000, 256, 2}, settings);
    uninterrupted.prepare({48000, 256, 2}, settings);
    Audio a, b, key;
    a.tone(0, 777);
    b.samples = a.samples;
    key.tone(0, 777, .7);
    process(checked, a, &key, 2, settings);
    process(uninterrupted, b, &key, 2, settings);
    auto bad = settings;
    bad.attackMs = 0;
    a.tone(frames, 777);
    b.samples = a.samples;
    check(!process(checked, a, &key, 2, bad) && same(a, b),
          "invalid live controls do not change audio");
    {
        AudioCall call;
        const float *shiftedKey[]{a.keyPointers[0]+1};
        check(!checked.process(a.pointers.data(), shiftedKey, 1, static_cast<int>(frames)-1, settings) &&
                  same(a, b),
              "partial main/key overlap is rejected before changing programme");
        float *overlappingMain[]{a.pointers[0], a.pointers[0]+1};
        check(!checked.process(overlappingMain, key.keyPointers.data(), 2, static_cast<int>(frames)-1, settings) &&
                  same(a, b),
              "overlapping writable programme planes are rejected before changing programme");
    }
    auto disabled = settings;
    disabled.enabled = false;
    check(process(checked, a, static_cast<const Audio<float> *>(nullptr), 2, disabled) && same(a, b),
          "disabled stage does not require or read declared key buffers");
    key.tone(frames, 777, .7);
    process(checked, a, &key, 2, settings);
    process(uninterrupted, b, &key, 2, settings);
    check(same(a, b), "rejected and disabled calls leave the following signal history unchanged");
}

void inactiveComponentsAndWake() {
    carve::Settings settings;
    settings.amount = .4f;
    carve::Core cancelled;
    cancelled.prepare({48000, 256, 2}, settings);
    Audio main, dry, key;
    main.tone(0, 733, .2, 48000, true);
    main.samples[0][0] = -0.f;
    dry.samples = main.samples;
    key.tone(0, 1000, .7);
    for (std::size_t i = 0; i < frames; ++i)
        key.samples[1][i] = -key.samples[0][i];
    check(process(cancelled, main, &key, 2, settings) && same(main, dry) &&
              cancelled.activity() == carve::Activity::Sleeping,
          "cancelled detector component stays exactly inactive despite nonzero key channels");

    carve::Core waking;
    waking.prepare({48000, 256, 2}, settings);
    bool finiteAndResponsive = true, returnedDry = true, gradualStart = true;
    for (std::size_t cycle = 0; cycle < 2; ++cycle) {
        for (std::size_t block = 0; block < 80; ++block) {
            main.tone(block * frames);
            key.tone(block * frames, 1000, .7);
            process(waking, main, &key, 2, settings);
        }
        key.silence();
        for (std::size_t block = 0; block < 600; ++block) {
            main.tone(block * frames);
            dry.samples = main.samples;
            process(waking, main, &key, 2, settings);
        }
        returnedDry &= same(main, dry) && waking.activity() == carve::Activity::Sleeping;
        main.samples[0].fill(.2f);
        main.samples[1].fill(-.1f);
        key.samples[0].fill(.7f);
        key.samples[1].fill(.7f);
        process(waking, main, &key, 2, settings);
        gradualStart &= std::abs(main.samples[0][0] - .2f) < .005f &&
                        std::abs(main.samples[1][0] + .1f) < .005f;
        for (std::size_t block = 0; block < 40; ++block) {
            main.tone(block * frames);
            dry.samples = main.samples;
            key.tone(block * frames, 1000, .7);
            process(waking, main, &key, 2, settings);
        }
        finiteAndResponsive &= main.finite() && main.energy(0) < dry.energy(0) * .8;
    }
    check(returnedDry && gradualStart && finiteAndResponsive,
          "repeated sleep and wake preserve finite tails, gradual entry and useful reduction");
}

template <class Sample> void monoPanAndRelease() {
    for (const double rate : {44100., 48000., 96000.})
        for (const auto mode : {carve::Mode::Stereo, carve::Mode::MidSide})
            for (int layout = 0; layout < 5; ++layout) {
                std::array<carve::Core, 4> cores;
                std::array<carve::Settings, 4> settings;
                for (std::size_t index = 0; index < cores.size(); ++index) {
                    auto &s = settings[index];
                    s.amount = .25f; s.pan = index == 0 ? 0.f : index == 2 ? 1.f : .5f;
                    s.attackMs = 1; s.releaseMs = 1; s.lowHz = 300; s.highHz = 6000; s.mode = mode;
                    cores[index].prepare({rate, static_cast<int>(frames), 1}, s);
                }
                std::array<Audio<Sample>, 4> output;
                Audio<Sample> dry, key;
                bool equal = true, undeclared = true;
                const int keyChannels = layout == 0 ? 1 : 2;
                for (std::size_t block = 0; block < 32; ++block) {
                    dry.tone(block * frames, 997, .2, rate);
                    key.tone(block * frames, 997, .7, rate, layout == 3);
                    if (layout == 1) key.samples[1].fill(Sample(0));
                    if (layout == 2) key.samples[0].fill(Sample(0));
                    if (layout == 4)
                        for (std::size_t i = 0; i < frames; ++i) key.samples[1][i] = -key.samples[0][i];
                    settings[3].pan = block % 3 == 0 ? 0.f : 1.f;
                    for (std::size_t index = 0; index < cores.size(); ++index) {
                        output[index].samples = dry.samples;
                        equal &= process(cores[index], output[index], &key, keyChannels, settings[index]);
                        equal &= same(output[index], output[0]) && cores[index].activity() == cores[0].activity();
                        undeclared &= output[index].samples[1] == dry.samples[1] && output[index].finite();
                    }
                }
                check(equal && undeclared, "mono Pan endpoints and live Pan edits preserve exact samples and activity for every key layout");
                if (layout == 4) {
                    check(same(output[0], dry) && cores[0].activity() == carve::Activity::Sleeping,
                          "a fresh antiphase stereo key leaves mono programme exactly dry and sleeping");
                } else {
                    check(output[0].energy(0) < dry.energy(0) * .97 && cores[0].activity() == carve::Activity::Active,
                          "mono Pan comparison has actual active reduction rather than equally dry controls");
                }
                key.silence();
                bool sleeping = false;
                for (std::size_t block = 32; block < 192; ++block) {
                    dry.tone(block * frames, 997, .2, rate);
                    for (std::size_t index = 0; index < cores.size(); ++index) {
                        output[index].samples = dry.samples;
                        equal &= process(cores[index], output[index], index % 2 ? &key : nullptr,
                                         index % 2 ? keyChannels : 0, settings[index]);
                        equal &= same(output[index], output[0]) && cores[index].activity() == cores[0].activity();
                    }
                    sleeping = cores[0].activity() == carve::Activity::Sleeping && same(output[0], dry);
                    if (sleeping) break;
                }
                if (!(equal && sleeping))
                    std::printf("mono release diagnostic: rate=%.0f layout=%d mode=%d bytes=%zu equal=%d sleep=%d\n",
                                rate, layout, static_cast<int>(mode), sizeof(Sample), equal, sleeping);
                check(equal && sleeping,
                      "mono Pan remains neutral through zero or disconnected key release and exact dry sleep");
            }
    // Observe every release sample so the demand threshold cannot slip between blocks.
    for (const double rate : {44100., 48000., 96000.}) {
        std::array<carve::Core, 3> cores;
        std::array<carve::Settings, 3> settings;
        std::array<Audio<Sample>, 3> output;
        Audio<Sample> key;
        for (std::size_t index = 0; index < cores.size(); ++index) {
            auto &s = settings[index];
            s.amount = .1f; s.pan = static_cast<float>(index) * .5f;
            s.attackMs = s.releaseMs = 1; s.lowHz = 300; s.highHz = 6000;
            cores[index].prepare({rate, static_cast<int>(frames), 1}, s);
        }
        for (std::size_t block = 0; block < 24; ++block) {
            key.tone(block * frames, 997, .7, rate);
            for (std::size_t index = 0; index < cores.size(); ++index) {
                output[index].tone(block * frames, 997, .2, rate);
                process(cores[index], output[index], &key, 1, settings[index]);
            }
        }
        key.silence();
        bool equal = true, releasing = false, sleeping = false;
        for (int sample = 0; sample < static_cast<int>(rate / 3); ++sample) {
            for (std::size_t index = 0; index < cores.size(); ++index) {
                output[index].samples[0][0] = Sample(.2);
                equal &= process(cores[index], output[index], &key, 1, settings[index], 1);
                equal &= output[index].samples[0][0] == output[0].samples[0][0] &&
                         cores[index].activity() == cores[0].activity();
            }
            releasing |= cores[0].activity() == carve::Activity::Releasing;
            sleeping = cores[0].activity() == carve::Activity::Sleeping;
            if (sleeping) break;
        }
        if (!(equal && releasing))
            std::printf("mono threshold diagnostic: rate=%.0f bytes=%zu equal=%d release=%d sleep=%d\n",
                        rate, sizeof(Sample), equal, releasing, sleeping);
        check(equal && releasing, "mono release-demand threshold is Pan-neutral at every actual sample");
    }
}

template <class Sample> void monoAuditionFold() {
    for (const double rate : {44100., 48000., 96000.})
        for (const auto mode : {carve::Mode::Stereo, carve::Mode::MidSide})
            for (const float pan : {0.f, .5f, 1.f}) {
                carve::Settings settings;
                settings.audition = true; settings.pan = pan; settings.mode = mode;
                settings.lowHz = 300; settings.highHz = 6000;
                std::array<carve::Core, 6> cores;
                for (auto &core : cores) core.prepare({rate, static_cast<int>(frames), 1}, settings);
                std::array<Audio<Sample>, 6> output, keys;
                bool equal = true, cancellation = true;
                for (std::size_t block = 0; block < 32; ++block) {
                    Audio<Sample> source;
                    source.tone(block * frames, 997, .6, rate);
                    keys[0].samples = source.samples; keys[0].samples[1].fill(Sample(0));
                    keys[1].samples = source.samples; keys[1].samples[0].fill(Sample(0));
                    keys[2].samples = source.samples;
                    for (auto &value : keys[2].samples[0]) value *= Sample(.5);
                    keys[3].tone(block * frames, 997, .6, rate, true);
                    for (std::size_t i = 0; i < frames; ++i) {
                        const float left = static_cast<float>(keys[3].samples[0][i]);
                        const float right = static_cast<float>(keys[3].samples[1][i]);
                        keys[4].samples[0][i] = static_cast<Sample>((left + right) * .5f);
                        keys[5].samples[0][i] = source.samples[0][i];
                        keys[5].samples[1][i] = -source.samples[0][i];
                    }
                    for (std::size_t index = 0; index < cores.size(); ++index) {
                        output[index].tone(block * frames, 733, .2, rate);
                        equal &= process(cores[index], output[index], &keys[index], index == 2 || index == 4 ? 1 : 2, settings);
                    }
                    equal &= output[0].samples[0] == output[1].samples[0] && output[0].samples[0] == output[2].samples[0] &&
                             output[3].samples[0] == output[4].samples[0] && output[0].finite() && output[3].finite();
                    cancellation &= output[5].energy(0) == 0 && cores[5].activity() == carve::Activity::Sleeping;
                }
                check(equal && output[1].energy(0) > 1.e-10 && cores[1].activity() == carve::Activity::Active,
                      "mono audition keeps left-only, right-only and independently folded stereo keys equal to their mono controls");
                check(cancellation, "mono audition activity uses its folded source and stays sleeping for a fresh antiphase key");
                for (std::size_t block = 32; block < 192; ++block)
                    for (std::size_t index = 0; index < cores.size(); ++index) {
                        keys[index].silence(); output[index].tone(block * frames, 733, .2, rate);
                        process(cores[index], output[index], index % 2 ? &keys[index] : nullptr, index % 2 ? 2 : 0, settings);
                    }
                bool silent = true;
                for (std::size_t index = 0; index < cores.size(); ++index)
                    silent &= output[index].energy(0) == 0 && cores[index].activity() == carve::Activity::Sleeping;
                check(silent, "mono audition releases zero and absent key inputs to exact monitored silence");
            }
}

template <class Sample> void amountZeroContinuity() {
    for (const double rate : {44100., 48000., 96000.}) {
        carve::Settings settings;
        settings.amount = .25f; settings.attackMs = 100; settings.releaseMs = 700;
        settings.lowHz = 300; settings.highHz = 6000;
        carve::Core subject, control, reset;
        subject.prepare({rate, static_cast<int>(frames), 2}, settings);
        control.prepare({rate, static_cast<int>(frames), 2}, settings);
        reset.prepare({rate, static_cast<int>(frames), 2}, settings);
        Audio<Sample> a, b, fresh, key, dry;
        auto zero = settings; zero.amount = 0;
        bool dryZero = true;
        for (std::size_t block = 0; block < 64; ++block) {
            a.silence(); b.silence();
            key.tone(block * frames, block < 40 ? 997. : 1413., .7, rate, true);
            process(subject, a, &key, 2, block < 40 ? settings : zero);
            process(control, b, &key, 2, settings);
            if (block >= 42) dryZero &= a.energy(0) == 0 && a.energy(1) == 0;
        }
        key.silence();
        const auto blendComplete = static_cast<std::size_t>(std::ceil(rate * .005)) + 2;
        bool exact = true, differsFromReset = false, checked = false;
        for (std::size_t block = 0; block < 2; ++block) {
            dry.tone((64 + block) * frames, 1109, .2, rate, true);
            a.samples = b.samples = fresh.samples = dry.samples;
            process(subject, a, &key, 2, settings);
            process(control, b, &key, 2, settings);
            process(reset, fresh, &key, 2, settings);
            for (std::size_t i = 0; i < frames; ++i)
                if (block * frames + i >= blendComplete)
                    for (std::size_t channel = 0; channel < 2; ++channel) {
                        exact &= a.samples[channel][i] == b.samples[channel][i];
                        differsFromReset |= a.samples[channel][i] != fresh.samples[channel][i];
                        checked = true;
                    }
        }
        check(dryZero && checked && exact && differsFromReset,
              "amount-zero interval preserves the live detector curve at the first post-blend samples with no key to relearn");
    }
}

template <class Sample> void coefficientHistoryContinuity() {
    for (const double rate : {44100., 48000., 96000.})
        for (int variant = 0; variant < 3; ++variant) {
            carve::Settings settings;
            settings.amount = .03f; settings.lowHz = 1000; settings.highHz = 500;
            settings.audition = variant == 1;
            carve::Core subject, control;
            subject.prepare({rate, static_cast<int>(frames), 2}, settings);
            control.prepare({rate, static_cast<int>(frames), 2}, settings);
            Audio<Sample> a, b, key, dry;
            for (std::size_t block = 0; block < 80; ++block) {
                dry.tone(block * frames, 1000, .2, rate, true);
                a.samples = b.samples = dry.samples; key.tone(block * frames, 1000, .7, rate);
                process(subject, a, &key, 2, settings); process(control, b, &key, 2, settings);
            }
            check(a.energy(0) > 1.e-12 && (settings.audition || a.energy(0) < dry.energy(0) * .99),
                  "equivalent-cutoff fixture has nonzero filter history and an effective active curve");
            settings.freeze = variant == 2;
            auto changed = settings; changed.highHz = 700;
            bool exact = true;
            for (std::size_t block = 80; block < 84; ++block) {
                a.tone(block * frames, 1000, .2, rate, true); b.samples = a.samples;
                key.tone(block * frames, 1000, .7, rate);
                exact &= process(subject, a, &key, 2, changed) && process(control, b, &key, 2, settings) && same(a, b);
            }
            check(exact, "forced rebuild with identical effective cutoffs preserves every immediate normal, audition and held sample");
        }
}

template <class Sample> void realCoefficientTails() {
    for (const double rate : {44100., 48000., 96000.}) {
        carve::Settings settings;
        settings.amount = .3f; settings.lowHz = 300; settings.highHz = 6000;
        carve::Core programme, detector;
        programme.prepare({rate, static_cast<int>(frames), 2}, settings);
        Audio<Sample> main, key;
        for (std::size_t block = 0; block < 80; ++block) {
            main.silence(); key.tone(block * frames, 997, .7, rate);
            process(programme, main, &key, 2, settings);
        }
        settings.freeze = true;
        main.silence(); main.samples[0].back() = Sample(.6); main.samples[1].back() = Sample(-.4);
        process(programme, main, &key, 2, settings);
        auto changed = settings; changed.lowHz = 450; changed.highHz = 4200;
        main.silence(); key.silence(); process(programme, main, &key, 2, changed);
        check(main.finite() && main.energy(0) > 1.e-16,
              "a real cutoff change retains the immediate programme impulse tail under a matured held curve");
        settings.freeze = false; settings.audition = true;
        detector.prepare({rate, static_cast<int>(frames), 2}, settings);
        main.silence(); key.silence(); key.samples[0].back() = Sample(.7); key.samples[1].back() = Sample(-.2);
        process(detector, main, &key, 2, settings);
        changed = settings; changed.lowHz = 450; changed.highHz = 4200;
        main.silence(); key.silence(); process(detector, main, &key, 2, changed);
        check(main.finite() && main.energy(0) > 1.e-16,
              "a real cutoff change retains the immediate detector impulse tail with no new key input");
    }
}
template <class Sample>
void nonFiniteInput() {
    for (const bool audition : {false, true}) {
        carve::Settings settings;
        settings.amount = .6f;
        settings.audition = audition;
        carve::Core subject, zeros;
        subject.prepare({48000, 256, 2}, settings);
        zeros.prepare({48000, 256, 2}, settings);
        Audio<Sample> a, b, key, cleanKey;
        bool coincides = true;
        for (std::size_t block = 0; block < 96; ++block) {
            a.tone(block * frames, 900, .3, 48000, true);
            key.tone(block * frames, 900, .7, 48000, true);
            b.samples = a.samples;
            cleanKey.samples = key.samples;
            if (block == 6) {
                a.samples[0][60] = std::numeric_limits<Sample>::quiet_NaN();
                a.samples[1][61] = -std::numeric_limits<Sample>::infinity();
                b.samples[0][60] = b.samples[1][61] = Sample{};
                key.samples[1][63] = std::numeric_limits<Sample>::quiet_NaN();
                key.samples[0].back() = std::numeric_limits<Sample>::infinity();
                cleanKey.samples[1][63] = cleanKey.samples[0].back() = Sample{};
            }
            const bool hasKey = block < 8;
            const bool accepted = process(subject, a, hasKey ? &key : nullptr, hasKey ? 2 : 0, settings) &
                                  process(zeros, b, hasKey ? &cleanKey : nullptr, hasKey ? 2 : 0, settings);
            coincides &= accepted && same(a, b) && a.finite() && subject.activity() == zeros.activity();
        }
        check(coincides, audition ?
              "Carve audition replaces a corrupt key with silence and recovers without reset" :
              "Carve replaces corrupt programme and key samples with silence and recovers without reset");
    }
}
} // namespace

int main() {
    try {
        settingsAndAdmission();
        reductionSnapshot();
        monoReductionSnapshotRelease();
        inactiveAndDisabled();
        keyLayoutsAndRouting();
        releaseFreezeAndAmount();
        auditionAndLifecycle();
        segmentationAndLiveControls();
        bufferAliasingAndRejectedCalls();
        inactiveComponentsAndWake();
        monoPanAndRelease<float>(); monoPanAndRelease<double>();
        monoAuditionFold<float>(); monoAuditionFold<double>();
        amountZeroContinuity<float>(); amountZeroContinuity<double>();
        coefficientHistoryContinuity<float>(); coefficientHistoryContinuity<double>();
        realCoefficientTails<float>(); realCoefficientTails<double>();
        nonFiniteInput<float>(); nonFiniteInput<double>();
        check(allocations == 0, "audio calls perform zero C++ allocations");
        check(deallocations == 0, "audio calls perform zero C++ deallocations");
    } catch (const std::exception &error) {
        ++failures;
        std::printf("FAIL exception: %s\n", error.what());
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
