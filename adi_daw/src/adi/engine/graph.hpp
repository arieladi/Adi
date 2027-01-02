// SPDX-License-Identifier: GPL-3.0-or-later
//
// The audio graph: nodes, the port pair, and the scheduler that decides what
// runs and at what resolution.
//
// Four ADRs meet here and they were taken together, which is why it fits in
// one loop rather than four layers:
//
//   ADR-0042  a block is split at every event boundary, with a floor, so
//             automation does not step at 85 ms
//   ADR-0043  a node with silent inputs, no events and an expired tail is
//             skipped, and its outputs are then silent too
//   ADR-0044  a group is a summing node; suspension propagates up a group
//             tree with no special case for groups
//   ADR-0045  every port is audio AND events, so a hybrid track needs no
//             special case anywhere
//   ADR-0054  the split floor MUST NOT exceed sample_rate/500, or MPE+ is
//             quantised in time
//   ADR-0207  d2, the Processing Precision switch. At 32 (the default) nodes
//             process in 32-bit float and every edge sum into a node is
//             accumulated in 64-bit double and converted once, as Live sums
//             every mix point (Audio Fact Sheet 38.2.4). At 64 every buffer,
//             sum and compensation ring is double, and a node that does not
//             say processesDouble() is handed float, converted either side
//
// No JUCE, no SQLite, no allocation after `prepare` (ADR-0010, ADR-0036). A
// `Graph` is a `BlockProcessor`, so `DeviceCore` drives it with no adapter.
//
// One channel count for the whole graph; Main and Sidechain inputs and one
// output per node. Optional persistent workers execute explicitly independent
// nodes within dependency levels; source/forward/delivery hooks stay serialized.
// Small blocks and callback-affine providers retain the serial path.

#pragma once

#include "adi/engine/events.hpp"
#include "adi/engine/render_workers.hpp"
#include "adi/engine/held_notes.hpp"
#include "adi/engine/process.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace adi::engine {

class ScopeTap;
class StripLaneBindings;
class EventSource;
class Transport;
class ScaleTimeline;

/// Fixed-format staging preserves compatible nodes already prepared by a
/// graph. A mismatch refuses staging; it never re-prepares a live plug-in.
enum class NodePreparePolicy { PrepareAll, PreservePrepared };

struct EventSourceBinding {
    EventSource* source = nullptr;
    std::shared_ptr<void> owner;
};

/// Never skip this node, however quiet it is. `IAudioProcessor::getTailSamples`
/// uses the same convention and this is deliberately the same value.
inline constexpr std::int64_t kInfiniteTail = INT64_MAX;

/// Which input bus an edge feeds.
///
/// Two, not N, and deliberately: a sidechain is the one auxiliary input the
/// rest of the system already names -- ADR-0043 requires that a live sidechain
/// prevent suspension, and it could not say that without the graph being able
/// to tell one apart. An arbitrary bus count is a real requirement and is not
/// this one; it arrives when something needs it.
enum class Bus : std::uint8_t { Main = 0, Sidechain = 1 };

/// Transport at the first sample of a hosted device's current segment.
struct DeviceTransport {
    std::int64_t sample = 0;
    std::int64_t bar = 0; ///< zero-based
    double quarterNotes = 0;
    double barStart = 0;
    double bpm = 120;
    int numerator = 4;
    int denominator = 4;
    bool playing = false;
    bool recording = false; ///< SC-333: playing while ADI records a take (VST3 kRecording, CLAP IS_RECORDING)
    bool looping = false;
    std::int64_t loopBegin = 0;
    std::int64_t loopEnd = 0;
    double loopBeginQuarterNotes = 0;
    double loopEndQuarterNotes = 0;
    std::int64_t nextChange = std::numeric_limits<std::int64_t>::max();
};

/// Session transport at the first sample of a BLOCK, shared by all segments.
/// ADR-0188 d3: only the quarter-note remainder goes to Pd, never absolute ticks.
struct TransportInfo {
    bool playing = false;
    std::int64_t timelineSample = 0;
    double bpm = 120.0;
    int timeSigNumerator = 4;
    int timeSigDenominator = 4;
    std::int64_t bar = 1;             ///< one-based, as in the text projection
    std::int64_t beat = 1;            ///< one-based, in the signature's beat unit
    std::int64_t ticksInQuarter = 0;  ///< absolute musical ticks modulo ADI_PPQ
    /// Immutable scalar automation bindings retained by this graph publication;
    /// null keeps the legacy owner-configured strip bindings.
    const StripLaneBindings* stripLanes = nullptr;
    /// Driver-applied transport identity; seeks can be discontinuous even at equal stamps.
    std::uint64_t transportRevision = 0;
    const Transport* deviceClock = nullptr;
    const void* deviceClockContext = nullptr;
    DeviceTransport (*devicePosition)(const void*, std::int64_t) noexcept = nullptr;
    const ScaleTimeline* scales = nullptr; // borrowed from the pinned transport generation
};

// SC-316: plug-in offsets are local to a segment. The graph owns the storage and
// the producer's identity, shared by every segment and stable across graph swaps.
struct NoteOutput {
    EventList events;
    std::uint32_t owner = 0;
    std::int32_t offset = 0, frames = 0;

    bool note(int frame, bool on, int channel, int key, int wireId, double velocity) noexcept {
        if (frame < 0 || frame >= frames || channel < 0 || channel > 15 || key < 0 || key > 127 ||
            !(velocity >= 0 && velocity <= 1)) return false;
        const auto voice = wireId < 0 ? 0x80000000u + static_cast<unsigned>(channel * 128 + key)
                                      : static_cast<unsigned>(wireId);
        return events.push({offset + frame, on ? EventType::NoteOn : EventType::NoteOff,
                            static_cast<std::uint8_t>(channel), static_cast<std::uint16_t>(key),
                            (std::uint64_t{owner} << 32) | voice, owner, velocity});
    }
};

/// What a node is handed for one SEGMENT of one block.
struct PluginOutput;

struct NodeIo {
    /// Summed inputs. Null when the node has none — an instrument or a clip
    /// reader — and a node must check rather than assume.
    const float* const* in = nullptr;
    float* const* out = nullptr;

    /// Summed sidechain inputs, or null when nothing feeds that bus. A
    /// compressor reads this; everything else ignores it.
    const float* const* sidechain = nullptr;

    std::int32_t channels = 0;
    std::int32_t frames = 0;        ///< frames in THIS segment

    /// Where this segment starts within the block. Events carry block-relative
    /// frames (events.hpp), so a node that wants an offset inside its own
    /// segment computes `e.frame - blockOffset`.
    std::int32_t blockOffset = 0;

    /// Only the events landing in this segment, already sorted by frame.
    EventSpan events;

    /// True when every input channel is silent for this block. A node may use
    /// it to skip work; the scheduler has already used it to decide whether to
    /// call at all.
    bool inputSilent = false;

    /// Separately, because a node may want to know its key input is live while
    /// its main input is not -- which is the point of a sidechain.
    bool sidechainSilent = true;

    double sampleRate = 0.0;
    /// Valid only during process; null without a Session. All segments see
    /// the same block-start values, not values shifted by blockOffset.
    const TransportInfo* transport = nullptr;

    /// ADR-0207 d2, the Processing Precision switch at 64: the same three
    /// buffers at full width. A graph at 64 hands these, and NOT `in`, `out`
    /// and `sidechain`, to a node that says `processesDouble()`; every other
    /// node is handed float pointers as always, the graph converting at its
    /// edges (Cubase: a plug-in that cannot take 64 is processed at 32). At 32
    /// these are null and nothing changes.
    const double* const* in64 = nullptr;
    double* const* out64 = nullptr;
    const double* const* sidechain64 = nullptr;

    /// One physical callback, shared by every transport/event segment, including stopped
    /// callbacks and seeks. No device/SDK query is needed at the processing boundary.
    std::uint64_t renderBlock = 0;
    std::int32_t configuredLatency = 0; ///< this graph publication's cached slot latency
    bool exporting = false; ///< explicit quality intent, not inferred from transport state
    const DeviceTransport* deviceTransport = nullptr; ///< valid only during this call

    NoteOutput* noteOutput = nullptr; // writable only during this segment
    PluginOutput* pluginOutputs = nullptr;

    // Physical input arrival from this callback's latency plan, including
    // when alignment is off. Subtract two arrivals to time a branch-local cue.
    std::int32_t inputArrival = 0;
    // The same arrival as the graph aligns it: 0 when alignment is off. The audio handed to this
    // node is this far behind the transport, so a lane read on the transport is read this far
    // back, as device automation is (ADR-0091 d3, SC-695).
    std::int32_t alignedArrival = 0;

    /// This call is at full width: `out64` is the buffer to write.
    [[nodiscard]] bool wide() const noexcept { return out64 != nullptr; }
};

/// What a node does with the note stream passing through it (ADR-0091).
enum class EventFlow : std::uint8_t {
    /// Note events pass on to whatever this node feeds. The default, and the
    /// right answer for a junction, an audio effect, and a note effect alike.
    Through,
    /// They stop here: an instrument turns notes into audio, and the effects
    /// after it have no use for them.
    Consume,
    /// They stop here and nothing plays them: a send (ADR-0203 d3) carries a
    /// track's audio into a return and never its notes. Unlike Consume, the
    /// node holds no note awake and acknowledges no note-off, because the
    /// track's notes are still on their way to whatever does play them.
    Stop,
};

struct LatencyReport {
    std::int32_t samples = 0;
    bool known = true;
};

struct PathLatency {
    std::int64_t samples = 0;
    bool known = true;
};

/// Addressed events generated FOR a node, once per block (ADR-0165): the
/// automation of a plug-in's parameters. Bound to a graph slot by the owner,
/// called on the audio thread before forwarding and splitting, so each
/// event lands on its own segment boundary like any pushed event (ADR-0042).
class EventSource {
public:
    virtual ~EventSource() = default;
    /// Audio thread. Bounded, allocation-free, no I/O. Push into `out`; a full
    /// list refuses, and the list counts what it refused.
    virtual void emit(EventList& out, std::int32_t frames) noexcept = 0;
    virtual void emitAtInput(EventList& out, std::int32_t frames, std::int32_t) noexcept {
        emit(out, frames);
    }
    /// Sample an optional host bypass lane once per physical block.
    /// Called on the audio thread before forwarding any events.
    virtual bool selectBypassForBlock(bool manualBypass, std::int32_t /*arrival*/) noexcept {
        return manualBypass;
    }
};

