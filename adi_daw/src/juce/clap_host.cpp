// SPDX-License-Identifier: GPL-3.0-or-later
//
// See clap_host.hpp for why this file has no JUCE in it.

#include "juce/clap_host.hpp"
#include "juce/hosted_pair.hpp"
#include "adi/audio/io_audit.hpp"
#include "adi/engine/graph.hpp"
#include "adi/scan_batch.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
// Dynamic loading is the one genuinely platform-specific thing in a CLAP
// host, and it is three calls. Split here rather than behind a wrapper
// library: a wrapper for `LoadLibrary` versus `dlopen` is more code than
// the thing it wraps.
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <dlfcn.h>
#endif

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace adi::device {

namespace {
void stopClapProcessing(const clap_plugin_t* plugin, bool& processing) noexcept {
    if (processing && plugin->stop_processing) {
        const audio::CallbackScope callback;
        plugin->stop_processing(plugin);
    }
    processing = false;
}

std::int64_t transportFixedPoint(double position, std::int64_t factor) noexcept {
    const auto scaled = std::round(position * static_cast<double>(factor));
    constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
    constexpr auto minimum = std::numeric_limits<std::int64_t>::min();
    if (scaled >= static_cast<double>(maximum)) return maximum;
    if (scaled <= static_cast<double>(minimum)) return minimum;
    return static_cast<std::int64_t>(scaled);
}

clap_event_transport_t clapTransport(const engine::DeviceTransport& clock, double rate) noexcept {
    clap_event_transport_t transport{};
    transport.header.size = sizeof(transport);
    transport.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    transport.header.type = CLAP_EVENT_TRANSPORT;
    transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                      CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
    if (clock.playing) transport.flags |= CLAP_TRANSPORT_IS_PLAYING;
    if (clock.recording) transport.flags |= CLAP_TRANSPORT_IS_RECORDING; // SC-333
    transport.tempo = clock.bpm;
    transport.song_pos_beats = transportFixedPoint(clock.quarterNotes, CLAP_BEATTIME_FACTOR);
    transport.song_pos_seconds = transportFixedPoint(static_cast<double>(clock.sample) / rate, CLAP_SECTIME_FACTOR);
    transport.bar_start = transportFixedPoint(clock.barStart, CLAP_BEATTIME_FACTOR);
    transport.bar_number = static_cast<std::int32_t>(std::clamp<std::int64_t>(
        clock.bar, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()));
    transport.tsig_num = static_cast<std::uint16_t>(clock.numerator);
    transport.tsig_denom = static_cast<std::uint16_t>(clock.denominator);
    if (clock.looping) {
        transport.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
        transport.loop_start_beats = transportFixedPoint(clock.loopBeginQuarterNotes, CLAP_BEATTIME_FACTOR);
        transport.loop_end_beats = transportFixedPoint(clock.loopEndQuarterNotes, CLAP_BEATTIME_FACTOR);
        transport.loop_start_seconds = transportFixedPoint(static_cast<double>(clock.loopBegin) / rate, CLAP_SECTIME_FACTOR);
        transport.loop_end_seconds = transportFixedPoint(static_cast<double>(clock.loopEnd) / rate, CLAP_SECTIME_FACTOR);
    }
    return transport;
}
}  // namespace

clap_event_transport_t clapTransportEvent(const engine::DeviceTransport& clock, double rate) noexcept {
    return clapTransport(clock, rate);
}

// ---------------------------------------------------------------------------
// ClapEventList
// ---------------------------------------------------------------------------

void ClapEventList::reserve(std::int32_t n) {
    events_.clear();
    events_.reserve(static_cast<std::size_t>(n));
    cap_ = n;
    // Re-point the callback struct: `reserve` may reallocate, and `in_.ctx`
    // is a pointer to THIS rather than to the storage, so it stays valid.
    in_.ctx = this;
}

std::uint32_t ClapEventList::sizeCb(const clap_input_events_t* list) {
    const auto* self = static_cast<const ClapEventList*>(list->ctx);
    return static_cast<std::uint32_t>(self->events_.size());
}

const clap_event_header_t* ClapEventList::getCb(const clap_input_events_t* list,
                                                std::uint32_t index) {
    const auto* self = static_cast<const ClapEventList*>(list->ctx);
    if (index >= self->events_.size()) return nullptr;
    return &self->events_[index].hdr;
}

const clap_event_header_t* ClapEventList::at(std::int32_t i) const noexcept {
    if (i < 0 || i >= static_cast<std::int32_t>(events_.size())) return nullptr;
    return &events_[static_cast<std::size_t>(i)].hdr;
}

bool ClapEventList::add(const engine::Event& in, std::int32_t blockOffset,
                        std::int32_t segmentFrames) noexcept {
    if (cap_ > 0 && static_cast<std::int32_t>(events_.size()) >= cap_) {
        ++dropped_;
        return false;
    }

    // BLOCK-relative in, SEGMENT-relative out. See the header: this is
    // ADR-0078's trap one layer up, and a block with one segment cannot
    // show it because the offset is zero.
    const std::int32_t t = in.frame - blockOffset;
    if (t < 0) { ++outOfRange_; return false; }
    if (segmentFrames > 0 && t >= segmentFrames) { ++outOfRange_; return false; }
    const auto time = static_cast<std::uint32_t>(t);

    // Notes and expressions: the Clap dialect's rule, in ONE place (ADR-0099).
    // Channel 0 whatever the controller used -- ADR-0054's channel is
    // transport, and a CLAP plugin filtering on channel 0 would otherwise not
    // hear an MPE controller's notes. Expression is addressed by note id.
    if (engine::isNoteStream(in.type)) {
        static constexpr engine::ExpressionCaps nativeCaps{};
        engine::MpeOut o;
        if (!engine::noteExpressionOut(in, nativeCaps, o))
            return false;
        return addOut(o, o.kind == engine::MpeOut::Kind::Control ? ClapDialect::Midi : ClapDialect::Clap,
                      blockOffset, segmentFrames);
    }

    Slot slot{};
    switch (in.type) {
        case engine::EventType::NoteOn:
        case engine::EventType::NoteOff:
        case engine::EventType::NoteExpression:
        case engine::EventType::ProgramChange:
        case engine::EventType::Controller:
            return false;                 // handled above

        case engine::EventType::ParamValue:
        case engine::EventType::ParamMod: {
            slot.param = clap_event_param_value_t{};
            slot.param.header.size     = sizeof(clap_event_param_value_t);
            slot.param.header.time     = time;
            slot.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            // CLAP CARRIES MODULATION NATIVELY, and this is the line that says
            // so. ADR-0046 and ADR-0052: a modulation offset leaves the user's
            // stored value alone. On VST3 the host has to resolve the two into
            // one number and shadow the user's setting; here they are separate
            // event types and the plugin does it properly.
            slot.param.header.type = static_cast<std::uint16_t>(
                (in.type == engine::EventType::ParamMod) ? CLAP_EVENT_PARAM_MOD
                                                         : CLAP_EVENT_PARAM_VALUE);
            slot.param.header.flags = 0;
            slot.param.param_id  = static_cast<clap_id>(in.paramId);
            slot.param.cookie    = nullptr;
            slot.param.note_id   = engine::pluginNoteId(in.noteId);
            slot.param.port_index = -1;
            slot.param.channel    = -1;
            slot.param.key        = -1;
            slot.param.value      = in.value;
            break;
        }
    }

    events_.push_back(slot);
    return true;
}

ClapDialect resolveClapDialect(ClapDialectChoice choice, const ClapNotePorts& p) noexcept {
    if (!p.extension) return ClapDialect::Clap;
    if (!p.input) return ClapDialect::None;
    const auto has = [&p](std::uint32_t d) { return (p.supported & d) != 0; };
    switch (choice) {
        case ClapDialectChoice::Clap:    if (has(CLAP_NOTE_DIALECT_CLAP)) return ClapDialect::Clap; break;
        case ClapDialectChoice::MidiMpe: if (has(CLAP_NOTE_DIALECT_MIDI_MPE)) return ClapDialect::MidiMpe; break;
        case ClapDialectChoice::Midi:    if (has(CLAP_NOTE_DIALECT_MIDI)) return ClapDialect::Midi; break;
        case ClapDialectChoice::Auto:    break;
    }
    if (p.preferred == CLAP_NOTE_DIALECT_CLAP && has(CLAP_NOTE_DIALECT_CLAP)) return ClapDialect::Clap;
    if (p.preferred == CLAP_NOTE_DIALECT_MIDI_MPE && has(CLAP_NOTE_DIALECT_MIDI_MPE))
        return ClapDialect::MidiMpe;
    if (p.preferred == CLAP_NOTE_DIALECT_MIDI && has(CLAP_NOTE_DIALECT_MIDI)) return ClapDialect::Midi;
    if (has(CLAP_NOTE_DIALECT_CLAP)) return ClapDialect::Clap;
    if (has(CLAP_NOTE_DIALECT_MIDI_MPE)) return ClapDialect::MidiMpe;
    if (has(CLAP_NOTE_DIALECT_MIDI)) return ClapDialect::Midi;
    return ClapDialect::None;
}

bool ClapEventList::addOut(const engine::MpeOut& o, ClapDialect dialect,
                           std::int32_t blockOffset, std::int32_t segmentFrames) noexcept {
    using K = engine::MpeOut::Kind;
    if (dialect == ClapDialect::None) return false;
    if (cap_ > 0 && static_cast<std::int32_t>(events_.size()) >= cap_) {
        ++dropped_;
        return false;
    }
    const std::int32_t t = o.frame - blockOffset;
    if (t < 0) { ++outOfRange_; return false; }
    if (segmentFrames > 0 && t >= segmentFrames) { ++outOfRange_; return false; }
    const auto time = static_cast<std::uint32_t>(t);

    Slot slot{};
    if (dialect == ClapDialect::Clap) {
        switch (o.kind) {
            case K::NoteOn:
            case K::NoteOff:
                slot.note = clap_event_note_t{};
                slot.note.header.size     = sizeof(clap_event_note_t);
                slot.note.header.time     = time;
                slot.note.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                slot.note.header.type     = static_cast<std::uint16_t>(
                    o.kind == K::NoteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF);
                slot.note.header.flags    = 0;
                // A REAL note id, not -1: CLAP anchors note expression to it.
                slot.note.note_id    = engine::pluginNoteId(o.noteId);
                slot.note.port_index = 0;
                slot.note.channel    = static_cast<std::int16_t>(o.channel & 0x0F);
                slot.note.key        = o.key;
                slot.note.velocity   = o.value;       // a double, 0..1
                break;
            case K::Expression: {
                const std::int32_t id = clapExprFor(static_cast<ExpressionDim>(o.dim));
                if (id < 0) return false;
                slot.expr = clap_event_note_expression_t{};
                slot.expr.header.size     = sizeof(clap_event_note_expression_t);
                slot.expr.header.time     = time;
                slot.expr.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                slot.expr.header.type     = CLAP_EVENT_NOTE_EXPRESSION;
                slot.expr.header.flags    = 0;
                slot.expr.expression_id   = id;
                slot.expr.note_id    = engine::pluginNoteId(o.noteId);
                slot.expr.port_index = 0;
                slot.expr.channel    = static_cast<std::int16_t>(o.channel & 0x0F);
                // The note's own key when the route is tracking it, -1 (any)
                // when not: a plugin that matches on (channel, key) and not on
                // the id must still find ONE note on the one channel.
                slot.expr.key        = o.key;
                // NO CONVERSION for tuning: CLAP's TUNING is semitones, which
                // is what the engine carries. The plain value, not VST3's.
                slot.expr.value = (id == CLAP_NOTE_EXPRESSION_TUNING)
                                    ? semitonesToClapTuning(o.plain)
                                    : std::clamp(o.plain, 0.0, id == CLAP_NOTE_EXPRESSION_VOLUME ? 4.0 : 1.0);
                break;
            }
            case K::PolyPressure:
            case K::Control:
                return false;                  // not on the Clap dialect's route
        }
    } else {
        // Raw MIDI. The route already chose channels and words (ADR-0097);
        // this only lays out the bytes.
        std::array<std::uint8_t, 3> bytes{};
        if (engine::encodeMpeMidi1(o, bytes) == 0) return false;
        slot.midi = clap_event_midi_t{};
        slot.midi.header.size     = sizeof(clap_event_midi_t);
        slot.midi.header.time     = time;
        slot.midi.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        slot.midi.header.type     = CLAP_EVENT_MIDI;
        slot.midi.header.flags    = 0;
        slot.midi.port_index = 0;
        std::copy(bytes.begin(), bytes.end(), slot.midi.data);
    }
    events_.push_back(slot);
    return true;
}

void ClapEventList::sortByTime() noexcept {
    for (std::size_t i = 1; i < events_.size(); ++i) {
        const Slot key = events_[i];
        std::size_t j = i;
        while (j > 0 && events_[j - 1].hdr.time > key.hdr.time) {
            events_[j] = events_[j - 1];
            --j;
        }
        events_[j] = key;
    }
}

// ---------------------------------------------------------------------------
// ClapDevice
// ---------------------------------------------------------------------------

void ClapDevice::readNotePorts() {
    notePorts_ = ClapNotePorts{};
    // Checked field by field: mac found plugins that return an extension
    // struct with null function pointers inside.
    if (notePortsExt_ == nullptr || notePortsExt_->count == nullptr || notePortsExt_->get == nullptr)
        return;
    notePorts_.extension = true;
    noteOutputPort_ = notePortsExt_->count(plugin_, false) != 0;
    if (notePortsExt_->count(plugin_, true) == 0) return;
    clap_note_port_info_t info{};
    if (!notePortsExt_->get(plugin_, 0, true, &info)) return;
    notePorts_.input = true;
    notePorts_.supported = info.supported_dialects;
    notePorts_.preferred = info.preferred_dialect;
}

void ClapDevice::applyDialect(ClapDialectChoice choice) {
    appliedDialect_ = static_cast<std::uint8_t>(choice);
    dialect_ = resolveClapDialect(choice, notePorts_);
    engine::ExpressionCaps expressionCaps;
    expressionCaps.preservePitchWheelChannel = true;
    const auto zone = engine::MpeOutputZone::fromPacked(requestedMpeZone_.load(std::memory_order_acquire));
    router_.configure(routeFor(dialect_), expressionCaps, zone);
    expressionConfigBlock_ = 0;
    dialectInUse_.store(static_cast<std::uint8_t>(dialect_), std::memory_order_release);
}

bool ClapDevice::setExpressionRoute(engine::RouteChoice choice) noexcept {
    if (!loaded()) return false;
    const auto choose = [this](ClapDialectChoice requested, ClapDialect expected) {
        if (resolveClapDialect(requested, notePorts_) != expected) return false;
        setNoteDialect(requested);
        return true;
    };
    switch (choice) {
        case engine::RouteChoice::Auto:
            setNoteDialect(ClapDialectChoice::Auto);
            return true;
        case engine::RouteChoice::NoteExpression: return choose(ClapDialectChoice::Clap, ClapDialect::Clap);
        case engine::RouteChoice::MpeMidi: return choose(ClapDialectChoice::MidiMpe, ClapDialect::MidiMpe);
        case engine::RouteChoice::Plain: return choose(ClapDialectChoice::Midi, ClapDialect::Midi);
    }
    return false;
}

std::optional<engine::MpeOutputZone> ClapDevice::mpeOutputZone() const noexcept {
    if ((notePorts_.supported & CLAP_NOTE_DIALECT_MIDI_MPE) == 0) return std::nullopt;
    return engine::MpeOutputZone::fromPacked(requestedMpeZone_.load(std::memory_order_acquire));
}

bool ClapDevice::setMpeOutputZone(engine::MpeOutputZone zone) noexcept {
    if (!zone.valid() || !mpeOutputZone()) return false;
    requestedMpeZone_.store(zone.packed(), std::memory_order_release);
    return true;
}

bool ClapDevice::pushEvent(const engine::Event& e) noexcept {
    if (injectedUsed_ >= injected_.size()) { ++pendingDropped_; return false; }
    injected_[injectedUsed_++] = e;
    return true;
}

std::string ClapDevice::paramIdToText(clap_id id) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", static_cast<unsigned>(id));
    return buf;
}

