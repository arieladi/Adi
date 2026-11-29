// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/engine/host.hpp"
#include "adi/engine/clip_playback.hpp"
#include "adi/engine/render_workers.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <utility>

namespace adi::engine {

bool GraphHost::setParallelRendering(std::uint32_t workers,std::int32_t minimumFrames,std::uint32_t minimumNodes,RenderWorkers::Initializer initialize,void* context) noexcept {
    if(workers>RenderWorkers::maximum || minimumFrames<1 || minimumNodes<2)return false;
    if (renderWorkers_ != workers || parallelMinimumFrames_ != minimumFrames ||
        parallelMinimumNodes_ != minimumNodes || workerInitializer_ != initialize ||
        workerInitializationContext_ != context) ++configuration_;
    renderWorkers_=workers;parallelMinimumFrames_=minimumFrames;parallelMinimumNodes_=minimumNodes;
    workerInitializer_=initialize;workerInitializationContext_=context;return true;
}

std::int32_t GraphHost::latencyHeadroomAt(double sampleRate) const noexcept {
    // ADR-0157 d3: the configured headroom is samples at 48 kHz; a higher
    // rate gets the same time, a lower one keeps the measured floor.
    if (headroom_ <= 0 || !(sampleRate > 48000.0)) return headroom_;
    const double scaled = std::ceil(static_cast<double>(headroom_) * sampleRate / 48000.0);
    constexpr double kMax = 1 << 24;   // 16.7 M samples: far above any real rate's need
    return static_cast<std::int32_t>(scaled < kMax ? scaled : kMax);
}

GraphHost::PrepareResult GraphHost::prepare(const rows::Model& model, const RealizeOptions& opts,
        double sampleRate, std::int32_t maxFrames,
        const std::function<void(GraphPlan&)>& transformPlan,
        std::shared_ptr<const GraphTransportState> transportState, NodePreparePolicy policy) {
    auto result = prepareCandidate(model, opts, sampleRate, maxFrames, transformPlan,
                                   std::move(transportState), policy);
    problems_ = result.problems;
    error_ = result.error;
    if (!result.graph) stats_.refused.fetch_add(1, std::memory_order_relaxed);
    return result;
}

GraphHost::PrepareResult GraphHost::prepareCandidate(const rows::Model& model, const RealizeOptions& opts,
        double sampleRate, std::int32_t maxFrames,
        const std::function<void(GraphPlan&)>& transformPlan,
        std::shared_ptr<const GraphTransportState> transportState, NodePreparePolicy policy) {
    PrepareResult result;
    try {
        if (!std::isfinite(sampleRate) || sampleRate <= 0.0 || maxFrames <= 0 || opts.channels <= 0) {
            result.error = "invalid graph preparation format";
        } else {
            GraphPlan plan = planGraph(model);
            if (transformPlan) transformPlan(plan);
            auto realized = realize(plan, opts);
            result.problems = realized->problems();
            if (!realized->ok()) {
                result.error = realized->error();
            } else {
                auto& graph = realized->graph();
                graph.setLatencyHeadroom(latencyHeadroomAt(sampleRate));
                graph.setPrecision(precision_);
                graph.setDelayCompensation(delayCompensation_);
                graph.setNodePreparePolicy(policy);
                (void)graph.setParallelRendering(renderWorkers_, parallelMinimumFrames_, parallelMinimumNodes_,
                                                workerInitializer_, workerInitializationContext_);
                graph.prepare(sampleRate, maxFrames);
                if (!graph.ok()) {
                    result.error = graph.error();
                } else {
                    auto ready = std::unique_ptr<PreparedGraph>(new PreparedGraph);
                    ready->host_ = identity_;
                    ready->configuration_ = configuration_;
                    ready->formatEpoch_ = formatEpoch_;
                    ready->sampleRate_ = sampleRate;
                    ready->maxFrames_ = maxFrames;
                    ready->channels_ = opts.channels;
                    ready->value_ = std::make_unique<PublishedGraph>(std::move(realized), std::move(transportState), maxFrames);
                    result.graph = std::move(ready);
                }
            }
        }
    } catch (const std::exception& exception) {
        result.error = exception.what();
        result.graph.reset();
    }
    return result;
}

bool GraphHost::publish(PreparedGraph& ready) {
    // Reuse the existing diagnostic so MSVC Debug cannot allocate a new
    // string iterator proxy before the candidate's allocation guard.
    if (publishCandidate(ready, {}, error_)) return true;
    stats_.refused.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool GraphHost::publishCandidate(PreparedGraph& ready, const std::function<bool()>& admit, std::string& error) {
    return publishCandidate(ready, admit, error, Selection::OnAcquire);
}

bool GraphHost::publishCandidate(PreparedGraph& ready, const std::function<bool()>& admit, std::string& error,
                                 Selection selection) {
    error.clear();
    if (!ready.value_ || ready.host_.lock() != identity_) {
        error = "the ready graph is empty, expired or belongs to another host";
    } else if (ready.configuration_ != configuration_ || ready.formatEpoch_ != formatEpoch_) {
        error = "the ready graph belongs to an older host configuration";
    } else if (selection == Selection::DriverFirstSlice &&
               (identity_->withdrawn.load(std::memory_order_relaxed) >
                    identity_->observedWithdrawal.load(std::memory_order_acquire) ||
                !ready.value_->transportState() || ready.value_->cutSample>=0 ||
                ready.sampleRate_!=publishedSampleRate_ || ready.maxFrames_!=publishedMaxFrames_ ||
                ready.channels_!=publishedChannels_)) {
        error = "the driver offer needs the installed format and a released withdrawal";
    } else if (!ready.value_->graph().graph().preparationCurrent()) {
        error = "a ready graph node changed preparation or shape";
    } else if (const auto* published = pub_.peek(); published && published->requiresDriverOffer_ &&
               published->transportState()->driverOfferState()!=GraphTransportState::DriverOfferState::Rendered) {
        error = "resolve the outstanding physical driver offer before publishing";
    } else if (const auto* existing = pub_.peek(); existing && [&] {
                   const auto cut = existing->cut.load(std::memory_order_acquire);
                   if (cut == PublishedGraph::Cut::Ordinary || cut == PublishedGraph::Cut::Committed) return false;
                   const auto* incoming = ready.value_->transportState();
                   return cut != PublishedGraph::Cut::OwnerCanceled || !incoming ||
                       incoming->restoredTimedGeneration() != existing->seq;
               }()) {
        error = "resolve the outstanding timed graph cut before publishing";
    } else {
        auto* incoming = ready.value_.get();
        const bool alreadyPerformed = incoming->cutSample >= 0 && !incoming->transportState()->mayPublishTimedAdoption();
        if (alreadyPerformed) {
            const auto* current = pub_.peek();
            if (!current || current->transportState() != incoming->transportState()) {
                error = "the ready timed graph cut was already performed";
                return false;
            }
        }
        try {
            auto problems = ready.value_->graph().problems();
            auto* realized = &ready.value_->graph();
            if (!pub_.publishPreparedIf(ready.value_, [&] {
                    if (admit && !admit()) return false;
                    incoming->requiresDriverOffer_ = selection == Selection::DriverFirstSlice;
                    // A reprepare of a completed Scene carries no new offer.
                    if (alreadyPerformed)
                        incoming->cut.store(PublishedGraph::Cut::Ordinary, std::memory_order_relaxed);
                    return true;
                })) {
                error = "the ready graph publication became stale";
                return false;
            }
            problems_.swap(problems);
            error_.clear();
            live_ = realized;
            if (publishedSampleRate_ != ready.sampleRate_ || publishedMaxFrames_ != ready.maxFrames_ ||
                publishedChannels_ != ready.channels_) ++formatEpoch_;
            publishedSampleRate_ = ready.sampleRate_;
            publishedMaxFrames_ = ready.maxFrames_;
            publishedChannels_ = ready.channels_;
            stats_.published.fetch_add(1, std::memory_order_relaxed);
            return true;
        } catch (const std::exception& exception) {
            error = exception.what();
        }
    }
    return false;
}

bool GraphHost::isAnnouncedCurrent(const GraphTransportState& state, std::uint64_t seq) const noexcept {
    const auto* published = pub_.peek();
    return published && published->seq == seq && published->transportState() == &state &&
        pub_.inUseSeq() == seq &&
        identity_->withdrawn.load(std::memory_order_relaxed) <= identity_->observedWithdrawal.load(std::memory_order_acquire);
}

bool GraphHost::withdrawDriverCandidate(const GraphTransportState& state, std::uint64_t previousSeq,
                                       std::string& error) {
    const auto* candidate = pub_.peek();
    if (!candidate || candidate->transportState() != &state || !candidate->requiresDriverOffer_ ||
        state.driverOfferState()!=GraphTransportState::DriverOfferState::Rejected) return false;
    try {
        std::vector<std::string> problems;
        const auto* restored = pub_.restoreUnannounced(candidate, previousSeq,
            [&](const PublishedGraph& previous, PublishedGraph& rejected) {
                problems = previous.graph().problems();
                rejected.withdrawn_ = true;
            });
        if (!restored) {
            error = "the rejected driver candidate lost its previous publication";
            return false;
        }
        identity_->withdrawn.store(candidate->seq, std::memory_order_release);
        live_ = &restored->graph();
        problems_.swap(problems);
        error_.clear();
        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
        return false;
    }
}

bool GraphHost::rebuild(const rows::Model& model, const RealizeOptions& opts, double sampleRate,
        std::int32_t maxFrames, const std::function<void(GraphPlan&)>& transformPlan,
        std::shared_ptr<const GraphTransportState> transportState, NodePreparePolicy policy) {
    auto result = prepare(model, opts, sampleRate, maxFrames, transformPlan, std::move(transportState), policy);
    return result.graph != nullptr && publish(*result.graph);
}

std::size_t GraphHost::collect() {
    const auto observed = identity_->observedWithdrawal.load(std::memory_order_acquire);
    const std::size_t n = pub_.collectIf([observed](const PublishedGraph& graph) noexcept {
        return graph.withdrawn_ && graph.seq <= observed;
    });
    stats_.reclaimed.fetch_add(static_cast<std::int64_t>(n), std::memory_order_relaxed);
    if (const auto* current = currentTransportState()) current->collectRetiredSources();
    return n;
}

GraphHost::Stats GraphHost::stats() const noexcept {
    return {stats_.published.load(std::memory_order_relaxed),
            stats_.refused.load(std::memory_order_relaxed),
            stats_.swaps.load(std::memory_order_relaxed),
            stats_.reclaimed.load(std::memory_order_relaxed),
            stats_.blocks.load(std::memory_order_relaxed),
            stats_.historyCarried.load(std::memory_order_relaxed)};
}

Graph* GraphHost::currentGraph() const noexcept {
    return live_ != nullptr ? &live_->graph() : nullptr;
}

const GraphTransportState* GraphHost::currentTransportState() const noexcept {
    const auto* published = pub_.peek();
    return published ? published->transportState() : nullptr;
}

const GraphTransportState* GraphHost::adoptedTransportState() const noexcept {
    const auto* adopted = lastSnap_.load(std::memory_order_acquire);
    return adopted ? adopted->transportState() : nullptr;
}

void GraphHost::fadeIn(const AudioIo& io) noexcept {
    if (fadeRemaining_ <= 0 || fadeLength_ <= 0 || (io.out == nullptr && io.out64 == nullptr)) return;

    const std::int32_t n = io.frames < fadeRemaining_ ? io.frames : fadeRemaining_;
    // Where in the ramp this block starts. The fade can span several blocks
    // when the block is shorter than the fade, so the position is carried
    // rather than restarted -- restarting it would retrigger the ramp on every
    // block and never finish.
    const std::int32_t done = fadeLength_ - fadeRemaining_;

    for (std::int32_t c = 0; c < io.numOut; ++c) {
        float* dst = io.out != nullptr ? io.out[c] : nullptr;
        if (dst != nullptr)
            for (std::int32_t i = 0; i < n; ++i) {
                const float g = static_cast<float>(done + i + 1) /
                                static_cast<float>(fadeLength_);
                dst[i] *= g;
            }
        // The same ramp on the full-width output (ADR-0207 d2), so the two
        // outputs of one block never disagree.
        double* wdst = io.out64 != nullptr ? io.out64[c] : nullptr;
        if (wdst != nullptr)
            for (std::int32_t i = 0; i < n; ++i)
                wdst[i] *= static_cast<double>(done + i + 1) / static_cast<double>(fadeLength_);
    }
    fadeRemaining_ -= n;
}

namespace {

// One walk over two sorted lists: no allocation, no map, and linear in the
// number of edges. Keyed by what an edge joins, never by node id, because ids
// shift when a track is added and every junction is a new object per rebuild.
template <typename Record>
std::int32_t carryHistory(const std::vector<Record>& a, const std::vector<Record>& b,
                          Graph& ga, Graph& gb) noexcept {
    std::int32_t carried = 0;
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (a[i].key < b[j].key) { ++i; continue; }
        if (b[j].key < a[i].key) { ++j; continue; }
        const DelayLine* oldLine = ga.edgeLine(a[i].from, a[i].to, a[i].bus);
        DelayLine* newLine = gb.edgeLine(b[j].from, b[j].to, b[j].bus);
        // Only a line that DELAYS has history anyone will hear. A zero tap
        // reads the sample just written, so there is nothing to carry. And
        // only a line that took some is counted: one whose old ring held
        // nothing, or had none, carried nothing.
        if (oldLine != nullptr && newLine != nullptr && newLine->delay() > 0 &&
            newLine->adoptHistory(*oldLine))
            ++carried;
        ++i;
        ++j;
    }
    return carried;
}

}  // namespace

const RealizedGraph* GraphHost::adoptedGraph() const noexcept {
    const auto* adopted = lastSnap_.load(std::memory_order_acquire);
    return adopted ? &adopted->graph() : nullptr;
}

const Node* GraphHost::launchOverlaySource(const RealizedGraph& realized, std::int64_t track) noexcept {
    const auto& edges = realized.chainEdges();
    for (std::size_t index = 0; index < edges.size(); ++index) {
        const auto& edge = edges.data()[index];
        if (edge.key.track == track && edge.key.leg == RealizedGraph::ChainKey::Leg::Into &&
            !edge.key.from && edge.key.name == 1)
            return realized.graph().sourceNode(edge.from);
    }
    return nullptr;
}

std::int32_t GraphHost::handover(const PublishedGraph& from,
                                const PublishedGraph& to) noexcept {
    Graph& ga = from.graph().graph();
    Graph& gb = to.graph().graph();
    // Delay rings count samples on the graph's own clock. Copying them
    // across rates would replay pending audio on a different clock.
    if (ga.sampleRate() != gb.sampleRate()) return 0;
    // The edges between tracks, (track, track, bus); then the edges inside
    // them, which delay too: a track delay on a strip that is not the last
    // node of its chain, a source compensated against a later input.
    return carryHistory(from.graph().planEdges(), to.graph().planEdges(), ga, gb) +
           carryHistory(from.graph().chainEdges(), to.graph().chainEdges(), ga, gb) +
           gb.adoptBypassHistory(ga);
}

namespace {
void clearOutput(const AudioIo& io) noexcept {
    if (io.frames <= 0) return;
    for (std::int32_t c = 0; c < io.numOut; ++c) {
        if (io.out && io.out[c])
            std::memset(io.out[c], 0, static_cast<std::size_t>(io.frames) * sizeof(float));
        if (io.out64 && io.out64[c])
            std::memset(io.out64[c], 0, static_cast<std::size_t>(io.frames) * sizeof(double));
    }
}
}

const PublishedGraph* GraphHost::acquireRender(const void* context,AdmitPhysicalCandidate admit) noexcept {
    stats_.blocks.fetch_add(1, std::memory_order_relaxed);
    ++renderSerial_;
    renderActive_ = true;
    // The new serial expires every previous borrow before the next peek.
    const auto withdrawn = identity_->withdrawn.load(std::memory_order_acquire);
    if (withdrawn != identity_->observedWithdrawal.load(std::memory_order_relaxed))
        identity_->observedWithdrawal.store(withdrawn,std::memory_order_release);
    // Retain the previous publication until its history has been carried. The
    // publisher's strictly-greater reclamation rule protects both pointers.
    return selectRenderGraph(pub_.peek(),false,false,context,admit);
}

const PublishedGraph* GraphHost::selectRenderGraph(const PublishedGraph* snap, bool timed,
                                                  bool carryTimedHistory,const void* context,
                                                  AdmitPhysicalCandidate admit,bool driverOffer) noexcept {
    if (!snap) return nullptr;
    const auto cut = snap->cut.load(std::memory_order_acquire);
    if (cut != PublishedGraph::Cut::Ordinary && cut != PublishedGraph::Cut::Committed &&
        (!timed || cut != PublishedGraph::Cut::Committing)) return lastSnap_.load(std::memory_order_relaxed);

    const bool adopting = snap->seq != lastSeq_;
    if (adopting) {
        const auto* previous = lastSnap_.load(std::memory_order_relaxed);
        if (snap->requiresDriverOffer_ && !driverOffer) return previous;
        bool carryMixerFormatHistory = false;
        if (!timed && !driverOffer && previous != nullptr) {
            const auto* state = snap->transportState();
            if (admit && !admit(context,previous->transportState(),state)) return previous;
            if (state) {
                auto& before = previous->graph().graph();
                auto& after = snap->graph().graph();
                bool zeroDelay = false;
                std::int64_t mixerNativeTrack = 0;
                const bool widthChange = before.precision() != after.precision();
                const bool smallerBlock = before.maxFrames_ > after.maxFrames_;
                const bool rateChange = before.sampleRate() != after.sampleRate();
                if ((!smallerBlock || fadeFrames() == 0) &&
                    before.pdcSequence_.load(std::memory_order_acquire) == before.pdcApplied_) {
                    if (before.latencySamples() == 0 && after.latencySamples() == 0) {
                        // Fix the candidate plan for this physical callback before using its delay.
                        after.pinPhysicalPdc(renderSerial_);
                        zeroDelay = after.latencySamples() == 0 &&
                            after.pdcSequence_.load(std::memory_order_acquire) == after.pdcApplied_;
                    } else if (!rateChange && (widthChange || smallerBlock) && fadeFrames() == 0 && keepHistory()) {
                        const auto mixer = state->pausedMixerFormatLatency(previous->transportState());
                        if (mixer.origin == TimedSceneLatency::Origin::Mixer) {
                            after.pinPhysicalPdc(renderSerial_);
                            carryMixerFormatHistory = matchedTimedCompensation(previous->graph(),snap->graph(),mixer,widthChange);
                            if (carryMixerFormatHistory) mixerNativeTrack = mixer.track;
                        }
                    }
                }
                if (!state->readyToAdopt(previous->transportState(),zeroDelay,mixerNativeTrack)) return previous;
            }
        }
        // Accepted MIDI ownership is independent of the optional audio ring
        // history policy. Transfer pending deliveries before the old graph can
        // retire even when ring-history carry has deliberately been disabled.
        if (previous != nullptr)
            (void)snap->graph().graph().adoptEventHistory(previous->graph().graph());
        if (previous != nullptr && (carryTimedHistory || carryMixerFormatHistory || keepHistory()))
            stats_.historyCarried.fetch_add(handover(*previous, *snap), std::memory_order_relaxed);

        // ADR-0203 d3: a feedback loop in play again after time out of it
        // starts empty. Decided here, against the graph that really played
        // last block, and not by whoever last published: a loop the audio
        // thread never stopped playing keeps its echoes, and one it did stop
        // never plays what it held when it left.
        const std::vector<Node*>& now = snap->graph().loopReaders();
        const std::vector<Node*>* before = previous != nullptr ? &previous->graph().loopReaders() : nullptr;
        std::size_t j = 0;
        for (Node* reader : now) {
            while (before != nullptr && j < before->size() && std::less<Node*>()((*before)[j], reader)) ++j;
            if (before == nullptr || j == before->size() || (*before)[j] != reader) reader->enterPlay();
        }

        // NOT on the first graph. `lastSeq_` is 0 until something has played,
        // and ramping the opening milliseconds of every session is an artefact
        // rather than the absence of one -- there is nothing to fade FROM.
        if (lastSeq_ != 0) {
            const auto frames = carryMixerFormatHistory ? 0 : fadeFrames();
            fadeLength_ = frames;
            fadeRemaining_ = frames;
        }
        lastSeq_ = snap->seq;
        stats_.swaps.fetch_add(1, std::memory_order_relaxed);
        // Publish the borrowed pointer before allowing collection of the
        // previous graph. The owner cannot collect while borrowing it.
        lastSnap_.store(snap,std::memory_order_release);
    }

    // NOW, and only now. From this store on the previous graph may be freed,
    // and nothing below touches it.
    pub_.announce(snap);

    if (adopting) {
        if (const auto* state = snap->transportState()) state->adopted();
    }
    return snap;
}

GraphHost::RenderBlock::RenderBlock(GraphHost& host) noexcept : RenderBlock(host,nullptr,nullptr) {}

GraphHost::RenderBlock::RenderBlock(GraphHost& host,const void* context,AdmitPhysicalCandidate admit) noexcept
    : host_(host), snapshot_(host.acquireRender(context,admit)), serial_(host.renderSerial_) {
    // Transport/latency queries and every logical slice must observe the same
    // physically admitted compensation plan, before any samples are rendered.
    if (snapshot_) snapshot_->graph().graph().pinPhysicalPdc(serial_);
}
GraphHost::RenderBlock::~RenderBlock() {
    if (serial_ == host_.renderSerial_) host_.renderActive_ = false;
}
bool GraphHost::RenderBlock::valid() const noexcept {
    return host_.renderActive_ && serial_ == host_.renderSerial_ && snapshot_ != nullptr;
}
std::uint64_t GraphHost::RenderBlock::generation() const noexcept {
    return valid() ? snapshot_->seq : 0;
}
std::int32_t GraphHost::RenderBlock::latencySamples() const noexcept {
    return valid() ? snapshot_->graph().graph().latencySamples() : 0;
}
const GraphTransportState* GraphHost::RenderBlock::transportState() const noexcept {
    return valid() ? snapshot_->transportState() : nullptr;
}
const PublishedGraph* GraphHost::currentTimedCut(const RenderBlock::TimedCut& offer) const noexcept {
    const auto* snap = pub_.peek();
    return snap && snap->seq == offer.generation && snap->cutSample == offer.sample &&
        snap->transportState() == offer.state ? snap : nullptr;
}

std::optional<GraphHost::RenderBlock::TimedCut> GraphHost::RenderBlock::pendingTimedCut() const noexcept {
    const auto* snap = host_.pub_.peek();
    if (!valid() || !snap || snap->seq <= snapshot_->seq ||
        snap->cut.load(std::memory_order_acquire) != PublishedGraph::Cut::Pending) return {};
    return TimedCut{snap->seq, snap->cutSample, snap->transportState(), serial_};
}

void GraphHost::RenderBlock::rejectTimedCut(const TimedCut& offer) noexcept {
    if (offer.renderSerial != serial_) return;
    if (const auto* snap = host_.currentTimedCut(offer)) {
        auto pending = PublishedGraph::Cut::Pending;
        (void)snap->cut.compare_exchange_strong(pending, PublishedGraph::Cut::Rejected);
    }
}

Graph::PhysicalCompensation GraphHost::comparePhysicalCompensation(const PublishedGraph& oldGraph,
                                                                      const PublishedGraph& newGraph,
                                                                      std::uint64_t physicalBlock) noexcept {
    using Result = Graph::PhysicalCompensation;
    auto& old = oldGraph.graph();
    auto& next = newGraph.graph();
    auto& before = old.graph();
    auto& after = next.graph();
    before.pinPhysicalPdc(physicalBlock);
    after.pinPhysicalPdc(physicalBlock);
    if (!before.physicalPdcSettled() || !after.physicalPdcSettled()) return Result::Settling;

    // The slot comparison is positional. Check the same history identities
    // used by handover before assigning a slot to the same physical route.
    const auto sameEdges = [](const auto& left, const auto& right) noexcept {
        if (left.size() != right.size()) return false;
        for (std::size_t index = 0; index < left.size(); ++index) {
            const auto& a = left.data()[index];
            const auto& b = right.data()[index];
            if (a.key < b.key || b.key < a.key || a.from != b.from || a.to != b.to || a.bus != b.bus)
                return false;
        }
        return true;
    };
    const bool sameRoutes = before.latencySamples() == after.latencySamples() &&
                            sameEdges(old.planEdges(),next.planEdges()) &&
                            sameEdges(old.chainEdges(),next.chainEdges());
    const auto result = sameRoutes ? before.comparePhysicalCompensation(after) : Result::Mismatch;
    if (!before.physicalPdcSettled() || !after.physicalPdcSettled()) return Result::Settling;
    return result;
}

bool GraphHost::matchedTimedCompensation(const RealizedGraph& old, const RealizedGraph& next,
                                         TimedSceneLatency latency, bool convertMixerWidth) noexcept {
    const bool overlay = latency.origin == TimedSceneLatency::Origin::LaunchOverlay;
    const bool threeMixer = latency.origin == TimedSceneLatency::Origin::MixerThreeTracks;
    const bool fourMixer = latency.origin == TimedSceneLatency::Origin::MixerFourTracks;
    const bool oldWide = old.graph().precision() == Precision::Float64;
    const bool newWide = next.graph().precision() == Precision::Float64;
    if (convertMixerWidth && (latency.origin != TimedSceneLatency::Origin::Mixer || latency.track <= 0 ||
        oldWide == newWide)) return false;
    const bool mixerFormatChange = convertMixerWidth ||
        (latency.origin == TimedSceneLatency::Origin::Mixer && old.graph().maxFrames_ > next.graph().maxFrames_);
    const auto sameHistoryStorage = [&](const DelayLine& a,const DelayLine& b) {
        return convertMixerWidth ? a.wide() == oldWide && b.wide() == newWide : a.wide() == b.wide();
    };
    const std::size_t routes = fourMixer ? 4 : threeMixer ? 3 : 2;
    if (!old.loopReaders().empty() || !next.loopReaders().empty() ||
        old.planEdges().size() != routes || next.planEdges().size() != routes ||
        old.chainEdges().size() != next.chainEdges().size() ||
        ((overlay || mixerFormatChange) && old.chainEdges().size() > Graph::kMaximumTimedOverlayChainEdges) ||
        (threeMixer && old.chainEdges().size() > Graph::kMaximumTimedThreeMixerChainEdges) ||
        (fourMixer && old.chainEdges().size() > Graph::kMaximumTimedFourMixerChainEdges)) return false;
    const auto master = old.planEdges().data()[0].key.toTrack;
    const auto expectedDry = routes - 1;
    std::array<const DelayLine*,3> oldDry{}, newDry{};
    auto dryCount = std::size_t{0};
    for (std::size_t i = 0; i < old.planEdges().size(); ++i) {
        const auto& a = old.planEdges().data()[i];
        const auto& b = next.planEdges().data()[i];
        if (a.key < b.key || b.key < a.key || a.key.toTrack != master || a.bus != Bus::Main || b.bus != Bus::Main)
            return false;
        const auto* oldLine = old.graph().edgeLine(a.from, a.to, a.bus);
        const auto* newLine = next.graph().edgeLine(b.from, b.to, b.bus);
        if (!oldLine || !newLine || oldLine->delay() != newLine->delay()) return false;
        if ((overlay || threeMixer || fourMixer || mixerFormatChange) &&
            (a.key.fromTrack == latency.track) != (oldLine->delay() == 0)) return false;
        if (oldLine->delay() == 0) continue;
        if (dryCount == expectedDry || !sameHistoryStorage(*oldLine,*newLine)) return false;
        oldDry[dryCount] = oldLine;
        newDry[dryCount++] = newLine;
    }

    const DelayLine* oldMasterMidi = nullptr;
    const DelayLine* newMasterMidi = nullptr;
    const DelayLine* oldSourceMidi = nullptr;
    const DelayLine* newSourceMidi = nullptr;
    for (std::size_t i = 0; i < old.chainEdges().size(); ++i) {
        const auto& a = old.chainEdges().data()[i];
        const auto& b = next.chainEdges().data()[i];
        if (a.key < b.key || b.key < a.key || a.bus != Bus::Main || b.bus != Bus::Main) return false;
        const auto* oldLine = old.graph().edgeLine(a.from, a.to, a.bus);
        const auto* newLine = next.graph().edgeLine(b.from, b.to, b.bus);
        if (!oldLine || !newLine || oldLine->delay() != newLine->delay()) return false;
        if (oldLine->delay() == 0) continue;
        // MidiClips' event-only source is history name 2 and writes zeros.
        if (a.key.leg != RealizedGraph::ChainKey::Leg::Into || a.key.from ||
            a.key.name != 2 || !sameHistoryStorage(*oldLine,*newLine)) return false;
        if (a.key.track == master && !oldMasterMidi) {
            oldMasterMidi = oldLine;
            newMasterMidi = newLine;
        } else if (overlay && a.key.track == latency.track && !oldSourceMidi) {
            oldSourceMidi = oldLine;
            newSourceMidi = newLine;
        } else return false;
    }
    if (dryCount != expectedDry || (overlay && !oldSourceMidi) ||
        !old.graph().hasSettledTimedCompensation(std::span(oldDry).first(dryCount),oldMasterMidi,oldSourceMidi,
                                                latency.frames,true) ||
        !next.graph().hasSettledTimedCompensation(std::span(newDry).first(dryCount),newMasterMidi,newSourceMidi,
                                                 latency.frames,false)) return false;
    if (!overlay) return true;

    const auto* oldSource = launchOverlaySource(old,latency.track);
    const auto* newSource = launchOverlaySource(next,latency.track);
    return oldSource && newSource && ClipPlayback::sharesCurrentLaunchOverlay(*oldSource,*newSource,latency.frames);
}

bool GraphHost::RenderBlock::commitTimedCut(const TimedCut& offer, std::int64_t sample,
                                           TimedSceneLatency latency) noexcept {
    if (!valid() || offer.renderSerial != serial_ || sample != offer.sample || offer.generation <= snapshot_->seq) return false;
    const auto* next = host_.currentTimedCut(offer);
    if (!next || host_.fadeFrames() != 0) return false;
    const bool compensated = latency.origin != TimedSceneLatency::Origin::None;
    if (compensated) {
        if (latency.frames <= 0 || latency.frames > GraphHost::kDefaultLatencyHeadroom || !host_.keepHistory()) return false;
        // Pin the candidate's complete plan for this physical callback before
        // checking it. Publication still waits for the timed ticket CAS.
        next->graph().graph().pinPhysicalPdc(serial_);
        if (!matchedTimedCompensation(snapshot_->graph(),next->graph(),latency)) return false;
    } else if (latencySamples() != 0 || next->graph().graph().latencySamples() != 0) return false;
    auto pending = PublishedGraph::Cut::Pending;
    if (!next->cut.compare_exchange_strong(pending, PublishedGraph::Cut::Committing)) return false;
    snapshot_ = host_.selectRenderGraph(next,true,compensated);
    snapshot_->graph().graph().pinPhysicalPdc(serial_);
    return true;
}

bool GraphHost::RenderBlock::completeTimedCut(const TimedCut& offer) noexcept {
    if (offer.renderSerial != serial_) return false;
    // While the ticket commits, the owner cannot replace this publication.
    // Its completion does not rely on the original render handle still being valid.
    const auto* committed = host_.currentTimedCut(offer);
    if (!committed || committed != snapshot_) return false;
    auto committing = PublishedGraph::Cut::Committing;
    return committed->cut.compare_exchange_strong(committing, PublishedGraph::Cut::Committed);
}

bool GraphHost::cancelTimedCut(const GraphTransportState& timing) noexcept {
    const auto* snap = pub_.peek();
    if (!snap || snap->transportState() != &timing) return false;
    auto pending = PublishedGraph::Cut::Pending;
    if (snap->cut.compare_exchange_strong(pending, PublishedGraph::Cut::OwnerCanceled)) return true;
    if (pending == PublishedGraph::Cut::OwnerCanceled) return true;
    if (pending != PublishedGraph::Cut::Rejected) return false;
    return snap->cut.compare_exchange_strong(pending, PublishedGraph::Cut::OwnerCanceled);
}

std::uint64_t GraphHost::rejectedTimedCutGeneration(const GraphTransportState& timing) const noexcept {
    const auto* snap = pub_.peek();
    if (!snap || snap->transportState() != &timing) return 0;
    const auto cut = snap->cut.load(std::memory_order_acquire);
    return cut == PublishedGraph::Cut::Rejected || cut == PublishedGraph::Cut::OwnerCanceled ? snap->seq : 0;
}

bool GraphHost::committingTimedCut(const GraphTransportState& timing) const noexcept {
    const auto* snap = pub_.peek();
    return snap && snap->transportState() == &timing &&
        snap->cut.load(std::memory_order_acquire) == PublishedGraph::Cut::Committing;
}

NodeId GraphHost::RenderBlock::find(const Node& node) const noexcept {
    return valid() ? snapshot_->graph().graph().find(node) : kInvalidNode;
}
bool GraphHost::RenderBlock::offerDriverCandidate(const void* context,AdmitDriverCandidate admit) noexcept {
    if (!valid() || !admit || snapshot_!=host_.lastSnap_.load(std::memory_order_relaxed)) return false;
    const auto* candidate = host_.pub_.peek();
    if (!candidate || candidate->seq<=snapshot_->seq || !candidate->requiresDriverOffer_ ||
        candidate->cut.load(std::memory_order_acquire)!=PublishedGraph::Cut::Ordinary ||
        !admit(context,*snapshot_,*candidate,serial_)) return false;
    // Admission holds the only election CAS. A claimed offer can no longer
    // be withdrawn or superseded by publication.
    snapshot_ = host_.selectRenderGraph(candidate,false,false,nullptr,nullptr,true);
    return true;
}
bool GraphHost::RenderBlock::pushInputEvent(NodeId node, const Event& event) const noexcept {
    return valid() && snapshot_->graph().graph().pushInputEvent(node, event);
}
bool GraphHost::RenderBlock::process(const AudioIo& io, std::span<const std::int64_t> excludedTracks) noexcept {
    if (!valid() || io.frames <= 0 || io.numOut < 0 || io.numIn < 0 ||
        io.frames > snapshot_->maxFrames()) {
        clearOutput(io);
        return false;
    }
    AudioIo block = io;
    block.renderBlock = serial_;
    if (const auto* state = snapshot_->transportState()) block.transport = state->beginBlock();
    snapshot_->graph().graph().processWithExcludedTracks(block, excludedTracks);
    host_.fadeIn(io);
    return true;
}
bool GraphHost::RenderBlock::copyMainOutput(const AudioIo& io) const noexcept {
    return valid() && snapshot_->graph().graph().copyMainOutput(io);
}
void GraphHost::process(const AudioIo& io) noexcept {
    auto block = beginRender();
    (void)block.process(io);
}

const GraphTransportState* GraphHost::renderedTransportState()const noexcept {
    const auto* adopted = lastSnap_.load(std::memory_order_relaxed);
    return adopted ? adopted->transportState() : nullptr;
}

bool GraphHost::copyRenderedOutput(const Node& node,const AudioIo& io) const noexcept {
    const auto* adopted = lastSnap_.load(std::memory_order_relaxed);
    if (!adopted) return false;
    const auto& graph = adopted->graph().graph();
    return graph.copyNodeOutput(graph.find(node),io);
}

std::int32_t GraphHost::renderedLatency() const noexcept {
    const auto* adopted = lastSnap_.load(std::memory_order_relaxed);
    return adopted ? adopted->graph().graph().latencySamples() : 0;
}

}  // namespace adi::engine