/// One processing node.
///
/// The three ADR-0043 declarations default to the CONSERVATIVE answer, matching
/// ADR-0040's rule that a device declaring nothing is never suspended. A node
/// that says nothing keeps running, which is the behaviour that is merely slow
/// rather than the one that is wrong.
class Node {
public:
    virtual ~Node() = default;
    // Set once by the owner before placement. Helpers and track sums have no device row.
    [[nodiscard]] std::int64_t processingDeviceId() const noexcept { return processingDeviceId_; }
    void setProcessingDeviceId(std::int64_t id) noexcept { processingDeviceId_ = id; }
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    virtual void prepare(double /*sampleRate*/, std::int32_t /*maxFrames*/) {}
    virtual void release() {}
    [[nodiscard]] virtual bool wantsDeviceTransport() const noexcept { return false; }
    /// Owner-side shape admission for staged graphs. DeviceNode forwards its
    /// instance's shape epoch. Native fixed-shape nodes retain zero.
    [[nodiscard]] virtual std::uint64_t preparationShapeEpoch() const noexcept { return 0; }

    /// Optional source ownership token, queried ONLY by the realiser off the
    /// callback. A graph keeps streamed pages/workers alive until reclamation;
    /// no reference counting or destruction occurs in process (ADR-0151).
    virtual std::shared_ptr<void> sourceLifetime() const { return {}; }

    /// Audio thread. No allocation, no locks, no throwing.
    virtual void process(const NodeIo& io) noexcept = 0;
    /// Owner queried at prepare. Opt in only if this instance's process,
    /// suspension/tail/tap hooks and private render state can run on any audio
    /// worker, independently of other nodes. Source/forward/delivery hooks
    /// remain serialized on the callback. Default protects host/device thread
    /// affinity. Opted-in nodes restore any FP control state they change.
    /// Duplicate pointers in a graph are always callback-only.
    [[nodiscard]] virtual bool canProcessOnWorker() const noexcept { return false; }
    /// Different adapters of the same device share this key.
    [[nodiscard]] virtual const void* workerAffinity() const noexcept { return this; }

    /// Opt-in device bypass (ADR-0203 d4). The graph keeps a dry delay at
    /// graph precision, including while the node is active, and owns its
    /// history across rebuilds. Bypass never removes the declared latency.
    [[nodiscard]] virtual bool hasBypass() const noexcept { return false; }
    [[nodiscard]] virtual bool bypassed() const noexcept { return false; }
    /// Graph-selected bypass state, sampled before forwarding for this block.
    [[nodiscard]] virtual EventFlow eventFlowAfterBypass(bool) const noexcept { return eventFlow(); }
    [[nodiscard]] virtual std::int64_t tailSamplesAfterBypass(bool) const noexcept { return tailSamples(); }
    virtual void didSuspendAfterBypass(bool) noexcept { didSuspend(); }
    /// Called only after the graph sampled bypass for this block. Do not
    /// re-read the switch: a concurrent toggle must not select undelayed dry.
    virtual void processActive(const NodeIo& io) noexcept { process(io); }
    /// Audio thread, sampled once per bypassed physical block from its pinned PDC plan.
    /// Only native devices with an outstanding transition should opt in.
    [[nodiscard]] virtual bool needsBypassTransition(std::int32_t /*configuredLatency*/) noexcept { return false; }
    /// When requested, service each real segment with no graph output buffers.
    /// Bypass still owns the audible compensated dry signal and all graph taps.
    virtual void processBypassTransition(const NodeIo&) noexcept {}

    /// Notification when scheduling skips a silent node. No DSP work; a strip
    /// uses it to keep watched rings current through silence, and to land a
    /// gain moved while it sleeps, so it wakes at that gain.
    virtual void silenceTaps(const NodeIo&) noexcept {}
    /// Audio owner, once on entry to suspension, after the tail has drained.
    /// Keep this as cheap as silenceTaps. Stateful effects can arm a wake reset.
    virtual void didSuspend() noexcept {}

    /// Capture ports have a lifetime independent of the node. A retired graph can release
    /// its node before a later callback detaches its old scope publication safely.
    struct ScopePorts {
        std::atomic<ScopeTap*> input{nullptr}, output{nullptr};
    };
    [[nodiscard]] std::shared_ptr<ScopePorts> scopePorts() const { return scopePorts_; }
    void setInputTap(ScopeTap* tap) noexcept { scopePorts_->input.store(tap, std::memory_order_release); }
    [[nodiscard]] ScopeTap* inputTap() const noexcept {
        // Synchronize construction directly with the publishing release.
        // One acquire load also gives worker-thread race tools the same
        // happens-before edge, without a separate conditional fence.
        return scopePorts_->input.load(std::memory_order_acquire);
    }
    void setOutputTap(ScopeTap* tap) noexcept { scopePorts_->output.store(tap, std::memory_order_release); }
    [[nodiscard]] ScopeTap* outputTap() const noexcept {
        return scopePorts_->output.load(std::memory_order_acquire);
    }

    /// Prepared source events, once per block BEFORE forwarding/splitting.
    /// Audio-thread contract: bounded, allocation-free, no I/O. Defaults empty.
    virtual void sourceEvents(EventList&, std::int32_t) noexcept {}
    /// After processing, a note-off reached a consuming node or graph output.
    /// Sources retain ownership until this acknowledgement, across PDC queues.
    /// Sources retaining queued events are acknowledged after every accepted
    /// copy on a consumer/output path has left the graph's delay queues.
    virtual void noteOffDelivered(const Event&) noexcept {}
    /// Forwarding refused an off; its source must retain and retry ownership.
    virtual void noteOffRejected(const Event&) noexcept {}
    /// An on reached a consumer/output, or was refused by a forwarding queue.
    /// Kept separate from off ownership so a new source generation can tell a
    /// sounding voice from an on still waiting in a retired graph's PDC queue.
    virtual void noteOnDelivered(const Event&) noexcept {}
    virtual void noteOnRejected(const Event&) noexcept {}
    // Explicit opt-in to retaining queued source events across graph swaps.
    // Graph prepares reachable source lists on the owner; these audio hooks
    // validate immutable authorship/shared ownership without allocating.
    virtual bool retainsQueuedSourceEvents() const noexcept { return false; }
    virtual bool canRetainPendingEvent(const Event&) const noexcept { return false; }
    virtual void pendingEventRetained(const Event&) noexcept {}
    virtual bool retainedEventsStillValid(const Event&) const noexcept { return false; }
    // Immutable owner-assigned prefix; zero means no controller acknowledgements.
    virtual std::uint32_t controllerSourcePrefix() const noexcept {
        return 0;
    }
    virtual void controllerDelivered(const Event &) noexcept {}
    virtual void controllerRejected(const Event &) noexcept {}

    /// How long this node keeps producing after its input goes quiet.
    /// `kInfiniteTail` means never suspend — the right answer for a feedback
    /// delay and for anything that does not know.
    [[nodiscard]] virtual std::int64_t tailSamples() const noexcept {
        return kInfiniteTail;
    }

    /// How many samples this node DELAYS its output by (ADR-0058 decision 1).
    ///
    /// The default is **0, which is the opposite of the tail's default, and
    /// deliberately so.** A node that fails to declare a tail is merely
    /// processed more often than it needed to be. A node that fails to declare
    /// a LATENCY is compensated wrongly -- and a wrong compensation is worse
    /// than none, because it moves audio that was already aligned. Kick
    /// against bass is the case that exposes it, and it would be our own code
    /// producing the complaint.
    ///
    /// So the conservative answer differs per question: never suspend, and
    /// never shift. Both defaults are the one that cannot corrupt.
    ///
    /// NOT included: the device buffer (ADR-0042 decision 7, ADR-0058
    /// decision 4). This is the node's own latency and nothing else; folding
    /// the block size in here makes every compensated track wrong by up to
    /// 4096 samples, which is 85 ms at 48 kHz.
    ///
    /// Reported in samples at the rate passed to `prepare`. A node whose
    /// latency changes at runtime -- a VST3 switching to linear phase --
    /// reports it and does NOT recompute anything itself; ADR-0066 owns what
    /// happens next, off this thread.
    /// A MESSAGE-THREAD question (ADR-0123). The graph asks at prepare and at
    /// every retap and keeps the answer per slot; the audio thread reads that
    /// copy. CLAP's `latency.get` is main-thread only, and a node may be a
    /// plugin.
    [[nodiscard]] virtual std::int32_t latencySamples() const noexcept { return 0; }
    [[nodiscard]] virtual LatencyReport latencyReport() const noexcept { return {latencySamples(), true}; }

    /// One end of a feedback loop (ADR-0203 d3): the writer a return's send
    /// into itself ends in, a sink, or the reader that plays it back into the
    /// return's junction a block later, a source. Its edge is the loop's own
    /// and never the project's compensation -- not delayed, glided or grown --
    /// so the loop's trip is the ring's block and the chain's latency alone:
    /// not the arrival of whatever else feeds the return, nor the return's
    /// own track delay, which its send reports as latency. Nothing else in the
    /// project waits for it (the reader's arrival and latency are 0). Message
    /// thread, asked with `latencySamples`.
    [[nodiscard]] virtual bool closesFeedback() const noexcept { return false; }

    /// Audio thread, at a swap, before the new graph's first block: this
    /// feedback loop's reader is in the graph now playing and was not in the
    /// one played last (ADR-0203 d3), so its loop starts empty rather than
    /// playing what it held when it left. Only a loop's reader is told
    /// (`RealizedGraph::loopReaders`). Bounded, allocation-free.
    virtual void enterPlay() noexcept {}

    /// The `devices.always_process` escape hatch (ADR-0043), for a plugin that
    /// reports no tail and then produces one.
    [[nodiscard]] virtual bool alwaysProcess() const noexcept { return false; }

    /// At graph preparation, opt a hosted plug-in into the output-silence hold.
    [[nodiscard]] virtual bool needsMeasuredTail() const noexcept { return false; }
    /// Callback-safe, temporary protection such as an open editor or armed instrument.
    [[nodiscard]] virtual bool suspensionInhibited() const noexcept { return false; }
    /// A hosted plug-in can request a processing call without sending graph events.
    [[nodiscard]] virtual std::uint64_t processWakeRevision() const noexcept { return 0; }
    /// Owner-side SDK processing identity. Zero uses the graph preparation revision.
    [[nodiscard]] virtual std::uint64_t processingRevision() const noexcept { return 0; }

    /// Whether this node can be handed `NodeIo::in64`/`out64` (ADR-0207 d2).
    /// **False by default, the answer that cannot corrupt:** a node that says
    /// nothing is handed float, as it always was, and a graph at 64 converts
    /// either side of it, so it is processed at 32 inside a 64-bit graph. A
    /// node saying true must then handle BOTH widths: the same node runs in a
    /// graph at 32, where it is handed float. Asked by the graph at `prepare`,
    /// on the message thread, before it prepares the node, and kept until the
    /// graph is next built: a value known at construction. A node that
    /// revises it in its own `prepare` (a CLAP plug-in after a port rescan)
    /// is still handed the width the graph kept, which it takes anyway.
    [[nodiscard]] virtual bool processesDouble() const noexcept { return false; }