bool ClapDevice::paramIdFromText(const std::string& s, clap_id& out) noexcept {
    if (s.size() != 8) return false;
    unsigned v = 0;
    for (char c : s) {
        v <<= 4;
        if (c >= '0' && c <= '9')      v |= static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<unsigned>(c - 'a' + 10);
        else return false;              // uppercase is NOT accepted: one
                                        // spelling per id, or two rows collide
    }
    out = static_cast<clap_id>(v);
    return true;
}

namespace {

/// Every declared port takes 64 bits, and there is at least one output. Only
/// where the layout may be read: the plug-in deactivated (audio-ports.h).
bool everyPortTakes64(const clap_plugin_t* plugin) {
    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(
        plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS));
    if (ports == nullptr || ports->count == nullptr || ports->get == nullptr) return false;
    constexpr std::uint32_t kMaxClapPorts = 64;
    std::uint32_t outputs = 0;
    for (bool isInput : {true, false}) {
        const std::uint32_t n = ports->count(plugin, isInput);
        if (n > kMaxClapPorts) return false;
        if (!isInput) outputs = n;
        for (std::uint32_t i = 0; i < n; ++i) {
            clap_audio_port_info_t info{};
            if (!ports->get(plugin, i, isInput, &info)) return false;
            if ((info.flags & CLAP_AUDIO_PORT_SUPPORTS_64BITS) == 0) return false;
        }
    }
    return outputs > 0;
}

}  // namespace

ClapDevice::ClapDevice(const clap_plugin_t* plugin, DeviceIdentity id)
    : plugin_(plugin), id_(std::move(id)) {
    if (plugin_ == nullptr) return;
    // Not active yet: the one moment before `prepare` the layout may be read,
    // and the graph asks `processesDouble` before it prepares its nodes.
    double64_ = everyPortTakes64(plugin_);
    paramsExt_ = static_cast<const clap_plugin_params_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_PARAMS));
    stateExt_ = static_cast<const clap_plugin_state_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_STATE));
    tailExt_ = static_cast<const clap_plugin_tail_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_TAIL));
    // ADR-0196. Optional by design: most plug-ins do not implement it, and a
    // null here simply means the plug-in's GUI will not light up.
    indicationExt_ = static_cast<const clap_plugin_param_indication_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_PARAM_INDICATION));
    latencyExt_ = static_cast<const clap_plugin_latency_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_LATENCY));
    notePortsExt_ = static_cast<const clap_plugin_note_ports_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_NOTE_PORTS));
    // ADR-0099: the plugin is not active yet, which is when the spec allows
    // the note-port scan.
    readNotePorts();
    applyDialect(ClapDialectChoice::Auto);
    // The output-event sink exists from construction, not from prepare: a
    // parameter set before activation is flushed (ADR-0123), and flush hands
    // the plugin this sink.
    outEvents_.ctx = this;
    outEvents_.try_push = &ClapDevice::outPush;

    // Read once, here, on the message thread. `desc` is required by the spec
    // and checked anyway: mac found plugins that return a non-null extension
    // struct with null function pointers inside, and a required field is the
    // same promise.
    if (plugin_->desc != nullptr)
        for (const char* const* f = plugin_->desc->features; f != nullptr && *f != nullptr; ++f)
            if (std::strcmp(*f, CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) instrument_ = true;

    readInputBusRoles();
    rescanParams();
}

void ClapDevice::readInputBusRoles() {
    mainInputBus_=0;keyInputBus_=-1;keyChannels_=0;
    if(!plugin_ || !plugin_->get_extension)return;
    const auto* ports=static_cast<const clap_plugin_audio_ports_t*>(plugin_->get_extension(plugin_,CLAP_EXT_AUDIO_PORTS));
    if(!ports || !ports->count || !ports->get)return;
    mainInputBus_=-1;
    const auto count=ports->count(plugin_,true);
    for(std::uint32_t i=0;i<count && i<64;++i) {
        clap_audio_port_info_t port{};
        if(!ports->get(plugin_,i,true,&port))continue;
        if((port.flags&CLAP_AUDIO_PORT_IS_MAIN)!=0) {
            if(mainInputBus_<0)mainInputBus_=static_cast<std::int32_t>(i);
        } else if(keyInputBus_<0 && port.channel_count>0 && port.channel_count<=64) {
            keyInputBus_=static_cast<std::int32_t>(i);keyChannels_=static_cast<std::int32_t>(port.channel_count);
        }
    }
}

void ClapDevice::adoptGlue(std::unique_ptr<ClapHostGlue> glue) noexcept {
    if(glue_)glue_->setStateDevice(nullptr);
    glue_=std::move(glue);
    if(glue_)glue_->setStateDevice(this);
}

ClapDevice::~ClapDevice() {
    if(auto editor=editor_.lock())editor->close();
    // Guard each CALL, never the whole body: an early return here would
    // skip destroy() and leak the plugin. The first version of this did
    // exactly that, by being pasted in from prepare().
    if (plugin_ == nullptr) return;
    if (activated_) {
        // Only what started: plugin.h makes stop_processing legal only while
        // processing, and a plug-in whose start_processing failed is active
        // but not processing -- the guard `prepare` and `release` have.
        stopClapProcessing(plugin_, processing_);
        if (plugin_->deactivate != nullptr) plugin_->deactivate(plugin_);
    }
    // DEFENSIVE, AND SAY SO: this line is NOT what closes the use-after-free.
    //
    // The ownership is. `glue_` is a member, so it is destroyed with this
    // device -- the glue cannot outlive the plugin it describes, and the
    // dangling pointer the old shape allowed is now unreachable rather than
    // merely unused. Removing this call and running the whole suite passes,
    // which is exactly what should be expected and is recorded here so the
    // next person does not read a planted-defect PASS as a hole in the tests.
    //
    // It stays because it costs a branch and makes the ordering explicit for
    // a reader, and because a future refactor that hands the glue somewhere
    // else would need it and would not think to add it back.
    if (glue_ != nullptr) glue_->unregisterPlugin(plugin_);
    if (plugin_->destroy != nullptr) plugin_->destroy(plugin_);
    if(glue_)glue_->setStateDevice(nullptr);
    // `glue_` is a member and is destroyed after this body runs, which is the
    // order that matters: the plugin it describes is already gone and it has
    // already forgotten it.
}

void ClapDevice::rescanParams() {
    // FIRST READ: build the list from nothing.
    params_.clear();
    paramIds_.clear();
    readParamsInto(params_, paramIds_);
    syncMissingFlags();
}

void ClapDevice::syncMissingFlags() {
    missingParams_ = std::make_unique<std::atomic<std::uint8_t>[]>(params_.size());
    missingParamsCount_ = params_.size();
    for (std::size_t i = 0; i < params_.size(); ++i)
        missingParams_[i].store(params_[i].missing ? 1u : 0u, std::memory_order_relaxed);
}

void ClapDevice::rescanParamsPreservingIndices() {
    // ADR-0179, answering CLAP_PARAM_RESCAN_ALL.
    //
    // WHY NOT JUST `rescanParams()`. Indices are load-bearing outside this
    // object: `outPush` broadcasts an INDEX, it becomes
    // `ParamEdit::paramIndex`, and `ParamOps`' mirror is keyed by it. A plain
    // re-read renumbers everything, so a lane written for parameter 7 would
    // silently start driving whatever landed at 7 this time. The old code
    // said so and declined to re-read at all: "a re-read under a live glue
    // would move every index it holds."
    //
    // So the list is RECONCILED BY `clap_id`, never renumbered:
    //   - an id we already know keeps its index, and takes the new range,
    //     name and flags;
    //   - an id we no longer see is marked `missing` and KEPT -- ADR-0177 d4,
    //     nothing is deleted, it plays nothing and its lanes survive;
    //   - an id we have never seen is appended, at a new index.
    // A parameter that comes back finds its own index, and its automation
    // with it.
    const ReactivationGate::Hold hold(gate_);
    std::vector<ParamDescriptor> fresh;
    std::vector<clap_id> freshIds;
    readParamsInto(fresh, freshIds);

    std::vector<bool> taken(fresh.size(), false);
    for (std::size_t i = 0; i < paramIds_.size(); ++i) {
        bool found = false;
        for (std::size_t j = 0; j < freshIds.size(); ++j) {
            if (taken[j] || freshIds[j] != paramIds_[i]) continue;
            params_[i] = std::move(fresh[j]);   // same index, new declaration
            taken[j] = true;
            found = true;
            break;
        }
        // Gone. Kept, flagged, and silent.
        if (!found) params_[i].missing = true;
    }
    for (std::size_t j = 0; j < freshIds.size(); ++j) {
        if (taken[j]) continue;
        params_.push_back(std::move(fresh[j]));
        paramIds_.push_back(freshIds[j]);
    }
    syncMissingFlags();
}

