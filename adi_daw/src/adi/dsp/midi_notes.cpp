// SPDX-License-Identifier: GPL-3.0-or-later
// Native kernels from c130f0e70. Only the graph's NoteOutput owns the route;
// an attack keeps its output identities until its own release.
#include "adi/dsp/midi_notes.hpp"
#include "adi/json_reader.hpp"
#include "adi/engine/scale_timeline.hpp"
#include "adi/engine/session.hpp"
#include "adi/textproj.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <random>
#include <nlohmann/json.hpp>

namespace adi::device {
namespace {
using namespace engine;
enum class Kind { MPE, Monitor, CCControl, Arpeggiator, NoteEcho, NoteLength, Chord, Velocity, Random, Scale, Pitch };
struct Definition { Kind kind; const char* slug; const char* name; };
constexpr Definition definitions[]{
    {Kind::MPE, "mpe-control", "MPE Control"},
    {Kind::Monitor, "midi-monitor", "MIDI Monitor"},
    {Kind::CCControl, "cc-control", "CC Control"},
    {Kind::Arpeggiator, "arpeggiator", "Arpeggiator"},
    {Kind::NoteEcho, "note-echo", "Note Echo"},
    {Kind::NoteLength, "note-length", "Note Length"},
    {Kind::Chord, "chord", "Chord"},
    {Kind::Velocity, "velocity", "Velocity"},
    {Kind::Random, "random", "Random"},
    {Kind::Scale, "scale", "Scale"},
    {Kind::Pitch, "pitch", "Pitch"},
};

class MidiNotes final : public DeviceInstance {
public:
    MidiNotes(const Definition& def, const DeviceRequest& request)
        : kind_(def.kind), identity_{"internal", request.ref->uid, def.name, "ADI", "1"} {
        switch (kind_) {
        case Kind::Scale:
            add("Root", 0, 11, 0, true);
            add("Transpose", -36, 36, 0, true);
            add("Fold", 0, 1, 0, true);
            add("Lowest", 0, 127, 0, true);
            add("Range", 0, 127, 127, true);
            for (int i = 0; i < 12; ++i) add("Map " + std::to_string(i), -1, 11, i, true);
            break;
        case Kind::Random:
            add("Chance", 0, 1, 0);
            add("Choices", 1, 24, 12, true);
            add("Interval", 1, 12, 1, true);
            add("Sign", 0, 2, 0, true, {"Add", "Sub", "Bi"});
            add("Mode", 0, 1, 0, true, {"Rnd", "Alt"});
            break;
        case Kind::Velocity:
            add("Operation", 0, 2, 0, true, {"Note On", "Note Off", "Both"});
            add("Mode", 0, 2, 0, true, {"Clip", "Gate", "Fixed"});
            add("Lowest", 0, 1, 0);
            add("Range", 0, 1, 1);
            add("Out Low", 0, 1, 0);
            add("Out Hi", 0, 1, 1);
            add("Drive", -1, 1, 0);
            add("Compand", -1, 1, 0);
            add("Random", 0, 1, 0);
            break;
        case Kind::Chord:
            for (int i = 1; i <= 6; ++i) {
                add("Shift " + std::to_string(i), -36, 36, 0, true);
                add("Velocity " + std::to_string(i), .01, 2, 1);
                add("Chance " + std::to_string(i), 0, 1, 1);
            }
            add("Expression", 0, 1, 1, true);
            add("Strum", -400, 400, 0);
            add("Tension", -1, 1, 0);
            add("Crescendo", -1, 1, 0);
            break;
        case Kind::NoteLength:
            add("Trigger", 0, 1, 0, true, {"Note On", "Note Off"});
            add("Sync", 0, 1, 0, true);
            add("Time", 1, 60000, 100);
            add("Beats", .015625, 32, 1);
            add("Gate", .01, 2, 1);
            add("Release Velocity", 0, 1, 0);
            add("Decay", 0, 60000, 0);
            add("Key Scale", -1, 1, 0);
            add("Latch", 0, 1, 0, true);
            break;
        case Kind::NoteEcho:
            add("Sync", 0, 1, 1, true);
            add("Time", 1, 60000, 250);
            add("Sixteenths", 1, 32, 4, true);
            add("Fraction", .01, 2, 1);
            add("Input", 0, 1, 0, true, {"Thru", "Mute"});
            add("Pitch", -36, 36, 0, true);
            add("Delay Velocity", 0, 1, .5);
            add("Feedback", 0, .99, .5);
            add("MPE", 0, 1, 1, true);
            add("Pressure", 0, 1, 1);
            add("Slide", 0, 1, 1);
            add("Pitch Feedback", 0, 1, 1);
            break;
        case Kind::Arpeggiator:
            add("Style", 0, 17, 0, true, {"Up", "Down", "UpDown", "DownUp", "Up & Down", "Down & Up",
                "Converge", "Diverge", "Con & Diverge", "Pinky Up", "Pinky UpDown", "Thumb Up", "Thumb UpDown",
                "Play Order", "Chord Trigger", "Random", "Random Other", "Random Once"});
            add("Sync", 0, 1, 1, true);
            add("Time", 1, 60000, 125);
            add("Beats", .015625, 32, .25);
            add("Gate", .01, 2, .5);
            add("Hold", 0, 1, 0, true);
            add("Distance", -36, 36, 12, true);
            add("Steps", 0, 8, 0, true);
            add("Offset", 0, 127, 0, true);
            add("Retrigger", 0, 2, 0, true, {"Off", "Note", "Beat"});
            add("Repeats", 0, 128, 0, true);
            add("Target", 0, 1, 1);
            add("Decay", 0, 60000, 0);
            break;
        case Kind::CCControl:
            add("Mod Wheel", 0, 1, 0);
            add("Pitch Bend", -1, 1, 0);
            add("Pressure", 0, 1, 0);
            for (int i = 0; i < 13; ++i) {
                const std::string letter(1, static_cast<char>('A' + i));
                add("CC " + letter, 0, 127, i ? i : 64, true);
                add("Custom " + letter, 0, 1, 0, i == 0);
            }
            add("Channel", 1, 16, 1, true);
            add("Send", 0, 1, 0, true);
            add("Learn", 0, 13, 0, true);
            sent_ = current_;
            break;
        case Kind::Monitor:
            add("Freeze", 0, 1, 0, true);
            add("Note", 0, 127, 0, true);
            add("Velocity", 0, 127, 0, true);
            add("Pressure", 0, 1, 0);
            add("Slide", 0, 1, 0);
            add("Pitch", -48, 48, 0);
            add("CC", 0, 127, 0, true);
            add("Value", 0, 1, 0);
            for (std::size_t i = 1; i < specs_.size(); ++i) {
                specs_[i].descriptor.automatable = false;
                display_[i].store(current_[i]);
            }
            break;
        case Kind::MPE:
            add("Pitch", 0, 4, 1);
            add("Pressure Curve", .125, 8, 1);
            add("Slide Curve", .125, 8, 1);
            add("Rise", 0, 1000, 0);
            add("Fall", 0, 1000, 0);
            add("Slide Mode", 0, 2, 0, true, {"Absolute", "Relative", "Fixed"});
            add("Swap", 0, 1, 0, true);
            add("Pressure to Slide", 0, 1, 0, true);
            add("Slide to Pressure", 0, 1, 0, true);
            add("Pressure to Channel", 0, 1, 0, true);
            add("Slide to Mod", 0, 1, 0, true);
            add("Pitch to Channel", 0, 1, 0, true);
            add("Pressure Default", 0, 1, 0);
            add("Slide Default", 0, 1, .5);
            break;
        case Kind::Pitch:
            add("Pitch", -128, 128, 0, true);
            add("Lowest", 0, 127, 0, true);
            add("Range", 0, 127, 127, true);
            add("Mode", 0, 2, 0, true, {"Block", "Fold", "Limit"});
            break;
        }
        if (kind_ == Kind::Arpeggiator || kind_ == Kind::Chord || kind_ == Kind::Velocity || kind_ == Kind::Random) {
            keep_ = specs_.size();
            add("Keep", 0, 1, 0, true);
            rng_ = std::random_device{}();
        }
        if (kind_ == Kind::Arpeggiator || kind_ == Kind::Chord || kind_ == Kind::Pitch || kind_ == Kind::Random) {
            scaleIndex_ = specs_.size();
            add("Use Current Scale", 0, 1, 0, true);
            if (request.project) scale_ = readScaleTimeline(*request.project).timeline;
        }
    }
    const DeviceIdentity& identity() const noexcept override { return identity_; }
    bool loaded() const noexcept override { return true; }
    bool producesNotes() const noexcept override { return true; }
    bool wantsDeviceTransport() const noexcept override { return true; }
    std::int32_t paramCount() const noexcept override { return static_cast<int>(specs_.size()); }
    const ParamDescriptor* paramAt(std::int32_t) const noexcept override;
    ParamValue getParam(const std::string&) const noexcept override;
    std::string paramText(const std::string& id, double normalized) const override {
        if (!std::isfinite(normalized)) return {};
        for (std::size_t i = 0; i < specs_.size(); ++i) {
            const auto& p = specs_[i].descriptor;
            if (p.id != id) continue;
            const double number = real(i, normalized);
            const auto index = static_cast<std::size_t>(number - p.minReal);
            if (index < p.choiceLabels.size()) return p.choiceLabels[index];
            char text[32];
            const auto result = std::to_chars(text, text + sizeof(text), number, std::chars_format::general, 6);
            return std::string(text, result.ptr);
        }
        return {};
    }
    bool setParam(const std::string&, const ParamValue&) override;
    std::vector<std::string> stateRoles() const override { return {"component"}; }
    std::vector<std::uint8_t> saveState(const std::string&) const override;
    bool loadState(const std::string&, const std::vector<std::uint8_t>&) override;
    void prepare(double rate, std::int32_t) override {
        if (rate_ != rate) { reset(); rate_ = rate; }
    }
    void release() override { reset(); }
    bool needsBypassTransition(std::int32_t) noexcept override { return true; }
    void processBypassTransition(const NodeIo& io) noexcept override {
        if (io.blockOffset == 0) reset();
        clock_ += io.frames;
    }
    void process(const NodeIo&) noexcept override;

private:
    struct Spec { ParamDescriptor descriptor; bool integer; };
    struct Repeat {
        std::int64_t period = 0;
        int remaining = 0, pitch = 0;
        double decay = 1;
    };
    struct Voice {
        Repeat echo{};
        std::array<Event, 3> expression{};
        std::array<bool, 3> hasExpression{};
        std::array<double, 3> smoothed{};
        std::array<std::int64_t, 3> changed{};
        double onset = .5;
        bool captured = false;
        Event input{};
        std::array<Event, 7> output{};
        std::array<std::int64_t, 7> delay{};
        std::size_t count = 0;
        bool active = false;
        bool triggerOff = false, latch = false, released = false, latched = false;
        std::int64_t started = 0;
    };
    void add(const std::string& name, double lo, double hi, double def, bool integer = false,
             std::vector<std::string> choices = {}) {
        ParamDescriptor p;
        p.name = name;
        p.id = std::to_string(specs_.size() + 1);
        p.hasRealRange = true;
        p.minReal = lo;
        p.maxReal = hi;
        p.domain = integer ? ParamDomain::Enum : ParamDomain::Real;
        p.stepCount = integer ? static_cast<int>(hi - lo + 1) : 0;
        if (integer) p.shape = p.stepCount == 2 ? ParamShape::Switch : ParamShape::Menu;
        if (p.shape == ParamShape::Menu && choices.empty())
            for (int i = 0; i < p.stepCount; ++i) choices.push_back(std::to_string(static_cast<int>(lo) + i));
        p.choiceLabels = std::move(choices);
        p.defaultValue = ParamValue::withReal((def - lo) / (hi - lo), def);
        current_[specs_.size()] = p.defaultValue.normalized;
        values_[specs_.size()].store(p.defaultValue.normalized);
        specs_.push_back({std::move(p), integer});
    }
    double real(std::size_t, double) const noexcept;
    double value(std::size_t i) const noexcept { return real(i, current_[i]); }
    int transpose(int key, int steps) const noexcept;
    void attack(const Event&, Voice&) noexcept;
    // Meter values are observations, never editable state or captured automation.
    std::array<std::atomic<double>, 8> display_{};
    void observe(const Event& e) noexcept {
        if (value(0) != 0.0) return;
        const auto show = [&](std::size_t i, double n) {
            display_[i].store(std::clamp(n, 0., 1.), std::memory_order_relaxed);
        };
        if (e.type == EventType::NoteOn) {
            show(1, e.dim / 127.);
            show(2, e.value);
        } else if (e.type == EventType::NoteExpression) {
            if (e.dim == 0) show(5, .5 + e.value / 96.);
            if (e.dim == 1) show(3, e.value);
            if (e.dim == 2) show(4, e.value);
        } else if (e.type == EventType::Controller) {
            if (e.paramId == 129) show(5, e.value);
            else { show(6, e.paramId / 127.); show(7, e.value); }
        }
    }
    std::array<double, 64> sent_{};
    void controls(int frame) noexcept {
        const bool all = value(30) != 0.0 && sent_[30] < .5;
        sent_[30] = current_[30];
        for (std::size_t i = 0; i < 29; ++i) {
            if ((i >= 3 && i % 2) || (!all && sent_[i] == current_[i])) continue;
            sent_[i] = current_[i];
            Event event;
            event.frame = frame;
            event.channel = static_cast<std::uint8_t>(value(29) - 1);
            event.value = i == 4 ? value(i) : current_[i];
            // SC-312: pressure with no note identity is channel pressure.
            if (i == 2) {
                event.type = EventType::NoteExpression;
                event.dim = 1;
            } else {
                event.type = EventType::Controller;
                event.paramId = i == 0 ? 1u : i == 1 ? 129u : static_cast<std::uint32_t>(value(i - 1));
            }
            emit(event);
        }
    }
    void mpe(Voice& v, Event e, bool update) noexcept;
    void mpeUntil(int end) noexcept;
    std::int64_t nextControl_ = 0;
    void updateParameter(std::size_t index, double normalized, int frame) noexcept;
    void releaseLatched(int frame) noexcept;
    void handle(const Event&) noexcept;
    double period() const noexcept { return value(1) != 0.0 ? rate_ * 60 / bpm_ * value(3) : rate_ * .001 * value(2); }
    void arpUntil(int end) noexcept;
    std::size_t arpIndex(int style, std::size_t total, std::size_t step) noexcept;
    std::array<std::size_t, HeldNotes::kCapacity * 9> permutation_{};
    std::size_t permutationSize_ = 0, step_ = 0;
    double next_ = 0, grid_ = 0, lastBeat_ = -1;
    bool running_ = false;
    void lengthNote(Voice& voice, const Event& trigger) noexcept;
    double bpm_ = 120;
    // A kept note must be reproducible from a loop or a mid-song render
    // without playing the preceding notes. Keep's normalized value is the seed.
    void seed(const Event& e) noexcept {
        if (keep_ == current_.size() || value(keep_) == 0) return;
        auto x = static_cast<std::uint64_t>(position_ + e.frame) ^
                 (static_cast<std::uint64_t>(e.dim) << 48) ^
                 static_cast<std::uint64_t>(current_[keep_] * 4294967295.);
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        rng_ = static_cast<std::uint32_t>(x ^ (x >> 31));
    }
    double velocity(double v) noexcept {
        const double lo = value(2), hi = std::min(1., lo + value(3));
        const int mode = static_cast<int>(value(1));
        if (mode == 1 && (v < lo || v > hi)) return -1;
        double x = mode == 2 ? 1. : (hi > lo ? std::clamp((v - lo) / (hi - lo), 0., 1.) : 1.);
        x = std::pow(x, std::exp2(-2 * value(6)));
        const double centered = 2 * x - 1;
        x = .5 + .5 * std::copysign(std::pow(std::abs(centered), std::exp2(-2 * value(7))), centered);
        x = std::clamp(x + (random() * 2 - 1) * value(8), 0., 1.);
        return std::clamp(value(4) + x * (value(5) - value(4)), 0., 1.);
    }
    double random() noexcept {
        rng_ = rng_ * 1664525u + 1013904223u;
        return static_cast<double>(rng_) / 4294967296.;
    }
    std::uint32_t rng_ = 1;
    unsigned alternate_ = 0;
    std::size_t keep_ = 64;
    std::int64_t position_ = 0;
    void reset(int wrapOffset = 0) noexcept {
        alternate_ = 0;
        queued_ = 0;
        running_ = false;
        // At a block boundary the graph releases the consumer. Inside a block
        // queue those offs here, ahead of the new pass, even if the bus is full.
        if (!wrapOffset) soundingCount_ = 0;
        for (std::size_t i = 0; i < soundingCount_; ++i) {
            auto off = sounding_[i];
            off.type = EventType::NoteOff;
            off.frame = wrapOffset;
            off.value = 0.;
            emit(off);
        }
        for (auto& voice : voices_) voice.active = false;
        playing_ = false;
    }
    struct Pending {
        Event event{};
        std::int64_t due = 0;
        std::uint64_t order = 0;
        Repeat repeat{};
        bool operator<(const Pending& other) const noexcept {
            return due == other.due ? order > other.order : due > other.due;
        }
    };
    std::array<Pending, 2048> queue_{};
    std::size_t queued_ = 0, soundingCount_ = 0;
    std::array<Event, HeldNotes::kCapacity> sounding_{};
    std::uint64_t order_ = 0;
    std::int64_t origin_ = 0;

