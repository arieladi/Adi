// SPDX-License-Identifier: GPL-3.0-or-later
#include "adi/json_reader.hpp"
#include "sampler.hpp"
#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
namespace adi::device {
Sampler::Sampler() {
    initialise();
    prepare(48000, 4096);
}
Sampler::Sampler(SlotBacked) {
    initialise();
    slotMode_ = true;
    for (auto &engine : slotEngines_) {
        engine = std::make_unique<OneShot>();
        applyZone(*engine, Zone{});
    }
    slotZones_.publish(std::make_unique<SlotZones>());
    prepare(48000, 4096);
}
void Sampler::initialise() {
    OneShot source;
    for (int i : {OneShot::Volume,    OneShot::Transpose,  OneShot::Attack,   OneShot::Decay,
                  OneShot::Sustain,   OneShot::Release,    OneShot::Voices,   OneShot::Retrigger,
                  OneShot::FilterOn,  OneShot::FilterType, OneShot::Slope,    OneShot::Cutoff,
                  OneShot::Resonance, OneShot::LfoOn,      OneShot::LfoShape, OneShot::LfoRate,
                  OneShot::LfoSync,   OneShot::LfoBeat,    OneShot::LfoPitch, OneShot::LfoVolume,
                  OneShot::LfoPan,    OneShot::LfoFilter, OneShot::VelToVol}) {
        params_.push_back(*source.paramAt(i));
        destinations_.push_back(static_cast<std::uint32_t>(i));
    }
    ParamDescriptor select;
    select.id = "sample_select";
    select.name = "Sample Select";
    select.hasRealRange = true;
    select.minReal = 0;
    select.maxReal = 127;
    select.domain = ParamDomain::Real;
    select.defaultValue = ParamValue::withReal(0, 0);
    params_.push_back(select);
    destinations_.push_back(OneShot::Count);
    for (std::size_t i = 0; i < params_.size(); ++i)
        values_[i].store(params_[i].defaultValue.normalized);
}
bool Sampler::setParamAt(std::size_t index, double normalized) noexcept {
    if (index >= params_.size() || !std::isfinite(normalized)) {
        return false;
    }
    const auto &p = params_[index];
    const double r = real(p, normalized);
    const double n = p.maxReal > p.minReal ? (r - p.minReal) / (p.maxReal - p.minReal) : 0;
    values_[index].store(std::clamp(n, 0., 1.), std::memory_order_relaxed);
    return true;
}
const ParamDescriptor *Sampler::paramAt(std::int32_t i) const noexcept {
    return i >= 0 && static_cast<std::size_t>(i) < params_.size()
               ? &params_[static_cast<std::size_t>(i)]
               : nullptr;
}
ParamValue Sampler::getParam(const std::string &id) const noexcept {
    for (std::size_t i = 0; i < params_.size(); ++i)
        if (params_[i].id == id) {
            const double n = values_[i].load(std::memory_order_relaxed);
            return ParamValue::withReal(n, real(params_[i], n));
        }
    return {};
}
double Sampler::real(const ParamDescriptor &p, double normalized) noexcept {
    const double r = p.minReal + std::clamp(normalized, 0., 1.) * (p.maxReal - p.minReal);
    return p.stepCount > 0 ? std::round(r) : r;
}
bool Sampler::setParam(const std::string &id, const ParamValue &v) {
    if (!std::isfinite(v.normalized))
        return false;
    for (std::size_t i = 0; i < params_.size(); ++i)
        if (params_[i].id == id) {
            // Canonical, as OneShot stores it: a stepped control lands on a step.
            const auto &p = params_[i];
            const double r = real(p, v.normalized);
            const double n = p.maxReal > p.minReal ? (r - p.minReal) / (p.maxReal - p.minReal) : 0;
            values_[i].store(std::clamp(n, 0., 1.), std::memory_order_relaxed);
            return true;
        }
    return false;
}
bool Sampler::valid(const Zone &z) noexcept {
    for (const auto &r : {z.key, z.velocity, z.select})
        if (!std::isfinite(r.low) || !std::isfinite(r.high) || !std::isfinite(r.fadeLow) ||
            !std::isfinite(r.fadeHigh) || r.low < 0 || r.high > 127 || r.high < r.low ||
            r.fadeLow < 0 || r.fadeHigh < 0 || r.fadeLow + r.fadeHigh > r.high - r.low)
            return false;
    for (double v : {z.start, z.end, z.loopStart, z.crossfade, z.gainDb, z.pan, z.detune})
        if (!std::isfinite(v))
            return false;
    return z.root >= 0 && z.root <= 127 && z.start >= 0 && z.end <= 1 && z.end > z.start &&
           z.loopStart >= z.start && z.loopStart < z.end && z.crossfade >= 0 && z.crossfade <= 1 &&
           z.gainDb >= -90 && z.gainDb <= 24 && std::abs(z.pan) <= 1 && std::abs(z.detune) <= 50;
}
double Sampler::weight(const Range &r, double x, bool power) noexcept {
    if (x < r.low || x > r.high)
        return 0;
    double w = 1;
    if (r.fadeLow > 0)
        w = std::min(w, (x - r.low) / r.fadeLow);
    if (r.fadeHigh > 0)
        w = std::min(w, (r.high - x) / r.fadeHigh);
    return power ? std::sin(w * 1.5707963267948966) : w;
}
void Sampler::applyZone(OneShot &engine, const Zone &z) noexcept {
    engine.setRootKey(z.root);
    engine.setRealAt(OneShot::Mode, 0);
    engine.setRealAt(OneShot::Snap, 0);
    engine.setRealAt(OneShot::Start, z.start * 100);
    engine.setRealAt(OneShot::End, z.end * 100);
    engine.setRealAt(OneShot::Length, 100);
    engine.setRealAt(OneShot::LoopOn, z.loop ? 1 : 0);
    engine.setRealAt(OneShot::LoopLength, 100 * (z.end - z.loopStart) / (z.end - z.start));
    engine.setRealAt(OneShot::Fade, z.crossfade * 100);
    engine.setRealAt(OneShot::Detune, z.detune);
    engine.setRealAt(OneShot::Gain, 0);
}
bool Sampler::publishSlotZones(std::span<const Zone, kSlots> zones) {
    if (!slotMode_) {
        return false;
    }
    auto table = std::make_unique<SlotZones>();
    for (std::size_t i = 0; i < kSlots; ++i) {
        if (!valid(zones[i]) || !zones[i].samples.empty()) {
            return false;
        }
        table->zones[i] = zones[i];
    }
    slotZones_.publish(std::move(table));
    return true;
}
void Sampler::resetVoices() noexcept {
    midiChannels_ = {};
    if (slotMode_) {
        for (auto &engine : slotEngines_) {
            if (engine) {
                engine->resetVoices();
            }
        }
        return;
    }
    engine::SnapshotPublisher<Bank>::AudioRead bank(publisher_);
    if (bank.valid()) {
        for (const auto &layer : bank->layers) {
            layer.engine->resetVoices();
        }
    }
}
void Sampler::configure(Layer &l) {
    auto set = [&](int i, double real) {
        const auto *p = l.engine->paramAt(i);
        l.engine->setParam(
            p->id, ParamValue::fromNormalized((real - p->minReal) / (p->maxReal - p->minReal)));
    };
    const auto &z = l.zone;
    l.engine->setRootKey(z.root);
    set(OneShot::Mode, 0);
    set(OneShot::Snap, 0); // a zone's points are exact; Live's per-zone Snap is unread
    set(OneShot::Start, z.start * 100);
    set(OneShot::End, z.end * 100);
    set(OneShot::Length, 100);
    set(OneShot::LoopOn, z.loop ? 1 : 0);
    set(OneShot::LoopLength, 100 * (z.end - z.loopStart) / (z.end - z.start));
    set(OneShot::Fade, z.crossfade * 100);
    set(OneShot::Detune, z.detune);
    set(OneShot::Gain, 0);
    l.engine->prepare(rate_, maxFrames_);
    l.engine->reserveNoteGains(std::max(events_.size(), kEventCapacity));
}
void Sampler::publish(std::unique_ptr<Bank> bank) {
    messageBank_ = bank.get();
    publisher_.publish(std::move(bank));
    publisher_.collect();
}
bool Sampler::publishZones(std::span<const Zone> zones) {
    if (slotMode_ || zones.size() > 32)
        return false;
    auto bank = std::make_unique<Bank>();
    std::size_t total = 0;
    for (const auto &z : zones) {
        if (!valid(z))
            return false;
        total += z.samples.size();
        if (total > 32 * 1024 * 1024)
            return false;
        Layer l;
        l.zone = z;
        l.engine = std::make_unique<OneShot>();
        if (!l.engine->publishSample(z.samples, z.channels, z.sampleRate))
            return false;
        l.zone.samples.clear();
        l.zone.samples.shrink_to_fit();
        configure(l);
        bank->layers.push_back(std::move(l));
    }
    publish(std::move(bank));
    return true;
}
void Sampler::prepare(double rate, std::int32_t frames) {
    rate = std::isfinite(rate) && rate >= 1000 && rate <= 768000 ? rate : 48000;
    frames = std::max(1, frames);
    // Idempotent (ADR-0090 d5): the same format again keeps sounding voices.
    if (prepared_ && rate == rate_ && frames == maxFrames_)
        return;
    prepared_ = true;
    rate_ = rate;
    maxFrames_ = frames;
    scratch_.resize(static_cast<std::size_t>(maxFrames_) * 2);
    // The graph's capacity for a block, or the hosted MIDI's, whichever is
    // larger, plus one ParamMod per parameter pushed ahead of them.
    events_.resize(std::max(static_cast<std::size_t>(engine::Graph::deriveEventCapacity(
                                rate_, maxFrames_, 32)),
                            kEventCapacity) +
                   params_.size());
    modulation_.fill(0);
    midiChannels_ = {};
    if (messageBank_)
        for (auto &l : messageBank_->layers) {
            // A Sampler that prepares afresh prepares its layers afresh: their
            // own prepare() is idempotent now (DF-E37 f).
            l.engine->release();
            l.engine->prepare(rate_, maxFrames_);
            l.engine->reserveNoteGains(events_.size());
        }
    for (auto &engine : slotEngines_) {
        if (engine) {
            engine->release();
            engine->prepare(rate_, maxFrames_);
            engine->reserveNoteGains(events_.size());
        }
    }
}
void Sampler::playLayer(const engine::NodeIo &io, OneShot &engine, const Zone &z,
                        const std::array<double, OneShot::Count> &initial,
                        const OneShot::PreparedSample *sample, std::uint64_t generation,
                        bool slot) noexcept {
    engine.setMidiChannels(midiChannels_);
    engine.setMpeZone(mpeAllowed_, explicitMpeMaster_, explicitMpeMembers_);
    // This block's values, by index: no string lookup per layer (DEV-21).
    for (std::size_t i = 0; i + 1 < params_.size(); ++i) {
        engine.setParamAt(static_cast<int>(destinations_[i]), initial[i]);
    }
    engine::EventList events(events_.data(), static_cast<int>(events_.size()));
    for (std::size_t i = 0; i + 1 < params_.size(); ++i) {
        engine::Event e;
        e.type = engine::EventType::ParamMod;
        e.frame = io.blockOffset;
        e.paramId = destinations_[i];
        e.value = modulation_[i];
        events.push(e);
    }
    double select = initial[params_.size() - 1], selectMod = modulation_[params_.size() - 1];
    const engine::Event *lostData = nullptr;
    bool notes = false;  // a note-on this layer takes this block
    for (const auto &input : io.events) {
        auto e = input;
        if (e.type == engine::EventType::ParamValue || e.type == engine::EventType::ParamMod) {
            if (e.paramId >= params_.size() || !std::isfinite(e.value)) {
                continue;
            }
            if (e.paramId == params_.size() - 1) {
                if (e.type == engine::EventType::ParamValue) {
                    select = std::clamp(e.value, 0., 1.);
                } else {
                    selectMod = e.value;
                }
                continue;
            }
            e.paramId = destinations_[e.paramId];
        } else if (e.type == engine::EventType::NoteOn && e.value > 0) {
            if (e.frame >= io.blockOffset + io.frames || e.dim > 127 || !std::isfinite(e.value) ||
                static_cast<std::size_t>(e.channel) >= midiChannels_.size()) {
                continue;
            }
            const double w = weight(z.key, e.dim, z.constantPower) *
                             weight(z.velocity, e.value * 127, z.constantPower) *
                             weight(z.select, std::clamp(select + selectMod, 0., 1.) * 127,
                                    z.constantPower);
            if (w <= 0) {
                continue;
            }
            // DF-E37 (e): the zone's weight is the voice's own gain, latched
            // at note-on -- not a scaled velocity, which Vel > Vol would
            // squeeze (0.825 for a 0.5 fade at 35 %). Queued only for a
            // note-on the layer will see, so later notes keep their own.
            if (events.size() < events.capacity() && engine.queueNoteGain(w)) {
                (void)events.push(e);
                notes = true;
            }
            continue;
        }
        // If a release cannot fit, discard this layer's segment and queued
        // onsets together so none of those onsets can get stuck.
        if (!events.push(e)) {
            if (!lostData && mpeAllowed_ && e.type == engine::EventType::Controller &&
                e.paramId == 6 && (e.channel == 0 || e.channel == 15))
                lostData = &input;
            if (e.type == engine::EventType::NoteOff ||
                (e.type == engine::EventType::Controller &&
                 ((e.paramId == 64 && e.value < .5) || e.paramId == 120 || e.paramId == 123))) {
                engine.resetVoices();
                return;
            }
        } else if (e.type == engine::EventType::NoteOn) {
            notes = true;  // a velocity-0 note-on still reaches the engine
        }
    }
    if (lostData) {
        // CC6 also sets unrelated parameters. Only replay the controller
        // history on overflow, including dropped RPN selectors in this block.
        auto state = midiChannels_;
        for (const auto &e : io.events) {
            if (e.type != engine::EventType::Controller || (e.channel != 0 && e.channel != 15))
                continue;
            const auto &master = state[e.channel];
            if (&e >= lostData && e.paramId == 6 && std::isfinite(e.value) &&
                master.rpnMsb == 0 && master.rpnLsb == 6) {
                engine.resetVoices();
                return;
            }
            OneShot::rememberMidiControl(state, e);
        }
    }
    float *channels[]{scratch_.data(), scratch_.data() + maxFrames_};
    auto child = io;
    child.out = channels;
    child.channels = 2;
    child.events = {events.begin(), events.size()};
    // A layer with no voice sounding and no note-on plays exact silence
    // (OneShot's own fast path): it is not mixed. 32 layers, most of them idle.
    const bool silent = !notes && !engine.sounding();
    if (slot) {
        engine.processPrepared(child, sample, generation);
    } else {
        engine.process(child);
    }
    if (silent) {
        return;
    }
    const double gain = std::pow(10., z.gainDb / 20.);
    if (io.out) {
        for (int c = 0; c < std::min(2, io.channels); ++c) {
            if (io.out[c]) {
                const auto g = gain * std::sqrt(1 + (c == 0 ? -z.pan : z.pan));
                for (int i = io.blockOffset; i < io.blockOffset + io.frames; ++i) {
                    io.out[c][i] += static_cast<float>(channels[c][i] * g);
                }
            }
        }
    }
}
void Sampler::process(const engine::NodeIo &io) noexcept {
    if (slotMode_ || io.frames <= 0 || io.blockOffset < 0 || io.blockOffset + io.frames > maxFrames_)
        return;
    if (io.out)
        for (int c = 0; c < io.channels; ++c)
            if (io.out[c])
                std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.f);
    engine::SnapshotPublisher<Bank>::AudioRead bank(publisher_);
    std::array<double, OneShot::Count> initial{};
    for (std::size_t i = 0; i < params_.size(); ++i)
        initial[i] = values_[i].load(std::memory_order_relaxed);
    if (bank.valid())
        for (const auto &layer : bank->layers)
            playLayer(io, *layer.engine, layer.zone, initial, nullptr, 0, false);
    rememberEvents(io.events);
}
void Sampler::processSlots(const engine::NodeIo &io,
                           std::span<const SlotSample, kSlots> slots) noexcept {
    if (!slotMode_ || io.frames <= 0 || io.blockOffset < 0 ||
        io.blockOffset + io.frames > maxFrames_) {
        return;
    }
    if (io.out) {
        for (int c = 0; c < io.channels; ++c) {
            if (io.out[c]) {
                std::fill_n(io.out[c] + io.blockOffset, io.frames, 0.f);
            }
        }
    }
    engine::SnapshotPublisher<SlotZones>::AudioRead table(slotZones_);
    if (!table.valid()) {
        return;
    }
    // A new zone table reshapes the layers here, on the audio thread, where
    // the layers' own state is read (setRootKey is a plain field).
    if (table->seq != slotZonesSeen_) {
        for (std::size_t i = 0; i < kSlots; ++i) {
            applyZone(*slotEngines_[i], table->zones[i]);
        }
        slotZonesSeen_ = table->seq;
    }
    std::array<double, OneShot::Count> initial{};
    for (std::size_t i = 0; i < params_.size(); ++i) {
        initial[i] = values_[i].load(std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < kSlots; ++i) {
        auto &engine = *slotEngines_[i];
        const auto &slot = slots[i];
        if (slot.sample == nullptr || slot.generation == 0) {
            // An empty slot takes no notes and queues no gains; one emptied
            // since the last call stops its voices.
            if (slotSeen_[i] != 0) {
                engine.resetVoices();
                slotSeen_[i] = 0;
            }
            continue;
        }
        slotSeen_[i] = slot.generation;
        playLayer(io, engine, table->zones[i], initial, slot.sample, slot.generation, true);
    }
    rememberEvents(io.events);
}
void Sampler::rememberEvents(engine::EventSpan events) noexcept {
    for (const auto &e : events) {
        if (engine::isNoteStream(e.type)) {
            OneShot::rememberMidiControl(midiChannels_, e);
            continue;
        }
        if (e.paramId < params_.size() && std::isfinite(e.value)) {
            if (e.type == engine::EventType::ParamValue) {
                values_[e.paramId].store(std::clamp(e.value, 0., 1.), std::memory_order_relaxed);
            } else if (e.type == engine::EventType::ParamMod) {
                modulation_[e.paramId] = e.value;
            }
        }
    }
}
std::vector<std::uint8_t> Sampler::saveState(const std::string &role) const {
    if (role != "component")
        return {};
    nlohmann::json j = {{"version", 1},
                        {"zones", nlohmann::json::array()},
                        {"parameters", nlohmann::json::array()}};
    for (std::size_t i = 0; i < params_.size(); ++i)
        j["parameters"].push_back(values_[i].load(std::memory_order_relaxed));
    if (messageBank_)
        for (const auto &l : messageBank_->layers) {
            const auto &z = l.zone;
            auto range = [](const Range &r) {
                return std::array{r.low, r.high, r.fadeLow, r.fadeHigh};
            };
            j["zones"].push_back(
                {{"key", range(z.key)},
                 {"velocity", range(z.velocity)},
                 {"select", range(z.select)},
                 {"root", z.root},
                 {"start", z.start},
                 {"end", z.end},
                 {"loopStart", z.loopStart},
                 {"fade", z.crossfade},
                 {"loop", z.loop},
                 {"power", z.constantPower},
                 {"gain", z.gainDb},
                 {"pan", z.pan},
                 {"detune", z.detune},
                 {"voice", nlohmann::json::binary(l.engine->saveState("component"))}});
        }
    return nlohmann::json::to_cbor(j);
}
bool Sampler::loadState(const std::string &role, const std::vector<std::uint8_t> &bytes) {
    if (role != "component" || bytes.size() > 160 * 1024 * 1024)
        return false;
    try {
        const auto j = json_reader::fromCbor(bytes);
        if (j.at("version") != 1 || j.at("zones").size() > 32 ||
            j.at("parameters").size() != params_.size())
            return false;
        auto values = j.at("parameters").get<std::vector<double>>();
        for (double v : values)
            if (!std::isfinite(v) || v < 0 || v > 1)
                return false;
        auto bank = std::make_unique<Bank>();
        for (const auto &a : j.at("zones")) {
            Layer l;
            auto &z = l.zone;
            auto range = [](const nlohmann::json &r) {
                auto v = r.get<std::array<double, 4>>();
                return Range{v[0], v[1], v[2], v[3]};
            };
            z.key = range(a.at("key"));
            z.velocity = range(a.at("velocity"));
            z.select = range(a.at("select"));
            z.root = a.at("root");
            z.start = a.at("start");
            z.end = a.at("end");
            z.loopStart = a.at("loopStart");
            z.crossfade = a.at("fade");
            z.loop = a.at("loop");
            z.constantPower = a.at("power");
            z.gainDb = a.at("gain");
            z.pan = a.at("pan");
            z.detune = a.at("detune");
            if (!valid(z))
                return false;
            l.engine = std::make_unique<OneShot>();
            if (!l.engine->loadState("component", a.at("voice").get_binary()))
                return false;
            configure(l);
            bank->layers.push_back(std::move(l));
        }
        for (std::size_t i = 0; i < values.size(); ++i)
            values_[i].store(values[i], std::memory_order_relaxed);
        publish(std::move(bank));
        return true;
    } catch (const nlohmann::json::exception &) {
        return false;
    }
}
} // namespace adi::device
