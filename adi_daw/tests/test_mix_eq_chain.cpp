// SPDX-License-Identifier: AGPL-3.0-or-later
// Authored composition contracts. Generated audio; no host or reference files.
#include "adi/mix/eq_chain/Core.hpp"
#include "adi/mix/eq/Core.hpp"
#include "adi/mix/carve/Core.hpp"
#include "adi/mix/focus/Core.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
thread_local bool audioCall = false, ownerService = false;
std::size_t audioAllocations = 0, audioDeallocations = 0, serviceAllocations = 0;
} // namespace
void *operator new(std::size_t bytes) {
    if (audioCall)
        ++audioAllocations;
    if (ownerService)
        ++serviceAllocations;
    if (void *memory = std::malloc(bytes ? bytes : 1))
        return memory;
    throw std::bad_alloc();
}
void *operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void *memory) noexcept {
    if (audioCall && memory)
        ++audioDeallocations;
    std::free(memory);
}
void operator delete[](void *memory) noexcept { ::operator delete(memory); }
void operator delete(void *memory, std::size_t) noexcept { ::operator delete(memory); }
void operator delete[](void *memory, std::size_t) noexcept { ::operator delete(memory); }

namespace {
namespace chain = adi::mix::eq_chain;
namespace eq = adi::mix::eq;
namespace carve = adi::mix::carve;
namespace focus = adi::mix::focus;
constexpr std::int32_t blockFrames = 64;
int checks = 0, failures = 0;
std::uint64_t comparedSamples = 0;
void check(bool condition, const char *label) {
    ++checks;
    if (!condition) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}
struct AudioScope {
    bool previous = audioCall;
    AudioScope() { audioCall = true; }
    ~AudioScope() { audioCall = previous; }
};
struct ServiceScope {
    bool previous = ownerService;
    ServiceScope() { ownerService = true; }
    ~ServiceScope() { ownerService = previous; }
};
template <class Sample> struct Audio {
    std::array<std::vector<Sample>, 2> data;
    explicit Audio(std::size_t frames = static_cast<std::size_t>(blockFrames)) {
        for (auto &channel : data)
            channel.resize(frames);
    }
    std::size_t size() const { return data[0].size(); }
    void signal(std::size_t first = 0, bool key = false) {
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < size(); ++i) {
                const double t = static_cast<double>(first + i);
                const double phase = static_cast<double>(c) * .61;
                data[c][i] = static_cast<Sample>(key ? .24 + .17 * std::sin(.087 * t + phase)
                                                     : .19 * std::sin(.073 * t + phase) +
                                                           .04 * std::cos(.019 * t - phase));
            }
    }
    bool finite() const {
        for (const auto &channel : data)
            for (Sample value : channel)
                if (!std::isfinite(value))
                    return false;
        return true;
    }
};
template <class Sample> bool identical(const Audio<Sample> &a, const Audio<Sample> &b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t c = 0; c < 2; ++c)
        if (std::memcmp(a.data[c].data(), b.data[c].data(), a.size() * sizeof(Sample)) != 0)
            return false;
    return true;
}
template <class Sample> double error(const Audio<Sample> &a, const Audio<Sample> &b) {
    if (a.size() != b.size())
        return std::numeric_limits<double>::infinity();
    double peak = 0;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = 0; i < a.size(); ++i)
            peak = std::max(peak,
                            std::abs(static_cast<double>(a.data[c][i]) - static_cast<double>(b.data[c][i])));
    comparedSamples += static_cast<std::uint64_t>(a.size()) * 2;
    return peak;
}
chain::BlockContext begin(chain::Core &core, std::uint64_t physical, std::int32_t latency,
                          const chain::Settings &settings) {
    AudioScope scope;
    return core.beginBlock(physical, latency, settings);
}
bool request(chain::Core &core, const chain::Settings &settings) {
    AudioScope scope;
    return core.requestConfiguration(settings);
}
bool service(chain::Core &core) {
    ServiceScope scope;
    return core.serviceConfiguration();
}
template <class Sample>
bool segment(chain::Core &core, Audio<Sample> &main, const Audio<Sample> *key, std::int32_t keyChannels,
             std::size_t offset, std::int32_t frames, const chain::Settings &settings,
             chain::BlockContext context) {
    std::array<Sample *, 2> output{main.data[0].data() + offset, main.data[1].data() + offset};
    std::array<const Sample *, 2> input{};
    if (key)
        input = {key->data[0].data() + offset, key->data[1].data() + offset};
    AudioScope scope;
    return core.process(output.data(), key ? input.data() : nullptr, keyChannels, frames, settings, context);
}
template <class Sample>
bool render(chain::Core &core, Audio<Sample> &main, const Audio<Sample> *key, std::int32_t keyChannels,
            const chain::Settings &settings, bool split = false) {
    bool okay = true;
    std::uint64_t physical = 1;
    for (std::size_t offset = 0; offset < main.size(); offset += static_cast<std::size_t>(blockFrames)) {
        const auto count =
            static_cast<std::int32_t>(std::min(main.size() - offset, static_cast<std::size_t>(blockFrames)));
        const auto context = begin(core, physical, core.latencySamples(), settings);
        if (split && count > 17) {
            okay &= segment(core, main, key, keyChannels, offset, 17, settings, context);
            const auto again = begin(core, physical, core.latencySamples(), settings);
            okay &= again.epoch == context.epoch && again.generation == context.generation &&
                    again.block == context.block;
            okay &= segment(core, main, key, keyChannels, offset + 17, count - 17, settings, again);
        } else {
            okay &= segment(core, main, key, keyChannels, offset, count, settings, context);
        }
        ++physical;
    }
    return okay;
}
chain::Settings activeSettings() {
    chain::Settings settings;
    settings.eqEnabled = settings.carveEnabled = settings.focusEnabled = true;
    settings.eq.bands[0].status = eq::Status::On;
    settings.eq.bands[0].shape = eq::Shape::Bell;
    settings.eq.bands[0].frequencyHz = 1300;
    settings.eq.bands[0].gainDb = 6;
    settings.eq.bands[0].q = 1.2f;
    settings.carve.amount = .27f;
    settings.carve.lowHz = 150;
    settings.carve.highHz = 9000;
    settings.focus.detector = focus::Detector::Difference;
    settings.focus.nodes[0].enabled = true;
    settings.focus.nodes[0].frequencyHz = 1300;
    settings.focus.nodes[0].q = 1.4;
    settings.focus.nodes[0].differenceDb = -4;
    return settings;
}

// Independent fixed-plan oracle. The original key is shifted in the complete
// source array, rather than passed through the composition's transport helper.
template <class Sample>
bool direct(Audio<Sample> &main, const Audio<Sample> *key, std::int32_t keyChannels,
            const chain::Settings &settings, double rate, std::int32_t channels, std::int32_t &totalLatency) {
    std::unique_ptr<eq::Core> equalizer;
    std::unique_ptr<focus::Core> focuser;
    carve::Core carver;
    std::int32_t eqLatency = 0, focusLatency = 0;
    if (settings.eqEnabled) {
        equalizer = std::make_unique<eq::Core>();
        equalizer->prepare({rate, blockFrames, channels}, settings.eq);
        eqLatency = equalizer->latencySamples();
    }
    if (settings.carveEnabled)
        carver.prepare({rate, blockFrames, channels}, settings.carve);
    if (settings.focusEnabled) {
        focuser = std::make_unique<focus::Core>();
        focuser->prepare({rate, blockFrames, channels}, settings.focus);
        focusLatency = focuser->latencySamples();
    }
    totalLatency = eqLatency + focusLatency;
    Audio<Sample> aligned(main.size());
    if (key)
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = static_cast<std::size_t>(eqLatency); i < main.size(); ++i)
                aligned.data[c][i] = key->data[c][i - static_cast<std::size_t>(eqLatency)];
    bool okay = true;
    std::uint64_t physical = 1;
    for (std::size_t offset = 0; offset < main.size(); offset += static_cast<std::size_t>(blockFrames)) {
        const auto count =
            static_cast<std::int32_t>(std::min(main.size() - offset, static_cast<std::size_t>(blockFrames)));
        std::array<Sample *, 2> output{main.data[0].data() + offset, main.data[1].data() + offset};
        std::array<const Sample *, 2> original{}, delayed{};
        if (key) {
            original = {key->data[0].data() + offset, key->data[1].data() + offset};
            delayed = {aligned.data[0].data() + offset, aligned.data[1].data() + offset};
        }
        AudioScope scope;
        if (equalizer) {
            const auto block = equalizer->beginBlock(physical, eqLatency, settings.eq);
            okay &= equalizer->process(output.data(), key ? original.data() : nullptr, keyChannels, count,
                                       settings.eq, block);
        }
        if (settings.carveEnabled)
            okay &= carver.process(output.data(), key ? delayed.data() : nullptr, keyChannels, count,
                                   settings.carve);
        if (focuser) {
            const auto block = focuser->beginBlock(physical, focusLatency, settings.focus);
            okay &= focuser->process(output.data(), key ? delayed.data() : nullptr, keyChannels, count,
                                     settings.focus, block);
        }
        ++physical;
    }
    return okay;
}
template <class Sample>
void fixedComparison(chain::Settings settings, double rate, std::int32_t channels, std::int32_t keyChannels,
                     std::size_t frames, const char *label) {
    chain::Core core;
    core.prepare({rate, blockFrames, channels}, settings);
    Audio<Sample> actual(frames), key(frames);
    actual.signal();
    key.signal(0, true);
    auto expected = actual;
    const auto *source = keyChannels == 0 ? nullptr : &key;
    std::int32_t referenceLatency = 0;
    const bool referenceOkay =
        direct(expected, source, keyChannels, settings, rate, channels, referenceLatency);
    const bool compositionOkay = render(core, actual, source, keyChannels, settings);
    check(referenceOkay && compositionOkay && actual.finite() && core.latencySamples() == referenceLatency &&
              error(actual, expected) < 1.e-7,
          label);
    const auto stats = core.statistics();
    check(stats.eqFrames == (settings.eqEnabled ? frames : 0) &&
              stats.carveFrames == (settings.carveEnabled ? frames : 0) &&
              stats.focusFrames == (settings.focusEnabled ? frames : 0),
          "fixed plan advances exactly the independently enabled stages");
}

