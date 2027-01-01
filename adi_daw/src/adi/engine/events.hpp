// SPDX-License-Identifier: GPL-3.0-or-later
//
// The event half of a port (ADR-0045), and the type that carries MPE+.
//
// Every port in the graph is a pair — audio buffers AND an event list, never
// one or the other. A typed port is what would force a special case at every
// junction and make "hybrid track" a feature rather than the absence of a
// restriction.
//
// THE VALUE IS A DOUBLE AND THIS IS LOAD-BEARING. ADR-0054: 7-bit and 14-bit
// are wire encodings, and no MIDI byte survives the input parser. A single
// `std::uint8_t` here would quietly undo the whole MPE+ mandate while every
// document still claimed compliance, and nothing would fail — the Continuum's
// extra bits would simply stop arriving. VST3's `INoteExpressionController`
// and CLAP's `CLAP_EVENT_NOTE_EXPRESSION` both take a double, so the narrow
// point in the chain would only ever have been our own code.

#pragma once

#include <cstdint>

namespace adi::engine {

enum class EventType : std::uint8_t {
    NoteOn = 0,
    NoteOff = 1,
    /// Per-note pitch / timbre / pressure. `dim` is `adi::ExpressionDim`.
    NoteExpression = 2,
    /// A parameter's value: the user turned a knob, or its automation moved
    /// it. Addressed to a DEVICE it is normalized 0..1 (ADR-0124's wire unit,
    /// ADR-0165), and the device host converts it to its format's unit -- a
    /// CLAP plain value; a built-in node such as a test gain names its own.
    ParamValue = 3,
    /// A modulation offset applied ON TOP of the stored value, which is not
    /// changed (ADR-0046, ADR-0052). CLAP carries this natively; for VST3 the
    /// host resolves it into a value and keeps the user's setting shadowed.
    ParamMod = 4,
    /// MIDI CC (paramId 0..127) or channel pitch wheel (paramId 129).
    /// Channel 0..15, normalized double, with pitch neutral at .5.
    /// The format host alone narrows a value for a MIDI 1 wire.
    Controller = 5,
    /// Playback selector, normalized 0..1. Not an addressable controller lane.
    ProgramChange = 6,
};

/// NoteExpression's paramId marker for AEXP units. Gain is in dB and pan is
/// signed. Unmarked events keep the existing host-normalized value contract.
inline constexpr std::uint32_t kNativeNoteExpressionUnits = 1;

/// Does this event belong to a NOTE STREAM, and so travel along the chain until
/// something consumes it (ADR-0091)?
///
/// The other two kinds are ADDRESSED: a `ParamValue` or `ParamMod` names a
/// parameter of the node it was pushed to. Forwarding one would have the next
/// node apply node A's parameter 3 as its own parameter 3 -- `GainNode` does
/// exactly that with any matching id -- so they are delivered where they were
/// pushed and nowhere else.
[[nodiscard]] constexpr bool isNoteStream(EventType t) noexcept {
    return t == EventType::NoteOn || t == EventType::NoteOff || t == EventType::NoteExpression ||
           t == EventType::Controller || t == EventType::ProgramChange;
}

struct Event {
    /// Offset from the start of the BLOCK, not of the segment. Segment-relative
    /// offsets would have to be rewritten every time the scheduler split
    /// differently, and a value that changes with how it was scheduled is not
    /// a property of the music.
    std::int32_t frame = 0;

    EventType type = EventType::NoteOn;

    /// The channel a note arrived on. Transport, not identity: ADR-0054 says a
    /// reader MUST NOT reconstruct MPE member allocation from it.
    std::uint8_t channel = 0;

    /// `adi::ExpressionDim` for NoteExpression; unused otherwise.
    std::uint16_t dim = 0;

    /// Anchors expression to its note, matching `ANOT.note_id`. Zero means
    /// unassigned, which is legal for a note that carries no expression.
    /// Controller sources may use it as an internal delivery token; never a
    /// MIDI wire note identity in that case.
    std::uint64_t noteId = 0;

    std::uint32_t paramId = 0;