    /// The width this build hands the node (ADR-0207 d2): `Float64` when it
    /// said `processesDouble()` in a graph at 64, `Float32` otherwise. Told
    /// by the graph at `prepare`, on the message thread, just before the
    /// node's own `prepare`. A node whose plug-in fixes its sample size when
    /// it is activated -- VST3's `setupProcessing` -- has to know then;
    /// every other node takes the width it is handed and ignores this.
    virtual void willBeHanded(Precision /*width*/) {}

    /// Whether note events stop at this node or pass on (ADR-0091).
    ///
    /// **Through by default, and that is the conservative answer here.** The
    /// two failures are not symmetric. A node that forgets to say `Consume`
    /// passes notes to the effects after it, which ignore them. A node that
    /// said `Consume` by default and forgot `Through` would swallow every note
    /// before it reached the instrument -- silence, which is precisely the
    /// defect this ADR exists to remove. Same principle as the tail and
    /// latency defaults: choose the default whose failure is the harmless one.
    ///
    /// CALLED ON THE AUDIO THREAD, per edge, every block (`forwardEvents`). It
    /// must not allocate, lock or call into a plugin. A device that learns
    /// whether it is an instrument from something expensive -- JUCE's
    /// `getPluginDescription()` builds a description full of `String`s --
    /// answers once at construction and returns the cached value here.
    [[nodiscard]] virtual EventFlow eventFlow() const noexcept { return EventFlow::Through; }
    /// Whether a note-producing node resets its own sounding notes on transport
    /// stop or discontinuity (as MIDI effects do). Pass-through gates leave
    /// live keyboard notes and loop-spanning clip notes alive.
    [[nodiscard]] virtual bool resetsNotesOnTransportDiscontinuity() const noexcept {
        return true;
    }

    [[nodiscard]] virtual const char* name() const noexcept { return "node"; }

    /// ADR-0092: who this node is across rebuilds, when it is a NEW OBJECT in
    /// every graph -- a track's clip reader, which the session builds afresh
    /// at each rebuild. 0, the default, means the object itself: a device, a
    /// strip, anything the session keeps. A node that names itself is, on the
    /// same track in the next graph, the same signal, and the line it feeds
    /// keeps its history.
    [[nodiscard]] virtual std::uint64_t historyName() const noexcept { return 0; }

    /// ADR-0092: what an edge carries when this node ENDS a track's chain, as
    /// a rebuild's handover sees it. A ring's history goes only to a line
    /// carrying the same thing. 0 by default; a summed child's channel half
    /// (ADR-0174) says its output is a console's -- with drive, hotter than
    /// the track by the drive, made up after the group's buss -- so turning
    /// summing on or off never plays one as the other.
    [[nodiscard]] virtual std::uint32_t wireKind() const noexcept { return 0; }

    /// The notes this node has been handed and not released (ADR-0158).
    /// Audio thread; the graph keeps it, and a node never needs to touch it.
    ///
    /// ON THE NODE, NOT THE GRAPH'S SLOT. Every edit publishes a new graph
    /// with new slots, while the plugin behind the node goes on sounding what
    /// it was holding. Only one graph renders a callback (ADR-0092), so one
    /// audio thread is the only writer.
    [[nodiscard]] HeldNotes& heldNotes() noexcept { return held_; }
    [[nodiscard]] const HeldNotes& heldNotes() const noexcept { return held_; }

    /// Standalone addressed-source setup, before Graph::prepare. Each prepared
    /// graph captures its own binding and owner. Changing this does not mutate
    /// already prepared graphs; a realizer may supply an explicit binding.
    void setEventSource(EventSource* source, std::shared_ptr<void> keepAlive) noexcept {
        eventSourceOwner_ = std::move(keepAlive);
        eventSource_.store(source, std::memory_order_release);
    }
    /// Standalone setup inspection. Graph processing uses its captured slot.
    [[nodiscard]] EventSource* eventSource() const noexcept {
        return eventSource_.load(std::memory_order_acquire);
    }
    /// Owner: Graph::prepare captures it with the pointer for its own slot.
    [[nodiscard]] const std::shared_ptr<void>& eventSourceLifetime() const noexcept {
        return eventSourceOwner_;
    }

protected:
    Node() = default;
    // A native transform can deliberately emit nothing (a gate or a delayed note).
    // Hosted instruments with an unused event bus retain SC-316 through behaviour.
    void enableNoteOutput(bool transform = false) noexcept {
        transformsNotes_ = transform;
        static std::atomic<std::uint32_t> next{0x40000000u};
        noteOwner_ = next.fetch_add(1, std::memory_order_relaxed);
    }

private:
    friend class Graph;
    std::int64_t processingDeviceId_ = 0;
    struct Preparation {
        double sampleRate = 0.0;
        std::int32_t maxFrames = 0, channels = 0;
        Precision precision = Precision::Float32, handed = Precision::Float32;
        std::uint64_t shape = 0, revision = 0;
        bool known = false, ready = false;
    } preparation_;
    HeldNotes held_;
    std::uint32_t noteOwner_ = 0;
    bool notesPlaying_ = false, transformsNotes_ = false;
    std::int64_t expectedNoteSample_ = 0;
    std::uint64_t noteRevision_ = 0;
    const std::shared_ptr<ScopePorts> scopePorts_ = std::make_shared<ScopePorts>();
    std::atomic<EventSource*> eventSource_{nullptr};
    std::shared_ptr<void> eventSourceOwner_;
};

/// One graph-owned secondary output. A plug-in can render several segments
/// before its listeners run. Keep each at its block offset until consumed.
struct PluginOutput final : Node {
    PluginOutput(std::uint32_t port, std::int32_t width) : index(port), channels(width) {}
    std::uint32_t index;
    PluginOutput* next = nullptr;
    void prepare(double, std::int32_t frames) override {
        stride = frames;
        data.assign(static_cast<std::size_t>(channels) * static_cast<std::size_t>(frames), 0.);
    }
    template<class Sample>
    void write(const NodeIo& io, Sample* const* bus, std::int32_t count) noexcept {
        if (!bus || count <= 0) return;
        for (std::int32_t c = 0; c < channels; ++c) {
            const auto src = count == 1 && c == 1 ? 0 : c;
            if (src < count && bus[src])
                std::copy_n(bus[src], io.frames, channel(c) + io.blockOffset);
        }
    }
    const char* name() const noexcept override { return "instrument output"; }
    bool alwaysProcess() const noexcept override { return true; }
    bool processesDouble() const noexcept override { return true; }
    void process(const NodeIo& io) noexcept override {
        for (std::int32_t c = 0; c < channels; ++c) {
            auto* src = channel(c) + io.blockOffset;
            if (io.wide()) std::copy_n(src, io.frames, io.out64[c] + io.blockOffset);
            else for (std::int32_t i = 0; i < io.frames; ++i)
                io.out[c][io.blockOffset + i] = static_cast<float>(src[i]);
            std::fill_n(src, io.frames, 0.);
        }
    }
private:
    double* channel(std::int32_t c) noexcept {
        return data.data() + static_cast<std::size_t>(c) * static_cast<std::size_t>(stride);
    }
    std::int32_t channels, stride = 0;
    std::vector<double> data;
};

using NodeId = std::int32_t;
inline constexpr NodeId kInvalidNode = -1;

struct TrackProcessingTime {
    std::int64_t track = 0;
    std::uint64_t nanoseconds = 0, totalNanoseconds = 0;
};
struct DeviceProcessingTime {
    std::int64_t track = 0, device = 0;
    std::uint64_t nanoseconds = 0;
};
struct ProcessingPeaks {
    std::uint64_t block = 0;
    TrackProcessingTime track;
    DeviceProcessingTime device;
};
struct TrackProcessingBlock {
    std::uint64_t block = 0, frames = 0, totalFrames = 0;
    double sampleRate = 0;
    std::vector<TrackProcessingTime> tracks;
    std::vector<DeviceProcessingTime> devices;
};

struct GraphStats {
    std::int64_t blocks = 0;
    std::int64_t segments = 0;       ///< sum over blocks; 1 per block when no events
    std::int64_t nodeCalls = 0;
    std::int64_t nodesSuspended = 0; ///< node-blocks skipped by ADR-0043
    std::int64_t suspendClears = 0;  ///< buffer clears on suspension: once per silence, not per block
    std::int64_t inputsSkipped = 0;  ///< sleeping sources a consumer did not read (zero-delay edges)
    std::int64_t eventsDropped = 0;
    std::int64_t eventsForwarded = 0; ///< deliveries made along an edge (ADR-0091)
    std::int64_t eventsDeferred = 0;  ///< held for a later block by a delay
    /// Mix-point segments summed in double (ADR-0207 d2): two or more inputs
    /// that could each add something. One live input needs no sum at all.
    std::int64_t wideMixes = 0;
    std::int64_t parallelLevels = 0;
    std::int64_t workerNodeBlocks = 0;
    std::int64_t workerFallbacks = 0;
};

/// A fixed delay, applied to one input edge so that two paths of unequal
/// latency reach their consumer aligned (ADR-0058).
///
/// A ring rather than a memmove: at 4096 frames and a few thousand samples of
/// compensation, shuffling the history every block is real work for no reason.
/// Prepared once, never allocates afterwards.
///
/// FLOAT OR DOUBLE, chosen at `prepare` (ADR-0207 d2): a graph at the
/// Processing Precision switch's 64 compensates in double, so a delayed edge
/// carries the bits it was given. One class with two storages rather than a
/// template, so the graph's compensation code -- arrival, retap, escalation,
/// collection, the handover -- stays one path for both widths; only `process`
/// and `offerRing` come in two widths, and each refuses the other's line.
class DelayLine {
public:
    DelayLine() = default;