void ClapDevice::readParamsInto(std::vector<ParamDescriptor>& out,
                                std::vector<clap_id>& ids) const {
    if (plugin_ == nullptr || paramsExt_ == nullptr ||
        paramsExt_->count == nullptr || paramsExt_->get_info == nullptr) return;

    const std::uint32_t n = paramsExt_->count(plugin_);
    out.reserve(n);
    ids.reserve(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        clap_param_info_t info{};
        if (!paramsExt_->get_info(plugin_, i, &info)) continue;

        ParamDescriptor d;
        d.id   = paramIdToText(info.id);
        d.name = info.name;
        // THE PANEL'S FINDING, INVERTED. CLAP gives min, max and default as
        // PLAIN DOUBLES, so the domain is Real and `hasReal` is true -- which
        // is what keeps an automation lane meaningful when the plugin is
        // missing (SPEC 6.3.3). VST3 could only ever give a display string.
        d.domain       = ParamDomain::Real;
        d.minReal      = info.min_value;
        d.maxReal      = info.max_value;
        d.hasRealRange = true;
        d.automatable  = (info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0;
        d.flags        = static_cast<std::uint32_t>(info.flags);

        // ADR-0181 d3's shape, from what the plug-in DECLARES. params.h:
        // IS_ENUM requires IS_STEPPED, so enum is checked first -- a menu is
        // a stepped parameter whose steps have names, and calling it a switch
        // because it happens to have two would hide those names.
        if ((info.flags & CLAP_PARAM_IS_ENUM) != 0) {
            d.shape = ParamShape::Menu;
        } else if ((info.flags & CLAP_PARAM_IS_STEPPED) != 0) {
            // CLAP counts steps by the RANGE, not by a count field: a stepped
            // parameter's min and max are the first and last step.
            const double steps = info.max_value - info.min_value + 1.0;
            d.stepCount = (steps > 0.0 && steps < 4096.0)
                              ? static_cast<std::int32_t>(steps) : 0;
            d.shape = (d.stepCount == 2) ? ParamShape::Switch : ParamShape::Menu;
        }
        if (d.shape != ParamShape::Continuous && d.stepCount == 0) {
            const double steps = info.max_value - info.min_value + 1.0;
            if (steps > 0.0 && steps < 4096.0)
                d.stepCount = static_cast<std::int32_t>(steps);
        }

        // Normalised alongside the real value, because the contract carries
        // both and a zero-width range would otherwise divide by zero.
        const double span = info.max_value - info.min_value;
        const double norm = (span > 0.0) ? (info.default_value - info.min_value) / span : 0.0;
        d.defaultValue = ParamValue::withReal(norm, info.default_value);

        out.push_back(std::move(d));
        ids.push_back(info.id);
    }
}

const ParamDescriptor* ClapDevice::paramAt(std::int32_t i) const noexcept {
    if (i < 0 || i >= static_cast<std::int32_t>(params_.size())) return nullptr;
    return &params_[static_cast<std::size_t>(i)];
}

ParamValue ClapDevice::getParam(const std::string& paramId) const noexcept {
    if (plugin_ == nullptr || paramsExt_ == nullptr ||
        paramsExt_->get_value == nullptr) return {};
    for (std::size_t i = 0; i < params_.size(); ++i) {
        if (params_[i].id != paramId) continue;
        // This getter belongs to the same message-thread producer as setParam.
        // The consumer never writes slots, and does not acknowledge a batch
        // until process returns. Expose the latest accepted intent meanwhile.
        std::optional<double> queued;
        if (!pending_.empty()) {
            auto read = pendingRead_.load(std::memory_order_acquire);
            const auto end = pendingWrite_.load(std::memory_order_relaxed);
            while (read != end) {
                if (pending_[read].id == paramIds_[i]) queued = pending_[read].value;
                read = read+1 == pending_.size() ? 0 : read+1;
            }
        }
        double plain = 0.0;
        if (queued) plain = *queued;
        else if (!paramsExt_->get_value(plugin_, paramIds_[i], &plain))
            return params_[i].defaultValue;
        const double span = params_[i].maxReal - params_[i].minReal;
        const double norm = (span > 0.0) ? (plain - params_[i].minReal) / span : 0.0;
        return ParamValue::withReal(norm, plain);
    }
    return {};
}

bool ClapDevice::setParam(const std::string& paramId, const ParamValue& v) {
    // A CLAP parameter is set by sending a CLAP_EVENT_PARAM_VALUE, not by a
    // setter -- values are sample-accurate and arrive with the block. While
    // the plugin is ACTIVE this records intent and the event goes in on the
    // next process: a flush() would place the change at the block boundary
    // and lose the offset ADR-0042 exists to preserve, and params.h makes
    // flush the audio thread's while active anyway.
    //
    // NOT ACTIVE is the other half of that same annotation --
    // `[active ? audio-thread : main-thread]` -- and it is the half a project
    // load lives in: the session applies the parameter mirror BEFORE the
    // first prepare (ADR-0122 d5). Queueing there dropped every value into a
    // queue that did not exist yet (linux's audit, C5; ADR-0123). So: not
    // active, flush now on this thread, which is the main thread.
    for (std::size_t i = 0; i < params_.size(); ++i) {
        if (params_[i].id != paramId) continue;
        const double span = params_[i].maxReal - params_[i].minReal;
        // CLAP parameter events carry the PLAIN value, not a normalised one.
        // Sending 0.42 to a 20 Hz..20 kHz cutoff would set it to 0.42 Hz --
        // a valid number in the wrong unit, which is the failure mode this
        // whole contract exists to keep visible (ADR-0057, ADR-0075).
        const double plain = v.hasReal ? v.real : params_[i].minReal + v.normalized * span;
        if (!activated_) {
            if (paramsExt_ == nullptr || paramsExt_->flush == nullptr) return false;
            ClapEventList one;
            one.reserve(1);
            engine::Event e;
            e.type = engine::EventType::ParamValue;
            e.paramId = paramIds_[i];
            e.value = plain;
            one.add(e);
            if(glue_)glue_->muteStateSignals();
            paramsExt_->flush(plugin_, one.inputEvents(), &outEvents_);
            if(glue_)glue_->unmuteStateSignals();
            return true;
        }
        if (pending_.empty()) return false;
        const auto write = pendingWrite_.load(std::memory_order_relaxed);
        const auto next = write+1 == pending_.size() ? 0 : write+1;
        if (next == pendingRead_.load(std::memory_order_acquire)) { ++pendingDropped_; return false; }
        pending_[write] = {paramIds_[i], plain};
        pendingWrite_.store(next,std::memory_order_release);
        return true;
    }
    return false;
}

bool ClapDevice::supportsParameterPair(const ParameterPair& values) const noexcept {
    return hostedPairIndices(params_, values).has_value();
}

bool ClapDevice::setParameterPair(const ParameterPair& values) {
    const auto slots = hostedPairIndices(params_, values);
    if (!slots) return false;
    std::array<PendingParam, 2> changes{};
    for (std::size_t i = 0; i < changes.size(); ++i) {
        const auto index = (*slots)[i];
        const auto& parameter = params_[index];
        changes[i] = {paramIds_[index], parameter.minReal +
                      values[i].second * (parameter.maxReal - parameter.minReal), i == 0};
    }
    if (!activated_) {
        if (!paramsExt_ || !paramsExt_->flush) return false;
        ClapEventList both;
        both.reserve(2);
        for (const auto& change : changes) {
            engine::Event event;
            event.type = engine::EventType::ParamValue;
            event.paramId = change.id;
            event.value = change.value;
            if (!both.add(event)) return false;
        }
        if (glue_) glue_->muteStateSignals();
        paramsExt_->flush(plugin_, both.inputEvents(), &outEvents_);
        if (glue_) glue_->unmuteStateSignals();
        return true;
    }
    if (pending_.empty()) return false;
    const auto first = pendingWrite_.load(std::memory_order_relaxed);
    const auto second = (first + 1) % pending_.size();
    const auto next = (second + 1) % pending_.size();
    const auto read = pendingRead_.load(std::memory_order_acquire);
    if (second == read || next == read) { ++pendingDropped_; return false; }
    pending_[first] = changes[0];
    pending_[second] = changes[1];
    pendingWrite_.store(next, std::memory_order_release);
    return true;
}

std::vector<std::string> ClapDevice::stateRoles() const {
    if (plugin_ == nullptr || stateExt_ == nullptr ||
        stateExt_->save == nullptr || stateExt_->load == nullptr) return {};
    // One opaque stream. CLAP has a single state blob, unlike VST3's component
    // plus controller -- so 'chunk' and nothing else, and plugin_state still
    // admits the other roles because the FORMAT must represent a file another
    // implementation wrote (SPEC 7).
    return {"chunk"};
}

namespace {

/// A `clap_ostream_t` that appends into a vector.
struct VecOut {
    clap_ostream_t os{};
    std::vector<std::uint8_t>* v = nullptr;

    static std::int64_t write(const clap_ostream_t* s, const void* buf, std::uint64_t n) {
        if (s == nullptr || s->ctx == nullptr || (n > 0 && buf == nullptr)) return -1;
        if (n == 0) return 0;
        if (n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
            n > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
            return -1;
        auto* self = static_cast<VecOut*>(s->ctx);
        const auto* p = static_cast<const std::uint8_t*>(buf);
        try {
            self->v->insert(self->v->end(), p, p + static_cast<std::size_t>(n));
        } catch (...) {
            return -1;
        }
        return static_cast<std::int64_t>(n);
    }
    explicit VecOut(std::vector<std::uint8_t>& out) : v(&out) {
        os.ctx = this;
        os.write = &VecOut::write;
    }
};

/// A `clap_istream_t` over a vector.
struct VecIn {
    clap_istream_t is{};
    const std::vector<std::uint8_t>* v = nullptr;
    std::size_t pos = 0;

    static std::int64_t read(const clap_istream_t* s, void* buf, std::uint64_t n) {
        if (s == nullptr || s->ctx == nullptr || (n > 0 && buf == nullptr)) return -1;
        auto* self = static_cast<VecIn*>(s->ctx);
        const std::size_t left = self->v->size() - self->pos;
        const std::uint64_t take64 = std::min<std::uint64_t>(n, static_cast<std::uint64_t>(left));
        const std::size_t take = static_cast<std::size_t>(take64);
        if (take > 0) {
            std::memcpy(buf, self->v->data() + self->pos, take);
            self->pos += take;
        }
        return static_cast<std::int64_t>(take);
    }
    explicit VecIn(const std::vector<std::uint8_t>& in) : v(&in) {
        is.ctx = this;
        is.read = &VecIn::read;
    }
};

}  // namespace

std::vector<std::uint8_t> ClapDevice::saveState(const std::string& role) const {
    if (plugin_ == nullptr || stateExt_ == nullptr || stateExt_->save == nullptr ||
        role != "chunk") return {};
    std::vector<std::uint8_t> out;
    VecOut sink(out);
    if (!stateExt_->save(plugin_, &sink.os)) return {};
    return out;
}

bool ClapDevice::loadState(const std::string& role, const std::vector<std::uint8_t>& b) {
    if (plugin_ == nullptr || stateExt_ == nullptr || stateExt_->load == nullptr ||
        role != "chunk") return false;
    const ReactivationGate::Hold hold(gate_);
    invalidateMeasuredSilence();
    VecIn src(b);
    // ADR-0142: a plugin commonly answers a load with params.rescan(VALUES);
    // that answer is not the user's boundary. Both calls are main-thread.
    if (glue_ != nullptr) glue_->muteStateSignals();
    const bool ok = stateExt_->load(plugin_, &src.is);
    if (ok) pendingRead_.store(pendingWrite_.load(std::memory_order_relaxed),std::memory_order_release);
    if (glue_ != nullptr) glue_->unmuteStateSignals();
    return ok;
}

namespace {
const clap_plugin_preset_load_t* presetLoadOf(const clap_plugin_t* plugin) noexcept {
    if (plugin == nullptr || plugin->get_extension == nullptr) return nullptr;
    auto* ext = static_cast<const clap_plugin_preset_load_t*>(plugin->get_extension(plugin, CLAP_EXT_PRESET_LOAD));
    if (ext == nullptr)
        ext = static_cast<const clap_plugin_preset_load_t*>(plugin->get_extension(plugin, CLAP_EXT_PRESET_LOAD_COMPAT));
    return ext != nullptr && ext->from_location != nullptr ? ext : nullptr;
}
} // namespace

bool ClapDevice::loadsPresetFiles() const noexcept { return presetLoadOf(plugin_) != nullptr; }

bool ClapDevice::loadPresetFile(const std::string& path, std::string& error) {
    // SC-329: the plug-in's own file, through its preset-load extension (main thread). Unmuted: the
    // user chose it, so it is a capture boundary and the glue records it as one undo step.
    const auto* ext = presetLoadOf(plugin_);
    if (ext == nullptr) {
        error = "This plug-in does not load preset files.";
        return false;
    }
    if (glue_ != nullptr) (void)glue_->takePresetError();
    const ReactivationGate::Hold hold(gate_);
    invalidateMeasuredSilence();
    const bool ok = ext->from_location(plugin_, CLAP_PRESET_DISCOVERY_LOCATION_FILE, path.c_str(), nullptr);
    std::string said = glue_ != nullptr ? glue_->takePresetError() : std::string();
    if (!ok || !said.empty()) {
        error = said.empty() ? "The plug-in could not load that preset file." : said;
        return false;
    }
    if (glue_ != nullptr) glue_->userStateChange();
    return true;
}

void ClapDevice::setAutomationIndication(std::int32_t index, bool automated) {
    // The contract's mark first, because it is what stops the echo becoming
    // an op (ADR-0196). It must be set whether or not the plug-in implements
    // the extension -- the filter is ours, the indication is the plug-in's
    // courtesy.
    setParamAutomated(index, automated);

    if (indicationExt_ == nullptr || indicationExt_->set_automation == nullptr) return;
    if (plugin_ == nullptr) return;
    if (index < 0 || index >= static_cast<std::int32_t>(paramIds_.size())) return;

    // PRESENT rather than PLAYING: the host knows a lane exists for this
    // parameter, which is what a binding tells us. PLAYING is a transport
    // question and would have to move with the playhead; nothing here reads
    // the transport, and a flag that lies while stopped is worse than one
    // that says only what it knows.
    indicationExt_->set_automation(
        plugin_, paramIds_[static_cast<std::size_t>(index)],
        automated ? CLAP_PARAM_INDICATION_AUTOMATION_PRESENT
                  : CLAP_PARAM_INDICATION_AUTOMATION_NONE,
        nullptr);
}

void ClapDevice::pumpMainThread() {
    if(auto editor=editor_.lock())editor->poll();
    if (glue_ == nullptr) return;

    // 1. Whatever the plugin deferred with `host.request_callback()`.
    glue_->dispatchMainThread();

    // 2. ANSWER `params.request_flush()`, which was counted and never
    //    answered before ADR-0179 (`flushRequests_` had one writer and no
    //    reader but the accessor and a test).
    //
    //    params.h: flush is `[active ? audio-thread : main-thread]`. This is
    //    the main thread, so it may only run while the plugin is NOT
    //    processing -- and while it IS, the plugin's own process call carries
    //    its parameter events anyway, which is the whole reason `setParam`
    //    queues rather than flushing when active.
    //
    //    Answering it once per request rather than once per tick: a plugin
    //    that asks repeatedly gets one flush per ask, and a quiet one costs
    //    an integer compare.
    // ADR-0179: CLAP_PARAM_RESCAN_ALL -- re-read the declarations.
    //
    // params.h VI: a plugin adding or removing parameters calls restart()
    // while active, and only once it is NOT active does it clear() the gone
    // ids and rescan(ALL). So this is legal here, and guarded anyway: a
    // scan while active is the mistake ADR-0090 d5 made with ports.
    const std::uint64_t wantList = glue_->paramListRescans();
    if (wantList != listRescanSeen_ && !activated_) {
        listRescanSeen_ = wantList;
        rescanParamsPreservingIndices();
    }

    // ADR-0179: answer `params.clear()` per ADR-0177 d4 -- NOTHING IS DELETED.
    //
    // A parameter the plugin says it is dropping keeps its row, its index and
    // its lanes; it is marked `missing` and plays nothing, exactly as a
    // missing plug-in's parameters are (SPEC 7.1). A later rescan that
    // declares the id again picks it up with its automation intact.
    //
    // FLAG-AWARE, and this is not a detail. params.h: CLEAR_ALL is "all
    // possible references", CLEAR_AUTOMATIONS is "all automations", and
    // CLEAR_MODULATIONS is "all modulations". A plugin clearing only
    // MODULATIONS has said nothing about automation, and stopping its lane
    // would silence a parameter the user is still driving.
    for (const ClapHostGlue::ClearRequest& c : glue_->takeClearRequests()) {
        const bool stopsAutomation =
            (c.flags & (CLAP_PARAM_CLEAR_ALL | CLAP_PARAM_CLEAR_AUTOMATIONS)) != 0;
        if (!stopsAutomation) continue;     // MODULATIONS alone: not ours
        const std::int32_t i = indexOfParam(c.id);
        if (i >= 0) {
            const auto idx = static_cast<std::size_t>(i);
            params_[idx].missing = true;
            if (idx < missingParamsCount_)
                missingParams_[idx].store(1u, std::memory_order_release);
        }
    }

    const std::uint64_t want = glue_->flushRequests();
    if (want == flushSeen_) return;
    if (processing_) return;              // answer on a later tick
    flushSeen_ = want;

    if (plugin_ == nullptr || paramsExt_ == nullptr || paramsExt_->flush == nullptr)
        return;
    // Nothing of ours to send: the host has no pending values here, so the
    // flush exists to let the PLUGIN push its own out through `outEvents_`.
    events_.clear();
    paramsExt_->flush(plugin_, events_.inputEvents(), &outEvents_);
}

engine::Event ClapDevice::toPlainUnits(const engine::Event& e) const noexcept {
    // ADR-0196, 27a item 2. The wire unit is NORMALIZED 0..1 (ADR-0124,
    // ADR-0165 d3). CLAP parameter events carry the PLAIN value. Sending
    // 0.42 to a 20 Hz..20 kHz cutoff sets it to 0.42 Hz -- a valid number in
    // the wrong unit, which `setParam` guards against thirty lines away and
    // which an automation lane walked straight past until now.
    //
    // CONVERTED HERE AND NOT INSIDE `ClapEventList::add`, and that is the
    // whole point. `add` is format plumbing with three callers and they do
    // not agree on units: `setParam`'s not-activated flush already passes a
    // PLAIN value, and so does the queued `pending_` path below. Converting
    // inside `add` would convert those twice. The conversion belongs where
    // the caller knows what it is holding.
    if (e.type != engine::EventType::ParamValue &&
        e.type != engine::EventType::ParamMod) return e;

    const std::int32_t i = indexOfParam(static_cast<clap_id>(e.paramId));
    if (i < 0) return e;
    const ParamDescriptor& d = params_[static_cast<std::size_t>(i)];
    if (!d.hasRealRange) return e;

    engine::Event out = e;
    const double span = d.maxReal - d.minReal;
    // ParamMod is a DELTA, so it scales by the span and takes no offset;
    // adding minReal to a modulation would shift the parameter by the bottom
    // of its own range every time one arrived.
    out.value = (e.type == engine::EventType::ParamMod)
                    ? e.value * span
                    : d.minReal + e.value * span;
    return out;
}

bool ClapDevice::addressesAMissingParam(const engine::Event& e) const noexcept {
    // ADR-0177 d4, extended to CLAP by ADR-0179: a parameter the plugin no
    // longer declares PLAYS NOTHING. The lane is not deleted and the row is
    // not removed -- the value simply never reaches the plugin.
    //
    // Without this the `missing` flag would be decorative: the row would say
    // "gone" in a panel while the automation kept driving an id the plugin
    // has told us it no longer has.
    //
    // AUDIO THREAD: a linear scan over the id list, no allocation, the same
    // shape `indexOfParam` already uses for every outbound event.
    if (e.type != engine::EventType::ParamValue &&
        e.type != engine::EventType::ParamMod) return false;
    const std::int32_t i = indexOfParam(static_cast<clap_id>(e.paramId));
    if (i < 0) return false;
    const auto idx = static_cast<std::size_t>(i);
    return idx < missingParamsCount_ &&
           missingParams_[idx].load(std::memory_order_acquire) != 0;
}

std::string ClapDevice::paramText(const std::string& paramId,
                                 double normalized) const {
    if (plugin_ == nullptr || paramsExt_ == nullptr ||
        paramsExt_->value_to_text == nullptr) return {};
    const std::int32_t i = indexOfParamByText(paramId);
    if (i < 0) return {};
    const ParamDescriptor& d = params_[static_cast<std::size_t>(i)];

    // PLAIN, because that is the unit CLAP's own text function takes -- the
    // same conversion ADR-0196 does for events, and the same trap if it is
    // skipped: `value_to_text(0.25)` on a 20 Hz..20 kHz cutoff would be asked
    // to name 0.25 Hz.
    const double plain = d.hasRealRange
                             ? d.minReal + normalized * (d.maxReal - d.minReal)
                             : normalized;

    char buf[CLAP_NAME_SIZE]{};
    if (!paramsExt_->value_to_text(plugin_, paramIds_[static_cast<std::size_t>(i)],
                                   plain, buf, sizeof buf)) return {};
    buf[sizeof buf - 1] = '\0';   // a plug-in that fills the buffer and forgets
    return buf;
}

ParameterTextValue ClapDevice::paramValueFromText(const std::string& paramId, const std::string& text) const {
    const auto index = indexOfParamByText(paramId);
    if (index < 0 || !plugin_ || !paramsExt_)
        return {};
    const auto at = static_cast<std::size_t>(index);
    const auto& descriptor = params_[at];
    double plain = 0;
    if (!paramsExt_->text_to_value || !paramsExt_->text_to_value(plugin_, paramIds_[at], text.c_str(), &plain)) {
        if (!descriptor.hasRealRange)
            return {paramsExt_->text_to_value != nullptr, std::nullopt};
        const auto numeric = parameterNumber(text, descriptor.unit);
        if (!numeric)
            return {true, std::nullopt};
        plain = *numeric;
    }
    const auto span = descriptor.maxReal - descriptor.minReal;
    const auto value = descriptor.hasRealRange && span > 0 ? (plain - descriptor.minReal) / span : plain;
    return {true, std::isfinite(value) ? std::optional{std::clamp(value, 0., 1.)} : std::nullopt};
}

std::uint64_t ClapDevice::latencyEpoch() const noexcept {
    return glue_ != nullptr ? glue_->latencyChanges() : 0;
}

std::uint64_t ClapDevice::shapeEpoch() const noexcept {
    // The port changes the plug-in announced, and every activation that found
    // the 64-bit answer moved: the graph asked before that activation, so it
    // is built once more to ask again (ADR-0207 d2). `prepare` compares only
    // the first, so that build leaves the plug-in active.
    return (glue_ != nullptr ? glue_->portChanges() : 0) +
           widthMoves_.load(std::memory_order_acquire);
}

std::uint64_t ClapDevice::restartEpoch() const noexcept {
    return glue_ != nullptr ? glue_->unexplainedRestarts() : 0;
}

std::uint64_t ClapDevice::processWakeRevision() const noexcept {
    return glue_ != nullptr ? glue_->processRequests() : 0;
}

std::uint64_t ClapDevice::stateEpoch() const noexcept {
    return glue_ != nullptr ? glue_->stateSignals() : 0;
}

std::int64_t ClapDevice::tailSamples() const noexcept {
    // `tailExt_ != nullptr` IS NOT ENOUGH, and this cost a segfault against a
    // real plugin. FabFilter Pro-Q 3's CLAP returns a non-null
    // clap_plugin_tail_t whose `get` is NULL, so checking the struct and
    // calling the member crashes the host.
    //
    // A plugin returning an extension it does not implement is sloppy, and a
    // host that dies because of it is worse: ADR-0011's whole posture is that
    // a misbehaving plugin must not take the project down with it. So every
    // extension function pointer is checked, not just the struct.
    //
    // The fake plugin in the tests fills in every pointer, which is exactly
    // why it could never have found this.
    if (plugin_ == nullptr || tailExt_ == nullptr || tailExt_->get == nullptr)
        return engine::kInfiniteTail;
    // NOT DURING A REACTIVATION. The graph asks every node for its tail on
    // every block, on the audio thread and outside `process`, so without
    // this the old graph of a live rebuild called `tail.get` while the
    // message thread had the plug-in deactivated or inside `activate` --
    // two threads in it at once, and `activated_` read as it is written.
    // Infinite is the answer that cannot cut a tail: it keeps the node
    // awake for the block.
    const ReactivationGate::Pass pass(gate_);
    if (!pass) return engine::kInfiniteTail;
    // NOT BEFORE ACTIVATE. Same rule as the latency below and the same
    // reason -- a tail is a number of samples and the plugin does not know
    // the sample rate yet. The conservative answer here is infinite, which
    // is ADR-0055's default: never suspend something we cannot ask about.
    if (!activated_) return engine::kInfiniteTail;
    const std::uint32_t t = tailExt_->get(plugin_);
    // clap.ext.tail defines the entire range from INT32_MAX as unbounded.
    if (t >= static_cast<std::uint32_t>(INT32_MAX)) return engine::kInfiniteTail;
    return static_cast<std::int64_t>(t);
}

std::int32_t ClapDevice::latencySamples() const noexcept {
    return latencyReport().samples;
}

engine::LatencyReport ClapDevice::latencyReport() const noexcept {
    if (plugin_ == nullptr || !activated_) return {0, false};
    // The extension is optional. A malformed advertised extension cannot
    // supply its declaration, while no extension declares no added delay.
    if (latencyExt_ == nullptr) return {0, true};
    if (latencyExt_->get == nullptr) return {0, false};

    // NOT BEFORE ACTIVATE, and this was found by a real plugin telling us
    // off. Surge XT 1.3.4 prints, from inside clap_plugin_latency.get:
    //
    //   "It is wrong to query the latency before the plugin is activated,
    //    because if the plugin dosen't know the sample rate, it can't know
    //    the number of samples of latency."
    //
    // It is right, and `ext/latency.h` says so in its annotation:
    // `[main-thread & (being-activated | active)]`. Nothing here enforced
    // it, and `Node::latencySamples()` is precisely the kind of thing a
    // compensation pass calls whenever it likes -- ADR-0058 computes at
    // prepare, but a node can be asked before its device has been.
    //
    // 0 is the right answer, and it is ADR-0058's default for the same
    // reason: a latency we cannot ask about must not move audio.
    const std::uint32_t l = latencyExt_->get(plugin_);
    if (l > 0x7FFFFFFFu) return {0, false};
    return {static_cast<std::int32_t>(l), true};
}

void ClapDevice::configureOutputs(std::span<const std::uint32_t> ports) {
    if (!instrument_) return;
    std::vector<std::uint32_t> wanted(ports.begin(), ports.end());
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    if (wanted == requestedOutputs_) return;
    requestedOutputs_ = std::move(wanted);
    ++outputRevision_;
}

void ClapDevice::prepare(double sampleRate, std::int32_t maxFrames) {
    // Every one of these is checked, not just the plugin pointer. A plugin
    // may return an incomplete vtable, and a host that dies because of it is
    // ADR-0011's failure: a misbehaving plugin must not take the project
    // down. Restored after a bisecting `cp` quietly reverted them -- which
    // is its own lesson about restoring from a snapshot taken mid-edit.
    if (plugin_ == nullptr || plugin_->activate == nullptr) return;
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0 || maxFrames <= 0) return;

    // ALREADY RUNNING AND NOTHING CHANGED: DO NOTHING.
    //
    // `Graph::prepare` calls `prepare` on every node, and ADR-0089 prepares a
    // whole new graph on every rebuild -- so without this, one plugin
    // rescanning its ports deactivates and reactivates EVERY plugin in the
    // project. That is not a theoretical cost. Measured on Pro-Q 3 in linear
    // phase: a rebuild silenced the master for 5120 samples, 106.7 ms,
    // because reactivating threw away the FIR's input history.
    //
    // It also nearly cost the right diagnosis. The first measurement had a
    // dry path whose compensation ring the rebuild had emptied, and a ring
    // is the obvious culprit; feeding ONLY the wet path -- no ring to lose --
    // produced exactly the same 5120-sample hole.
    //
    // The declared BUS LAYOUT is re-read rather than assumed, because a port
    // rescan is the one thing that must not take this path: re-reading is a
    // few `get_extension` calls and no state is lost by asking.
    // ADR-0179 replaces ADR-0090 d5's `layoutMatches()` here.
    //
    // That call asked the plugin for its port layout WHILE IT WAS ACTIVE, to
    // notice a rescan. `audio-ports.h` line 67 says the scan "has to be done
    // while the plugin is deactivated", and `plugin.h` says the layout may
    // not change while active -- so the check was illegal AND could never
    // see the thing it was added to detect (ADR-0123 item 6).
    //
    // The signal it should always have used is a port rescan attributable to
    // THIS plugin, which needs a `clap_host_t` per instance and so could not
    // exist until now. `portChanges()` is that: the plugin told us, on the
    // host object that belongs to it alone.
    //
    // Everything ADR-0090 measured still holds -- a rebuild must not reset a
    // plugin that did not change, because reactivating Pro-Q 3 in linear
    // phase threw away 5120 samples of FIR history and silenced the master
    // for 106.7 ms.
    const std::uint64_t shapeNow = glue_ != nullptr ? glue_->portChanges() : 0;
    const std::uint64_t restartNow = glue_ != nullptr ? glue_->restartRequests() : 0;
    if (activated_ && sampleRate == sampleRate_ && maxFrames == maxFrames_ &&
        preparedOutputs_ == outputRevision_ && shapeNow == shapeSeen_ && restartNow == restartSeen_ && requestedOffline_ == preparedOffline_) {
        return;
    }
    // FROM HERE THE PLUG-IN IS STOPPED, DEACTIVATED AND ITS BUSES REBUILT,
    // and a live rebuild gets here while the last graph still renders this
    // device: `process` passes audio through until it is active again
    // (`ReactivationGate`). Not before the early return, so a rebuild that
    // changes nothing here costs the device no block.
    const ReactivationGate::Hold hold(gate_);
    invalidateMeasuredSilence();
    shapeSeen_ = shapeNow;
    restartSeen_ = restartNow;

    if (activated_) {
        stopClapProcessing(plugin_, processing_);
        if (plugin_->deactivate != nullptr) plugin_->deactivate(plugin_);
        activated_ = false;
    }
    if (requestedOffline_ != preparedOffline_ && plugin_->get_extension != nullptr) {
        const auto* render = static_cast<const clap_plugin_render_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_RENDER));
        if (render && render->set)
            render->set(plugin_, requestedOffline_ ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME);
    }
    preparedOffline_ = requestedOffline_;
    flushPendingParams();
    sampleRate_ = sampleRate;
    maxFrames_ = maxFrames;
    // ADR-0099: deactivated now, so the note ports may be scanned -- they can
    // change between activations -- and the dialect resolved against them.
    // The route forgets its notes, which a reactivated plugin has too, and
    // MpeMidi's Configuration Message is sent again.
    readNotePorts();
    applyDialect(static_cast<ClapDialectChoice>(requestedDialect_.load(std::memory_order_acquire)));
    // Everything the audio thread touches, allocated here and never again
    // (ADR-0010). Sized from the GRANTED block size (ADR-0049).
    // BEFORE `activate`: `audio-ports.h` says the scan "has to be done while
    // the plugin is deactivated", the rule ADR-0123 item 6 applied to the
    // layout check above. This scan ran just after `activate` until
    // ADR-0207 d2 needed the 64-bit flags read here too.
    // ASK THE PLUGIN WHAT IT WANTS. See the header: hardcoding one bus each
    // way crashed Pro-Q 3 inside its own process, because it declares two
    // inputs and indexed the second one past the end of our array.
    inBuses_.clear();
    outBuses_.clear();
    outputPorts_.clear();
    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));

    auto addBus = [&](std::vector<Bus>& into, std::int32_t chans) {
        Bus b;
        b.channels = chans > 0 ? chans : 0;
        b.storage.assign(static_cast<std::size_t>(b.channels) *
                         static_cast<std::size_t>(maxFrames), 0.0f);
        b.ptrs.resize(static_cast<std::size_t>(b.channels));
        for (std::int32_t c = 0; c < b.channels; ++c)
            b.ptrs[static_cast<std::size_t>(c)] =
                b.storage.data() + static_cast<std::size_t>(c) *
                                   static_cast<std::size_t>(maxFrames);
        into.push_back(std::move(b));
    };

    if (ports != nullptr && ports->count != nullptr && ports->get != nullptr) {
        constexpr std::uint32_t kMaxClapPorts = 64;
        constexpr std::uint32_t kMaxClapPortChannels = 64;
        constexpr std::uint32_t kMaxClapTotalChannels = 4096;
        for (bool isInput : {true, false}) {
            const std::uint32_t n = ports->count(plugin_, isInput);
            std::uint32_t totalChans = 0;
            if (n > kMaxClapPorts) {
                inBuses_.clear();
                outBuses_.clear();
                outputPorts_.clear();
                inBufs_.clear();
                outBufs_.clear();
                return;
            }
            for (std::uint32_t i = 0; i < n; ++i) {
                clap_audio_port_info_t info{};
                const bool found = ports->get(plugin_, i, isInput, &info);
                if (found && (info.channel_count > kMaxClapPortChannels ||
                              info.channel_count > kMaxClapTotalChannels - totalChans)) {
                    inBuses_.clear();
                    outBuses_.clear();
                    outputPorts_.clear();
                    inBufs_.clear();
                    outBufs_.clear();
                    return;
                }
                const auto chans = found ? static_cast<std::int32_t>(info.channel_count) : channels_;
                totalChans += static_cast<std::uint32_t>(chans > 0 ? chans : 0);
                addBus(isInput ? inBuses_ : outBuses_, chans);
                if (!isInput && i > 0 && instrument_ && found && chans > 0 && info.id != CLAP_INVALID_ID) {
                    outBuses_.back().port = info.id;
                    outputPorts_.push_back({info.id, std::string(info.name, std::find(std::begin(info.name), std::end(info.name), '\0'))});
                }
            }
        }
    } else {
        // No extension: CLAP's default is one stereo bus each way.
        addBus(inBuses_, channels_);
        addBus(outBuses_, channels_);
    }
    readInputBusRoles();
    // Note-only effects must see the zero audio outputs they declared.
    if (outBuses_.empty() && !noteOutputPort_) addBus(outBuses_, channels_);

    // ADR-0207 d2. Double buses beside the float ones, which stay: the
    // graph's precision is not this device's to know, and at 32 it is handed
    // float whatever it can take.
    const bool wasDouble = double64_;
    double64_ = everyPortTakes64(plugin_);
    if (double64_ != wasDouble) widthMoves_.fetch_add(1, std::memory_order_acq_rel);
    for (auto* buses : {&inBuses_, &outBuses_}) {
        for (Bus& b : *buses) {
            b.wstorage.clear();
            b.wptrs.clear();
            if (!double64_) continue;
            b.wstorage.assign(static_cast<std::size_t>(b.channels) *
                              static_cast<std::size_t>(maxFrames), 0.0);
            b.wptrs.resize(static_cast<std::size_t>(b.channels));
            for (std::int32_t ch = 0; ch < b.channels; ++ch)
                b.wptrs[static_cast<std::size_t>(ch)] =
                    b.wstorage.data() + static_cast<std::size_t>(ch) *
                                        static_cast<std::size_t>(maxFrames);
        }
    }

    // The MAX is the granted size (ADR-0049): a plugin told a larger maximum
    // than it will get allocates more than it needs; one told a smaller
    // maximum overruns when the driver hands over a full block. The MIN is
    // 1, not the granted size: plugin.h promises every process call's
    // frame count lies inside [min, max], and sub-block splitting (ADR-0042
    // d2) hands a plugin segments as short as one frame. Passing the block
    // size as the minimum was a promise the graph breaks on every split
    // (linux's audit, C3; ADR-0123).
    // The activation extension takes enumeration positions, the song stores port IDs.
    if (outputRevision_ && plugin_->get_extension) {
        const auto* activation = static_cast<const clap_plugin_audio_ports_activation_t*>(
            plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS_ACTIVATION));
        if (activation && activation->set_active) {
            for (std::size_t i = 1; i < outBuses_.size(); ++i) {
                const auto port = outBuses_[i].port;
                const bool wanted = std::binary_search(requestedOutputs_.begin(), requestedOutputs_.end(), port);
                if (!activation->set_active(plugin_, false, static_cast<std::uint32_t>(i), wanted, 0) && wanted)
                    outBuses_[i].port = CLAP_INVALID_ID;
            }
        }
    }
    preparedOutputs_ = outputRevision_;
    activated_ = plugin_->activate(plugin_, sampleRate, 1u,
                                   static_cast<std::uint32_t>(maxFrames));
    // `start_processing` RETURNS whether it worked, and `process` is legal
    // only while processing (plugin.h). A start that failed leaves the plugin
    // active and silent: `process` passes audio through, and the refusal is
    // counted where a host can see it (C2; ADR-0123).
    if (activated_ && plugin_->start_processing) {
        const audio::CallbackScope callback;
        processing_ = plugin_->start_processing(plugin_);
    }
    if (activated_ && !processing_) ++startFailures_;
    if (glue_ != nullptr) glue_->clearRestartExplanation();

    inBufs_.assign(inBuses_.size(), clap_audio_buffer_t{});
    outBufs_.assign(outBuses_.size(), clap_audio_buffer_t{});

    // The plug-in input must hold the same expression block as the graph.
    const auto eventCapacity = engine::Graph::deriveEventCapacity(sampleRate, maxFrames, 16);
    events_.reserve(eventCapacity);
    // Room for channel resets on note-on and one configuration message.
    constexpr std::int32_t routerHeadroom = 16 * 4 + 8;
    const auto routedCap =
        std::min(eventCapacity, std::numeric_limits<std::int32_t>::max() - routerHeadroom) + routerHeadroom;
    routedStore_.assign(static_cast<std::size_t>(routedCap), engine::MpeOut{});
    routed_ = engine::MpeOutList(routedStore_.data(), routedCap);

    pending_.assign(257, PendingParam{}); // 256 usable slots plus the SPSC sentinel
    pendingRead_.store(0,std::memory_order_relaxed);
    pendingWrite_.store(0,std::memory_order_relaxed);
    injected_.assign(static_cast<std::size_t>(eventCapacity),
                     engine::Event{});
    injectedUsed_ = 0;

    outEvents_.ctx = this;
    outEvents_.try_push = &ClapDevice::outPush;
}