void disabledAndAdmission() {
    chain::Settings settings;
    settings.eqEnabled = settings.carveEnabled = settings.focusEnabled = false;
    check(chain::valid(settings), "complete disabled settings are valid");
    chain::Core core;
    core.prepare({48000, blockFrames, 2}, settings);
    Audio<double> audio, original;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = 0; i < audio.size(); ++i)
            audio.data[c][i] = i % 3 == 0 ? -0. : .123456789012345 + static_cast<double>(i + c) * 1.e-12;
    original = audio;
    const auto context = begin(core, 1, 0, settings);
    check(segment(core, audio, static_cast<const Audio<double> *>(nullptr), 0, 0, blockFrames, settings,
                  context) &&
              identical(audio, original),
          "all disabled preserves double bits and signed zero exactly");
    const auto stats = core.statistics();
    check(core.latencySamples() == 0 && stats.eqFrames == 0 && stats.carveFrames == 0 &&
              stats.focusFrames == 0 && stats.keyFrames == 0 && !stats.focusPrepared && !stats.keyPrepared,
          "unused stages and key transport have no processing work or lazy resources");
    auto invalid = settings;
    invalid.carve.amount = std::numeric_limits<float>::quiet_NaN();
    check(!chain::valid(invalid) && !request(core, invalid),
          "invalid settings cannot enter the candidate mailbox");
    const auto wrong = begin(core, 2, 12345, settings);
    check(wrong.epoch == 0 &&
              !segment(core, audio, static_cast<const Audio<double> *>(nullptr), 0, 0, blockFrames, settings,
                       wrong) &&
              identical(audio, original),
          "wrong total latency refuses before modifying audio");
    const auto current = begin(core, 3, 0, settings);
    check(
        !segment(core, audio, static_cast<const Audio<double> *>(nullptr), 0, 0, -1, settings, current) &&
            !segment(core, audio, static_cast<const Audio<double> *>(nullptr), 0, 0, 65, settings, current) &&
            identical(audio, original),
        "invalid segment sizes refuse before touching buffers");
    chain::Core other;
    other.prepare({48000, blockFrames, 2}, settings);
    const auto foreign = begin(other, 3, 0, settings);
    check(!segment(core, audio, static_cast<const Audio<double> *>(nullptr), 0, 0, blockFrames, settings,
                   foreign),
          "foreign composition context is rejected");
    Audio<float> narrow;
    narrow.signal();
    const auto before = narrow;
    check(!segment(core, narrow, static_cast<const Audio<float> *>(nullptr), 0, 0, blockFrames, settings,
                   current) &&
              identical(narrow, before),
          "precision cannot change inside a prepared stream");
    core.reset(settings);
    check(!segment(core, audio, static_cast<const Audio<double> *>(nullptr), 0, 0, blockFrames, settings,
                   current),
          "reset expires prior physical contexts");
    const auto fresh = begin(core, 1, 0, settings);
    check(
        segment(core, narrow, static_cast<const Audio<float> *>(nullptr), 0, 0, blockFrames, settings, fresh),
        "stopped reset permits a new sample precision");
    auto monoFocus = settings;
    monoFocus.focusEnabled = true;
    bool refused = false;
    try {
        other.prepare({48000, blockFrames, 1}, monoFocus);
    } catch (const std::invalid_argument &) {
        refused = true;
    }
    check(refused, "unsupported enabled mono Focus fails preparation explicitly");
    other.prepare({48000, blockFrames, 1}, settings);
    check(!request(other, monoFocus), "mono stream cannot request unsupported Focus activation");
}

void referenceComparisons() {
    auto settings = activeSettings();
    for (unsigned mask = 0; mask < 8; ++mask) {
        auto combination = settings;
        combination.eqEnabled = (mask & 1U) != 0;
        combination.carveEnabled = (mask & 2U) != 0;
        combination.focusEnabled = (mask & 4U) != 0;
        fixedComparison<float>(combination, 48000, 2, 2, 2048,
                               "each independent enable combination matches its direct serial cores");
    }
    fixedComparison<float>(settings, 48000, 2, 2, 8192,
                           "float EQ -> Carve -> Focus matches direct serial cores");
    fixedComparison<double>(settings, 48000, 2, 2, 8192,
                            "double EQ -> Carve -> Focus matches direct serial cores");
    fixedComparison<double>(settings, 48000, 2, 1, 8192,
                            "mono key preserves each direct core's logical channel contract");
    settings.focusEnabled = false;
    fixedComparison<float>(settings, 44100, 1, 1, 4096,
                           "mono main with EQ and Carve matches direct supported stages");
    settings.eqEnabled = false;
    fixedComparison<double>(settings, 96000, 2, 2, 4096,
                            "Carve alone is independent of disabled upstream and downstream stages");
    settings.carveEnabled = false;
    settings.focusEnabled = true;
    fixedComparison<float>(settings, 48000, 2, 2, 8192,
                           "Focus alone matches its direct core without hidden EQ or Carve work");
    settings = activeSettings();
    settings.eq.lookaheadMs = 4;
    settings.focus.engine = focus::Engine::Fir;
    fixedComparison<double>(
        settings, 48000, 2, 2, 32768,
        "EQ lookahead delays original key once before Carve and FIR Focus and sums latency");
    settings = activeSettings();
    settings.eq.lookaheadMs = 2;
    settings.focus.phaseMode = focus::PhaseMode::Rotation;
    settings.focus.rotationDegrees = 90;
    fixedComparison<double>(
        settings, 48000, 2, 2, 8192,
        "positive Focus phase latency composes with upstream EQ delay and unchanged original key");
}

// A test-side adapter for the optional stage output. Keep exercising the real
// programme path on an older core so a missing residual fails the assertions.
template <class Processor>
bool observeCarveSegment(Processor &core, Audio<double> &programme, const Audio<double> &key,
                         std::size_t offset, int frames, const chain::Settings &settings,
                         chain::BlockContext context, double *const *residual, bool &published) {
    const std::array main{programme.data[0].data() + offset, programme.data[1].data() + offset};
    const std::array side{key.data[0].data() + offset, key.data[1].data() + offset};
    AudioScope scope;
    if constexpr (requires {
                      core.processWithCarveResidual(main.data(), side.data(), 2, frames, settings, context,
                                                    residual, published);
                  }) {
        return core.processWithCarveResidual(main.data(), side.data(), 2, frames, settings, context,
                                             residual, published);
    }
    published = false;
    return core.process(main.data(), side.data(), 2, frames, settings, context);
}