    // MOVE, WRITTEN BY HAND, because the atomics make the implicit one
    // disappear and `Slot::inDelays` is a vector that resizes. Only the
    // message thread moves a delay line -- during construction, before the
    // graph runs -- so loading the atomics relaxed here is not a shortcut.
    DelayLine(DelayLine&& o) noexcept { *this = std::move(o); }
    DelayLine& operator=(DelayLine&& o) noexcept {
        if (this == &o) return *this;
        buf_ = std::move(o.buf_);
        incoming_ = std::move(o.incoming_);
        wbuf_ = std::move(o.wbuf_);
        wincoming_ = std::move(o.wincoming_);
        wide_ = o.wide_;
        capacity_ = o.capacity_;
        ring_ = o.ring_;
        delay_ = o.delay_;
        channels_ = o.channels_;
        write_ = o.write_;
        inCapacity_ = o.inCapacity_;
        inRing_ = o.inRing_;
        inWrite_ = o.inWrite_;
        targetDelay_ = o.targetDelay_;
        primeRemaining_ = o.primeRemaining_;
        limit_ = o.limit_;
        filled_ = o.filled_;
        inFilled_ = o.inFilled_;
        quiet_ = o.quiet_;
        ran_ = o.ran_;
        graphSequence_ = o.graphSequence_;graphTarget_ = o.graphTarget_;
        graphWarmTarget_ = o.graphWarmTarget_;graphActiveTarget_=o.graphActiveTarget_;
        target_.store(o.target_.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
        gliding_.store(o.gliding_.load(std::memory_order_relaxed),
                       std::memory_order_relaxed);
        grow_.store(o.grow_.load(std::memory_order_relaxed),
                    std::memory_order_relaxed);
        return *this;
    }
    DelayLine(const DelayLine&) = delete;
    DelayLine& operator=(const DelayLine&) = delete;

    /// `capacity` is the LARGEST delay this line will ever be asked for, not
    /// the delay itself. Sizing the ring bigger than the tap is what makes a
    /// runtime latency change possible without allocating: the tap moves
    /// inside a ring that already holds the history (ADR-0079). `wide` holds
    /// the history in double (ADR-0207 d2).
    void prepare(std::int32_t channels, std::int32_t capacity, bool wide = false);

    /// The delay in effect, taking hold at once. Message thread, before the
    /// graph runs.
    void setDelay(std::int32_t d) noexcept;

    void reset() noexcept;

    /// `frames` samples of `src` delayed into `dst`, for one channel. Safe to
    /// call with src == dst. The width must be the line's: a call of the
    /// other width passes `src` through undelayed, as an unprepared line does.
    void process(std::int32_t channel, const float* src, float* dst,
                 std::int32_t frames) noexcept;
    void process(std::int32_t channel, const double* src, double* dst,
                 std::int32_t frames) noexcept;

    /// The delay in effect. The audio thread moves it at the end of a glide
    /// and at a grow's swap, so another thread reads it only while the line
    /// is not being processed; `capacity` too, or once `growing()` is false.
    [[nodiscard]] std::int32_t delay() const noexcept { return delay_; }
    [[nodiscard]] std::int32_t capacity() const noexcept { return capacity_; }
    /// The history is held in double.
    [[nodiscard]] bool wide() const noexcept { return wide_; }

    // --- moving the tap within the ring (ADR-0079) -------------------------

    /// Ask for a new delay, reached by a crossfade across the next block.
    /// Refused -- and returns false -- when it does not fit the ring, because
    /// growing the ring means allocating and that is the audio thread's one
    /// prohibition (ADR-0010). A false here is the signal to escalate.
    ///
    /// Safe to call from the message thread while the audio thread processes:
    /// it writes two atomics and reads nothing the audio thread writes. While
    /// a bigger ring is being handed over, "fits" means fits THAT ring, and
    /// the move waits for the swap: the old ring is on its way out. Either
    /// way a move waits, held, until the ring holds that much real history:
    /// a ring fresh from a swap holds what was written since its offer, and
    /// a tap past that reads zeros, which is a dropout (ADR-0085).
    bool beginGlide(std::int32_t d) noexcept;

    [[nodiscard]] bool gliding() const noexcept {
        return gliding_.load(std::memory_order_relaxed);
    }
    /// Active target. A standalone glide/offer publishes it immediately;
    /// graph-managed requests become active with a complete physical PDC plan.
    [[nodiscard]] std::int32_t target() const noexcept {
        return target_.load(std::memory_order_acquire);
    }

    // --- growing the ring itself (ADR-0085) --------------------------------

    /// Hand this line a BIGGER ring for a delay that does not fit the current
    /// one. MESSAGE THREAD: the allocation happens in the caller, which is the
    /// entire point.
    ///
    /// The handover is not instant and cannot be. A new ring holds no history,
    /// and the history for a delay longer than the old capacity **was never
    /// stored anywhere** -- so there is nothing to copy and no cleverness that
    /// avoids waiting. The line therefore writes into BOTH rings while
    /// continuing to read the old one at the old delay, and switches once the
    /// new ring genuinely holds `targetDelay` samples. The compensation is
    /// stale for that window, and stale is the right failure: the alternative
    /// is silence, which is a dropout.
    ///
    /// Returns false when a previous offer is still in flight; the caller
    /// retries after `collectRing`. A ring of the other width is refused, and
    /// so is any ring for a line that has none (no delay and no headroom):
    /// nothing would run its grow, and only a rebuild gives it a ring.
    bool offerRing(std::vector<float> ring, std::int32_t capacity,
                   std::int32_t targetDelay);
    bool offerRing(std::vector<double> ring, std::int32_t capacity,
                   std::int32_t targetDelay);

    /// MESSAGE THREAD. Takes back the buffer the audio thread finished with,
    /// and frees the line for another offer. Empty when there is nothing to
    /// collect. The audio thread never deallocates; it swaps and parks. A
    /// wide line's retired ring is freed here too, and an empty vector
    /// returned: `reclaim` is the call that says whether anything was.
    std::vector<float> collectRing();

    /// MESSAGE THREAD: `collectRing` for either width. True when a retired
    /// ring was freed.
    bool reclaim();

    /// MESSAGE THREAD: the largest delay a glide may be asked for now (the
    /// ring's, or an offered ring's).
    [[nodiscard]] std::int32_t limit() const noexcept { return limit_; }

    /// An offer is in flight: priming, fading, or waiting to be collected.
    [[nodiscard]] bool growing() const noexcept {
        return grow_.load(std::memory_order_acquire) != Grow::Idle;
    }
    /// Samples of history the new ring still needs. Zero once it is ready.
    /// The audio thread's count, read like `delay`.
    [[nodiscard]] std::int32_t primeRemaining() const noexcept {
        return primeRemaining_;
    }

    /// The furthest back any tap in flight reads: the current delay, a glide's
    /// target, or a growing ring's target, whichever is longest. AUDIO THREAD.
    ///
    /// This is how many samples of this edge's past are still due to come out.
    /// A node whose inputs have gone silent must keep running at least this
    /// long, or those samples are never heard (see `Graph::runNode`).
    [[nodiscard]] std::int32_t reach() const noexcept {
        std::int32_t r = delay_;
        if(graphSequence_ && graphWarmTarget_>r)r=graphWarmTarget_;
        if (gliding_.load(std::memory_order_acquire)) {
            const std::int32_t t = target_.load(std::memory_order_relaxed);
            if (t > r) r = t;
        }
        const Grow g = grow_.load(std::memory_order_acquire);
        if ((g == Grow::Priming || g == Grow::Ready || g == Grow::Fading) && targetDelay_ > r) r = targetDelay_;
        return r;
    }

    /// Bytes this line holds, both rings included while one is in flight.
    [[nodiscard]] std::size_t bytes() const noexcept {
        return (buf_.size() + incoming_.size()) * sizeof(float) +
               (wbuf_.size() + wincoming_.size()) * sizeof(double);
    }

    /// Anything that spans a block is in progress, so the caller must not take
    /// a shortcut. One predicate rather than two, because the fast path in
    /// `Graph::accumulate` forgot `gliding()` once already.
    [[nodiscard]] bool busy() const noexcept {
        // Keep already-ready history alive while another line still warms.
        // Releasing the zero-delay fast path early would forget it and let
        // staggered lines alternate forever behind the complete-plan barrier.
        return gliding() || growing() || (graphSequence_ && graphWarmTarget_>0);
    }

    // --- per-edge state, shared across channels ----------------------------

    /// One edge's view of the line, taken ONCE before its first channel and
    /// handed to every channel and to `endEdge`. AUDIO THREAD.
    ///
    /// It is what makes a live graph's grow safe. The message thread writes
    /// the incoming ring's cursor and prime count when it offers a ring
    /// (Idle) and clears them when it collects one (Spent); the audio thread
    /// owns them only from Priming to the swap. So the snapshot carries them
    /// only in those two states, and only then are they written back: a
    /// round trip in any other state is a write racing the message thread's,
    /// and one that lands after an offer erases the prime count, so the edge
    /// swaps to its new ring at once and plays its zeros.
    ///
    /// The state is loaded once for the same reason the cursors are shared:
    /// a grow published between two channels would otherwise have the left
    /// channel write one ring and the right both.
private:
    enum class Grow : std::uint8_t {
        Idle,      ///< one ring
        Offered,   ///< graph resource, not admitted until a physical boundary
        Priming,   ///< two rings; writing both, reading the old
        Ready,     ///< graph resource has history, still reads the old target
        Fading,    ///< two rings; crossfading old tap to new
        Spent,     ///< swapped; the old buffer is parked for collection
    };

public:
    class Edge {
        friend class DelayLine;
        Grow grow_ = Grow::Idle;
        bool glide_ = false;
        std::int32_t target_ = 0;
        std::int32_t write_ = 0;
        std::int32_t inWrite_ = 0;
        std::int32_t primeRemaining_ = 0;
        std::int32_t offset_ = 0, blockFrames_ = 0;
    };
    [[nodiscard]] Edge beginEdge() const noexcept;
    /// `process` for one channel of the edge `e` began.
    void process(const Edge& e, std::int32_t channel, const float* src, float* dst,
                 std::int32_t frames) noexcept;
    void process(const Edge& e, std::int32_t channel, const double* src, double* dst,
                 std::int32_t frames) noexcept;
    /// ONCE per edge, after its last channel: ends a glide and advances the
    /// grow state machine, from the state the edge was processed in.
    /// `silentSource`: what the edge wrote was the source's silence (its
    /// block was all zero), which `due` and `forgetAllButSilence` count on.
    void endEdge(const Edge& e, bool silentSource = false) noexcept;

    /// The cursors and counters an edge shares across its channels, for a
    /// line one thread drives alone (a node's own delay, a test). A caller
    /// processing several channels must restore these between them and call
    /// `endEdge` once after the last: getting it wrong does not pull stereo
    /// apart -- every channel drifts identically -- it makes the compensation
    /// the wrong LENGTH from the next block on. A graph's edges, which the
    /// message thread grows while they play, use `Edge` instead.
    struct Cursors {
        std::int32_t write = 0;
        std::int32_t inWrite = 0;
        std::int32_t primeRemaining = 0;
    };
    [[nodiscard]] Cursors cursors() const noexcept {
        return Cursors{write_, inWrite_, primeRemaining_};
    }
    void setCursors(const Cursors& c) noexcept {
        write_ = c.write;
        inWrite_ = c.inWrite;
        primeRemaining_ = c.primeRemaining;
    }

    /// Called ONCE per edge, after every channel has been processed. Ends a
    /// glide and advances the grow state machine. With `Cursors`: one thread.
    void endEdge() noexcept { endEdge(beginEdge()); }

    /// ADR-0092: take the history `old` has been accumulating, so this line's
    /// tap reads what the old one would have read. AUDIO THREAD, at a graph
    /// swap: it copies and allocates nothing.
    ///
    /// Only what THIS line's tap reaches is copied -- `min(delay, capacity,
    /// old capacity)` samples per channel. A ring carries thousands of samples
    /// of headroom (ADR-0088), and copying all of it would make a rebuild cost
    /// in proportion to headroom rather than to compensation. What lies beyond
    /// the old ring's capacity was never stored, and is not invented. An old
    /// line in the middle of a grow is copied from whichever of its two rings
    /// holds more of the edge's past. The line then counts what it was handed
    /// as its history and nothing more, so a glide past it waits for the rest.
    /// Only what the old line really holds is copied: a ring its edge left
    /// unwritten (`forget`) hands on silence, not what it last had. What it
    /// hands on that is not silence is audio still due out, which keeps this
    /// line's consumer awake until it has played it (`due`).
    ///
    /// True when it copied anything: what a host may count as carried.
    bool adoptHistory(const DelayLine& old) noexcept;

    /// AUDIO THREAD: this edge's segment went by without its ring being
    /// written, and the source may have been playing -- `Graph::accumulate`'s
    /// zero-delay fast path, and a sleeping source's edge at zero -- so the
    /// ring no longer holds the edge's history. A glide away from zero waits,
    /// held, until the ring holds what its tap reads, instead of reading what
    /// the ring held the last time the edge had a delay (ADR-0079 d2: both
    /// taps read the SAME history). And a handover carries nothing that is
    /// not this edge's.
    void forget() noexcept {
        filled_ = 0;
        quiet_ = 0;
        segmentGrow_ = Grow::Idle;
        segmentGlide_ = false;
    }

    /// AUDIO THREAD: the consumer falls asleep, so the ring goes unwritten
    /// through a silence. Every input of a sleeping node is silent, so the
    /// silence the ring last took in (`quiet_`) is still the edge's newest
    /// past, and only what lies behind it stops being so. A glide that reads
    /// no further than that silence goes on at the wake as if the ring had
    /// been written all along, which is what the drain bought.
    void forgetAllButSilence() noexcept {
        if (filled_ > quiet_) filled_ = quiet_;
    }

    /// AUDIO THREAD: whether this line's consumer must run although every
    /// input is silent. Either audio is still due out -- the newest real
    /// history its taps reach is not all silence -- or a glide is pending.
    /// Run now, in the silence, a glide crossfades silence into silence and
    /// waits for any history it needs where nobody hears it, so the wake
    /// plays at the new alignment from its first sample. Left for the wake,
    /// it fades the onset in, or plays it at the old alignment while it
    /// waits.
    [[nodiscard]] bool due() const noexcept {
        if(graphSequence_) {
            const auto g=grow_.load(std::memory_order_acquire);
            if(graphWarmTarget_>0 || (g!=Grow::Idle&&g!=Grow::Spent))return true;
        }
        if (gliding_.load(std::memory_order_acquire)) return true;
        const std::int32_t r = reach();
        return quiet_ < (filled_ < r ? filled_ : r);
    }

private:
    friend class Graph;
    void manageGraph(std::atomic<std::uint64_t>* sequence,std::atomic<std::int32_t>* target) noexcept {
        graphSequence_=sequence;graphTarget_=target;graphWarmTarget_=0;
    }
    void publishGraphTarget(std::int32_t) noexcept;
    void admitGraphResource() noexcept;
    void warmGraphTarget(std::int32_t d) noexcept {graphWarmTarget_=(std::min)((std::max)(0,d),capacity_);}
    [[nodiscard]] bool canApplyGraphTarget(std::int32_t) const noexcept;
    void applyGraphTarget(std::int32_t) noexcept;
    [[nodiscard]] std::int32_t appliedTarget() const noexcept {return graphSequence_?graphActiveTarget_:delay_;}
    template <typename T>
    [[nodiscard]] static T tapAt(const T* hist, std::int32_t w,
                                 std::int32_t ring, std::int32_t d) noexcept {
        std::int32_t r = w - d;
        if (r < 0) r += ring;
        return hist[r];
    }
    // The render thread chooses taps once per block. Only ring cursors
    // and the remaining prime count advance at segment boundaries.
    Grow segmentGrow_ = Grow::Idle;
    bool segmentGlide_ = false;
    std::int32_t segmentTarget_ = 0;
    [[nodiscard]] Edge beginSegment(std::int32_t offset, std::int32_t blockFrames) noexcept;
    void readCursors(Edge&) const noexcept;
    // One body for both widths, over the storage of that width.
    template <typename T>
    void run(const Edge& e, std::vector<T>& buf, std::vector<T>& incoming,
             std::int32_t channel, const T* src, T* dst, std::int32_t frames) noexcept;
    template <typename T>
    void processGrowing(std::vector<T>& buf, std::vector<T>& incoming, std::int32_t channel,
                        const T* src, T* dst, std::int32_t frames, const Edge& e) noexcept;
    /// AUDIO THREAD, once `delay_` holds what a glide or a swap reached: the
    /// glide flag comes down unless a newer delay was asked for meanwhile.
    void settle() noexcept;
    template <typename T>
    bool offer(std::vector<T>& incoming, std::vector<T> ring, std::int32_t capacity,
               std::int32_t targetDelay);
    template <typename T, typename U>
    void adopt(std::vector<T>& buf, const std::vector<U>& from, std::int32_t fromRing,
               std::int32_t fromWrite, std::int32_t k) noexcept;

    std::vector<float> buf_;        ///< channels * ring_, at 32
    // Set only during graph preparation. Owner stages targets; audio alone
    // controls active glides/history and resource admission at callback boundaries.
    std::atomic<std::uint64_t>* graphSequence_ = nullptr;
    std::atomic<std::int32_t>* graphTarget_ = nullptr;
    std::int32_t graphWarmTarget_ = 0; // audio only
    std::int32_t graphActiveTarget_ = 0; // configured target, audio only
    std::int32_t capacity_ = 0;     ///< the largest delay that fits
    std::int32_t ring_ = 0;         ///< capacity_ + 1; see graph.cpp
    std::int32_t delay_ = 0;
    std::int32_t channels_ = 0;
    std::int32_t write_ = 0;

    // The offered ring, and after the swap the retired one. Only ever touched
    // by one thread at a time: the message thread fills it before publishing
    // `Priming`, the audio thread owns it until it publishes `Spent`, and the
    // message thread takes it back after observing that.
    std::vector<float> incoming_;
    // The same two at 64; a line uses one pair, the other stays empty.
    std::vector<double> wbuf_;
    std::vector<double> wincoming_;
    bool wide_ = false;
    std::int32_t inCapacity_ = 0;
    std::int32_t inRing_ = 0;
    std::int32_t inWrite_ = 0;
    std::int32_t targetDelay_ = 0;
    std::int32_t primeRemaining_ = 0;
    // MESSAGE THREAD ONLY: the largest delay a glide may ask for, which is
    // the ring's capacity, or the offered ring's from the offer on. The audio
    // thread swaps `capacity_` itself, so the message thread never reads it
    // while a grow is in flight.
    std::int32_t limit_ = 0;
    // AUDIO THREAD: how much of `buf_` behind the cursor is real history, up
    // to the capacity. All of it at `prepare` (the silence before the stream
    // is real); after a swap, what the new ring was written since its offer.
    // A glide waits until the ring holds its target. `inFilled_` is the same
    // count for the incoming ring: zeroed by the offer, the audio thread's
    // from Priming to the swap. `ran_` is the frames the edge in hand ran.
    std::int32_t filled_ = 0;
    std::int32_t inFilled_ = 0;
    // AUDIO THREAD: how much of the newest history is known silence, at most
    // `filled_`: what a silent source wrote since the last block that was
    // not, or all of the ring at `prepare`.
    std::int32_t quiet_ = 0;
    std::int32_t ran_ = 0;

    // Written by the message thread, read by the audio thread. Two plain
    // atomics rather than a published schedule: while the new delay FITS, a
    // latency change needs no new buffers, so there is nothing to publish and
    // nothing to reclaim (ADR-0079).
    std::atomic<std::int32_t> target_{0};
    std::atomic<bool> gliding_{false};
    std::atomic<Grow> grow_{Grow::Idle};
};

/// A DAG of nodes, scheduled per block.
class RenderWorkers;
class Graph final : public BlockProcessor {
    friend struct GraphPdcTestAccess;
public:
    /// Upper bound on compensated delay per node/edge (~100 s at 48 kHz).
    /// Prevents signed 32-bit overflow and multi-gigabyte allocations from a
    /// plug-in reporting extreme or garbage latency.
    static constexpr std::int32_t kMaxCompensationSamples = 4'800'000;