std::vector<std::int32_t> ClapDevice::declaredChannels(bool isInput) const {
    std::vector<std::int32_t> out;
    if (plugin_ == nullptr) return out;
    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(
        plugin_->get_extension(plugin_, CLAP_EXT_AUDIO_PORTS));
    if (ports == nullptr || ports->count == nullptr || ports->get == nullptr) {
        // No extension: CLAP's default is one stereo bus each way. Stated in
        // ONE place, so `prepare` and this cannot disagree about what a
        // plugin that declares nothing has.
        out.push_back(channels_);
        return out;
    }
    const std::uint32_t n = ports->count(plugin_, isInput);
    for (std::uint32_t i = 0; i < n; ++i) {
        clap_audio_port_info_t info{};
        out.push_back(ports->get(plugin_, i, isInput, &info)
                          ? static_cast<std::int32_t>(info.channel_count)
                          : channels_);
    }
    return out;
}

bool ClapDevice::layoutMatches() const {
    const std::vector<std::int32_t> in = declaredChannels(true);
    const std::vector<std::int32_t> outC = declaredChannels(false);

    if (in.size() != inBuses_.size()) return false;
    for (std::size_t i = 0; i < in.size(); ++i)
        if (in[i] != inBuses_[i].channels) return false;

    // `prepare` gives a plugin declaring no output bus one anyway, so a
    // plugin that really has none matches a single allocated bus rather than
    // zero. Anything else would reactivate such a plugin on every rebuild.
    if (outC.empty()) return outBuses_.size() == 1;

    if (outC.size() != outBuses_.size()) return false;
    for (std::size_t i = 0; i < outC.size(); ++i)
        if (outC[i] != outBuses_[i].channels) return false;
    return true;
}

