// SPDX-License-Identifier: GPL-3.0-or-later
//
// The rebuild path — ADR-0089, answering the flag ADR-0085 raises.
//
// `LatencyCoalescer::rebuildNeeded()` has been raised and counted since
// ADR-0084 taught it to tell a shape change from a latency change, and nothing
// has ever answered it. This is the answer: plan, realise, prepare and publish
// a NEW graph, on the message thread, and let the audio thread pick it up at a
// block boundary.
//
// WHY THIS IS NOT THE GRAPH'S OWN JOB. A `Graph` is the thing being replaced.
// Anything that outlives the replacement — the publisher, the reclamation, the
// fade across the seam, the coalescer — cannot live inside it, or it is
// destroyed by the swap it exists to cause. mac made that point about the
// coalescer and it generalises: the host is whatever has to survive.
//
// THE SWAP IS FADED IN, NOT CROSSFADED, and the reason is the same one that
// killed ADR-0066 decision 4. A crossfade needs both graphs to render the same
// block, and both graphs hold the SAME `Node*`s, because devices are injected
// and outlive a rebuild (ADR-0042 d5). Rendering both would call `process()`
// twice on every plugin in the project.
//
// It is not faded OUT either, and that is a decision rather than an omission.
// Fading out means deferring the swap by a block — deliberately running a graph
// we have already decided is wrong. A rebuild is triggered by a TOPOLOGY change,
// so the stale graph may be routing audio through a node whose port layout just
// moved underneath it. One more block of that is worse than a clean cut, and
// the incoming graph's rings are empty anyway, so what it renders first is
// near-silence that the fade simply bounds.

#pragma once

#include "adi/engine/publisher.hpp"
#include "adi/engine/realize.hpp"
#include "adi/store_rows.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace adi::engine {

/// One realised graph, published. The `Sequenced` base is what the publisher
/// numbers; everything else here is the payload.
// Immutable generation identity/clock data; any scratch belongs only to the
// single audio reader. Construct/retire on the owner, never from a callback.
class GraphTransportState {
public:
    virtual ~GraphTransportState()=default;
    // Driver only, before carrying history from the still-pinned generation.
    // A false result leaves that generation playing for this block.
    [[nodiscard]] virtual bool readyToAdopt(const GraphTransportState*, bool /*zeroDelay*/,
                                           std::int64_t /*mixerNativeTrack*/) const noexcept { return true; }
    // Called once per actually adopted generation, before beginBlock. Apply
    // prevalidated raw control bindings only; no allocation/lock/destruction.
    virtual void adopted() const noexcept {}
    // Called once per rendered logical slice, after adopting its pinned graph
    // and before running any node. Returned metadata lives through that slice.
    // No allocation/lock/I/O.
    [[nodiscard]] virtual const TransportInfo* beginBlock()const noexcept=0;
    // Owner only, after the publisher freed obsolete graph catalogs.
    virtual void collectRetiredSources() const noexcept {}
    // Owner-prepared exact cut. A candidate with a cut cannot be adopted by
    // the ordinary physical callback entry point.
    [[nodiscard]] virtual std::int64_t timedAdoptionSample() const noexcept { return -1; }
    [[nodiscard]] virtual bool mayPublishTimedAdoption() const noexcept { return true; }
    [[nodiscard]] virtual std::uint64_t restoredTimedGeneration() const noexcept { return 0; }
    // An ordinary paused format change can ask the host to prove the Mixer
    // route before transporting the retained native run to the new width.
    [[nodiscard]] virtual TimedSceneLatency pausedMixerFormatLatency(const GraphTransportState*) const noexcept { return {}; }
    enum class DriverOfferState { Outstanding, Rejected, Rendered };
    [[nodiscard]] virtual DriverOfferState driverOfferState() const noexcept { return DriverOfferState::Outstanding; }
};
class PublishedGraph final : public Sequenced {
public:
    explicit PublishedGraph(std::unique_ptr<RealizedGraph> g,std::shared_ptr<const GraphTransportState> state={},
                            std::int32_t maxFrames=0)
        : transportState_(std::move(state)),graph_(std::move(g)),maxFrames_(maxFrames),
          cutSample(transportState_ ? transportState_->timedAdoptionSample() : -1),
          cut(cutSample >= 0 ? Cut::Pending : Cut::Ordinary) {}