void carveStageResidual() {
    constexpr std::size_t size = 4096, captureAt = size / 2, step = static_cast<std::size_t>(blockFrames);
    constexpr int firstCount = 17;
    constexpr double sentinel = 42.;
    auto settings = activeSettings();
    settings.eq.lookaheadMs = 2.;
    settings.carve.amount = .55f;
    settings.focus = {};
    settings.focus.outputGainDb = -4.;
    auto beforeCarve = settings;
    beforeCarve.carveEnabled = beforeCarve.focusEnabled = false;
    auto afterCarve = settings;
    afterCarve.focusEnabled = false;
    auto disabledCarve = settings;
    disabledCarve.carveEnabled = false;

    Audio<double> input(size), key(size);
    input.signal();
    key.signal(31, true);
    auto dry = input, wet = input, final = input, tapped = input;
    chain::Core dryChain, wetChain, finalChain, tappedChain;
    dryChain.prepare({48000., blockFrames, 2}, beforeCarve);
    wetChain.prepare({48000., blockFrames, 2}, afterCarve);
    finalChain.prepare({48000., blockFrames, 2}, settings);
    tappedChain.prepare({48000., blockFrames, 2}, settings);
    const bool referenceReady = render(dryChain, dry, &key, 2, beforeCarve, true) &&
                                render(wetChain, wet, &key, 2, afterCarve, true) &&
                                render(finalChain, final, &key, 2, settings, true);
    check(referenceReady && dryChain.latencySamples() > 0 && dryChain.latencySamples() == wetChain.latencySamples() &&
              wetChain.latencySamples() == finalChain.latencySamples() && error(input, dry) > .02 &&
              error(dry, wet) > .02 && error(wet, final) > .02,
          "the residual oracle exercises delayed EQ, real Carve reduction and a separate downstream Focus change");

    Audio<double> removed(step + 2);
    for (auto &lane : removed.data)
        std::ranges::fill(lane, sentinel);
    std::array destinations{removed.data[0].data() + 1, removed.data[1].data() + 1};
    std::array second{destinations[0] + firstCount, destinations[1] + firstCount};
    bool rendered = true, firstPublished = false, secondPublished = false, undemanded = true, firstWithin = true;
    for (std::size_t offset = 0; offset < size; offset += step) {
        const auto physical = static_cast<std::uint64_t>(offset / step + 1);
        const auto block = begin(tappedChain, physical, tappedChain.latencySamples(), settings);
        const bool hear = offset == captureAt;
        bool reported = true;
        rendered &= observeCarveSegment(tappedChain, tapped, key, offset, firstCount, settings, block,
                                         hear ? destinations.data() : nullptr, reported);
        if (hear) {
            firstPublished = reported;
            for (const auto &lane : removed.data)
                firstWithin &= std::ranges::all_of(lane.begin() + firstCount + 1, lane.end(),
                                                   [=](double sample) { return sample == sentinel; });
        } else {
            undemanded &= !reported;
        }
        reported = true;
        const auto continued = begin(tappedChain, physical, tappedChain.latencySamples(), settings);
        rendered &= observeCarveSegment(tappedChain, tapped, key,
                                         offset + static_cast<std::size_t>(firstCount), blockFrames - firstCount,
                                         settings, continued, hear ? second.data() : nullptr, reported);
        if (hear) secondPublished = reported;
        else undemanded &= !reported;
    }
    check(rendered && identical(tapped, final), "observing Carve leaves the full serial programme bit-identical");
    check(undemanded, "without a request, no residual is published before or after the selected block");
    check(firstPublished && secondPublished, "the active Carve residual is published for both physical-block segments");
    bool exact = true;
    double peak = 0.;
    for (std::size_t channel = 0; channel < 2; ++channel)
        for (int i = 0; i < blockFrames; ++i) {
            const auto index = static_cast<std::size_t>(i);
            const auto frame = captureAt + index;
            const auto expected = dry.data[channel][frame] - wet.data[channel][frame];
            peak = std::max(peak, std::abs(expected));
            exact &= destinations[channel][index] == expected;
        }
    check(exact && peak > .02, "the Carve residual is exact stage input minus stage output, separate from key and Focus");
    check(firstWithin && std::ranges::all_of(removed.data, [=](const auto &lane) {
              return lane.front() == sentinel && lane.back() == sentinel;
          }), "split Carve observation writes only the requested frames");

    const auto previous = removed;
    chain::Core disabledChain;
    disabledChain.prepare({48000., blockFrames, 2}, disabledCarve);
    const auto disabled = begin(disabledChain, 1, disabledChain.latencySamples(), disabledCarve);
    bool stale = true;
    check(observeCarveSegment(disabledChain, tapped, key, 0, blockFrames, disabledCarve, disabled,
                              destinations.data(), stale) && !stale && identical(removed, previous),
          "a disabled Carve stage leaves the previous residual buffer unavailable and untouched");
}

void splitAndAliasedKeys() {
    auto settings = activeSettings();
    settings.eq.lookaheadMs = 2;
    chain::Core whole, split;
    whole.prepare({48000, blockFrames, 2}, settings);
    split.prepare({48000, blockFrames, 2}, settings);
    Audio<double> a(8192), key(8192);
    a.signal();
    key.signal(0, true);
    auto b = a;
    check(render(whole, a, &key, 2, settings) && render(split, b, &key, 2, settings, true) &&
              error(a, b) < 1.e-6,
          "physical 17/47 segmentation preserves stage plans and aligned key history");

    chain::Core aliased;
    aliased.prepare({48000, blockFrames, 2}, settings);
    Audio<double> actual(8192);
    actual.signal(0, true);
    auto expected = actual;
    const auto untouchedKey = actual;
    std::int32_t latency = 0;
    const bool directOkay = direct(expected, &untouchedKey, 2, settings, 48000, 2, latency);
    bool accepted = true;
    for (std::size_t offset = 0; offset < actual.size(); offset += static_cast<std::size_t>(blockFrames)) {
        const auto physical = static_cast<std::uint64_t>(offset / static_cast<std::size_t>(blockFrames)) + 1;
        const auto context = begin(aliased, physical, latency, settings);
        accepted &= segment(aliased, actual, &actual, 2, offset, blockFrames, settings, context);
    }
    check(directOkay && accepted && error(actual, expected) < 1.e-7,
          "main/key alias captures the original key before any in-place EQ mutation");

    settings = activeSettings();
    settings.eqEnabled = settings.focusEnabled = false;
    chain::Core mono, duplicate;
    mono.prepare({48000, blockFrames, 2}, settings);
    duplicate.prepare({48000, blockFrames, 2}, settings);
    Audio<float> monoMain(4096), monoKey(4096);
    monoMain.signal();
    monoKey.signal(0, true);
    monoKey.data[1] = monoKey.data[0];
    auto stereoMain = monoMain;
    check(render(mono, monoMain, &monoKey, 1, settings) &&
              render(duplicate, stereoMain, &monoKey, 2, settings) && identical(monoMain, stereoMain),
          "Carve-only mono key equals duplicated stereo without imposing that mapping on Focus");
    auto next = begin(mono, 100, mono.latencySamples(), settings);
    Audio<float> small, smallKey;
    small.signal();
    smallKey.signal(0, true);
    const auto saved = small;
    const auto before = mono.statistics();
    check(!segment(mono, small, &smallKey, 2, 0, blockFrames, settings, next) && identical(small, saved) &&
              mono.statistics().carveFrames == before.carveFrames,
          "logical key layout change refuses without audio or stage advancement");
    check(segment(mono, small, static_cast<const Audio<float> *>(nullptr), 0, 0, blockFrames, settings, next),
          "key disconnection is allowed without changing logical layout");
    mono.reset(settings);
    next = begin(mono, 1, mono.latencySamples(), settings);
    check(segment(mono, small, &smallKey, 2, 0, blockFrames, settings, next),
          "stopped reset permits a new connected key layout");
}

void lazyOwnerAndPhysicalPlan() {
    chain::Settings off;
    off.eqEnabled = false;
    chain::Core core;
    core.prepare({48000, blockFrames, 2}, off);
    check(!core.statistics().focusPrepared && core.statistics().focusPreparations == 0,
          "Focus preparation is absent when never requested");
    auto desired = off;
    desired.focusEnabled = true;
    desired.focus.engine = focus::Engine::Fir;
    const auto beforeOwner = serviceAllocations;
    check(request(core, desired) && !core.statistics().focusPrepared && core.pendingPlan().token == 0,
          "audio request queues Focus without allocating or advertising unprepared latency");
    Audio<double> first, key;
    first.signal();
    key.signal(0, true);
    const auto dry = first;
    const auto old = begin(core, 100, 0, desired);
    check(segment(core, first, &key, 2, 0, 17, desired, old) && core.statistics().focusFrames == 0 &&
              core.latencySamples() == 0,
          "waiting for owner preparation keeps the currently disabled Focus plan");
    check(service(core), "owner services the first lazy Focus generation");
    check(serviceAllocations > beforeOwner && core.statistics().focusPrepared &&
              core.statistics().focusPreparations == 1,
          "first Focus resources are prepared by owner service exactly once");
    const auto split = begin(core, 100, 0, desired);
    check(split.epoch == old.epoch && split.generation == old.generation && split.block == old.block &&
              segment(core, first, &key, 2, 17, 47, desired, split) && identical(first, dry) &&
              core.latencySamples() == 0 && core.statistics().focusFrames == 0,
          "owner readiness cannot switch stages inside the current physical callback");
    const auto primed = begin(core, 101, 0, desired);
    const auto offer = core.pendingPlan();
    check(primed.epoch != 0 && offer.token != 0 && offer.focusEnabled && !offer.eqEnabled &&
              !offer.carveEnabled && offer.eqLatency == 0 && offer.focusLatency == 12288 &&
              offer.totalLatency == 12288 && core.latencySamples() == 0,
          "audio observes owner-ready transport before advertising a complete summed-latency offer");
    auto latest = desired;
    latest.focusEnabled = false;
    check(request(core, latest), "latest intent queues behind an immutable ready offer");
    const auto unchanged = core.pendingPlan();
    check(unchanged.token == offer.token && unchanged.totalLatency == offer.totalLatency &&
              unchanged.focusEnabled,
          "queued disable cannot rewrite an already advertised Focus offer");
    const auto active = begin(core, 102, offer.totalLatency, latest);
    check(active.epoch != 0 && core.latencySamples() == offer.totalLatency,
          "new physical callback admits the advertised generation even with later queued intent");
    first.signal();
    check(segment(core, first, &key, 2, 0, blockFrames, latest, active) &&
              core.statistics().focusFrames == static_cast<std::uint64_t>(blockFrames),
          "admitted stage-enable snapshot controls the complete callback");
    const auto preparations = core.statistics().focusPreparations;
    for (int attempt = 0; attempt < 4 && core.pendingPlan().token == 0; ++attempt)
        service(core);
    const auto disabled = core.pendingPlan();
    check(disabled.token != 0 && !disabled.focusEnabled && disabled.totalLatency == 0,
          "queued disable becomes a separate complete zero-latency offer");
    const auto stop = begin(core, 103, disabled.totalLatency, latest);
    first.signal();
    const auto unchangedInput = first;
    const auto stats = core.statistics();
    check(segment(core, first, &key, 2, 0, blockFrames, latest, stop) && identical(first, unchangedInput) &&
              core.statistics().focusFrames == stats.focusFrames &&
              core.statistics().focusPreparations == preparations,
          "disabled Focus advances no DSP and audio calls never reprepare it");
}