void ClapDevice::release() {
    if (plugin_ == nullptr || !activated_) return;
    const ReactivationGate::Hold hold(gate_);   // as in `prepare`
    invalidateMeasuredSilence();
    // The THIRD call site, and the one the guard audit found by arithmetic --
    // "stop_processing: guarded=2 calls=3" -- which I read and did not act
    // on. Counting is not checking. And stop is legal only while processing
    // (plugin.h), so a plugin whose start failed is not stopped (ADR-0123).
    stopClapProcessing(plugin_, processing_);
    if (plugin_->deactivate != nullptr) plugin_->deactivate(plugin_);
    activated_ = false;
    flushPendingParams();
}

void ClapDevice::flushPendingParams() {
    // A driver stop must not discard accepted UI intents before the next
    // audio block. Inactive flush belongs to this message thread (params.h).
    auto read = pendingRead_.load(std::memory_order_relaxed);
    const auto end = pendingWrite_.load(std::memory_order_acquire);
    if (read == end) return;
    if (paramsExt_ && paramsExt_->flush) {
        ClapEventList remaining;
        remaining.reserve(256);
        while (read != end) {
            engine::Event event;
            event.type = engine::EventType::ParamValue;
            event.paramId = pending_[read].id; event.value = pending_[read].value;
            remaining.add(event);
            read = read+1 == pending_.size() ? 0 : read+1;
        }
        if (glue_ != nullptr) glue_->muteStateSignals();
        paramsExt_->flush(plugin_, remaining.inputEvents(), &outEvents_);
        if (glue_ != nullptr) glue_->unmuteStateSignals();
        pendingRead_.store(read, std::memory_order_release);
    } else {
        pendingRead_.store(end, std::memory_order_release);
    }
}

std::int32_t ClapDevice::indexOfParamByText(const std::string& id) const noexcept {
    for (std::size_t i = 0; i < params_.size(); ++i)
        if (params_[i].id == id) return static_cast<std::int32_t>(i);
    return -1;
}

std::int32_t ClapDevice::indexOfParam(clap_id id) const noexcept {
    for (std::size_t i = 0; i < paramIds_.size(); ++i)
        if (paramIds_[i] == id) return static_cast<std::int32_t>(i);
    return -1;
}