    /// NON-CONST through a const `PublishedGraph`, on purpose. `AudioRead`
    /// hands out `const PublishedGraph*` because the snapshot's IDENTITY is
    /// immutable — which graph this is, and its sequence number. The graph's
    /// buffers are not: they are the single audio reader's scratch, written
    /// every block. `const` on a `unique_ptr` does not propagate to the
    /// pointee, so this needs no `mutable` and no cast.
    [[nodiscard]] RealizedGraph& graph() const noexcept { return *graph_; }
    [[nodiscard]] const GraphTransportState* transportState()const noexcept{return transportState_.get();}
    [[nodiscard]] std::int32_t maxFrames() const noexcept { return maxFrames_; }

private:
    // The graph retires first; its block metadata remains alive through it.
    std::shared_ptr<const GraphTransportState> transportState_;
    std::unique_ptr<RealizedGraph> graph_;
    std::int32_t maxFrames_ = 0;

    friend class GraphHost;
    enum class Cut : std::uint8_t { Ordinary, Pending, Committing, Committed, Rejected, OwnerCanceled };
    const std::int64_t cutSample;
    static_assert(std::atomic<Cut>::is_always_lock_free);
    mutable std::atomic<Cut> cut;
    bool requiresDriverOffer_ = false;
    bool withdrawn_ = false; // serialized owner only
};

/// Holds the live graph, replaces it, and renders through whichever one is
/// current.
class GraphHost final {
public:
    class PreparedGraph final {
    public:
        PreparedGraph(PreparedGraph&&) noexcept = default;
        PreparedGraph& operator=(PreparedGraph&&) noexcept = default;
        PreparedGraph(const PreparedGraph&) = delete;
        PreparedGraph& operator=(const PreparedGraph&) = delete;
        [[nodiscard]] bool valid() const noexcept { return value_ != nullptr && !host_.expired(); }
        [[nodiscard]] const RealizedGraph* graph() const noexcept {
            return value_ != nullptr ? &value_->graph() : nullptr;
        }
    private:
        PreparedGraph() = default;
        friend class GraphHost;
        std::unique_ptr<PublishedGraph> value_;
        std::weak_ptr<const void> host_;
        std::uint64_t configuration_ = 0, formatEpoch_ = 0;
        double sampleRate_ = 0.0;
        std::int32_t maxFrames_ = 0, channels_ = 0;
    };
    struct PrepareResult {
        std::unique_ptr<PreparedGraph> graph;
        std::string error;
        std::vector<std::string> problems;
        [[nodiscard]] bool ok() const noexcept { return graph != nullptr; }
    };
    struct Stats {
        std::int64_t published = 0;   ///< rebuilds that took effect
        std::int64_t refused = 0;     ///< rebuilds that never reached the audio thread
        std::int64_t swaps = 0;       ///< times the audio thread picked up a new graph
        std::int64_t reclaimed = 0;   ///< retired graphs freed
        std::int64_t blocks = 0;
        std::int64_t historyCarried = 0; ///< edges whose ring history crossed a swap
    };

    GraphHost() = default;
    GraphHost(const GraphHost&) = delete;
    GraphHost& operator=(const GraphHost&) = delete;

    // --- message thread -----------------------------------------------------