    Graph();
    ~Graph() override;

    // --- construction, message thread only ---------------------------------

    /// Adds a node and returns its id. The graph does not own it; nodes outlive
    /// the graph, because ADR-0042's decision 5 says a device change must not
    /// disturb the project and the project is where nodes come from.
    NodeId addNode(Node& node, std::optional<std::int32_t> fixedLatency = std::nullopt,
                   std::optional<std::int64_t> track = {}, bool rackOff = false);
    using ProcessingClock = std::uint64_t (*)() noexcept;
    // One physical callback may render several slices. Only the driver publishes, after workers finish.
    void beginTrackTiming(std::uint64_t block, ProcessingClock = nullptr) noexcept;
    ProcessingPeaks finishTrackTiming(std::uint64_t block) noexcept;
    // Owner only. Running totals include callbacks between two window frames.
    [[nodiscard]] std::optional<TrackProcessingBlock> trackProcessingTime() const;
    // Owner preflight on a newly constructed graph. No node prepare, SDK calls,
    // buffers or publication; reuse the same topology authority as prepare.
    [[nodiscard]] bool validateTopology() { error_.clear(); return topoSort(); }
    /// Construction only. An explicit null binding suppresses a node's legacy
    /// source. Owners are retired with the graph, never on the callback.
    void bindPluginOutput(NodeId source, PluginOutput& output);
    bool setEventSource(NodeId, EventSourceBinding);
    void setNodePreparePolicy(NodePreparePolicy policy) noexcept {
        nodePreparePolicy_ = policy;
        prepared_ = false;
    }
    /// Owner-only admission immediately before publishing a ready graph.
    [[nodiscard]] bool preparationCurrent() const noexcept;