void delayedEnableAndMonoDisconnect() {
    chain::Settings initial;
    initial.eq.lookaheadMs = 4;
    auto desired = initial;
    desired.focusEnabled = true;
    desired.focus.nodes[0].enabled = true;
    desired.focus.nodes[0].frequencyHz = 1000;
    desired.focus.nodes[0].q = 1;
    desired.focus.nodes[0].thresholdDb = -60;
    desired.focus.nodes[0].attackMs = 1;
    desired.focus.nodes[0].releaseMs = 25;
    chain::Core combined;
    combined.prepare({48000, blockFrames, 2}, initial);
    eq::Core equalizer;
    equalizer.prepare({48000, blockFrames, 2}, initial.eq);
    focus::Core focuser;
    focuser.prepare({48000, blockFrames, 2}, desired.focus);
    const auto eqLatency = equalizer.latencySamples();
    check(eqLatency > blockFrames && combined.latencySamples() == eqLatency,
          "late enable fixture has a positive upstream delay larger than one callback");
    check(request(combined, desired) && service(combined) && combined.pendingPlan().token == 0,
          "late downstream request waits for original-key history despite owner readiness");
    constexpr std::size_t count = 1024;
    Audio<double> actual(count), key(count), aligned(count);
    actual.signal();
    key.signal(0, true);
    auto expected = actual;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = static_cast<std::size_t>(eqLatency);
             i < std::min(count, static_cast<std::size_t>(eqLatency + blockFrames)); ++i)
            aligned.data[c][i] = key.data[c][i - static_cast<std::size_t>(eqLatency)];
    bool okay = true, heldWhileWarming = true, active = false;
    double audibleDifference = 0;
    std::uint64_t physical = 1;
    for (std::size_t offset = 0; offset < count; offset += static_cast<std::size_t>(blockFrames)) {
        const auto offer = combined.pendingPlan();
        if (offer.token)
            active = true;
        const auto context = begin(combined, physical, offer.token ? offer.totalLatency : eqLatency, desired);
        const int connected = offset == 0 ? 1 : 0;
        okay &= segment(combined, actual, connected ? &key : nullptr, connected, offset, blockFrames, desired,
                        context);
        if (offset < static_cast<std::size_t>(eqLatency))
            heldWhileWarming &= !active && combined.statistics().focusFrames == 0;
        std::array<double *, 2> output{expected.data[0].data() + offset, expected.data[1].data() + offset};
        std::array<const double *, 2> raw{key.data[0].data() + offset, key.data[1].data() + offset};
        std::array<const double *, 2> delayed{aligned.data[0].data() + offset,
                                              aligned.data[1].data() + offset};
        {
            AudioScope scope;
            const auto eqBlock = equalizer.beginBlock(physical, eqLatency, initial.eq);
            okay &= equalizer.process(output.data(), connected ? raw.data() : nullptr, connected, blockFrames,
                                      initial.eq, eqBlock);
        }
        std::array<std::array<double, blockFrames>, 2> beforeFocus{};
        for (std::size_t c = 0; c < 2; ++c)
            std::copy_n(output[c], blockFrames, beforeFocus[c].data());
        if (active) {
            AudioScope scope;
            const auto focusBlock = focuser.beginBlock(physical, 0, desired.focus);
            // The first key block is still travelling through upstream delay.
            // Its original mono layout remains mono throughout the queued tail.
            okay &= focuser.process(output.data(), delayed.data(), 1, blockFrames, desired.focus, focusBlock);
        }
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < static_cast<std::size_t>(blockFrames); ++i)
                audibleDifference = std::max(audibleDifference, std::abs(output[c][i] - beforeFocus[c][i]));
        ++physical;
    }
    check(
        okay && heldWhileWarming && active && error(actual, expected) < 1.e-7 && audibleDifference > 1.e-8,
        "late Focus enable waits for EQ delay and hears a disconnected mono key tail with its original layout");
}

void partialAndMissingExternalKeys() {
    auto settings = activeSettings();
    settings.eq.externalSidechain = true;
    chain::Core partial, explicitZero;
    partial.prepare({48000, blockFrames, 2}, settings);
    explicitZero.prepare({48000, blockFrames, 2}, settings);
    Audio<double> a(2048), key(2048);
    a.signal();
    key.signal(0, true);
    std::fill(key.data[1].begin(), key.data[1].end(), 0.);
    auto b = a;
    bool okay = render(explicitZero, b, &key, 2, settings);
    for (std::size_t offset = 0; offset < a.size(); offset += static_cast<std::size_t>(blockFrames)) {
        const auto physical = static_cast<std::uint64_t>(offset / static_cast<std::size_t>(blockFrames)) + 1;
        const auto context = begin(partial, physical, partial.latencySamples(), settings);
        std::array<double *, 2> main{a.data[0].data() + offset, a.data[1].data() + offset};
        std::array<const double *, 2> side{key.data[0].data() + offset, nullptr};
        AudioScope scope;
        okay &= partial.process(main.data(), side.data(), 2, blockFrames, settings, context);
    }
    check(okay && error(a, b) < 1.e-7, "null stereo key plane is explicit silence through all three stages");

    settings = {};
    settings.eq.externalSidechain = true;
    settings.eq.bands[0].status = eq::Status::On;
    settings.eq.bands[0].frequencyHz = 1000;
    settings.eq.bands[0].dynamicOn = true;
    settings.eq.bands[0].thresholdDb = -45;
    settings.eq.bands[0].targetGainDb = -12;
    settings.eq.bands[0].attackMs = 2;
    settings.eq.bands[0].releaseMs = 50;
    chain::Core missing, silent;
    missing.prepare({48000, blockFrames, 2}, settings);
    silent.prepare({48000, blockFrames, 2}, settings);
    Audio<float> absent(8192), zeros(8192);
    absent.signal();
    auto connected = absent;
    check(
        render(missing, absent, static_cast<const Audio<float> *>(nullptr), 0, settings) &&
            render(silent, connected, &zeros, 2, settings) && identical(absent, connected),
        "explicit external EQ without a route equals a connected zero key and never falls back to programme");
}

void freshEqAndKeyPriming() {
    chain::Settings off;
    off.eqEnabled = false;
    auto desired = off;
    desired.eqEnabled = desired.carveEnabled = true;
    desired.eq.lookaheadMs = 2;
    desired.eq.bands[0].status = eq::Status::On;
    desired.eq.bands[0].shape = eq::Shape::FlatGain;
    desired.eq.bands[0].gainDb = 6;
    desired.carve.amount = .3f;
    chain::Core combined;
    combined.prepare({48000, blockFrames, 2}, off);
    Audio<double> warm;
    warm.signal();
    auto unchanged = warm;
    const auto idle = begin(combined, 1, 0, off);
    check(
        segment(combined, warm, static_cast<const Audio<double> *>(nullptr), 0, 0, blockFrames, off, idle) &&
            identical(warm, unchanged) && combined.statistics().eqPrimingFrames == 0,
        "no requested activation performs no hidden EQ priming");
    check(request(combined, desired) && service(combined) && combined.pendingPlan().token == 0,
          "fresh delayed EQ plus downstream activation waits for audio and key prehistory");
    eq::Core equalizer;
    equalizer.prepare({48000, blockFrames, 2}, desired.eq);
    carve::Core carver;
    carver.prepare({48000, blockFrames, 2}, desired.carve);
    const auto delay = equalizer.latencySamples();
    check(delay == 96, "two millisecond lookahead requires exactly 96 upstream frames at 48 kHz");
    constexpr std::size_t count = 512;
    Audio<double> source(count), key(count), aligned(count);
    source.signal(64);
    key.signal(64, true);
    auto actual = source, expected = source, reference = source;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = static_cast<std::size_t>(delay); i < count; ++i)
            aligned.data[c][i] = key.data[c][i - static_cast<std::size_t>(delay)];
    bool okay = true, dryWhilePriming = true, active = false;
    std::uint64_t primed = 0;
    for (std::size_t offset = 0; offset < count; offset += static_cast<std::size_t>(blockFrames)) {
        const auto physical = static_cast<std::uint64_t>(offset / static_cast<std::size_t>(blockFrames)) + 2;
        const auto offer = combined.pendingPlan();
        if (offer.token) {
            active = true;
            okay &= offer.eqEnabled && offer.carveEnabled && !offer.focusEnabled &&
                    offer.eqLatency == delay && offer.totalLatency == delay &&
                    primed >= static_cast<std::uint64_t>(delay);
        }
        const auto context = begin(combined, physical, active ? delay : 0, desired);
        okay &= segment(combined, actual, &key, 2, offset, blockFrames, desired, context);
        if (!active) {
            primed += static_cast<std::uint64_t>(blockFrames);
            for (std::size_t c = 0; c < 2; ++c)
                for (std::size_t i = 0; i < static_cast<std::size_t>(blockFrames); ++i)
                    dryWhilePriming &= actual.data[c][offset + i] == source.data[c][offset + i];
            dryWhilePriming &= combined.statistics().eqFrames == 0 &&
                               combined.statistics().carveFrames == 0 &&
                               combined.statistics().eqPrimingFrames == primed;
        }
        std::array<double *, 2> output{reference.data[0].data() + offset, reference.data[1].data() + offset};
        std::array<const double *, 2> raw{key.data[0].data() + offset, key.data[1].data() + offset};
        std::array<const double *, 2> delayed{aligned.data[0].data() + offset,
                                              aligned.data[1].data() + offset};
        {
            AudioScope scope;
            const auto block = equalizer.beginBlock(physical, delay, desired.eq);
            okay &= equalizer.process(output.data(), raw.data(), 2, blockFrames, desired.eq, block);
            if (active)
                okay &= carver.process(output.data(), delayed.data(), 2, blockFrames, desired.carve);
        }
        if (active)
            for (std::size_t c = 0; c < 2; ++c)
                std::copy_n(output[c], blockFrames, expected.data[c].data() + offset);
    }
    check(okay && dryWhilePriming && active && primed >= static_cast<std::uint64_t>(delay) &&
              combined.statistics().eqPrimingFrames == primed && error(actual, expected) < 1.e-7,
          "fresh EQ primes silently once, then audible EQ and Carve join the matching original-key timeline");
}