    /// Floating point, always. See the header comment.
    double value = 0.0;
};

/// Runtime live notes use a separate ID space from Arrangement notes. Keep
/// the spaces disjoint in CLAP and VST3's positive 31-bit IDs as well, since
/// both sources can sound the same key on the same instrument and channel.
inline constexpr auto kLiveNoteIdPrefix = std::uint64_t{1} << 63;

[[nodiscard]] constexpr std::int32_t pluginNoteId(std::uint64_t id) noexcept {
    if (id == 0) return -1;
    constexpr auto live = std::uint64_t{1} << 30;
    const auto serial = (id & ~kLiveNoteIdPrefix) % (live - 1);
    return static_cast<std::int32_t>(serial | ((id & kLiveNoteIdPrefix) ? live : 0));
}

/// A fixed-capacity list over storage someone else owns.
///
/// Fixed because `push` runs on the audio thread and ADR-0010 forbids
/// allocating there. Capacity comes from `prepare`, where allocating is
/// allowed, and an overflow is COUNTED rather than silently dropped: at 500 Hz
/// with heavy polyphony the capacity is a real design number, and "some events
/// vanished sometimes" is exactly the bug nobody can reproduce.
class EventList {
public:
    EventList() = default;
    EventList(Event* storage, std::int32_t capacity) noexcept
        : data_(storage), capacity_(capacity) {}

    [[nodiscard]] std::int32_t size() const noexcept { return size_; }
    [[nodiscard]] std::int32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] std::int64_t dropped() const noexcept { return dropped_; }

    [[nodiscard]] const Event* begin() const noexcept { return data_; }
    [[nodiscard]] const Event* end() const noexcept { return data_ + size_; }

    /// Total: a bad index yields a default Event rather than undefined
    /// behaviour, the same rule `StreamReader::at` follows for a blob.
    [[nodiscard]] Event at(std::int32_t i) const noexcept {
        if (data_ == nullptr || i < 0 || i >= size_) return Event{};
        return data_[i];
    }

    bool push(const Event& e) noexcept {
        if (data_ == nullptr || size_ >= capacity_) { ++dropped_; return false; }
        data_[size_++] = e;
        return true;
    }

    void clear() noexcept { size_ = 0; }
    void resetDropped() noexcept { dropped_ = 0; }

    /// Append every event of `other`, unchanged. What a summing node does with
    /// the event half of its inputs (ADR-0044): audio mixes, events
    /// concatenate.
    void append(const EventList& other) noexcept {
        for (std::int32_t i = 0; i < other.size_; ++i) push(other.data_[i]);
    }

    /// Stable sort by frame, so a segment boundary sees events in time order
    /// and two events at the same frame keep the order they were produced in.
    /// Insertion sort: the lists are short and nearly sorted already, and it
    /// allocates nothing, which `std::stable_sort` does not promise.
    /// A graph slot passes its parallel source list so late MIDI effects
    /// can still reject events invalidated by Stop or Seek.
    void sortByFrame(class Node** origins = nullptr) noexcept {
        for (std::int32_t i = 1; i < size_; ++i) {
            const Event key = data_[i];
            auto* origin = origins ? origins[i] : nullptr;
            std::int32_t j = i - 1;
            while (j >= 0 && data_[j].frame > key.frame) {
                data_[j + 1] = data_[j];
                if (origins) origins[j + 1] = origins[j];
                --j;
            }
            data_[j + 1] = key;
            if (origins) origins[j + 1] = origin;
        }
    }

private:
    Event* data_ = nullptr;
    std::int32_t capacity_ = 0;
    std::int32_t size_ = 0;
    std::int64_t dropped_ = 0;
};

/// A read-only window onto part of an EventList — the events of one segment.
struct EventSpan {
    const Event* first = nullptr;
    std::int32_t count = 0;

    [[nodiscard]] const Event* begin() const noexcept { return first; }
    [[nodiscard]] const Event* end() const noexcept { return first + count; }
    [[nodiscard]] bool empty() const noexcept { return count == 0; }
};

}  // namespace adi::engine