    /// Build a sealed ready generation without publishing. PreservePrepared
    /// refuses incompatible reused nodes before any node is prepared.
    [[nodiscard]] PrepareResult prepare(const rows::Model&, const RealizeOptions&,
        double sampleRate, std::int32_t maxFrames,
        const std::function<void(GraphPlan&)>& transformPlan = {},
        std::shared_ptr<const GraphTransportState> transportState = {},
        NodePreparePolicy policy = NodePreparePolicy::PrepareAll);
    /// Consumes only on success. A stale/foreign handle or failed publication
    /// preflight leaves the ready value owned and the running graph unchanged.
    bool publish(PreparedGraph&);
    // Prepare without updating the host diagnostics. Borrowed audible
    // nodes require PreservePrepared.
    [[nodiscard]] PrepareResult prepareCandidate(const rows::Model&, const RealizeOptions&,
        double sampleRate, std::int32_t maxFrames,
        const std::function<void(GraphPlan&)>& transformPlan,
        std::shared_ptr<const GraphTransportState> transportState, NodePreparePolicy);
    enum class Selection { OnAcquire, DriverFirstSlice };
    bool publishCandidate(PreparedGraph&, const std::function<bool()>& admit, std::string& error);
    bool publishCandidate(PreparedGraph&, const std::function<bool()>& admit, std::string& error, Selection);
    [[nodiscard]] bool isAnnouncedCurrent(const GraphTransportState&, std::uint64_t seq) const noexcept;
    bool withdrawDriverCandidate(const GraphTransportState&, std::uint64_t previousSeq, std::string& error);
    // Driver only, for a clock capture that has already used the old latency.
    [[nodiscard]] static Graph::PhysicalCompensation comparePhysicalCompensation(
        const PublishedGraph&, const PublishedGraph&, std::uint64_t physicalBlock) noexcept;

    /// Owner only. A timed offer cannot open a device format fence before its cut.
    [[nodiscard]] std::pair<double,std::int32_t> publishedFormat() const noexcept {
        const auto* snap = pub_.peek();
        if (!snap) return {};
        const auto cut = snap->cut.load(std::memory_order_acquire);
        if (cut != PublishedGraph::Cut::Ordinary && cut != PublishedGraph::Cut::Committed) return {};
        return {publishedSampleRate_,publishedMaxFrames_};
    }

    /// Plan, realise, prepare and publish. Returns false with `error()` set
    /// when the model cannot be realised.
    ///
    /// Nothing is published until preparation succeeds. A bad plan leaves the
    /// current graph playing. PreservePrepared additionally protects its shared
    /// nodes from preparation side effects; PrepareAll is the explicit initial
    /// or format/shape-change path, with device reactivation owned by the caller.
    bool rebuild(const rows::Model &model, const RealizeOptions &opts, double sampleRate,
                 std::int32_t maxFrames, const std::function<void(GraphPlan &)> &transformPlan = {},
                 std::shared_ptr<const GraphTransportState> transportState = {},
                 NodePreparePolicy policy = NodePreparePolicy::PrepareAll);

    /// Free retired graphs the audio thread has demonstrably moved past. Call
    /// it on the same timer that polls the coalescer; it never blocks audio.
    std::size_t collect();

    /// The graph a message-thread caller should act on — retap it, register
    /// its devices, read its latency. Null before the first rebuild.
    ///
    /// NOT held across a rebuild. This pointer is retired by the next
    /// successful `rebuild` and freed by a later `collect`, which is exactly
    /// why `LatencyCoalescer` attaches to the HOST and re-reads this every
    /// poll rather than storing it once.
    [[nodiscard]] Graph* currentGraph() const noexcept;
    /// Owner-only borrowed clock from the latest publication, with currentGraph's lifetime.
    [[nodiscard]] const GraphTransportState* currentTransportState() const noexcept;
    /// Owner-only borrowed clock from the last driver adoption. Valid until
    /// the owner collects retired graphs or destroys this host.
    [[nodiscard]] const GraphTransportState* adoptedTransportState() const noexcept;
    /// Audio thread, after process: latency of the graph that actually ran.
    [[nodiscard]] std::int32_t renderedLatency() const noexcept;
    /// Single audio reader, after process and before the next process. Protected
    /// by the same publication as the graph that actually ran; no refcounting.
    [[nodiscard]] const GraphTransportState* renderedTransportState()const noexcept;
    /// Audio owner after process, before the next process: protected by its
    /// current publication. Copies already rendered samples, never runs DSP.
    [[nodiscard]] bool copyRenderedOutput(const Node&, const AudioIo&) const noexcept;