    // A full event bus defers a release to the next segment. Reserve space
    // for the matching offs and never start a voice the consumer cannot own.
    void emit(Event e, std::int64_t delay = 0, const Repeat* repeat = nullptr) noexcept {
        if (queued_ == queue_.size() ||
            (e.type != EventType::NoteOff && queued_ >= queue_.size() / 2 - sounding_.size())) {
            ++rejected_;
            return;
        }
        queue_[queued_++] = {e, origin_ + e.frame + delay, order_++, repeat ? *repeat : Repeat{}};
        std::push_heap(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(queued_));
    }
    void flush(const NodeIo& io) noexcept {
        while (queued_ && queue_[0].due < clock_ + io.frames) {
            if (out_->events.size() == out_->events.capacity()) break;
            std::pop_heap(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(queued_));
            const auto item = queue_[--queued_];
            // Reschedule causally, with the same identity sequence for attacks,
            // expression and releases, independent of callback boundaries.
            if (item.repeat.remaining > 0) {
                auto copy = item;
                --copy.repeat.remaining;
                copy.due += copy.repeat.period;
                copy.order = order_++;
                ++copy.event.noteId;
                if (copy.event.type != EventType::NoteExpression)
                    copy.event.dim = static_cast<std::uint16_t>(copy.event.dim + copy.repeat.pitch);
                copy.event.value *= copy.repeat.decay;
                queue_[queued_++] = copy;
                std::push_heap(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(queued_));
            }
            auto e = item.event;
            e.frame = io.blockOffset + static_cast<int>(std::max<std::int64_t>(0, item.due - clock_));
            if (e.type == EventType::NoteOn) {
                if (soundingCount_ == sounding_.size()) { ++rejected_; continue; }
                sounding_[soundingCount_++] = e;
            } else if (e.type == EventType::NoteOff) {
                const auto end = sounding_.begin() + static_cast<std::ptrdiff_t>(soundingCount_);
                auto it = std::find_if(sounding_.begin(), end, [&](const Event& on) { return on.noteId == e.noteId; });
                if (it == end) continue;
                *it = sounding_[--soundingCount_];
            }
            out_->events.push(e);
        }
    }
    Kind kind_;
    DeviceIdentity identity_;
    std::vector<Spec> specs_;
    static_assert(std::atomic<double>::is_always_lock_free && std::atomic<unsigned>::is_always_lock_free);
    std::array<std::atomic<double>, 64> values_{};
    std::array<std::atomic<unsigned>, 64> edits_{};
    std::array<unsigned, 64> applied_{};
    std::array<double, 64> current_{};
    std::size_t scaleIndex_ = 64;
    std::optional<ScaleTimeline> scale_;
    int root_ = 0, mask_ = 2741;
    std::array<Voice, HeldNotes::kCapacity> voices_{};
    NoteOutput* out_ = nullptr;
    std::uint32_t nextId_ = 1;
    std::uint64_t revision_ = 0, rejected_ = 0;
    bool playing_ = false;
    std::int64_t expected_ = 0, clock_ = 0;
    double rate_ = 0;
};

double MidiNotes::real(std::size_t i, double n) const noexcept {
    const auto &s = specs_[i];
    const auto &p = s.descriptor;
    const double v = p.minReal + std::clamp(n, 0., 1.) * (p.maxReal - p.minReal);
    return s.integer ? std::round(v) : v;
}
const ParamDescriptor *MidiNotes::paramAt(std::int32_t i) const noexcept {
    return i >= 0 && static_cast<std::size_t>(i) < specs_.size()
               ? &specs_[static_cast<std::size_t>(i)].descriptor
               : nullptr;
}
ParamValue MidiNotes::getParam(const std::string &id) const noexcept {
    for (std::size_t i = 0; i < specs_.size(); ++i)
        if (specs_[i].descriptor.id == id) {
            const double n = (kind_ == Kind::Monitor && i ? display_[i] : values_[i]).load(std::memory_order_relaxed);
            return ParamValue::withReal(n, real(i, n));
        }
    return {};
}
bool MidiNotes::setParam(const std::string &id, const ParamValue &v) {
    if (!std::isfinite(v.normalized))
        return false;
    for (std::size_t i = 0; i < specs_.size(); ++i)
        if (specs_[i].descriptor.id == id) {
            if (!specs_[i].descriptor.automatable) return false;
            values_[i].store(std::clamp(v.normalized, 0., 1.), std::memory_order_relaxed);
            edits_[i].fetch_add(1, std::memory_order_release);
            return true;
        }
    return false;
}
int MidiNotes::transpose(int key, int steps) const noexcept {
    if (scaleIndex_ >= specs_.size() || value(scaleIndex_) == 0)
        return key + steps;
    const int root = root_, mask = mask_;
    std::array<int, 12> degrees{};
    int count = 0;
    for (int i = 0; i < 12; ++i)
        if (mask & (1 << i))
            degrees[static_cast<std::size_t>(count++)] = i;
    if (count == 0)
        return key;
    const int octave = static_cast<int>(std::floor(static_cast<double>(key - root) / 12));
    const int degree = key - root - octave * 12;
    int nearest = 0;
    for (int i = 1; i < count; ++i)
        if (std::abs(degrees[static_cast<std::size_t>(i)] - degree) <
            std::abs(degrees[static_cast<std::size_t>(nearest)] - degree))
            nearest = i;
    const int index = octave * count + nearest + steps,
              resultOctave = static_cast<int>(std::floor(static_cast<double>(index) / count));
    return root + resultOctave * 12 +
           degrees[static_cast<std::size_t>(index - resultOctave * count)];
}

void MidiNotes::attack(const Event& e, Voice& v) noexcept {
    v = {};
    seed(e);
    v.active = true;
    v.input = e;
    auto append = [&](int key, double velocityValue) {
        if (key < 0 || key > 127 || velocityValue <= 0) return;
        for (std::size_t i = 0; i < v.count; ++i)
            if (v.output[i].dim == key) return;
        auto& o = v.output[v.count++];
        o = e;
        o.dim = static_cast<std::uint16_t>(key);
        o.value = std::clamp(velocityValue, 0., 1.);
        o.noteId = (std::uint64_t{out_->owner} << 32) | nextId_++;
        o.paramId = out_->owner;
    };
    int key = e.dim;
    switch (kind_) {
    case Kind::Scale: {
        const int lo = static_cast<int>(value(3)), hi = std::min(127, lo + static_cast<int>(value(4)));
        if (key >= lo && key <= hi) {
            const int degree = (key + 12 - static_cast<int>(value(0))) % 12;
            const int mapped = static_cast<int>(value(static_cast<std::size_t>(5 + degree)));
            if (mapped < 0) break;
            int delta = mapped - degree;
            if (value(2) > 0) {
                if (delta > 6) delta -= 12;
                if (delta < -6) delta += 12;
            }
            key += delta + static_cast<int>(value(1));
        }
        append(key, e.value);
        break;
    }
    case Kind::Random: {
        int offset = 0;
        const auto choices = static_cast<unsigned>(value(1));
        if (random() < value(0)) {
            if (value(4) > 0)
                offset = static_cast<int>(alternate_++ % (choices + 1));
            else
                offset = 1 + static_cast<int>(random() * choices);
            offset *= static_cast<int>(value(2));
            if (value(3) == 1 || (value(3) == 2 && random() < .5)) offset = -offset;
        }
        append(transpose(key, offset), e.value);
        break;
    }
    case Kind::Velocity: {
        append(key, value(0) == 1 ? e.value : velocity(e.value));
        break;
    }
    case Kind::Chord: {
        append(key, e.value);
        for (std::size_t i = 0; i < 6; ++i)
            if (random() < value(3 * i + 2))
                append(transpose(key, static_cast<int>(value(3 * i))), e.value * value(3 * i + 1));
        const double strum = value(19);
        if (strum < 0) std::reverse(v.output.begin(), v.output.begin() + static_cast<std::ptrdiff_t>(v.count));
        for (std::size_t i = 0; i < v.count; ++i) {
            const double position = v.count > 1 ? std::pow(static_cast<double>(i) / static_cast<double>(v.count - 1),
                                                            std::exp2(value(20) * 2)) : 0.;
            auto& o = v.output[i];
            o.value = std::clamp(o.value * (1 + value(21) * (2 * position - 1)), 0., 1.);
            v.delay[i] = std::llround(std::abs(strum) * .001 * rate_ * position);
        }
        break;
    }
    case Kind::NoteLength: {
        append(key, e.value);
        v.triggerOff = value(0) > 0;
        v.latch = value(8) > 0;
        v.started = origin_ + e.frame;
        break;
    }
    case Kind::NoteEcho: {
        if (value(4) == 0) append(key, e.value);
        const auto pitch = static_cast<int>(value(5));
        const double level = e.value * value(6), feedback = value(7);
        if (level < 1. / 16384 || key + pitch < 0 || key + pitch > 127) break;
        const double ms = value(0) != 0.0 ? 60000 / bpm_ * value(2) * .25 * value(3) : value(1);
        const auto delay = std::max<std::int64_t>(1, std::llround(ms * .001 * rate_));
        auto& copy = v.output[v.count];
        copy = e;
        copy.dim = static_cast<std::uint16_t>(key + pitch);
        copy.paramId = out_->owner;
        copy.noteId = (std::uint64_t{out_->owner} << 32) | nextId_;
        copy.value = level;
        nextId_ += 1024;
        v.delay[v.count++] = delay;
        int repeats = feedback > 0 ? static_cast<int>(std::floor(std::log((1. / 16384) / level) /
                                                                  std::log(feedback))) : 0;
        if (pitch > 0) repeats = std::min(repeats, (127 - copy.dim) / pitch);
        if (pitch < 0) repeats = std::min(repeats, copy.dim / -pitch);
        v.echo = {delay, std::clamp(repeats, 0, 1022), pitch, feedback};
        break;
    }
    case Kind::Arpeggiator: {
        v.started = origin_ + e.frame;
        if (!running_ || value(9) == 1) {
            running_ = true;
            step_ = 0;
            permutationSize_ = 0;
            next_ = static_cast<double>(v.started);
            if (value(1) != 0.0 && playing_) {
                const auto interval = period();
                const auto phase = std::fmod(grid_ + e.frame, interval);
                if (phase > .5) next_ += interval - phase;
            }
        }
        break;
    }
    case Kind::CCControl: {
        append(key, e.value);
        break;
    }
    case Kind::Monitor: {
        append(key, e.value);
        break;
    }
    case Kind::MPE: {
        append(key, e.value);
        v.smoothed = {0, value(12), value(13)};
        v.onset = value(13);
        break;
    }
    case Kind::Pitch: {
        key = transpose(key, static_cast<int>(value(0)));
        const int lo = static_cast<int>(value(1)),
                  hi = std::min(127, lo + static_cast<int>(value(2)));
        const int mode = static_cast<int>(value(3));
        if (mode == 1) {
            while (key < lo)
                key += 12;
            while (key > hi)
                key -= 12;
        }
        if (mode == 2)
            key = std::clamp(key, lo, hi);
        if (key >= lo && key <= hi)
            append(key, e.value);
        break;
    }
    }
}

std::size_t MidiNotes::arpIndex(int style, std::size_t total, std::size_t step) noexcept {
    if (total == 1) return 0;
    const auto index = step % total;
    const auto bounce = [](std::size_t n, std::size_t at) {
        if (n == 1) return std::size_t{0};
        const auto cycle = 2 * n - 2;
        at %= cycle;
        return at < n ? at : cycle - at;
    };
    const auto converge = [total](std::size_t at) { return at % 2 ? total - 1 - at / 2 : at / 2; };
    switch (style) {
    case 1: return total - 1 - index;
    case 2: return bounce(total, step);
    case 3: return total - 1 - bounce(total, step);
    case 4: return (step / total) % 2 ? total - 1 - index : index;
    case 5: return (step / total) % 2 ? index : total - 1 - index;
    case 6: return converge(index);
    case 7: return converge(total - 1 - index);
    case 8: return converge(bounce(total, step));
    case 9: case 10:
        return step % 2 ? total - 1 : style == 9 ? step / 2 % (total - 1) : bounce(total - 1, step / 2);
    case 11: case 12:
        return step % 2 ? 1 + (style == 11 ? step / 2 % (total - 1) : bounce(total - 1, step / 2)) : 0;
    case 15: return static_cast<std::size_t>(random() * static_cast<double>(total));
    case 16: case 17:
        if (permutationSize_ != total || (style == 16 && !index)) {
            permutationSize_ = total;
            for (std::size_t i = 0; i < total; ++i) permutation_[i] = i;
            for (std::size_t i = total; i > 1; --i)
                std::swap(permutation_[i-1], permutation_[static_cast<std::size_t>(random() * static_cast<double>(i))]);
        }
        return permutation_[index];
    default: return index;
    }
}

void MidiNotes::arpUntil(int end) noexcept {
    while (running_ && std::llround(next_) < origin_ + end) {
        const auto tick = std::llround(next_);
        const auto interval = std::max(1., period());
        next_ += interval;
        std::array<Voice*, HeldNotes::kCapacity> order{};
        std::size_t held = 0;
        for (auto& v : voices_) {
            if (v.released && value(5) == 0.0) v.active = false;
            if (v.active) order[held++] = &v;
        }
        if (!held) { running_ = false; return; }
        const int style = static_cast<int>(value(0));
        std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(held), [style](auto* a, auto* b) {
            if (style != 13 && a->input.dim != b->input.dim) return a->input.dim < b->input.dim;
            return a->started == b->started ? a < b : a->started < b->started;
        });
        const auto total = held * (1 + static_cast<std::size_t>(value(7)));
        const auto beat = std::floor((grid_ + static_cast<double>(tick - origin_)) * bpm_ / (60 * rate_));
        if (value(9) == 2 && beat != lastBeat_) step_ = 0;
        lastBeat_ = beat;
        const auto cycles = style == 14 ? step_ : step_ / total;
        if (value(10) != 0.0 && cycles >= static_cast<std::size_t>(value(10))) continue;
        const auto play = [&](std::size_t index) {
            auto& voice = *order[index % held];
            auto on = voice.input;
            const int key = transpose(on.dim, static_cast<int>(index / held) * static_cast<int>(value(6)));
            if (key < 0 || key > 127) return;
            on.frame = static_cast<int>(tick - origin_);
            on.dim = static_cast<std::uint16_t>(key);
            on.noteId = (std::uint64_t{out_->owner} << 32) | nextId_++;
            on.paramId = out_->owner;
            if (value(12) > 0)
                on.value = value(11) + (on.value - value(11)) *
                           std::exp(-static_cast<double>(tick - voice.started) / (rate_ * value(12) * .001));
            voice.count = 1;
            voice.output[0] = on;
            emit(on);
            for (std::size_t i = 0; i < voice.expression.size(); ++i)
                if (voice.hasExpression[i]) {
                    auto expression = voice.expression[i];
                    expression.frame = on.frame;
                    expression.noteId = on.noteId;
                    emit(expression);
                }
            on.type = EventType::NoteOff;
            emit(on, std::max<std::int64_t>(1, std::llround(interval * value(4))));
        };
        if (style == 14) {
            for (std::size_t i = 0; i < total; ++i) play(i);
        } else play(arpIndex(style, total, step_ + static_cast<std::size_t>(value(8))));
        ++step_;
    }
}

void MidiNotes::lengthNote(Voice& voice, const Event& trigger) noexcept {
    if (!voice.count) return;
    auto on = voice.output[0];
    on.frame = trigger.frame;
    if (voice.triggerOff) {
        on.value += (trigger.value - on.value) * value(5);
        if (value(6) > 0)
            on.value *= std::exp(-static_cast<double>(origin_ + trigger.frame - voice.started) /
                                 (rate_ * value(6) * .001));
    }
    if (on.value <= 0) return;
    emit(on);
    if (voice.latch) {
        voice.latched = true;
    } else {
        const double ms = (value(1) > 0 ? 60000 / bpm_ * value(3) : value(2)) * value(4) *
                          std::exp2(value(7) * (60 - on.dim) / 12.);
        on.type = EventType::NoteOff;
        on.value = 0;
        emit(on, std::max<std::int64_t>(1, std::llround(ms * .001 * rate_)));
    }
}

void MidiNotes::mpe(Voice& v, Event e, bool update) noexcept {
    const auto i = e.dim;
    const auto at = origin_ + e.frame;
    if (update) {
        if (v.hasExpression[i] && at > v.changed[i]) {
            const auto prev = v.expression[i].value;
            const double prevMs = i == 2 && value(5) == 2 ? 0 : value(prev > v.smoothed[i] ? 3 : 4);
            if (prevMs > 0)
                v.smoothed[i] = prev + (v.smoothed[i] - prev) *
                                std::exp(-static_cast<double>(at - v.changed[i]) / (prevMs * .001 * rate_));
            else
                v.smoothed[i] = prev;
        }
        if (i == 0) e.value *= value(0);
        else e.value = std::pow(std::clamp(e.value, 0., 1.), value(i));
        if (i == 2 && !v.captured) {
            v.onset = e.value;
            v.captured = true;
        }
        if (i == 2 && value(5) == 1) e.value = std::clamp(e.value - v.onset + .5, 0., 1.);
        if (i == 2 && value(5) == 2) e.value = v.onset;
        v.expression[i] = e;
        v.changed[i] = v.hasExpression[i] ? at : at - 1;
    }
    const auto target = e.value;
    const double ms = i == 2 && value(5) == 2 ? 0 : value(target > v.smoothed[i] ? 3 : 4);
    if (ms > 0)
        e.value += (v.smoothed[i] - target) * std::exp(-static_cast<double>(at - v.changed[i]) / (ms * .001 * rate_));
    v.changed[i] = at;
    v.smoothed[i] = e.value;
    v.hasExpression[i] = std::abs(e.value - target) > 1.e-9;
    if (i && value(6) != 0.0) e.dim = static_cast<std::uint16_t>(3 - i);
    if (i == 1 && value(7) != 0.0) e.dim = 2;
    if (i == 2 && value(8) != 0.0) e.dim = 1;
    emit(e);
    if (value(i == 0 ? 11 : i == 1 ? 9 : 10) != 0.0) {
        e.noteId = 0;
        e.dim = i;
        if (i == 2) {
            e.type = EventType::Controller;
            e.paramId = 1;
        }
        emit(e);
    }
}

// Sample-positioned changes immediately, then the branch's 500 Hz MPE cadence.
void MidiNotes::mpeUntil(int end) noexcept {
    while (nextControl_ < origin_ + end) {
        for (auto& v : voices_) {
            if (!v.active) continue;
            for (std::size_t i = 0; i < 3; ++i) {
                if (!v.hasExpression[i] || v.changed[i] == nextControl_) continue;
                auto e = v.expression[i];
                e.frame = static_cast<int>(nextControl_ - origin_);
                mpe(v, e, false);
            }
        }
        nextControl_ += std::max<std::int64_t>(1, static_cast<std::int64_t>(rate_ / 500));
    }
}

void MidiNotes::releaseLatched(int frame) noexcept {
    for (auto& voice : voices_) {
        if (!voice.active || !voice.latch) continue;
        if (voice.latched) {
            auto off = voice.output[0];
            off.type = EventType::NoteOff;
            off.frame = frame;
            emit(off);
            voice.active = false;
        } else if (value(8) == 0) {
            // A release-triggered chord is still waiting for its last key.
            // Keep only held keys, so each release can trigger its timed note.
            voice.latch = false;
            if (voice.released) voice.active = false;
        }
    }
}

void MidiNotes::updateParameter(std::size_t index, double normalized, int frame) noexcept {
    const bool latched = kind_ == Kind::NoteLength && index == 8 && value(8) > 0;
    current_[index] = normalized;
    if (latched && value(8) == 0) releaseLatched(frame);
}

void MidiNotes::handle(const Event& e) noexcept {
    if (e.type == EventType::ParamValue && e.paramId && e.paramId <= specs_.size() && std::isfinite(e.value)) {
        updateParameter(e.paramId - 1, std::clamp(e.value, 0., 1.), e.frame);
        if (kind_ == Kind::CCControl) controls(e.frame);
        return;
    }
    if (!isNoteStream(e.type)) return;
    if (kind_ == Kind::Monitor) observe(e);
    if (kind_ == Kind::CCControl && e.type == EventType::Controller && e.paramId < 128 && value(31) != 0.0) {
        const int index = 1 + 2 * static_cast<int>(value(31));
        const auto learn = [&](int i, double n) {
            current_[static_cast<std::size_t>(i)] = n;
            values_[static_cast<std::size_t>(i)].store(n, std::memory_order_relaxed);
            broadcastParam(i, ParamEventKind::Value, n);
        };
        learn(index, e.paramId / 127.);
        learn(31, 0);
    }
    if (e.type == EventType::Controller || e.type == EventType::ProgramChange ||
        (e.type == EventType::NoteExpression && !e.noteId)) {
        emit(e);
        return;
    }
    if (e.type == EventType::NoteOn) {
        if (kind_ == Kind::Arpeggiator && std::none_of(voices_.begin(), voices_.end(),
                [](const Voice& v) { return v.active && !v.released; })) {
            for (auto& v : voices_) v.active = false;
            running_ = false;
        }
        if (kind_ == Kind::NoteLength) releaseLatched(e.frame);
        for (auto& voice : voices_) {
            if (voice.active) continue;
            attack(e, voice);
            if (kind_ == Kind::NoteLength) {
                if (voice.triggerOff) return;
                lengthNote(voice, e);
                return;
            }
            for (std::size_t i = 0; i < voice.count; ++i)
                emit(voice.output[i], voice.delay[i], voice.delay[i] ? &voice.echo : nullptr);
            return;
        }
        ++rejected_;
        return;
    }
    for (auto& voice : voices_) {
        if (!voice.active || voice.input.channel != e.channel || voice.input.noteId != e.noteId ||
            (!e.noteId && voice.input.dim != e.dim)) continue;
        if (kind_ == Kind::Arpeggiator) {
            if (e.type == EventType::NoteOff) {
                if (voice.released) continue;
                voice.released = true;
                if (value(5) == 0.0) voice.active = false;
                return;
            }
            if (e.dim < voice.expression.size()) {
                voice.expression[e.dim] = e;
                voice.hasExpression[e.dim] = true;
            }
        }
        if (kind_ == Kind::NoteLength && e.type == EventType::NoteOff) {
            if (voice.released) continue;
            voice.released = true;
            if (voice.triggerOff && voice.latch) {
                for (const auto& v : voices_)
                    if (v.active && v.triggerOff && v.latch && !v.released) return;
                for (auto& v : voices_)
                    if (v.active && v.triggerOff && v.latch && !v.latched) {
                        lengthNote(v, e);
                        if (!v.latched) v.active = false;
                    }
            } else {
                if (voice.triggerOff) lengthNote(voice, e);
                if (!voice.latched) voice.active = false;
            }
            return;
        }
        for (std::size_t i = 0; i < voice.count; ++i) {
            if (e.type == EventType::NoteExpression && kind_ == Kind::Chord && value(18) == 0) break;
            auto mapped = e;
            mapped.noteId = voice.output[i].noteId;
            if (kind_ == Kind::MPE && e.type == EventType::NoteExpression && e.dim < 3) {
                mpe(voice, mapped, true);
                return;
            }
            if (e.type == EventType::NoteOff) {
                if (kind_ == Kind::Velocity && value(0) != 0) mapped.value = std::max(0., velocity(e.value));
                mapped.dim = voice.output[i].dim;
                mapped.paramId = out_->owner;
            }
            auto repeat = voice.echo;
            if (kind_ == Kind::NoteEcho && voice.delay[i] && e.type == EventType::NoteExpression) {
                if (value(8) == 0.0) continue;
                repeat.decay = value(e.dim == 0 ? 11 : e.dim == 1 ? 9 : 10);
                mapped.value *= repeat.decay;
            }
            emit(mapped, voice.delay[i], voice.delay[i] ? &repeat : nullptr);
        }
        if (e.type == EventType::NoteOff) voice.active = false;
        return;
    }
}

void MidiNotes::process(const NodeIo& io) noexcept {
    passThrough(io);
    if (!io.noteOutput) return;
    out_ = io.noteOutput;
    origin_ = clock_ - io.blockOffset;
    position_ = origin_;
    if (io.transport) {
        const auto& t = *io.transport;
        const auto sample = io.deviceTransport ? io.deviceTransport->sample : t.timelineSample + io.blockOffset;
        if (t.bpm > 0 && std::isfinite(t.bpm)) bpm_ = t.bpm;
        if (playing_ && (!t.playing || sample != expected_ || t.transportRevision != revision_)) reset(io.blockOffset);
        playing_ = t.playing;
        revision_ = t.transportRevision;
        expected_ = sample + io.frames;
        if (playing_) position_ = sample - io.blockOffset;
    }
    const auto* scales = io.transport && io.transport->scales ? io.transport->scales : (scale_ ? &*scale_ : nullptr);
    if (scaleIndex_ < specs_.size() && scales && io.deviceTransport) {
        const auto ticks = std::llround(io.deviceTransport->quarterNotes * textproj::kPPQ);
        if (const auto* context = scales->atTicks(ticks))
            if (const auto* key = context->scale()) {
                root_ = static_cast<int>(key->root);
                mask_ = static_cast<int>(key->mask);
            }
    }
    for (std::size_t i = 0; i < specs_.size(); ++i) {
        const auto edit = edits_[i].load(std::memory_order_acquire);
        if (edit != applied_[i]) {
            applied_[i] = edit;
            updateParameter(i, values_[i].load(std::memory_order_relaxed), io.blockOffset);
        }
    }
    if (kind_ == Kind::CCControl) controls(io.blockOffset);
    if (kind_ == Kind::Arpeggiator) {
        grid_ = io.deviceTransport ? io.deviceTransport->quarterNotes * rate_ * 60 / bpm_ - io.blockOffset
                                   : static_cast<double>(position_);
        for (const auto& e : io.events) {
            arpUntil(e.frame);
            handle(e);
        }
        arpUntil(io.blockOffset + io.frames);
    } else if (kind_ == Kind::MPE) {
        if (nextControl_ < clock_) nextControl_ = clock_;
        for (const auto& e : io.events) {
            mpeUntil(e.frame);
            handle(e);
        }
        mpeUntil(io.blockOffset + io.frames);
    } else {
        for (const auto& e : io.events) handle(e);
    }
    flush(io);
    clock_ += io.frames;
    out_ = nullptr;
}

std::vector<std::uint8_t> MidiNotes::saveState(const std::string &role) const {
    if (role != "component")
        return {};
    nlohmann::json j = {{"version", 1}, {"uid", identity_.uid}};
    for (std::size_t i = 0; i < specs_.size(); ++i)
        j["parameters"][specs_[i].descriptor.id] = values_[i].load(std::memory_order_relaxed);
    return nlohmann::json::to_cbor(j);
}
bool MidiNotes::loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) {
    if (role != "component" || bytes.size() > 65536)
        return false;
    try {
        const auto j = json_reader::fromCbor(bytes);
        if (j.at("version") != 1 || j.at("uid") != identity_.uid)
            return false;
        std::array<double, 64> pending{};
        for (std::size_t i = 0; i < specs_.size(); ++i) {
            const double n = j.at("parameters").at(specs_[i].descriptor.id).get<double>();
            if (!std::isfinite(n) || n < 0 || n > 1)
                return false;
            pending[i] = n;
        }
        for (std::size_t i = 0; i < specs_.size(); ++i)
            if (specs_[i].descriptor.automatable)
                setParam(specs_[i].descriptor.id, ParamValue::fromNormalized(pending[i]));
        return true;
    } catch (const nlohmann::json::exception &) {
        return false;
    }
}
} // namespace

std::unique_ptr<DeviceInstance> makeMidiEffect(const engine::DeviceRequest& request) {
    for (const auto& def : definitions)
        if (request.ref->uid == std::string("org.adidaw.builtin.") + def.slug)
            return std::make_unique<MidiNotes>(def, request);
    return {};
}
} // namespace adi::device