bool ClapDevice::outPush(const clap_output_events_t* list, const clap_event_header_t* h) {
    // A plugin reports its own parameter edits here, on the audio thread,
    // as output events of `process`: a gesture bracket and the values inside
    // it. They go into the device's ring (ADR-0110 d4: a lock-free queue to
    // the message thread, where the op is made; ADR-0124) and nowhere else.
    // NOTE_END retires an input voice, unlike a generated NOTE_OFF.
    if (list == nullptr || h == nullptr || h->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
    auto* self = static_cast<ClapDevice*>(list->ctx);
    if (self == nullptr) return true;
    if (auto* out = self->noteOutput_; out && h->time < static_cast<std::uint32_t>(out->frames)) {
        const auto frame = static_cast<int>(h->time);
        if ((h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF || h->type == CLAP_EVENT_NOTE_CHOKE) &&
            h->size >= sizeof(clap_event_note_t)) {
            const auto& note = *reinterpret_cast<const clap_event_note_t*>(h);
            return note.port_index != 0 || out->note(frame, h->type == CLAP_EVENT_NOTE_ON, note.channel,
                                                      note.key, note.note_id, note.velocity);
        }
        if (h->type == CLAP_EVENT_MIDI && h->size >= sizeof(clap_event_midi_t)) {
            const auto& midi = *reinterpret_cast<const clap_event_midi_t*>(h);
            const auto status = midi.data[0] & 0xf0;
            if (midi.port_index == 0 && (status == 0x80 || status == 0x90))
                return out->note(frame, status == 0x90 && midi.data[2] != 0, midi.data[0] & 15,
                                 midi.data[1], -1, midi.data[2] / 127.);
        }
    }
    if ((h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || h->type == CLAP_EVENT_PARAM_GESTURE_END) &&
        h->size >= sizeof(clap_event_param_gesture_t)) {
        const auto* g = reinterpret_cast<const clap_event_param_gesture_t*>(h);
        const std::int32_t i = self->indexOfParam(g->param_id);
        if (i >= 0)
            self->broadcastParam(i, h->type == CLAP_EVENT_PARAM_GESTURE_BEGIN
                                        ? engine::ParamEventKind::Begin
                                        : engine::ParamEventKind::End, 0.0);
    } else if (h->type == CLAP_EVENT_PARAM_VALUE && h->size >= sizeof(clap_event_param_value_t)) {
        const auto* v = reinterpret_cast<const clap_event_param_value_t*>(h);
        const std::int32_t i = self->indexOfParam(v->param_id);
        if (i >= 0) {
            // CLAP values are PLAIN; the wire unit is normalized (ADR-0124 d2).
            const ParamDescriptor& d = self->params_[static_cast<std::size_t>(i)];
            const double span = d.maxReal - d.minReal;
            const double norm = span > 0.0 ? (v->value - d.minReal) / span : 0.0;
            self->broadcastParam(i, engine::ParamEventKind::Value, norm);
        }
    }
    return true;
}

std::size_t ClapDevice::appendPendingParams(std::int32_t offset, std::int32_t frames) noexcept {
    auto read = pendingRead_.load(std::memory_order_relaxed);
    const auto pendingEnd = pendingWrite_.load(std::memory_order_acquire);
    while (read != pendingEnd && !events_.full()) {
        if (pending_[read].pairStart && events_.remaining() < 2) break;
        engine::Event e;
        e.type = engine::EventType::ParamValue;
        e.paramId = static_cast<std::uint32_t>(pending_[read].id);
        e.value = pending_[read].value;
        e.frame = offset;
        if (!events_.add(e, offset, frames)) break;
        read = read+1 == pending_.size() ? 0 : read+1;
    }
    return read;
}

// SC-719: the graph owns the dry output and skips process() while bypassed.
// An active plug-in still receives queued controls on the audio thread.
void ClapDevice::processBypassTransition(const engine::NodeIo& io) noexcept {
    const audio::CallbackScope callback;
    const ReactivationGate::Pass pass(gate_);
    if (!pass || !activated_ || !processing_ || !plugin_ || !paramsExt_ || !paramsExt_->flush || io.frames <= 0)
        return;
    events_.clear();
    const auto read = appendPendingParams(io.blockOffset, io.frames);
    if (read == pendingRead_.load(std::memory_order_relaxed)) return;
    paramsExt_->flush(plugin_, events_.inputEvents(), &outEvents_);
    pendingRead_.store(read, std::memory_order_release);
    events_.clear();
}

void ClapDevice::process(const engine::NodeIo& io) noexcept {
    const audio::CallbackScope callback;
    // A reactivation in progress on the message thread owns the plug-in and
    // its buses: this call passes the audio through (`ReactivationGate`).
    const ReactivationGate::Pass pass(gate_);
    if (!pass) { passThrough(io); return; }
    // ADR-0207 d2. A graph at 64 hands double to a device that said it takes
    // it; `data64` carries it when every port does (`wide64`). Should the
    // plug-in's answer have changed since the graph asked (a rescan: the graph
    // asks before it prepares, and the layout is read in the prepare), it is
    // converted on both sides, not bypassed, until the graph is built again,
    // which the moved answer asks for (`shapeEpoch`).
    const bool wideIo = io.wide();
    const bool wide64 = wideIo && double64_ && !outBuses_.empty() &&
                        !outBuses_[0].wptrs.empty();
    if (plugin_ == nullptr || !activated_ || !processing_ || plugin_->process == nullptr ||
        (wideIo ? io.out64 == nullptr : io.out == nullptr)) { passThrough(io); return; }

    const std::int32_t n  = io.frames < maxFrames_ ? io.frames : maxFrames_;
    const std::int32_t ch = io.channels < channels_ ? io.channels : channels_;
    if (n <= 0 || ch <= 0) { passThrough(io); return; }

    // `io.in` and `io.out` address the BLOCK; `io.frames` is this segment's
    // length and `io.blockOffset` is where it starts. The plugin's own buffers
    // are segment-sized and always start at 0, so the offset applies on the
    // graph's side of every copy and nowhere else (ADR-0042).
    const std::int32_t off = io.blockOffset;
    // Main and the first declared auxiliary input are cached while deactivated.
    // Unrouted auxiliary inputs receive valid, cleared memory at either width.
    // A sidechain bus the graph is not driving must still be VALID memory,
    // because the plugin will read it.
    for (std::size_t b = 0; b < inBuses_.size(); ++b) {
        Bus& bus = inBuses_[b];
        const bool main=mainInputBus_>=0 && b==static_cast<std::size_t>(mainInputBus_);
        const bool key=keyInputBus_>=0 && b==static_cast<std::size_t>(keyInputBus_);
        const auto* source32=main?io.in:key?io.sidechain:nullptr;
        const auto* source64=main?io.in64:key?io.sidechain64:nullptr;
        for (std::int32_t c = 0; c < bus.channels; ++c) {
            const bool fed = (main||key) && c < ch;
            if (wide64) {
                double* dst = bus.wptrs[static_cast<std::size_t>(c)];
                const double* src = (fed && source64 != nullptr && source64[c]) ? source64[c] + off : nullptr;
                if (src != nullptr) for (std::int32_t i = 0; i < n; ++i) dst[i] = src[i];
                else                for (std::int32_t i = 0; i < n; ++i) dst[i] = 0.0;
                continue;
            }
            float* dst = bus.ptrs[static_cast<std::size_t>(c)];
            if (wideIo) {
                // Double handed to a device processed at 32: narrowed once.
                const double* src = (fed && source64 != nullptr && source64[c]) ? source64[c] + off : nullptr;
                if (src != nullptr)
                    for (std::int32_t i = 0; i < n; ++i) dst[i] = static_cast<float>(src[i]);
                else
                    for (std::int32_t i = 0; i < n; ++i) dst[i] = 0.0f;
                continue;
            }
            const float* src = (fed && source32 != nullptr && source32[c]) ? source32[c] + off : nullptr;
            if (src != nullptr) for (std::int32_t i = 0; i < n; ++i) dst[i] = src[i];
            else                for (std::int32_t i = 0; i < n; ++i) dst[i] = 0.0f;
        }
        // SC-315: a plug-in with one main input hears both sides of a stereo channel, folded.
        if (main && bus.channels == 1 && io.channels >= 2) {
            if (wide64) {
                if (io.wide() && io.in64 != nullptr && io.in64[1] != nullptr)
                    foldIntoMono(bus.wptrs[0], io.in64[1] + off, n);
                else if (!io.wide() && io.in != nullptr && io.in[1] != nullptr)
                    for (std::int32_t i = 0; i < n; ++i) {
                        const double r = io.in[1][off + i];
                        foldIntoMono(bus.wptrs[0] + i, &r, 1);
                    }
            } else if (wideIo) {
                if (io.in64 != nullptr && io.in64[1] != nullptr)
                    for (std::int32_t i = 0; i < n; ++i) {
                        const float r = static_cast<float>(io.in64[1][off + i]);
                        foldIntoMono(bus.ptrs[0] + i, &r, 1);
                    }
            } else if (io.in != nullptr && io.in[1] != nullptr) {
                foldIntoMono(bus.ptrs[0], io.in[1] + off, n);
            }
        }
    }

    // THE GRAPH'S EVENTS, which is the path that makes MPE+ real. `io.events`
    // is the span the scheduler assigned to THIS segment, already sorted by
    // frame (NodeIo). Nothing else reaches the plugin, and until now nothing
    // read it at all -- the device sent only what pushEvent had queued.
    //
    // `io.blockOffset` is subtracted because Event::frame is block-relative
    // and the plugin is being handed one segment. ADR-0078's trap, one layer
    // up, and invisible in any test whose block has a single segment.
    events_.clear();

    // ADR-0099: a dialect change asked for since the last call. Every sounding
    // note is ended IN THE DIALECT IT BEGAN IN -- a MIDI note-on is not ended
    // by a CLAP note-off -- before the new one starts.
    routed_.clear();
    if (io.renderBlock == 0 || io.renderBlock != expressionConfigBlock_) {
        expressionConfigBlock_ = io.renderBlock;
        const auto want = requestedDialect_.load(std::memory_order_acquire);
        const auto zone = requestedMpeZone_.load(std::memory_order_acquire);
        if (want != appliedDialect_ || zone != router_.zone().packed()) {
            const auto next = resolveClapDialect(static_cast<ClapDialectChoice>(want), notePorts_);
            router_.switchTo(routeFor(next), engine::MpeOutputZone::fromPacked(zone), io.blockOffset, routed_);
            for (const auto& o : routed_)
                events_.addOut(o, o.previousMpeWire ? ClapDialect::MidiMpe : dialect_, io.blockOffset, n);
            routed_.clear();
            dialect_ = next;
            appliedDialect_ = want;
            dialectInUse_.store(static_cast<std::uint8_t>(dialect_), std::memory_order_release);
        }
    }

    // The note stream, through the route the dialect implies. The graph's
    // events and the injected ones (callers with no graph), both
    // block-relative, both consumed once. A plugin with no note input port
    // is sent no notes: it declared it takes none.
    if (dialect_ != ClapDialect::None) {
        router_.route(io.events.first, io.events.count, io.blockOffset, routed_);
        router_.route(injected_.data(), static_cast<std::int32_t>(injectedUsed_),
                      io.blockOffset, routed_);
        for (const engine::MpeOut &o : routed_) {
            auto wire = o.previousMpeWire ? ClapDialect::MidiMpe : dialect_;
            if (o.kind == engine::MpeOut::Kind::Control && wire == ClapDialect::Clap) {
                if ((notePorts_.supported & (CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE)) == 0) {
                    unsupportedControllers_.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                wire = ClapDialect::Midi;
            }
            events_.addOut(o, wire, io.blockOffset, n);
        }
    }
    if (dialect_ == ClapDialect::None) {
        for (const auto &event : io.events)
            if (event.type == engine::EventType::Controller || event.type == engine::EventType::ProgramChange)
                unsupportedControllers_.fetch_add(1, std::memory_order_relaxed);
        for (std::size_t i = 0; i < injectedUsed_; ++i)
            if (injected_[i].type == engine::EventType::Controller || injected_[i].type == engine::EventType::ProgramChange)
                unsupportedControllers_.fetch_add(1, std::memory_order_relaxed);
    }
    // Parameters address the plugin and are never a note stream (ADR-0091).
    for (const auto& e : io.events)
        if (!engine::isNoteStream(e.type) && !addressesAMissingParam(e))
            events_.add(toPlainUnits(e), io.blockOffset, n);
    for (std::size_t i = 0; i < injectedUsed_; ++i)
        if (!engine::isNoteStream(injected_[i].type) &&
            !addressesAMissingParam(injected_[i]))
            events_.add(toPlainUnits(injected_[i]), io.blockOffset, n);
    injectedUsed_ = 0;

    // Queued parameter changes, at the start of this segment. CLAP parameters
    // are sample-accurate and this is the floor of that, not the ceiling:
    // once the graph drives them per segment they carry a real offset and
    // nothing here changes (ADR-0042).
    const auto read = appendPendingParams(io.blockOffset, n);

    // CLAP requires input events in time order, and the list above was built
    // from three sources. Queued parameters went in last at the segment's
    // start, AFTER notes later in it, until ADR-0099 sorted the list.
    events_.sortByTime();

    // One width for every port, as `REQUIRES_COMMON_SAMPLE_SIZE` would ask
    // of a plug-in that sets it: the other pointer null, which is how CLAP
    // says which one to read.
    for (std::size_t b = 0; b < inBuses_.size(); ++b) {
        inBufs_[b].data32 = wide64 ? nullptr : inBuses_[b].ptrs.data();
        inBufs_[b].data64 = wide64 ? inBuses_[b].wptrs.data() : nullptr;
        inBufs_[b].channel_count = static_cast<std::uint32_t>(inBuses_[b].channels);
        inBufs_[b].latency = 0;
        inBufs_[b].constant_mask = 0;
    }
    for (std::size_t b = 0; b < outBuses_.size(); ++b) {
        outBufs_[b].data32 = wide64 ? nullptr : outBuses_[b].ptrs.data();
        outBufs_[b].data64 = wide64 ? outBuses_[b].wptrs.data() : nullptr;
        outBufs_[b].channel_count = static_cast<std::uint32_t>(outBuses_[b].channels);
        outBufs_[b].latency = 0;
        outBufs_[b].constant_mask = 0;
    }

    clap_process_t pd{};
    pd.steady_time = steadyTime_;
    pd.frames_count = static_cast<std::uint32_t>(n);
    clap_event_transport_t transport{};
    if (io.deviceTransport) {
        transport = clapTransport(*io.deviceTransport, sampleRate_);
        pd.transport = &transport;
    }
    pd.audio_inputs = inBufs_.empty() ? nullptr : inBufs_.data();
    pd.audio_outputs = outBufs_.empty() ? nullptr : outBufs_.data();
    pd.audio_inputs_count = static_cast<std::uint32_t>(inBufs_.size());
    pd.audio_outputs_count = static_cast<std::uint32_t>(outBufs_.size());
    pd.in_events = events_.inputEvents();
    pd.out_events = &outEvents_;

    noteOutput_ = io.noteOutput;
    const clap_process_status st = plugin_->process(plugin_, &pd);
    noteOutput_ = nullptr;

    // CLAP_PROCESS_ERROR means the plugin did not write the output, so
    // copying it out would hand the graph uninitialised memory -- which on a
    // first block is whatever was there and on a later one is last block,
    // repeated. Silence is the only safe answer.
    if (st == CLAP_PROCESS_ERROR) {
        for (std::int32_t c = 0; c < io.channels; ++c) {
            if (wideIo) {
                if (io.out64[c] != nullptr)
                    for (std::int32_t i = 0; i < io.frames; ++i) io.out64[c][off + i] = 0.0;
            } else if (io.out[c] != nullptr) {
                for (std::int32_t i = 0; i < io.frames; ++i) io.out[c][off + i] = 0.0f;
            }
        }
        events_.clear();
        // The call happened, whatever it returned: process.h says steady_time
        // "must be increased by at least frames_count for the next call".
        steadyTime_ += n;
        return;
    }
    pendingRead_.store(read,std::memory_order_release);
    for (auto* sink = io.pluginOutputs; sink; sink = sink->next) {
        const auto bus = std::find_if(outBuses_.begin(), outBuses_.end(),
                                      [&](const Bus& item) { return item.port == sink->index; });
        if (bus == outBuses_.end() || n != io.frames) continue;
        if (wide64) sink->write(io, bus->wptrs.data(), bus->channels);
        else sink->write(io, bus->ptrs.data(), bus->channels);
    }

    if (wideIo) {
        for (std::int32_t c = 0; c < io.channels; ++c) {
            double* out = io.out64[c];
            if (out == nullptr) continue;
            out += off;
            // SC-315: a plug-in with one main output is heard on both sides.
            const std::int32_t s = outBuses_.empty() ? -1 : sourceChannelFor(c, outBuses_[0].channels);
            if (s >= 0) {
                const auto k = static_cast<std::size_t>(s);
                if (wide64) {
                    const double* src = outBuses_[0].wptrs[k];
                    for (std::int32_t i = 0; i < n; ++i) out[i] = src[i];
                } else {
                    const float* src = outBuses_[0].ptrs[k];
                    for (std::int32_t i = 0; i < n; ++i) out[i] = src[i];
                }
            } else {
                for (std::int32_t i = 0; i < n; ++i) out[i] = 0.0;
            }
            for (std::int32_t i = n; i < io.frames; ++i) out[i] = 0.0;
        }
        events_.clear();
        steadyTime_ += n;
        return;
    }

    for (std::int32_t c = 0; c < io.channels; ++c) {
        float* out = io.out[c];
        if (out == nullptr) continue;
        out += off;
        const std::int32_t s = outBuses_.empty() ? -1 : sourceChannelFor(c, outBuses_[0].channels);
        if (s >= 0) {
            const float* src = outBuses_[0].ptrs[static_cast<std::size_t>(s)];
            for (std::int32_t i = 0; i < n; ++i) out[i] = src[i];
        } else {
            for (std::int32_t i = 0; i < n; ++i) out[i] = 0.0f;
        }
        // A segment shorter than the buffer leaves the tail untouched, and
        // the tail is last block's audio.
        for (std::int32_t i = n; i < io.frames; ++i) out[i] = 0.0f;
    }

    events_.clear();
    steadyTime_ += n;
}

// ---------------------------------------------------------------------------
// ClapLibrary -- loading a .clap bundle (ADR-0075 listed this as unbuilt)
// ---------------------------------------------------------------------------

namespace {

bool endsWithClapIgnoreCase(const std::string& s) noexcept {
    constexpr const char suffix[] = ".clap";
    if (s.size() <= 5) return false;
    const std::size_t start = s.size() - 5;
    for (std::size_t i = 0; i < 5; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[start + i])) !=
            static_cast<unsigned char>(suffix[i]))
            return false;
    }
    return true;
}