void wholeFocusReactivation() {
    for (const bool phase : {false, true}) {
        chain::Settings enabled;
        enabled.eqEnabled = false;
        enabled.focusEnabled = true;
        enabled.focus.engine = phase ? focus::Engine::Iir : focus::Engine::Fir;
        if (phase) {
            enabled.focus.phaseMode = focus::PhaseMode::Rotation;
            enabled.focus.rotationDegrees = 90;
        }
        auto disabled = enabled;
        disabled.focusEnabled = false;
        chain::Core core;
        core.prepare({48000, blockFrames, 2}, enabled);
        const auto latency = core.latencySamples();
        Audio<double> impulse;
        impulse.data[0].back() = .5;
        impulse.data[1].back() = -.2;
        std::uint64_t physical = 1;
        auto context = begin(core, physical, latency, enabled);
        bool okay = segment(core, impulse, static_cast<const Audio<double> *>(nullptr), 0, 0, blockFrames,
                            enabled, context);
        okay &= request(core, disabled) && service(core);
        const auto off = core.pendingPlan();
        okay &= off.token != 0 && !off.focusEnabled && off.totalLatency == 0;
        context = begin(core, ++physical, 0, disabled);
        const auto pausedFrames = core.statistics().focusFrames;
        Audio<double> gap(32768);
        for (std::size_t offset = 0; offset < gap.size(); offset += static_cast<std::size_t>(blockFrames)) {
            context = begin(core, ++physical, 0, disabled);
            okay &= segment(core, gap, static_cast<const Audio<double> *>(nullptr), 0, offset, blockFrames,
                            disabled, context);
        }
        check(okay && core.statistics().focusFrames == pausedFrames,
              "whole Focus disable performs zero hidden FIR or phase processing during the gap");
        const auto oldPreparations = core.statistics().focusPreparations;
        okay &= request(core, enabled) && service(core);
        const auto on = core.pendingPlan();
        okay &= on.token != 0 && on.focusEnabled && on.totalLatency == latency;
        context = begin(core, ++physical, latency, enabled);
        Audio<double> resumed(32768), silence(32768);
        for (std::size_t offset = 0; offset < resumed.size();
             offset += static_cast<std::size_t>(blockFrames)) {
            context = begin(core, ++physical, latency, enabled);
            okay &= segment(core, resumed, static_cast<const Audio<double> *>(nullptr), 0, offset,
                            blockFrames, enabled, context);
        }
        check(okay && core.statistics().focusPreparations == oldPreparations + 1 &&
                  identical(resumed, silence),
              "owner reactivation clears whole-Focus dormant audio before a new FIR or phase plan is heard");
    }
}