    /// `from` feeds `to`. Multiple edges into one node are SUMMED, which is
    /// what makes a group a node with no device rather than a special case
    /// (ADR-0044).
    bool connect(NodeId from, NodeId to, Bus bus = Bus::Main);
    /// Owner only. Check a proposed dependency against both audio buses.
    [[nodiscard]] bool wouldCycle(NodeId from, NodeId to) const;
    bool connectTrackRoute(NodeId from, NodeId to, Bus bus, std::int64_t sourceTrack);

    /// How many nodes have been added. Lets a caller assert what it built
    /// rather than describe it -- realisation's decision to emit no node for a
    /// VCA is only a claim without this.
    [[nodiscard]] std::size_t nodeCount() const noexcept { return slots_.size(); }

    /// The id this graph gave `node`, or kInvalidNode. A linear scan, for the
    /// message thread and tests: since ADR-0163 a track's output is its strip,
    /// so `outputFor` no longer names the last device.
    [[nodiscard]] NodeId find(const Node& node) const noexcept {
        for (std::size_t i = 0; i < slots_.size(); ++i)
            if (slots_[i].node == &node) return static_cast<NodeId>(i);
        return kInvalidNode;
    }

    /// The node whose output is the graph's output. Exactly one.
    void setOutput(NodeId id) { output_ = id; }

    /// Channels for every buffer in the graph. One count for now; see the
    /// header's list of what this is not.
    void setChannels(std::int32_t n) { channels_ = n > 0 ? n : 2; }

    /// The Processing Precision switch (ADR-0207 d2). Message thread, before
    /// `prepare`, which sizes every buffer at this width. At 64 each node's
    /// output, every sum and every compensation ring is double; a node that
    /// does not `processesDouble()` is handed float, converted either side.
    /// A different precision is a different graph, as a different block size
    /// is: the caller builds one and publishes it.
    void setPrecision(Precision p) noexcept {
        if (p != precision_) prepared_ = false;
        precision_ = p;
    }
    [[nodiscard]] Precision precision() const noexcept { return precision_; }

    /// Build-time alignment policy. Intrinsic device latency and delayed dry
    /// bypass remain intact. Change by building/publishing a new graph.
    void setDelayCompensation(bool on) noexcept {
        if(on!=delayCompensation_)prepared_=false;
        delayCompensation_=on;
    }
    [[nodiscard]] bool delayCompensation() const noexcept { return delayCompensation_; }

    /// Owner only, then prepare before rendering. Zero workers preserves the
    /// serial path. Nonzero uses at most 16 persistent participants; frames
    /// and eligible level width must meet the explicit measured thresholds.
    /// No implicit platform heuristic is hidden in the callback.
    bool setParallelRendering(std::uint32_t workers,std::int32_t minimumFrames,
                              std::uint32_t minimumNodes,RenderWorkers::Initializer initialize=nullptr,
                              void* context=nullptr) noexcept;
    [[nodiscard]] std::uint32_t renderWorkerCount() const noexcept;

    /// Per-node event capacity. At 500 Hz with heavy polyphony this is a real
    /// design number rather than a formality (events.hpp).
    /// Per-node event capacity. Zero -- the default -- DERIVES it at `prepare`
    /// from the block size, because one fixed number is wrong at one end or
    /// the other of a 64-to-4096 range.
    ///
    /// The arithmetic that forced this: a Continuum at 500 Hz across a
    /// 4096-frame block is 42.7 update frames, and at three dimensions that is
    /// 128 events per note. A fixed 1024 therefore drops packets from TEN
    /// NOTES onwards -- on exactly the instrument ADR-0054 was written for,
    /// and silently apart from a counter nobody was reading.
    void setEventCapacity(std::int32_t n) { eventCapacity_ = n > 0 ? n : 0; }

    /// Simultaneous notes the derived capacity is sized for.
    void setMaxPolyphony(std::int32_t n) { maxPolyphony_ = n > 0 ? n : 16; }

    /// What `prepare` would allocate per node, so the arithmetic is testable
    /// rather than a comment (ADR-0056).
    [[nodiscard]] static std::int32_t deriveEventCapacity(
        double sampleRate, std::int32_t maxFrames, std::int32_t polyphony) noexcept;

    /// The capacity actually in use after `prepare`.
    [[nodiscard]] std::int32_t eventCapacity() const noexcept { return eventCapacity_; }

    /// Events for the next block, in block-relative frames. Called from the
    /// message thread before the block, or by a clip reader node.
    bool pushInputEvent(NodeId to, const Event& e);

    // --- BlockProcessor ----------------------------------------------------

    void prepare(double sampleRate, std::int32_t maxFrames) override;
    void process(const AudioIo& io) noexcept override;
    // Skip the outgoing routes of the sorted track IDs for this physical slice.
    void processWithExcludedTracks(const AudioIo&, std::span<const std::int64_t>) noexcept;
    [[nodiscard]] bool copyMainOutput(const AudioIo& io) const noexcept { return copyNodeOutput(output_, io); }
    void release() override;

    /// Processing owner only, after process and before the next process.
    /// The graph must remain prepared/alive; GraphHost::copyRenderedOutput
    /// provides publication lifetime inside a callback. Copies at graph precision;
    /// out64 retains double samples and extra destination channels are silence.
    /// False (and clears output) for an invalid node, stale/unprepared graph or
    /// a frame count different from the last successful process call.
    [[nodiscard]] bool copyNodeOutput(NodeId, const AudioIo&) const noexcept;
    void addHardwareOutput(NodeId, int packed, bool mono, const AudioIo&) const noexcept;
    /// Cached arrival + node latency, at the same output point. No device call.
    [[nodiscard]] std::optional<std::int64_t> outputLatencyOf(NodeId) const noexcept;
    /// Offline render output latency: arrival + own latency with PDC on,
    /// or earliest non-loop main-input arrival + own latency with PDC off.
    /// Reads one coherent applied PDC generation; incomplete publications return empty.
    [[nodiscard]] std::optional<std::int64_t> offlineOutputLatencyOf(NodeId) const noexcept;
    /// Difference between two output points in one applied PDC generation.
    /// An incomplete retap publication gives no reading for this query.
    /// When supplied, `last` bounds the range of nodes whose declarations
    /// must be known, starting at `from` and including `last`.
    [[nodiscard]] std::optional<PathLatency> pathLatencyBetween(NodeId from, NodeId to,
                                                                NodeId last = kInvalidNode) const noexcept;

    // --- what happened -----------------------------------------------------

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

    /// Why `prepare` failed. A cycle, no output, a dangling edge.
    [[nodiscard]] const std::string& error() const { return error_; }

    [[nodiscard]] const GraphStats& stats() const noexcept { return stats_; }

    /// The split floor actually in use, after ADR-0054's clamp.
    [[nodiscard]] std::int32_t floorFrames() const noexcept { return floor_; }

    /// ADR-0054: a floor wider than the gap between 500 Hz MPE+ frames puts two
    /// of them in one segment and discards the later one, which is quantising
    /// the stream in time. Exposed so a test can assert the bound rather than
    /// trust the comment.
    [[nodiscard]] static std::int32_t maxFloorFor(double sampleRate) noexcept;

    /// Spare ring capacity on each edge that can need compensation, in
    /// samples, so a plugin's latency can change while the graph runs
    /// without anyone allocating (ADR-0079).
    ///
    /// THE DEFAULT IS 8192, AND IT IS MEASURED (ADR-0088). It was 0, and 0
    /// switches the feature off: with no headroom every change misses its
    /// ring, escalates and primes, so the cheap path never once runs. A
    /// default that disables the thing it configures is not a default.
    ///
    /// 8192 is the next power of two above the largest swing measured on a
    /// real plugin -- Pro-Q 3 3.24 moves 0 -> 320 -> 5120 samples across its
    /// phase modes. The sentence this replaces guessed "low thousands", which
    /// would have made 2048 and 4096 both look sufficient and both miss.
    ///
    /// Cost is `channels * (delay + headroom + 1) * 4` bytes per edge at 32,
    /// `* 8` at 64 (ADR-0207 d2); see
    /// `compensationBytes()`, which measures it rather than estimating.
    void setLatencyHeadroom(std::int32_t n) noexcept {
        latencyHeadroom_ = n > 0 ? n : 0;
    }
    [[nodiscard]] std::int32_t latencyHeadroom() const noexcept {
        return latencyHeadroom_;
    }

    /// Read each node's `latencySamples()` once and publish one pending plan
    /// containing metadata and every main/side/dry target. MESSAGE THREAD.
    /// Audio admits it only at a physical callback boundary after its rings
    /// hold the required history; all logical slices retain the previous plan.
    ///
    /// Returns false when some edge needs more delay than its ring holds. That
    /// is not a failure to handle here: it is the signal that this change
    /// needs new buffers, which means building a schedule off-thread and
    /// publishing it (ADR-0019). No partial metadata or target change is exposed:
    /// the previous complete plan remains active until the new one is ready.
    bool retapLatency() noexcept;
    /// Even for a complete physical PDC plan, odd during adoption.
    [[nodiscard]] std::uint64_t appliedLatencySequence() const noexcept {
        return appliedLatencySequence_.load(std::memory_order_acquire);
    }
    /// Audio owner: admit one coherent metadata/delay plan at the physical
    /// callback boundary. Repeated logical slices with this ID retain that plan.
    /// Prepared storage only, bounded reads, no locks/allocation/refcounting.
    void pinPhysicalPdc(std::uint64_t renderBlock) noexcept;

    /// ADR-0085. Allocate insufficient edge capacity here, on the owner. Audio
    /// admits offers at a physical boundary, carries the current audible tap
    /// into the larger ring, then primes the pending target's history before
    /// admitting the complete PDC plan. Returns how many offers were accepted.
    ///
    /// This is the escalation ADR-0079 decision 4 named. It is per EDGE and
    /// not per graph: growing one ring leaves every other edge's history
    /// untouched, where swapping a whole schedule would reset all of them and
    /// glitch the entire project to fix one plugin.
    /// What `escalateLatency` could not settle, for its caller to act on.
    struct Unresolved {
        /// Edges that need a delay and have no ring to grow (no delay and no
        /// headroom): only a rebuild gives them one.
        std::size_t ringless = 0;
        /// Edges whose grow is still in flight for less than they now need:
        /// they can be grown again once the old ring is collected.
        std::size_t inFlight = 0;
    };
    std::size_t escalateLatency(Unresolved* left = nullptr);

    /// Message thread, on a timer. Frees the rings the audio thread has
    /// finished with. Returns how many were reclaimed.
    std::size_t collectRings();

    /// Edges with an offer still in flight, so a test can assert the handover
    /// rather than describe it.
    [[nodiscard]] std::size_t growingEdges() const noexcept;