std::string decodeXmlEntities(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '&') {
            if (raw.compare(i, 5, "&amp;") == 0) { out.push_back('&'); i += 5; continue; }
            if (raw.compare(i, 4, "&lt;") == 0) { out.push_back('<'); i += 4; continue; }
            if (raw.compare(i, 4, "&gt;") == 0) { out.push_back('>'); i += 4; continue; }
            if (raw.compare(i, 6, "&quot;") == 0) { out.push_back('"'); i += 6; continue; }
            if (raw.compare(i, 6, "&apos;") == 0) { out.push_back('\''); i += 6; continue; }
            if (i + 3 < raw.size() && raw[i + 1] == '#') {
                const std::size_t semi = raw.find(';', i + 2);
                if (semi != std::string::npos && semi - i <= 10) {
                    const bool hex = raw[i + 2] == 'x' || raw[i + 2] == 'X';
                    const std::size_t digitsStart = hex ? i + 3 : i + 2;
                    std::uint32_t cp = 0;
                    bool valid = digitsStart < semi;
                    for (std::size_t k = digitsStart; k < semi && valid; ++k) {
                        const unsigned char ch = static_cast<unsigned char>(raw[k]);
                        std::uint32_t d = 0;
                        if (ch >= '0' && ch <= '9') d = static_cast<std::uint32_t>(ch - '0');
                        else if (hex && ch >= 'a' && ch <= 'f') d = 10u + static_cast<std::uint32_t>(ch - 'a');
                        else if (hex && ch >= 'A' && ch <= 'F') d = 10u + static_cast<std::uint32_t>(ch - 'A');
                        else { valid = false; break; }
                        cp = cp * (hex ? 16u : 10u) + d;
                        if (cp > 0x10FFFFu) valid = false;
                    }
                    if (valid && cp >= 0x20u && (cp < 0xD800u || cp > 0xDFFFu)) {
                        if (cp < 0x80u) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else if (cp < 0x10000u) {
                            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        }
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        out.push_back(raw[i++]);
    }
    return out;
}

std::string plistBundleExecutable(const std::filesystem::path& plistPath) {
    std::ifstream in(plistPath, std::ios::binary);
    if (!in) return {};
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    for (std::size_t start = text.find("<!--"); start != std::string::npos; start = text.find("<!--", start)) {
        const std::size_t finish = text.find("-->", start + 4);
        if (finish == std::string::npos) {
            text.erase(start);
            break;
        }
        text.erase(start, (finish + 3) - start);
    }
    constexpr const char keyTag[] = "<key>CFBundleExecutable</key>";
    const std::size_t keyPos = text.find(keyTag);
    if (keyPos == std::string::npos) return {};
    std::size_t next = keyPos + sizeof(keyTag) - 1;
    while (next < text.size() && std::isspace(static_cast<unsigned char>(text[next]))) ++next;
    if (text.compare(next, 8, "<string>") != 0) return {};
    const std::size_t valStart = next + 8;
    const std::size_t strClose = text.find("</string>", valStart);
    if (strClose == std::string::npos || strClose <= valStart) return {};
    std::string exec = decodeXmlEntities(text.substr(valStart, strClose - valStart));
    while (!exec.empty() && std::isspace(static_cast<unsigned char>(exec.front()))) exec.erase(exec.begin());
    while (!exec.empty() && std::isspace(static_cast<unsigned char>(exec.back()))) exec.pop_back();
    if (exec.empty() || exec == "." || exec == ".." ||
        exec.find('/') != std::string::npos || exec.find('\\') != std::string::npos)
        return {};
    return exec;
}

/// Where the loadable object lives inside what the user points us at.
///
/// On macOS a .clap is a BUNDLE -- a directory -- and the library is at
/// Contents/MacOS/<CFBundleExecutable>. Passing the directory to dlopen fails
/// with a message about a file that is not a Mach-O, and assuming the binary
/// always matches the `.clap` folder name fails whenever Info.plist names a
/// different executable or the bundle was renamed/symlinked.
std::string resolveLoadPath(const std::string& path) {
#if defined(__APPLE__)
    return resolveClapBundleBinary(path);
#else
    return path;
#endif
}

}  // namespace

std::string resolveClapBundleBinary(const std::string& bundlePath) {
    std::string trimmed = bundlePath;
    while (trimmed.size() > 1 && (trimmed.back() == '/' || trimmed.back() == '\\'))
        trimmed.pop_back();
    if (!endsWithClapIgnoreCase(trimmed)) return bundlePath;

    const std::size_t slash = trimmed.find_last_of("/\\");
    const std::string leaf = (slash == std::string::npos) ? trimmed : trimmed.substr(slash + 1);
    const std::string stem = leaf.substr(0, leaf.size() - 5);

    std::error_code ec;
    try {
        const std::filesystem::path root(std::u8string(trimmed.begin(), trimmed.end()));
        const std::filesystem::path macosDir = root / "Contents" / "MacOS";
        if (const std::string exec = plistBundleExecutable(root / "Contents" / "Info.plist"); !exec.empty()) {
            const std::filesystem::path candidate = macosDir / std::filesystem::path(std::u8string(exec.begin(), exec.end()));
            if (std::filesystem::is_regular_file(candidate, ec) && !ec)
                return trimmed + "/Contents/MacOS/" + exec;
        }
        const std::filesystem::path stemCandidate = macosDir / std::filesystem::path(std::u8string(stem.begin(), stem.end()));
        if (std::filesystem::is_regular_file(stemCandidate, ec) && !ec)
            return trimmed + "/Contents/MacOS/" + stem;

        // Binary plist fallback: if Contents/MacOS contains one regular file, use it.
        ec.clear();
        if (std::filesystem::is_directory(macosDir, ec) && !ec) {
            std::string only;
            int count = 0;
            for (const auto& entry : std::filesystem::directory_iterator(macosDir, ec)) {
                if (ec) break;
                std::error_code entryEc;
                if (entry.is_regular_file(entryEc) && !entryEc) {
                    const auto u8 = entry.path().filename().u8string();
                    only.assign(u8.begin(), u8.end());
                    ++count;
                    if (count > 1) break;
                }
            }
            if (count == 1 && !only.empty()) return trimmed + "/Contents/MacOS/" + only;
        }
    } catch (const std::filesystem::filesystem_error&) {
        return trimmed + "/Contents/MacOS/" + stem;
    }
    return trimmed + "/Contents/MacOS/" + stem;
}

ClapLibrary::~ClapLibrary() { close(); }

bool ClapLibrary::open(const std::string& path, std::string& error) {
    close();
    path_ = path;
    const std::string load = resolveLoadPath(path);

#if defined(_WIN32)
    try {
        const std::filesystem::path native(std::u8string(load.begin(),load.end()));
        lib_ = static_cast<void*>(::LoadLibraryW(native.c_str()));
    } catch (const std::filesystem::filesystem_error&) {
        error = "invalid UTF-8 CLAP path";return false;
    }
    if (lib_ == nullptr) {
        error = "LoadLibraryW failed, error " + std::to_string(::GetLastError());
        return false;
    }
    entry_ = reinterpret_cast<const clap_plugin_entry_t*>(
        ::GetProcAddress(static_cast<HMODULE>(lib_), "clap_entry"));
#else
    lib_ = dlopen(load.c_str(), RTLD_LOCAL | RTLD_NOW);
    if (lib_ == nullptr) {
        const char* e = dlerror();
        error = "dlopen failed: " + std::string(e != nullptr ? e : "unknown");
        return false;
    }
    // ONE exported symbol, and that is the whole protocol.
    entry_ = static_cast<const clap_plugin_entry_t*>(dlsym(lib_, "clap_entry"));
#endif
    if (entry_ == nullptr) {
        error = "no clap_entry symbol -- not a CLAP plugin";
        close();
        return false;
    }
    if (!clap_version_is_compatible(entry_->clap_version)) {
        error = "built against an incompatible CLAP version";
        entry_ = nullptr;
        close();
        return false;
    }
    if (entry_->init == nullptr || entry_->get_factory == nullptr) {
        error = "incomplete clap_entry table";
        entry_ = nullptr;
        close();
        return false;
    }
    // init() takes the bundle path, NOT the library inside it: a plugin
    // finds its own resources relative to what it is handed, and handing it
    // Contents/MacOS means its factory presets are two directories away.
    if (!entry_->init(path_.c_str())) {
        error = "clap_entry->init refused";
        entry_ = nullptr;
        close();
        return false;
    }

    factory_ = static_cast<const clap_plugin_factory_t*>(
        entry_->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (factory_ == nullptr) {
        error = "no plugin factory";
        if (entry_->deinit != nullptr) entry_->deinit();
        entry_ = nullptr;
        close();
        return false;
    }
    return true;
}

void ClapLibrary::close() {
    // deinit BEFORE dlclose, and both after every plugin is destroyed. The
    // other order calls a destructor through a pointer into unmapped memory.
    if (entry_ != nullptr) {
        if (entry_->deinit != nullptr) entry_->deinit();
        entry_ = nullptr;
    }
    factory_ = nullptr;
    if (lib_ != nullptr) {
#if defined(_WIN32)
        ::FreeLibrary(static_cast<HMODULE>(lib_));
#else
        dlclose(lib_);
#endif
        lib_ = nullptr;
    }
}

std::uint32_t ClapLibrary::pluginCount() const noexcept {
    return (factory_ != nullptr && factory_->get_plugin_count != nullptr)
               ? factory_->get_plugin_count(factory_)
               : 0;
}

const clap_plugin_descriptor_t* ClapLibrary::descriptorAt(std::uint32_t i) const noexcept {
    if (factory_ == nullptr || factory_->get_plugin_descriptor == nullptr || i >= pluginCount())
        return nullptr;
    return factory_->get_plugin_descriptor(factory_, i);
}

const clap_plugin_t* ClapLibrary::create(const clap_host_t* host,
                                         const char* pluginId) const {
    if (factory_ == nullptr || factory_->create_plugin == nullptr ||
        host == nullptr || pluginId == nullptr)
        return nullptr;
    const clap_plugin_t* p = factory_->create_plugin(factory_, host, pluginId);
    if (p == nullptr) return nullptr;
    if (p->init == nullptr || !p->init(p)) {
        if (p->destroy != nullptr) p->destroy(p);
        return nullptr;
    }
    return p;
}

// ---------------------------------------------------------------------------
// ClapHostGlue
// ---------------------------------------------------------------------------

ClapHostGlue::ClapHostGlue() {
    host_.clap_version = CLAP_VERSION;
    host_.host_data = this;
    host_.name = "adi_daw";
    host_.vendor = "adi";
    host_.url = "https://github.com/arieladi/Adi";
    host_.version = "0.1.0";
    guiExt_={&ClapHostGlue::guiHints,&ClapHostGlue::guiResize,&ClapHostGlue::guiShow,&ClapHostGlue::guiHide,&ClapHostGlue::guiClosed};
    host_.get_extension = &ClapHostGlue::getExtension;
    host_.request_restart = &ClapHostGlue::requestRestart;
    host_.request_process = &ClapHostGlue::requestProcess;
    host_.request_callback = &ClapHostGlue::requestCallback;

    // THE EXTENSIONS WE OFFER. Until now getExtension returned nullptr for
    // everything, so a plugin could not tell us WHY it wanted a restart --
    // only that it did. CLAP distinguishes the causes and we were not
    // listening (ADR-0084).
    latencyExt_.changed = &ClapHostGlue::latencyChanged;
    portsExt_.rescan    = &ClapHostGlue::portsRescan;
    // Both functions, not one. audio-ports.h declares the host struct with
    // `is_rescan_flag_supported` beside `rescan`, and a plugin asks the first
    // before calling the second; a null there was a crash waiting for the
    // first plugin polite enough to ask (linux's audit, C1; ADR-0123).
    portsExt_.is_rescan_flag_supported = &ClapHostGlue::portsRescanSupported;
    // ADR-0099: which dialects we speak, and word that a plugin's note ports
    // changed.
    notePortsExt_.supported_dialects = &ClapHostGlue::noteDialects;
    notePortsExt_.rescan             = &ClapHostGlue::noteRescan;
    // ADR-0142: how a plugin tells us its state changed outside its
    // parameter events. Without these a preset loaded in a CLAP's own
    // browser had no way to reach the undo log.
    hostParamsExt_.rescan        = &ClapHostGlue::paramsRescan;
    hostParamsExt_.clear         = &ClapHostGlue::paramsClear;
    hostParamsExt_.request_flush = &ClapHostGlue::paramsRequestFlush;
    hostStateExt_.mark_dirty     = &ClapHostGlue::stateMarkDirty;
    presetLoadExt_.on_error      = &ClapHostGlue::presetLoadError;
    presetLoadExt_.loaded        = &ClapHostGlue::presetLoaded;
    for (std::size_t i = 0; i < kOffThreadClearCap; ++i)
        offThreadClears_[i].seq.store(i, std::memory_order_relaxed);
}

const void* ClapHostGlue::getExtension(const clap_host_t* h, const char* id) {
    if (h == nullptr || h->host_data == nullptr || id == nullptr) return nullptr;
    auto* self = static_cast<ClapHostGlue*>(h->host_data);
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)     return &self->latencyExt_;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &self->portsExt_;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)  return &self->notePortsExt_;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)      return &self->hostParamsExt_;
    if (std::strcmp(id, CLAP_EXT_GUI) == 0)         return &self->guiExt_;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)       return &self->hostStateExt_;
    if (std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0 || std::strcmp(id, CLAP_EXT_PRESET_LOAD_COMPAT) == 0)
        return &self->presetLoadExt_;
    if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &self->threadCheckExt_;
    // Whole-device graph workers run independently. Plug-ins retain CLAP's
    // own fallback for nested voice tasks.
    // Returning nullptr for an unknown id is the contract, and a host that
    // lied here would have plugins calling into functions it does not
    // implement.
    return nullptr;
}

bool ClapHostGlue::isMainThread(const clap_host_t* host) {
    if (host == nullptr || host->host_data == nullptr) return false;
    const auto* self = static_cast<const ClapHostGlue*>(host->host_data);
    return std::this_thread::get_id() == self->ownerThread_;
}

bool ClapHostGlue::isAudioThread(const clap_host_t*) {
    return audio::onAudioThread;
}

bool ClapHostGlue::portsRescanSupported(const clap_host_t*, std::uint32_t flag) {
    // Every rescan the header defines is answered the same way -- the
    // coalescer sees a shape change and a new graph is built (ADR-0090) --
    // so every defined flag is supported. The [!active] ones oblige the
    // PLUGIN to be deactivated when it asks; that obligation is the plugin's
    // (see ADR-0123 on the per-instance host this still needs).
    constexpr std::uint32_t known = CLAP_AUDIO_PORTS_RESCAN_NAMES |
                                    CLAP_AUDIO_PORTS_RESCAN_FLAGS |
                                    CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT |
                                    CLAP_AUDIO_PORTS_RESCAN_PORT_TYPE |
                                    CLAP_AUDIO_PORTS_RESCAN_IN_PLACE_PAIR |
                                    CLAP_AUDIO_PORTS_RESCAN_LIST;
    return flag != 0 && (flag & ~known) == 0;
}

void ClapHostGlue::latencyChanged(const clap_host_t* h) {
    // THE CHEAP PATH. A latency change is a tap move (ADR-0079), not a
    // rebuild. Report and return -- the coalescer on the message thread
    // debounces and calls retapLatency (ADR-0082). A subsequent
    // request_restart() still needs prepare() (deactivate/activate), so
    // latency.changed() must not explain it away.
    if (h == nullptr || h->host_data == nullptr) return;
    auto* self = static_cast<ClapHostGlue*>(h->host_data);
    self->latencyChanges_.fetch_add(1, std::memory_order_release);
}

void ClapHostGlue::portsRescan(const clap_host_t* h, std::uint32_t flags) {
    // THE EXPENSIVE PATH, and only for the flags that actually change shape.
    // NAMES and FLAGS are cosmetic; CHANNEL_COUNT, PORT_TYPE, IN_PLACE_PAIR
    // and LIST change what the graph is wired to, and no tap move fixes that.
    if (h == nullptr || h->host_data == nullptr) return;
    constexpr std::uint32_t kShape =
        CLAP_AUDIO_PORTS_RESCAN_CHANNEL_COUNT | CLAP_AUDIO_PORTS_RESCAN_PORT_TYPE |
        CLAP_AUDIO_PORTS_RESCAN_IN_PLACE_PAIR | CLAP_AUDIO_PORTS_RESCAN_LIST;
    if ((flags & kShape) != 0) {
        auto* self = static_cast<ClapHostGlue*>(h->host_data);
        self->restartExplained_.store(true, std::memory_order_release);
        self->portChanges_.fetch_add(1, std::memory_order_release);
    }
}

std::uint32_t ClapHostGlue::noteDialects(const clap_host_t*) { return kClapHostDialects; }

void ClapHostGlue::noteRescan(const clap_host_t* h, std::uint32_t flags) {
    // RESCAN_ALL means the ports -- and so the dialects -- may have changed;
    // it is legal only while the plugin is inactive, and a device re-reads
    // them when it next activates. NAMES is cosmetic.
    if (h == nullptr || h->host_data == nullptr) return;
    if ((flags & CLAP_NOTE_PORTS_RESCAN_ALL) != 0)
        static_cast<ClapHostGlue*>(h->host_data)
            ->noteRescans_.fetch_add(1, std::memory_order_release);
}