void stoppedPrepareAndResetReuse() {
    auto highLatency = activeSettings();
    highLatency.eq.lookaheadMs = 2.f;
    highLatency.focus.engine = focus::Engine::Fir;
    highLatency.focus.phaseMode = focus::PhaseMode::Rotation;
    highLatency.focus.rotationDegrees = 90.;
    chain::Core core;
    core.prepare({48000, blockFrames, 2}, highLatency);
    Audio<double> oldMain, oldKey;
    oldMain.signal();
    oldKey.signal(0, true);
    const auto oldContext = begin(core, 1, core.latencySamples(), highLatency);
    bool okay = core.latencySamples() > 12000 &&
                segment(core, oldMain, &oldKey, 1, 0, blockFrames, highLatency, oldContext);
    auto off = highLatency;
    off.eqEnabled = off.carveEnabled = off.focusEnabled = false;
    okay &= request(core, off) && service(core) && core.pendingPlan().token != 0;

    chain::Settings eqOnly;
    eqOnly.eq.lookaheadMs = 3.f;
    core.prepare({44100, blockFrames, 1}, eqOnly);
    auto stats = core.statistics();
    check(okay && core.latencySamples() > 0 && core.latencySamples() < 256 && core.pendingPlan().token == 0 &&
              !service(core) && stats.eqFrames == 0 && stats.carveFrames == 0 && stats.focusFrames == 0 &&
              stats.keyFrames == 0 && stats.eqPrimingFrames == 0 && stats.eqResets == 0 &&
              stats.focusPreparations == 0 && !stats.focusPrepared && !stats.keyPrepared,
          "stopped reprepare replaces prior FIR, phase, key resources and unadmitted mailbox state");
    Audio<float> monoMain, stereoKey;
    monoMain.signal();
    stereoKey.signal(0, true);
    const auto untouched = monoMain;
    check(!segment(core, monoMain, &stereoKey, 2, 0, blockFrames, eqOnly, oldContext) &&
              identical(monoMain, untouched),
          "reprepare rejects the previous stream context before modifying samples");
    auto context = begin(core, 1, core.latencySamples(), eqOnly);
    okay = segment(core, monoMain, &stereoKey, 2, 0, blockFrames, eqOnly, context);
    auto next = eqOnly;
    next.eq.lookaheadMs = 5.f;
    okay &= request(core, next) && service(core) && core.pendingPlan().token != 0;
    chain::Settings allOff;
    allOff.eqEnabled = false;
    core.reset(allOff);
    stats = core.statistics();
    check(okay && core.latencySamples() == 0 && core.pendingPlan().token == 0 && !service(core) &&
              stats.eqFrames == 0 && stats.carveFrames == 0 && stats.focusFrames == 0 &&
              stats.keyFrames == 0 && stats.eqPrimingFrames == 0 && stats.focusPreparations == 0 &&
              stats.eqResets == 0 && !stats.focusPrepared && !stats.keyPrepared,
          "stopped reset clears a second pending plan, latency, stage work and lazy resources");
    Audio<double> freshMain, monoKey;
    freshMain.signal();
    monoKey.signal(0, true);
    const auto dry = freshMain;
    okay = !segment(core, freshMain, &monoKey, 1, 0, blockFrames, allOff, context);
    context = begin(core, 1, 0, allOff);
    okay &= segment(core, freshMain, &monoKey, 1, 0, blockFrames, allOff, context);
    check(okay && identical(freshMain, dry),
          "new stopped stream accepts a changed precision and logical key width with exact all-off audio");
    bool rejected = false;
    try {
        core.prepare({std::numeric_limits<double>::quiet_NaN(), blockFrames, 2}, allOff);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    check(rejected && core.latencySamples() == 0 && core.pendingPlan().token == 0 &&
              segment(core, freshMain, &monoKey, 1, 0, blockFrames, allOff, context) &&
              identical(freshMain, dry),
          "invalid stopped prepare leaves the valid previous object and its context usable");
}

void coherentOppositeLatencyRequests() {
    auto initial = activeSettings();
    initial.carveEnabled = false;
    auto first = initial;
    first.eq.lookaheadMs = 2.f;
    auto latest = first;
    latest.eq.lookaheadMs = 0.f;
    latest.eq.outputGainDb = -4.f;
    latest.focus.phaseMode = focus::PhaseMode::Rotation;
    latest.focus.rotationDegrees = 90.;
    latest.focus.nodes[0].differenceDb = -6.;
    chain::Core core;
    core.prepare({48000, blockFrames, 2}, initial);
    eq::Core equalizer;
    focus::Core focuser;
    equalizer.prepare({48000, blockFrames, 2}, initial.eq);
    focuser.prepare({48000, blockFrames, 2}, initial.focus);
    bool okay = request(core, first) && request(core, latest);
    {
        AudioScope scope;
        okay &= equalizer.requestConfiguration(first.eq);
        okay &= focuser.requestConfiguration(first.focus);
    }
    const auto firstEqDelay = equalizer.pendingLatencyChange().samples;
    check(firstEqDelay == 96, "opposite-latency fixture requests a 96-sample EQ plan first");
    Audio<double> actual(4096), key(4096), aligned;
    actual.signal();
    key.signal(0, true);
    auto expected = actual;
    std::uint64_t firstToken = 0, secondToken = 0;
    bool firstStayedWhole = true, secondStayedWhole = true;
    for (std::size_t offset = 0; offset < actual.size(); offset += static_cast<std::size_t>(blockFrames)) {
        const std::uint64_t physical = offset / static_cast<std::size_t>(blockFrames) + 1;
        const bool held = physical <= 3;
        const bool firstAdmission = physical == 4;
        const std::int32_t eqDelay = firstAdmission ? firstEqDelay : 0;
        const std::int32_t focusDelay = physical >= 5 ? 1024 : 0;
        const auto context = begin(core, physical, eqDelay + focusDelay, latest);
        // The oracle explicitly keeps A's two structural choices until A is
        // admitted. It passes the newest gain and detector controls throughout.
        // No composition pinning helper is used to construct this expectation.
        auto eqControls = latest.eq;
        auto focusControls = latest.focus;
        if (physical <= 4) {
            eqControls.lookaheadMs = first.eq.lookaheadMs;
            focusControls.phaseMode = first.focus.phaseMode;
            focusControls.rotationDegrees = first.focus.rotationDegrees;
        }
        eq::BlockContext eqContext;
        focus::BlockContext focusContext;
        {
            AudioScope scope;
            eqContext = equalizer.beginBlock(physical, eqDelay, eqControls, !held);
            focusContext = focuser.beginBlock(physical, focusDelay, focusControls, !held);
        }
        for (const auto &part : {std::pair<std::int32_t, std::int32_t>{0, 17}, {17, 47}}) {
            if (physical == 1 && part.first == 17) {
                latest.eq.outputGainDb = -8.f;
                latest.focus.nodes[0].differenceDb = -9.;
            }
            eqControls.outputGainDb = latest.eq.outputGainDb;
            focusControls.nodes[0].differenceDb = latest.focus.nodes[0].differenceDb;
            // After admitting A, publish B to the independent children too.
            // Their admitted plans still govern this callback's signal path.
            if (firstAdmission) {
                eqControls.lookaheadMs = latest.eq.lookaheadMs;
                focusControls.phaseMode = latest.focus.phaseMode;
                focusControls.rotationDegrees = latest.focus.rotationDegrees;
            }
            const auto start = offset + static_cast<std::size_t>(part.first);
            okay &= segment(core, actual, &key, 2, start, part.second, latest, context);
            std::array<double *, 2> output{expected.data[0].data() + start, expected.data[1].data() + start};
            std::array<const double *, 2> original{key.data[0].data() + start, key.data[1].data() + start};
            std::array<const double *, 2> delayed{aligned.data[0].data(), aligned.data[1].data()};
            for (std::size_t c = 0; c < 2; ++c)
                for (std::int32_t frame = 0; frame < part.second; ++frame) {
                    const auto source = start + static_cast<std::size_t>(frame);
                    aligned.data[c][static_cast<std::size_t>(frame)] =
                        source >= static_cast<std::size_t>(eqDelay)
                            ? key.data[c][source - static_cast<std::size_t>(eqDelay)]
                            : 0.;
                }
            {
                AudioScope scope;
                okay &=
                    equalizer.process(output.data(), original.data(), 2, part.second, eqControls, eqContext);
                okay &= focuser.process(output.data(), delayed.data(), 2, part.second, focusControls,
                                        focusContext);
            }
        }
        if (physical == 1 || firstAdmission) {
            okay &= service(core);
            ServiceScope scope;
            const bool focusBuilt = focuser.serviceConfiguration();
            if (firstAdmission)
                okay &= focusBuilt;
        }
        const auto offer = core.pendingPlan();
        if (held) {
            if (physical == 1)
                firstToken = offer.token;
            firstStayedWhole &= firstToken != 0 && offer.token == firstToken &&
                                offer.eqLatency == firstEqDelay && offer.focusLatency == 0 &&
                                offer.totalLatency == firstEqDelay && core.latencySamples() == 0;
        } else if (firstAdmission) {
            secondToken = offer.token;
            secondStayedWhole &= secondToken != 0 && secondToken != firstToken && offer.eqLatency == 0 &&
                                 offer.focusLatency == 1024 && offer.totalLatency == 1024 &&
                                 core.latencySamples() == firstEqDelay;
        }
    }
    check(firstStayedWhole && secondStayedWhole && core.latencySamples() == 1024,
          "opposite EQ and Focus latency requests produce whole A then whole B parent offers");
    check(
        okay && actual.finite() && error(actual, expected) < 1.e-7,
        "pending parent plans preserve latest segment gain and threshold controls against independent children");
}

void sameTotalLatencyRepartition() {
    auto initial = activeSettings();
    initial.carveEnabled = false;
    initial.eq.spectralResolution = eq::Resolution::Low;
    initial.eq.bands[0].spectralOn = true;
    auto desired = initial;
    desired.eq.bands[0].spectralOn = false;
    desired.focus.phaseMode = focus::PhaseMode::Rotation;
    desired.focus.rotationDegrees = 90.;
    chain::Core core;
    eq::Core equalizer;
    focus::Core focuser;
    core.prepare({48000, blockFrames, 2}, initial);
    equalizer.prepare({48000, blockFrames, 2}, initial.eq);
    focuser.prepare({48000, blockFrames, 2}, initial.focus);
    check(core.latencySamples() == 1024 && equalizer.latencySamples() == 1024 &&
              focuser.latencySamples() == 0,
          "same-total fixture starts with 1024 samples in EQ and zero in Focus");
    Audio<double> actual(4096), key(4096), aligned;
    actual.signal();
    key.signal(0, true);
    auto expected = actual;
    auto context = begin(core, 1, 1024, initial);
    const auto originalContext = context;
    eq::BlockContext eqContext;
    focus::BlockContext focusContext;
    {
        AudioScope scope;
        eqContext = equalizer.beginBlock(1, 1024, initial.eq);
        focusContext = focuser.beginBlock(1, 0, initial.focus);
    }
    bool okay = true;
    const auto processPart = [&](std::size_t start, std::int32_t count, std::int32_t eqDelay,
                                 const chain::Settings &settings) {
        bool result = segment(core, actual, &key, 2, start, count, settings, context);
        std::array<double *, 2> output{expected.data[0].data() + start, expected.data[1].data() + start};
        std::array<const double *, 2> original{key.data[0].data() + start, key.data[1].data() + start};
        std::array<const double *, 2> delayed{aligned.data[0].data(), aligned.data[1].data()};
        for (std::size_t c = 0; c < 2; ++c)
            for (std::int32_t frame = 0; frame < count; ++frame) {
                const auto source = start + static_cast<std::size_t>(frame);
                aligned.data[c][static_cast<std::size_t>(frame)] =
                    source >= static_cast<std::size_t>(eqDelay)
                        ? key.data[c][source - static_cast<std::size_t>(eqDelay)]
                        : 0.;
            }
        AudioScope scope;
        result &= equalizer.process(output.data(), original.data(), 2, count, settings.eq, eqContext);
        result &= focuser.process(output.data(), delayed.data(), 2, count, settings.focus, focusContext);
        return result;
    };
    okay &= processPart(0, 17, 1024, initial);
    okay &= request(core, desired);
    {
        AudioScope scope;
        okay &= equalizer.requestConfiguration(desired.eq);
        okay &= focuser.requestConfiguration(desired.focus);
    }
    okay &= service(core);
    {
        ServiceScope scope;
        okay &= focuser.serviceConfiguration();
    }
    const auto offer = core.pendingPlan();
    check(okay && offer.token != 0 && offer.eqToken != 0 && offer.focusReadyToken != 0 &&
              offer.eqLatency == 0 && offer.focusLatency == 1024 && offer.totalLatency == 1024,
          "owner offers a complete equal-total repartition from EQ delay to Focus phase delay");
    context = begin(core, 1, 1024, desired);
    {
        AudioScope scope;
        eqContext = equalizer.beginBlock(1, 1024, desired.eq, false);
        focusContext = focuser.beginBlock(1, 0, desired.focus, false);
    }
    okay &= processPart(17, 47, 1024, desired);
    const bool ownerHeld = !service(core);
    const auto held = core.pendingPlan();
    check(ownerHeld && context.epoch == originalContext.epoch &&
              context.generation == originalContext.generation && context.block == originalContext.block &&
              held.token == offer.token && held.eqToken == offer.eqToken &&
              held.focusReadyToken == offer.focusReadyToken && held.focusEpoch == offer.focusEpoch &&
              held.eqLatency == 0 && held.focusLatency == 1024,
          "same physical callback retains A and freezes ready B tokens despite an equal total latency");
    for (std::size_t offset = static_cast<std::size_t>(blockFrames); offset < actual.size();
         offset += static_cast<std::size_t>(blockFrames)) {
        const auto physical = offset / static_cast<std::size_t>(blockFrames) + 1;
        context = begin(core, physical, 1024, desired);
        {
            AudioScope scope;
            eqContext = equalizer.beginBlock(physical, 0, desired.eq);
            focusContext = focuser.beginBlock(physical, 1024, desired.focus);
        }
        if (physical == 2)
            check(context.epoch == originalContext.epoch &&
                      context.generation != originalContext.generation && core.pendingPlan().token == 0 &&
                      core.latencySamples() == 1024,
                  "next physical callback admits the equal-total plan as a new generation");
        okay &= processPart(offset, blockFrames, 0, desired);
    }
    check(okay && actual.finite() && error(actual, expected) < 1.e-7,
          "equal-total repartition uses the newly admitted zero EQ key delay against independent children");
}

void learnedHistogramSurvivesStoppedReprepare() {
    chain::Settings settings;
    auto &band = settings.eq.bands[0];
    band.status = eq::Status::On;
    band.frequencyHz = 1000.f;
    band.q = 1.2f;
    band.dynamicOn = true;
    band.dynamicLearn = true;
    band.dynamicRelative = false;
    band.thresholdDb = -40.f;
    band.targetGainDb = -12.f;
    band.attackMs = 5.f;
    band.releaseMs = 30.f;
    band.smoothPercent = 0.f;
    chain::Core core;
    eq::Core retained;
    chain::PrepareSpec spec{48000, 64, 2};
    core.prepare(spec, settings);
    retained.prepare({spec.sampleRate, spec.maximumFrames, spec.channels}, settings.eq);
    chain::BlockContext lastContext;
    eq::BlockContext lastReferenceContext;
    const auto signal = [](Audio<double> &audio, double rate, bool training, std::size_t first) {
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < audio.size(); ++i) {
                const auto frame = first + i;
                const bool alternate = ((frame / 1024) % 2) != 0;
                const double amplitude = training ? (alternate ? .65 : .35) : (alternate ? .09 : .04);
                audio.data[c][i] =
                    amplitude * std::sin(6.2831853071795864769 * 1000. * static_cast<double>(frame) / rate +
                                         static_cast<double>(c) * .31);
            }
    };
    const auto compareContinuation = [&](Audio<double> &actual, Audio<double> &expected,
                                         Audio<double> *freshAudio, eq::Core *freshCore) {
        bool okay = true;
        std::uint64_t physical = 1;
        for (std::size_t offset = 0; offset < actual.size();
             offset += static_cast<std::size_t>(spec.maximumFrames), ++physical) {
            const auto count = static_cast<std::int32_t>(
                std::min(actual.size() - offset, static_cast<std::size_t>(spec.maximumFrames)));
            lastContext = begin(core, physical, core.latencySamples(), settings);
            okay &= segment(core, actual, static_cast<const Audio<double> *>(nullptr), 0, offset, count,
                            settings, lastContext);
            {
                AudioScope scope;
                std::array<double *, 2> output{expected.data[0].data() + offset,
                                               expected.data[1].data() + offset};
                lastReferenceContext = retained.beginBlock(physical, retained.latencySamples(), settings.eq);
                okay &= retained.process(output.data(), nullptr, 0, count, settings.eq, lastReferenceContext);
                if (freshCore && freshAudio) {
                    std::array<double *, 2> freshOutput{freshAudio->data[0].data() + offset,
                                                        freshAudio->data[1].data() + offset};
                    const auto freshContext =
                        freshCore->beginBlock(physical, freshCore->latencySamples(), settings.eq);
                    okay &=
                        freshCore->process(freshOutput.data(), nullptr, 0, count, settings.eq, freshContext);
                }
            }
            okay &= core.learnedThreshold(0) == retained.learnedThreshold(0) &&
                    core.learnedKnee(0) == retained.learnedKnee(0);
        }
        return okay && actual.finite() && identical(actual, expected) && error(actual, expected) == 0.;
    };
    Audio<double> training(32768);
    signal(training, spec.sampleRate, true, 0);
    auto trainedReference = training;
    check(compareContinuation(training, trainedReference, nullptr, nullptr) &&
              core.learnedThreshold(0) != -40. && core.learnedKnee(0) >= 2.,
          "facade and retained direct EQ learn the same nontrivial histogram from generated audio");
    const std::array<chain::PrepareSpec, 4> preparations{
        {{48000, 64, 2}, {48000, 128, 2}, {96000, 128, 2}, {44100, 32, 1}}};
    for (std::size_t index = 0; index < preparations.size(); ++index) {
        spec = preparations[index];
        const auto oldThreshold = core.learnedThreshold(0), oldKnee = core.learnedKnee(0);
        core.reprepareStopped(spec, settings);
        retained.prepare({spec.sampleRate, spec.maximumFrames, spec.channels}, settings.eq);
        check(core.isPrepared() && core.learnedThreshold(0) == oldThreshold &&
                  core.learnedKnee(0) == oldKnee &&
                  core.learnedThreshold(0) == retained.learnedThreshold(0) &&
                  core.learnedKnee(0) == retained.learnedKnee(0) && core.requestedWorkVersion() == 0 &&
                  core.completedWorkVersion() == 0,
              "stopped reprepare retains learned state while rebuilding the stream protocol");
        Audio<double> actual(4096);
        signal(actual, spec.sampleRate, false, 32768 + index * actual.size());
        auto expected = actual;
        if (index == 0) {
            eq::Core fresh;
            fresh.prepare({spec.sampleRate, spec.maximumFrames, spec.channels}, settings.eq);
            auto freshAudio = actual;
            const bool matched = compareContinuation(actual, expected, &freshAudio, &fresh);
            check(
                matched && std::abs(core.learnedThreshold(0) - fresh.learnedThreshold(0)) > 1. &&
                    error(actual, freshAudio) > 1.e-8,
                "continued histogram affects subsequent full audio and readbacks unlike a fresh parameter-only instance");
        } else {
            check(
                compareContinuation(actual, expected, nullptr, nullptr),
                "changed maximum frames, rate and mono layout retain the direct EQ prepare law over full continuation audio");
        }
        const auto stats = core.statistics();
        check(stats.eqFrames == actual.size() && stats.carveFrames == 0 && stats.focusFrames == 0 &&
                  !stats.focusPrepared && !stats.keyPrepared && core.learnedThreshold(eq::bandCount) == 0. &&
                  core.learnedKnee(eq::bandCount) == 0.,
              "retained EQ continuation starts fresh stage accounting and bounds its learned readbacks");
    }
    const auto threshold = core.learnedThreshold(0), knee = core.learnedKnee(0);
    bool badSpec = false, unsupportedStage = false;
    try {
        core.reprepareStopped({std::numeric_limits<double>::quiet_NaN(), 32, 1}, settings);
    } catch (const std::invalid_argument &) {
        badSpec = true;
    }
    auto monoFocus = settings;
    monoFocus.focusEnabled = true;
    try {
        core.reprepareStopped(spec, monoFocus);
    } catch (const std::invalid_argument &) {
        unsupportedStage = true;
    }
    check(badSpec && unsupportedStage && core.isPrepared() && core.learnedThreshold(0) == threshold &&
              core.learnedKnee(0) == knee && core.requestedWorkVersion() == 0 &&
              core.completedWorkVersion() == 0,
          "invalid specification or unsupported stage leaves the retained prepared EQ untouched");
    Audio<double> actual(32);
    signal(actual, spec.sampleRate, false, 50000);
    auto expected = actual;
    bool okay =
        segment(core, actual, static_cast<const Audio<double> *>(nullptr), 0, 0, 32, settings, lastContext);
    {
        AudioScope scope;
        std::array<double *, 2> output{expected.data[0].data(), expected.data[1].data()};
        okay &= retained.process(output.data(), nullptr, 0, 32, settings.eq, lastReferenceContext);
    }
    check(okay && identical(actual, expected) && core.learnedThreshold(0) == retained.learnedThreshold(0) &&
              core.learnedKnee(0) == retained.learnedKnee(0),
          "failed stopped reprepare preserves the prior context and continuing signal and histogram state");
}