    /// Bytes currently held by every compensation ring in the graph, including
    /// one that has been offered but not yet swapped. Exposed so the memory
    /// cost of a headroom setting is MEASURED in a test rather than asserted
    /// in a comment -- which is how "low thousands" survived long enough to
    /// make the default wrong.
    [[nodiscard]] std::size_t compensationBytes() const noexcept;

    /// The compensation ring on the edge `from -> to`, or null. Resolved each
    /// time rather than cached by a caller, because `prepare` rebuilds the
    /// per-slot ring vectors and a pointer held across it can dangle -- which
    /// the probe's pattern of feeding a graph and re-preparing it after a
    /// rebuild would hit on the first swap.
    [[nodiscard]] DelayLine* edgeLine(NodeId from, NodeId to, Bus bus) noexcept;
    [[nodiscard]] const DelayLine* edgeLine(NodeId from, NodeId to, Bus bus) const noexcept {
        return const_cast<Graph*>(this)->edgeLine(from,to,bus);
    }

    /// The graph's own latency: how far behind the output is (ADR-0058).
    /// Excludes the device buffer -- that is ADR-0042 decision 7, and folding
    /// it in here makes every compensated track wrong by up to a block.
    [[nodiscard]] std::int32_t latencySamples() const noexcept {
        return graphLatency_.load(std::memory_order_acquire);
    }

    /// Samples of compensation inserted on the edge `from -> to`, or -1 when
    /// there is no such edge. Exposed so the arithmetic is testable directly
    /// rather than only through its audible effect.
    [[nodiscard]] std::int32_t compensationFor(NodeId from, NodeId to,
                                               Bus bus = Bus::Main) const noexcept;

    /// When the whole signal a node sees is expected to arrive, in samples
    /// from the block start. For tests and for a mixer that wants to show it.
    [[nodiscard]] std::int32_t arrivalOf(NodeId) const noexcept;

    /// Topological order, valid after a successful `prepare`. For tests.
    [[nodiscard]] const std::vector<NodeId>& order() const noexcept { return order_; }

    /// Nodes grouped by dependency depth: everything in `levels()[k]` depends
    /// only on levels below it, so a level may be run in ANY order -- including
    /// concurrently -- without changing a single output byte.
    ///
    /// That determinism is the reason this is safe, and it is not incidental.
    /// Every node writes its own buffer, and summation into a consumer happens
    /// in that consumer's fixed input order, so no float is ever added in a
    /// different sequence. ADR-0021's oracle compares bytes, and a scheduler
    /// that reordered a sum would break it in a way that surfaces as a digest
    /// mismatch weeks later.
    ///
    /// The thread pool that would exploit this is NOT built. The levels and
    /// the property are, and the property is tested by running each level in
    /// the opposite order and comparing output byte for byte (ADR-0056).
    [[nodiscard]] const std::vector<std::vector<NodeId>>& levels() const noexcept {
        return levels_;
    }

    /// Run each level backwards. Exists so a test can demonstrate
    /// order-independence without a thread pool; a real pool would produce
    /// some other order and must produce the same bytes.
    void setReverseWithinLevel(bool v) noexcept { reverseWithinLevel_ = v; }

    /// Test support ONLY: call after a successful prepare, while no process()
    /// call is running. Permutes node traversal inside each dependency level;
    /// never changes level membership, edges or consumer summation order.
    /// Each call starts from ascending node ids, so a seed is reproducible
    /// independently of previous permutations. prepare() restores the normal
    /// schedule. The existing reverse-within-level flag still applies.
    /// Sorting and random-number generation happen here, never in process().
    void permuteLevelsForTest(std::uint32_t seed);

    /// Audio-thread handover, before the old graph is retired. Device nodes
    /// retain their identity across rebuilds; the matching table is sorted
    /// during prepare, so this walk allocates nothing.
    std::int32_t adoptBypassHistory(const Graph& old) noexcept;
    /// Transfer mapped queued events and settled silence for unchanged processors.
    std::int32_t adoptNodeHistory(const Graph& old) noexcept;
    /// SC-686: an instrument that was not in `old`, or was there on another
    /// track, lets go of the notes it still holds at this graph's first block.
    std::int32_t releaseArrivedNotes(const Graph& old) noexcept;

private:
    void writeNodeOutput(NodeId, const AudioIo&) const noexcept;
    enum class InputState : std::uint8_t { Active, Asleep, Excluded };
    // Private scratch per executing participant; immutable inputs/splits and
    // independently written Slot outputs are the only data shared by jobs.
    struct RenderState {
        std::int32_t blockFrames = 0;
        // Per-input state, and 64-bit accumulators for each main/side mix.
        std::vector<InputState> inputStates_;
        std::vector<float> mixBuf_;         ///< summed main inputs for the node in hand
        std::vector<float*> mixPtrs_;
        std::vector<float> sideBuf_;        ///< summed sidechain inputs
        std::vector<float*> sidePtrs_;
        std::vector<double> mixWide_;
        std::vector<double*> mixWidePtrs_;
        std::vector<double> sideWide_;
        std::vector<double*> sideWidePtrs_;
        std::vector<float> delayScratch_;   ///< one channel of one segment
        std::vector<double> delayScratch64_; ///< the same at 64
        GraphStats stats;
    };
    RenderState render_;
    void prepareRenderState(RenderState&);
    void collectRenderStats(const RenderState&) noexcept;
    struct LevelWork {std::vector<NodeId> parallel,serial;};
    struct Dispatch {
        Graph* graph=nullptr;
        const LevelWork* work=nullptr;
        std::int32_t frames=0,nsplit=0;
        const TransportInfo* transport=nullptr;
        std::size_t stride=1;
        bool reverse=false;
    };
    static void executeWorker(void*,std::size_t) noexcept;
    void runPartition(const Dispatch&,std::size_t partition,RenderState&) noexcept;
    void runLevel(std::size_t,std::int32_t,std::int32_t,const TransportInfo*) noexcept;
    std::unique_ptr<RenderWorkers> workers_;
    std::vector<RenderState> workerRenders_;
    std::vector<LevelWork> levelWork_;
    std::uint32_t requestedWorkers_=0,parallelMinimumNodes_=4;
    std::int32_t parallelMinimumFrames_=256;
    RenderWorkers::Initializer workerInitializer_=nullptr;
    void* workerInitializationContext_=nullptr;
    struct Slot {
        Node* node = nullptr;
        std::optional<std::int64_t> track;
        std::size_t timingTrack = 0, timingDevice = 0;
        std::uint64_t processingNs = 0;
        std::optional<std::int32_t> fixedLatency;
        [[nodiscard]] LatencyReport latencyReport() const noexcept {
            if (fixedLatency) return {*fixedLatency, true};
            return node ? node->latencyReport() : LatencyReport{};
        }
        PluginOutput* pluginOutputs = nullptr;
        EventSourceBinding eventSource;
        bool explicitEventSource = false;
        std::uint64_t preparationRevision = 0;
        bool rackOff = false;
        bool hasBypass = false;
        bool bypassForBlock = false;
        EventFlow eventFlowForBlock = EventFlow::Through;
        std::uint64_t bypassStateBlock = 0;
        std::uint64_t bypassTransitionBlock = 0;
        bool serviceBypassTransition = false;
        DelayLine dryDelay;
        std::vector<NodeId> inputs;
        std::vector<NodeId> sidechains;
        // Empty for buses without track-to-track routes, otherwise parallel to the inputs.
        std::vector<std::int64_t> inputTrackIds, sidechainTrackIds;
        std::vector<DelayLine> inDelays;     ///< parallel to `inputs`
        std::vector<DelayLine> sideDelays;   ///< parallel to `sidechains`
        std::int32_t arrival = 0;            ///< ADR-0058: when this node's input is whole
        std::int32_t level = 0;
        std::vector<float> audio;       ///< channels * maxFrames, interleaved by channel
        std::vector<float*> chanPtrs;
        /// ADR-0207 d2, at 64: the node's output at full width, which is what
        /// every consumer reads. `audio` is then kept only for a node that
        /// does not process double, as the float buffer it writes, widened
        /// into this one after each segment.
        std::vector<double> wideAudio;
        std::vector<double*> widePtrs;
        /// At 64, the node said `processesDouble()` at prepare.
        bool doubles = false;
        std::vector<Event> eventStore, outputStore;
        NoteOutput output;
        std::vector<NodeId> producers; // only the main paths, ending at the instrument
        EventList events;
        // Forwarding precedes event sorting, so these parallel origins can be
        // carried through further delayed hops without changing Event's ABI.
        std::vector<Node*> eventOrigins;

        /// ADR-0091: note events delayed past the end of this block, by a
        /// node's latency or an edge's compensation, keyed by the absolute
        /// sample they are due. Fixed capacity, sized at `prepare`; an event
        /// that does not fit is counted as dropped rather than allocated for.
        struct Pending {
            std::int64_t due = 0;
            Event e;
            Node* retainedSource = nullptr; // provider in THIS graph only
        };
        std::vector<Pending> pending;
        std::int32_t pendingCount = 0;
        std::vector<Node*> pendingSources; // owner-prepared reachable providers
        bool deliversNoteStream = false; // a consumer/output is reachable through Through nodes

        std::int64_t tailRemaining = 0;
        std::int64_t quietOutputFrames = 0;
        std::uint64_t processingRevision = 0;
        std::uint64_t processWakeRevision = 0;
        std::uint64_t transportWakeRevision = 0;
        bool measuredTail = false;
        bool transportPlaying = false;
        bool silent = true;
        bool releaseHeld = false; ///< SC-686: release every held note next block
        bool hadRawNotePath = true; ///< upstream raw notes could reach this slot last block

        /// The WHOLE audio buffer -- every channel, to maxFrames -- is known to
        /// hold zeros. True after `prepare` and after a suspension clear; false
        /// the moment the node processes. A suspended node clears its buffer
        /// once, when this is false, and then skips the clear for every block
        /// it stays silent: clearing every block cost 315 sleeping nodes 1.8 ms
        /// at 4096 frames, twelve times a 41-node project that was all awake
        /// (linux's measurement, 2026-09-23).
        bool zeroed = false;
        /// The retap (`glides_`) as of which this sleeping node's lines were
        /// all found not `due`. While that holds they stay so: nothing writes
        /// a sleeping node's lines, so no audio comes due in them, and only a
        /// retap starts a glide. So a sleeping node reads one shared counter
        /// per block, not every line it has. `kLinesUnchecked` whenever the
        /// node runs, and from `prepare` (a handover may hand it audio due).
        std::uint64_t dozeGlides = kLinesUnchecked;
    };
    static constexpr std::uint64_t kLinesUnchecked = ~std::uint64_t{0};