void ClapHostGlue::stateSignal() noexcept {
    if (std::this_thread::get_id() == ownerThread_ && muteDepth_ > 0)
        mutedStateSignals_.fetch_add(1, std::memory_order_release);
    else if(stateDevice_) {
        auto signal=stateDevice_->beginStateSignal();
        stateSignals_.fetch_add(1, std::memory_order_release);
    } else stateSignals_.fetch_add(1, std::memory_order_release);
}

void ClapHostGlue::paramsRescan(const clap_host_t* h, clap_param_rescan_flags flags) {
    // VALUES: the values moved without events (a preset). ALL: the list
    // itself may have changed, which also means the values did. TEXT and
    // INFO alone are cosmetic. REPORT AND RETURN: the glue snapshots on the
    // message thread, at its next drain. The parameter LIST is not re-read
    // here -- ALL is legal only while the plugin is deactivated, and a
    // re-read under a live glue would move every index it holds.
    if (h == nullptr || h->host_data == nullptr) return;
    auto* self = static_cast<ClapHostGlue*>(h->host_data);
    if ((flags & (CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_ALL)) != 0)
        self->stateSignal();
    // ADR-0179: ALL is the one that means the LIST moved. Counted apart from
    // the state signal, because the responses differ -- a state signal means
    // re-save the chunk, this means re-read the declarations. The device acts
    // on it from `pumpMainThread`, on the main thread, and params.h VI says
    // the plugin is not active when it sends this.
    if ((flags & CLAP_PARAM_RESCAN_ALL) != 0)
        self->paramListRescans_.fetch_add(1, std::memory_order_release);
}

void ClapHostGlue::paramsClear(const clap_host_t* h, clap_id id,
                              clap_param_clear_flags flags) {
    // ADR-0179. This was an empty body, and its comment said "we hold none
    // yet that a plugin could invalidate" -- true when it was written, and
    // untrue since ADR-0165 gave automation lanes a `param_ref` that names a
    // parameter by its numeric id.
    //
    // RECORDED, NOT ACTED ON, because the response belongs to the device that
    // owns the parameter list. params.h annotates this `[main-thread]`, so
    // the plain vector is legal.
    if (h == nullptr || h->host_data == nullptr) return;
    auto* self = static_cast<ClapHostGlue*>(h->host_data);
    if (std::this_thread::get_id() == self->ownerThread_) {
        self->clears_.push_back(ClearRequest{id, flags});
        return;
    }
    // Wrong-thread caller (including an audio thread): lock-free bounded MPSC
    // publish without heap allocation so it never races takeClearRequests().
    std::uint64_t pos = self->offThreadClearWrite_.load(std::memory_order_relaxed);
    for (;;) {
        auto& slot = self->offThreadClears_[static_cast<std::size_t>(pos & (kOffThreadClearCap - 1))];
        const std::uint64_t seq = slot.seq.load(std::memory_order_acquire);
        const std::int64_t diff = static_cast<std::int64_t>(seq) - static_cast<std::int64_t>(pos);
        if (diff == 0) {
            if (self->offThreadClearWrite_.compare_exchange_weak(
                    pos, pos + 1, std::memory_order_relaxed)) {
                slot.id = id;
                slot.flags = flags;
                slot.seq.store(pos + 1, std::memory_order_release);
                return;
            }
        } else if (diff < 0) {
            return;
        } else {
            pos = self->offThreadClearWrite_.load(std::memory_order_relaxed);
        }
    }
}

std::vector<ClapHostGlue::ClearRequest> ClapHostGlue::takeClearRequests() {
    std::vector<ClearRequest> out;
    out.swap(clears_);
    for (;;) {
        auto& slot = offThreadClears_[static_cast<std::size_t>(offThreadClearRead_ & (kOffThreadClearCap - 1))];
        const std::uint64_t seq = slot.seq.load(std::memory_order_acquire);
        if (seq != offThreadClearRead_ + 1) break;
        out.push_back(ClearRequest{slot.id, slot.flags});
        slot.seq.store(offThreadClearRead_ + kOffThreadClearCap, std::memory_order_release);
        ++offThreadClearRead_;
    }
    return out;
}

void ClapHostGlue::paramsRequestFlush(const clap_host_t* h) {
    if (h == nullptr || h->host_data == nullptr) return;
    static_cast<ClapHostGlue*>(h->host_data)
        ->flushRequests_.fetch_add(1, std::memory_order_release);
}

void ClapHostGlue::presetLoadError(const clap_host_t* h, std::uint32_t, const char*, const char*, std::int32_t,
                                   const char* message) {
    if (h == nullptr || h->host_data == nullptr) return;
    auto* self = static_cast<ClapHostGlue*>(h->host_data);
    if (std::this_thread::get_id() != self->ownerThread_) {
        self->offThreadPresetError_.store(true, std::memory_order_release);
        return;
    }
    self->presetError_ =
        message != nullptr && *message != 0 ? message : "the plug-in could not load the preset";
}

void ClapHostGlue::presetLoaded(const clap_host_t*, std::uint32_t, const char*, const char*) {}

void ClapHostGlue::stateMarkDirty(const clap_host_t* h) {
    if (h == nullptr || h->host_data == nullptr) return;
    static_cast<ClapHostGlue*>(h->host_data)->stateSignal();
}

void ClapHostGlue::registerPlugin(const clap_plugin_t* p) { plugin_ = p; }

void ClapHostGlue::unregisterPlugin(const clap_plugin_t* p) {
    // Idempotent, and it does not care whether `p` is the one it holds: the
    // caller is `~ClapDevice`, which owns both, and a mismatch there would be
    // a bug we want to fail loudly elsewhere rather than silently keep a
    // pointer here.
    if (plugin_ == p || p == nullptr) plugin_ = nullptr;
}

void ClapHostGlue::dispatchMainThread() {
    const std::uint64_t want = callbacks_.load(std::memory_order_acquire);
    if (want == dispatched_) return;
    dispatched_ = want;
    // ONE plugin, because one glue now serves one plugin (ADR-0179). The
    // loop this replaced called `on_main_thread` on every plugin registered
    // with the host, for the honest reason that `request_callback` carries no
    // identity -- and that loop was a use-after-free, because nothing ever
    // unregistered a destroyed plugin. Per-instance `host_data` IS the
    // identity, so the broadcast is neither needed nor possible.
    if (plugin_ != nullptr && plugin_->on_main_thread != nullptr)
        plugin_->on_main_thread(plugin_);
}

void ClapHostGlue::requestRestart(const clap_host_t* h) {
    // REPORT AND RETURN. This is ADR-0066's rule arriving from the other
    // format: the plugin may call this from any thread, and rebuilding a
    // graph on that thread while it waits is the bug that ADR exists to stop.
    if (h == nullptr || h->host_data == nullptr) return;
    auto* self = static_cast<ClapHostGlue*>(h->host_data);
    self->restarts_.fetch_add(1, std::memory_order_acq_rel);

    // A restart with NO preceding notification has an unknown cause, and
    // ADR-0084 escalates it to a rebuild. The conservative answer differs
    // per question and this is the one that cannot corrupt: a needless
    // rebuild costs a graph swap, a missed port change plays the wrong
    // channel count.
    if (!self->restartExplained_.exchange(false, std::memory_order_acq_rel))
        self->unexplained_.fetch_add(1, std::memory_order_release);
}
void ClapHostGlue::requestProcess(const clap_host_t* h) {
    if (h == nullptr || h->host_data == nullptr) return;
    static_cast<ClapHostGlue*>(h->host_data)->processes_.fetch_add(
        1, std::memory_order_release);
}
void ClapHostGlue::requestCallback(const clap_host_t* h) {
    if (h == nullptr || h->host_data == nullptr) return;
    static_cast<ClapHostGlue*>(h->host_data)->callbacks_.fetch_add(
        1, std::memory_order_release);
}


// ---------------------------------------------------------------------------
// ClapHost -- the sibling of Vst3Host
// ---------------------------------------------------------------------------

ClapHost::ClapHost() = default;

namespace {

#if defined(_WIN32)
std::string pathBytes(const std::filesystem::path& path) {
    const auto bytes=path.u8string();return {bytes.begin(),bytes.end()};
}
#endif
// Environment paths are copied once on the owner, wide on Windows. No ANSI
// profile-folder conversion and no process-global environment mutation.
std::string pathEnvironment(const char* name) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
#if defined(_WIN32)
    const std::wstring wideName(name,name+std::strlen(name));
    const auto* value=::_wgetenv(wideName.c_str());
    const auto result=value!=nullptr?pathBytes(std::filesystem::path(value)):std::string{};
#else
    const auto* value=std::getenv(name);
    const std::string result=value!=nullptr?value:"";
#endif
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    return result;
}

}  // namespace

std::vector<std::string> ClapHost::defaultSearchPaths() {
    if(audio::onAudioThread)return {};
    std::vector<std::string> out;

    // CLAP_PATH first, because a user who sets it means it. Colon-separated
    // on POSIX, semicolon on Windows -- the same convention as PATH itself.
    if (const auto env = pathEnvironment("CLAP_PATH"); !env.empty()) {
#if defined(_WIN32)
        const char sep = ';';
#else
        const char sep = ':';
#endif
        std::string s(env), cur;
        for (char c : s) {
            if (c == sep) { if (!cur.empty()) out.push_back(cur); cur.clear(); }
            else cur += c;
        }
        if (!cur.empty()) out.push_back(cur);
    }

    // DECLARED ONLY WHERE IT IS USED. On Windows nothing reads HOME, and an
    // initialised-but-unreferenced local is C4189 -- fatal under -Werror, and
    // invisible on a platform that does read it.
#if !defined(_WIN32)
    const auto home = pathEnvironment("HOME");
#endif
#if defined(__APPLE__)
    out.emplace_back("/Library/Audio/Plug-Ins/CLAP");
    if (!home.empty()) out.emplace_back(home + "/Library/Audio/Plug-Ins/CLAP");
#elif defined(_WIN32)
    if (const auto pf = pathEnvironment("COMMONPROGRAMFILES"); !pf.empty())
        out.emplace_back(pf + "\\CLAP");
    if (const auto la = pathEnvironment("LOCALAPPDATA"); !la.empty())
        out.emplace_back(la + "\\Programs\\Common\\CLAP");
#else
    out.emplace_back("/usr/lib/clap");
    out.emplace_back("/usr/local/lib/clap");
    if (!home.empty()) out.emplace_back(home + "/.clap");
#endif
    return out;
}

ClapLibrary* ClapHost::libraryFor(const std::string& path, std::string& error) {
    for (auto& [p, lib] : libs_)
        if (p == path) return lib.get();

    auto lib = std::make_unique<ClapLibrary>();
    if (!lib->open(path, error)) return nullptr;
    libs_.emplace_back(path, std::move(lib));
    return libs_.back().second.get();
}

std::vector<std::string> ClapHost::findBundles(const std::vector<std::string>& paths) {
    return scan::findCandidates(paths, ".clap");
}

scan::Report ClapHost::scan(const std::vector<std::string>& paths,const scan::Config& config) {
    scan::Report report;
    if(audio::onAudioThread){report.complete=false;return report;}
    const auto bundles=scan::findCandidates(paths, ".clap", &report.failures);
    std::vector<ClapPluginRef> found;
    const auto probe = [&](scan::Scanner& scanner, std::size_t index) {
        const auto& path = bundles[index];
        return scanner.probe("clap", std::filesystem::path(std::u8string(path.begin(), path.end())));
    };
    const auto accept = [&](std::size_t index, const scan::Result& result) {
        const auto& path = bundles[index];
        if(result.state!=scan::State::Ready) {
            report.failures.push_back({result.path.empty()?path:result.path,result.error,result.state});
            if(scan::stopsDiscovery(result.state)) {
                report.cancelled=result.state==scan::State::Cancelled;
                return false;
            }
            return true;
        }
        if(result.plugins.size()>scan::kMaximumPlugins-found.size()) {
            report.failures.push_back({path,"CLAP catalogue descriptor bound",scan::State::Invalid});
            return false;
        }
        for(const auto& plugin:result.plugins) {
            ClapPluginRef value;value.bundlePath=result.path;value.id=plugin.id;value.name=plugin.name;
            value.vendor=plugin.vendor;value.version=plugin.version;value.features=plugin.features;
            value.isInstrument=plugin.instrument;found.push_back(std::move(value));
        }
        return true;
    };
    std::string error;
    auto openFailure=scan::State::Unavailable;
    const auto stem = [&](std::size_t index) {
        const auto bytes = std::filesystem::path(std::u8string(bundles[index].begin(), bundles[index].end())).stem().u8string();
        return std::string(bytes.begin(), bytes.end());
    };
    report.complete = scan::detail::visitProbes(bundles.size(), config, probe, accept, error, &openFailure, stem);
    if (!report.complete) {
        if (!error.empty()) report.failures.push_back({"", std::move(error), openFailure});
        return report;
    }
    found_=std::move(found);return report;
}

std::unique_ptr<DeviceInstance> ClapHost::makeDevice(const ClapPluginRef& ref,
                                                     double sampleRate,
                                                     std::int32_t blockSize,
                                                     std::string& error) {
    DeviceIdentity id;
    id.format  = "clap";
    id.uid     = ref.id;
    id.name    = ref.name;
    id.vendor  = ref.vendor;
    id.version = ref.version;

    // ADR-0179: A GLUE PER INSTANCE, created BEFORE the plugin, because the
    // `clap_host_t` inside it is an argument to `create` and the plugin may
    // keep the pointer for its whole life. Its `host_data` is what makes
    // every later callback attributable to this one device.
    auto glue = std::make_unique<ClapHostGlue>();

    ClapLibrary* lib = libraryFor(ref.bundlePath, error);
    const clap_plugin_t* p = (lib != nullptr) ? lib->create(glue->host(), ref.id.c_str())
                                              : nullptr;
    if (p == nullptr) {
        // ADR-0011 / SPEC 7.1. Not nullptr, not an exception, not a skip:
        // the device stays in the chain as a bypassed placeholder carrying
        // the identity, so the signal path is unchanged and the user is told
        // what is missing rather than that "a plugin" is.
        if (error.empty()) error = "the factory refused to create " + ref.id;
        return std::make_unique<MissingDevice>(id);
    }
    glue->registerPlugin(p);
    auto dev = std::make_unique<ClapDevice>(p, id);
    // Ownership moves to the device, so the glue cannot outlive the plugin it
    // describes; `~ClapDevice` unregisters before `destroy`.
    dev->adoptGlue(std::move(glue));
    dev->prepare(sampleRate, blockSize);
    return dev;
}

}  // namespace adi::device