void scalarAutomationAvoidsOwnerWork() {
    for (const bool allStages : {false, true}) {
        auto settings = activeSettings();
        settings.carveEnabled = settings.focusEnabled = allStages;
        settings.focus.detector = focus::Detector::SideChain;
        chain::Core core;
        eq::Core equalizer;
        carve::Core carver;
        focus::Core focuser;
        core.prepare({48000, blockFrames, 2}, settings);
        equalizer.prepare({48000, blockFrames, 2}, settings.eq);
        if (allStages) {
            carver.prepare({48000, blockFrames, 2}, settings.carve);
            focuser.prepare({48000, blockFrames, 2}, settings.focus);
        }
        Audio<double> actual(4096), key(4096);
        actual.signal();
        key.signal(0, true);
        auto expected = actual;
        bool okay = true, noWork = true;
        std::uint64_t firstGeneration = 0;
        for (std::size_t offset = 0; offset < actual.size();
             offset += static_cast<std::size_t>(blockFrames)) {
            const auto physical = offset / static_cast<std::size_t>(blockFrames) + 1;
            const auto context = begin(core, physical, 0, settings);
            if (physical == 1)
                firstGeneration = context.generation;
            noWork &= context.generation == firstGeneration;
            eq::BlockContext eqContext;
            focus::BlockContext focusContext;
            {
                AudioScope scope;
                eqContext = equalizer.beginBlock(physical, 0, settings.eq);
                if (allStages)
                    focusContext = focuser.beginBlock(physical, 0, settings.focus);
            }
            for (const auto &part : {std::pair<std::int32_t, std::int32_t>{0, 17}, {17, 47}}) {
                const auto start = offset + static_cast<std::size_t>(part.first);
                const auto step = static_cast<double>((start / 17) % 13) / 12.;
                settings.eq.bands[0].gainDb = static_cast<float>(-3. + 9. * step);
                settings.eq.outputGainDb = static_cast<float>(-2. + 3. * step);
                settings.carve.amount = static_cast<float>(.1 + .4 * step);
                settings.carve.pan = static_cast<float>(.15 + .7 * step);
                settings.focus.nodes[0].thresholdDb = -45. + 20. * step;
                settings.focus.nodes[0].attackMs = 5. + 15. * step;
                settings.focus.nodes[0].releaseMs = 30. + 70. * step;
                settings.focus.inputGainDb = -1. + 3. * step;
                settings.focus.outputGainDb = 1. - 2. * step;
                okay &= segment(core, actual, &key, 2, start, part.second, settings, context);
                std::array<double *, 2> output{expected.data[0].data() + start,
                                               expected.data[1].data() + start};
                std::array<const double *, 2> source{key.data[0].data() + start, key.data[1].data() + start};
                {
                    AudioScope scope;
                    okay &= equalizer.process(output.data(), source.data(), 2, part.second, settings.eq,
                                              eqContext);
                    if (allStages) {
                        okay &= carver.process(output.data(), source.data(), 2, part.second, settings.carve);
                        okay &= focuser.process(output.data(), source.data(), 2, part.second, settings.focus,
                                                focusContext);
                    }
                }
                noWork &= core.requestedWorkVersion() == 0 && core.completedWorkVersion() == 0;
            }
            noWork &= !service(core);
        }
        check(okay && actual.finite() && identical(actual, expected) && error(actual, expected) == 0.,
              allStages
                  ? "moving EQ, Carve and Focus scalar controls match independent children over every frame"
                  : "moving EQ gain controls match the direct EQ over every frame");
        check(noWork,
              "scalar-only segment automation publishes no parent work and requires no owner service");
    }
}