    /// The realised graph behind it, for callers that need a track's chain
    /// head or tail -- a clip reader pushing into `inputFor`, or a device
    /// chain being registered. Same lifetime warning as `currentGraph`.
    [[nodiscard]] RealizedGraph* current() const noexcept { return live_; }

    /// Applied to each graph as it is built. Kept on the host because it
    /// outlives any one graph (ADR-0088).
    ///
    /// **Samples at 48 kHz** (ADR-0157 d3). The headroom stands for a time --
    /// how far a plug-in's latency may swing without a rebuild -- and a plug-in
    /// reporting a fixed time reports four times the samples at 192 kHz. So a
    /// graph built at another rate gets it scaled, never below this value:
    /// 8192 is 171 ms at 48 kHz, 32768 at 192 kHz, 65536 at 384 kHz. The cost
    /// scales with it: `channels * (delay + headroom) * 4` bytes per edge (`* 8`
    /// in a graph at 64, ADR-0207 d2), so
    /// 512 KiB of headroom per stereo edge at 384 kHz.
    static constexpr std::int32_t kDefaultLatencyHeadroom = 8192;
    void setLatencyHeadroom(std::int32_t n) noexcept {
        const auto value = n > 0 ? n : 0;
        if (headroom_ != value) ++configuration_;
        headroom_ = value;
    }
    [[nodiscard]] std::int32_t latencyHeadroom() const noexcept { return headroom_; }

    /// The Processing Precision every graph is built at (ADR-0207 d2), kept on
    /// the host as the headroom is. Takes effect at the next `rebuild`.
    /// Owner configuration for future rebuilds. Existing graph remains live
    /// until a successfully prepared candidate is published. Zero is serial.
    bool setParallelRendering(std::uint32_t workers,std::int32_t minimumFrames,
                              std::uint32_t minimumNodes,RenderWorkers::Initializer initialize=nullptr,
                              void* context=nullptr) noexcept;
    [[nodiscard]] std::uint64_t configurationRevision() const noexcept { return configuration_; }
    void setPrecision(Precision p) noexcept {
        if (precision_ != p) ++configuration_;
        precision_ = p;
    }
    [[nodiscard]] Precision precision() const noexcept { return precision_; }
    /// Message-thread policy for the next graph, like Processing Precision.
    void setDelayCompensation(bool on) noexcept {
        if (delayCompensation_ != on) ++configuration_;
        delayCompensation_=on;
    }
    [[nodiscard]] bool delayCompensation() const noexcept { return delayCompensation_; }
    /// What a graph built at `sampleRate` gets (ADR-0157 d3).
    [[nodiscard]] std::int32_t latencyHeadroomAt(double sampleRate) const noexcept;

    /// ADR-0092: at a swap, every edge that exists in both graphs takes the
    /// old one's ring history, so a rebuild that changed nothing audible
    /// changes nothing audible. On by default; off reproduces ADR-0089's
    /// behaviour, which is what the seam test uses as its "before".
    void setKeepHistory(bool v) noexcept { keepHistory_.store(v, std::memory_order_relaxed); }
    [[nodiscard]] bool keepHistory() const noexcept { return keepHistory_.load(std::memory_order_relaxed); }

    /// Samples the incoming graph is ramped up over.
    ///
    /// **0 BY DEFAULT since ADR-0092**, and it was 256. The fade existed to
    /// bound a seam, and the seam was two things: every plugin re-primed
    /// (fixed by mac, ADR-0090) and every compensation ring emptied (fixed by
    /// carrying history). With both gone, a swap that changed nothing audible
    /// is seamless -- and ramping the whole mix up from silence across it would
    /// be the only artefact left, a dip of our own making.
    ///
    /// Still here for the case it suits: a swap across a change of block size
    /// or rate, where plugins genuinely do re-prime.
    void setFadeFrames(std::int32_t n) noexcept {
        fadeFrames_.store(n > 0 ? n : 0, std::memory_order_relaxed);
    }
    [[nodiscard]] std::int32_t fadeFrames() const noexcept { return fadeFrames_.load(std::memory_order_relaxed); }