    std::vector<std::pair<Node*, NodeId>> bypassNodes_;

    bool topoSort();

    /// One mix point: sum `inputs` (compensated by `delays`) into `dst` for
    /// one segment, and say whether there was anything to sum. The node's
    /// processing is 32-bit; the SUM is 64-bit and converted once, as Live
    /// sums every mix point (ADR-0207 d2, Audio Fact Sheet 38.2.4). `wide` is
    /// the double accumulator for this bus.
    bool mix(RenderState& r, const std::vector<NodeId>& inputs, std::vector<DelayLine>& delays,
             const std::vector<std::int64_t>& trackIds,
             std::vector<float*>& dst, std::vector<double*>& wide,
             std::int32_t begin, std::int32_t frames) noexcept;

    /// An input that can add nothing to this segment: a sleeping source on an
    /// edge with nothing in flight. Taken ONCE per input per mix and handed to
    /// `accumulate`, so the count of live inputs, the choice of the last and
    /// the reads skipped cannot disagree: the message thread moves `busy()`
    /// (an offer, a collection) between any two reads of it.
    [[nodiscard]] static bool idle(const Slot& src, const DelayLine& delay) noexcept;
    [[nodiscard]] InputState inputState(const Slot&, const DelayLine&, const std::vector<std::int64_t>& trackIds,
                                        std::size_t edge) const noexcept;

    /// Accumulate one input's segment into a mix buffer. `first` copies, the
    /// rest add -- which is the whole of ADR-0044's summing, and why a group
    /// is a node with no device rather than a case in the scheduler. `Src` is
    /// the width the sources hold (the graph's precision); `Acc` the width of
    /// the sum: at 32, `float` when at most one input is live and `double`
    /// otherwise; at 64, `double` always.
    template <typename Src, typename Acc>
    void accumulate(RenderState& r, std::vector<Acc*>& dst, const Slot& src, DelayLine& delay,
                    std::int32_t begin, std::int32_t frames, bool first,
                    InputState state) noexcept;

    /// `mix` for a graph at 64: every source, delay line and sum is double,
    /// and the sum is left in `wide` for the node (or narrowed by the caller
    /// for a node that does not process double).
    bool mixWide(RenderState& r, const std::vector<NodeId>& inputs, std::vector<DelayLine>& delays,
                 const std::vector<std::int64_t>& trackIds,
                 std::vector<double*>& wide, std::int32_t begin, std::int32_t frames) noexcept;

    /// One segment of a double sum, converted to the float a node reads.
    void narrow(const std::vector<double*>& from, std::vector<float*>& to,
                std::int32_t begin, std::int32_t frames) const noexcept;

    /// A slot's output at the width `T`: `chanPtrs` at 32, `widePtrs` at 64.
    template <typename T>
    [[nodiscard]] static T* const* outputOf(const Slot& s) noexcept;
    /// One channel of one segment, at the width `T`, for a delayed edge.
    template <typename T>
    [[nodiscard]] T* scratch(RenderState& r) noexcept;

    /// The last live input of a double sum: added to `wide` and converted
    /// into `dst` in the same pass, so the sum is narrowed once and read once.
    void accumulateLast(RenderState& r, std::vector<float*>& dst, const std::vector<double*>& wide,
                        const Slot& src, DelayLine& delay, std::int32_t begin,
                        std::int32_t frames) noexcept;
    void computeCompensation();
    void prepareLine(DelayLine& line, std::int32_t delaySamples);
    void runNode(RenderState& r, Slot& s, std::int32_t frames, std::int32_t nsplit,
                 const TransportInfo* transport) noexcept;

    /// ADR-0091, before the splits are computed: carry each slot's note events
    /// to the slots it feeds, delayed by what the audio beside them is delayed
    /// by. Doing it up front is what keeps a forwarded event on a segment
    /// boundary -- forwarding as nodes run would put it in a segment chosen
    /// before it existed.
    std::vector<std::vector<NodeId>> afterEffects_;
    void forwardEvents(std::int32_t frames, std::span<const NodeId> nodes, bool late = false) noexcept;

    /// ADR-0042's split points, computed from a per-frame mark rather than
    /// while walking slots. See the comment at the call.
    std::int32_t computeSplits(std::int32_t frames) noexcept;

    std::vector<Slot> slots_;
    std::vector<std::pair<Node*,NodeId>> eventNodes_;
    std::vector<std::pair<std::uint32_t, Node *>> controllerSources_;
    void acknowledgeController(const Event &, bool delivered) noexcept;
    [[nodiscard]] bool hasPendingNoteOff(std::uint64_t noteId) const noexcept;

    /// Public diagnostic mirrors of the audio-applied plan. Callback processing
    /// reads the plain audio-owned arrays below, not these per-node atomics.
    std::vector<std::atomic<std::int32_t>> slotLatency_;
    /// Each slot's applied arrival, likewise.
    std::vector<std::atomic<std::int32_t>> slotArrival_;
    /// Earliest non-loop main-input path arrival for uncompensated offline taps, likewise.
    std::vector<std::atomic<std::int32_t>> slotMinArrival_;
    std::vector<std::atomic<bool>> slotLatencyKnown_;
    std::atomic<std::uint64_t> appliedLatencySequence_{0};
    // One owner writer publishes atomic scalar cells under an even/odd sequence.
    // Layout: node latencies, arrivals, every main/side/dry target, declaration flags, min arrivals, graph latency.
    std::vector<std::atomic<std::int32_t>> pdcPending_;
    std::vector<std::int32_t> pdcOwner_,pdcCandidate_,pdcScratch_,pdcActiveLatency_,pdcActiveArrival_;
    std::vector<DelayLine*> pdcLines_;
    std::atomic<std::uint64_t> pdcSequence_{0};
    std::uint64_t pdcApplied_=0,pdcCandidateVersion_=0,pdcPhysical_=0; // audio only
    void preparePdcStorage();
    bool computePdcOwner() noexcept;
    void publishPdcOwner() noexcept;
    std::vector<NodeId> order_;
    NodeId output_ = kInvalidNode;
    std::span<const std::int64_t> excludedTracks_;

    std::vector<std::vector<NodeId>> levels_;
    std::vector<std::int32_t> splits_;  ///< segment boundaries, sized at prepare
    std::vector<std::uint8_t> frameMark_; ///< one byte per frame: an event lands here
    std::vector<std::uint32_t> noteReachMark_;
    std::vector<NodeId> noteReachStack_;
    std::uint32_t noteReachGen_ = 0;

    /// Samples rendered since `prepare`. Deferred events are keyed to it, so a
    /// delay that crosses any number of block boundaries needs no bookkeeping
    /// beyond one subtraction.
    std::int64_t now_ = 0;

    Precision precision_ = Precision::Float32;   ///< ADR-0207 d2
    bool delayCompensation_ = true;
    double sampleRate_ = 0.0;
    double hostedQuietHoldFrames_ = 0.0;
    std::int32_t maxFrames_ = 0;
    std::int32_t channels_ = 2;
    std::int32_t eventCapacity_ = 0;      ///< 0 = derive at prepare
    std::int32_t maxPolyphony_ = 16;
    std::int32_t floor_ = 64;
    // Audio publishes the applied total when a coherent plan is admitted;
    // owner diagnostics and transport may read it concurrently. A torn read
    // is not the real risk on the platforms we target; the data race is, and
    // an int32 costs nothing to do properly.
    std::atomic<std::int32_t> graphLatency_{0};
    // Audio-applied resource/plan generation: a sleeping node that sees it unmoved since its
    // lines were checked need not check them again (`Slot::dozeGlides`).
    std::atomic<std::uint64_t> glides_{0};
    std::int32_t latencyHeadroom_ = 8192;
    bool ok_ = false;
    bool prepared_ = false;
    NodePreparePolicy nodePreparePolicy_ = NodePreparePolicy::PrepareAll;
    std::int32_t renderedFrames_ = 0;
    std::vector<TrackProcessingTime> timingTracks_;
    std::vector<DeviceProcessingTime> timingDevices_;
    std::unique_ptr<std::atomic<std::uint64_t>[]> publishedTiming_;
    std::atomic<std::uint64_t> timingSequence_{0}, publishedBlock_{0}, publishedFrames_{0}, totalFrames_{0};
    std::uint64_t timingBlock_ = 0, timingFrames_ = 0;
    ProcessingClock timingClock_ = nullptr;
    std::uint64_t renderBlock_ = 0;
    bool exporting_ = false;
    bool reverseWithinLevel_ = false;
    std::string error_;
    GraphStats stats_;
};

// ---------------------------------------------------------------------------
// Nodes that the graph itself provides
// ---------------------------------------------------------------------------

/// Sums its inputs and passes events through. A group track (ADR-0044) is one
/// of these with a device chain after it, and because it is an ordinary node
/// ADR-0043's suspension propagates up a group tree with nothing written for
/// groups specifically.
class SumNode final : public Node {
    EventFlow eventFlow_ = EventFlow::Through;
public:
    SumNode() = default;
    explicit SumNode(EventFlow flow) noexcept : eventFlow_(flow) {}
    [[nodiscard]] EventFlow eventFlow() const noexcept override { return eventFlow_; }
    void process(const NodeIo& io) noexcept override;
    [[nodiscard]] bool canProcessOnWorker() const noexcept override { return true; }
    [[nodiscard]] bool processesDouble() const noexcept override { return true; }
    [[nodiscard]] std::int64_t tailSamples() const noexcept override { return 0; }
    [[nodiscard]] const char* name() const noexcept override { return "sum"; }
};

/// Applies a gain that events can change, sample-accurately.
///
/// Exists to make ADR-0042's own test possible: run a ramp across one 4096
/// block and assert the output is a ramp rather than a staircase. Without
/// sub-block splitting that test fails, which is the property worth having --
/// it is not a test that splitting exists, it is a test that its absence is
/// detected.
class GainNode final : public Node {
public:
    explicit GainNode(std::uint32_t paramId = 0) : paramId_(paramId) {}

    void prepare(double, std::int32_t) override { gain_ = 1.0f; gain64_ = 1.0; }
    void process(const NodeIo& io) noexcept override;
    [[nodiscard]] bool canProcessOnWorker() const noexcept override { return true; }
    [[nodiscard]] bool processesDouble() const noexcept override { return true; }

    [[nodiscard]] std::int64_t tailSamples() const noexcept override { return 0; }
    [[nodiscard]] const char* name() const noexcept override { return "gain"; }
    [[nodiscard]] float gain() const noexcept { return gain_; }

private:
    std::uint32_t paramId_ = 0;
    float gain_ = 1.0f;
    double gain64_ = 1.0;   ///< the same value, unrounded, for a graph at 64
};

}  // namespace adi::engine
