// SPDX-License-Identifier: GPL-3.0-or-later

#include "adi/engine/graph.hpp"
#include "adi/blob.hpp"
#include "adi/engine/scope.hpp"
#include "adi/engine/render_workers.hpp"
#include "adi/engine/transport.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <type_traits>
#include <utility>

namespace adi::engine {

namespace {
std::uint64_t processingNow() noexcept {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}
class SlotProcessingTimer {
public:
    SlotProcessingTimer(Graph::ProcessingClock clock, std::uint64_t &total) noexcept
        : clock_(clock), total_(total), begin_(clock ? clock() : 0) {}
    ~SlotProcessingTimer() {
        if (clock_) {
            const auto end = clock_();
            if (end >= begin_)
                total_ += end - begin_;
        }
    }
private:
    Graph::ProcessingClock clock_;
    std::uint64_t &total_;
    std::uint64_t begin_;
};
// The longest measured gap before a loud repeat was 23.94 seconds at the
// slow dotted Echo setting. Thirty seconds gives that gap room to complete.
constexpr double kHostedQuietHoldSeconds = 30.0;
constexpr double kHostedQuietLevel = 1e-6; // -120 dBFS peak amplitude
}

Graph::Graph() = default;
Graph::~Graph() {workers_.reset();}
bool Graph::setParallelRendering(std::uint32_t count,std::int32_t minimumFrames,std::uint32_t minimumNodes,RenderWorkers::Initializer initialize,void* context) noexcept {
    if(count>RenderWorkers::maximum || minimumFrames<1 || minimumNodes<2)return false;
    requestedWorkers_=count;parallelMinimumFrames_=minimumFrames;parallelMinimumNodes_=minimumNodes;
    workerInitializer_=initialize;workerInitializationContext_=context;prepared_=false;return true;
}
std::uint32_t Graph::renderWorkerCount() const noexcept{return static_cast<std::uint32_t>(workerRenders_.size());}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

NodeId Graph::addNode(Node& node, std::optional<std::int32_t> fixedLatency,
                      std::optional<std::int64_t> track, bool rackOff) {
    slots_.push_back(Slot{});
    slots_.back().node = &node;
    slots_.back().track = track;
    slots_.back().fixedLatency = fixedLatency;
    slots_.back().rackOff = rackOff;
    prepared_ = false;
    return static_cast<NodeId>(slots_.size() - 1);
}

void Graph::beginTrackTiming(std::uint64_t block, ProcessingClock clock) noexcept {
    if (!prepared_ || block == 0 || timingTracks_.empty()) return;
    timingBlock_ = block;
    timingFrames_ = 0;
    timingClock_ = clock ? clock : processingNow;
    for (auto& slot : slots_) slot.processingNs = 0;
}

ProcessingPeaks Graph::finishTrackTiming(std::uint64_t block) noexcept {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    if (!timingClock_ || block != timingBlock_) return {};
    timingClock_ = nullptr;
    if (timingFrames_ == 0) return {};
    ProcessingPeaks peaks;
    peaks.block = block;
    for (auto& track : timingTracks_) track.nanoseconds = 0;
    for (const auto& slot : slots_) {
        if (!slot.track) continue;
        timingTracks_[slot.timingTrack].nanoseconds += slot.processingNs;
        if (slot.timingDevice < timingDevices_.size()) {
            auto& device = timingDevices_[slot.timingDevice];
            device.nanoseconds = slot.processingNs;
            if (device.nanoseconds > peaks.device.nanoseconds) peaks.device = device;
        }
    }
    // Single writer, bounded owner read. The sequence brackets all atomic payload
    // words, including cumulative totals for the slower window clock.
    timingSequence_.fetch_add(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::size_t i = 0;
    for (auto& track : timingTracks_) {
        track.totalNanoseconds += track.nanoseconds;
        if (track.nanoseconds > peaks.track.nanoseconds) peaks.track = track;
        publishedTiming_[i++].store(track.nanoseconds, std::memory_order_relaxed);
        publishedTiming_[i++].store(track.totalNanoseconds, std::memory_order_relaxed);
    }
    for (const auto& device : timingDevices_)
        publishedTiming_[i++].store(device.nanoseconds, std::memory_order_relaxed);
    publishedFrames_.store(timingFrames_, std::memory_order_relaxed);
    totalFrames_.store(totalFrames_.load(std::memory_order_relaxed) + timingFrames_, std::memory_order_relaxed);
    publishedBlock_.store(block, std::memory_order_relaxed);
    timingSequence_.fetch_add(1, std::memory_order_release);
    return peaks;
}

std::optional<TrackProcessingBlock> Graph::trackProcessingTime() const {
    if (timingTracks_.empty() || !publishedBlock_.load(std::memory_order_relaxed)) return {};
    TrackProcessingBlock result;
    result.sampleRate = sampleRate_;
    result.tracks.resize(timingTracks_.size());
    result.devices.resize(timingDevices_.size());
    for (int attempt = 0; attempt < 4; ++attempt) {
        const auto first = timingSequence_.load(std::memory_order_acquire);
        if (first & 1u) continue;
        result.block = publishedBlock_.load(std::memory_order_relaxed);
        result.frames = publishedFrames_.load(std::memory_order_relaxed);
        result.totalFrames = totalFrames_.load(std::memory_order_relaxed);
        std::size_t i = 0;
        for (std::size_t j = 0; j < result.tracks.size(); ++j)
            result.tracks[j] = {timingTracks_[j].track, publishedTiming_[i++].load(std::memory_order_relaxed),
                                publishedTiming_[i++].load(std::memory_order_relaxed)};
        for (std::size_t j = 0; j < result.devices.size(); ++j)
            result.devices[j] = {timingDevices_[j].track, timingDevices_[j].device,
                                 publishedTiming_[i++].load(std::memory_order_relaxed)};
        std::atomic_thread_fence(std::memory_order_acquire);
        if (first == timingSequence_.load(std::memory_order_relaxed)) return result;
    }
    return {};
}

void Graph::bindPluginOutput(NodeId source, PluginOutput& output) {
    auto& slot = slots_.at(static_cast<std::size_t>(source));
    output.next = slot.pluginOutputs;
    slot.pluginOutputs = &output;
}

bool Graph::setEventSource(NodeId id, EventSourceBinding binding) {
    if (prepared_ || id < 0 || id >= static_cast<NodeId>(slots_.size())) return false;
    auto& slot = slots_[static_cast<std::size_t>(id)];
    slot.eventSource = std::move(binding);
    slot.explicitEventSource = true;
    return true;
}

bool Graph::preparationCurrent() const noexcept {
    if (!ok_ || !prepared_) return false;
    for (const auto& slot : slots_) {
        if (slot.node == nullptr) continue;
        const auto& prepared = slot.node->preparation_;
        const auto handed = precision_ == Precision::Float64 && slot.node->processesDouble()
            ? Precision::Float64 : Precision::Float32;
        if (!prepared.ready || prepared.revision != slot.preparationRevision ||
            prepared.shape != slot.node->preparationShapeEpoch() || prepared.handed != handed) return false;
    }
    return true;
}

bool Graph::connect(NodeId from, NodeId to, Bus bus) {
    return connectTrackRoute(from, to, bus, 0);
}

bool Graph::connectTrackRoute(NodeId from, NodeId to, Bus bus, std::int64_t sourceTrack) {
    const auto n = static_cast<NodeId>(slots_.size());
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return false;
    Slot& dst = slots_[static_cast<std::size_t>(to)];
    auto& inputs = bus == Bus::Sidechain ? dst.sidechains : dst.inputs;
    auto& trackIds = bus == Bus::Sidechain ? dst.sidechainTrackIds : dst.inputTrackIds;
    if (sourceTrack != 0 && trackIds.empty())
        trackIds.resize(inputs.size(), 0);
    if (sourceTrack != 0 || !trackIds.empty())
        trackIds.push_back(sourceTrack);
    inputs.push_back(from);
    prepared_ = false;
    return true;
}

bool Graph::wouldCycle(NodeId from, NodeId to) const {
    const auto n = static_cast<NodeId>(slots_.size());
    if (from < 0 || from >= n || to < 0 || to >= n) return true;
    std::vector<bool> visited(slots_.size());
    std::vector<NodeId> upstream{from};
    visited[static_cast<std::size_t>(from)] = true;
    for (std::size_t i = 0; i < upstream.size(); ++i) {
        if (upstream[i] == to) return true;
        const auto& slot = slots_[static_cast<std::size_t>(upstream[i])];
        for (const auto* bus : {&slot.inputs, &slot.sidechains})
            for (const auto node : *bus) {
                const auto index = static_cast<std::size_t>(node);
                if (!visited[index]) {
                    visited[index] = true;
                    upstream.push_back(node);
                }
            }
    }
    return false;
}

bool Graph::pushInputEvent(NodeId to, const Event& e) {
    if (to < 0 || to >= static_cast<NodeId>(slots_.size())) return false;
    return slots_[static_cast<std::size_t>(to)].events.push(e);
}

std::int32_t Graph::deriveEventCapacity(double sampleRate, std::int32_t maxFrames,
                                        std::int32_t polyphony) noexcept {
    // Count whole grid updates in the worst-aligned block. Stored note
    // expression can vary all five standard dimensions at each update.
    // Each voice can also start or be chased before the first grid sample.
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0 || maxFrames <= 0) return 1024;
    const double step = std::max(1.0, std::floor(sampleRate / 500.0));
    const double updates = std::ceil(static_cast<double>(maxFrames) / step);
    const double perVoice = (updates + 1.0) * static_cast<double>(kStandardExpressionDimensionCount) + 2.0;
    const double total = perVoice * static_cast<double>(std::max(polyphony, 0)) + 64.0;
    return static_cast<std::int32_t>(
        std::clamp(total, 256.0, static_cast<double>(std::numeric_limits<std::int32_t>::max())));
}

std::int32_t Graph::maxFloorFor(double sampleRate) noexcept {
    // ADR-0054. A Continuum emits update frames at 500 Hz; a floor wider than
    // the gap between them puts two frames in one segment and the later one is
    // discarded, which is quantising the stream in TIME rather than in bit
    // depth -- the same mandate broken through a different door.
    if (sampleRate <= 0.0) return 64;
    const auto v = static_cast<std::int32_t>(sampleRate / 500.0);
    return v < 1 ? 1 : v;
}

// ---------------------------------------------------------------------------
// Topological order
// ---------------------------------------------------------------------------

void Graph::permuteLevelsForTest(std::uint32_t seed) {
    std::mt19937 random(seed);
    for (auto& level : levels_) {
        std::sort(level.begin(), level.end());
        // Explicit Fisher-Yates: unlike std::shuffle, this mapping from a
        // seed to a permutation is the same across standard libraries.
        for (std::size_t count = level.size(); count > 1; --count) {
            const auto choice = static_cast<std::size_t>(random()) % count;
            std::swap(level[count - 1], level[choice]);
        }
    }
}

bool Graph::topoSort() {
    const auto n = static_cast<std::int32_t>(slots_.size());
    order_.clear();
    order_.reserve(static_cast<std::size_t>(n));

    std::vector<std::int32_t> indegree(static_cast<std::size_t>(n), 0);
    for (std::int32_t i = 0; i < n; ++i) {
        const Slot& sl = slots_[static_cast<std::size_t>(i)];
        indegree[static_cast<std::size_t>(i)] =
            static_cast<std::int32_t>(sl.inputs.size() + sl.sidechains.size());
    }

    // Kahn's algorithm. Ready nodes are taken in id order rather than from a
    // stack, so the order is deterministic for a given graph -- two runs that
    // process the same nodes in a different order would make a floating-point
    // sum differ, and ADR-0021's oracle compares bytes.
    std::vector<NodeId> ready;
    for (std::int32_t i = 0; i < n; ++i)
        if (indegree[static_cast<std::size_t>(i)] == 0) ready.push_back(i);

    while (!ready.empty()) {
        const NodeId id = *std::min_element(ready.begin(), ready.end());
        ready.erase(std::find(ready.begin(), ready.end(), id));
        order_.push_back(id);

        for (std::int32_t j = 0; j < n; ++j) {
            Slot& sj = slots_[static_cast<std::size_t>(j)];
            std::int32_t edges = 0;
            for (NodeId in : sj.inputs)     if (in == id) ++edges;
            for (NodeId in : sj.sidechains) if (in == id) ++edges;
            if (edges == 0) continue;
            indegree[static_cast<std::size_t>(j)] -= edges;
            if (indegree[static_cast<std::size_t>(j)] == 0) ready.push_back(j);
        }
    }

    // Dependency depth. Every node in one level depends only on levels below
    // it, so a level may run in any order -- including concurrently -- and the
    // output is unchanged, because each node writes its own buffer and every
    // sum happens in its consumer's fixed input order (ADR-0056).
    levels_.clear();
    if (static_cast<std::int32_t>(order_.size()) == n) {
        for (NodeId id : order_) {
            Slot& sl = slots_[static_cast<std::size_t>(id)];
            std::int32_t depth = 0;
            for (NodeId in : sl.inputs)
                depth = (std::max)(depth, slots_[static_cast<std::size_t>(in)].level + 1);
            for (NodeId in : sl.sidechains)
                depth = (std::max)(depth, slots_[static_cast<std::size_t>(in)].level + 1);
            sl.level = depth;
            if (static_cast<std::int32_t>(levels_.size()) <= depth)
                levels_.resize(static_cast<std::size_t>(depth) + 1);
            levels_[static_cast<std::size_t>(depth)].push_back(id);
        }
    }

    if (static_cast<std::int32_t>(order_.size()) != n) {
        // A feedback loop. Refused rather than broken by inserting a delay:
        // a graph that silently became something other than what was asked for
        // is worse than one that says it cannot run.
        error_ = "the graph has a cycle; " + std::to_string(order_.size()) +
                 " of " + std::to_string(n) + " nodes are reachable in order";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Delay, and the compensation that uses it
// ---------------------------------------------------------------------------

void DelayLine::prepare(std::int32_t channels, std::int32_t capacity, bool wide) {
    graphSequence_=nullptr;graphTarget_=nullptr;graphWarmTarget_=graphActiveTarget_=0;
    channels_ = channels > 0 ? channels : 0;
    capacity_ = capacity > 0 ? capacity : 0;
    // ONE MORE THAN THE CAPACITY. The write happens before the read, so a tap
    // at distance `capacity_` must land on a slot the write has not just
    // overwritten. With a ring of exactly `capacity_` it lands on the write
    // index itself and the longest delay silently becomes no delay at all.
    ring_ = capacity_ > 0 ? capacity_ + 1 : 0;
    wide_ = wide;
    const std::size_t n = static_cast<std::size_t>(channels_) * static_cast<std::size_t>(ring_);
    // One storage, the other emptied: a line's bytes are what it holds.
    if (wide_) {
        wbuf_.assign(n, 0.0);
        std::vector<float>().swap(buf_);
    } else {
        buf_.assign(n, 0.0f);
        std::vector<double>().swap(wbuf_);
    }
    delay_ = 0;
    write_ = 0;
    incoming_.clear();
    wincoming_.clear();
    inCapacity_ = inRing_ = inWrite_ = targetDelay_ = primeRemaining_ = 0;
    limit_ = capacity_;
    filled_ = capacity_;   // the silence before the stream is real history
    quiet_ = capacity_;    // and it is silence
    inFilled_ = ran_ = 0;
    target_.store(0, std::memory_order_relaxed);
    gliding_.store(false, std::memory_order_relaxed);
    grow_.store(Grow::Idle, std::memory_order_relaxed);
}

void DelayLine::setDelay(std::int32_t d) noexcept {
    if (d < 0) d = 0;
    if (d > capacity_) d = capacity_;
    delay_ = d;
    graphActiveTarget_=d;
    target_.store(d, std::memory_order_relaxed);
    gliding_.store(false, std::memory_order_relaxed);
}

void DelayLine::reset() noexcept {
    for (auto& v : buf_) v = 0.0f;
    for (auto& v : wbuf_) v = 0.0;
    write_ = 0;
    filled_ = capacity_;
    quiet_ = capacity_;
}

bool DelayLine::beginGlide(std::int32_t d) noexcept {
    // `limit_` and the two atomics, nothing else: `capacity_` and `delay_` are
    // the audio thread's to move (a swap, the end of a glide) while this runs.
    if (d < 0 || d > limit_) return false;
    if(graphSequence_) {publishGraphTarget(d);return true;}
    // Not gliding, the delay in effect is the target, or is about to be: a
    // glide's end, or a swap, is already taking it there.
    if (!gliding_.load(std::memory_order_acquire) &&
        d == target_.load(std::memory_order_relaxed))
        return true;                            // nothing to do, and not a failure
    target_.store(d, std::memory_order_relaxed);
    gliding_.store(true, std::memory_order_release);
    return true;
}

void DelayLine::publishGraphTarget(std::int32_t d) noexcept {
    graphSequence_->fetch_add(1,std::memory_order_acq_rel);
    graphTarget_->store(d,std::memory_order_release);
    graphSequence_->fetch_add(1,std::memory_order_release);
}
void DelayLine::admitGraphResource() noexcept {
    const auto g=grow_.load(std::memory_order_acquire);
    if(g==Grow::Offered) {
        // Capacity changes carry the current audible tap. Future PDC targets
        // wait for complete history in that capacity, without a silence hole.
        targetDelay_=delay_;primeRemaining_=(std::max)(0,delay_-inFilled_);
        grow_.store(primeRemaining_==0?Grow::Fading:Grow::Priming,std::memory_order_release);
    } else if(g==Grow::Ready) {
        targetDelay_=delay_;
        if(inFilled_>=delay_)grow_.store(Grow::Fading,std::memory_order_release);
    }
}
bool DelayLine::canApplyGraphTarget(std::int32_t d) const noexcept {
    const auto g=grow_.load(std::memory_order_acquire);
    return d>=0&&d<=capacity_&&d<=filled_&&(g==Grow::Idle||g==Grow::Spent);
}
void DelayLine::applyGraphTarget(std::int32_t d) noexcept {
    graphWarmTarget_=0;graphActiveTarget_=d;
    if(d!=target_.load(std::memory_order_relaxed)||gliding_.load(std::memory_order_relaxed)) {
        target_.store(d,std::memory_order_release);gliding_.store(true,std::memory_order_release);
    }
}
void DelayLine::settle() noexcept {
    // Down FIRST, then the target read again, whether or not the flag was up.
    // A glide the message thread raised after this edge's snapshot either
    // lands before the exchange, which then reads its release and so sees
    // its target here, or after it, and stays up on its own. And a target
    // left behind with the flag down -- a glide back to the old delay asked
    // for, and ended on the old ring, while a grow was being offered -- is
    // seen at the swap, which has acquired the offer. None is lost.
    gliding_.exchange(false, std::memory_order_acq_rel);
    if (target_.load(std::memory_order_relaxed) != delay_)
        gliding_.store(true, std::memory_order_release);
}

template <typename T>
bool DelayLine::offer(std::vector<T>& incoming, std::vector<T> ring, std::int32_t capacity,
                      std::int32_t targetDelay) {
    if (grow_.load(std::memory_order_acquire) != Grow::Idle) return false;
    // A line with no ring is never run (`process` passes it through), so a
    // grow offered to it would prime forever. Refused: the caller's rebuild
    // is what gives it a ring.
    if (ring_ <= 0) return false;
    if (capacity <= 0 || targetDelay < 0 || targetDelay > capacity) return false;
    const std::int32_t r = capacity + 1;
    if (ring.size() < static_cast<std::size_t>(channels_) * static_cast<std::size_t>(r))
        return false;

    incoming = std::move(ring);
    for (auto& v : incoming) v = T{};   // message thread: the audio thread must not
    inCapacity_ = capacity;
    inRing_ = r;
    inWrite_ = 0;
    targetDelay_ = targetDelay;
    // The new ring is valid for a tap at `targetDelay` only once it holds that
    // many real samples. Until then it holds zeros, and reading it would be a
    // fade to silence rather than a change of alignment.
    primeRemaining_ = targetDelay;
    inFilled_ = 0;
    // From here a glide is asked for against the ring that is coming, and
    // the delay asked for is this one: a glide still pending from before the
    // offer is superseded, so the swap does not glide back to it.
    limit_ = capacity;
    if(!graphSequence_)target_.store(targetDelay, std::memory_order_relaxed);

    // RELEASE, and last: everything above must be visible to the audio thread
    // before it can observe the state that tells it to look.
    grow_.store(graphSequence_?Grow::Offered:Grow::Priming, std::memory_order_release);
    if(graphSequence_)publishGraphTarget(targetDelay);
    return true;
}

bool DelayLine::offerRing(std::vector<float> ring, std::int32_t capacity,
                          std::int32_t targetDelay) {
    if (wide_) return false;
    return offer(incoming_, std::move(ring), capacity, targetDelay);
}

bool DelayLine::offerRing(std::vector<double> ring, std::int32_t capacity,
                          std::int32_t targetDelay) {
    if (!wide_) return false;
    return offer(wincoming_, std::move(ring), capacity, targetDelay);
}

std::vector<float> DelayLine::collectRing() {
    if (grow_.load(std::memory_order_acquire) != Grow::Spent) return {};
    std::vector<float> old = std::move(incoming_);
    incoming_.clear();
    std::vector<double>().swap(wincoming_);   // freed here, on the message thread
    inCapacity_ = inRing_ = inWrite_ = 0;
    grow_.store(Grow::Idle, std::memory_order_release);
    return old;
}

bool DelayLine::reclaim() {
    if (grow_.load(std::memory_order_acquire) != Grow::Spent) return false;
    // The vector returned is destroyed here, on the message thread: the
    // deallocation the audio thread deliberately did not do.
    (void)collectRing();
    return true;
}

template <typename T, typename U>
void DelayLine::adopt(std::vector<T>& buf, const std::vector<U>& from, std::int32_t fromRing,
                      std::int32_t fromWrite, std::int32_t k) noexcept {
    for (std::int32_t c = 0; c < channels_; ++c) {
        const U* src = from.data() + static_cast<std::size_t>(c) *
                                     static_cast<std::size_t>(fromRing);
        T* dst = buf.data() + static_cast<std::size_t>(c) *
                              static_cast<std::size_t>(ring_);
        for (std::int32_t i = 0; i < k; ++i) {
            // dst[0] is the OLDEST sample carried and dst[k-1] the newest.
            // `fromWrite` is the NEXT write, so the newest written sample is
            // one behind it.
            std::int32_t r = (fromWrite - k + i) % fromRing;
            if (r < 0) r += fromRing;
            dst[i] = static_cast<T>(src[r]);
        }
    }
}

bool DelayLine::adoptHistory(const DelayLine& old) noexcept {
    if (ring_ <= 0 || old.ring_ <= 0 || channels_ != old.channels_) return false;

    // `buf_` and `write_` are the live history in every state: while an old
    // ring is growing both rings are written and `buf_` is the one read, and
    // after its swap `buf_` IS the grown ring. But while it grows, the ring
    // it is growing INTO may already hold more of the edge's past than the
    // small one can, and this line was built for the delay that ring is for.
    // This is the audio thread, which owns the incoming ring from Priming to
    // the swap.
    const Grow g = old.grow_.load(std::memory_order_acquire);
    const bool growing = g == Grow::Priming || g == Grow::Ready || g == Grow::Fading;
    // Only what each ring really holds: one whose edge sat at zero, or
    // slept, holds whatever it last had, and handing that on would play it.
    const std::int32_t inOld = (std::min)(old.capacity_, old.filled_);
    const std::int32_t inNew = growing ? (std::min)(old.inCapacity_, old.inFilled_) : 0;
    const bool fromIncoming = inNew > inOld;

    std::int32_t k = delay_;
    if (k > capacity_) k = capacity_;
    if (k > (fromIncoming ? inNew : inOld)) k = fromIncoming ? inNew : inOld;
    if (k < 0) k = 0;
    // What it was handed is all it holds: a glide past it waits for the rest.
    // And as much of it as the old line knew was silence is silence here: a
    // handover in the middle of a drain hands on audio still due out, which
    // this line's consumer must stay awake to play (`due`). Both rings of a
    // grow take the same writes, so the old count holds for either.
    filled_ = k;
    quiet_ = (std::min)(old.quiet_, k);
    if (k == 0) return false;
    const std::int32_t fromRing = fromIncoming ? old.inRing_ : old.ring_;
    const std::int32_t fromWrite = fromIncoming ? old.inWrite_ : old.write_;
    const std::vector<float>& f32 = fromIncoming ? old.incoming_ : old.buf_;
    const std::vector<double>& f64 = fromIncoming ? old.wincoming_ : old.wbuf_;

    //
    // ACROSS A PRECISION SWITCH TOO (ADR-0207 d2). The switch is a rebuild,
    // and a compensated edge that started its new ring from zeros would drop
    // `delay` samples of that track: a hole, not a seam. Float history widens
    // exactly; double history is rounded once, as the output it was going to
    // be would have been at 32.
    if (wide_ && old.wide_)        adopt(wbuf_, f64, fromRing, fromWrite, k);
    else if (wide_ && !old.wide_)  adopt(wbuf_, f32, fromRing, fromWrite, k);
    else if (!wide_ && old.wide_)  adopt(buf_, f64, fromRing, fromWrite, k);
    else                           adopt(buf_, f32, fromRing, fromWrite, k);
    // The next write lands right after the newest carried sample, so a tap at
    // `delay_` reads exactly what the old line's tap would have read next.
    write_ = k % ring_;
    return true;
}

DelayLine::Edge DelayLine::beginEdge() const noexcept {
    Edge e;
    e.grow_ = grow_.load(std::memory_order_acquire);
    e.glide_ = gliding_.load(std::memory_order_acquire);
    e.target_ = e.glide_ ? target_.load(std::memory_order_relaxed) : delay_;
    // A target past the history THIS ring holds waits, held: it is meant for
    // the ring being offered (an offer stores its delay, and a glide may be
    // asked for against the new ring, before this thread is sure to see the
    // Priming that says so), or it is a ring fresh from a swap that has not
    // been written that far yet. Nothing reads past the ring it has, and no
    // tap reads samples nobody stored. `filled_` is at most the capacity.
    if (e.glide_ && e.target_ > filled_) {
        e.glide_ = false;
        e.target_ = delay_;
    }
    readCursors(e);
    return e;
}

DelayLine::Edge DelayLine::beginSegment(std::int32_t offset, std::int32_t blockFrames) noexcept {
    Edge e;
    if (offset == 0) {
        e = beginEdge();
        segmentGrow_ = e.grow_;
        segmentGlide_ = e.glide_;
        segmentTarget_ = e.target_;
    } else {
        e.grow_ = segmentGrow_;
        e.glide_ = segmentGlide_;
        e.target_ = segmentTarget_;
        readCursors(e);
    }
    e.offset_ = offset;
    e.blockFrames_ = blockFrames;
    return e;
}

void DelayLine::readCursors(Edge& e) const noexcept {
    e.write_ = write_;
    // The incoming ring's cursor and count are the audio thread's only from
    // Priming to the swap; the acquire above is what makes the offer's
    // values visible. In Idle and Spent they are the message thread's.
    if (e.grow_ == Grow::Priming || e.grow_ == Grow::Ready || e.grow_ == Grow::Fading) {
        e.inWrite_ = inWrite_;
        e.primeRemaining_ = primeRemaining_;
    }
}

void DelayLine::endEdge(const Edge& e, bool silentSource) noexcept {
    // The history this edge wrote, once for all its channels.
    const std::int32_t ran = ran_;
    ran_ = 0;
    filled_ = static_cast<std::int32_t>(
        (std::min)(static_cast<std::int64_t>(capacity_), static_cast<std::int64_t>(filled_) + ran));
    // Silence written extends the silence; anything else ends it. A block is
    // judged whole (`Slot::silent`), so a loud one counts for none of it.
    quiet_ = silentSource ? static_cast<std::int32_t>((std::min)(
                                static_cast<std::int64_t>(filled_),
                                static_cast<std::int64_t>(quiet_) + ran))
                          : 0;
    const Grow g = e.grow_;
    if (g == Grow::Priming || g == Grow::Ready || g == Grow::Fading)
        inFilled_ = static_cast<std::int32_t>((std::min)(static_cast<std::int64_t>(inCapacity_),
                                                         static_cast<std::int64_t>(inFilled_) + ran));
    // History advances on every slice. Commit tap and ring changes only
    // once the entire block has been processed.
    if (e.offset_ + ran < e.blockFrames_) return;
    if (g == Grow::Idle || g == Grow::Spent || g==Grow::Offered) {
        if (e.glide_) {
            // The delay the crossfade reached, which is the snapshot's: a
            // target the message thread moved since is the NEXT glide.
            delay_ = e.target_;
            settle();
        }
        return;
    }

    // A glide asked for while a ring grows waits for the swap: the old ring
    // is the one being read and it is on its way out.
    if (g == Grow::Priming || g==Grow::Ready) {
        // PRIMING ENDS ON A BLOCK BOUNDARY, not mid-call. Letting it end
        // mid-call means one call that is part prime and part crossfade, and
        // the bookkeeping for that is worth more than the one extra block it
        // saves.
        if (primeRemaining_ <= 0) {
            primeRemaining_ = 0;
            grow_.store(graphSequence_?Grow::Ready:Grow::Fading, std::memory_order_release);
        }
        return;
    }
    // Fading: the swap. A vector swap moves pointers -- no allocation, which
    // is what lets this happen on the audio thread at all. The old buffer
    // lands in the incoming slot and waits for `collectRing`; the audio
    // thread never deallocates. Both widths are swapped: the unused pair is
    // two empty vectors, and swapping them costs nothing.
    buf_.swap(incoming_);
    wbuf_.swap(wincoming_);
    std::swap(capacity_, inCapacity_);
    std::swap(ring_, inRing_);
    write_ = inWrite_;
    filled_ = inFilled_;
    if (quiet_ > filled_) quiet_ = filled_;   // the same writes, on a ring that holds less
    delay_ = targetDelay_;
    // `target_` is the message thread's: the offer set it to this delay, so
    // a glide pending from before the offer comes down here, and one asked
    // for during the grow (against the new ring) goes on from the next block.
    settle();
    grow_.store(Grow::Spent, std::memory_order_release);
}

template <typename T>
void DelayLine::processGrowing(std::vector<T>& buf, std::vector<T>& incoming,
                               std::int32_t channel, const T* src, T* dst,
                               std::int32_t frames, const Edge& e) noexcept {
    const Grow state = e.grow_;
    T* oldHist = buf.data() + static_cast<std::size_t>(channel) *
                              static_cast<std::size_t>(ring_);
    T* newHist = incoming.data() + static_cast<std::size_t>(channel) *
                                   static_cast<std::size_t>(inRing_);
    std::int32_t w = write_, nw = inWrite_;

    // BOTH RINGS ARE WRITTEN THROUGHOUT. The new one is accumulating the
    // history it will need; the old one is still the one being read, and will
    // be until the very last sample of the fade.
    if (state == Grow::Priming || state==Grow::Ready) {
        const std::int32_t d = delay_;
        for (std::int32_t i = 0; i < frames; ++i) {
            const T in = src[i];   // src == dst is legal: read before writing
            oldHist[w] = in;
            newHist[nw] = in;
            dst[i] = tapAt(oldHist, w, ring_, d);
            if (++w == ring_) w = 0;
            if (++nw == inRing_) nw = 0;
        }
        write_ = w;
        inWrite_ = nw;
        primeRemaining_ -= frames;
        if (primeRemaining_ < 0) primeRemaining_ = 0;
        return;
    }

    // Fading: the old tap and the new one are genuinely different samples --
    // that is what a latency change IS -- so this is a crossfade and not a
    // reconciliation. One block, same as ADR-0079's tap move, except the two
    // taps live in different rings.
    const std::int32_t dOld = delay_;
    const std::int32_t dNew = targetDelay_;
    const auto span = e.blockFrames_ > 0 ? e.blockFrames_ : frames;
    const T step = span > 0 ? T{1} / static_cast<T>(span) : T{0};
    for (std::int32_t i = 0; i < frames; ++i) {
        const T in = src[i];
        oldHist[w] = in;
        newHist[nw] = in;
        const T t = static_cast<T>(e.offset_ + i + 1) * step;
        const T a = tapAt(oldHist, w, ring_, dOld);
        const T b = tapAt(newHist, nw, inRing_, dNew);
        dst[i] = a + (b - a) * t;
        if (++w == ring_) w = 0;
        if (++nw == inRing_) nw = 0;
    }
    write_ = w;
    inWrite_ = nw;
}

template <typename T>
void DelayLine::run(const Edge& e, std::vector<T>& buf, std::vector<T>& incoming,
                    std::int32_t channel, const T* src, T* dst,
                    std::int32_t frames) noexcept {
    // Every channel starts from the edge's cursors. Only the ones this thread
    // owns in the edge's state are written back (see `Edge`).
    write_ = e.write_;
    ran_ = frames > 0 ? frames : 0;
    const Grow g = e.grow_;
    if (g == Grow::Priming || g == Grow::Ready || g == Grow::Fading) {
        inWrite_ = e.inWrite_;
        primeRemaining_ = e.primeRemaining_;
        processGrowing(buf, incoming, channel, src, dst, frames, e);
        return;
    }

    T* hist = buf.data() + static_cast<std::size_t>(channel) *
                           static_cast<std::size_t>(ring_);
    std::int32_t w = write_;

    const bool glide = e.glide_;
    const std::int32_t to = e.target_;

    if (!glide || to == delay_ || frames <= 0) {
        const std::int32_t d = delay_;
        for (std::int32_t i = 0; i < frames; ++i) {
            const T in = src[i];   // src == dst is legal, so read before writing
            hist[w] = in;
            dst[i] = tapAt(hist, w, ring_, d);
            if (++w == ring_) w = 0;
        }
        write_ = w;
        return;
    }

    // THE TAP MOVES, THE AUDIO IS RENDERED ONCE (ADR-0079).
    //
    // Both taps read the SAME history, which is the whole reason this works
    // and the reason a freshly published buffer cannot: a new ring holds
    // nothing, so fading into it is a fade to silence for `delay` samples,
    // not a transition between two alignments.
    //
    // A latency change IS a time shift, so the two taps genuinely differ and
    // no crossfade makes that inaudible. What it does buy is that the
    // difference arrives as a brief flange rather than as a click.
    const std::int32_t from = delay_;
    const auto span = e.blockFrames_ > 0 ? e.blockFrames_ : frames;
    const T step = T{1} / static_cast<T>(span);
    for (std::int32_t i = 0; i < frames; ++i) {
        const T in = src[i];
        hist[w] = in;
        const T t = static_cast<T>(e.offset_ + i + 1) * step;
        const T a = tapAt(hist, w, ring_, from);
        const T b = tapAt(hist, w, ring_, to);
        dst[i] = a + (b - a) * t;
        if (++w == ring_) w = 0;
    }
    write_ = w;
}

void DelayLine::process(const Edge& e, std::int32_t channel, const float* src, float* dst,
                        std::int32_t frames) noexcept {
    if (wide_ || ring_ <= 0 || channel < 0 || channel >= channels_) {
        if (src != dst)
            std::memcpy(dst, src, static_cast<std::size_t>(frames) * sizeof(float));
        return;
    }
    run(e, buf_, incoming_, channel, src, dst, frames);
}

void DelayLine::process(const Edge& e, std::int32_t channel, const double* src, double* dst,
                        std::int32_t frames) noexcept {
    if (!wide_ || ring_ <= 0 || channel < 0 || channel >= channels_) {
        if (src != dst)
            std::memcpy(dst, src, static_cast<std::size_t>(frames) * sizeof(double));
        return;
    }
    run(e, wbuf_, wincoming_, channel, src, dst, frames);
}

// One thread alone: the state as it stands, which is the cursors the caller
// restored.
void DelayLine::process(std::int32_t channel, const float* src, float* dst,
                        std::int32_t frames) noexcept {
    process(beginEdge(), channel, src, dst, frames);
}

void DelayLine::process(std::int32_t channel, const double* src, double* dst,
                        std::int32_t frames) noexcept {
    process(beginEdge(), channel, src, dst, frames);
}

namespace {
std::int32_t compensationSamples(std::int64_t samples) noexcept {
    return static_cast<std::int32_t>(std::clamp<std::int64_t>(samples, 0, Graph::kMaxCompensationSamples));
}

LatencyReport clampLatencyReport(LatencyReport report) noexcept {
    // Sends may advance a signal. Keep the sign, but flag a clipped report as inexact.
    constexpr auto bound = Graph::kMaxCompensationSamples;
    const auto samples = std::clamp(report.samples, -bound, bound);
    if (samples != report.samples) report.known = false;
    report.samples = samples;
    return report;
}
}  // namespace

void Graph::prepareLine(DelayLine& line, std::int32_t delaySamples) {
    const auto d = compensationSamples(delaySamples);
    // The ring is the delay PLUS the headroom, so a plugin that switches to
    // linear phase can move its tap without anyone allocating (ADR-0079).
    // Headroom 0 -- the default -- gives exactly today's behaviour and costs
    // exactly today's memory, so a project that never changes latency at
    // runtime pays nothing for the ability.
    //
    // An edge with no delay AND no headroom gets no ring at all. With headroom
    // it gets one, because an edge at zero today is the one most likely to
    // need a delay tomorrow: it is the direct path everything else is
    // compensated against.
    const auto cap = compensationSamples(static_cast<std::int64_t>(d) + latencyHeadroom_);
    line.prepare(channels_, cap, precision_ == Precision::Float64);
    line.setDelay(d);
}

namespace {

/// ADR-0203 d3: an edge from a feedback loop's reader or into its writer is
/// the loop's own, and its line never delays. (The reader's arrival and
/// latency are 0, so it never sets its junction's arrival either.)
bool loopEdge(const Node* from, const Node* to) noexcept {
    return (from != nullptr && from->closesFeedback()) || (to != nullptr && to->closesFeedback());
}

// With compensation off, a main input can sound before the last input
// arrives. Neither a sidechain nor a feedback edge sets the offline trim.
struct FirstArrival {
    std::optional<std::int64_t> earliest;
    void include(const Node* from, const Node* to, std::int32_t arrival, std::int32_t latency) noexcept {
        if (loopEdge(from, to)) return;
        const auto ready = static_cast<std::int64_t>(arrival) + latency;
        if (!earliest || ready < *earliest) earliest = ready;
    }
    std::int32_t samples() const noexcept {
        return static_cast<std::int32_t>((std::clamp)(earliest.value_or(0), std::int64_t{0},
            static_cast<std::int64_t>((std::numeric_limits<std::int32_t>::max)())));
    }
};

}  // namespace

void Graph::computeCompensation() {
    // SDK latency reads are owner-only. The initial plan, like a later retap,
    // uses a single declaration per node for timing and diagnostics.
    std::vector<LatencyReport> reports;
    reports.reserve(slots_.size());
    for (const auto& slot : slots_) reports.push_back(clampLatencyReport(slot.latencyReport()));
    // ADR-0058 decision 2. A node's input is whole only once the LATEST of its
    // feeds has arrived, so its arrival is the max over inputs of (that input's
    // arrival + that input's own latency). Every earlier feed is then delayed
    // to match, and that is the whole of phase alignment.
    //
    // Walking `order_` means every input's arrival is already final when it is
    // read. That is what the topological order is for, beyond scheduling.
    std::vector<std::int32_t> minArrival(slots_.size());
    for (NodeId id : order_) {
        Slot& s = slots_[static_cast<std::size_t>(id)];
        std::int64_t latest = 0;
        FirstArrival first;
        for (NodeId in : s.inputs) {
            const Slot& u = slots_[static_cast<std::size_t>(in)];
            const std::int64_t ready = static_cast<std::int64_t>(u.arrival) +
                reports[static_cast<std::size_t>(in)].samples;
            if (ready > latest) latest = ready;
            const auto i = static_cast<std::size_t>(in);
            first.include(u.node, s.node, minArrival[i], reports[i].samples);
        }
        minArrival[static_cast<std::size_t>(id)] = first.samples();
        // ADR-0058 decision 5: a sidechain is compensated WITH the rest, not
        // apart from it. A compressor whose key arrives early ducks early,
        // which is the same defect as a misaligned kick and harder to hear.
        for (NodeId in : s.sidechains) {
            const Slot& u = slots_[static_cast<std::size_t>(in)];
            const std::int64_t ready = static_cast<std::int64_t>(u.arrival) +
                reports[static_cast<std::size_t>(in)].samples;
            if (ready > latest) latest = ready;
        }
        s.arrival = compensationSamples(latest);
    }

    for (NodeId id : order_) {
        Slot& s = slots_[static_cast<std::size_t>(id)];
        const bool singleFeed = s.inputs.size() + s.sidechains.size() == 1;
        const auto fixedDirectFeed = [&](const Slot& feed) {
            // The arrival can move, but with one nonnegative fixed feed it
            // always matches this junction's arrival.
            return singleFeed && feed.fixedLatency && *feed.fixedLatency >= 0 && feed.arrival >= 0 &&
                   static_cast<std::int64_t>(feed.arrival) + *feed.fixedLatency == s.arrival;
        };
        s.inDelays.resize(s.inputs.size());
        if (s.hasBypass) prepareLine(s.dryDelay, reports[static_cast<std::size_t>(id)].samples);
        for (std::size_t k = 0; k < s.inputs.size(); ++k) {
            const Slot& u = slots_[static_cast<std::size_t>(s.inputs[k])];
            if (!delayCompensation_ || loopEdge(u.node, s.node) || fixedDirectFeed(u)) {
                s.inDelays[k].prepare(channels_, 0, precision_ == Precision::Float64);
                continue;
            }
            const std::int64_t ready = static_cast<std::int64_t>(u.arrival) +
                reports[static_cast<std::size_t>(s.inputs[k])].samples;
            const auto delay = compensationSamples(s.arrival - ready);
            prepareLine(s.inDelays[k], delay);
        }
        s.sideDelays.resize(s.sidechains.size());
        for (std::size_t k = 0; k < s.sidechains.size(); ++k) {
            const Slot& u = slots_[static_cast<std::size_t>(s.sidechains[k])];
            if (!delayCompensation_ || fixedDirectFeed(u)) {
                s.sideDelays[k].prepare(channels_, 0, precision_ == Precision::Float64);
                continue;
            }
            const std::int64_t ready = static_cast<std::int64_t>(u.arrival) +
                reports[static_cast<std::size_t>(s.sidechains[k])].samples;
            const auto delay = compensationSamples(s.arrival - ready);
            prepareLine(s.sideDelays[k], delay);
        }
    }

    // ADR-0123: the answers, kept for the audio thread. Asked here, on the
    // message thread, because a node may be a CLAP plugin whose latency
    // getter is main-thread only.
    if (slotLatency_.size() != slots_.size())
        slotLatency_ = std::vector<std::atomic<std::int32_t>>(slots_.size());
    if (slotArrival_.size() != slots_.size())
        slotArrival_ = std::vector<std::atomic<std::int32_t>>(slots_.size());
    if (slotMinArrival_.size() != slots_.size())
        slotMinArrival_ = std::vector<std::atomic<std::int32_t>>(slots_.size());
    if (slotLatencyKnown_.size() != slots_.size())
        slotLatencyKnown_ = std::vector<std::atomic<bool>>(slots_.size());
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        slotLatency_[i].store(reports[i].samples, std::memory_order_relaxed);
        slotArrival_[i].store(slots_[i].arrival, std::memory_order_relaxed);
        slotMinArrival_[i].store(minArrival[i], std::memory_order_relaxed);
        slotLatencyKnown_[i].store(reports[i].known, std::memory_order_relaxed);
    }
    const auto output = static_cast<std::size_t>(output_);
    const auto totalLatency = static_cast<std::int64_t>(slots_[output].arrival) + reports[output].samples;
    graphLatency_.store(compensationSamples(totalLatency), std::memory_order_release);
    preparePdcStorage();
}

void Graph::preparePdcStorage() {
    const auto n=slots_.size();pdcLines_.clear();
    for(const auto id:order_) {
        auto& s=slots_[static_cast<std::size_t>(id)];
        if(s.hasBypass)pdcLines_.push_back(&s.dryDelay);
        for(auto& d:s.inDelays)pdcLines_.push_back(&d);
        for(auto& d:s.sideDelays)pdcLines_.push_back(&d);
    }
    const auto declarations=2*n+pdcLines_.size();
    const auto minArrivals=declarations+n;
    const auto cells=minArrivals+n+1;
    pdcPending_=std::vector<std::atomic<std::int32_t>>(cells);
    pdcOwner_.resize(cells);pdcCandidate_.resize(cells);pdcScratch_.resize(cells);
    pdcActiveLatency_.resize(n);pdcActiveArrival_.resize(n);
    for(std::size_t i=0;i<n;++i) {
        pdcOwner_[i]=pdcActiveLatency_[i]=slotLatency_[i].load(std::memory_order_relaxed);
        pdcOwner_[n+i]=pdcActiveArrival_[i]=slotArrival_[i].load(std::memory_order_relaxed);
        pdcOwner_[declarations+i]=slotLatencyKnown_[i].load(std::memory_order_relaxed) ? 1 : 0;
        pdcOwner_[minArrivals+i]=slotMinArrival_[i].load(std::memory_order_relaxed);
    }
    for(std::size_t i=0;i<pdcLines_.size();++i)pdcOwner_[2*n+i]=pdcLines_[i]->delay();
    pdcOwner_.back()=graphLatency_.load(std::memory_order_relaxed);
    for(std::size_t i=0;i<cells;++i)pdcPending_[i].store(pdcOwner_[i],std::memory_order_relaxed);
    for(std::size_t i=0;i<pdcLines_.size();++i)pdcLines_[i]->manageGraph(&pdcSequence_,&pdcPending_[2*n+i]);
    pdcCandidate_=pdcOwner_;pdcApplied_=pdcCandidateVersion_=2;pdcPhysical_=0;
    pdcSequence_.store(2,std::memory_order_release);
}
bool Graph::computePdcOwner() noexcept {
    const auto n=slots_.size();
    // Main-thread-only SDK calls: one answer per node for the complete plan.
    const auto declarations = 2*n+pdcLines_.size();
    const auto minArrivals = declarations + n;
    for (std::size_t i = 0; i < n; ++i) {
        const auto report = clampLatencyReport(slots_[i].latencyReport());
        pdcOwner_[i] = report.samples;
        pdcOwner_[declarations+i] = report.known ? 1 : 0;
    }
    bool allFit = true;
    for (NodeId id : order_) {
        const auto idx = static_cast<std::size_t>(id);
        Slot& s = slots_[idx];
        std::int64_t latest = 0;
        FirstArrival first;
        for (NodeId in : s.inputs) {
            const auto i=static_cast<std::size_t>(in);
            const std::int64_t ready=static_cast<std::int64_t>(pdcOwner_[n+i])+pdcOwner_[i];
            if (ready > latest) latest = ready;
            first.include(slots_[i].node, s.node, pdcOwner_[minArrivals+i], pdcOwner_[i]);
        }
        for (NodeId in : s.sidechains) {
            const auto i=static_cast<std::size_t>(in);
            const std::int64_t ready=static_cast<std::int64_t>(pdcOwner_[n+i])+pdcOwner_[i];
            if (ready > latest) latest = ready;
        }
        s.arrival=pdcOwner_[n+idx]=compensationSamples(latest);
        pdcOwner_[minArrivals+idx]=first.samples();
    }
    std::size_t line=0;
    const auto target=[&](std::int64_t d64) {
        const auto d = compensationSamples(d64);
        pdcOwner_[2*n+line]=d;
        if(d>pdcLines_[line]->limit())allFit=false;
        ++line;
    };
    for (NodeId id : order_) {
        Slot& s = slots_[static_cast<std::size_t>(id)];
        if(s.hasBypass)target(pdcOwner_[static_cast<std::size_t>(id)]);
        for (std::size_t k = 0; k < s.inputs.size() && k < s.inDelays.size(); ++k) {
            const auto i=static_cast<std::size_t>(s.inputs[k]);const Slot& u=slots_[i];
            const std::int64_t ready=static_cast<std::int64_t>(pdcOwner_[n+i])+pdcOwner_[i];
            const std::int64_t d = !delayCompensation_ || loopEdge(u.node, s.node) ? 0
                                   : static_cast<std::int64_t>(s.arrival) - ready;
            target(d);
        }
        for (std::size_t k = 0; k < s.sidechains.size() && k < s.sideDelays.size(); ++k) {
            const auto i=static_cast<std::size_t>(s.sidechains[k]);
            const std::int64_t ready=static_cast<std::int64_t>(pdcOwner_[n+i])+pdcOwner_[i];
            const std::int64_t d = delayCompensation_ ? static_cast<std::int64_t>(s.arrival) - ready : 0;
            target(d);
        }
    }
    const auto output=static_cast<std::size_t>(output_);
    pdcOwner_.back()=compensationSamples(static_cast<std::int64_t>(pdcOwner_[n+output])+pdcOwner_[output]);
    return allFit;
}
void Graph::publishPdcOwner() noexcept {
    pdcSequence_.fetch_add(1,std::memory_order_acq_rel);
    // Release scalar stores pair with the reader's acquire fence. Seeing any
    // new cell makes the writer's odd sequence visible to the final check.
    for(std::size_t i=0;i<pdcOwner_.size();++i)pdcPending_[i].store(pdcOwner_[i],std::memory_order_release);
    pdcSequence_.fetch_add(1,std::memory_order_release);
}
bool Graph::retapLatency() noexcept {
    if(!prepared_)return false;
    const auto fit=computePdcOwner();publishPdcOwner();return fit;
}
void Graph::pinPhysicalPdc(std::uint64_t block) noexcept {
    if(!prepared_||(block&&block==pdcPhysical_))return;
    pdcPhysical_=block;
    const auto version=pdcSequence_.load(std::memory_order_acquire);
    if((version&1)||version==pdcApplied_)return;
    if(version!=pdcCandidateVersion_) {
        for(std::size_t i=0;i<pdcScratch_.size();++i)pdcScratch_[i]=pdcPending_[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if(pdcSequence_.load(std::memory_order_acquire)!=version)return; // bounded: keep the old complete plan
        pdcScratch_.swap(pdcCandidate_);pdcCandidateVersion_=version;
        glides_.fetch_add(1,std::memory_order_release);
    }
    const auto n=slots_.size();bool ready=true;
    for(std::size_t i=0;i<pdcLines_.size();++i) {
        auto& line=*pdcLines_[i];line.admitGraphResource();line.warmGraphTarget(pdcCandidate_[2*n+i]);
        if(!line.canApplyGraphTarget(pdcCandidate_[2*n+i]))ready=false;
    }
    if(!ready)return;
    appliedLatencySequence_.fetch_add(1, std::memory_order_acq_rel);
    for(std::size_t i=0;i<pdcLines_.size();++i)pdcLines_[i]->applyGraphTarget(pdcCandidate_[2*n+i]);
    const auto declarations = 2*n+pdcLines_.size();
    const auto minArrivals = declarations + n;
    for(std::size_t i=0;i<n;++i) {
        pdcActiveLatency_[i]=pdcCandidate_[i];pdcActiveArrival_[i]=pdcCandidate_[n+i];
        slotLatency_[i].store(pdcActiveLatency_[i],std::memory_order_release);
        slotArrival_[i].store(pdcActiveArrival_[i],std::memory_order_release);
        slotMinArrival_[i].store(pdcCandidate_[minArrivals+i],std::memory_order_release);
        slotLatencyKnown_[i].store(pdcCandidate_[declarations+i] != 0, std::memory_order_release);
    }
    graphLatency_.store(pdcCandidate_.back(),std::memory_order_release);
    appliedLatencySequence_.fetch_add(1, std::memory_order_release);
    pdcApplied_=pdcCandidateVersion_;
    glides_.fetch_add(1,std::memory_order_release);
}

std::size_t Graph::escalateLatency(Unresolved* left) {
    if (!prepared_) return 0;
    (void)computePdcOwner();publishPdcOwner();

    std::size_t grown = 0;
    Unresolved unresolved;
    // THE ALLOCATION IS HERE, on the message thread, and that is the whole
    // point of the split. The audio thread receives a ready-made buffer and
    // never does anything but write into it and swap a pointer.
    auto offer = [&](DelayLine& line, std::int32_t want) {
        // In this order: the audio thread swaps the capacity at the end of a
        // grow, so it is read only once no grow is in flight.
        if (line.growing()) {
            // An offer is already in flight. If it is for less than this edge
            // now needs, the edge is grown again once that ring is collected.
            if (want > line.limit()) ++unresolved.inFlight;
            return;
        }
        if (want <= line.capacity()) return;   // the tap move already handles it
        if (line.capacity() <= 0) {
            ++unresolved.ringless;             // refused: nothing would run it
            return;
        }

        // Headroom on top of the requirement, so a plugin that steps its
        // latency up repeatedly does not force a grow per step. Doubling is
        // the usual answer and is wrong here: a 2-sample edge growing to 4 is
        // a grow every time. The requirement plus the graph's headroom gives
        // the same slack the edge would have had if it had been built at this
        // size in the first place.
        const auto cap = compensationSamples(static_cast<std::int64_t>(want) + latencyHeadroom_);
        const std::size_t size =
            static_cast<std::size_t>(channels_) * static_cast<std::size_t>(cap + 1);
        // The ring at the line's own width (ADR-0207 d2).
        const bool taken = line.wide()
            ? line.offerRing(std::vector<double>(size, 0.0), cap, want)
            : line.offerRing(std::vector<float>(size, 0.0f), cap, want);
        if (taken) ++grown;
    };

    for(std::size_t i=0;i<pdcLines_.size();++i)offer(*pdcLines_[i],pdcOwner_[2*slots_.size()+i]);
    if (left != nullptr) *left = unresolved;
    return grown;
}

std::size_t Graph::collectRings() {
    std::size_t freed = 0;
    // The returned vector is destroyed here, on the message thread. That is
    // the deallocation the audio thread deliberately did not do.
    auto take = [&](DelayLine& line) {
        if (line.reclaim()) ++freed;
    };
    for (Slot& s : slots_) {
        if (s.hasBypass) take(s.dryDelay);
        for (DelayLine& d : s.inDelays) take(d);
        for (DelayLine& d : s.sideDelays) take(d);
    }
    return freed;
}

DelayLine* Graph::edgeLine(NodeId from, NodeId to, Bus bus) noexcept {
    if (to < 0 || to >= static_cast<NodeId>(slots_.size())) return nullptr;
    Slot& s = slots_[static_cast<std::size_t>(to)];
    auto& edges = (bus == Bus::Sidechain) ? s.sidechains : s.inputs;
    auto& lines = (bus == Bus::Sidechain) ? s.sideDelays : s.inDelays;
    for (std::size_t k = 0; k < edges.size() && k < lines.size(); ++k)
        if (edges[k] == from) return &lines[k];
    return nullptr;
}

std::size_t Graph::compensationBytes() const noexcept {
    std::size_t n = 0;
    for (const Slot& s : slots_) {
        if (s.hasBypass) n += s.dryDelay.bytes();
        for (const DelayLine& d : s.inDelays) n += d.bytes();
        for (const DelayLine& d : s.sideDelays) n += d.bytes();
    }
    return n;
}

std::size_t Graph::growingEdges() const noexcept {
    std::size_t n = 0;
    for (const Slot& s : slots_) {
        if (s.hasBypass && s.dryDelay.growing()) ++n;
        for (const DelayLine& d : s.inDelays) if (d.growing()) ++n;
        for (const DelayLine& d : s.sideDelays) if (d.growing()) ++n;
    }
    return n;
}

std::int32_t Graph::arrivalOf(NodeId id) const noexcept {
    if (id < 0 || id >= static_cast<NodeId>(slots_.size())) return -1;
    const auto i=static_cast<std::size_t>(id);
    return i<slotArrival_.size()?slotArrival_[i].load(std::memory_order_acquire):slots_[i].arrival;
}

std::int32_t Graph::compensationFor(NodeId from, NodeId to, Bus bus) const noexcept {
    if (to < 0 || to >= static_cast<NodeId>(slots_.size())) return -1;
    const Slot& s = slots_[static_cast<std::size_t>(to)];
    const auto& edges = (bus == Bus::Sidechain) ? s.sidechains : s.inputs;
    const auto& lines = (bus == Bus::Sidechain) ? s.sideDelays : s.inDelays;
    for (std::size_t k = 0; k < edges.size() && k < lines.size(); ++k)
        if (edges[k] == from) return lines[k].delay();
    return -1;
}

// ---------------------------------------------------------------------------
// prepare / release
// ---------------------------------------------------------------------------

void Graph::prepare(double sampleRate, std::int32_t maxFrames) {
    workers_.reset();workerRenders_.clear();levelWork_.clear();
    ok_ = false;
    prepared_ = false;
    renderedFrames_ = 0;
    error_.clear();
    stats_ = GraphStats{};

    if (maxFrames <= 0) { error_ = "maxFrames must be positive"; return; }
    if (slots_.empty()) { error_ = "the graph has no nodes"; return; }
    if (output_ < 0 || output_ >= static_cast<NodeId>(slots_.size())) {
        error_ = "no output node set";
        return;
    }
    if (!topoSort()) return;

    // Validate EVERY reused node before touching any node. In particular a
    // later incompatible device must not cause an earlier one to re-prepare.
    if (nodePreparePolicy_ == NodePreparePolicy::PreservePrepared) {
        for (const auto& slot : slots_) {
            if (slot.node == nullptr) continue;
            const auto& prepared = slot.node->preparation_;
            if (!prepared.known) continue;
            const auto handed = precision_ == Precision::Float64 && slot.node->processesDouble()
                ? Precision::Float64 : Precision::Float32;
            if (!prepared.ready || prepared.sampleRate != sampleRate ||
                prepared.maxFrames != maxFrames || prepared.channels != channels_ ||
                prepared.precision != precision_ || prepared.handed != handed ||
                prepared.shape != slot.node->preparationShapeEpoch()) {
                error_ = "a reused node is not prepared at the candidate format and shape";
                return;
            }
        }
    }

    sampleRate_ = sampleRate;
    hostedQuietHoldFrames_ = std::ceil(sampleRate * kHostedQuietHoldSeconds);
    maxFrames_ = maxFrames;
    controllerSources_.clear();
    controllerSources_.reserve(slots_.size());
    for (const auto &slot : slots_)
        if (slot.node) {
            const auto prefix = slot.node->controllerSourcePrefix();
            if (prefix)
                controllerSources_.push_back({prefix, slot.node});
        }
    std::sort(controllerSources_.begin(), controllerSources_.end(),
              [](const auto &left, const auto &right) { return left.first < right.first; });
    for (std::size_t i = 1; i < controllerSources_.size(); ++i)
        if (controllerSources_[i - 1].first == controllerSources_[i].first) {
            error_ = "duplicate controller source prefix";
            return;
        }

    // ADR-0042's floor, clamped by ADR-0054's bound. Clamped rather than
    // rejected: a caller asking for 128 at 48 kHz wants fewer segments, and
    // giving them 96 is closer to the request than refusing to run.
    const std::int32_t cap = maxFloorFor(sampleRate);
    if (floor_ > cap) floor_ = cap;
    if (floor_ < 1) floor_ = 1;

    if (eventCapacity_ <= 0)
        eventCapacity_ = deriveEventCapacity(sampleRate, maxFrames, maxPolyphony_);

    const auto ch = static_cast<std::size_t>(channels_);
    const auto fr = static_cast<std::size_t>(maxFrames);

    const bool wide = precision_ == Precision::Float64;
    // Establish worker resources before any borrowed device is prepared, so
    // driver initialization failure cannot reset the running graph's nodes.
    prepareRenderState(render_);
    if(requestedWorkers_>0 && maxFrames_>=parallelMinimumFrames_) {
        std::map<const void*,std::size_t> occurrences;
        for(const auto& slot:slots_)if(slot.node)++occurrences[slot.node->workerAffinity()];
        std::size_t widestParallel=0;levelWork_.resize(levels_.size());
        for(std::size_t index=0;index<levels_.size();++index) {
            auto& work=levelWork_[index];
            for(const auto id:levels_[index]) {
                auto* node=slots_[static_cast<std::size_t>(id)].node;
                if(node && occurrences[node->workerAffinity()]==1 && node->canProcessOnWorker())work.parallel.push_back(id);
                else work.serial.push_back(id);
            }
            widestParallel=(std::max)(widestParallel,work.parallel.size());
        }
        if(widestParallel>=parallelMinimumNodes_) {
            const auto count=(std::min)(static_cast<std::size_t>(requestedWorkers_),widestParallel-1);
            workerRenders_.resize(count);for(auto& state:workerRenders_)prepareRenderState(state);
            try{workers_=std::make_unique<RenderWorkers>(count,workerInitializer_,workerInitializationContext_);}
            catch(const std::exception& exception){workerRenders_.clear();error_=std::string("render worker setup: ")+exception.what();return;}
        }
    }
    bypassNodes_.clear();
    eventNodes_.clear();
    for (auto& s : slots_) {
        if(s.node)eventNodes_.emplace_back(s.node,static_cast<NodeId>(&s-slots_.data()));
        // A persistent device can be rebound while this graph is rendering.
        // The pointer and lifetime belong to the prepared graph generation;
        // no shared_ptr operation or live binding read occurs on the callback.
        s.pendingSources.clear();
        if (!s.explicitEventSource && s.node != nullptr)
            s.eventSource = {s.node->eventSource(), s.node->eventSourceLifetime()};
        s.hasBypass = s.node != nullptr && s.node->hasBypass();
        s.bypassStateBlock = 0;
        s.bypassTransitionBlock = 0;
        s.serviceBypassTransition = false;
        if (s.hasBypass)
            bypassNodes_.emplace_back(s.node, static_cast<NodeId>(&s - slots_.data()));
        // ADR-0207 d2. At 64 every slot's output is double; a node that does
        // not process double keeps a float buffer of its own as well, the
        // one it writes, so its view of its output is exactly what it is at 32.
        s.doubles = wide && s.node != nullptr && s.node->processesDouble();
        if (wide) {
            s.wideAudio.assign(ch * fr, 0.0);
            s.widePtrs.resize(ch);
            for (std::size_t c = 0; c < ch; ++c) s.widePtrs[c] = s.wideAudio.data() + c * fr;
        } else {
            std::vector<double>().swap(s.wideAudio);
            s.widePtrs.clear();
        }
        if (s.doubles) std::vector<float>().swap(s.audio);
        else s.audio.assign(ch * fr, 0.0f);
        s.chanPtrs.resize(ch);
        for (std::size_t c = 0; c < ch; ++c)
            s.chanPtrs[c] = s.doubles ? nullptr : s.audio.data() + c * fr;
        s.eventStore.assign(static_cast<std::size_t>(eventCapacity_), Event{});
        s.events = EventList(s.eventStore.data(), eventCapacity_);
        s.producers.clear();
        if (s.node && s.node->noteOwner_) {
            s.outputStore.resize(s.eventStore.size());
            s.output = {EventList(s.outputStore.data(), eventCapacity_), s.node->noteOwner_};
        }
        s.eventOrigins.assign(static_cast<std::size_t>(eventCapacity_),nullptr);
        // Same capacity as the live list. A deferred event is one that WOULD
        // have been in the list if its delay had been shorter, so the two
        // share one budget rather than one being an afterthought.
        s.pending.assign(static_cast<std::size_t>(eventCapacity_), Slot::Pending{});
        s.pendingCount = 0;
        // ARMED FROM THE DECLARATION, not zero. Starting at zero suspends a
        // kInfiniteTail node on its very first block -- the one thing ADR-0043
        // says must never happen -- because the counter has expired before
        // anything has had a chance to arm it. It cost a generator that never
        // ran and four tests that looked like fixture errors.
        const std::int64_t t = s.node != nullptr ? s.node->tailSamples() : 0;
        s.tailRemaining = (t == kInfiniteTail) ? 0 : t;
        s.measuredTail = s.node != nullptr && s.node->needsMeasuredTail();
        s.quietOutputFrames = 0;
        s.processWakeRevision = 0;
        s.transportWakeRevision = 0;
        s.transportPlaying = false;
        s.silent = true;
        s.hadRawNotePath = true;
        s.zeroed = true;                 // `assign` above filled it with zeros
        s.dozeGlides = kLinesUnchecked;
        if (s.node != nullptr) {
            auto& prepared = s.node->preparation_;
            if (nodePreparePolicy_ != NodePreparePolicy::PreservePrepared || !prepared.known) {
                ++prepared.revision;
                prepared.known = true;
                prepared.ready = false;
                const auto handed = s.doubles ? Precision::Float64 : Precision::Float32;
                s.node->willBeHanded(handed);
                s.node->prepare(sampleRate, maxFrames);
                prepared.sampleRate = sampleRate;
                prepared.maxFrames = maxFrames;
                prepared.channels = channels_;
                prepared.precision = precision_;
                prepared.handed = handed;
                prepared.shape = s.node->preparationShapeEpoch();
                prepared.ready = true;
            }
        }
    }
    for (auto& slot : slots_) {
        if (slot.node == nullptr) continue;
        slot.preparationRevision = slot.node->preparation_.revision;
        if (slot.measuredTail) slot.processingRevision = slot.node->processingRevision();
    }

    std::sort(bypassNodes_.begin(), bypassNodes_.end(), [](const auto& a, const auto& b) {
        return std::less<Node*>{}(a.first, b.first);
    });
    std::sort(eventNodes_.begin(),eventNodes_.end(),[](const auto& a,const auto& b){return std::less<Node*>{}(a.first,b.first);});
    afterEffects_.assign(levels_.size(), {});
    for(const auto id:order_) {
        auto& slot=slots_[static_cast<std::size_t>(id)];
        slot.deliversNoteStream=slot.node &&
            (id==output_ || slot.node->eventFlow()==EventFlow::Consume);
        for(const auto input:slot.inputs) {
            const auto& source=slots_[static_cast<std::size_t>(input)];
            if(source.node && source.node->eventFlow()==EventFlow::Through) {
                slot.pendingSources.insert(slot.pendingSources.end(),source.pendingSources.begin(),source.pendingSources.end());
                if (source.output.owner) slot.producers.push_back(input);
                slot.producers.insert(slot.producers.end(), source.producers.begin(), source.producers.end());
            }
        }
        if (!slot.producers.empty()) {
            std::sort(slot.producers.begin(), slot.producers.end());
            slot.producers.erase(std::unique(slot.producers.begin(), slot.producers.end()), slot.producers.end());
            // A generated release has no clip source to resend it on overflow.
            slot.pending.resize(slot.pending.size() + HeldNotes::kCapacity);
            afterEffects_[static_cast<std::size_t>(slot.level)].push_back(id);
        }
        if(slot.node && slot.node->retainsQueuedSourceEvents())slot.pendingSources.push_back(slot.node);
        std::sort(slot.pendingSources.begin(),slot.pendingSources.end(),std::less<Node*>{});
        slot.pendingSources.erase(std::unique(slot.pendingSources.begin(),slot.pendingSources.end()),slot.pendingSources.end());
    }
    // A delayed dead-end Stop branch cannot postpone another branch's release.
    // Build reachability on the owner; the callback only scans bounded queues.
    for(std::size_t i=order_.size();i>0;--i) {
        const auto& slot=slots_[static_cast<std::size_t>(order_[i-1])];
        if(!slot.deliversNoteStream)continue;
        for(const auto input:slot.inputs) {
            auto& upstream=slots_[static_cast<std::size_t>(input)];
            if(upstream.node && upstream.node->eventFlow()==EventFlow::Through)
                upstream.deliversNoteStream=true;
        }
    }

    // One extra split beyond the maximum distinct frame count.
    splits_.assign(fr + 2, 0);
    frameMark_.assign(fr, 0);
    noteReachMark_.assign(slots_.size(), 0);
    noteReachStack_.assign(slots_.size(), kInvalidNode);
    noteReachGen_ = 0;
    now_ = 0;

    // ADR-0058 decisions 2-5, after the buffers exist: a delay line is a
    // buffer too, and `process` may not allocate.
    computeCompensation();


    ok_ = true;
    timingTracks_.clear();
    timingDevices_.clear();
    for (auto& slot : slots_) {
        if (!slot.track) continue;
        timingTracks_.push_back({*slot.track});
        slot.timingDevice = std::numeric_limits<std::size_t>::max();
        if (slot.node->processingDeviceId_) {
            slot.timingDevice = timingDevices_.size();
            timingDevices_.push_back({*slot.track, slot.node->processingDeviceId_});
        }
    }
    std::ranges::sort(timingTracks_, {}, &TrackProcessingTime::track);
    const auto duplicates = std::ranges::unique(timingTracks_, {}, &TrackProcessingTime::track);
    timingTracks_.erase(duplicates.begin(), duplicates.end());
    for (auto& slot : slots_)
        if (slot.track)
            slot.timingTrack = static_cast<std::size_t>(std::ranges::lower_bound(timingTracks_, *slot.track,
                {}, &TrackProcessingTime::track) - timingTracks_.begin());
    publishedTiming_ = std::make_unique<std::atomic<std::uint64_t>[]>(2 * timingTracks_.size() + timingDevices_.size());
    publishedBlock_.store(0);
    totalFrames_.store(0);
    timingClock_ = nullptr;
    prepared_ = true;
}

void Graph::prepareRenderState(RenderState& r) {
    const auto ch=static_cast<std::size_t>(channels_);
    const auto fr=static_cast<std::size_t>(maxFrames_);
    const bool wide=precision_==Precision::Float64;
    r.mixBuf_.assign(ch * fr, 0.0f);
    r.mixPtrs_.resize(ch);
    for (std::size_t c = 0; c < ch; ++c) r.mixPtrs_[c] = r.mixBuf_.data() + c * fr;
    r.sideBuf_.assign(ch * fr, 0.0f);
    r.sidePtrs_.resize(ch);
    for (std::size_t c = 0; c < ch; ++c) r.sidePtrs_[c] = r.sideBuf_.data() + c * fr;
    r.mixWide_.assign(ch * fr, 0.0);
    r.mixWidePtrs_.resize(ch);
    for (std::size_t c = 0; c < ch; ++c) r.mixWidePtrs_[c] = r.mixWide_.data() + c * fr;
    r.sideWide_.assign(ch * fr, 0.0);
    r.sideWidePtrs_.resize(ch);
    for (std::size_t c = 0; c < ch; ++c) r.sideWidePtrs_[c] = r.sideWide_.data() + c * fr;

    r.delayScratch_.assign(fr, 0.0f);
    if (wide) r.delayScratch64_.assign(fr, 0.0);
    else std::vector<double>().swap(r.delayScratch64_);
    std::size_t widest = 0;
    for (const Slot& s : slots_)
        widest = (std::max)(widest, (std::max)(s.inputs.size(), s.sidechains.size()));
    r.inputStates_.assign(widest, InputState::Active);
    r.stats=GraphStats{};
}
void Graph::collectRenderStats(const RenderState& r) noexcept {
    stats_.nodeCalls+=r.stats.nodeCalls;
    stats_.nodesSuspended+=r.stats.nodesSuspended;
    stats_.suspendClears+=r.stats.suspendClears;
    stats_.inputsSkipped+=r.stats.inputsSkipped;
    stats_.wideMixes+=r.stats.wideMixes;
    stats_.workerNodeBlocks+=r.stats.workerNodeBlocks;
}

void Graph::release() {
    workers_.reset();workerRenders_.clear();levelWork_.clear();
    for (auto& s : slots_)
        if (s.node != nullptr) {
            ++s.node->preparation_.revision;
            s.node->preparation_.ready = false;
            s.node->release();
            s.node->heldNotes().clear();
        }
    prepared_ = false;
    ok_ = false;
}

std::int32_t Graph::adoptBypassHistory(const Graph& old) noexcept {
    // A released graph or changed rate does not carry the same time base.
    if (!old.ok_ || sampleRate_ != old.sampleRate_) return 0;
    std::size_t i = 0, j = 0;
    std::int32_t carried = 0;
    while (i < bypassNodes_.size() && j < old.bypassNodes_.size()) {
        const auto& a = bypassNodes_[i];
        const auto& b = old.bypassNodes_[j];
        if (std::less<Node*>{}(a.first, b.first)) { ++i; continue; }
        if (std::less<Node*>{}(b.first, a.first)) { ++j; continue; }
        auto& dst = slots_[static_cast<std::size_t>(a.second)];
        const auto& src = old.slots_[static_cast<std::size_t>(b.second)];
        if (dst.dryDelay.adoptHistory(src.dryDelay)) ++carried;
        dst.dozeGlides = kLinesUnchecked;
        ++i;
        ++j;
    }
    return carried;
}

std::int32_t Graph::adoptNodeHistory(const Graph& old) noexcept {
    if(!old.ok_ || sampleRate_!=old.sampleRate_)return 0;
    const bool sameFormat = precision_ == old.precision_ && channels_ == old.channels_ && maxFrames_ == old.maxFrames_;
    std::int32_t carried=0;
    const auto unownedRelease = [](const Event& e) noexcept {
        return e.type == EventType::NoteOff &&
               ((e.paramId != 0u && (e.paramId & 0x80000000u) == 0u) ||
                (e.noteId & kLiveNoteIdPrefix) != 0u);
    };
    const auto pushRelease = [&](Slot& dst, std::int64_t due, const Event& e) noexcept -> bool {
        // releaseMissing already releases an instrument at frame zero if
        // the route went away, even when the last producer disappeared.
        if (e.paramId && std::none_of(dst.producers.begin(), dst.producers.end(), [&](NodeId id) {
                return slots_[static_cast<std::size_t>(id)].output.owner == (e.paramId & 0x7fffffffu);
            })) return false;
        for (std::int32_t k = 0; k < dst.pendingCount; ++k) {
            const auto& existing = dst.pending[static_cast<std::size_t>(k)].e;
            if (existing.type == EventType::NoteOff && existing.noteId == e.noteId &&
                existing.paramId == e.paramId &&
                (e.noteId != 0 || (existing.dim == e.dim && existing.channel == e.channel)))
                return true;
        }
        if (static_cast<std::size_t>(dst.pendingCount) >= dst.pending.size()) return false;
        dst.pending[static_cast<std::size_t>(dst.pendingCount++)] = {due, e, nullptr};
        ++carried;
        return true;
    };
    const auto uniqueSlotFor = [](const std::vector<std::pair<Node*, NodeId>>& nodes,
                                  Node* target) noexcept -> NodeId {
        if (!target) return kInvalidNode;
        const auto it = std::lower_bound(nodes.begin(), nodes.end(), target,
            [](const auto& item, Node* key) noexcept { return std::less<Node*>{}(item.first, key); });
        if (it == nodes.end() || it->first != target) return kInvalidNode;
        if (it + 1 != nodes.end() && (it + 1)->first == target) return kInvalidNode;
        return it->second;
    };
    const auto rehomeRelease = [&](const Event& e, std::int64_t remaining) noexcept {
        for (const NodeId dstId : order_) {
            auto& dst = slots_[static_cast<std::size_t>(dstId)];
            if (!dst.node || !dst.node->heldNotes().holds(e)) continue;
            const NodeId oldDstId = uniqueSlotFor(old.eventNodes_, dst.node);
            const bool sameArrival = oldDstId != kInvalidNode &&
                pdcActiveArrival_[static_cast<std::size_t>(dstId)] ==
                    old.pdcActiveArrival_[static_cast<std::size_t>(oldDstId)];
            (void)pushRelease(dst, sameArrival ? now_ + remaining : now_, e);
        }
    };
    std::size_t i=0,j=0;
    while(i<eventNodes_.size() && j<old.eventNodes_.size()) {
        const auto& a=eventNodes_[i];const auto& b=old.eventNodes_[j];
        if(std::less<Node*>{}(a.first,b.first)){++i;continue;}
        if(std::less<Node*>{}(b.first,a.first)){++j;continue;}
        auto nextI=i+1,nextJ=j+1;
        while(nextI<eventNodes_.size() && eventNodes_[nextI].first==a.first)++nextI;
        while(nextJ<old.eventNodes_.size() && old.eventNodes_[nextJ].first==b.first)++nextJ;
        if(nextI==i+1 && nextJ==j+1) {
            auto& dst=slots_[static_cast<std::size_t>(a.second)];
            const auto& src=old.slots_[static_cast<std::size_t>(b.second)];
            const bool sameProcessor = dst.processingRevision != 0
                ? dst.processingRevision == src.processingRevision
                : dst.preparationRevision == src.preparationRevision;
            if (sameFormat && sameProcessor && dst.measuredTail && src.measuredTail && src.zeroed &&
                static_cast<double>(src.quietOutputFrames) >= hostedQuietHoldFrames_) {
                // New inputs, events or a later wake revision still run the
                // first block. Only an already sleeping processor carries over.
                dst.quietOutputFrames = src.quietOutputFrames;
                dst.processWakeRevision = src.processWakeRevision;
                dst.transportWakeRevision = src.transportWakeRevision;
                dst.transportPlaying = src.transportPlaying;
            }
            const auto arrival=pdcActiveArrival_[static_cast<std::size_t>(a.second)];
            const auto oldArrival=old.pdcActiveArrival_[static_cast<std::size_t>(b.second)];
            const bool keepsOwnReleases = dst.track == src.track && dst.node->eventFlow() == EventFlow::Consume;
            for(std::int32_t n=0;n<src.pendingCount;++n) {
                const auto& pending=src.pending[static_cast<std::size_t>(n)];
                const auto remaining=pending.due-old.now_;
                if(remaining<0 || remaining>std::numeric_limits<std::int64_t>::max()-now_)continue;
                if(arrival==oldArrival && static_cast<std::size_t>(dst.pendingCount)<dst.pending.size()) {
                    Node* owner=nullptr;
                    for(std::size_t source=0;source<dst.pendingSources.size();++source) {
                        auto* candidate=dst.pendingSources[source];
                        if(candidate->canRetainPendingEvent(pending.e)) {
                            // Ambiguous identities cannot transfer another source's event.
                            if(owner){owner=nullptr;break;}
                            owner=candidate;
                        }
                    }
                    if(owner) {
                        dst.pending[static_cast<std::size_t>(dst.pendingCount++)]={now_+remaining,pending.e,owner};
                        owner->pendingEventRetained(pending.e);++carried;
                        continue;
                    }
                }
                // Producer and live note-offs have no retaining clip source; keep
                // them alive across rebuilds so surviving instruments do not hang.
                // Passthrough nodes can be reordered past the instrument or into
                // another chain on the same track, so rehome their releases directly
                // to any surviving holder.
                if(unownedRelease(pending.e)) {
                    const std::int64_t due = arrival == oldArrival ? now_ + remaining : now_;
                    if (!keepsOwnReleases || !pushRelease(dst, due, pending.e))
                        rehomeRelease(pending.e, remaining);
                }
            }
        }
        i=nextI;j=nextJ;
    }
    // Transient or removed nodes (such as rebuilt track-head MixNodes) are not
    // uniquely matched above. Rehome their pending producer/live releases to any
    // surviving consumer still holding the note.
    for (const auto& src : old.slots_) {
        if (src.pendingCount <= 0) continue;
        if (uniqueSlotFor(eventNodes_, src.node) != kInvalidNode &&
            uniqueSlotFor(old.eventNodes_, src.node) != kInvalidNode)
            continue;
        for (std::int32_t n = 0; n < src.pendingCount; ++n) {
            const auto& pending = src.pending[static_cast<std::size_t>(n)];
            if (!unownedRelease(pending.e)) continue;
            const auto remaining = pending.due - old.now_;
            if (remaining < 0 || remaining > std::numeric_limits<std::int64_t>::max() - now_) continue;
            rehomeRelease(pending.e, remaining);
        }
    }
    return carried;
}

std::int32_t Graph::releaseArrivedNotes(const Graph& old) noexcept {
    // A retained instrument comes back by Undo as it was, held notes and all,
    // and a moved one keeps them. The source that started them has been
    // answered by another node, or plays on another track, so no off is coming.
    std::int32_t released = 0;
    std::size_t j = 0;
    for (const auto& [node, id] : eventNodes_) {
        while (j < old.eventNodes_.size() && std::less<Node*>{}(old.eventNodes_[j].first, node)) ++j;
        if (!node->heldNotes().any()) continue;
        auto& slot = slots_[static_cast<std::size_t>(id)];
        const bool consume = node->eventFlow() == EventFlow::Consume;
        if (!consume && !slot.output.owner) continue;
        bool stayed = false;
        bool hadRaw = false;
        for (auto k = j; k < old.eventNodes_.size() && old.eventNodes_[k].first == node; ++k) {
            const auto& oldSlot = old.slots_[static_cast<std::size_t>(old.eventNodes_[k].second)];
            if (oldSlot.track == slot.track) {
                stayed = true;
                hadRaw = hadRaw || oldSlot.hadRawNotePath;
            }
        }
        if (!stayed) {
            if (consume) {
                slot.releaseHeld = true;
                ++released;
            }
        } else {
            slot.hadRawNotePath = hadRaw;
        }
    }
    return released;
}

// ---------------------------------------------------------------------------
// process
// ---------------------------------------------------------------------------

bool Graph::idle(const Slot& src, const DelayLine& delay) noexcept {
    return src.zeroed && !delay.busy() && delay.delay() == 0;
}

template <typename T>
T* const* Graph::outputOf(const Slot& s) noexcept {
    if constexpr (std::is_same_v<T, float>) return s.chanPtrs.data();
    else return s.widePtrs.data();
}

template <typename T>
T* Graph::scratch(RenderState& r) noexcept {
    if constexpr (std::is_same_v<T, float>) return r.delayScratch_.data();
    else return r.delayScratch64_.data();
}

template <typename Src, typename Acc>
void Graph::accumulate(RenderState& r, std::vector<Acc*>& dst, const Slot& src, DelayLine& delay,
                       std::int32_t begin, std::int32_t frames, bool first,
                       InputState state) noexcept {
    const auto ch = static_cast<std::size_t>(channels_);
    Src* const* from = outputOf<Src>(src);
    const auto n = static_cast<std::size_t>(frames);

    // A SLEEPING SOURCE IS NOT READ. `zeroed` says its whole buffer holds
    // +0.0f (set only by the suspension clear, dropped the moment it
    // processes), and this edge has nothing in flight, so reading it is 2 MB
    // of zeros per block for 63 sleeping tracks -- the residual left after
    // #60. This is the "active inputs" list, derived rather than kept: the
    // source ran before this consumer in topological order on this same
    // thread, so the flag is current, and no signalling, no second list and
    // no lock can be more right than reading it. The caller takes that reading
    // once (`inputState`): the edge's half of it is the
    // message thread's to move.
    //
    // Bytes: `first` writes the zeros it would have copied, identical. A
    // later input's add of +0.0f is skipped, which differs from the sum in
    // exactly one case -- a -0.0f already in the mix stays -0.0f instead of
    // becoming +0.0f -- and testMixSkipsSleepingSources pins that so it is a
    // fact rather than a surprise. A source that is silent but NOT zeroed (a
    // generator emitting -0.0f, a node whose block was all zero but never
    // slept) is read as before.
    if (state != InputState::Active) {
        // All-bits-zero is +0.0 in both widths.
        if (first)
            for (std::size_t c = 0; c < ch; ++c)
                std::memset(dst[c] + begin, 0, n * sizeof(Acc));
        if (state == InputState::Excluded && (delay.busy() || delay.delay() != 0)) {
            // Resampling can end in the next slice. Keep the delay and any
            // retap moving while discarding this route's output.
            const auto edge = delay.beginSegment(begin, r.blockFrames);
            for (std::size_t c = 0; c < ch; ++c)
                delay.process(edge, static_cast<std::int32_t>(c), from[c] + begin, scratch<Src>(r), frames);
            delay.endEdge(edge, src.silent);
        } else {
            delay.forget(); // its ring went unwritten
        }
        ++r.stats.inputsSkipped;
        return;
    }

    // Zero compensation is the common case and must cost nothing: most edges in
    // most projects join paths of equal latency, and this is the path they take.
    //
    // A PENDING GLIDE DISQUALIFIES IT. An edge at zero that has been asked to
    // move to 128 is exactly the case this fast path would swallow: it would
    // memcpy, return, and leave the glide pending forever (ADR-0079).
    if (!delay.busy() && delay.delay() == 0) {
        // The ring is not written, so it no longer holds this edge's
        // history: a glide away from zero waits until it does (`forget`).
        delay.forget();
        for (std::size_t c = 0; c < ch; ++c) {
            const Src* s = from[c] + begin;
            Acc* d = dst[c] + begin;
            if (first) {
                if constexpr (std::is_same_v<Src, Acc>) {
                    std::memcpy(d, s, n * sizeof(Acc));
                } else {
                    for (std::size_t i = 0; i < n; ++i) d[i] = s[i];
                }
            } else {
                for (std::size_t i = 0; i < n; ++i) d[i] += s[i];
            }
        }
        return;
    }

    // One write cursor is shared across the channels of an edge, so every
    // channel must start from the same position and only the last may leave it
    // advanced. Each channel owns its own history region, and the cursor is the
    // only thing that says where in that region it stopped.
    //
    // Getting this wrong does NOT pull the channels apart -- every channel
    // drifts by the same (channels - 1) * frames, so left still matches right
    // exactly, which is why a stereo comparison cannot see it. What it does is
    // make the compensation the wrong LENGTH on every block after the first:
    // the ring is self-consistent within a call, so a single-block test is also
    // blind to it. It takes two blocks and a delay that does not divide the
    // block size. See testPhaseAlignment.
    //
    // ONE SNAPSHOT for the whole edge, cursors and state together: the message
    // thread grows this line while it plays, and a round trip of cursors it
    // does not own here would overwrite an offer (`DelayLine::Edge`).
    const DelayLine::Edge edge = delay.beginSegment(begin, r.blockFrames);
    for (std::size_t c = 0; c < ch; ++c) {
        const Src* s = from[c] + begin;
        Acc* d = dst[c] + begin;
        if constexpr (std::is_same_v<Src, Acc>) {
            if (first) {
                delay.process(edge, static_cast<std::int32_t>(c), s, d, frames);
                continue;
            }
        }
        // Through scratch, then summed. `process` WRITES its output; used
        // directly on a second input it would clobber the first rather than
        // add to it, and the first input would vanish silently. The delay
        // line holds the sources' width, which is exact: it moves samples,
        // it does not add them.
        Src* tmp = scratch<Src>(r);
        std::memcpy(tmp, s, n * sizeof(Src));
        delay.process(edge, static_cast<std::int32_t>(c), tmp, tmp, frames);
        if (first) {
            for (std::size_t i = 0; i < n; ++i) d[i] = tmp[i];
        } else {
            for (std::size_t i = 0; i < n; ++i) d[i] += tmp[i];
        }
    }
    // ONCE PER EDGE, after every channel -- the same rule as the cursor, and
    // for the same reason: the glide state is shared across the channels of
    // one edge. Ending it inside the loop would crossfade the left channel and
    // hard-switch the right.
    delay.endEdge(edge, src.silent);
}

Graph::InputState Graph::inputState(const Slot& source, const DelayLine& delay,
                                    const std::vector<std::int64_t>& trackIds, std::size_t edge) const noexcept {
    if (!excludedTracks_.empty() && !trackIds.empty() &&
        std::binary_search(excludedTracks_.begin(), excludedTracks_.end(), trackIds[edge]))
        return InputState::Excluded;
    return idle(source, delay) ? InputState::Asleep : InputState::Active;
}

bool Graph::mix(RenderState& r, const std::vector<NodeId>& inputs, std::vector<DelayLine>& delays,
                const std::vector<std::int64_t>& trackIds,
                std::vector<float*>& dst, std::vector<double*>& wide,
                std::int32_t begin, std::int32_t frames) noexcept {
    if (inputs.empty()) return false;

    // ADR-0207 d2, Live's scheme: 32-bit processing, 64-bit summing at every
    // mix point. In float every partial sum past the first rounds to 24 bits,
    // so an input and its inverted copy arriving in different places in the
    // order leave a residue that is not in either; in double a sum of float
    // samples is exact for any count a project holds, and the one rounding
    // is the conversion at the end.
    //
    // ONE LIVE INPUT IS NOT A SUM. With at most one input able to add
    // anything, the others being asleep with nothing in flight, the result
    // is that input's samples, and the float path below produces exactly
    // the bytes the double path would (zeros add exactly in both widths, and
    // IEEE signs zeros the same in both). So the 63-sleeping-tracks project
    // ADR-0102 d5 measured keeps its cost, and nothing changes for a chain.
    //
    // EACH INPUT IS JUDGED ONCE. `idle` reads the edge's `busy()`, which the
    // message thread moves (an offer, a collection), so judging an input
    // twice can count it live and then find it idle: with every input so
    // found, the scan for the last one below ran off the front of the list.
    std::size_t live = 0;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        const auto state = inputState(slots_[static_cast<std::size_t>(inputs[k])], delays[k], trackIds, k);
        r.inputStates_[k] = state;
        if (state == InputState::Active) ++live;
    }

    if (live < 2) {
        for (std::size_t k = 0; k < inputs.size(); ++k)
            accumulate<float, float>(r, dst, slots_[static_cast<std::size_t>(inputs[k])], delays[k],
                                     begin, frames, k == 0, r.inputStates_[k]);
        return true;
    }

    // In the consumer's fixed input order, as before: ADR-0056's
    // order-independence across a level is about WHICH node runs first,
    // never about the order a sum is taken in, and double does not change it.
    //
    // The LAST input that adds anything is added and converted in one pass,
    // straight into the float buffer the node reads: a separate conversion
    // pass over the accumulator was a fifth of a cheap project's callback.
    // Two live inputs mean it is never the first. Idle inputs after it add
    // nothing and are only counted as skipped.
    std::size_t last = inputs.size() - 1;
    while (r.inputStates_[last] != InputState::Active) --last;   // two are live: it stops at one of them
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        const Slot& src = slots_[static_cast<std::size_t>(inputs[k])];
        if (k == last) accumulateLast(r, dst, wide, src, delays[k], begin, frames);
        else accumulate<float, double>(r, wide, src, delays[k], begin, frames, k == 0,
                                       r.inputStates_[k]);
    }
    ++r.stats.wideMixes;
    return true;
}

void Graph::accumulateLast(RenderState& r, std::vector<float*>& dst, const std::vector<double*>& wide,
                           const Slot& src, DelayLine& delay, std::int32_t begin,
                           std::int32_t frames) noexcept {
    const auto ch = static_cast<std::size_t>(channels_);
    const auto n = static_cast<std::size_t>(frames);
    if (!delay.busy() && delay.delay() == 0) {
        delay.forget();   // as in `accumulate`
        for (std::size_t c = 0; c < ch; ++c) {
            const float* s = src.chanPtrs[c] + begin;
            const double* w = wide[c] + begin;
            float* d = dst[c] + begin;
            for (std::size_t i = 0; i < n; ++i) d[i] = static_cast<float>(w[i] + s[i]);
        }
        return;
    }
    // Compensated: the same one snapshot per edge as `accumulate`.
    const DelayLine::Edge edge = delay.beginSegment(begin, r.blockFrames);
    for (std::size_t c = 0; c < ch; ++c) {
        float* tmp = r.delayScratch_.data();
        std::memcpy(tmp, src.chanPtrs[c] + begin, n * sizeof(float));
        delay.process(edge, static_cast<std::int32_t>(c), tmp, tmp, frames);
        const double* w = wide[c] + begin;
        float* d = dst[c] + begin;
        for (std::size_t i = 0; i < n; ++i) d[i] = static_cast<float>(w[i] + tmp[i]);
    }
    delay.endEdge(edge, src.silent);
}

bool Graph::mixWide(RenderState& r, const std::vector<NodeId>& inputs, std::vector<DelayLine>& delays,
                    const std::vector<std::int64_t>& trackIds,
                    std::vector<double*>& wide, std::int32_t begin, std::int32_t frames) noexcept {
    if (inputs.empty()) return false;
    // At 64 the sources are double already, so even one input is a copy
    // into the accumulator rather than a pass-through: the node reads its
    // input from there either way, and a copy of doubles is exact.
    std::size_t live = 0;
    for (std::size_t k = 0; k < inputs.size(); ++k) {
        const Slot& src = slots_[static_cast<std::size_t>(inputs[k])];
        const auto state = inputState(src, delays[k], trackIds, k);
        if (state == InputState::Active) ++live;
        accumulate<double, double>(r, wide, src, delays[k], begin, frames, k == 0, state);
    }
    if (live >= 2) ++r.stats.wideMixes;
    return true;
}

void Graph::acknowledgeController(const Event &event, bool delivered) noexcept {
    const auto prefix = static_cast<std::uint32_t>(event.noteId >> 32);
    if (!prefix)
        return;
    const auto found = std::lower_bound(controllerSources_.begin(), controllerSources_.end(), prefix,
                                        [](const auto &item, std::uint32_t key) { return item.first < key; });
    if (found == controllerSources_.end() || found->first != prefix)
        return;
    if (delivered)
        found->second->controllerDelivered(event);
    else
        found->second->controllerRejected(event);
}
bool Graph::hasPendingNoteOff(std::uint64_t noteId) const noexcept {
    for(std::size_t i=0;i<slots_.size();++i) {
        const auto& slot=slots_[i];
        if(!slot.deliversNoteStream)continue;
        for(std::int32_t pending=0;pending<slot.pendingCount;++pending) {
            const auto& event=slot.pending[static_cast<std::size_t>(pending)].e;
            if(event.type==EventType::NoteOff && event.noteId==noteId)return true;
        }
    }
    return false;
}
void Graph::forwardEvents(std::int32_t frames, std::span<const NodeId> nodes, bool late) noexcept {
    auto rejected = [&](const Event &e) {
        if (e.type == EventType::Controller)
            acknowledgeController(e, false);
        if (e.type == EventType::NoteOff)
            for (std::size_t i=0;i<slots_.size();++i)
                if (slots_[i].node)
                    slots_[i].node->noteOffRejected(e);
        if (e.type == EventType::NoteOn)
            for(std::size_t i=0;i<slots_.size();++i)
                if(slots_[i].node)slots_[i].node->noteOnRejected(e);
    };
    const std::int64_t end = now_ + frames;

    // TOPOLOGICAL ORDER, which is the whole of the correctness argument: when a
    // slot is reached, every slot feeding it has already received everything it
    // will receive this block, so what it forwards is complete.
    for (NodeId id : nodes) {
        Slot& s = slots_[static_cast<std::size_t>(id)];
        if (!late && !s.producers.empty()) continue;

        // 1. Anything deferred INTO this slot on an earlier block that is due
        //    now. Compacted in place: no allocation, and order does not matter
        //    because the list is sorted by frame before anyone reads it.
        if (s.pendingCount > 0) {
            std::int32_t w = 0;
            for (std::int32_t i = 0; i < s.pendingCount; ++i) {
                const Slot::Pending& p = s.pending[static_cast<std::size_t>(i)];
                if(p.retainedSource && !p.retainedSource->retainedEventsStillValid(p.e)) {
                    rejected(p.e);continue;
                }
                if (p.due < end) {
                    Event e = p.e;
                    const std::int64_t f = p.due - now_;
                    e.frame = f > 0 ? static_cast<std::int32_t>(f) : 0;
                    const auto at=s.events.size();
                    if(s.events.push(e))s.eventOrigins[static_cast<std::size_t>(at)]=p.retainedSource;
                    else if (e.type == EventType::NoteOff && e.paramId && !s.producers.empty())
                        s.pending[static_cast<std::size_t>(w++)] = p;
                    else rejected(e); // overflow counted by list
                } else {
                    s.pending[static_cast<std::size_t>(w++)] = p;
                }
            }
            s.pendingCount = w;
        }

        // 2. What this slot's MAIN inputs forward to it.
        //
        // Main edges only. A sidechain is an audio KEY: a compressor keyed from
        // a kick track has no use for that track's notes, and handing them to
        // it would make every keyed plugin a second instrument. Notes from
        // another track are a note-input bus, which is a different feature and
        // is not designed yet.
        for (std::size_t k = 0; k < s.inputs.size(); ++k) {
            const Slot& u = slots_[static_cast<std::size_t>(s.inputs[k])];
            // An empty output can mean a gate or a delayed attack. Only bypass
            // and nodes without a note output forward the original notes.
            const bool generated = u.output.owner && !u.bypassForBlock;
            if (!u.node || (u.events.empty() && u.output.events.empty())) continue;
            if (u.eventFlowForBlock != EventFlow::Through) continue;   // Consume or Stop

            // THE SAME DELAY AS THE AUDIO BESIDE IT. The node's own latency,
            // because its output audio emerges that much later than its input;
            // plus this edge's compensation, because that is how far this input
            // is held back to meet the others. An event that skipped either
            // would reach an instrument ahead of the graph's own arithmetic --
            // ADR-0058 right for audio and wrong for everything a note drives.
            // The node's latency as last asked on the message thread, never
            // the node itself: this is the audio thread, and a CLAP plugin's
            // getter is main-thread only (linux's audit, C6; ADR-0123).
            const std::size_t ui = static_cast<std::size_t>(s.inputs[k]);
            const std::int64_t nodeLatency =
                ui < pdcActiveLatency_.size() ? pdcActiveLatency_[ui] : 0;
            const std::int64_t delay =
                std::max<std::int64_t>(0, nodeLatency) +
                (k < s.inDelays.size() ? s.inDelays[k].appliedTarget() : 0);

            const auto forward = [&](Event e, Node* origin) {
                // A voice started on the dry side also needs its original address when
                // the effect comes back and begins transposing releases again; keep an
                // upstream producer's owner intact so deleting it releases its notes.
                if (u.output.owner && u.bypassForBlock && !e.paramId &&
                    (e.type == EventType::NoteOn || e.type == EventType::NoteOff))
                    e.paramId = u.output.owner | 0x80000000u;
                const bool ownedOff = e.type == EventType::NoteOff && e.paramId && !s.producers.empty();
                const std::int64_t due = now_ + e.frame + delay;
                if (due < end) {
                    Event f = e;
                    const std::int64_t fOff = due - now_;
                    f.frame = fOff > 0 ? static_cast<std::int32_t>(fOff) : 0;
                    const auto at=s.events.size();
                    if(s.events.push(f)) {
                        s.eventOrigins[static_cast<std::size_t>(at)]=origin;
                        ++stats_.eventsForwarded;
                    }
                    else if (ownedOff && static_cast<std::size_t>(s.pendingCount) < s.pending.size()) {
                        s.pending[static_cast<std::size_t>(s.pendingCount++)] = Slot::Pending{end, e, origin};
                        ++stats_.eventsDeferred;
                    } else rejected(f);
                } else if (s.pendingCount < eventCapacity_ ||
                           (ownedOff && static_cast<std::size_t>(s.pendingCount) < s.pending.size())) {
                    s.pending[static_cast<std::size_t>(s.pendingCount++)] =
                        Slot::Pending{due, e,origin};
                    ++stats_.eventsForwarded;
                    ++stats_.eventsDeferred;
                } else {
                    // Counted, never allocated for. A delay queue that grew
                    // would be the audio thread allocating on the one path a
                    // plugin latency change makes busiest.
                    ++stats_.eventsDropped;
                    rejected(e);
                }
            };
            // Native processors emit the entire stream. Only hosted note ports
            // need their input controllers and expression forwarded beside it.
            for (const Event& input : u.events) {
                if (!isNoteStream(input.type)) continue;
                if (generated && (u.node->transformsNotes_ || input.type == EventType::NoteOn ||
                                  input.type == EventType::NoteOff)) continue;
                forward(input, u.eventOrigins[static_cast<std::size_t>(&input - u.events.begin())]);
            }
            if (generated)
                for (const Event& output : u.output.events) forward(output, nullptr);
        }
    }
}

std::int32_t Graph::computeSplits(std::int32_t frames) noexcept {
    // MARK, THEN WALK.
    //
    // The loop this replaces coalesced WHILE it collected, comparing each event
    // with the last split pushed. That is only right if events arrive in time
    // order, and they arrive in SLOT order: a later slot's event at frame 100,
    // met after an earlier slot's event at frame 200, came out as -100 against
    // the floor and was dropped. A real, distinct frame with no boundary at it.
    //
    // A byte per frame makes the collection order irrelevant. It costs one
    // memset and one pass over the block -- 8192 byte tests at the largest
    // block ADR-0049 allows -- and it does not care how many slots hold the
    // same frame, which after forwarding is most of them.
    std::memset(frameMark_.data(), 0, static_cast<std::size_t>(frames));
    for (auto& s : slots_) {
        // Sorted here because `runNode` slices each segment's events as one
        // contiguous run, which is only true of a list in frame order.
        s.events.sortByFrame(s.eventOrigins.data());
        for (const Event& e : s.events)
            if (e.frame > 0 && e.frame < frames)
                frameMark_[static_cast<std::size_t>(e.frame)] = 1;
    }

    std::int32_t nsplit = 0;
    splits_[static_cast<std::size_t>(nsplit++)] = 0;
    for (std::int32_t f = 1; f < frames; ++f) {
        if (frameMark_[static_cast<std::size_t>(f)] == 0) continue;
        const std::int32_t last = splits_[static_cast<std::size_t>(nsplit - 1)];
        if (f - last < floor_) continue;          // coalesce to the boundary
        splits_[static_cast<std::size_t>(nsplit++)] = f;
    }
    splits_[static_cast<std::size_t>(nsplit)] = frames;
    return nsplit;
}

void Graph::narrow(const std::vector<double*>& from, std::vector<float*>& to,
                   std::int32_t begin, std::int32_t frames) const noexcept {
    for (std::size_t c = 0; c < static_cast<std::size_t>(channels_); ++c) {
        const double* w = from[c] + begin;
        float* f = to[c] + begin;
        for (std::int32_t i = 0; i < frames; ++i) f[i] = static_cast<float>(w[i]);
    }
}

namespace {
struct OutputSilence {
    bool zero;
    bool quiet;
};

template<class Sample>
OutputSilence measureOutputSilence(const std::vector<Sample*>& planes, std::int32_t frames,
                                   bool checkQuiet) noexcept {
    bool zero = true;
    for (const Sample* samples : planes) {
        for (std::int32_t i = 0; i < frames; ++i) {
            const auto sample = samples[i];
            if (sample == Sample{0}) continue;
            // This comparison also keeps a node producing nonfinite samples awake.
            if (!checkQuiet || !(std::abs(sample) < static_cast<Sample>(kHostedQuietLevel)))
                return {false, false};
            zero = false;
        }
    }
    return {zero, true};
}
}

void Graph::runNode(RenderState& r, Slot& s, std::int32_t frames, std::int32_t nsplit,
                    const TransportInfo* transport) noexcept {
    r.blockFrames = frames;
    const SlotProcessingTimer timer(timingBlock_ == renderBlock_ && s.track ? timingClock_ : nullptr,
                                   s.processingNs);
    const auto ch = static_cast<std::size_t>(channels_);
    const bool wide = precision_ == Precision::Float64;
    const bool bypass = s.bypassForBlock;
    ScopeTap* const inputTap = s.node->inputTap();
    ScopeTap* const outputTap = s.node->outputTap();
    const bool advancing = transport != nullptr && transport->playing;
    const auto firstSample = transport != nullptr ? transport->timelineSample : 0;
    const auto transportRevision = transport != nullptr ? transport->transportRevision : 0;
    // With alignment off, scope input timestamps show the heard global time.
    // Physical maximum path latency remains cached for diagnostics.
    // One coherent audio-owned physical callback plan, shared by every slice.
    const auto slotIndex = static_cast<std::size_t>(&s - slots_.data());
    const auto physicalArrival = slotIndex < pdcActiveArrival_.size() ? pdcActiveArrival_[slotIndex] : 0;
    const std::int32_t arrival = delayCompensation_ ? physicalArrival : 0;
    const auto configuredLatency = slotIndex < pdcActiveLatency_.size() ? pdcActiveLatency_[slotIndex] : 0;
    if (bypass && s.bypassTransitionBlock != renderBlock_) {
        s.bypassTransitionBlock = renderBlock_;
        s.serviceBypassTransition = s.node->needsBypassTransition(configuredLatency);
    }
    const bool serviceBypass = bypass && s.serviceBypassTransition;

    bool mainSilent = true;
    for (NodeId in : s.inputs)
        if (!slots_[static_cast<std::size_t>(in)].silent) mainSilent = false;

    // A LIVE SIDECHAIN PREVENTS SUSPENSION, which ADR-0043 requires by name: a
    // compressor whose key input is playing is working, however quiet its main
    // input is, and suspending it would release the gain reduction.
    bool sideSilent = true;
    for (NodeId in : s.sidechains)
        if (!slots_[static_cast<std::size_t>(in)].silent) sideSilent = false;

    const bool inputSilent = mainSilent && sideSilent;

    // Events are NOT silence. A node with a pending event, or an instrument
    // with no audio input at all, must run -- this is the bug every
    // implementation of this feature ships once, because naive silence
    // detection suspends every synth in the project.
    const bool hasEvents = !s.events.empty();

    // A HELD NOTE IS NOT SILENCE EITHER (ADR-0158). An instrument holding a
    // chord gets no events between the note-on and the note-off, and a plugin
    // declaring no tail used to sleep on the next block: the chord stopped at
    // once, and came back for a moment when the off woke it. Held notes keep
    // it running and keep re-arming its tail, so the tail is counted from the
    // last release -- where a release tail actually starts.
    // Active and bypassed note producers both need the input identities
    // to release their output when the upstream route retires.
    if (hasEvents) s.node->heldNotes().take(s.events, s.eventFlowForBlock == EventFlow::Consume || s.output.owner != 0);
    const bool holding = s.node->heldNotes().any();

    const bool measuredTail = s.measuredTail && !bypass;
    const bool inhibited = !bypass && (s.output.owner || s.node->suspensionInhibited());
    bool wakeRequested = false;
    if (measuredTail) {
        const auto request = s.node->processWakeRevision();
        wakeRequested = request != s.processWakeRevision ||
            (transport && (advancing != s.transportPlaying || transportRevision != s.transportWakeRevision));
        s.processWakeRevision = request;
        s.transportWakeRevision = transportRevision;
        s.transportPlaying = advancing;
    } else if (s.measuredTail) {
        // Re-enabling the plug-in starts a new measured hold.
        s.quietOutputFrames = 0;
    }
    const bool active = !inputSilent || hasEvents || holding || inhibited || wakeRequested;

    // An infinite tail is a SEPARATE FLAG, not a sentinel in the counter.
    // Storing kInfiniteTail and decrementing it works -- INT64_MAX takes some
    // quadrillions of blocks to reach zero -- but it makes the never-suspend
    // rule impossible to test: planting a defect in the guard changes nothing
    // observable at any realistic duration. A decision that cannot be
    // falsified is one nobody can maintain, so it is a branch instead.
    //
    // ASKED ONCE A BLOCK. A device's answer can change between two calls:
    // during a reactivation it answers kInfiniteTail without asking its
    // plug-in (ADR-0089 d4). Asked twice, a finite answer then an infinite
    // one made `tail + reach` below INT64_MAX plus something: an overflow.
    const std::int64_t declaredTail = s.hasBypass ? s.node->tailSamplesAfterBypass(bypass)
                                                  : s.node->tailSamples();
    const std::int64_t tail = s.hasBypass
        ? (std::max)(declaredTail, static_cast<std::int64_t>(s.dryDelay.reach()))
        : declaredTail;
    const bool infinite = tail == kInfiniteTail;

    if (active) {
        // RE-ARMED WITH WHAT IS STILL IN FLIGHT, not only the node's own tail.
        //
        // A compensated input delays its audio on the way in (ADR-0058). When
        // every input goes silent, the rings still hold up to `reach` samples
        // that are due out over the next `reach` samples -- and a junction's
        // own tail is zero, so it used to sleep on the spot and those samples
        // were never heard. At 5120 samples of linear-phase compensation that
        // was the last 107 ms of a dry track, whenever it was the last thing
        // playing.
        std::int64_t reach = 0;
        for (const DelayLine& d : s.inDelays)
            if (d.reach() > reach) reach = d.reach();
        for (const DelayLine& d : s.sideDelays)
            if (d.reach() > reach) reach = d.reach();
        s.tailRemaining = infinite ? 0 : tail + reach;
    }

    // JUDGED AT THE START OF THE BLOCK, before any tail is spent.
    //
    // This used to decrement first and decide after, so the block in which a
    // tail's last samples belonged was itself skipped: a tail of one block or
    // less was never heard at all, and every longer one lost its final partial
    // block -- up to 85 ms at the 4096-frame blocks this engine is built for.
    // The old test accepted "3 to 6 blocks" for a tail that is exactly 4.
    // A quiet main output says nothing about the other instrument buses.
    bool canSuspend = !s.pluginOutputs && !infinite && !s.node->alwaysProcess() && !serviceBypass && !active &&
        s.tailRemaining == 0 && !(measuredTail && exporting_);
    if (canSuspend && s.hasBypass && s.dryDelay.due()) canSuspend = false;
    // AND NOTHING IS STILL DUE ON AN INPUT LINE (`DelayLine::due`). The tail
    // above is armed on the last loud block, with the reach of that moment.
    // A glide that reaches further, asked for during the drain, or a
    // handover in the middle of one, leaves audio in a ring that the drain
    // would not play and the next wake would, however much later. And a
    // glide asked for while the node sleeps is run now, in the silence, so
    // the wake is not where it happens.
    //
    // A node already asleep looks at its lines only when a retap has moved
    // since it last did: they cannot come due otherwise (`Slot::dozeGlides`),
    // and reading every sleeping node's lines every block was what a silent
    // project paid for this check.
    if (canSuspend) {
        const std::uint64_t glides = glides_.load(std::memory_order_acquire);
        if (s.dozeGlides != glides) {
            for (const DelayLine& d : s.inDelays)
                if (d.due()) canSuspend = false;
            for (const DelayLine& d : s.sideDelays)
                if (d.due()) canSuspend = false;
            if (canSuspend) s.dozeGlides = glides;
        }
    }
    if (canSuspend && (!measuredTail || static_cast<double>(s.quietOutputFrames) >= hostedQuietHoldFrames_)) {
        if (inputTap)
            inputTap->write(static_cast<const float*>(nullptr), nullptr, frames, firstSample - arrival, advancing, transportRevision);
        if (outputTap)
            outputTap->write(static_cast<const float*>(nullptr), nullptr, frames,
                             firstSample - static_cast<std::int64_t>(arrival) - configuredLatency, advancing, transportRevision);
        NodeIo silence;
        silence.frames = frames;
        silence.channels = channels_;
        silence.transport = transport;
        silence.renderBlock = renderBlock_;
        silence.configuredLatency = configuredLatency;
        silence.sampleRate = sampleRate_;
        silence.inputArrival = physicalArrival;
        silence.alignedArrival = arrival;
        silence.exporting = exporting_;
        s.node->silenceTaps(silence);
        ++r.stats.nodesSuspended;
        s.silent = true;
        // ONCE, TO CAPACITY, not every block to `frames`. Consumers read this
        // buffer as zeros for as long as the node sleeps, so it has to BE zeros
        // -- all of it, because a later block may be longer than this one and
        // would read what an earlier loud block left beyond `frames`. Clearing
        // it every block was the whole cost of a sleeping node, and it scaled
        // with frames: 315 sleeping nodes cost 1.8 ms at 4096 (ADR-0102 d5).
        // Cleared once per silence and the flag does the rest; `process`
        // below clears the flag because the node has written.
        if (!s.zeroed) {
            if (s.hasBypass) s.node->didSuspendAfterBypass(bypass);
            else s.node->didSuspend();
            const auto cap = static_cast<std::size_t>(maxFrames_);
            for (std::size_t c = 0; c < ch; ++c) {
                // At 64 the double buffer is what consumers read; a float
                // node's own buffer is cleared too, so it wakes onto zeros
                // exactly as it would at 32.
                if (wide) std::memset(s.widePtrs[c], 0, cap * sizeof(double));
                if (!s.doubles) std::memset(s.chanPtrs[c], 0, cap * sizeof(float));
            }
            s.zeroed = true;
            ++r.stats.suspendClears;
            // Its input lines are not run while it sleeps, so their rings
            // stop holding their edges' history -- all but the silence they
            // drained, which is still their newest past, because every input
            // stays silent while the node sleeps (`forgetAllButSilence`).
            for (DelayLine& d : s.inDelays) d.forgetAllButSilence();
            for (DelayLine& d : s.sideDelays) d.forgetAllButSilence();
            if (s.hasBypass) s.dryDelay.forgetAllButSilence();
        }
        return;
    }
    s.zeroed = false;   // the node is about to write; what it leaves is its own
    s.dozeGlides = kLinesUnchecked;

    // Only a block that actually runs on silence spends tail.
    if (!active && !infinite) {
        s.tailRemaining -= frames;
        if (s.tailRemaining < 0) s.tailRemaining = 0;
    }

    const bool deviceTiming = !bypass && transport && transport->deviceClock &&
                              transport->devicePosition && s.node->wantsDeviceTransport();
    for (std::int32_t seg = 0, nextBegin = 0; seg < nsplit;) {
        const std::int32_t begin = nextBegin;
        const std::int32_t boundary = splits_[static_cast<std::size_t>(seg + 1)];
        std::int32_t end = boundary;
        DeviceTransport devicePosition;
        if (deviceTiming) {
            const auto sample = transport->deviceClock->inputSample(begin, arrival);
            end = begin + transport->deviceClock->inputContiguousFrames(begin, arrival, boundary - begin);
            devicePosition = transport->devicePosition(transport->deviceClockContext, sample);
            if (devicePosition.playing && devicePosition.nextChange > sample &&
                sample > devicePosition.nextChange - (end - begin)) {
                end = begin + static_cast<std::int32_t>(devicePosition.nextChange - sample);
            }
        }
        nextBegin = end;
        if (end == boundary) ++seg;
        const std::int32_t n = end - begin;

        // Summing here, for every node, is what makes a group (ADR-0044) a
        // node with no device rather than a special case in the scheduler.
        NodeIo nio;
        bool anyMain = false;
        if (!wide) {
            anyMain = mix(r, s.inputs, s.inDelays, s.inputTrackIds, r.mixPtrs_, r.mixWidePtrs_, begin, n);
            const bool anySide = mix(r, s.sidechains, s.sideDelays, s.sidechainTrackIds, r.sidePtrs_, r.sideWidePtrs_, begin, n);
            nio.in = anyMain ? r.mixPtrs_.data() : nullptr;
            nio.sidechain = anySide ? r.sidePtrs_.data() : nullptr;
            nio.out = s.chanPtrs.data();
        } else {
            // ADR-0207 d2 at 64: the sums stay double. A node that processes
            // double reads them there; any other is handed them narrowed,
            // once, and its float output is widened after it runs.
            anyMain = mixWide(r, s.inputs, s.inDelays, s.inputTrackIds, r.mixWidePtrs_, begin, n);
            const bool anySide = mixWide(r, s.sidechains, s.sideDelays, s.sidechainTrackIds, r.sideWidePtrs_, begin, n);
            if (s.doubles) {
                nio.in64 = anyMain ? r.mixWidePtrs_.data() : nullptr;
                nio.sidechain64 = anySide ? r.sideWidePtrs_.data() : nullptr;
                nio.out64 = s.widePtrs.data();
            } else {
                if (anyMain) narrow(r.mixWidePtrs_, r.mixPtrs_, begin, n);
                if (anySide) narrow(r.sideWidePtrs_, r.sidePtrs_, begin, n);
                nio.in = anyMain ? r.mixPtrs_.data() : nullptr;
                nio.sidechain = anySide ? r.sidePtrs_.data() : nullptr;
                nio.out = s.chanPtrs.data();
            }
        }
        nio.transport = transport;
        nio.channels = channels_;
        nio.frames = n;
        nio.blockOffset = begin;
        nio.inputSilent = mainSilent;
        nio.sidechainSilent = sideSilent;
        nio.sampleRate = sampleRate_;
        nio.renderBlock = renderBlock_;
        nio.pluginOutputs = s.pluginOutputs;
        nio.configuredLatency = configuredLatency;
        nio.inputArrival = physicalArrival;
        nio.alignedArrival = arrival;
        nio.exporting = exporting_;
        nio.deviceTransport = deviceTiming ? &devicePosition : nullptr;

        // The summed, compensated input belongs to this graph's arrival,
        // before the node's own latency. No device implementation is involved.
        if (inputTap && channels_ > 0) {
            const std::int64_t stamp = firstSample + (advancing ? begin : 0) - arrival;
            if (wide)
                inputTap->write(anyMain ? r.mixWidePtrs_[0] + begin : nullptr,
                                anyMain && channels_ > 1 ? r.mixWidePtrs_[1] + begin : nullptr,
                                n, stamp, advancing, transportRevision);
            else
                inputTap->write(anyMain ? r.mixPtrs_[0] + begin : nullptr,
                                anyMain && channels_ > 1 ? r.mixPtrs_[1] + begin : nullptr,
                                n, stamp, advancing, transportRevision);
        }

        const Event* first = nullptr;
        std::int32_t count = 0;
        for (const Event& e : s.events) {
            if (e.frame >= begin && e.frame < end) {
                if (first == nullptr) first = &e;
                ++count;
            }
        }
        nio.events = EventSpan{first, count};
        if (s.output.owner && !bypass) {
            s.output.offset = nio.blockOffset;
            s.output.frames = nio.frames;
            nio.noteOutput = &s.output;
        }

        // Keep the dry line warm even while the device runs. Write at graph
        // precision: a bypassed float-only plug-in must not narrow the dry.
        if (s.hasBypass) {
            const bool immediate = s.dryDelay.delay() == 0 && !s.dryDelay.busy();
            if (immediate) s.dryDelay.forget();
            // Zero-latency active devices need neither a copy nor a ring
            // write. A later latency increase primes real history, just as
            // the graph's zero-compensation edges do (ADR-0079).
            if (!immediate || bypass) {
                const auto edge = s.dryDelay.beginSegment(begin, frames);
                bool drySilent = true;
                if (!anyMain) {
                    if (wide) std::fill_n(r.delayScratch64_.data(), n, 0.0);
                    else std::fill_n(r.delayScratch_.data(), n, 0.0f);
                }
                for (std::size_t c = 0; c < ch; ++c) {
                    if (wide) {
                        const double* src = anyMain ? r.mixWidePtrs_[c] + begin : r.delayScratch64_.data();
                        if (immediate) std::copy_n(src, n, s.widePtrs[c] + begin);
                        else {
                            for (std::int32_t k = 0; k < n; ++k)
                                if (src[k] != 0.0) drySilent = false;
                            s.dryDelay.process(edge, static_cast<std::int32_t>(c), src,
                                               s.widePtrs[c] + begin, n);
                        }
                    } else {
                        const float* src = anyMain ? r.mixPtrs_[c] + begin : r.delayScratch_.data();
                        if (immediate) std::copy_n(src, n, s.chanPtrs[c] + begin);
                        else {
                            for (std::int32_t k = 0; k < n; ++k)
                                if (src[k] != 0.0f) drySilent = false;
                            s.dryDelay.process(edge, static_cast<std::int32_t>(c), src,
                                               s.chanPtrs[c] + begin, n);
                        }
                    }
                }
                // Upstream nodes can be asleep while compensated input still
                // arrives. Only the actual mixed samples establish silence here.
                if (!immediate) s.dryDelay.endEdge(edge, drySilent);
            }
        }
        if (!bypass) {
            if (s.hasBypass) s.node->processActive(nio);
            else s.node->process(nio);
            ++r.stats.nodeCalls;
        } else if (serviceBypass) {
            nio.out = nullptr;
            nio.out64 = nullptr;
            s.node->processBypassTransition(nio);
        }
        // A float node in a graph at 64: its segment, widened (exact).
        if (wide && !s.doubles && !bypass) {
            for (std::size_t c = 0; c < ch; ++c) {
                const float* f = s.chanPtrs[c] + begin;
                double* d = s.widePtrs[c] + begin;
                for (std::int32_t i = 0; i < n; ++i) d[i] = f[i];
            }
        }
    }

    // Capture what downstream really hears, after active processing or compensated
    // dry bypass, at graph precision. Latencies are this callback's cached values.
    if (outputTap && channels_ > 0) {
        const auto stamp = firstSample - static_cast<std::int64_t>(arrival) - configuredLatency;
        if (wide) outputTap->write(s.widePtrs[0], channels_ > 1 ? s.widePtrs[1] : nullptr, frames, stamp, advancing, transportRevision);
        else outputTap->write(s.chanPtrs[0], channels_ > 1 ? s.chanPtrs[1] : nullptr, frames, stamp, advancing, transportRevision);
    }

    // Is this node's output silent? Measured rather than declared: a node that
    // claims silence and writes samples is a bug the next node inherits, and
    // the check is one pass over a buffer just written and therefore in cache.
    // Spend the hold on measured quiet only after activity, the declared
    // tail and compensated input have drained. Routing still uses exact zero.
    const bool countQuiet = measuredTail && canSuspend;
    const auto silence = wide ? measureOutputSilence(s.widePtrs, frames, countQuiet)
                              : measureOutputSilence(s.chanPtrs, frames, countQuiet);
    s.silent = silence.zero;
    if (measuredTail)
        s.quietOutputFrames = countQuiet && silence.quiet ? s.quietOutputFrames + frames : 0;
}

void Graph::runPartition(const Dispatch& job,std::size_t partition,RenderState& state) noexcept {
    const auto& ids=job.work->parallel;
    for(std::size_t position=partition;position<ids.size();position+=job.stride) {
        const auto id=ids[job.reverse?ids.size()-1-position:position];
        runNode(state,slots_[static_cast<std::size_t>(id)],job.frames,job.nsplit,job.transport);
        if(&state!=&render_)++state.stats.workerNodeBlocks;
    }
}
void Graph::executeWorker(void* raw,std::size_t index) noexcept {
    const auto& job=*static_cast<const Dispatch*>(raw);job.graph->runPartition(job,index+1,job.graph->workerRenders_[index]);
}
void Graph::runLevel(std::size_t index,std::int32_t frames,std::int32_t nsplit,const TransportInfo* transport) noexcept {
    const auto serial=[&]{const auto& level=levels_[index];
        if(reverseWithinLevel_)for(auto it=level.rbegin();it!=level.rend();++it)runNode(render_,slots_[static_cast<std::size_t>(*it)],frames,nsplit,transport);
        else for(const auto id:level)runNode(render_,slots_[static_cast<std::size_t>(id)],frames,nsplit,transport);
    };
    if(!workers_ || frames<parallelMinimumFrames_ || levelWork_[index].parallel.size()<parallelMinimumNodes_){serial();return;}
    const auto& work=levelWork_[index];std::size_t likelyActive=0;
    for(const auto id:work.parallel) {
        const auto& slot=slots_[static_cast<std::size_t>(id)];bool active=!slot.zeroed || !slot.events.empty() || slot.tailRemaining>0;
        for(std::size_t edge=0;!active && edge<slot.inputs.size();++edge)active=!slots_[static_cast<std::size_t>(slot.inputs[edge])].silent || slot.inDelays[edge].due() || slot.inDelays[edge].busy();
        for(std::size_t edge=0;!active && edge<slot.sidechains.size();++edge)active=!slots_[static_cast<std::size_t>(slot.sidechains[edge])].silent || slot.sideDelays[edge].due() || slot.sideDelays[edge].busy();
        if(active && ++likelyActive>=2)break;
    }
    // This only selects serial scheduling. Every node still runs its ordinary
    // suspension/tail/tap logic; no new wake/silence decision is invented.
    if(likelyActive<2){serial();return;}
    const auto count=(std::min)(workers_->size(),work.parallel.size()-1);
    Dispatch job{this,&work,frames,nsplit,transport,count+1,reverseWithinLevel_};
    ++stats_.parallelLevels;const auto posted=workers_->start(count,executeWorker,&job);
    runPartition(job,0,render_);
    if(reverseWithinLevel_)for(auto it=work.serial.rbegin();it!=work.serial.rend();++it)runNode(render_,slots_[static_cast<std::size_t>(*it)],frames,nsplit,transport);
    else for(const auto id:work.serial)runNode(render_,slots_[static_cast<std::size_t>(id)],frames,nsplit,transport);
    const auto completed=workers_->finish(posted);
    for(std::size_t worker=0;worker<count;++worker)if((completed&(std::uint32_t{1}<<worker))==0) {
        ++stats_.workerFallbacks;runPartition(job,worker+1,render_);
    }
}

void Graph::writeNodeOutput(NodeId id, const AudioIo& io) const noexcept {
    const Slot& outSlot = slots_[static_cast<std::size_t>(id)];
    const std::int32_t n = (std::min)(io.numOut, channels_);
    const bool wide = precision_ == Precision::Float64;
    const auto frames = io.frames;
    const auto bytes = static_cast<std::size_t>(frames);
    for (std::int32_t c = 0; c < n; ++c) {
        const auto k = static_cast<std::size_t>(c);
        // A device is float: a graph at 64 is narrowed once, here, at the
        // last moment (ADR-0207 d2). `out64` takes it whole.
        if (float* dst = io.out != nullptr ? io.out[c] : nullptr) {
            if (wide) {
                const double* w = outSlot.widePtrs[k];
                for (std::int32_t i = 0; i < frames; ++i) dst[i] = static_cast<float>(w[i]);
            } else {
                std::memcpy(dst, outSlot.chanPtrs[k], bytes * sizeof(float));
            }
        }
        if (double* wdst = io.out64 != nullptr ? io.out64[c] : nullptr) {
            if (wide) {
                std::memcpy(wdst, outSlot.widePtrs[k], bytes * sizeof(double));
            } else {
                const float* f = outSlot.chanPtrs[k];
                for (std::int32_t i = 0; i < frames; ++i) wdst[i] = f[i];
            }
        }
    }
}

void Graph::addHardwareOutput(NodeId id, int packed, bool mono, const AudioIo& io) const noexcept {
    const int width = mono ? 1 : 2;
    if (!ok_ || !prepared_ || id < 0 || static_cast<std::size_t>(id) >= slots_.size() ||
        renderedFrames_ <= 0 || renderedFrames_ != io.frames || packed < 0 || packed > io.numOut - width) return;
    const auto& slot = slots_[static_cast<std::size_t>(id)];
    for (int c = 0; c < width; ++c) {
        const auto index = static_cast<std::size_t>(channels_ == 1 ? 0 : c);
        auto* narrow = io.out ? io.out[packed + c] : nullptr;
        auto* wide = io.out64 ? io.out64[packed + c] : nullptr;
        for (int i = 0; i < io.frames; ++i) {
            double sample = precision_ == Precision::Float64 ? slot.widePtrs[index][i] : slot.chanPtrs[index][i];
            if (mono && channels_ > 1) {
                const double right = precision_ == Precision::Float64 ? slot.widePtrs[1][i] : slot.chanPtrs[1][i];
                sample = (sample + right) * .5;
            }
            if (narrow) narrow[i] += static_cast<float>(sample);
            if (wide) wide[i] += sample;
        }
    }
}

bool Graph::copyNodeOutput(NodeId id, const AudioIo& io) const noexcept {
    for (std::int32_t c = 0; c < io.numOut; ++c) {
        for (std::int32_t i = 0; i < io.frames; ++i) {
            if (io.out && io.out[c]) io.out[c][i] = 0.0f;
            if (io.out64 && io.out64[c]) io.out64[c][i] = 0.0;
        }
    }
    if (!ok_ || !prepared_ || id < 0 || static_cast<std::size_t>(id) >= slots_.size() ||
        renderedFrames_ <= 0 || io.frames != renderedFrames_ || io.numOut < 0)
        return false;
    writeNodeOutput(id, io);
    return true;
}

std::optional<std::int64_t> Graph::outputLatencyOf(NodeId id) const noexcept {
    if (!ok_ || !prepared_ || id < 0 || static_cast<std::size_t>(id) >= slotLatency_.size())
        return std::nullopt;
    const auto i = static_cast<std::size_t>(id);
    return static_cast<std::int64_t>(slotArrival_[i].load(std::memory_order_relaxed)) +
           static_cast<std::int64_t>(slotLatency_[i].load(std::memory_order_relaxed));
}

std::optional<std::int64_t> Graph::offlineOutputLatencyOf(NodeId id) const noexcept {
    if (!ok_ || !prepared_ || id < 0 || static_cast<std::size_t>(id) >= slotLatency_.size())
        return std::nullopt;
    const auto i = static_cast<std::size_t>(id);
    for (int attempt = 0; attempt < 4; ++attempt) {
        const auto version = appliedLatencySequence_.load(std::memory_order_acquire);
        if (version & 1) continue;
        const auto& arrivals = delayCompensation_ ? slotArrival_ : slotMinArrival_;
        const std::int64_t arrival = arrivals[i].load(std::memory_order_relaxed);
        const std::int64_t own = slotLatency_[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (appliedLatencySequence_.load(std::memory_order_acquire) == version)
            return arrival + own;
    }
    return std::nullopt;
}

std::optional<PathLatency> Graph::pathLatencyBetween(NodeId from, NodeId to, NodeId last) const noexcept {
    const auto version = appliedLatencySequence_.load(std::memory_order_acquire);
    if (version & 1) return std::nullopt;
    const auto start = outputLatencyOf(from);
    const auto end = outputLatencyOf(to);
    if (!start || !end) return std::nullopt;
    bool known = true;
    if (last != kInvalidNode) {
        if (last < from || static_cast<std::size_t>(last) >= slotLatencyKnown_.size()) return std::nullopt;
        for (std::size_t i = static_cast<std::size_t>(from); i <= static_cast<std::size_t>(last); ++i) {
            if (!slotLatencyKnown_[i].load(std::memory_order_relaxed)) { known = false; break; }
        }
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    if (appliedLatencySequence_.load(std::memory_order_acquire) != version) return std::nullopt;
    return PathLatency{*end - *start, known};
}

void Graph::process(const AudioIo& io) noexcept {
    processWithExcludedTracks(io, {});
}

void Graph::processWithExcludedTracks(const AudioIo& io, std::span<const std::int64_t> excluded) noexcept {
    renderedFrames_ = 0;
    // Silence first and unconditionally, before any early return. A callback
    // that returns without writing hands the driver whatever was in that
    // memory, and on a first callback that is uninitialised.
    for (std::int32_t c = 0; c < io.numOut; ++c) {
        float* dst = io.out != nullptr ? io.out[c] : nullptr;
        if (dst != nullptr)
            for (std::int32_t i = 0; i < io.frames; ++i) dst[i] = 0.0f;
        double* wdst = io.out64 != nullptr ? io.out64[c] : nullptr;
        if (wdst != nullptr)
            for (std::int32_t i = 0; i < io.frames; ++i) wdst[i] = 0.0;
    }

    if (!ok_ || !prepared_) return;
    if (io.frames <= 0 || io.frames > maxFrames_) return;
    excludedTracks_ = excluded;

    // Direct graphs have no GraphHost physical-block pin. Keep their fallback IDs
    // unique across graph replacement; the normal Session path performs no RMW.
    static std::atomic<std::uint64_t> directSerial{0};
    renderBlock_ = io.renderBlock != 0 ? io.renderBlock :
        ((std::uint64_t{1} << 63) | (directSerial.fetch_add(1, std::memory_order_relaxed) + 1));
    pinPhysicalPdc(renderBlock_);
    if (timingClock_ && timingBlock_ == renderBlock_) timingFrames_ += static_cast<std::uint64_t>(io.frames);
    exporting_ = io.exporting;

    ++stats_.blocks;
    render_.stats=GraphStats{};
    for(auto& state:workerRenders_)state.stats=GraphStats{};
    const std::int32_t frames = io.frames;

    // --- ADR-0091: events travel along edges, BEFORE the splits ------------
    //
    // A note pushed at the head of a chain has to reach the instrument at the
    // tail. It is forwarded now, up front, rather than as each node runs:
    // forwarding during the run would hand a node an event at a frame the
    // splits were chosen without, and ADR-0042's promise that a value lands on
    // its own segment boundary would hold for pushed events and quietly fail
    // for forwarded ones.
    for (auto& s : slots_) {
        if (s.node == nullptr) continue;
        EventSource* source = s.eventSource.source;
        const auto index = static_cast<std::size_t>(&s - slots_.data());
        const auto arrival = delayCompensation_ ? pdcActiveArrival_[index] : 0;
        // A device hears its automation at its own arrival, on the clock of the audio it is handed,
        // whether or not it is told the song position (SC-702). Parked, a device that is not told it
        // reads at the playhead, as the strip does (SC-695).
        const bool atArrival = s.node->wantsDeviceTransport() || (io.transport && io.transport->playing);
        if (s.bypassStateBlock != renderBlock_) {
            s.bypassStateBlock = renderBlock_;
            s.bypassForBlock = s.hasBypass && s.node->bypassed();
            if (s.hasBypass && source)
                s.bypassForBlock = source->selectBypassForBlock(s.bypassForBlock, atArrival ? arrival : 0);
            // A child cannot automate its way out of an inactive enclosing rack.
            if (s.rackOff && s.hasBypass) s.bypassForBlock = true;
            s.eventFlowForBlock = s.hasBypass ? s.node->eventFlowAfterBypass(s.bypassForBlock)
                                             : s.node->eventFlow();
        }
        s.node->sourceEvents(s.events, frames);
        if (source)
            source->emitAtInput(s.events, frames, atArrival ? arrival : 0);
    }
    // A surviving consumer owns the releases even if the producer is no longer in this graph.
    for (auto& s : slots_) {
        if (!s.node) continue;
        const bool stopped = io.transport && !io.transport->playing && s.node->notesPlaying_;
        const bool jumped = io.transport && s.node->notesPlaying_ &&
            (io.transport->timelineSample != s.node->expectedNoteSample_ ||
             io.transport->transportRevision != s.node->noteRevision_);
        s.node->notesPlaying_ = io.transport && io.transport->playing;
        if (io.transport) {
            // Advance from the last contiguous segment. A wrap exactly at the next
            // block's first frame must still retire the old route there.
            s.node->expectedNoteSample_ = io.transport->deviceClock
                ? io.transport->deviceClock->sampleAt(frames - 1) + 1
                : io.transport->timelineSample + frames;
            s.node->noteRevision_ = io.transport->transportRevision;
        }
        // Walk upstream Through inputs stopping at active producers so an
        // inserted MIDI effect cannot mask unreachable upstream/raw note-offs.
        bool rawReachable = s.producers.empty();
        std::uint32_t reachMark = 0;
        if (!s.producers.empty()) {
            if (noteReachGen_ > std::numeric_limits<std::uint32_t>::max() - 2u) {
                std::fill(noteReachMark_.begin(), noteReachMark_.end(), std::uint32_t{0});
                noteReachGen_ = 0;
            }
            const std::uint32_t visitMark = noteReachGen_ + 1u;
            reachMark = noteReachGen_ + 2u;
            noteReachGen_ = reachMark;
            std::size_t top = 0;
            for (NodeId in : s.inputs) {
                const auto ui = static_cast<std::size_t>(in);
                if (noteReachMark_[ui] < visitMark) {
                    noteReachMark_[ui] = visitMark;
                    noteReachStack_[top++] = in;
                }
            }
            while (top > 0) {
                const NodeId cur = noteReachStack_[--top];
                const auto ci = static_cast<std::size_t>(cur);
                const Slot& u = slots_[ci];
                if (!u.node || u.eventFlowForBlock != EventFlow::Through) continue;
                if (u.output.owner) {
                    noteReachMark_[ci] = reachMark;
                    if (!u.bypassForBlock) continue;
                }
                bool hasThroughInput = false;
                for (NodeId up : u.inputs) {
                    const auto upi = static_cast<std::size_t>(up);
                    const Slot& upSlot = slots_[upi];
                    if (!upSlot.node || upSlot.eventFlowForBlock != EventFlow::Through) continue;
                    hasThroughInput = true;
                    if (noteReachMark_[upi] < visitMark) {
                        noteReachMark_[upi] = visitMark;
                        noteReachStack_[top++] = up;
                    }
                }
                if (!hasThroughInput) rawReachable = true;
            }
        }
        const bool releaseRaw = s.hadRawNotePath && !rawReachable;
        const auto connected = [&](std::uint32_t owner) {
            return std::any_of(s.producers.begin(), s.producers.end(), [&](NodeId id) {
                const auto ui = static_cast<std::size_t>(id);
                if (noteReachMark_[ui] != reachMark) return false;
                const auto& source = slots_[ui];
                if ((stopped || (jumped && source.node->transformsNotes_)) &&
                    source.node->resetsNotesOnTransportDiscontinuity()) return false;
                return (source.output.owner | (source.bypassForBlock ? 0x80000000u : 0u)) == owner;
            });
        };
        bool releasedAll = true;
        if (std::exchange(s.releaseHeld, false)) {
            // An off already in this block's list, or queued into this slot and
            // not cancelled below, is on its way. Doubling it would release twice.
            const auto releasing = [&](std::uint64_t id, std::uint16_t key) {
                const auto same = [&](const Event& e) {
                    return e.type == EventType::NoteOff && e.noteId == id && (id != 0 || e.dim == key);
                };
                return std::any_of(s.events.begin(), s.events.end(), same) ||
                       std::any_of(s.pending.begin(), s.pending.begin() + s.pendingCount,
                                   [&](const Slot::Pending& p) {
                                       return same(p.e) &&
                                           !(!s.producers.empty() &&
                                             ((p.e.paramId && !connected(p.e.paramId)) ||
                                              (!p.e.paramId && releaseRaw)));
                                   });
            };
            releasedAll = s.node->heldNotes().releaseAll(s.events, releasing);
            if (!releasedAll) s.releaseHeld = true;
        } else if (s.node->heldNotes().any()) {
            releasedAll = s.node->heldNotes().releaseMissing(s.events, connected, releaseRaw);
        }
        if (!releaseRaw || releasedAll) s.hadRawNotePath = rawReachable;
        if (!s.events.empty()) std::fill_n(s.eventOrigins.data(), s.events.size(), nullptr);
        // Cancel both halves of a delayed note before its onset can escape a retired route.
        if (s.pendingCount && !s.producers.empty()) {
            const auto last = std::remove_if(s.pending.begin(), s.pending.begin() + s.pendingCount,
                [&](const Slot::Pending& p) {
                    return (p.e.type == EventType::NoteOn || p.e.type == EventType::NoteOff) &&
                           ((p.e.paramId && !connected(p.e.paramId)) || (!p.e.paramId && releaseRaw));
                });
            s.pendingCount = static_cast<std::int32_t>(last - s.pending.begin());
        }
    }
    forwardEvents(frames, order_);

    // --- segment boundaries (ADR-0042) -------------------------------------
    //
    // Split at every DISTINCT event frame, not at every event. A 500 Hz MPE+
    // frame carrying ten notes across three dimensions is one instant, not
    // thirty, so the bound is 500 splits per second rather than 15,000 --
    // which is what makes ADR-0054's requirement affordable at all.
    std::int32_t nsplit = computeSplits(frames);

    // --- ADR-0043: decide suspension once per block, not per segment -------
    //
    // Per block because the tail counter is in samples and a decision that
    // changed mid-block would let a node run for part of its own tail. The
    // cost is that a node wakes at a block boundary rather than at the exact
    // sample its input returns, which is inaudible and much easier to reason
    // about.
    for (std::size_t level = 0; level < levels_.size(); ++level) {
        // The preceding level (including its workers) has finished. Route each affected
        // input once, with ordinary latency compensation, before scheduling its consumer.
        if (!afterEffects_[level].empty()) {
            forwardEvents(frames, afterEffects_[level], true);
            if (std::any_of(afterEffects_[level].begin(), afterEffects_[level].end(), [&](NodeId id) {
                    return !slots_[static_cast<std::size_t>(id)].events.empty();
                }))
                nsplit = computeSplits(frames);
        }
        runLevel(level, frames, nsplit, io.transport);
    }
    stats_.segments += nsplit;

    collectRenderStats(render_);
    for(const auto& state:workerRenders_)collectRenderStats(state);

    // --- out ---------------------------------------------------------------
    writeNodeOutput(output_, io);

    // A source off may have spent several blocks in a compensation queue.
    // Acknowledge only after it actually reaches a note consumer or output.
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        const auto& delivered = slots_[i];
        const bool destination = static_cast<NodeId>(i) == output_ || delivered.eventFlowForBlock == EventFlow::Consume;
        if (!delivered.node || (!destination && (!delivered.output.owner || delivered.bypassForBlock))) continue;
        for (const auto &e : delivered.events) {
            if (destination && e.type == EventType::Controller)
                acknowledgeController(e, true);
            if (e.type == EventType::NoteOff) {
                // Forwarding through every hop and worker processing have
                // finished. Even a short note's future on/off pair is now in
                // these queues; its first consumer cannot retire the owner.
                const bool waiting=hasPendingNoteOff(e.noteId);
                for (std::size_t source=0;source<slots_.size();++source)
                    if (slots_[source].node &&
                        (!waiting || !slots_[source].node->retainsQueuedSourceEvents()))
                        slots_[source].node->noteOffDelivered(e);
            }
            if(e.type==EventType::NoteOn)
                for(std::size_t source=0;source<slots_.size();++source)
                    if(slots_[source].node)slots_[source].node->noteOnDelivered(e);
        }
    }
    for (auto& s : slots_) {
        stats_.eventsDropped += s.output.events.dropped();
        s.output.events.resetDropped();
        s.output.events.clear();
        stats_.eventsDropped += s.events.dropped();
        s.events.resetDropped();
        s.events.clear();
    }

    // Last, after every use of this block's times. Deferred events are keyed
    // to it, so advancing it early would make everything due one block late.
    now_ += frames;
    renderedFrames_ = frames;
    excludedTracks_ = {};
}

// ---------------------------------------------------------------------------
// Built-in nodes
// ---------------------------------------------------------------------------

void SumNode::process(const NodeIo& io) noexcept {
    if (io.wide()) {
        for (std::int32_t c = 0; c < io.channels; ++c) {
            double* out = io.out64[c] + io.blockOffset;
            const auto n = static_cast<std::size_t>(io.frames);
            if (io.in64 == nullptr || io.in64[c] == nullptr) std::memset(out, 0, n * sizeof(double));
            else std::memcpy(out, io.in64[c] + io.blockOffset, n * sizeof(double));
        }
        return;
    }
    for (std::int32_t c = 0; c < io.channels; ++c) {
        float* out = io.out[c];
        if (io.in == nullptr || io.in[c] == nullptr) {
            std::memset(out + io.blockOffset, 0,
                        static_cast<std::size_t>(io.frames) * sizeof(float));
            continue;
        }
        std::memcpy(out + io.blockOffset, io.in[c] + io.blockOffset,
                    static_cast<std::size_t>(io.frames) * sizeof(float));
    }
}

void GainNode::process(const NodeIo& io) noexcept {
    // The value is taken at the START of the segment and held across it. That
    // is exactly what sub-block splitting buys: the segment is short because
    // the scheduler cut it at the event, so "held across the segment" is a
    // ramp at segment resolution rather than a step at block resolution.
    for (const Event& e : io.events)
        if (e.type == EventType::ParamValue && e.paramId == paramId_) {
            gain_ = static_cast<float>(e.value);
            gain64_ = e.value;
        }

    if (io.wide()) {
        for (std::int32_t c = 0; c < io.channels; ++c) {
            double* out = io.out64[c] + io.blockOffset;
            const double* in = (io.in64 != nullptr && io.in64[c] != nullptr)
                                   ? io.in64[c] + io.blockOffset : nullptr;
            for (std::int32_t i = 0; i < io.frames; ++i) out[i] = in != nullptr ? in[i] * gain64_ : 0.0;
        }
        return;
    }

    for (std::int32_t c = 0; c < io.channels; ++c) {
        float* out = io.out[c] + io.blockOffset;
        const float* in = (io.in != nullptr && io.in[c] != nullptr)
                              ? io.in[c] + io.blockOffset : nullptr;
        if (in == nullptr) {
            std::memset(out, 0, static_cast<std::size_t>(io.frames) * sizeof(float));
            continue;
        }
        for (std::int32_t i = 0; i < io.frames; ++i) out[i] = in[i] * gain_;
    }
}

}  // namespace adi::engine