    [[nodiscard]] const std::string& error() const noexcept { return error_; }
    /// Thread-safe observation. The counters are sampled independently.
    [[nodiscard]] Stats stats() const noexcept;

    /// Problems carried out of the last realisation, so a caller can surface
    /// them without holding the graph.
    [[nodiscard]] const std::vector<std::string>& problems() const noexcept {
        return problems_;
    }

    // --- audio thread -------------------------------------------------------

    /// A physical callback pins one publication while rendering any number of
    /// logical slices. Acquiring the next handle expires this one even when the
    /// publication did not change. Keep it on the single driver's stack; owner
    /// publication/collection is allowed throughout its lifetime.
    using AdmitPhysicalCandidate = bool (*)(const void*,const GraphTransportState*,const GraphTransportState*) noexcept;
    using AdmitDriverCandidate = bool (*)(const void*,const PublishedGraph&,const PublishedGraph&,
                                          std::uint64_t physicalBlock) noexcept;
    class RenderBlock final {
    public:
        ~RenderBlock();
        RenderBlock(const RenderBlock&) = delete;
        RenderBlock& operator=(const RenderBlock&) = delete;
        [[nodiscard]] bool valid() const noexcept;
        [[nodiscard]] std::uint64_t generation() const noexcept;
        [[nodiscard]] std::int32_t latencySamples() const noexcept;
        [[nodiscard]] const GraphTransportState* transportState() const noexcept;
        struct TimedCut {
            std::uint64_t generation;
            std::int64_t sample;
            const GraphTransportState* state;
            std::uint64_t renderSerial;
        };
        [[nodiscard]] std::optional<TimedCut> pendingTimedCut() const noexcept;
        // On the same physical handle that pinned the audible predecessor.
        [[nodiscard]] bool offerDriverCandidate(const void*,AdmitDriverCandidate) noexcept;
        void rejectTimedCut(const TimedCut&) noexcept;
        // The caller has validated eligibility and pinned every source needed by the suffix.
        [[nodiscard]] bool commitTimedCut(const TimedCut&, std::int64_t sample,
                                          TimedSceneLatency latency = {}) noexcept;
        // Close the selected ticket even if a later render handle expired this
        // handle. Only the callback that won the ticket may complete it.
        [[nodiscard]] bool completeTimedCut(const TimedCut&) noexcept;
        [[nodiscard]] NodeId find(const Node&) const noexcept;
        bool pushInputEvent(NodeId, const Event&) const noexcept;
        /// False writes silence at both widths and never dereferences an expired
        /// publication. A successful slice applies its clock exactly once.
        bool process(const AudioIo&, std::span<const std::int64_t> excludedTracks = {}) noexcept;
        bool copyMainOutput(const AudioIo&) const noexcept;
    private:
        friend class GraphHost;
        explicit RenderBlock(GraphHost&) noexcept;
        RenderBlock(GraphHost&,const void* context,AdmitPhysicalCandidate admit) noexcept;
        GraphHost& host_;
        const PublishedGraph* snapshot_ = nullptr;
        std::uint64_t serial_ = 0;
    };
    [[nodiscard]] RenderBlock beginRender() noexcept { return RenderBlock(*this); }
    /// Driver only. The physical input predicate runs on the single pinned
    /// pair before source readiness can reserve pages or adoption can retire it.
    [[nodiscard]] RenderBlock beginRender(const void* context,AdmitPhysicalCandidate admit) noexcept {
        return RenderBlock(*this,context,admit);
    }
    // Owner cancellation claims the same publication ticket as the driver.
    [[nodiscard]] bool cancelTimedCut(const GraphTransportState&) noexcept;
    [[nodiscard]] std::uint64_t rejectedTimedCutGeneration(const GraphTransportState&) const noexcept;
    [[nodiscard]] bool committingTimedCut(const GraphTransportState&) const noexcept;

