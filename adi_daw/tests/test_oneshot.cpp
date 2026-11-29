// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/audio/wav_file.hpp"
#include "adi/blob.hpp"
#include "adi/dsp/oneshot.hpp"
#include "adi/pd_builtins/oneshot_midi.hpp"
#include "adi/pd_builtins/oneshot_sample.hpp"
#include "adi/engine/session.hpp"
#include "adi/engine/transport.hpp"
#include "adi/store.hpp"
#include "adi/textproj.hpp"
#define ADI_TEST_COUNT_REPLACED_DELETE
#include "replace_operator_new.hpp"
#include "temp_directory.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <nlohmann/json.hpp>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <limits>
#include <thread>
namespace {
thread_local bool audit = false;
thread_local unsigned allocations = 0;
thread_local unsigned deallocations = 0;
int checks = 0, failures = 0;
void check(bool ok, const char *name) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", name);
    }
}
} // namespace
void adi::test::countReplacedNew() noexcept {
    if (audit)
        ++allocations;
}
void adi::test::countReplacedDelete(void *p) noexcept {
    if (audit && p)
        ++deallocations;
}
using namespace adi;
using device::OneShot;
namespace {
void set(OneShot &d, int index, double value) {
    const auto *p = d.paramAt(index);
    check(d.setParam(p->id, device::ParamValue::fromNormalized((value - p->minReal) /
                                                               (p->maxReal - p->minReal))),
          "parameter accepted");
}
std::vector<float> tone(std::size_t n = 65536) {
    std::vector<float> s(n);
    for (std::size_t i = 0; i < n; ++i)
        s[i] = static_cast<float>(
            .4 * std::sin(2 * 3.141592653589793 * 750 * static_cast<double>(i) / 48000));
    return s;
}
void configure(OneShot &d) {
    // Live 12.4's shortest times: Attack 0.1 ms, Release 1 ms (its ranges, DEV-21).
    set(d, OneShot::Attack, .1);
    set(d, OneShot::Release, 1);
    set(d, OneShot::Volume, 0);
    set(d, OneShot::FadeIn, 0);
    set(d, OneShot::FadeOut, 0);
    // The oracles below test mechanics, not defaults: Live's defaults (filter
    // on at 22 kHz, Loop and Snap on, Vel > Vol 35 %) are pinned by their own
    // test, and switched off here so each oracle sees the raw voice.
    set(d, OneShot::FilterOn, 0);
    set(d, OneShot::Snap, 0);
    set(d, OneShot::LoopOn, 0);
    set(d, OneShot::VelToVol, 100);
}
// The 0.1 ms attack at 48 kHz, as the voice runs it: +1/4.8 a sample from 0,
// so full level from the fifth sample on.
constexpr int kAttackFrames = 5;
double attackGain(int frame) {
    double env = 0;
    for (int i = 0; i <= frame; ++i) env = std::min(1., env + 1 / 4.8);
    return env;
}
// Spectral oracles read one 4096-sample window after the attack: 64 frames in
// is one period of 750 Hz and two of 1500 Hz, so the bins stay exact.
constexpr int kSteadyFrames = 4096 + 64;
std::vector<float> steady(const std::vector<float> &x) {
    return {x.begin() + 64, x.begin() + 64 + 4096};
}
std::vector<float> render(OneShot &d, int block, int count = 4096, int key = 60, int off = -1,
                          double velocity = 1) {
    d.release(); // each render starts from silence; prepare() alone is idempotent (DF-E37 f)
    d.prepare(48000, block);
    std::vector<float> out(static_cast<std::size_t>(count));
    std::array<float, 4096> l{}, r{};
    float *ptrs[]{l.data(), r.data()};
    for (int at = 0; at < count; at += block) {
        const int n = std::min(block, count - at);
        engine::Event events[2]{};
        int size = 0;
        if (at == 0) {
            events[size++] = {
                0, engine::EventType::NoteOn, 0, static_cast<std::uint16_t>(key), 1, 0, velocity};
        }
        if (off >= at && off < at + n) {
            events[size++] = {
                off - at, engine::EventType::NoteOff, 0, static_cast<std::uint16_t>(key), 1, 0, 0};
        }
        engine::NodeIo io{};
        io.out = ptrs;
        io.channels = 2;
        io.frames = n;
        io.events = {events, size};
        allocations = 0;
        audit = true;
        d.process(io);
        audit = false;
        if (allocations) {
            ++failures;
            std::printf("FAIL process allocated %u\n", allocations);
        }
        std::copy_n(l.begin(), n, out.begin() + at);
    }
    return out;
}
double bin(const std::vector<float> &x, int k) {
    std::complex<double> z{};
    for (std::size_t i = 0; i < x.size(); ++i)
        z += static_cast<double>(x[i]) *
             std::polar(1., -2 * 3.141592653589793 * k * static_cast<double>(i) /
                                static_cast<double>(x.size()));
    return 2 * std::abs(z) / static_cast<double>(x.size());
}
double energy(const std::vector<float> &x, std::size_t a = 0) {
    double sum = 0;
    for (std::size_t i = a; i < x.size(); ++i)
        sum += x[i] * x[i];
    return sum;
}
bool matches(const std::vector<float>& got, const std::vector<float>& want) {
    if (got.size() != want.size()) return false;
    for (std::size_t i = 0; i < got.size(); ++i)
        if (!std::isfinite(got[i]) || std::abs(got[i] - want[i]) > 1e-7f) return false;
    return true;
}
void parameterModulation() {
    constexpr int frames = 320;
    std::vector<float> expected(frames);
    // Independent scalar oracle: a constant sample, unity envelope, fixed
    // velocity, and the requested dB gain. No sampler output feeds the oracle.
    for (int i = 0; i < frames; ++i) {
        const double db = i < 17 ? 0 : i < 65 ? -6 : i < 129 ? -9 : i < 193 ? 3 : -3;
        expected[static_cast<std::size_t>(i)] =
            static_cast<float>(.5 * .625 * std::pow(10., db / 20.) * attackGain(i));
    }
    for (int block : {1, 7, 17, 32, 64, 127, 256, 513}) {
        OneShot sampler;
        configure(sampler);
        check(sampler.publishSample(std::vector<float>(1024, .5f), 1, 48000),
              "modulation oracle sample publishes");
        sampler.prepare(48000, frames);
        const double stored = sampler.getParam("volume").normalized;
        constexpr double automated = 33. / 72.; // -3 dB in Live's -36..36 dB range.
        const std::array<engine::Event, 5> events{{
            {0, engine::EventType::NoteOn, 0, 60, 1, 0, .625},
            {17, engine::EventType::ParamMod, 0, 0, 0, OneShot::Volume, -6. / 72.},
            {65, engine::EventType::ParamValue, 0, 0, 0, OneShot::Volume, automated},
            {129, engine::EventType::ParamMod, 0, 0, 0, OneShot::Volume, 6. / 72.},
            {193, engine::EventType::ParamMod, 0, 0, 0, OneShot::Volume, 0.}
        }};
        std::vector<float> left(frames), right(frames);
        float* output[]{left.data(), right.data()};
        std::size_t next = 0;
        bool noAllocation = true, preserved = true;
        for (int at = 0; at < frames;) {
            // Split once at 65 so the stored-value assertion sees modulation
            // alone before automation, regardless of the tested block size.
            const int end = std::min({frames, at + block, at < 65 ? 65 : frames});
            const auto begin = next;
            while (next < events.size() && events[next].frame < end) ++next;
            engine::NodeIo io{};
            io.out = output;
            io.channels = 2;
            io.blockOffset = at;
            io.frames = end - at;
            io.events = {events.data() + begin, static_cast<std::int32_t>(next - begin)};
            allocations = 0;
            audit = true;
            sampler.process(io);
            audit = false;
            noAllocation &= allocations == 0;
            if (end == 65) preserved &= sampler.getParam("volume").normalized == stored;
            at = end;
        }
        check(matches(left, expected) && matches(right, expected),
              "sample-accurate modulation matches independent dB oracle across callback boundaries");
        check(preserved && sampler.getParam("volume").normalized == automated,
              "modulation preserves stored value before and after automation");
        check(noAllocation, "parameter events and rendering allocate nothing");
    }
    auto plant = expected;
    std::fill(plant.begin(), plant.end(), 0.f);
    check(!matches(plant, expected), "modulation oracle rejects silence");
    plant = expected;
    plant[17] = expected[16];
    check(!matches(plant, expected), "modulation oracle rejects a one-sample event delay");
    plant = expected;
    for (float& sample : plant) sample *= .9f;
    check(!matches(plant, expected), "modulation oracle rejects a gain error");
}
void midiControllers() {
    constexpr auto pitch = static_cast<std::uint16_t>(ExpressionDim::Pitch);
    constexpr auto expression = engine::EventType::NoteExpression;
    constexpr auto cc = engine::EventType::Controller;
    constexpr auto on = engine::EventType::NoteOn;
    constexpr auto off = engine::EventType::NoteOff;
    auto renderEvents = [](OneShot &d, std::span<const engine::Event> events) {
        d.release();
        d.prepare(48000, 256);
        std::array<float, 256> left{}, right{};
        float *output[]{left.data(), right.data()};
        engine::NodeIo io{};
        io.out = output;
        io.channels = 2;
        io.frames = static_cast<int>(left.size());
        io.events = {events.data(), static_cast<std::int32_t>(events.size())};
        allocations = 0;
        audit = true;
        d.process(io);
        audit = false;
        check(allocations == 0, "controller rendering allocates nothing");
        return left;
    };
    OneShot d;
    configure(d);
    check(d.publishSample(std::vector<float>(2048, .5f), 1, 48000), "pedal sample publishes");
    const engine::Event pedal[]{
        {0, on, 1, 60, 1, 0, 1}, {0, on, 2, 62, 2, 0, 1},
        {16, cc, 1, 0, 0, 64, 1},
        {32, off, 1, 60, 1, 0, 0}, {32, off, 2, 62, 2, 0, 0},
        {64, cc, 2, 0, 0, 64, 0}, {160, cc, 1, 0, 0, 64, 0},
    };
    const auto sustained = renderEvents(d, pedal);
    check(sustained[24] == 1.f && sustained[96] == .5f && sustained[159] == .5f &&
              sustained[160] > 0.f && sustained[160] < .5f && sustained[240] == 0.f,
          "CC64 keeps only its channel's key-up voice and then starts its release");
    set(d, OneShot::Mode, 1);
    set(d, OneShot::Gate, 0);
    const auto triggered = renderEvents(d, pedal);
    check(triggered[240] == .5f, "one-shot trigger ignores key-up and pedal-up");
    set(d, OneShot::Gate, 1);
    const auto gated = renderEvents(d, pedal);
    check(gated[240] == 0.f, "one-shot gate still releases when its key goes up");
    set(d, OneShot::Mode, 0);

    std::vector<float> ramp(2048);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 2048.f;
    check(d.publishSample(std::move(ramp), 1, 48000), "pitch and modulation ramp publishes");
    const engine::Event bends[]{
        {0, expression, 1, pitch, 0, 0, 12}, {0, on, 1, 60, 3, 0, 1},
        {8, expression, 2, pitch, 0, 0, -12}, {16, expression, 1, pitch, 3, 0, 12},
        {24, expression, 1, pitch, 0, 0, 0},
    };
    const auto bent = renderEvents(d, bends);
    check(bent[16] == 32.f / 2048 && bent[17] == 36.f / 2048 && bent[25] == 66.f / 2048,
          "channel semitones affect future and active voices alongside per-note pitch expression");
    set(d, OneShot::LfoOn, 1);
    set(d, OneShot::LfoShape, 1);
    set(d, OneShot::LfoPitch, 12);
    const engine::Event wheel[]{
        {0, cc, 1, 0, 0, 1, 0}, {0, on, 1, 60, 4, 0, 1},
        {8, cc, 2, 0, 0, 1, 1}, {16, cc, 1, 0, 0, 1, 1},
    };
    const auto modulated = renderEvents(d, wheel);
    check(modulated[15] == 15.f / 2048 && modulated[16] == 16.f / 2048 &&
              modulated[17] == 18.f / 2048,
          "CC1 scales the authored LFO depth at the event frame on its own channel");
}
void preparedSamples() {
    std::vector<float> original(1024, .25f);
    const auto a = OneShot::prepareSample(original, 1, 48000);
    check(a != nullptr, "sample analysis completes off-thread");
    original.assign(original.size(), -.5f);
    const auto b = OneShot::prepareSample(original, 1, 48000);
    check(b != nullptr, "second immutable sample prepares");
    check(!OneShot::prepareSample({}, 1, 48000) &&
          !OneShot::prepareSample(original, 0, 48000) &&
          !OneShot::prepareSample(original, 3, 48000) &&
          !OneShot::prepareSample(original, 1, 0), "invalid prepared sample shapes reject");
    const std::array<float, 3> odd{0, 1, 0};
    const std::array<float, 1> bad{std::numeric_limits<float>::quiet_NaN()};
    const std::array<std::size_t, 1> outside{1024};
    check(!OneShot::prepareSample(odd, 2, 48000) &&
          !OneShot::prepareSample(bad, 1, 48000) &&
          !OneShot::prepareSample(original, 1, 48000, outside),
          "unaligned stereo, nonfinite audio and out-of-range slices reject");
    OneShot core;
    configure(core);
    core.prepare(48000, 64);
    std::array<float, 64> left{}, right{};
    float* output[]{left.data(), right.data()};
    engine::Event note{0, engine::EventType::NoteOn, 0, 60, 42, 0, 1};
    engine::NodeIo io{};
    io.out = output; io.channels = 2; io.frames = 64;
    bool realtime = true;
    auto process = [&](const OneShot::PreparedSample* sample, std::uint64_t seq, bool on) {
        io.events = on ? engine::EventSpan{&note, 1} : engine::EventSpan{};
        allocations = 0; deallocations = 0; audit = true;
        core.processPrepared(io, sample, seq);
        audit = false;
        realtime &= allocations == 0 && deallocations == 0;
    };
    // From the end of the 0.1 ms attack on (a note starts at frame 0 here).
    auto constant = [&](float value) {
        return std::all_of(left.begin() + kAttackFrames, left.end(), [value](float x) {
            return std::isfinite(x) && std::abs(x - value) < 1e-7f;
        }) && left == right;
    };
    process(a.get(), 1, true);
    check(constant(.25f), "prepared audio owns a copy unaffected by source mutation");
    process(b.get(), 2, false);
    check(constant(0), "new sample generation kills held voices");
    process(b.get(), 2, true);
    check(constant(-.5f), "note at replacement boundary uses new sample");
    process(nullptr, 3, true);
    check(constant(0), "empty publication resets voices and stays silent");
    process(a.get(), 4, false);
    check(constant(0), "recovery does not resurrect cleared voices");
    process(a.get(), 4, true);
    check(constant(.25f), "new note plays after clear");
    process(a.get(), 5, false);
    check(constant(0), "generation change resets even with identical prepared pointer");
    process(a.get(), 0, true);
    check(constant(0), "unpublished generation zero cannot play");
    process(a.get(), 6, true);
    core.release();
    core.prepare(48000, 64);
    process(a.get(), 6, false);
    check(constant(0), "release then a same-rate prepare resets borrowed voices (DF-E37 f)");
    check(realtime, "borrowed rendering and replacement neither allocate nor deallocate");
    set(core, OneShot::LoopOn, 1);
    set(core, OneShot::Retrigger, 0);
    device::OneShotPdMidi repeated;
    auto midiBlock = [&] {
        io.events = repeated.events();
        core.processPrepared(io, a.get(), 8);
        repeated.consumed();
    };
    repeated.note(60, 127, 1); midiBlock();
    repeated.note(60, 127, 1); midiBlock();
    midiBlock();   // the released voice's 1 ms release has ended
    check(constant(.25f), "Pd repeated key releases the previous looping voice with Retrigger off");
    repeated.note(60, 0, 1); midiBlock();
    midiBlock();
    check(constant(0), "Pd repeated key note-off leaves no orphaned loop");
    auto invalid = std::make_unique<device::PdSampleBuffer>();
    invalid->id = 1; invalid->channels = 2; invalid->frames = 2;
    invalid->interleaved = {0, 1, 0}; invalid->sampleRate = 48000;
    check(!device::prepareOneShotSample(std::move(invalid)),
          "Pd preparation rejects inconsistent frame metadata before publication");
    check(!device::clearOneShotSample(0) && device::clearOneShotSample(1) != nullptr,
          "clear uses a real empty snapshot with a valid slot id");
}
void pdMidi() {
    device::OneShotPdMidi midi;
    midi.bend(16383, 2);
    midi.note(60, 127, 2);
    auto events = midi.events();
    check(events.count == 2 && events.first[0].type == engine::EventType::NoteOn &&
          events.first[0].channel == 1 && events.first[0].value == 1 &&
          events.first[1].type == engine::EventType::NoteExpression &&
          events.first[1].noteId == events.first[0].noteId && events.first[1].value == 48,
          "Pd pre-note bend follows note creation with the same reconstructed identity");
    const auto id = events.first[0].noteId;
    midi.consumed();
    midi.bend(0, 2); midi.bend(8192, 2);
    events = midi.events();
    check(events.count == 2 && events.first[0].value == -48 && events.first[1].value == 0,
          "Pd bend endpoints and neutral invert the host wire mapping");
    midi.consumed();
    midi.note(60, 127, 3);
    midi.note(60, 0, 2);
    events = midi.events();
    check(events.count == 2 && events.first[0].noteId != id &&
          events.first[1].type == engine::EventType::NoteOff && events.first[1].noteId == id,
          "Pd same-key notes on different channels release only their own voice");
    midi.consumed();
    midi.note(60, 0, 2); midi.note(60.5f, 127, 1); midi.note(128, 127, 1);
    midi.note(60, -1, 1); midi.bend(std::numeric_limits<float>::quiet_NaN(), 1);
    check(midi.events().empty(), "unknown releases and malformed MIDI cannot affect other notes");
    midi.reset();
    for (std::size_t i = 0; i <= device::OneShotPdMidi::capacity; ++i)
        midi.note(static_cast<float>(i % 128), 127, static_cast<float>(i / 128 + 1));
    check(midi.needsVoiceReset() && midi.dropped() == 1 && midi.events().empty(),
          "bounded queue overflow counts the drop and requests panic instead of stuck notes");
    midi.consumed(); midi.note(60, 127, 1);
    check(!midi.needsVoiceReset() && midi.events().count == 1,
          "MIDI delivery recovers on the tick after overflow");
}
// DEV-21: OneShot's controls carry Live's ranges, units and defaults. The
// numbers are Live 12.4's (the build of 24 April 2026), read from the default
// Simpler preset that build ships, on the director's research machine on 19
// November; the file itself stays there. Live stores Sustain as a level
// 0.000316..1; ADI shows it in dB as Live does (-70..0 dB). Resonance is
// Live's 0..1.25, shown as 0..125 %. Voices: Live's default is the sixth entry
// of its chooser, 6 under any list that begins 1..6; the chooser's list is a
// reading still to take, so ADI keeps every whole number from 1 to 32.
// Several note-ons at their frames, one 64-sample block at a time; the left channel.
std::vector<float> playNotes(OneShot &d, int count, std::initializer_list<std::pair<int, int>> notes) {
    d.release();
    d.prepare(48000, 64);
    std::vector<float> out(static_cast<std::size_t>(count));
    std::array<float, 64> l{}, r{};
    float *ptrs[]{l.data(), r.data()};
    for (int at = 0; at < count; at += 64) {
        engine::Event events[8]{};
        int size = 0;
        for (const auto &[frame, key] : notes)
            if (frame >= at && frame < at + 64 && size < 8)
                events[size++] = {frame - at, engine::EventType::NoteOn, 0,
                                  static_cast<std::uint16_t>(key), 1, 0, 1};
        engine::NodeIo io{};
        io.out = ptrs;
        io.channels = 2;
        io.frames = std::min(64, count - at);
        io.events = {events, size};
        d.process(io);
        std::copy_n(l.begin(), io.frames, out.begin() + at);
    }
    return out;
}
// SC-482: the LFO's Attack, Retrigger, Offset and key amount. A 10 Hz square
// on the volume at full depth: a 0.5 sample plays 0.5 while the LFO is up and
// 0 while it is down, so the output shows the LFO's phase directly.
void lfoControls() {
    OneShot d;
    configure(d);
    check(d.publishSample(std::vector<float>(32768, .5f), 1, 48000), "LFO sample publishes");
    set(d, OneShot::LfoOn, 1);
    set(d, OneShot::LfoShape, 1);
    set(d, OneShot::LfoRate, 10);  // 4,800 samples a cycle; down from 2,400
    set(d, OneShot::LfoVolume, 100);
    const auto about = [](float x, double want) { return std::abs(x - want) < 1e-6; };
    const auto plain = playNotes(d, 8192, {{0, 60}});
    check(about(plain[100], .5) && about(plain[2500], 0) && about(plain[4900], .5),
          "the square LFO's first cycle starts up, as before");
    // Attack: 100 ms, so 52 % depth at 2,500 and full depth from 4,800 on.
    set(d, OneShot::LfoAttack, 100);
    const auto faded = playNotes(d, 8192, {{0, 60}});
    const double depth = 2501. / 4800.;
    check(std::abs(faded[2500] - .25 * (1 - depth)) < 1e-6 && about(faded[7300], 0),
          "LFO Attack fades the depth in over its time");
    set(d, OneShot::LfoAttack, 0);
    // Offset: a quarter cycle in, the square goes down 1,200 samples sooner.
    set(d, OneShot::LfoOffset, 90);
    const auto offset = playNotes(d, 4096, {{0, 60}});
    check(about(offset[1100], .5) && about(offset[1300], 0), "LFO Offset sets the starting phase");
    set(d, OneShot::LfoOffset, 180);
    check(about(playNotes(d, 512, {{0, 60}})[100], 0), "half a cycle in, the note starts down");
    // Retrigger off: a note at 1,200 joins the free-running LFO a quarter
    // cycle in (the LFO ran through the silence before it), so it goes down at
    // 2,400, not at 3,600; Offset no longer applies.
    set(d, OneShot::LfoRetrigger, 0);
    const auto freeRunning = playNotes(d, 4096, {{1200, 60}});
    set(d, OneShot::LfoRetrigger, 1);
    set(d, OneShot::LfoOffset, 0);
    const auto retriggered = playNotes(d, 4096, {{1200, 60}});
    check(about(freeRunning[2300], .5) && about(freeRunning[3000], 0) && about(retriggered[3000], .5),
          "with Retrigger off a note joins the free-running LFO");
    // Key: at 100 %, an octave up runs the LFO twice as fast (down at 1,200).
    set(d, OneShot::LfoKey, 100);
    const auto up = playNotes(d, 4096, {{0, 72}});
    const auto root = playNotes(d, 4096, {{0, 60}});
    set(d, OneShot::LfoKey, 0);
    const auto upFixed = playNotes(d, 4096, {{0, 72}});
    check(about(up[1800], 0) && about(root[1800], .5) && about(upFixed[1800], .5),
          "LFO < Key runs a higher note's LFO faster, and C3's as it was");
}
// SC-482: Glide (mono, legato) and Portamento (poly). On a ramp the output's
// step is the sum of the sounding voices' read increments, 2^(st / 12) each.
void glideModes() {
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 8192.f;
    OneShot d;
    configure(d);
    check(d.publishSample(ramp, 1, 48000), "glide ramp publishes");
    set(d, OneShot::GlideTime, 10);  // 480 samples
    const auto step = [](const std::vector<float> &x, std::size_t i) {
        return (x[i] - x[i - 1]) * 8192.;
    };
    const auto play = [&] { return playNotes(d, 2048, {{0, 60}, {1000, 72}}); };
    const auto off = play();
    check(std::abs(step(off, 1010) - 3) < 2e-3, "with Glide off the octave sounds at once beside C3");
    set(d, OneShot::GlideMode, 1);
    const auto mono = play();
    std::printf("METRIC Glide: step %.4f at +10, %.4f at +240, %.4f at +600\n", step(mono, 1010),
                step(mono, 1240), step(mono, 1600));
    check(std::abs(step(mono, 1001) - 1) < 2e-3,
          "Glide: the new note starts at the held note's pitch, in its voice and place");
    check(std::abs(step(mono, 1240) - std::sqrt(2.)) < .01, "slides through the half-way pitch");
    check(std::abs(step(mono, 1600) - 2) < 2e-3, "and reaches its own, alone");
    set(d, OneShot::GlideMode, 2);
    const auto poly = play();
    std::printf("METRIC Portamento: step %.4f at +10, %.4f at +600\n", step(poly, 1010),
                step(poly, 1600));
    check(step(poly, 1010) > 1.95 && step(poly, 1010) < 2.1,
          "Portamento: a new voice beside the held one, starting at its pitch");
    check(std::abs(step(poly, 1600) - 3) < 2e-3, "and sliding to its own while both sound");
    set(d, OneShot::Mode, 2);
    set(d, OneShot::SlicePlayback, 1);
    const auto sliced = playNotes(d, 2048, {{0, 36}, {1000, 37}});
    check(std::abs(step(sliced, 1010) - 2) < 2e-3, "Slice mode does not glide");
}
// SC-482: Pan and Pan < Rnd, under the LFO pan's law: left sqrt(1 - pan),
// right sqrt(1 + pan), so a 0.5 sample's L^2 + R^2 is 0.5 wherever it sits.
void panControls() {
    OneShot d;
    configure(d);
    check(d.publishSample(std::vector<float>(8192, .5f), 1, 48000), "pan sample publishes");
    set(d, OneShot::Mode, 1);  // each note replaces the last: one pan a block
    std::array<float, 64> l{}, r{};
    float *out[]{l.data(), r.data()};
    const auto notes = [&](int count) {
        std::vector<std::pair<float, float>> heard;
        d.release();
        d.prepare(48000, 64);
        for (int b = 0; b < count; ++b) {
            const engine::Event e{0, engine::EventType::NoteOn, 0,
                                  static_cast<std::uint16_t>(60 + b), static_cast<std::uint64_t>(b + 1),
                                  0, 1};
            engine::NodeIo io{};
            io.out = out;
            io.channels = 2;
            io.frames = 64;
            io.events = {&e, 1};
            d.process(io);
            heard.emplace_back(l[10], r[10]);
        }
        return heard;
    };
    set(d, OneShot::Pan, -50);
    const auto left = notes(1);
    check(std::abs(left[0].first - .5 * std::sqrt(2.)) < 1e-6 && left[0].second == 0,
          "Pan 50 L puts a centred note hard left");
    set(d, OneShot::Pan, 0);
    bool centred = true;
    for (const auto &[a, b] : notes(4))
        centred &= a == .5f && b == .5f;
    check(centred, "with Pan < Rnd at 0 every note sits in the centre");
    set(d, OneShot::PanRandom, 100);
    const auto spread = notes(4);
    bool power = true, moved = false;
    for (const auto &[a, b] : spread) {
        power &= std::abs(a * a + b * b - .5) < 1e-5;
        moved |= std::abs(a - spread[0].first) > .05f;
    }
    check(power && moved, "Pan < Rnd moves each note somewhere else, at the same power");
}
// SC-482: Spread plays a note as two voices, the upper (+25 cents at 100 %)
// panned left and the lower right by the amount, each at half the level. On a
// ramp, a channel's slope is its voice's read increment.
void spreadVoices() {
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 8192.f;
    OneShot d;
    configure(d);
    set(d, OneShot::Mode, 1);  // 1-Shot: plays to the region's end and stops
    std::array<float, 64> l{}, r{};
    float *out[]{l.data(), r.data()};
    const auto both = [&](int count) {
        std::vector<float> left(static_cast<std::size_t>(count)), right(left.size());
        d.release();
        d.prepare(48000, 64);
        for (int at = 0; at < count; at += 64) {
            const engine::Event e{0, engine::EventType::NoteOn, 0, 60, 1, 0, 1};
            engine::NodeIo io{};
            io.out = out;
            io.channels = 2;
            io.frames = 64;
            io.events = {&e, at == 0 ? 1 : 0};
            allocations = 0;
            audit = true;
            d.process(io);
            audit = false;
            check(allocations == 0, "Spread allocates nothing on the audio thread");
            std::copy_n(l.begin(), 64, left.begin() + at);
            std::copy_n(r.begin(), 64, right.begin() + at);
        }
        return std::pair{left, right};
    };
    check(d.publishSample(ramp, 1, 48000), "spread ramp publishes");
    const auto [plainL, plainR] = both(8448);  // Spread at its default, 0
    check(plainL == plainR && std::abs(plainL[1000] - 1000.f / 8192.f) < 1e-6f,
          "Spread 0 plays the one centred voice it always played");
    set(d, OneShot::Spread, 100);
    const auto [wideL, wideR] = both(8448);
    const double rootTwo = std::sqrt(2.), up = std::exp2(.25 / 12), down = std::exp2(-.25 / 12);
    const auto slope = [&](const std::vector<float> &x) {
        return (x[4000] - x[1000]) / 3000. * 8192. / (.5 * rootTwo);
    };
    std::printf("METRIC Spread 100: left increment %.6f (want %.6f), right %.6f (want %.6f)\n",
                slope(wideL), up, slope(wideR), down);
    check(std::abs(slope(wideL) - up) < 2e-4 && std::abs(slope(wideR) - down) < 2e-4,
          "Spread 100: the upper voice hard left, the lower hard right, 50 cents apart");
    // The upper voice reaches the end first (8,192 / 1.0145 = 8,075 samples).
    check(wideL[8150] == 0 && wideR[8150] > .4f && wideL[8400] == 0 && wideR[8400] == 0 &&
              !d.sounding(),
          "the voice that reaches the end stops; the note ends when both have");
    // Half way: each voice half left or right, so a DC sample of 1 sums to
    // 0.5 * (sqrt 1.5 + sqrt 0.5) on each side.
    check(d.publishSample(std::vector<float>(4096, 1.f), 1, 48000), "spread DC publishes");
    set(d, OneShot::Spread, 50);
    const auto [halfL, halfR] = both(512);
    const double want = .5 * (std::sqrt(1.5) + std::sqrt(.5));
    check(std::abs(halfL[200] - want) < 1e-6 && std::abs(halfR[200] - want) < 1e-6,
          "Spread pans its two voices by its amount");
}
// The trial merge of the Sampler chain (SC-483) onto OneShot's (SC-482): the
// two things neither chain had alone. Spread's second read position (OneShot)
// in a reversed voice and through a forward-and-back loop (the Sampler's
// Travel). Each half is read on its own: without the mirror the lower voice
// would climb the ramp, and without its own way back it would leave the loop.
void spreadThroughTravel() {
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 8192.f;
    const double up = std::exp2(.25 / 12), down = std::exp2(-.25 / 12), side = .5 * std::sqrt(2.);
    std::array<float, 64> l{}, r{};
    float *out[]{l.data(), r.data()};
    const auto both = [&](OneShot &d, int count, bool reverse) {
        std::vector<float> left(static_cast<std::size_t>(count)), right(left.size());
        d.release();
        d.prepare(48000, 64);
        for (int at = 0; at < count; at += 64) {
            const engine::Event e{0, engine::EventType::NoteOn, 0, 60, 1, 0, 1};
            if (at == 0)
                d.queueNoteGain(1, reverse);
            engine::NodeIo io{};
            io.out = out;
            io.channels = 2;
            io.frames = 64;
            io.events = {&e, at == 0 ? 1 : 0};
            allocations = 0;
            audit = true;
            d.process(io);
            audit = false;
            check(allocations == 0, "Spread through a Travel allocates nothing on the audio thread");
            std::copy_n(l.begin(), 64, left.begin() + at);
            std::copy_n(r.begin(), 64, right.begin() + at);
        }
        return std::pair{left, right};
    };
    {
        OneShot d;
        configure(d);
        set(d, OneShot::Mode, 1);
        set(d, OneShot::Spread, 100);
        check(d.publishSample(ramp, 1, 48000), "reversed spread ramp publishes");
        const auto [left, right] = both(d, 2048, true);
        // Position p of each half reads frame 8191 - p: both fall from the top.
        const double wantL = side * (8191 - 1000 * up) / 8192, wantR = side * (8191 - 1000 * down) / 8192;
        std::printf("METRIC reversed Spread at 1000: left %.6f (want %.6f), right %.6f (want %.6f)\n",
                    static_cast<double>(left[1000]), wantL, static_cast<double>(right[1000]), wantR);
        check(std::abs(left[1000] - wantL) < 1e-4 && std::abs(right[1000] - wantR) < 1e-4 &&
                  right[1500] < right[1000],
              "a reversed note's two Spread voices both read the sample backwards");
    }
    {
        OneShot d;
        configure(d);
        set(d, OneShot::LoopOn, 1);
        set(d, OneShot::LoopLength, 100);
        set(d, OneShot::Sustain, 0);
        set(d, OneShot::Spread, 100);
        OneShot::Travel travel;
        travel.pingPong = true;
        d.setTravel(travel);
        check(d.publishSample(ramp, 1, 48000), "ping-pong spread ramp publishes");
        const auto [left, right] = both(d, 9600, false);
        // The upper voice turns at the end after 8,075 samples, the lower
        // after 8,310; at 9,000 each is as far back from the end as it ran past.
        const double wantL = side * (2 * 8192 - 9000 * up) / 8192,
                     wantR = side * (2 * 8192 - 9000 * down) / 8192;
        std::printf("METRIC ping-pong Spread at 9000: left %.6f (want %.6f), right %.6f (want %.6f)\n",
                    static_cast<double>(left[9000]), wantL, static_cast<double>(right[9000]), wantR);
        check(std::abs(left[9000] - wantL) < 1e-4 && std::abs(right[9000] - wantR) < 1e-4 &&
                  right[9500] < right[9000] && d.sounding(),
              "each Spread voice turns at the loop's end on its own and the held note goes on");
    }
}
// DF-E46: in Slice mode a key with no slice plays nothing and steals nothing;
// a Transient or Manual slice is refused past End and cut at End.
void sliceKeys() {
    std::vector<float> regions(4096);
    for (std::size_t i = 0; i < regions.size(); ++i)
        regions[i] = static_cast<float>(i / 1024 + 1) * .1f;  // .1 .2 .3 .4, 1,024 samples each
    {
        OneShot d;
        configure(d);
        set(d, OneShot::Mode, 2);
        set(d, OneShot::Regions, 4);  // keys 36..39
        set(d, OneShot::SlicePlayback, 0);  // Mono
        d.publishSample(regions, 1, 48000);
        const auto mono = playNotes(d, 512, {{0, 37}, {256, 46}});
        check(std::abs(mono[300] - .2f) < 1e-6f, "Mono: a key with no slice does not cut the playing slice (DF-E46 a)");
        set(d, OneShot::SlicePlayback, 1);  // Poly
        set(d, OneShot::Voices, 2);
        const auto poly = playNotes(d, 512, {{0, 36}, {100, 37}, {200, 46}});
        check(std::abs(poly[300] - .3f) < 1e-6f, "Poly: a key with no slice does not kill the oldest voice (DF-E46 a)");
        // SC-482: Mono plays one slice at a time, Poly lets two overlap, and
        // Poly's Retrigger restarts a playing slice or lets it overlap itself.
        const auto polyPair = playNotes(d, 512, {{0, 36}, {256, 37}});
        const auto again = playNotes(d, 512, {{0, 36}, {256, 36}});
        set(d, OneShot::Retrigger, 0);
        const auto stacked = playNotes(d, 512, {{0, 36}, {256, 36}});
        set(d, OneShot::Retrigger, 1);
        set(d, OneShot::SlicePlayback, 0);
        const auto monoPair = playNotes(d, 512, {{0, 36}, {256, 37}});
        set(d, OneShot::SlicePlayback, 1);
        check(std::abs(monoPair[300] - .2f) < 1e-6f && std::abs(polyPair[300] - .3f) < 1e-6f,
              "Mono plays one slice at a time; Poly lets two overlap");
        check(std::abs(again[300] - .1f) < 1e-6f && std::abs(stacked[300] - .2f) < 1e-6f,
              "Poly: Retrigger on restarts a playing slice, off lets it overlap itself");
        // A refused note still takes the per-note gain queued for it, so the
        // next note gets its own (the Sampler queues one per forwarded note-on).
        set(d, OneShot::SlicePlayback, 0);
        d.release();
        d.prepare(48000, 64);
        d.queueNoteGain(.5);
        d.queueNoteGain(1);
        const auto gains = playNotes(d, 256, {{0, 46}, {64, 37}});
        check(std::abs(gains[100] - .2f) < 1e-6f, "a refused key takes its queued gain; the next note keeps its own");
    }
    {
        OneShot d;
        configure(d);
        set(d, OneShot::Mode, 2);
        set(d, OneShot::SliceBy, 3);  // Manual
        set(d, OneShot::SlicePlayback, 0);
        set(d, OneShot::End, 50);  // End at 2,048
        const std::array<std::size_t, 3> marks{0, 1024, 3072};
        d.publishSample(regions, 1, 48000, marks);
        const auto cut = playNotes(d, 2048, {{0, 37}});  // slice 1024..3072, End 2048
        check(std::abs(cut[500] - .2f) < 1e-6f && cut[1100] == 0, "a Manual slice running past End is cut at End (DF-E46 b)");
        const auto past = playNotes(d, 512, {{0, 38}});  // slice from 3072, past End
        check(energy(past) == 0, "a Manual slice beginning past End is refused: no click (DF-E46 b)");
        set(d, OneShot::SliceBy, 2);  // Transient
        std::vector<float> onsets(4096, 0.f);
        onsets[3072] = .8f;
        d.publishSample(onsets, 1, 48000);
        check(energy(playNotes(d, 512, {{0, 37}})) == 0, "a Transient slice beginning past End is refused too");
    }
}
// SC-482: Slice by Transient's Sensitivity. Clicks of 0.03, 0.08, 0.3 and 0.9
// in silence, 4,800 samples apart: 50 % (the old law: above 0.05) finds the
// last three, 0 % (above 0.2) the last two, 100 % (above 0.0125) all four.
// A slice's first output sample is its click, at full level.
void sliceSensitivity() {
    std::vector<float> clicks(24000, 0.f);
    const std::array<float, 4> levels{.03f, .08f, .3f, .9f};
    for (std::size_t n = 0; n < levels.size(); ++n)
        clicks[4800 * (n + 1)] = levels[n];
    OneShot d;
    configure(d);
    set(d, OneShot::Mode, 2);
    set(d, OneShot::SliceBy, 2);  // Transient
    set(d, OneShot::SlicePlayback, 0);
    check(d.publishSample(clicks, 1, 48000), "clicks publish");
    const auto first = [&](int key) { return playNotes(d, 64, {{0, key}})[0]; };
    const auto silent = [&](int key) { return energy(playNotes(d, 256, {{0, key}})) == 0; };
    check(d.getParam("slice_sensitivity").real == 50 && first(37) == .08f && first(38) == .3f &&
              first(39) == .9f && silent(40),
          "Sensitivity 50 %, the default, slices as OneShot always did");
    set(d, OneShot::SliceSensitivity, 0);
    check(first(37) == .3f && first(38) == .9f && silent(39), "a lower Sensitivity finds fewer slices");
    set(d, OneShot::SliceSensitivity, 100);
    check(first(37) == .03f && first(38) == .08f && first(40) == .9f, "a higher one finds more");
    const auto prepared = OneShot::prepareSample(clicks, 1, 48000);
    check(prepared && OneShot::transientSlices(*prepared, 50) == std::vector<std::size_t>{0, 9600, 14400, 19200} &&
              OneShot::transientSlices(*prepared, 0).size() == 3 &&
              OneShot::transientSlices(*prepared, 100).size() == 5,
          "the window can read the slices each Sensitivity plays");
}
void transientMarkerOverrides() {
    std::vector<float> clicks(24000, 0.f);
    clicks[4800] = .03f;
    clicks[7200] = .01f;
    clicks[9600] = .08f;
    clicks[14400] = .3f;
    clicks[19200] = .9f;
    const std::array<std::size_t, 1> manualOnly{7200};
    const std::array<std::size_t, 2> authored{4800, 14400};
    const auto legacy = OneShot::prepareSample(clicks, 1, 48000, manualOnly);
    const auto merged = OneShot::prepareSample(clicks, 1, 48000, manualOnly, authored);
    check(legacy && merged, "both prior and new Transient sample states prepare");
    if (!legacy || !merged) return;
    const auto first = [](const OneShot::PreparedSample& sample, int sliceBy, double sensitivity, int key) {
        OneShot voice;
        configure(voice);
        set(voice, OneShot::Mode, 2);
        set(voice, OneShot::SliceBy, sliceBy);
        set(voice, OneShot::SliceSensitivity, sensitivity);
        voice.prepare(48000, 64);
        std::array<float, 64> left{}, right{};
        float* output[]{left.data(), right.data()};
        const engine::Event note{0, engine::EventType::NoteOn, 0, static_cast<std::uint16_t>(key), 1, 0, 1};
        engine::NodeIo io{};
        io.out = output; io.channels = 2; io.frames = 64; io.events = {&note, 1};
        allocations = 0; deallocations = 0; audit = true;
        voice.processPrepared(io, &sample, 1);
        audit = false;
        check(allocations == 0 && deallocations == 0, "Transient marker playback remains allocation-free");
        return left.front();
    };
    check(first(*legacy, 2, 100, 38) == .08f && first(*legacy, 2, 0, 37) == .3f,
          "a preexisting Manual marker does not enter Transient playback");
    check(first(*merged, 2, 0, 37) == .03f && first(*merged, 2, 100, 37) == .03f &&
              first(*merged, 2, 0, 38) == .3f && first(*merged, 2, 100, 38) == .08f,
          "an authored hit stays audible at both sensitivities while auto hits still change");
    check(first(*merged, 3, 0, 37) == .01f,
          "Manual retains its own positions when Transient markers are authored");
    check(OneShot::transientSlices(*merged, 100) == std::vector<std::size_t>{0, 4800, 9600, 14400, 19200},
          "the detected and authored positions coincide on a single slice");
    const std::array<std::size_t, 1> returnToAuto{14400};
    const auto toggled = OneShot::prepareSample(clicks, 1, 48000, manualOnly, returnToAuto);
    check(toggled && first(*toggled, 2, 0, 37) == .3f && first(*toggled, 2, 100, 37) == .03f,
          "returning a marker to automatic lets Sensitivity hide and recover it again");
    std::vector<float> repeated(336001, 0.f);
    for (std::size_t at = 4800; at < repeated.size(); at += 4800)
        repeated[at] = .9f;
    const std::array<std::size_t, 1> late{336000};
    const auto capped = OneShot::prepareSample(repeated, 1, 48000, {}, late);
    const auto maximum = capped ? OneShot::transientSlices(*capped, 100) : std::vector<std::size_t>{};
    check(maximum.size() == 64 && maximum.back() == late.front(),
          "an authored slice near the end takes precedence at the 64-slice cap");
}
// SC-482: Trigger and Gate for slices, and the fades measured against the
// slice (Mono, Poly) or against the whole region from the slice on (Thru).
// A DC sample of 1 in four regions of 1,024; Fade in and Fade out 2 ms (96
// samples): output k of a note is min(1, (k + 1) / 96) x min(1, left / 96),
// `left` the samples still to play before the note's end.
void sliceFades() {
    OneShot d;
    configure(d);
    check(d.publishSample(std::vector<float>(4096, 1.f), 1, 48000), "slice fade DC publishes");
    set(d, OneShot::Mode, 2);
    set(d, OneShot::Regions, 4);  // key 37 is the slice 1,024..2,048
    set(d, OneShot::FadeIn, 2);
    set(d, OneShot::FadeOut, 2);
    const auto heard = [](float x, double want) { return std::abs(x - want) < 1e-6; };
    const auto silentFrom = [](const std::vector<float> &x, std::size_t at) { return energy(x, at) == 0; };
    for (int playback = 0; playback < 3; ++playback) {
        set(d, OneShot::SlicePlayback, playback);
        // The note ends at the slice's end, or in Thru at the region's (4,096).
        const std::size_t length = playback == 2 ? std::size_t{3072} : std::size_t{1024};
        set(d, OneShot::Gate, 0);
        // Trigger: a note released early plays on, fading in at the slice's
        // start and out at its end.
        const auto trigger = render(d, 64, 4096, 37, 200);
        check(heard(trigger[47], .5) && heard(trigger[95], 1) && heard(trigger[700], 1),
              "Trigger: the fade in starts at the slice and a note-off is ignored");
        check(heard(trigger[length - 48], .5) && trigger[length - 1] > 0 && silentFrom(trigger, length),
              playback == 2 ? "Thru: the fade out ends at the region's end"
                            : "Mono, Poly: the fade out ends at the slice's end");
        check(playback != 2 || heard(trigger[1500], 1), "Thru plays on past the slice's end at full level");
        set(d, OneShot::Gate, 1);
        // Gate, held: as Trigger.
        const auto held = render(d, 64, 4096, 37);
        check(heard(held[47], .5) && heard(held[length - 48], .5) && silentFrom(held, length),
              "Gate, held: the same fades as Trigger");
        // Gate, released early: the fade out runs from the note-off.
        const std::size_t off = playback == 2 ? std::size_t{2000} : std::size_t{200};
        const auto released = render(d, 64, 4096, 37, static_cast<int>(off));
        check(heard(released[off - 1], 1) && heard(released[off + 47], .5) && released[off + 94] > 0 &&
                  silentFrom(released, off + 97),
              "Gate: an early note-off fades out over Fade out from the note-off");
    }
}
void liveDefaults() {
    struct Row {
        OneShot::Param param;
        double low, high, value;
        const char *unit;
    };
    const Row rows[] = {
        {OneShot::Mode, 0, 2, 0, ""},            {OneShot::Start, 0, 100, 0, "%"},
        {OneShot::Length, .01, 100, 100, "%"},   {OneShot::LoopOn, 0, 1, 1, ""},
        {OneShot::LoopLength, .01, 100, 100, "%"}, {OneShot::Fade, 0, 100, 0, "%"},
        {OneShot::Snap, 0, 1, 1, ""},            {OneShot::Voices, 1, 32, 6, ""},
        {OneShot::Retrigger, 0, 1, 1, ""},       {OneShot::Volume, -36, 36, -12, "dB"},
        {OneShot::Transpose, -48, 48, 0, "st"},  {OneShot::Detune, -50, 50, 0, "cents"},
        {OneShot::Attack, .1, 20000, .1, "ms"},  {OneShot::Decay, 1, 60000, 600, "ms"},
        {OneShot::Sustain, -70, 0, 0, "dB"},     {OneShot::Release, 1, 60000, 50, "ms"},
        {OneShot::FadeIn, 0, 2000, .1, "ms"},    {OneShot::FadeOut, 0, 2000, .1, "ms"},
        {OneShot::FilterOn, 0, 1, 1, ""},        {OneShot::FilterType, 0, 3, 0, ""},
        {OneShot::Slope, 0, 1, 1, ""},           {OneShot::Cutoff, 30, 22000, 22000, "Hz"},
        {OneShot::Resonance, 0, 125, 0, "%"},    {OneShot::LfoOn, 0, 1, 1, ""},
        {OneShot::LfoShape, 0, 5, 0, ""},        {OneShot::LfoRate, .01, 30, 1, "Hz"},
        {OneShot::LfoSync, 0, 1, 0, ""},         {OneShot::VelToVol, 0, 100, 35, "%"},
    };
    OneShot d;
    for (const auto &row : rows) {
        const auto *p = d.paramAt(row.param);
        const bool same = p != nullptr && p->minReal == row.low && p->maxReal == row.high &&
                          std::abs(p->defaultValue.real - row.value) < 1e-12 &&
                          p->unit == row.unit &&
                          std::abs(d.getParam(p->id).real - row.value) < 1e-12;
        check(same, (std::string("Live 12.4's range, unit and default: ") +
                     (p != nullptr ? p->id : std::string("?"))).c_str());
    }
}
// SC-482: a project saved before a control existed opens and plays the same.
// Today's state is the same CBOR with fewer values: those it lacks take their
// defaults, and the defaults play nothing new.
void legacyState() {
    OneShot d;
    configure(d);
    set(d, OneShot::Cutoff, 2000);
    set(d, OneShot::FilterOn, 1);
    set(d, OneShot::Resonance, 60);
    set(d, OneShot::LfoOn, 1);
    set(d, OneShot::LfoPitch, 3);
    set(d, OneShot::LfoRate, 7);
    check(d.publishSample(tone(8192), 1, 48000), "legacy-state sample publishes");
    const auto full = d.saveState("component");
    auto j = nlohmann::json::from_cbor(full);
    check(j.at("params").size() == static_cast<std::size_t>(OneShot::Count),
          "today's state holds every control");
    auto legacy = j;
    legacy["params"] = nlohmann::json::array();
    for (int i = 0; i < OneShot::kLegacyCount; ++i)
        legacy["params"].push_back(j["params"][static_cast<std::size_t>(i)]);
    OneShot opened;
    // A value the old state never held is set first: loading must reset it.
    set(opened, OneShot::FilterEnvAmount, 36);
    set(opened, OneShot::PitchEnvOn, 1);
    set(opened, OneShot::PitchEnvAmount, 12);
    check(opened.loadState("component", nlohmann::json::to_cbor(legacy)),
          "a state saved before SC-482 (41 controls) opens");
    bool defaults = true;
    for (int i = OneShot::kLegacyCount; i < OneShot::Count; ++i) {
        const auto *p = opened.paramAt(i);
        defaults &= opened.getParam(p->id).normalized == p->defaultValue.normalized;
    }
    check(defaults, "every control the old state lacks takes its default");
    check(render(opened, 64, 8192) == render(d, 64, 8192),
          "and the old state plays exactly what it played");
    auto tooMany = j;
    tooMany["params"].push_back(0.5);
    auto tooFew = legacy;
    tooFew["params"].erase(tooFew["params"].size() - 1);
    check(!opened.loadState("component", nlohmann::json::to_cbor(tooMany)) &&
              !opened.loadState("component", nlohmann::json::to_cbor(tooFew)),
          "a state with more controls than this build, or fewer than any build saved, is refused");
}
// SC-482: the filter envelope moves the cutoff and is its own: a 750 Hz tone
// under a 100 Hz 24 dB low-pass opens only as the envelope's attack lets it.
void filterEnvelope() {
    OneShot d;
    configure(d);
    check(d.publishSample(tone(), 1, 48000), "filter-envelope tone publishes");
    set(d, OneShot::FilterOn, 1);
    set(d, OneShot::Slope, 1);
    set(d, OneShot::Cutoff, 100);
    set(d, OneShot::FilterEnvSustain, 100);
    // The window 50..92 ms after note-on, against the open tone's.
    const auto window = [](const std::vector<float> &x) {
        return energy(std::vector<float>(x.begin() + 2400, x.begin() + 4400));
    };
    OneShot unfiltered;
    configure(unfiltered);
    unfiltered.publishSample(tone(), 1, 48000);
    const double reference = window(render(unfiltered, 64, 4400));
    const double closed = window(render(d, 64, 4400));
    set(d, OneShot::FilterEnvAmount, 48);  // four octaves: 1.6 kHz at the top
    set(d, OneShot::FilterEnvAttack, 20);
    const double fast = window(render(d, 64, 4400));
    set(d, OneShot::FilterEnvAttack, 1000);
    const double slow = window(render(d, 64, 4400));
    std::printf("METRIC filter envelope 50..92 ms: closed %.4g, 20 ms attack %.4g, 1 s attack "
                "%.4g, open %.4g\n", closed, fast, slow, reference);
    check(closed < reference * .01, "the closed filter holds the tone back");
    check(fast > reference * .5, "a 20 ms filter-envelope attack has opened the filter by 50 ms");
    check(slow < reference * .05, "a 1 s attack has not: the cutoff follows the envelope's attack");
    set(d, OneShot::FilterEnvAmount, -72);  // six octaves down: 344 Hz
    set(d, OneShot::Cutoff, 22000);
    set(d, OneShot::FilterEnvAttack, 20);
    check(window(render(d, 64, 4400)) < reference * .01, "a negative amount closes the filter");
    const auto blocks = render(d, 64, 4400);
    bool invariant = true;
    for (int size : {1, 33, 513, 4096})
        invariant &= render(d, size, 4400) == blocks;
    check(invariant, "the filter envelope is independent of the callback size");
}
// SC-482: the pitch envelope bends the pitch and falls back to the note's. On
// a ramp the output's step is the read increment: 2^(semitones / 12) / 8192.
void pitchEnvelope() {
    std::vector<float> ramp(8192);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 8192.f;
    OneShot d;
    configure(d);
    check(d.publishSample(ramp, 1, 48000), "pitch-envelope ramp publishes");
    set(d, OneShot::PitchEnvAmount, 12);
    set(d, OneShot::PitchEnvDecay, 10);
    set(d, OneShot::PitchEnvSustain, 0);
    const auto step = [](const std::vector<float> &x, std::size_t i) {
        return (x[i] - x[i - 1]) * 8192.;
    };
    const auto off = render(d, 64, 1200);
    check(std::abs(step(off, 100) - 1) < 1e-3, "with Pitch env off the amount bends nothing");
    set(d, OneShot::PitchEnvOn, 1);
    const auto bent = render(d, 64, 1200);
    // 0.1 ms attack (5 samples), then 480 samples of decay from +12 st to 0.
    const double expected = std::exp2(1. - 95. / 480.);
    std::printf("METRIC pitch envelope: step at 100 %.4f (about %.4f), at 1000 %.4f\n",
                step(bent, 100), expected, step(bent, 1000));
    check(step(bent, 8) > 1.9, "the note starts an octave up");
    check(std::abs(step(bent, 100) - expected) < .01, "and falls through the decay");
    check(std::abs(step(bent, 1000) - 1) < 1e-3, "to the held note's own pitch");
    set(d, OneShot::PitchEnvAmount, -12);
    check(step(render(d, 64, 1200), 8) < .55, "a negative amount starts it below");
}
// A sine at FFT bin k of a 4096-sample window (k * 11.71875 Hz at 48 kHz).
std::vector<float> binTone(int k, double amplitude = .4, std::size_t n = 20480) {
    std::vector<float> s(n);
    for (std::size_t i = 0; i < n; ++i)
        s[i] = static_cast<float>(amplitude * std::sin(2 * 3.141592653589793 * k *
                                                       static_cast<double>(i) / 4096.));
    return s;
}
// The steady window 4096..8191 of a render: the filter's transient is over.
std::vector<float> settled(const std::vector<float> &x) {
    return {x.begin() + 4096, x.begin() + 8192};
}
double peak(const std::vector<float> &x) {
    double m = 0;
    for (float v : x)
        m = std::max(m, static_cast<double>(std::abs(v)));
    return m;
}
// SC-482: the four types at both slopes, the circuits, Drive, and the
// cutoff's velocity and key amounts. Bins 25, 100 and 400 are two octaves apart.
void filterCircuits() {
    constexpr double fc = 100 * 48000. / 4096;  // bin 100: 1171.875 Hz
    const auto gain = [](OneShot &d, int k) {
        check(d.publishSample(binTone(k), 1, 48000), "filter tone publishes");
        return bin(settled(render(d, 64, 8192)), k) / .4;
    };
    {
        OneShot d;
        configure(d);
        set(d, OneShot::FilterOn, 1);
        set(d, OneShot::Cutoff, fc);
        const char *names[] = {"low-pass", "high-pass", "band-pass", "notch"};
        for (int slope = 0; slope < 2; ++slope) {
            set(d, OneShot::Slope, slope);
            const double stopband = slope ? .01 : .1;  // 2 octaves away: 24 or 12 dB an octave
            for (int type = 0; type < 4; ++type) {
                set(d, OneShot::FilterType, type);
                const double below = gain(d, 25), at = gain(d, 100), above = gain(d, 400);
                std::printf("METRIC filter %s %d dB: %.4f at fc/4, %.4f at fc, %.4f at 4 fc\n",
                            names[type], slope ? 24 : 12, below, at, above);
                bool ok = false;
                if (type == 0)
                    ok = below > .9 && above < stopband && above > stopband / 30;
                else if (type == 1)
                    ok = above > .9 && below < stopband && below > stopband / 30;
                else if (type == 2)
                    ok = at > (slope ? .45 : .65) && below < at * .5 && above < at * .5;
                else
                    ok = at < .02 && below > .8 && above > .8;
                check(ok, (std::string("the ") + names[type] + " response at its slope").c_str());
            }
        }
    }
    // Resonant and loud: each circuit but Clean clips its resonance. Quiet:
    // each is Clean's within 2 %, its saturation's slope being 1 at 0.
    OneShot d;
    configure(d);
    set(d, OneShot::FilterOn, 1);
    set(d, OneShot::Slope, 0);
    set(d, OneShot::Cutoff, fc);
    set(d, OneShot::Resonance, 125);
    const auto through = [&](int circuit, double amplitude) {
        set(d, OneShot::FilterCircuit, circuit);
        check(d.publishSample(binTone(100, amplitude), 1, 48000), "resonant tone publishes");
        return peak(settled(render(d, 64, 8192)));
    };
    const double loud = through(OneShot::Clean, .4), quiet = through(OneShot::Clean, .001);
    const char *circuits[] = {"Clean", "OSR", "MS2", "SMP", "PRD"};
    for (int c = OneShot::Osr; c <= OneShot::Prd; ++c) {
        const double clipped = through(c, .4), quietClipped = through(c, .001);
        std::printf("METRIC filter circuit %s at Q 10: peak %.4f (Clean %.4f); quiet %.6f (Clean %.6f)\n",
                    circuits[c], clipped, loud, quietClipped, quiet);
        check(std::isfinite(clipped) && clipped < loud * .9,
              (std::string(circuits[c]) + " clips a resonant, loud tone").c_str());
        check(std::abs(quietClipped - quiet) < quiet * .02,
              (std::string(circuits[c]) + " leaves a quiet tone as Clean does").c_str());
    }
    // Drive: the input's gain into the circuit's saturation, so harmonics.
    set(d, OneShot::Resonance, 0);
    set(d, OneShot::Cutoff, 22000);
    check(d.publishSample(binTone(100), 1, 48000), "drive tone publishes");
    const auto third = [&] {
        const auto x = settled(render(d, 64, 8192));
        return bin(x, 300) / bin(x, 100);
    };
    set(d, OneShot::FilterCircuit, OneShot::Ms2);
    const double plain = third();
    set(d, OneShot::Drive, 24);
    const double driven = third();
    std::printf("METRIC MS2 third harmonic: %.4f at 0 dB drive, %.4f at 24 dB\n", plain, driven);
    check(plain < .02 && driven > .1, "Drive pushes MS2 into its saturation");
    set(d, OneShot::FilterCircuit, OneShot::Clean);
    const auto clean = render(d, 64, 8192);
    set(d, OneShot::Drive, 0);
    check(clean == render(d, 64, 8192), "Clean takes no Drive");
    set(d, OneShot::FilterType, 3);
    set(d, OneShot::FilterCircuitBp, OneShot::Osr);
    const auto notch = render(d, 64, 8192);
    set(d, OneShot::Drive, 24);
    check(notch == render(d, 64, 8192), "the notch takes no Drive");
    set(d, OneShot::Drive, 0);
    set(d, OneShot::FilterType, 2);
    set(d, OneShot::FilterCircuit, OneShot::Ms2);
    set(d, OneShot::FilterCircuitBp, OneShot::Clean);
    const auto band = render(d, 64, 8192);
    set(d, OneShot::FilterCircuit, OneShot::Clean);
    check(band == render(d, 64, 8192), "band-pass reads its own chooser, not the LP/HP one");
    // Key: a note an octave up with Filter < Key at 100 % moves the cutoff an
    // octave with it, so its (doubled) tone is filtered as the root's was.
    {
        OneShot k;
        configure(k);
        set(k, OneShot::FilterOn, 1);
        set(k, OneShot::Cutoff, fc);
        check(k.publishSample(binTone(200), 1, 48000), "key-tracking tone publishes");
        const double root = bin(settled(render(k, 64, 8192, 60)), 200);
        const double fixedUp = bin(settled(render(k, 64, 8192, 72)), 400);
        set(k, OneShot::FilterKey, 100);
        const double trackedUp = bin(settled(render(k, 64, 8192, 72)), 400);
        const double trackedRoot = bin(settled(render(k, 64, 8192, 60)), 200);
        std::printf("METRIC Filter < Key: root %.4f, octave up fixed %.4f, tracked %.4f\n", root,
                    fixedUp, trackedUp);
        check(trackedRoot == root, "key tracking leaves the root note's cutoff alone");
        check(fixedUp < root * .5 && std::abs(trackedUp / root - 1) < .1,
              "and moves the cutoff with the note's pitch");
    }
    // Velocity: Filter < Vel at 100 % opens the cutoff four octaves at full velocity.
    {
        OneShot v;
        configure(v);
        set(v, OneShot::VelToVol, 0);
        set(v, OneShot::FilterOn, 1);
        set(v, OneShot::Cutoff, 25 * 48000. / 4096);
        check(v.publishSample(binTone(100), 1, 48000), "velocity tone publishes");
        const double still = bin(settled(render(v, 64, 8192, 60, -1, 1)), 100);
        set(v, OneShot::FilterVel, 100);
        const double hard = bin(settled(render(v, 64, 8192, 60, -1, 1)), 100);
        const double soft = bin(settled(render(v, 64, 8192, 60, -1, .25)), 100);
        std::printf("METRIC Filter < Vel: off %.4f, full velocity %.4f, quarter %.4f\n", still / .4,
                    hard / .4, soft / .4);
        check(still / .4 < .1 && hard / .4 > .8 && soft / .4 < .2,
              "velocity opens the cutoff by the amount, the harder the note the more");
    }
}
// SC-482: Morph. Each stop renders exactly what its Filter type renders (the
// stops run low, band, high, notch, low; the types low, high, band, notch);
// at 12 dB a point between two stops is the straight blend of their outputs
// (one stage, whose state the weights do not touch); a state saved before
// Morph existed opens with it off.
void filterMorph() {
    std::vector<float> noise(8192);
    std::uint32_t seed = 1;
    for (auto &x : noise) {
        seed = 1664525u * seed + 1013904223u;
        x = static_cast<float>(static_cast<double>(seed) / 4294967296. - .5);
    }
    OneShot d;
    configure(d);
    check(d.publishSample(noise, 1, 48000), "morph noise publishes");
    set(d, OneShot::FilterOn, 1);
    set(d, OneShot::Cutoff, 1000);
    set(d, OneShot::Resonance, 60);
    const auto typed = [&](int type) {
        set(d, OneShot::FilterMorphOn, 0);
        set(d, OneShot::FilterType, type);
        return render(d, 64, 4096);
    };
    const auto morphed = [&](double amount) {
        set(d, OneShot::FilterMorphOn, 1);
        set(d, OneShot::FilterMorph, amount);
        return render(d, 64, 4096);
    };
    const std::array<int, 4> typeAtStop{0, 2, 1, 3};
    bool stops = true;
    for (int slope = 0; slope < 2; ++slope) {
        set(d, OneShot::Slope, slope);
        for (std::size_t k = 0; k < typeAtStop.size(); ++k)
            stops &= morphed(25. * static_cast<double>(k)) == typed(typeAtStop[k]);
        stops &= morphed(100) == typed(0);
    }
    check(stops, "each Morph stop plays its filter type exactly, at both slopes; 100 % is low-pass again");
    set(d, OneShot::Slope, 0);
    const auto low = typed(0), high = typed(1), band = typed(2), notch = typed(3);
    const auto blend = [](const std::vector<float> &a, const std::vector<float> &b,
                          const std::vector<float> &got, double t) {
        double worst = 0;
        for (std::size_t i = 0; i < got.size(); ++i)
            worst = std::max(worst, std::abs(got[i] - ((1 - t) * a[i] + t * b[i])));
        return worst < 1e-5;
    };
    check(blend(low, band, morphed(12.5), .5) && blend(band, high, morphed(40), .6) &&
              blend(notch, low, morphed(87.5), .5),
          "between two stops Morph blends their outputs straight");
    // The band-pass/notch chooser, not the low/high-pass one, and Drive.
    const auto clean = morphed(30);
    set(d, OneShot::FilterCircuit, OneShot::Ms2);
    const bool ownChooser = morphed(30) == clean;
    set(d, OneShot::FilterCircuitBp, OneShot::Osr);
    const auto osr = morphed(30);
    set(d, OneShot::Drive, 24);
    check(ownChooser && osr != clean && morphed(30) != osr,
          "Morph takes the band-pass/notch circuit chooser and Drive");
    auto j = nlohmann::json::from_cbor(d.saveState("component"));
    for (int k = OneShot::FilterMorphOn; k < OneShot::Count; ++k)
        j["params"].erase(j["params"].size() - 1);
    OneShot opened;
    set(opened, OneShot::FilterMorphOn, 1);
    check(opened.loadState("component", nlohmann::json::to_cbor(j)) &&
              opened.getParam("filter_morph_on").real == 0 && opened.getParam("filter_morph").real == 0,
          "a state saved before Morph opens with Morph off");
}
// SC-482: the amp envelope's Loop chooser. A 0.5 sample under a 10 ms attack
// (480 samples), a 10 ms decay to -20 dB (0.1, so 0.05 out) and Loop time 5 ms
// (240 samples): the output is half the envelope, so it shows each stage.
// One note at frame 0, held unless `off` names a note-off frame; `transport`
// is handed to every block (OneShot reads the song position at note-on only).
std::vector<float> ampLoopNote(OneShot &d, int count, int off = -1,
                               const engine::TransportInfo *transport = nullptr) {
    d.release();
    d.prepare(48000, 64);
    std::vector<float> out(static_cast<std::size_t>(count));
    std::array<float, 64> l{}, r{};
    float *ptrs[]{l.data(), r.data()};
    for (int at = 0; at < count; at += 64) {
        engine::Event events[2]{};
        int size = 0;
        if (at == 0)
            events[size++] = {0, engine::EventType::NoteOn, 0, 60, 1, 0, 1};
        if (off >= at && off < at + 64)
            events[size++] = {off - at, engine::EventType::NoteOff, 0, 60, 1, 0, 0};
        engine::NodeIo io{};
        io.out = ptrs;
        io.channels = 2;
        io.frames = std::min(64, count - at);
        io.events = {events, size};
        io.transport = transport;
        allocations = 0;
        audit = true;
        d.process(io);
        audit = false;
        if (allocations) {
            ++failures;
            std::printf("FAIL process allocated %u\n", allocations);
        }
        std::copy_n(l.begin(), io.frames, out.begin() + at);
    }
    return out;
}
void ampEnvelopeLoop() {
    OneShot d;
    configure(d);
    check(d.publishSample(std::vector<float>(32768, .5f), 1, 48000), "envelope-loop sample publishes");
    set(d, OneShot::Attack, 10);
    set(d, OneShot::Decay, 10);
    set(d, OneShot::Sustain, -20);
    set(d, OneShot::AmpLoopTime, 5);
    set(d, OneShot::AmpRepeat, .25);  // 6,000 samples at 120 BPM
    const auto lowest = [](const std::vector<float> &x, std::size_t a, std::size_t b) {
        return *std::min_element(x.begin() + static_cast<std::ptrdiff_t>(a),
                                 x.begin() + static_cast<std::ptrdiff_t>(b));
    };
    const auto highest = [](const std::vector<float> &x, std::size_t a, std::size_t b) {
        return *std::max_element(x.begin() + static_cast<std::ptrdiff_t>(a),
                                 x.begin() + static_cast<std::ptrdiff_t>(b));
    };
    const auto matchesLevel = [](float x, double want) { return std::abs(x - want) < 1e-4; };
    const auto none = ampLoopNote(d, 13000);
    check(matchesLevel(none[2000], .05) && matchesLevel(none[12900], .05) && lowest(none, 1000, 13000) > .0499,
          "None: a held note stays at the sustain level, as before");
    check(ampLoopNote(d, 1000, 200)[600] == 0, "None: note-off releases it");

    set(d, OneShot::AmpLoopMode, OneShot::LoopTrigger);
    const auto trigger = ampLoopNote(d, 2000, 200);
    check(trigger[600] > .05 && trigger[900] > .05,
          "Trigger: a note let go in its attack plays on through attack and decay");
    check(trigger[1100] == 0 && ampLoopNote(d, 2000)[1100] == 0 && !d.sounding(),
          "Trigger: at the decay's end it releases, held or not, and the voice ends");

    set(d, OneShot::AmpLoopMode, OneShot::LoopLoop);
    const auto looped = ampLoopNote(d, 6000);
    std::printf("METRIC Loop: %.4f at 1100, %.6f lowest 1150..1250, %.4f highest 1500..1800\n",
                looped[1100], lowest(looped, 1150, 1250), highest(looped, 1500, 1800));
    check(matchesLevel(looped[900], none[900]) && looped[1100] < .05 && looped[1100] > 0,
          "Loop: the same attack and decay, then the return to 0 over Loop time");
    check(lowest(looped, 1150, 1250) < 2e-3 && highest(looped, 1500, 1800) > .499,
          "Loop: from 0 the attack starts again, up to full level");
    // Each cycle is the same arithmetic, so the samples where the return
    // reaches 0 are equally spaced: 240 + 480 + 480 samples, give or take the
    // one each segment's last step may add.
    std::vector<std::size_t> zeros;
    for (std::size_t i = 1000; i < looped.size(); ++i)
        if (looped[i] == 0 && looped[i - 1] != 0)
            zeros.push_back(i);
    std::printf("METRIC Loop zeros:");
    for (auto z : zeros)
        std::printf(" %zu", z);
    std::printf("\n");
    bool periodic = zeros.size() == 4;
    for (std::size_t k = 1; periodic && k < zeros.size(); ++k)
        periodic = zeros[k] - zeros[k - 1] == zeros[1] - zeros[0] && zeros[k] - zeros[k - 1] >= 1200 &&
                   zeros[k] - zeros[k - 1] <= 1204;
    check(periodic, "Loop: the cycle repeats while the note is held");
    check(ampLoopNote(d, 1500, 600)[1300] == 0, "Loop: a released note does not loop");

    set(d, OneShot::AmpLoopMode, OneShot::LoopBeat);
    const auto beat = ampLoopNote(d, 13000);
    std::printf("METRIC Beat: %.4f at 5990, %.6f lowest 6200..6260, %.4f highest 6600..6800\n",
                beat[5990], lowest(beat, 6200, 6260), highest(beat, 6600, 6800));
    check(matchesLevel(beat[3230], .05) && matchesLevel(beat[5990], .05), "Beat: the sustain holds until Repeat");
    check(lowest(beat, 6200, 6260) < 2e-3 && highest(beat, 6600, 6800) > .499 &&
              lowest(beat, 12200, 12260) < 2e-3,
          "Beat: every Repeat from note-on the envelope returns to 0 and starts again");

    // Sync: the song an eighth of a quarter note in, so the grid of a quarter
    // of a quarter note is next crossed 3,000 samples after note-on.
    engine::TransportInfo song;
    song.playing = true;
    song.bpm = 120;
    song.ticksInQuarter = textproj::kPPQ / 8;
    set(d, OneShot::AmpLoopMode, OneShot::LoopSync);
    const auto synced = ampLoopNote(d, 13000, -1, &song);
    check(lowest(synced, 3200, 3260) < 2e-3 && lowest(synced, 9200, 9260) < 2e-3 &&
              matchesLevel(synced[8990], .05),
          "Sync: restarts on the song's grid of Repeat, not counted from note-on");
    song.playing = false;
    const auto stopped = ampLoopNote(d, 13000, -1, &song);
    check(matchesLevel(stopped[3230], .05) && lowest(stopped, 6200, 6260) < 2e-3,
          "Sync with the transport stopped counts from note-on, as Beat");
    set(d, OneShot::AmpLoopMode, OneShot::LoopNone);

    // Outside Classic the chooser does nothing (One-Shot plays its fades).
    set(d, OneShot::Mode, 1);
    const auto oneShotPlain = ampLoopNote(d, 4000);
    set(d, OneShot::AmpLoopMode, OneShot::LoopLoop);
    check(ampLoopNote(d, 4000) == oneShotPlain, "the loop chooser is Classic's alone");
    set(d, OneShot::Mode, 0);

    // A state saved before these three controls existed (69 values) opens
    // with None and plays as it did.
    set(d, OneShot::AmpLoopMode, OneShot::LoopNone);
    const auto saved = d.saveState("component");
    auto j = nlohmann::json::from_cbor(saved);
    for (int k = OneShot::AmpLoopMode; k < OneShot::Count; ++k)
        j["params"].erase(j["params"].size() - 1);
    OneShot opened;
    set(opened, OneShot::AmpLoopMode, OneShot::LoopBeat);
    set(opened, OneShot::AmpRepeat, 4);
    check(opened.loadState("component", nlohmann::json::to_cbor(j)) &&
              opened.getParam("amp_loop").real == 0 &&
              std::abs(opened.getParam("amp_repeat").real - 1) < 1e-9 &&
              std::abs(opened.getParam("amp_loop_time").real - 100) < 1e-9,
          "a state saved before the amp envelope loop opens with None and the defaults");
    check(ampLoopNote(opened, 13000) == none, "and plays what it played");
}
// SC-482: the filter and pitch envelopes' own Loop choosers. The pitch
// envelope (+12 st at full level, 10 ms attack and decay to 50 %, Loop time
// 5 ms) read on a ramp: the output's slope is the read increment, 2^level.
void modEnvelopeLoops() {
    std::vector<float> ramp(65536);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 65536.f;
    OneShot d;
    configure(d);
    check(d.publishSample(ramp, 1, 48000), "envelope-loop ramp publishes");
    set(d, OneShot::PitchEnvOn, 1);
    set(d, OneShot::PitchEnvAmount, 12);
    set(d, OneShot::PitchEnvAttack, 10);
    set(d, OneShot::PitchEnvDecay, 10);
    set(d, OneShot::PitchEnvSustain, 50);
    set(d, OneShot::PitchEnvLoopTime, 5);
    set(d, OneShot::PitchEnvRepeat, .25);
    const auto slope = [](const std::vector<float> &x, std::size_t i) {
        return (static_cast<double>(x[i + 1]) - x[i]) * 65536.;
    };
    const auto lowest = [&](const std::vector<float> &x, std::size_t a, std::size_t b) {
        double low = 1e9;
        for (std::size_t i = a; i < b; ++i)
            low = std::min(low, slope(x, i));
        return low;
    };
    const auto highest = [&](const std::vector<float> &x, std::size_t a, std::size_t b) {
        double high = -1e9;
        for (std::size_t i = a; i < b; ++i)
            high = std::max(high, slope(x, i));
        return high;
    };
    const auto none = ampLoopNote(d, 7000);
    check(std::abs(slope(none, 2000) - std::sqrt(2.)) < 1e-2 && std::abs(slope(none, 6500) - std::sqrt(2.)) < 1e-2,
          "None: the held pitch envelope stays at its sustain, as before");
    set(d, OneShot::PitchEnvLoopMode, OneShot::LoopLoop);
    const auto looped = ampLoopNote(d, 7000);
    std::printf("METRIC pitch env Loop: slope %.4f lowest 1150..1250, %.4f highest 1550..1800\n",
                lowest(looped, 1150, 1250), highest(looped, 1550, 1800));
    check(std::abs(slope(looped, 900) - slope(none, 900)) < 1e-2 && lowest(looped, 1150, 1250) < 1.01 &&
              highest(looped, 1550, 1800) > 1.99,
          "Loop: at the decay's end the pitch envelope returns to 0 and rises again");
    set(d, OneShot::PitchEnvLoopMode, OneShot::LoopTrigger);
    const auto trigger = ampLoopNote(d, 7000);
    check(std::abs(slope(trigger, 900) - slope(none, 900)) < 1e-2 && std::abs(slope(trigger, 4000) - 1) < 1e-2,
          "Trigger: the held pitch envelope releases (50 ms) by itself at its decay's end");
    set(d, OneShot::PitchEnvLoopMode, OneShot::LoopBeat);
    const auto beat = ampLoopNote(d, 7000);
    check(std::abs(slope(beat, 5900) - std::sqrt(2.)) < 1e-2 && lowest(beat, 6200, 6260) < 1.01 &&
              highest(beat, 6600, 6800) > 1.99,
          "Beat: every Repeat from note-on the pitch envelope restarts");
    engine::TransportInfo song;
    song.playing = true;
    song.bpm = 120;
    song.ticksInQuarter = textproj::kPPQ / 8;
    set(d, OneShot::PitchEnvLoopMode, OneShot::LoopSync);
    const auto synced = ampLoopNote(d, 7000, -1, &song);
    check(lowest(synced, 3200, 3260) < 1.01 && std::abs(slope(synced, 5900) - std::sqrt(2.)) < 1e-2,
          "Sync: the pitch envelope restarts on the song's grid");
    set(d, OneShot::PitchEnvLoopMode, OneShot::LoopNone);
    check(ampLoopNote(d, 7000) == none, "back to None, the same render");

    // The filter envelope's chooser moves the cutoff the same way: a 750 Hz
    // tone under a 200 Hz low-pass opened 48 st by the envelope: the same
    // until its decay ends, then Loop's return closes it.
    OneShot f;
    configure(f);
    check(f.publishSample(tone(8192), 1, 48000), "filter-loop tone publishes");
    set(f, OneShot::FilterOn, 1);
    set(f, OneShot::Cutoff, 200);
    set(f, OneShot::FilterEnvAmount, 48);
    set(f, OneShot::FilterEnvAttack, 10);
    set(f, OneShot::FilterEnvDecay, 10);
    set(f, OneShot::FilterEnvSustain, 50);
    set(f, OneShot::FilterEnvLoopTime, 5);
    const auto open = render(f, 64, 4096);
    set(f, OneShot::FilterEnvLoopMode, OneShot::LoopLoop);
    const auto cycling = render(f, 64, 4096);
    const std::vector<float> openHead(open.begin(), open.begin() + 950),
        cyclingHead(cycling.begin(), cycling.begin() + 950);
    const std::vector<float> openTail(open.begin() + 1100, open.begin() + 1250),
        cyclingTail(cycling.begin() + 1100, cycling.begin() + 1250);
    const double steadyOpen = energy(openTail), steadyCycling = energy(cyclingTail);
    std::printf("METRIC filter env Loop: energy 1100..1250 %.6f open, %.6f looped\n", steadyOpen, steadyCycling);
    check(openHead == cyclingHead && steadyCycling < steadyOpen * .5,
          "the filter envelope's Loop: the same attack and decay, then the cutoff closes as it returns");

    // A state saved before these six controls (74 values) opens with None.
    auto j = nlohmann::json::from_cbor(d.saveState("component"));
    for (int k = OneShot::FilterEnvLoopMode; k < OneShot::Count; ++k)
        j["params"].erase(j["params"].size() - 1);
    OneShot opened;
    set(opened, OneShot::PitchEnvLoopMode, OneShot::LoopLoop);
    set(opened, OneShot::FilterEnvLoopMode, OneShot::LoopBeat);
    check(opened.loadState("component", nlohmann::json::to_cbor(j)) &&
              opened.getParam("pe_loop").real == 0 && opened.getParam("fe_loop").real == 0 &&
              ampLoopNote(opened, 7000) == none,
          "a state saved before the envelope loops opens with None and plays the same");
}
// SC-482: the loop crossfade's curve and Classic's Start inside the region.
void loopFadeAndRegionStart() {
    OneShot d;
    configure(d);
    // A constant 0.5 looped whole with Fade 100 %: the crossfade runs over the
    // second half (frames 512..1024) and is half-way at 768, where the two
    // weights sum to sqrt 2 under constant power and to 1 when linear.
    check(d.publishSample(std::vector<float>(1024, .5f), 1, 48000), "loop-fade sample publishes");
    set(d, OneShot::LoopOn, 1);
    set(d, OneShot::Fade, 100);
    const auto power = render(d, 64, 1024);
    set(d, OneShot::LoopFadePower, 0);
    const auto linear = render(d, 64, 1024);
    std::printf("METRIC loop fade mid-point: constant power %.6f, linear %.6f\n", power[768], linear[768]);
    check(std::abs(power[768] - .5 * std::sqrt(2.)) < 1e-4 && std::abs(linear[768] - .5) < 1e-6 &&
              power[300] == linear[300],
          "the loop crossfade is constant power (the default) or linear, and only the fade differs");
    set(d, OneShot::LoopFadePower, 1);
    set(d, OneShot::Fade, 0);
    set(d, OneShot::LoopOn, 0);
    // Start in region: a 1,000-frame ramp (frame i holds i / 1000), the flags
    // at frames 100 and 900; Start in region 25 % and Length 50 % play frames
    // 300 to 700 of it.
    std::vector<float> ramp(1000);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 1000.f;
    check(d.publishSample(ramp, 1, 48000), "region ramp publishes");
    set(d, OneShot::Start, 10);
    set(d, OneShot::End, 90);
    const auto flags = render(d, 64, 1024);
    check(std::abs(flags[10] - .11) < 1e-6 && flags[801] == 0,
          "at 0 % a note plays the flagged region, as before");
    set(d, OneShot::RegionStart, 25);
    set(d, OneShot::Length, 50);
    const auto inside = render(d, 64, 1024);
    check(std::abs(inside[10] - .31) < 1e-6 && std::abs(inside[399] - .699) < 1e-6 && inside[401] == 0,
          "Start in region and Length play frames 300 to 700 of the flagged 100 to 900");
    set(d, OneShot::Length, 100);
    const auto toEnd = render(d, 64, 1024);
    check(std::abs(toEnd[599] - .899) < 1e-6 && toEnd[601] == 0, "Length past the End flag stops at it");
    set(d, OneShot::Mode, 1);
    check(std::abs(render(d, 64, 1024)[10] - .11) < 1e-6, "Start in region is Classic's alone");
}
// SC-482, the parity list's test for its One-Shot row ("a fixed region once
// with one voice and without Classic's Loop, Length or Voices settings"):
// Classic's three set against it, One-Shot plays the flagged region once to
// its end and stops, and a second note replaces the first. Classic with the
// same settings is the contrast: Length cuts it, and two notes sound together.
void oneShotRegion() {
    std::vector<float> ramp(1000);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float>(i) / 1000.f;
    OneShot d;
    configure(d);
    set(d, OneShot::Sustain, 0);  // 0 dB: Classic's envelope holds full level
    check(d.publishSample(ramp, 1, 48000), "One-Shot ramp publishes");
    set(d, OneShot::Length, 25);
    set(d, OneShot::LoopOn, 1);
    set(d, OneShot::LoopLength, 50);
    set(d, OneShot::Voices, 8);
    const auto classicCut = render(d, 64, 1024);
    check(std::abs(classicCut[200] - .2) < 1e-6 && classicCut[300] != 0,
          "Classic: Loop on keeps a held note in the quarter Length leaves");
    set(d, OneShot::Mode, 1);
    const auto once = render(d, 64, 1100);
    bool silentAfter = true;
    for (std::size_t i = 1000; i < once.size(); ++i)
        silentAfter = silentAfter && once[i] == 0;
    check(std::abs(once[900] - .9) < 1e-6 && std::abs(once[999] - .999) < 1e-6 && silentAfter &&
              !d.sounding(),
          "One-Shot: Length and Loop are not its own: the whole region plays once and stops");
    const auto replaced = playNotes(d, 700, {{0, 60}, {500, 72}});
    // Key 72 reads at twice the rate: 100 samples after its note-on, frame 200.
    check(std::abs(replaced[600] - .2) < 1e-6, "One-Shot: one voice, the second note replaces the first");
    set(d, OneShot::Mode, 0);
    set(d, OneShot::Length, 100);
    set(d, OneShot::LoopOn, 0);
    const auto together = playNotes(d, 700, {{0, 60}, {500, 72}});
    check(std::abs(together[600] - .8) < 1e-6, "Classic with Voices 8: both notes sound (.6 + .2)");
}
// SC-482: pitch locked to song tempo in Re-Pitch, including a boundary
// inside a real-time render call and the original unwarped parameter vector.
void rePitchWarp() {
    constexpr int sourceFrames = 1200;
    constexpr int renderFrames = 6400;
    OneShot d;
    configure(d);
    set(d, OneShot::Mode, 1);
    std::vector<float> ramp(sourceFrames);
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = .25f + static_cast<float>(i) / 4096.f;
    check(d.publishSample(ramp, 1, 48000), "Re-Pitch ramp publishes");
    const auto play = [&](double bpm, int block, std::uint16_t key = 60, bool tempoChange = false) {
        d.release();
        d.prepare(48000, block);
        std::vector<float> left(renderFrames), right(renderFrames);
        engine::Transport clock;
        clock.play();
        engine::TransportInfo transport{.playing=true, .bpm=bpm};
        if (tempoChange) {
            transport.deviceClock = &clock;
            transport.devicePosition = [](const void*, std::int64_t sample) noexcept {
                engine::DeviceTransport position;
                position.playing = true;
                position.bpm = sample < 512 ? 120. : 240.;
                if (sample < 512)
                    position.nextChange = 512;
                return position;
            };
        }
        const engine::Event note{0, engine::EventType::NoteOn, 0, key, 1, 0, 1};
        bool noAllocation = true;
        for (int frame = 0; frame < renderFrames; frame += block) {
            float *out[]{left.data() + frame, right.data() + frame};
            engine::NodeIo io{};
            io.out = out;
            io.channels = 2;
            io.frames = std::min(block, renderFrames - frame);
            io.transport = &transport;
            if (frame == 0)
                io.events = {&note, 1};
            allocations = 0;
            audit = true;
            d.process(io);
            audit = false;
            noAllocation = noAllocation && allocations == 0;
            clock.advance(io.frames);
        }
        check(noAllocation, "Re-Pitch performs no callback allocation");
        return left;
    };
    const auto oldControls = d.saveState("component");
    const auto legacy = play(120, 257);
    check(play(240, 257) == legacy && play(120, 257, 72) != legacy,
          "Warp Off keeps pitch key-dependent and tempo-independent");
    set(d, OneShot::WarpMode, 1);
    const auto normal = play(120, 257);
    const auto fast = play(240, 257);
    check(normal == legacy && normal == play(120, 257, 72),
          "Re-Pitch at source tempo runs at unity and locks note transposition");
    check(fast[200] == ramp[400] && fast[599] == ramp[1198] && fast[600] == 0,
          "Doubling song tempo doubles source read rate and halves duration");
    set(d, OneShot::Transpose, 12);
    set(d, OneShot::Detune, 30);
    check(fast == play(240, 127, 72), "Independent transposition and block size leave Re-Pitch unchanged");
    set(d, OneShot::Transpose, 0);
    set(d, OneShot::Detune, 0);

    const auto dynamic = play(120, 700, 60, true);
    check(dynamic == play(120, 257, 60, true) && dynamic[511] == ramp[511] &&
              dynamic[512] == ramp[512] && dynamic[513] == ramp[514],
          "Exact clock tempo change updates the running voice at frame 512 across block partitions");

    set(d, OneShot::WarpBeats, .125);
    const auto fitted = play(120, 257);
    check(fitted[2999] > 0 && fitted[3000] == 0, "Warp as an eighth of a quarter fits 3000 frames at 120 BPM");
    set(d, OneShot::WarpDuration, 0);
    const auto half = play(120, 257);
    check(half[1499] > 0 && half[1500] == 0, "Half shrinks the fit to 1500 frames");
    set(d, OneShot::WarpDuration, 2);
    const auto twice = play(120, 257);
    check(twice[5999] > 0 && twice[6000] == 0, "Double expands the fit to 6000 frames");

    auto old = nlohmann::json::from_cbor(oldControls);
    auto &params = old.at("params");
    params.erase(params.begin() + OneShot::WarpMode, params.end());
    check(d.loadState("component", nlohmann::json::to_cbor(old)) && play(120, 257) == legacy,
          "Saved pre-Warp controls restore default Off and sample-identical playback");
    set(d, OneShot::Mode, 0);
    set(d, OneShot::LoopOn, 1);
    set(d, OneShot::LoopLength, 50);
    const auto hardLoop = play(120, 257);
    set(d, OneShot::Fade, 50);
    check(play(120, 257) != hardLoop, "Unwarped loop applies its crossfade");
    set(d, OneShot::WarpMode, 1);
    check(play(120, 257) == hardLoop, "Warp suppresses the crossfade without changing the saved setting");
    set(d, OneShot::Mode, 2);
    set(d, OneShot::SliceBy, 1);
    set(d, OneShot::BeatDivision, .25);
    set(d, OneShot::WarpBeats, 1);
    const auto beatSlice = play(120, 257, 37);
    check(beatSlice[100] > ramp[300] && beatSlice[5999] > 0 && beatSlice[6000] == 0,
          "A beat slice uses the fitted sample grid and plays its selected quarter-note subdivision");
    set(d, OneShot::Mode, 1);
    set(d, OneShot::WarpBeats, 0);
    check(d.publishSample(tone(12000), 1, 48000), "Re-Pitch spectral fixture publishes");
    const auto unison = steady(play(120, 257));
    const auto up = steady(play(240, 257));
    check(std::abs(bin(unison, 64) - .4) < 1e-6 && std::abs(bin(up, 128) - .4) < 1e-6,
          "Re-Pitch turns a 750 Hz source into 1500 Hz when song tempo doubles");
}

// SC-482, the parity list's tests for rows OneShot already plays: Sample gain
// apart from Volume in every mode; Transpose and Detune as frequency ratios;
// Retrigger on and off on one key; the voice limit stealing the oldest; Snap
// reading the left channel's zero crossings for start, end and loop, in
// Classic and in One-Shot.
void soundControls() {
    {
        OneShot d;
        configure(d);
        check(d.publishSample(std::vector<float>(32768, .5f), 1, 48000), "gain sample publishes");
        bool apart = true;
        for (int mode = 0; mode < 3; ++mode) {
            set(d, OneShot::Mode, mode);
            const int key = mode == 2 ? 36 : 60;
            const auto at = [&](double gain, double volume) {
                set(d, OneShot::Gain, gain);
                set(d, OneShot::Volume, volume);
                return static_cast<double>(render(d, 64, 256, key)[100]);
            };
            const double unity = at(0, 0), gained = at(-6, 0), louder = at(0, 12), both = at(-6, 12);
            apart &= std::abs(unity - .5) < 1e-6 && std::abs(gained / unity - std::pow(10., -6. / 20)) < 1e-5 &&
                     std::abs(louder / unity - std::pow(10., 12. / 20)) < 1e-5 &&
                     std::abs(both / unity - std::pow(10., 6. / 20)) < 1e-5;
        }
        check(apart, "Sample gain and Volume each scale the output by their own dB, in all three modes");
    }
    {
        // On a ramp the output's slope is the read increment, 2^(cents / 1200).
        std::vector<float> ramp(65536);
        for (std::size_t i = 0; i < ramp.size(); ++i)
            ramp[i] = static_cast<float>(i) / 65536.f;
        OneShot d;
        configure(d);
        check(d.publishSample(ramp, 1, 48000), "pitch ramp publishes");
        const auto increment = [&] {
            const auto x = render(d, 64, 2048);
            return (static_cast<double>(x[1500]) - x[500]) / 1000. * 65536.;
        };
        const auto ratio = [&](int index, double value) {
            set(d, index, value);
            const double got = increment();
            set(d, index, 0);
            return got;
        };
        const double down = ratio(OneShot::Transpose, -48), up = ratio(OneShot::Transpose, 12),
                     top = ratio(OneShot::Transpose, 48), cents = ratio(OneShot::Detune, 50);
        std::printf("METRIC Transpose -48 %.6f, +12 %.6f, +48 %.6f; Detune +50 %.6f\n", down, up, top, cents);
        check(std::abs(down / (1. / 16) - 1) < 1e-3 && std::abs(up / 2 - 1) < 1e-4 && std::abs(top / 16 - 1) < 1e-4,
              "Transpose -48, +12 and +48 semitones play at 1/16, 2 and 16 times the rate");
        check(std::abs(cents / std::exp2(.5 / 12) - 1) < 1e-4, "Detune +50 cents plays a quarter-tone higher");

        // The voice limit: C3, C4 and C5 (increments 1, 2 and 4) at 0, 500 and
        // 1,000; with two voices the third note takes the oldest's.
        const auto slope = [](const std::vector<float> &x, std::size_t i) {
            return (static_cast<double>(x[i + 1]) - x[i]) * 65536.;
        };
        set(d, OneShot::Voices, 2);
        const auto two = playNotes(d, 2048, {{0, 60}, {500, 72}, {1000, 84}});
        set(d, OneShot::Voices, 3);
        const auto three = playNotes(d, 2048, {{0, 60}, {500, 72}, {1000, 84}});
        check(std::abs(slope(two, 800) - 3) < 1e-2 && std::abs(slope(two, 1500) - 6) < 1e-2 &&
                  std::abs(slope(three, 1500) - 7) < 1e-2,
              "past the voice limit a new note replaces the oldest; under it every note sounds");
    }
    {
        // Retrigger: the same key twice on a 0.5 sample, two voices free.
        OneShot d;
        configure(d);
        check(d.publishSample(std::vector<float>(32768, .5f), 1, 48000), "retrigger sample publishes");
        const auto on = playNotes(d, 2048, {{0, 60}, {1000, 60}});
        set(d, OneShot::Retrigger, 0);
        const auto off = playNotes(d, 2048, {{0, 60}, {1000, 60}});
        check(std::abs(on[1500] - .5) < 1e-6 && std::abs(off[1500] - 1) < 1e-6 && std::abs(off[900] - .5) < 1e-6,
              "Retrigger on restarts a playing key; off, its repeats overlap");
    }
    {
        // Snap: the left channel crosses zero at 300, 520 and 700 and its
        // level names the frame (0.1 + frame / 2000); the right crosses at
        // 200, 510 and 650, which Snap must not read.
        std::vector<float> stereo(2000);
        for (std::size_t i = 0; i < 1000; ++i) {
            const bool up = (i >= 300 && i < 520) || i >= 700;
            stereo[2 * i] = static_cast<float>((up ? 1 : -1) * (.1 + static_cast<double>(i) / 2000));
            const bool rightUp = (i >= 200 && i < 510) || i >= 650;
            stereo[2 * i + 1] = rightUp ? .3f : -.3f;
        }
        OneShot d;
        configure(d);
        check(d.publishSample(stereo, 2, 48000), "snap sample publishes");
        set(d, OneShot::Snap, 1);
        set(d, OneShot::Start, 25);  // frame 250, snapped to 300
        set(d, OneShot::End, 60);    // frame 600, snapped to 700
        const auto level = [](std::size_t frame, bool up) {
            return (up ? 1 : -1) * (.1 + static_cast<double>(frame) / 2000);
        };
        const auto once = render(d, 64, 1024);
        check(std::abs(once[10] - level(310, true)) < 1e-6 && std::abs(once[399] - level(699, false)) < 1e-6 &&
                  once[400] == 0,
              "Classic: Snap puts start and end on the left channel's zero crossings");
        set(d, OneShot::LoopOn, 1);
        set(d, OneShot::LoopLength, 50);  // frame 500, snapped to 520
        const auto looped = render(d, 64, 1024);
        check(std::abs(looped[400] - level(520, false)) < 1e-6 && std::abs(looped[401] - level(521, false)) < 1e-6,
              "Classic: and the loop's start too");
        set(d, OneShot::LoopOn, 0);
        set(d, OneShot::Mode, 1);
        const auto shot = render(d, 64, 1024);
        check(std::abs(shot[10] - level(310, true)) < 1e-6 && std::abs(shot[399] - level(699, false)) < 1e-6 &&
                  shot[400] == 0,
              "One-Shot: both flags snap to the left channel's crossings");
        set(d, OneShot::Snap, 0);
        check(std::abs(render(d, 64, 1024)[10] - level(260, false)) < 1e-6, "Snap off plays from the flag itself");
    }
    {
        // Slice by Transient finds at most 64 slices: 100 loud clicks 20 ms
        // apart, at every Sensitivity that finds them all, stop at 64.
        std::vector<float> clicks(100 * 960 + 960);
        for (std::size_t k = 0; k < 100; ++k)
            clicks[960 + k * 960] = .9f;
        const auto prepared = OneShot::prepareSample(clicks, 1, 48000);
        check(prepared && OneShot::transientSlices(*prepared, 100).size() == 64 &&
                  OneShot::transientSlices(*prepared, 50).size() == 64,
              "Slice by Transient stops at 64 slices");
    }
}
// One held C3 at frame 0, 64-sample blocks, both channels. `events` are
// placed at their frames (sorted, each block's own); `tempo(at)` gives the
// block's transport tempo, and `device`, if set, is the segment's own clock.
struct Stereo {
    std::vector<float> l, r;
};
Stereo holdNote(OneShot &d, int count, std::initializer_list<engine::Event> events = {},
                double (*tempo)(int) = nullptr, const engine::DeviceTransport *device = nullptr) {
    d.release();
    d.prepare(48000, 64);
    Stereo out{std::vector<float>(static_cast<std::size_t>(count)),
               std::vector<float>(static_cast<std::size_t>(count))};
    std::array<float, 64> l{}, r{};
    float *ptrs[]{l.data(), r.data()};
    for (int at = 0; at < count; at += 64) {
        engine::Event block[8]{};
        int size = 0;
        if (at == 0)
            block[size++] = {0, engine::EventType::NoteOn, 0, 60, 1, 0, 1};
        for (const auto &e : events)
            if (e.frame >= at && e.frame < at + 64 && size < 8) {
                block[size] = e;
                block[size++].frame = e.frame - at;
            }
        engine::TransportInfo transport{};
        if (tempo)
            transport.bpm = tempo(at);
        engine::NodeIo io{};
        io.out = ptrs;
        io.channels = 2;
        io.frames = std::min(64, count - at);
        io.events = {block, size};
        io.transport = &transport;
        io.deviceTransport = device;
        allocations = 0;
        audit = true;
        d.process(io);
        audit = false;
        if (allocations) {
            ++failures;
            std::printf("FAIL process allocated %u\n", allocations);
        }
        std::copy_n(l.begin(), io.frames, out.l.begin() + at);
        std::copy_n(r.begin(), io.frames, out.r.begin() + at);
    }
    return out;
}
// SC-482, the parity list's test for the LFO's six shapes: a full-depth LFO
// on the volume of a 0.5 sample gives 0.25 (1 + lfo) a voice, so the output
// is the shape itself. Two notes 1,200 samples apart, each voice on its own
// phase; samples where either phase is within 1/1000 of a jump are skipped
// (the phase is a running sum, so a jump may land a sample either side).
void lfoShapes() {
    OneShot d;
    configure(d);
    check(d.publishSample(std::vector<float>(16384, .5f), 1, 48000), "LFO shapes sample publishes");
    set(d, OneShot::LfoOn, 1);
    set(d, OneShot::LfoRate, 10);  // 4,800 samples a cycle
    set(d, OneShot::LfoVolume, 100);
    constexpr double pi = 3.141592653589793;
    const auto shape = [](int s, double phase) {
        phase -= std::floor(phase);
        return s == 0   ? std::sin(2 * pi * phase)
               : s == 1 ? (phase < .5 ? 1. : -1.)
               : s == 2 ? 1 - 4 * std::abs(phase - .5)
               : s == 3 ? 1 - 2 * phase
                        : 2 * phase - 1;
    };
    const auto nearJump = [](double phase) {
        phase -= std::floor(phase);
        return phase < 1e-3 || phase > 1 - 1e-3 || std::abs(phase - .5) < 1e-3;
    };
    const char *names[] = {"sine", "square", "triangle", "falling saw", "rising saw"};
    for (int s = 0; s < 5; ++s) {
        set(d, OneShot::LfoShape, s);
        const auto x = playNotes(d, 8192, {{0, 60}, {1200, 72}});
        bool alone = true, both = true;
        for (int t = kAttackFrames; t < 8192; ++t) {
            const double a = t / 4800., b = (t - 1200) / 4800.;
            const double got = x[static_cast<std::size_t>(t)];
            if (t < 1200) {
                if (!nearJump(a))
                    alone &= std::abs(got - .25 * (1 + shape(s, a))) < 1e-5;
            } else if (t >= 1200 + kAttackFrames && !nearJump(a) && !nearJump(b)) {
                both &= std::abs(got - .25 * (2 + shape(s, a) + shape(s, b))) < 1e-5;
            }
        }
        check(alone && both, (std::string("the LFO's ") + names[s] +
                              " on two staggered notes, each on its own phase").c_str());
    }
    // Random: a value held for a cycle, a new one each cycle, within -1..1.
    set(d, OneShot::LfoShape, 5);
    const auto x = playNotes(d, 14400, {{0, 60}});
    double held[3]{};
    bool steady = true;
    for (int c = 0; c < 3; ++c) {
        held[c] = x[static_cast<std::size_t>(c * 4800 + 10)] / .25 - 1;
        for (int t = c * 4800 + 10; t < (c + 1) * 4800 - 10; ++t)
            steady &= std::abs(x[static_cast<std::size_t>(t)] / .25 - 1 - held[c]) < 1e-5;
        steady &= held[c] >= -1 - 1e-6 && held[c] <= 1 + 1e-6;
    }
    std::printf("METRIC LFO random: %.4f, %.4f, %.4f\n", held[0], held[1], held[2]);
    check(steady && (std::abs(held[1] - held[0]) > .01 || std::abs(held[2] - held[1]) > .01),
          "the LFO's random shape holds a value for each cycle and draws a new one");
}
// SC-482, the parity list's tests for the LFO rows OneShot already plays
// (sync to the song's tempo, pan, filter) and for Transpose automated.
void lfoTargets() {
    // Sync: a full-depth square on the volume of a 0.5 sample, so the output
    // is 0.5 while the LFO is up and 0 while it is down. 1/16 note at 120 BPM
    // is 32 Hz, 1,500 samples a cycle; at 240 BPM, 750.
    const auto downEdges = [](const std::vector<float> &x) {
        std::vector<int> at;
        for (std::size_t i = 1; i < x.size(); ++i)
            if (x[i - 1] > .25f && x[i] < .25f)
                at.push_back(static_cast<int>(i));
        return at;
    };
    const auto period = [](const std::vector<int> &edges, int after) {
        for (std::size_t k = 1; k < edges.size(); ++k)
            if (edges[k - 1] > after)
                return edges[k] - edges[k - 1];
        return -1;
    };
    {
        OneShot d;
        configure(d);
        check(d.publishSample(std::vector<float>(16384, .5f), 1, 48000), "LFO sync sample publishes");
        set(d, OneShot::LfoOn, 1);
        set(d, OneShot::LfoShape, 1);
        set(d, OneShot::LfoVolume, 100);
        set(d, OneShot::LfoSync, 1);
        set(d, OneShot::LfoBeat, .0625);
        // The song's tempo doubles at frame 3008, during the note.
        const auto doubled = holdNote(d, 8192, {}, [](int at) { return at < 3008 ? 120. : 240.; });
        const auto edges = downEdges(doubled.l);
        const int before = period(edges, 0), after = period(edges, 3100);
        std::printf("METRIC LFO sync: period %d samples at 120 BPM, %d at 240 BPM\n", before, after);
        check(std::abs(before - 1500) <= 1 && std::abs(after - 750) <= 1,
              "a synced LFO's period halves when the song's tempo doubles during the note");
        check(!edges.empty() && std::abs(edges.front() - 750) <= 1,
              "and its first cycle is the division at the note's tempo");
        // The segment's own clock (the engine splits a block where the tempo
        // changes) wins over the block's first sample's tempo.
        engine::DeviceTransport clock{};
        clock.playing = true;
        clock.bpm = 240;
        const auto segment = holdNote(d, 4096, {}, [](int) { return 120.; }, &clock);
        check(std::abs(period(downEdges(segment.l), 0) - 750) <= 1,
              "a synced LFO follows the device clock's tempo while the song plays");
        // Free: 20 Hz, 2,400 samples a cycle, whatever the tempo does.
        set(d, OneShot::LfoSync, 0);
        set(d, OneShot::LfoRate, 20);
        const auto hz = holdNote(d, 8192, {}, [](int at) { return at < 3008 ? 120. : 240.; });
        const auto freeEdges = downEdges(hz.l);
        check(std::abs(period(freeEdges, 0) - 2400) <= 1 && std::abs(period(freeEdges, 3100) - 2400) <= 1,
              "an LFO in Hz keeps its period when the tempo doubles");
    }
    {
        // Pan: a 10 Hz sine at full pan depth on a centred 0.5 sample. Left
        // sqrt(1 - pan), right sqrt(1 + pan): hard right a quarter cycle in,
        // hard left at three quarters, the power the same everywhere.
        OneShot d;
        configure(d);
        check(d.publishSample(std::vector<float>(16384, .5f), 1, 48000), "LFO pan sample publishes");
        set(d, OneShot::LfoOn, 1);
        set(d, OneShot::LfoShape, 0);
        set(d, OneShot::LfoRate, 10);  // 4,800 samples a cycle
        set(d, OneShot::LfoPan, 100);
        const auto x = holdNote(d, 9600);
        const double full = .5 * std::sqrt(2.);
        bool power = true;
        for (std::size_t i = kAttackFrames; i < x.l.size(); ++i)
            power &= std::abs(x.l[i] * x.l[i] + x.r[i] * x.r[i] - .5) < 1e-5;
        check(std::abs(x.l[1200]) < 1e-5 && std::abs(x.r[1200] - full) < 1e-5 &&
                  std::abs(x.l[3600] - full) < 1e-5 && std::abs(x.r[3600]) < 1e-5 &&
                  std::abs(x.l[6000]) < 1e-5,
              "LFO pan swings a centred note right, left and right again with its sine");
        check(std::abs(x.l[2400] - .5) < 1e-4 && std::abs(x.r[2400] - .5) < 1e-4,
              "and through the centre at the half cycle");
        check(power, "at the same power all the way");
        set(d, OneShot::LfoPan, 0);
        const auto still = holdNote(d, 4800);
        check(still.l[1200] == .5f && still.r[1200] == .5f, "LFO pan at 0 leaves the note centred");
    }
    {
        // Filter: a square LFO at one octave on a 12 dB low-pass at fc holds
        // the cutoff at 2 fc for its first half cycle and at fc / 2 for its
        // second (a square, not the list's triangle, so each half is a steady
        // response to read exactly). The tone sits at fc; the response is the
        // state-variable filter's bilinear one, Q 1/sqrt(2) at Res 0.
        constexpr double fc = 100 * 48000. / 4096;  // bin 100
        const auto response = [&](double cutoff) {
            const double w = std::tan(3.141592653589793 * fc / 48000) /
                             std::tan(3.141592653589793 * cutoff / 48000);
            const double q = .7071067811865476;
            return 1 / std::sqrt((1 - w * w) * (1 - w * w) + (w / q) * (w / q));
        };
        OneShot d;
        configure(d);
        check(d.publishSample(binTone(100, .4, 40960), 1, 48000), "LFO filter tone publishes");
        set(d, OneShot::FilterOn, 1);
        set(d, OneShot::FilterType, 0);
        set(d, OneShot::Slope, 0);
        set(d, OneShot::Cutoff, fc);
        set(d, OneShot::Resonance, 0);
        set(d, OneShot::LfoOn, 1);
        set(d, OneShot::LfoShape, 1);
        set(d, OneShot::LfoRate, 48000. / 32768);  // half a cycle: 16,384 samples
        set(d, OneShot::LfoFilter, 1);
        const auto x = holdNote(d, 32768);
        const auto at = [&](std::size_t from) {
            return bin(std::vector<float>(x.l.begin() + static_cast<std::ptrdiff_t>(from),
                                          x.l.begin() + static_cast<std::ptrdiff_t>(from + 4096)),
                       100) / .4;
        };
        const double up = at(8192), down = at(24576);
        std::printf("METRIC LFO filter: %.4f at 2 fc (want %.4f), %.4f at fc/2 (want %.4f)\n", up,
                    response(2 * fc), down, response(fc / 2));
        check(std::abs(up - response(2 * fc)) < .01 && std::abs(down - response(fc / 2)) < .01,
              "the LFO moves the cutoff an octave either side, as its depth says");
        set(d, OneShot::LfoFilter, 0);
        const auto still = holdNote(d, 32768);
        const double fixed = bin(std::vector<float>(still.l.begin() + 24576, still.l.begin() + 28672), 100) / .4;
        check(std::abs(fixed - response(fc)) < .01, "LFO filter at 0 leaves the cutoff where it is");
    }
    {
        // Transpose automated: on a ramp the output's step is the read
        // increment. A clip envelope's value at 1,000 (+12 st: 60 / 96 of
        // -48..48) doubles it; a mapped control's modulation at 2,000 (-12 st
        // on top: -12 / 96) brings it back; its end at 3,000 doubles it again.
        std::vector<float> ramp(16384);
        for (std::size_t i = 0; i < ramp.size(); ++i)
            ramp[i] = static_cast<float>(i) / 16384.f;
        OneShot d;
        configure(d);
        check(d.publishSample(ramp, 1, 48000), "Transpose ramp publishes");
        const auto x = holdNote(d, 4096,
                                {{1000, engine::EventType::ParamValue, 0, 0, 0, OneShot::Transpose, 60. / 96.},
                                 {2000, engine::EventType::ParamMod, 0, 0, 0, OneShot::Transpose, -12. / 96.},
                                 {3000, engine::EventType::ParamMod, 0, 0, 0, OneShot::Transpose, 0.}});
        const auto step = [&](std::size_t i) { return (x.l[i] - x.l[i - 1]) * 16384.; };
        std::printf("METRIC Transpose automated: step %.4f, %.4f, %.4f, %.4f\n", step(500), step(1500),
                    step(2500), step(3500));
        check(std::abs(step(500) - 1) < 2e-3 && std::abs(step(1500) - 2) < 2e-3,
              "an automated Transpose moves the held note's pitch at its frame");
        check(std::abs(step(2500) - 1) < 2e-3 && std::abs(step(3500) - 2) < 2e-3,
              "a mapped control's modulation moves it and lets it go");
        check(d.getParam("transpose").normalized == 60. / 96., "the automated value is the stored one");
    }
}
} // namespace
int main() {
    sliceKeys();
    sliceSensitivity();
    transientMarkerOverrides();
    sliceFades();
    liveDefaults();
    legacyState();
    filterEnvelope();
    pitchEnvelope();
    filterCircuits();
    filterMorph();
    ampEnvelopeLoop();
    loopFadeAndRegionStart();
    oneShotRegion();
    rePitchWarp();
    soundControls();
    modEnvelopeLoops();
    lfoControls();
    lfoTargets();
    lfoShapes();
    glideModes();
    panControls();
    spreadVoices();
    spreadThroughTravel();
    parameterModulation();
    midiControllers();
    preparedSamples();
    pdMidi();
    test::TempDirectory dir{"oneshot", "render"};
    const auto sample = tone();
    OneShot d;
    configure(d);
    check(d.publishSample(sample, 1, 48000), "immutable sample publication");
    auto base = render(d, 64, kSteadyFrames);
    check(bin(steady(base), 733) < 1e-6, "far bin is at floor first");
    check(std::abs(bin(steady(base), 64) - .4) < 1e-6, "original pitch plays at MIDI 60");
    auto octave = render(d, 127, kSteadyFrames, 72);
    check(bin(steady(octave), 733) < 1e-6 && std::abs(bin(steady(octave), 128) - .4) < 1e-6,
          "octave doubles measured frequency");
    bool identical = true;
    for (int b = 32; b <= 4096; ++b)
        if (render(d, b, kSteadyFrames) != base) {
            identical = false;
            break;
        }
    check(identical, "every block size 32 through 4096 is sample-identical");
    auto gated = render(d, 64, 4096, 60, 512);
    // Release 1 ms (Live's shortest): 48 frames at 48 kHz, then silence.
    check(energy(gated, 512) > 0 && energy(gated, 512 + 50) == 0,
          "Classic note-off follows amp release");
    set(d, OneShot::Mode, 1);
    auto triggered = render(d, 64, 4096, 60, 512);
    check(energy(triggered, 512) > 1, "1-Shot Trigger ignores note-off");
    set(d, OneShot::Gate, 1);
    check(energy(render(d, 64, 4096, 60, 512), 513) == 0, "1-Shot Gate releases");
    set(d, OneShot::Mode, 2);
    set(d, OneShot::Regions, 4);
    set(d, OneShot::Gate, 0);
    std::vector<float> regions(4096);
    for (std::size_t i = 0; i < regions.size(); ++i)
        regions[i] = static_cast<float>(i / 1024 + 1) * .1f;
    d.publishSample(regions, 1, 48000);
    auto slice = render(d, 64, 2048, 37);
    check(std::abs(slice[10] - .2f) < 1e-6 && slice[1024] == 0,
          "Slice chromatic key selects region and stops at its end");
    set(d, OneShot::SlicePlayback, 2);
    check(render(d, 64, 2048, 37)[1100] > .29f, "Slice Thru continues into next region");
    set(d, OneShot::SliceBy, 1);
    set(d, OneShot::SlicePlayback, 0);
    set(d, OneShot::BeatDivision, .0625);
    auto beatSlice = render(d, 64, 2048, 37);
    check(std::abs(beatSlice[0] - .2f) < 1e-6 && beatSlice[1500] == 0,
          "beat slice is 1500 samples at 120 BPM and a sixteenth quarter");
    std::vector<float> impulses(4096);
    impulses[512] = .8f;
    impulses[2048] = .8f;
    set(d, OneShot::SliceBy, 2);
    d.publishSample(impulses, 1, 48000);
    check(render(d, 64, 256, 37)[0] > .79f, "transient slice begins at detected onset");
    set(d, OneShot::SliceBy, 3);
    set(d, OneShot::SlicePlayback, 0);
    const std::array<std::size_t, 2> marks{0, 2048};
    d.publishSample(regions, 1, 48000, marks);
    check(render(d, 64, 256, 37)[10] > .29f, "manual slice markers select exact source region");
    set(d, OneShot::Mode, 0);
    set(d, OneShot::LoopOn, 1);
    set(d, OneShot::Length, 25);
    check(energy(render(d, 513, 8192), 4096) > 1, "Classic loop sustains past sample end");
    set(d, OneShot::LoopOn, 0);
    set(d, OneShot::Length, 100);
    d.publishSample(sample, 1, 48000);
    set(d, OneShot::FilterOn, 1);
    set(d, OneShot::Cutoff, 100);
    set(d, OneShot::Slope, 1);
    check(energy(render(d, 64, kSteadyFrames)) < energy(base) * .01,
          "24 dB low-pass attenuates 750 Hz above cutoff");
    set(d, OneShot::FilterOn, 0);
    set(d, OneShot::LfoOn, 1);
    set(d, OneShot::LfoVolume, 100);
    set(d, OneShot::LfoRate, 10);
    check(energy(render(d, 64, kSteadyFrames)) < energy(base) * .7, "per-voice LFO changes volume");
    const auto modulated = render(d, 32, 8192);
    bool modInvariant = true;
    for (int size : {33, 127, 256, 513, 1024, 2048, 4096})
        modInvariant &= render(d, size, 8192) == modulated;
    check(modInvariant, "LFO and voice history are independent of callback size");
    auto state = d.saveState("component");
    OneShot restored;
    check(restored.loadState("component", state), "sample and controls state round-trip");
    check(render(restored, 64) == render(d, 64), "restored sound matches exact samples");
    check(!restored.loadState("component", {1, 2, 3}) && restored.saveState("component") == state,
          "invalid state is rejected without changing sound");
    const auto wave = dir.path() / "oneshot.wav";
    {
        audio::WavWriter w(wave, 48000, 1, audio::WavFormat::Float32);
        w.write(sample.data(), static_cast<std::uint32_t>(sample.size()));
        w.close();
    }
    std::string fileError;
    OneShot fromFile;
    check(fromFile.loadSample(wave, fileError), "file sample loads");
    configure(fromFile);
    check(render(fromFile, 64, kSteadyFrames) == base, "float WAV sample round trip keeps exact values");
    {
        OneShot envelope;
        configure(envelope);
        std::vector<float> constant(8192, .5f);
        envelope.publishSample(constant, 1, 48000);
        set(envelope, OneShot::Attack, 10);
        set(envelope, OneShot::Decay, 10);
        set(envelope, OneShot::Sustain, 20 * std::log10(.5)); // a level of 0.5, in dB as Live shows it
        set(envelope, OneShot::Release, 10);
        const auto curve = render(envelope, 127, 2048, 60, 1200);
        check(std::abs(curve[479] - .5f) < 1e-5 && std::abs(curve[960] - .25f) < 1e-5,
              "ADSR attack and decay land at measured sample times");
        check(curve[1200] < .25f && curve[1681] == 0,
              "ADSR release reaches zero in specified time");
        set(envelope, OneShot::Attack, 0);
        set(envelope, OneShot::Decay, 0);
        set(envelope, OneShot::Sustain, 100);
        set(envelope, OneShot::Mode, 1);
        set(envelope, OneShot::End, 25);
        set(envelope, OneShot::FadeIn, 10);
        set(envelope, OneShot::FadeOut, 10);
        auto fade = render(envelope, 64, 4096);
        check(fade[0] < .002f && std::abs(fade[479] - .5f) < 1e-5 && fade[2047] < .002f &&
                  fade[2048] == 0,
              "1-Shot region endpoint and fade-in/out measured in samples");
        // Two simultaneous notes: Classic sums; 1-Shot replaces its sole voice.
        auto chord = [&] {
            envelope.prepare(48000, 64);
            std::array<float, 64> l{}, r{};
            float *out[]{l.data(), r.data()};
            engine::Event events[] = {{0, engine::EventType::NoteOn, 0, 60, 1, 0, 1},
                                      {0, engine::EventType::NoteOn, 0, 64, 2, 0, 1}};
            engine::NodeIo io{};
            io.out = out;
            io.channels = 2;
            io.frames = 64;
            io.events = {events, 2};
            envelope.process(io);
            return l[10];
        };
        set(envelope, OneShot::FadeIn, 0);
        set(envelope, OneShot::FadeOut, 0);
        check(std::abs(chord() - .5f) < 1e-5, "1-Shot is strictly monophonic");
        set(envelope, OneShot::Mode, 0);
        check(std::abs(chord() - 1.f) < 1e-5, "Classic supports polyphonic voices");
        set(envelope, OneShot::Voices, 1);
        check(std::abs(chord() - .5f) < 1e-5, "voice limit steals oldest voice");
    }
    {
        OneShot loop;configure(loop);std::vector<float> ramp(1024);
        for(std::size_t i=0;i<ramp.size();++i)ramp[i]=static_cast<float>(i)/1024-.5f;
        loop.publishSample(ramp,1,48000);set(loop,OneShot::LoopOn,1);
        auto step=[](const std::vector<float>& audio){float peak=0;for(std::size_t i=kAttackFrames+1;i<audio.size();++i)peak=std::max(peak,std::abs(audio[i]-audio[i-1]));return peak;};
        const auto hard=step(render(loop,64));set(loop,OneShot::Fade,50);
        check(step(render(loop,64))<hard*.1f,"loop crossfade smooths wrap without replaying overlap");
        set(loop,OneShot::Start,1);set(loop,OneShot::Snap,1);
        check(std::abs(render(loop,64)[0])<1e-6,"Snap places region start at left-channel zero crossing");
    }
    {
        // DF-E37 (d): a Classic voice with Loop on keeps looping through its
        // release. Before, it looped only while held: a 100 ms loop with a
        // 1000 ms Release stopped dead at the loop's end, with a click.
        OneShot loop;configure(loop);
        std::vector<float> sine(96000);   // 2 s of 100 Hz: 480 samples a period
        for(std::size_t i=0;i<sine.size();++i)sine[i]=static_cast<float>(.4*std::sin(2*3.141592653589793*100*static_cast<double>(i)/48000));
        loop.publishSample(sine,1,48000);
        set(loop,OneShot::LoopOn,1);set(loop,OneShot::LoopLength,5);   // the last 4800 samples, 10 periods
        set(loop,OneShot::Release,1000);
        constexpr int off=120000;                                        // 2.5 s: well inside the loop
        const auto audio=render(loop,512,off+72000,60,off);
        double rms=0;for(int i=off+9600;i<off+14400;++i)rms+=audio[static_cast<std::size_t>(i)]*audio[static_cast<std::size_t>(i)];
        rms=std::sqrt(rms/4800);
        const double expected=.4/std::sqrt(2.)*(1-.2-.05);   // the release's level 200..300 ms after note-off, on average
        std::printf("METRIC looped release 200..300 ms after note-off: rms %.4f (a release through the loop: about %.4f)\n",rms,expected);
        check(rms>expected*.9,"a looped Classic voice keeps sounding through its release");
        double last=0;for(int i=off+48000+480;i<off+72000;++i)last=std::max(last,static_cast<double>(std::abs(audio[static_cast<std::size_t>(i)])));
        check(last==0,"and ends when the release reaches zero");
        double step=0;for(int i=off-480;i<off+48000;++i)step=std::max(step,static_cast<double>(std::abs(audio[static_cast<std::size_t>(i)+1]-audio[static_cast<std::size_t>(i)])));
        check(step<=.4*2*3.141592653589793*100/48000*1.2,"without a click through the release");
        set(loop,OneShot::LoopOn,0);
        const auto plain=render(loop,512,off+72000,60,off);
        check(std::all_of(plain.begin()+96000,plain.end(),[](float v){return v==0;}),"Loop off still ends at the sample's end");
    }
    {
        // DF-E37 (f): prepare() at an unchanged rate and block size does
        // nothing (ADR-0090 d5); a graph rebuild must not cut a sounding note.
        OneShot held;configure(held);
        std::vector<float> dc(4800,.5f);held.publishSample(dc,1,48000);
        held.prepare(48000,64);
        std::array<float,64> l{},r{};float* out[]{l.data(),r.data()};
        engine::Event note{0,engine::EventType::NoteOn,0,60,7,0,1};
        engine::NodeIo io{};io.out=out;io.channels=2;io.frames=64;io.events={&note,1};
        held.process(io);
        held.prepare(48000,64);
        io.events={};held.process(io);
        check(std::abs(l[10]-.5f)<1e-6f,"a same-format prepare keeps a sounding note (DF-E37 f)");
        held.prepare(44100,64);
        held.process(io);
        check(l[10]==0,"a changed rate still resets the voices");
        held.prepare(44100,64);held.process(io);
        held.release();held.prepare(44100,64);held.process(io);
        check(l[10]==0,"release() then prepare() resets them");
    }
    // One reader renders while the message thread publishes and collects old buffers.
    std::atomic<bool> running{true}, bad{false};
    std::thread worker([&] {
        std::array<float, 64> l{}, r{};
        float *out[]{l.data(), r.data()};
        engine::NodeIo io{};
        io.out = out;
        io.channels = 2;
        io.frames = 64;
        engine::Event retrigger{0,engine::EventType::NoteOn,0,60,1,0,1};io.events={&retrigger,1};
        while (running.load()) {
            audit = true;
            allocations = 0;
            d.process(io);
            audit = false;
            if (allocations)
                bad = true;
            for (float x : l)
                if (!std::isfinite(x))
                    bad = true;
        }
    });
    for (int i = 0; i < 100; ++i) {
        d.publishSample(sample, 1, 48000);
        d.pumpMainThread();
    }
    running = false;
    worker.join();
    check(!bad, "sample publication during rendering is finite and allocation-free");
    // Exercise real Session MIDI playback through its public loader seam.
    // Production discovery/import belongs to the engine/window integration;
    // recovering this DSP does not install that missing factory on main.
    StoreError error{};
    auto store = Store::create(dir.path() / "native.adi", error);
    check(store != nullptr, "create native session");
    store->db().exec(
        "INSERT INTO tracks(id,kind,name,index_in_parent) "
        "VALUES(1,'midi','OneShot',0),(9,'master','Master',1);INSERT INTO mixer_strip(track_id) "
        "VALUES(1),(9);INSERT INTO plugin_refs(id,format,uid,name,subtype) "
        "VALUES(1,'internal','adi.oneshot','OneShot','instrument');INSERT INTO "
        "device_chains(id,track_id) VALUES(1,1);INSERT INTO "
        "devices(id,chain_id,ord,plugin_ref_id,name) VALUES(1,1,0,1,'OneShot');INSERT INTO "
        "clips(id,track_id,kind,time_base,pos_ticks,length_ticks) VALUES(1,1,'midi',0,0,5765760)");
    NoteRecord note{};
    note.note_id = 1;
    note.key = 60;
    note.vel_on = 127;
    note.probability = 10000;
    note.dur_ticks = 5765760;
    check(store->putEventStream(
              1, "notes", writeStream<NoteRecord>(FourCC::Notes, std::vector<NoteRecord>{note})),
          "store native instrument MIDI clip");
    engine::Session session;
    session.graph().setFadeFrames(0);
    const engine::DeviceLoader loader = [](const engine::DeviceRequest& request,
                                           std::string& message)
        -> std::unique_ptr<device::DeviceInstance> {
        if (request.ref && request.ref->format == "internal" &&
            request.ref->uid == "adi.oneshot")
            return std::make_unique<OneShot>();
        message = "unsupported test device";
        return nullptr;
    };
    check(session.load(*store, loader, {2, 48000, 64}),
          "Session loads OneShot through the explicit test loader");
    auto *native = dynamic_cast<OneShot *>(session.instanceFor(1));
    check(native != nullptr, "native device is not placeholder");
    if (native) {
        configure(*native);
        native->publishSample(sample, 1, 48000);
        session.transport().play();
        std::vector<float> output(kSteadyFrames);
        std::array<float, 64> l{}, r{};
        float *out[]{l.data(), r.data()};
        for (int b = 0; b < kSteadyFrames / 64; ++b) {
            session.process({out, nullptr, 2, 0, 64, 0});
            std::copy(l.begin(), l.end(), output.begin() + b * 64);
        }
        check(bin(steady(output), 733) < 1e-6, "Session render far bin floor first");
        check(bin(steady(output), 64) > .1, "native sampler makes sound through ADI Session");
        audio::WavWriter w(dir.path() / "oneshot-session.wav", 48000, 1, audio::WavFormat::Float32);
        w.write(output.data(), 4096);
        w.close();
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