void publicOwnerWorkVersions() {
    chain::Core core;
    check(!core.isPrepared() && core.requestedWorkVersion() == 0 && core.completedWorkVersion() == 0,
          "unprepared facade exposes no outstanding owner work");
    auto settings = activeSettings();
    settings.carveEnabled = false;
    core.prepare({48000, blockFrames, 2}, settings);
    auto invalid = settings;
    invalid.carve.amount = 2.f;
    check(core.isPrepared() && !request(core, invalid) && core.requestedWorkVersion() == 0 &&
              core.completedWorkVersion() == 0,
          "rejected settings do not publish an owner-work version");
    auto first = settings;
    first.eq.lookaheadMs = 2.f;
    first.focus.nodes[0].frequencyHz = 1800.;
    bool okay = request(core, first);
    const auto requestedA = core.requestedWorkVersion();
    okay &= request(core, first);
    auto latest = first;
    latest.eq.lookaheadMs = 0.f;
    latest.focus.nodes[0].q = 2.1;
    okay &= request(core, latest);
    check(
        okay && requestedA != 0 && core.requestedWorkVersion() == requestedA &&
            core.completedWorkVersion() == 0,
        "only successful candidate publication increments work; later structural requests coalesce behind it");
    check(service(core) && core.completedWorkVersion() == requestedA &&
              core.requestedWorkVersion() == requestedA && core.latencySamples() == 0,
          "owner completion publishes the actual ready version before audio admission");
    const auto before = begin(core, 1, 0, latest);
    Audio<double> main, key;
    main.signal();
    key.signal(0, true);
    okay = segment(core, main, &key, 2, 0, blockFrames, latest, before);
    okay &= !service(core) && core.requestedWorkVersion() == requestedA &&
            core.completedWorkVersion() == requestedA;
    const auto admittedA = begin(core, 2, 96, latest);
    okay &= admittedA.generation != before.generation && core.latencySamples() == 96 && request(core, latest);
    const auto requestedB = core.requestedWorkVersion();
    check(okay && requestedB > requestedA && core.completedWorkVersion() == requestedA,
          "queued request receives a distinct work version only after the first candidate is admitted");
    main.signal(64);
    key.signal(64, true);
    okay = segment(core, main, &key, 2, 0, blockFrames, latest, admittedA);
    okay &= service(core);
    check(okay && core.requestedWorkVersion() == requestedB && core.completedWorkVersion() == requestedB &&
              core.latencySamples() == 96,
          "second owner completion identifies B while A remains the audible plan");
    const auto admittedB = begin(core, 3, 0, latest);
    check(admittedB.generation != admittedA.generation && core.latencySamples() == 0 &&
              core.requestedWorkVersion() == requestedB && core.completedWorkVersion() == requestedB &&
              !service(core),
          "work metadata remains stable after B admission without consuming a pending plan view");
}

void ownerAudioConcurrency() {
    chain::Settings initial;
    initial.eqEnabled = false;
    chain::Core core;
    core.prepare({48000, blockFrames, 2}, initial);
    std::atomic<bool> done{false}, ownerFailed{false};
    std::atomic<unsigned> bad{0}, admitted{0};
    std::thread audio([&] {
        std::uint64_t physical = 1, frame = 0;
        chain::Settings active = initial;
        Audio<float> main, key;
        auto context = begin(core, physical, 0, active);
        for (unsigned round = 0; round < 12 && !ownerFailed.load(std::memory_order_acquire); ++round) {
            auto desired = activeSettings();
            const unsigned selection = round % 6;
            desired.eqEnabled = selection != 3 && selection != 4;
            desired.carveEnabled = selection == 1 || selection == 5;
            desired.focusEnabled = selection == 2 || selection == 4 || selection == 5;
            desired.eq.lookaheadMs = selection == 5 ? 2.f : 0.f;
            desired.focus.nodes[0].q = 1.1 + static_cast<double>(round) * .025;
            desired.carve.amount = .2f + static_cast<float>(round) * .005f;
            if (round == 6) {
                // Same summed latency and enabled stages; only scalar/kernel controls change.
                desired = active;
                desired.focus.nodes[0].q += .1;
                desired.carve.amount += .01f;
            }
            const auto previousGeneration = context.generation;
            if (!request(core, desired)) {
                bad.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            bool reached = false;
            for (unsigned attempt = 0; attempt < 200000 && !ownerFailed.load(std::memory_order_acquire);
                 ++attempt) {
                const auto offer = core.pendingPlan();
                context = begin(core, ++physical, offer.token ? offer.totalLatency : core.latencySamples(),
                                desired);
                main.signal(static_cast<std::size_t>(frame));
                key.signal(static_cast<std::size_t>(frame), true);
                if (!segment(core, main, &key, 2, 0, blockFrames, desired, context) || !main.finite()) {
                    bad.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
                frame += static_cast<std::uint64_t>(blockFrames);
                if (context.generation != previousGeneration) {
                    reached = true;
                    admitted.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
                std::this_thread::yield();
            }
            if (!reached) {
                bad.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            active = desired;
            const auto before = core.statistics();
            context = begin(core, ++physical, core.latencySamples(), active);
            main.signal(static_cast<std::size_t>(frame));
            key.signal(static_cast<std::size_t>(frame), true);
            if (!segment(core, main, &key, 2, 0, blockFrames, active, context))
                bad.fetch_add(1, std::memory_order_relaxed);
            const auto after = core.statistics();
            if (after.eqFrames - before.eqFrames !=
                    (active.eqEnabled ? static_cast<std::uint64_t>(blockFrames) : 0) ||
                after.carveFrames - before.carveFrames !=
                    (active.carveEnabled ? static_cast<std::uint64_t>(blockFrames) : 0) ||
                after.focusFrames - before.focusFrames !=
                    (active.focusEnabled ? static_cast<std::uint64_t>(blockFrames) : 0))
                bad.fetch_add(1, std::memory_order_relaxed);
            frame += static_cast<std::uint64_t>(blockFrames);
        }
        done.store(true, std::memory_order_release);
    });
    try {
        while (!done.load(std::memory_order_acquire)) {
            service(core);
            std::this_thread::yield();
        }
    } catch (const std::exception &) {
        ownerFailed.store(true, std::memory_order_release);
    }
    audio.join();
    check(
        !ownerFailed.load() && bad.load() == 0 && admitted.load() == 12,
        "one audio publisher and one owner safely admit twelve enable, reset and same-total configuration changes");
    check(core.pendingPlan().token == 0, "concurrent admissions leave no orphan ready offer");
}
} // namespace

int main() {
    try {
        disabledAndAdmission();
        referenceComparisons();
        carveStageResidual();
        splitAndAliasedKeys();
        lazyOwnerAndPhysicalPlan();
        delayedEnableAndMonoDisconnect();
        partialAndMissingExternalKeys();
        freshEqAndKeyPriming();
        wholeFocusReactivation();
        stoppedPrepareAndResetReuse();
        coherentOppositeLatencyRequests();
        sameTotalLatencyRepartition();
        learnedHistogramSurvivesStoppedReprepare();
        scalarAutomationAvoidsOwnerWork();
        publicOwnerWorkVersions();
        ownerAudioConcurrency();
        check(audioAllocations == 0, "composition audio calls allocate zero C++ objects");
        check(audioDeallocations == 0, "composition audio calls deallocate zero C++ objects");
    } catch (const std::exception &exception) {
        ++failures;
        std::printf("FAIL exception: %s\n", exception.what());
    }
    std::printf("mix EQ chain: %d checks / %d failures / %llu compared samples\n", checks, failures,
                static_cast<unsigned long long>(comparedSamples));
    return failures ? 1 : 0;
}