    /// Render one block through whatever is current. Allocates nothing, locks
    /// nothing, waits for nothing.
    ///
    /// With no graph published it writes SILENCE rather than returning. A
    /// callback that returns without writing hands the driver the previous
    /// block, repeated — which is audible and reaches the monitors.
    void process(const AudioIo& io) noexcept;

private:
    friend class Session;
    // Owner only, borrowed until the owner collects. While a timed
    // restoration is being built the rejected ticket still pins this graph.
    [[nodiscard]] const RealizedGraph* adoptedGraph() const noexcept;
    [[nodiscard]] static const Node* launchOverlaySource(const RealizedGraph&, std::int64_t track) noexcept;
    [[nodiscard]] static bool matchedTimedCompensation(const RealizedGraph&, const RealizedGraph&,
                                                        TimedSceneLatency, bool convertMixerWidth = false) noexcept;

    using Pub = SnapshotPublisher<PublishedGraph>;

    const PublishedGraph* acquireRender(const void*,AdmitPhysicalCandidate) noexcept;
    const PublishedGraph* selectRenderGraph(const PublishedGraph*, bool timed = false,
                                            bool carryTimedHistory = false,const void* context=nullptr,
                                            AdmitPhysicalCandidate admit=nullptr,bool driverOffer=false) noexcept;
    [[nodiscard]] const PublishedGraph* currentTimedCut(const RenderBlock::TimedCut&) const noexcept;

    void fadeIn(const AudioIo& io) noexcept;

    /// Carry ring history from `from` to `to`. Audio thread, allocation-free:
    /// one merge walk over two sorted edge lists. Returns edges carried.
    std::int32_t handover(const PublishedGraph& from, const PublishedGraph& to) noexcept;

    struct Identity {
        // Preserve a rejected snapshot through every earlier physical handle.
        std::atomic<std::uint64_t> withdrawn{0}, observedWithdrawal{0};
    };
    std::shared_ptr<Identity> identity_ = std::make_shared<Identity>();
    Pub pub_;
    std::uint64_t configuration_ = 0, formatEpoch_ = 0;
    double publishedSampleRate_ = 0.0;
    std::int32_t publishedMaxFrames_ = 0, publishedChannels_ = 0;
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    static_assert(std::atomic<std::int32_t>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);
    struct StatsCounters {
        // First three written by the owner, the last three by the audio reader.
        std::atomic<std::int64_t> published{0}, refused{0}, reclaimed{0};
        std::atomic<std::int64_t> swaps{0}, blocks{0}, historyCarried{0};
    } stats_;
    std::string error_;
    std::vector<std::string> problems_;
    std::int32_t headroom_ = kDefaultLatencyHeadroom;
    std::atomic<std::int32_t> fadeFrames_{0};
    Precision precision_ = Precision::Float32;
    bool delayCompensation_ = true;
    std::uint32_t renderWorkers_=0,parallelMinimumNodes_=4;
    std::int32_t parallelMinimumFrames_=256;
    RenderWorkers::Initializer workerInitializer_=nullptr;
    void* workerInitializationContext_=nullptr;
    std::atomic<bool> keepHistory_{true};

    // Audio thread only.
    std::uint64_t lastSeq_ = 0;
    std::uint64_t renderSerial_ = 0;
    bool renderActive_ = false;
    /// The last driver adoption, also observed by the sole owner/reclaimer.
    static_assert(std::atomic<const PublishedGraph*>::is_always_lock_free);
    std::atomic<const PublishedGraph*> lastSnap_{nullptr};
    std::int32_t fadeRemaining_ = 0;
    std::int32_t fadeLength_ = 0;

    // Message thread only: the raw pointer the publisher currently holds, so
    // `currentGraph` does not have to construct an `AudioRead` and pretend to
    // be the reader.
    RealizedGraph* live_ = nullptr;
};

}  // namespace adi::engine
