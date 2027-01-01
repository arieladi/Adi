// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/engine/mpe_output.hpp"
#include "adi/engine/mpe_input.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace adi::engine {

namespace {

constexpr std::array<std::uint16_t, 3> zonePedals{64, 66, 69};
constexpr std::uint8_t zoneBit(bool upper) noexcept { return upper ? 2 : 1; }

constexpr double clampUnit(double v) noexcept {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

std::int16_t clampKey(std::uint16_t dim) noexcept {
    return static_cast<std::int16_t>(dim > 127 ? 127 : dim);
}

constexpr std::uint32_t typeId(Vst3NoteExprType t) noexcept {
    return static_cast<std::uint32_t>(t);
}

}  // namespace

int ExpressionCaps::perChannelBend() const noexcept {
    int distinct = 0;
    for (std::size_t c = 0; c < bendParam.size(); ++c) {
        if (bendParam[c] == kNoParam) continue;
        bool seen = false;
        for (std::size_t k = 0; k < c; ++k)
            if (bendParam[k] == bendParam[c]) seen = true;
        if (!seen) ++distinct;
    }
    return distinct;
}

ExpressionRoute resolveRoute(RouteChoice choice, const ExpressionCaps& caps) noexcept {
    switch (choice) {
        case RouteChoice::NoteExpression: return ExpressionRoute::NoteExpression;
        case RouteChoice::MpeMidi:        return ExpressionRoute::MpeMidi;
        case RouteChoice::Plain:          return ExpressionRoute::Plain;
        case RouteChoice::Auto:           break;
    }
    if (!caps.controllerReachable) return ExpressionRoute::NoteExpression;
    if (caps.noteExpression) return ExpressionRoute::NoteExpression;
    if (caps.perChannelBend() >= 2) return ExpressionRoute::MpeMidi;
    return ExpressionRoute::Plain;
}

double semitonesToBendExact(double semitones, double range) noexcept {
    if (!(range > 0.0) || std::isnan(semitones)) return 8192.0;
    // 8191 steps above centre, 8192 below: bendToSemitones, inverted.
    const double x = semitones >= 0.0 ? 8192.0 + semitones / range * 8191.0
                                      : 8192.0 + semitones / range * 8192.0;
    return x < 0.0 ? 0.0 : (x > 16383.0 ? 16383.0 : x);
}

std::uint16_t semitonesToBendWord(double semitones, double range) noexcept {
    return static_cast<std::uint16_t>(std::lround(semitonesToBendExact(semitones, range)));
}

std::uint8_t encodeMpeMidi1(const MpeOut& event, std::array<std::uint8_t, 3>& bytes) noexcept {
    bytes = {};
    if (event.channel >= 16) return 0;
    const auto key = static_cast<std::uint8_t>(std::clamp<int>(event.key, 0, 127));
    const auto value = [&] {
        return static_cast<std::uint8_t>(std::lround(
            clampUnit(std::isfinite(event.value) ? event.value : 0) * 127.0));
    };
    const auto status = [&](std::uint8_t family) { return static_cast<std::uint8_t>(family | event.channel); };
    const auto low = static_cast<std::uint8_t>(event.word & 0x7f);
    switch (event.kind) {
        case MpeOut::Kind::NoteOn:
            bytes = {status(0x90), key, (std::max)(std::uint8_t{1}, value())};
            return 3;
        case MpeOut::Kind::NoteOff:
            bytes = {status(0x80), key, value()};
            return 3;
        case MpeOut::Kind::PolyPressure:
            bytes = {status(0xa0), key, value()};
            return 3;
        case MpeOut::Kind::Control:
            if (event.ctrl == kCtrlPitchBend) {
                bytes = {status(0xe0), low, static_cast<std::uint8_t>((event.word >> 7) & 0x7f)};
                return 3;
            }
            if (event.ctrl == kCtrlAfterTouch || event.ctrl == kCtrlProgramChange) {
                bytes = {status(event.ctrl == kCtrlProgramChange ? 0xc0 : 0xd0), low, 0};
                return 2;
            }
            if (event.ctrl < 128) {
                bytes = {status(0xb0), static_cast<std::uint8_t>(event.ctrl), low};
                return 3;
            }
            return 0;
        case MpeOut::Kind::Expression:
            return 0;
    }
    return 0;
}

bool noteExpressionOut(const Event& in, const ExpressionCaps& caps, MpeOut& out) noexcept {
    out = MpeOut{};
    out.frame = in.frame;
    out.noteId = in.noteId;

    switch (in.type) {
        case EventType::NoteOn:
        case EventType::NoteOff:
            out.kind = in.type == EventType::NoteOn ? MpeOut::Kind::NoteOn : MpeOut::Kind::NoteOff;
            // CHANNEL 0, whatever the controller used. ADR-0054: the channel
            // is transport, and a plugin filtering on channel 1 would
            // otherwise never hear notes an MPE controller sent on 2..16.
            out.channel = 0;
            out.key = clampKey(in.dim);
            out.value = clampUnit(in.value);
            return true;

        case EventType::NoteExpression: {
            out.kind = MpeOut::Kind::Expression;
            out.key = -1;                       // unknown here; the router fills it
            out.dim = in.dim;
            out.plain = in.value;
            switch (static_cast<ExpressionDim>(in.dim)) {
                case ExpressionDim::Pitch:
                    out.exprType = caps.pitchType;
                    // Tuning is in semitones over VST3's ±120. A plugin that
                    // mapped MPE's X to a type of its own gets VST3's physical
                    // X position instead: 0..1, centre 0.5, across MPE's ±48.
                    out.value = caps.pitchType == typeId(Vst3NoteExprType::Tuning)
                                    ? semitonesToVst3Tuning(in.value)
                                    : clampUnit(0.5 + in.value / (2.0 * kMpeOutBendSemitones));
                    return true;
                case ExpressionDim::Timbre:
                    out.exprType = caps.timbreType;
                    break;
                case ExpressionDim::Pressure:
                    out.exprType = caps.pressureType;
                    break;
                case ExpressionDim::Gain:
                    out.exprType = typeId(Vst3NoteExprType::Volume);
                    if (in.paramId == kNativeNoteExpressionUnits) {
                        if (!std::isfinite(in.value)) return false;
                        // CLAP wants linear gain up to four. VST3 normalizes
                        // that same range, placing unity at one quarter.
                        constexpr double maxDb = 12.041199826559248;
                        const auto linear = std::pow(10.0, std::min(in.value, maxDb) / 20.0);
                        out.plain = std::clamp(linear, std::numeric_limits<double>::min(), 4.0);
                        out.value = out.plain / 4.0;
                        return true;
                    }
                    out.plain = clampUnit(in.value);
                    break;
                case ExpressionDim::Pan:
                    out.exprType = typeId(Vst3NoteExprType::Pan);
                    if (in.paramId == kNativeNoteExpressionUnits) {
                        if (!std::isfinite(in.value)) return false;
                        out.plain = out.value = clampUnit((in.value + 1.0) * 0.5);
                        return true;
                    }
                    break;
                default:
                    return false;             // plugin-defined: no VST3 type to name
            }
            out.value = clampUnit(in.value);
            return true;
        }

        case EventType::ProgramChange:
            if (in.channel > 15 || !std::isfinite(in.value) || in.value < 0 || in.value > 1)
                return false;
            out.kind = MpeOut::Kind::Control;
            out.channel = in.channel;
            out.ctrl = kCtrlProgramChange;
            out.fromControllerEvent = true;
            out.value = in.value;
            out.word = static_cast<std::uint16_t>(std::lround(in.value * 127.0));
            out.paramId = caps.programParam[in.channel];
            return true;
        case EventType::Controller: {
            if (in.channel > 15 || !controllers::validController(in.paramId) || !std::isfinite(in.value) || in.value < 0 ||
                in.value > 1)
                return false;
            out.kind = MpeOut::Kind::Control;
            out.channel = in.channel;
            out.ctrl = static_cast<std::uint16_t>(in.paramId);
            if (in.paramId == kCtrlPitchBend) {
                const auto exact = controllers::pitchBendWordExact(in.value);
                out.noteId = 0;
                out.word = static_cast<std::uint16_t>(std::lround(exact));
                out.value = exact / 16383.0;
                out.paramId = caps.bendParam[in.channel];
                return true;
            }
            out.value = in.value;
            out.word = static_cast<std::uint16_t>(std::lround(in.value * 127.0));
            out.paramId = in.paramId == kCtrlAfterTouch ? caps.pressureParam[in.channel]
                                                        : caps.controllerParam[in.channel][in.paramId];
            return true;
        }
        case EventType::ParamValue:
        case EventType::ParamMod:
            return false;
    }
    return false;
}

// ---------------------------------------------------------------------------

void MpeRouter::configure(ExpressionRoute route, const ExpressionCaps& caps,
                          int memberChannels) noexcept {
    configure(route, caps, MpeOutputZone{false, static_cast<std::uint8_t>(std::clamp(memberChannels, 1, 15))});
    manageReceiverZone_ = false;
}

void MpeRouter::configure(ExpressionRoute route, const ExpressionCaps& caps, MpeOutputZone zone) noexcept {
    route_ = route;
    caps_ = caps;
    zone_ = zone.valid() ? zone : MpeOutputZone{};
    manageReceiverZone_ = zone_ != MpeOutputZone{};
    hardwareZone_ = false;
    reset();
}

void MpeRouter::configureHardwareZone(MpeOutputZone zone) noexcept {
    configure(ExpressionRoute::MpeMidi, ExpressionCaps{}, zone.memberCount);
    if (zone.valid()) zone_ = zone;
    hardwareZone_ = true;
    mcmPending_ = false;
}

void MpeRouter::resetLiveState() noexcept {
    notes_.fill(Note{});
    active_.fill(0);
    lastOn_.fill(0);
    lastOff_.fill(0);
    clock_ = 0;
    mcmPending_ = route_ == ExpressionRoute::MpeMidi && !hardwareZone_;
    heldPedals_ = 0;
}

void MpeRouter::reset() noexcept {
    resetLiveState();
    pendingCount_ = 0;
    pendingPedals_ = {};
    configuredZone_.reset();
    pendingZoneOffs_ = 0;
}

void MpeRouter::enqueuePendingOff(const Note& nt, double velocity, bool previousMpeWire) noexcept {
    if (pendingCount_ >= kMaxNotes) return;
    PendingNoteOff& p = pendingOffs_[static_cast<std::size_t>(pendingCount_++)];
    p.channel = nt.channel;
    p.key = nt.key;
    p.id = nt.id;
    p.velocity = velocity;
    p.previousMpeWire = previousMpeWire;
}

void MpeRouter::drainPendingOffs(std::int32_t frame, MpeOutList& out) noexcept {
    int sent = 0;
    while (sent < pendingCount_) {
        const PendingNoteOff& p = pendingOffs_[static_cast<std::size_t>(sent)];
        MpeOut o;
        o.kind = MpeOut::Kind::NoteOff;
        o.channel = p.channel;
        o.key = p.key;
        o.noteId = p.id;
        o.value = p.velocity;
        o.frame = frame;
        o.previousMpeWire = p.previousMpeWire;
        if (!out.push(o)) break;
        ++sent;
    }
    if (sent > 0) {
        const int remaining = pendingCount_ - sent;
        for (int i = 0; i < remaining; ++i)
            pendingOffs_[static_cast<std::size_t>(i)] =
                pendingOffs_[static_cast<std::size_t>(sent + i)];
        pendingCount_ = remaining;
    }
}

void MpeRouter::switchTo(ExpressionRoute route, std::int32_t frame, MpeOutList& out) noexcept {
    switchRoute(route, zone_, frame, out, false);
}

void MpeRouter::switchTo(ExpressionRoute route, MpeOutputZone zone, std::int32_t frame, MpeOutList& out) noexcept {
    switchRoute(route, zone, frame, out, true);
}

void MpeRouter::switchRoute(ExpressionRoute route, MpeOutputZone zone, std::int32_t frame,
                            MpeOutList& out, bool explicitZone) noexcept {
    if (!zone.valid()) zone = MpeOutputZone{};
    const bool managePreference = explicitZone ? zone != MpeOutputZone{} : manageReceiverZone_;
    const bool managing = managePreference || (route_ == ExpressionRoute::MpeMidi && manageReceiverZone_);
    if (route == route_ && (zone == zone_ || route != ExpressionRoute::MpeMidi)) {
        zone_ = zone;
        manageReceiverZone_ = route == ExpressionRoute::MpeMidi ? managing : managePreference;
        return;
    }
    const bool oldMpeWire = route_ == ExpressionRoute::MpeMidi && managing;
    if (oldMpeWire) {
        for (int i = 0; i < pendingCount_; ++i)
            pendingOffs_[static_cast<std::size_t>(i)].previousMpeWire = true;
        if (configuredZone_) {
            if (route != ExpressionRoute::MpeMidi)
                pendingZoneOffs_ |= static_cast<std::uint8_t>(zoneBit(false) | zoneBit(true));
            else if (configuredZone_->upper != zone.upper)
                pendingZoneOffs_ |= zoneBit(configuredZone_->upper);
        }
    }
    drainPendingOffs(frame, out);
    for (Note& nt : notes_) {
        if (!nt.used) continue;
        MpeOut o;
        o.kind = MpeOut::Kind::NoteOff;
        o.channel = nt.channel;             // where it STARTED, not where the new route would put it
        o.key = nt.key;
        o.noteId = nt.id;
        o.frame = frame;
        o.previousMpeWire = oldMpeWire;
        if (!out.push(o)) enqueuePendingOff(nt, 0.0, oldMpeWire);
    }
    if (route_ == ExpressionRoute::MpeMidi) {
        const auto index = zone_.upper ? 1u : 0u;
        pendingPedals_[index] |= heldPedals_;
    }
    drainZoneTeardown(frame, out);
    route_ = route;
    zone_ = zone;
    manageReceiverZone_ = route == ExpressionRoute::MpeMidi ? managing : managePreference;
    resetLiveState();
}

void MpeRouter::drainPendingPedals(std::int32_t frame, MpeOutList& out) noexcept {
    for (std::size_t zone = 0; zone < pendingPedals_.size(); ++zone) {
        auto& mask = pendingPedals_[zone];
        if (mask == 0) continue;
        for (std::size_t p = 0; p < zonePedals.size(); ++p) {
            const auto bit = static_cast<std::uint8_t>(1u << p);
            if ((mask & bit) == 0) continue;
            if (out.remaining() == 0) {
                out.drop(1);
                return;
            }
            control(zone == 0 ? 0 : 15, zonePedals[p], 0, frame, 0, out, false, kMpeOutBendSemitones, true);
            mask = static_cast<std::uint8_t>(mask & ~bit);
        }
    }
}

void MpeRouter::drainZoneTeardown(std::int32_t frame, MpeOutList& out) noexcept {
    if (pendingCount_ != 0) return;
    if (pendingPedals_[0] != 0 || pendingPedals_[1] != 0) drainPendingPedals(frame, out);
    if (pendingPedals_[0] != 0 || pendingPedals_[1] != 0 || pendingZoneOffs_ == 0) return;
    for (const bool upper : {false, true}) {
        const auto bit = zoneBit(upper);
        if ((pendingZoneOffs_ & bit) == 0) continue;
        // Keep RPN selection, data entry and RPN Null together. In particular,
        // a subsequent Plain CC6 must not resize the zone we just disabled.
        if (out.remaining() < 5) {
            out.drop(5);
            return;
        }
        const std::uint8_t master = upper ? 15 : 0;
        sendZoneCount(master, 0, frame, out, true);
        control(master, 101, 1.0, frame, 0, out, false, kMpeOutBendSemitones, true);
        control(master, 100, 1.0, frame, 0, out, false, kMpeOutBendSemitones, true);
        pendingZoneOffs_ = static_cast<std::uint8_t>(pendingZoneOffs_ & ~bit);
        if (configuredZone_ && configuredZone_->upper == upper) configuredZone_.reset();
    }
}

int MpeRouter::liveNotes() const noexcept {
    int n = 0;
    for (const Note& nt : notes_) if (nt.used) ++n;
    return n;
}

int MpeRouter::channelOf(std::uint64_t noteId) const noexcept {
    const Note* nt = find(noteId);
    return nt == nullptr ? -1 : nt->channel;
}

std::int64_t MpeRouter::dropped(ExpressionDim d) const noexcept {
    const auto i = static_cast<std::size_t>(d);
    return i < dropped_.size() ? dropped_[i] : droppedOther_;
}

MpeRouter::Note* MpeRouter::find(std::uint64_t id) noexcept {
    for (Note& nt : notes_) if (nt.used && nt.id == id) return &nt;
    return nullptr;
}

const MpeRouter::Note* MpeRouter::find(std::uint64_t id) const noexcept {
    for (const Note& nt : notes_) if (nt.used && nt.id == id) return &nt;
    return nullptr;
}

int MpeRouter::allocate(std::int16_t key) noexcept {
    // A free member channel, the one released LONGEST ago: a channel freed a
    // moment ago may still be ringing out its release, and a new note there
    // would reset the bend under it. Never-used channels have lastOff_ 0 and
    // go first, starting at the member nearest the manager channel.
    int best = -1;
    for (int i = 0; i < zone_.memberCount; ++i) {
        const auto c = zone_.memberChannel(i);
        const auto k = static_cast<std::size_t>(c);
        if (active_[k] != 0) continue;
        if (best < 0 || lastOff_[k] < lastOff_[static_cast<std::size_t>(best)]) best = c;
    }
    if (best >= 0) return best;

    // Every member channel is sounding. Share the channel whose note began
    // longest ago, preferring a channel not already holding this key so a
    // later note-off for the older voice does not cut off the new one.
    std::uint16_t sameKey = 0;
    for (const Note& nt : notes_)
        if (nt.used && nt.key == key && nt.channel < 16)
            sameKey = static_cast<std::uint16_t>(sameKey | (1u << nt.channel));

    int distinct = -1;
    auto oldest = zone_.memberChannel(0);
    for (int i = 0; i < zone_.memberCount; ++i) {
        const auto channel = zone_.memberChannel(i);
        if (lastOn_[channel] < lastOn_[oldest]) oldest = channel;
        if ((sameKey & (1u << channel)) != 0) continue;
        if (distinct < 0 || lastOn_[channel] < lastOn_[static_cast<std::size_t>(distinct)])
            distinct = channel;
    }
    return distinct >= 0 ? distinct : oldest;
}

void MpeRouter::control(std::uint8_t chan, std::uint16_t ctrl, double v, std::int32_t frame,
                        std::uint64_t noteId, MpeOutList& out, bool fromControllerEvent,
                        double bendRange, bool previousMpeWire) noexcept {
    MpeOut o;
    o.kind = MpeOut::Kind::Control;
    o.channel = chan;
    o.ctrl = ctrl;
    o.frame = frame;
    o.noteId = noteId;
    o.fromControllerEvent = fromControllerEvent;
    o.previousMpeWire = previousMpeWire;
    const auto c = static_cast<std::size_t>(chan & 0x0F);

    if (ctrl == kCtrlPitchBend) {
        // `v` is semitones. The parameter gets the UNROUNDED word over 16383
        // -- the scale JUCE's own host uses, which its client decodes back to
        // the same word -- and the wire gets the rounded one.
        const double x = semitonesToBendExact(v, bendRange);
        o.word = static_cast<std::uint16_t>(std::lround(x));
        o.value = x / 16383.0;
        o.paramId = caps_.bendParam[c];
    } else {
        const double u = clampUnit(v);
        o.word = static_cast<std::uint16_t>(std::lround(u * 127.0));
        o.value = u;
        if (ctrl < 128 && caps_.controllerParam[c][ctrl] != kNoParam)
            o.paramId = caps_.controllerParam[c][ctrl];
        else if (ctrl == kCtrlAfterTouch)
            o.paramId = caps_.pressureParam[c];
        else if (ctrl == kCtrlTimbre) o.paramId = caps_.timbreParam[c];
        else if (chan == 0 && ctrl == 101) o.paramId = caps_.rpnParam[0];
        else if (chan == 0 && ctrl == 100) o.paramId = caps_.rpnParam[1];
        else if (chan == 0 && ctrl == 6)   o.paramId = caps_.rpnParam[2];
    }
    out.push(o);
}

void MpeRouter::sendMcm(std::int32_t frame, MpeOutList& out) noexcept {
    // MPE 1.0's Configuration Message: RPN 6 on the master channel, value =
    // the member count. It is what makes "a member channel bends ±48" true on
    // the receiving end rather than assumed -- see kMpeOutBendSemitones.
    sendZoneCount(zone_.masterChannel(), zone_.memberCount, frame, out);
}

void MpeRouter::sendZoneCount(std::uint8_t master, std::uint8_t count, std::int32_t frame,
                             MpeOutList& out, bool previousMpeWire) noexcept {
    control(master, 101, 0.0, frame, 0, out, false, kMpeOutBendSemitones, previousMpeWire);
    control(master, 100, 6.0 / 127.0, frame, 0, out, false, kMpeOutBendSemitones, previousMpeWire);
    control(master, 6, static_cast<double>(count) / 127.0, frame, 0, out, false, kMpeOutBendSemitones, previousMpeWire);
}

void MpeRouter::route(const Event* events, std::int32_t n, std::int32_t segmentStart,
                      MpeOutList& out) noexcept {
    drainPendingOffs(segmentStart, out);
    drainZoneTeardown(segmentStart, out);
    if (pendingZoneOffs_ != 0) {
        out.drop(n);
        return;
    }
    if (pendingCount_ == 0 && pendingPedals_[0] == 0 && pendingPedals_[1] == 0 && mcmPending_) {
        const std::int64_t droppedBefore = out.dropped();
        sendMcm(segmentStart, out);
        if (out.dropped() == droppedBefore) {
            mcmPending_ = false;
            configuredZone_ = zone_;
        }
    }
    if (events == nullptr) return;
    for (std::int32_t i = 0; i < n; ++i) {
        switch (events[i].type) {
            case EventType::NoteOn:         noteOn(events, n, i, out); break;
            case EventType::NoteOff:        noteOff(events[i], out); break;
            case EventType::NoteExpression: expression(events[i], out); break;
            case EventType::ProgramChange:
            case EventType::Controller: {
                const auto& event = events[i];
                const bool mpe = route_ == ExpressionRoute::MpeMidi;
                const auto channel = hardwareZone_ || (mpe && event.channel == 0) ? zone_.masterChannel() : event.channel;
                if (event.type == EventType::ProgramChange || event.paramId == kCtrlPitchBend) {
                    Event mapped = event;
                    mapped.channel = channel;
                    MpeOut wheel;
                    if (noteExpressionOut(mapped, caps_, wheel))
                        out.push(wheel);
                } else if (channel < 16 && event.paramId <= kCtrlAfterTouch && std::isfinite(event.value) &&
                           event.value >= 0 && event.value <= 1) {
                    if (!hardwareZone_ && mpe && channel == zone_.masterChannel() && out.remaining() > 0) {
                        const auto pedal = std::find(zonePedals.begin(), zonePedals.end(), event.paramId);
                        if (pedal != zonePedals.end()) {
                            const auto bit = static_cast<std::uint8_t>(1u << (pedal - zonePedals.begin()));
                            if (event.value >= 0.5) heldPedals_ |= bit;
                            else heldPedals_ = static_cast<std::uint8_t>(heldPedals_ & ~bit);
                        }
                    }
                    control(channel, static_cast<std::uint16_t>(event.paramId), event.value,
                            event.frame, event.noteId, out, true);
                }
                break;
            }
            case EventType::ParamValue:
            case EventType::ParamMod:       break;   // addressed, not a note stream (ADR-0091)
        }
    }
}

void MpeRouter::noteOn(const Event* events, std::int32_t n, std::int32_t i,
                       MpeOutList& out) noexcept {
    const Event& e = events[i];

    Note* slot = nullptr;
    for (Note& nt : notes_) if (!nt.used) { slot = &nt; break; }
    if (slot == nullptr) { ++tableFull_; return; }

    const std::int16_t key = clampKey(e.dim);
    std::uint8_t chan = 0;
    bool collision = false;

    if (route_ == ExpressionRoute::MpeMidi) {
        // Reserve room for the three reset controls and the note-on together so
        // a refused attack cannot reset a sounding voice on a shared channel.
        if (out.remaining() < 4) {
            out.drop(4);
            return;
        }
        chan = static_cast<std::uint8_t>(allocate(key));

        // THE CHANNEL IS RESET BEFORE THE NOTE. The previous note on this
        // member channel may have ended bent a fifth up; without a reset the
        // new one starts a fifth sharp. The note's own starting values are
        // used where the stream carries them at the same instant -- MPE sends
        // a note's initial bend and timbre before its note-on -- and MPE's
        // neutral values where it does not.
        double pitch = 0.0, pressure = 0.0, timbre = kMpeNeutralTimbre;
        for (std::int32_t j = i + 1; j < n && events[j].frame == e.frame; ++j) {
            const Event& x = events[j];
            if (x.type != EventType::NoteExpression || x.noteId != e.noteId || e.noteId == 0)
                continue;
            switch (static_cast<ExpressionDim>(x.dim)) {
                case ExpressionDim::Pitch:    pitch = x.value; break;
                case ExpressionDim::Pressure: pressure = x.value; break;
                case ExpressionDim::Timbre:   timbre = x.value; break;
                default: break;
            }
        }
        control(chan, kCtrlPitchBend, pitch, e.frame, e.noteId, out);
        control(chan, kCtrlTimbre, timbre, e.frame, e.noteId, out);
        control(chan, kCtrlAfterTouch, pressure, e.frame, e.noteId, out);
    } else {
        for (const Note& nt : notes_) {
            if (nt.used && nt.key == key && nt.channel == 0) {
                collision = true;
                break;
            }
        }
    }

    MpeOut o;
    o.kind = MpeOut::Kind::NoteOn;
    o.channel = chan;
    o.key = key;
    o.noteId = e.noteId;
    o.value = clampUnit(e.value);
    o.frame = e.frame;
    if (!out.push(o)) return;

    const auto c = static_cast<std::size_t>(chan);
    if (route_ == ExpressionRoute::MpeMidi) {
        if (active_[c] != 0) ++shared_;
    } else if (collision) {
        ++collisions_;
    }
    ++active_[c];
    lastOn_[c] = ++clock_;
    slot->used = true;
    slot->id = e.noteId;
    slot->key = key;
    slot->channel = chan;
}

void MpeRouter::noteOff(const Event& e, MpeOutList& out) noexcept {
    Note* nt = nullptr;
    if (e.noteId != 0) {
        nt = find(e.noteId);
    } else {
        // An unassigned id is legal for a note with no expression (events.hpp),
        // so it is matched by key among the other unassigned notes.
        const std::int16_t key = clampKey(e.dim);
        for (Note& k : notes_) if (k.used && k.id == 0 && k.key == key) { nt = &k; break; }
    }
    if (nt == nullptr) { ++unknown_; return; }

    MpeOut o;
    o.kind = MpeOut::Kind::NoteOff;
    o.channel = nt->channel;
    o.key = nt->key;
    o.noteId = nt->id;
    o.value = clampUnit(e.value);
    o.frame = e.frame;
    if (!out.push(o)) enqueuePendingOff(*nt, o.value);

    const auto c = static_cast<std::size_t>(nt->channel);
    if (active_[c] > 0) --active_[c];
    if (active_[c] == 0) lastOff_[c] = ++clock_;
    nt->used = false;
}

void MpeRouter::expression(const Event& e, MpeOutList& out) noexcept {
    const auto d = static_cast<ExpressionDim>(e.dim);
    const auto di = static_cast<std::size_t>(e.dim);
    auto drop = [&]() noexcept {
        if (di < dropped_.size()) ++dropped_[di]; else ++droppedOther_;
    };

    // SC-312: an expression for the whole channel (note 0: the pitch wheel, channel pressure, CC74 as
    // ADI's MIDI input makes them) is the channel's own message on EVERY route, as Live sends it: a VST3
    // takes it through its MIDI map, a CLAP as MIDI. Note expression for note 0 is ignored by synths, and
    // the MIDI routes knew no note 0 and dropped it. Global controls use the master channel. A
    // pitch wheel can use the input channel on a raw MIDI port or when mapped to a parameter there.
    if (e.noteId == 0) {
        const bool mpe = route_ == ExpressionRoute::MpeMidi;
        const std::uint8_t master = mpe ? zone_.masterChannel() : 0;
        switch (d) {
            case ExpressionDim::Pitch: {
                if (e.channel >= caps_.bendParam.size() || !std::isfinite(e.value)) { drop(); return; }
                const bool preserveChannel = !hardwareZone_ && (!mpe || zone_ == MpeOutputZone{}) &&
                    (caps_.preservePitchWheelChannel || caps_.bendParam[e.channel] != kNoParam);
                const auto channel = preserveChannel ? e.channel : master;
                control(channel, kCtrlPitchBend, e.value, e.frame, 0, out, true, kChannelBendSemitones);
                return;
            }
            case ExpressionDim::Pressure:
                control(master, kCtrlAfterTouch, e.value, e.frame, 0, out); return;
            case ExpressionDim::Timbre:
                control(master, kCtrlTimbre, e.value, e.frame, 0, out); return;
            default:
                drop(); return;
        }
    }

    if (route_ == ExpressionRoute::NoteExpression) {
        // Anchored by note id, so no channel or key is needed and the note
        // need not have been seen: a plugin ignores an id it does not know.
        MpeOut o;
        if (!noteExpressionOut(e, caps_, o)) { drop(); return; }
        if (const Note* nt = e.noteId != 0 ? find(e.noteId) : nullptr) o.key = nt->key;
        out.push(o);
        return;
    }

    const Note* nt = e.noteId != 0 ? find(e.noteId) : nullptr;
    if (nt == nullptr) { ++unknown_; return; }

    if (route_ == ExpressionRoute::MpeMidi) {
        switch (d) {
            case ExpressionDim::Pitch:
                control(nt->channel, kCtrlPitchBend, e.value, e.frame, e.noteId, out); return;
            case ExpressionDim::Pressure:
                control(nt->channel, kCtrlAfterTouch, e.value, e.frame, e.noteId, out); return;
            case ExpressionDim::Timbre:
                control(nt->channel, kCtrlTimbre, e.value, e.frame, e.noteId, out); return;
            default:
                drop(); return;
        }
    }

    // Plain: poly aftertouch is the only per-note expression MIDI 1.0 has.
    if (d != ExpressionDim::Pressure) { drop(); return; }
    MpeOut o;
    o.kind = MpeOut::Kind::PolyPressure;
    o.channel = 0;
    o.key = nt->key;
    o.noteId = nt->id;
    o.value = clampUnit(e.value);
    o.frame = e.frame;
    out.push(o);
}

}  // namespace adi::engine
