// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace adi::gesture::detail { class ProducerFence; }

namespace adi::engine {

enum class ParamEventKind : std::uint8_t { Begin, Value, End, Cancel };
struct ParamEvent {
    std::int64_t deviceId = 0;
    std::int32_t paramIndex = 0;
    ParamEventKind kind = ParamEventKind::Value;
    double value = 0.0;
};
struct ParamEdit {
    std::int64_t deviceId = 0;
    std::int32_t paramIndex = 0;
    double before = 0.0;
    double after = 0.0;
    bool implicit = false;
};
struct ParameterTouch {
    std::int32_t index;
    std::uint64_t sequence;
};

enum class ParamActivityKind : std::uint8_t { Begin, Value, End, QuietEnd, Absorbed, Echo, Ignored };
/// Owned-consumer observation of one event or a synthetic quiet completion.
/// Its fence remains pinned by this capture until every prefix is transferred.
struct ParamActivity {
    ParamActivityKind kind = ParamActivityKind::Ignored;
    ParamEvent event;
    double before = 0, after = 0;
    bool implicit = false, afterNavigation = false;
    gesture::detail::ProducerFence* fence = nullptr;
};

/// ADR-0122 d11 / ADR-0110: capture only, never plugin calls or store ops.
/// One producer may publish at a time. A ring-owned bounded atomic admission
/// refuses concurrent SDK entry and latches its source fault; it never waits.
/// This admission is shared by every retained binding that names this ring.
/// All other methods, including stats(), belong to a single consumer thread.
/// Caller supplies monotonic milliseconds. Events carry no timestamp: their
/// lastValueMs is the drain time at which the consumer observes them.
/// The per-parameter table grows only on the consumer: drain discovers events;
/// seed and expectEcho may register a parameter before its first event. push
/// never accesses that table or allocates.
/// Modulation and automation playback must never be submitted by the glue.
class ParamEditCapture {
public:
    // capacity is the number of usable slots; zero rejects every event.
    // Negative capacity or negative/NaN settings throw invalid_argument.
    explicit ParamEditCapture(std::int32_t capacity);
    bool push(const ParamEvent&) noexcept;
    bool push(const ParamEvent&, gesture::detail::ProducerFence*) noexcept;
    /// Owner only, before publishing a binding that supplies this raw fence.
    void retainFence(std::shared_ptr<gesture::detail::ProducerFence>);
    std::size_t drainLifecycle(std::int64_t nowMs, std::vector<ParamEdit>&,
                               std::vector<ParamActivity>&, bool absorb = false, bool finishOpen = false);
    void seed(std::int64_t deviceId, std::int32_t paramIndex, double value);
    void expectEcho(std::int64_t deviceId, std::int32_t paramIndex, double value,
                    std::int64_t nowMs);
    /// Consumer: a UI drag can send several values before an asynchronous
    /// plug-in answers. Keep up to 256 recent expected echoes within the TTL.
    /// expectEcho retains its original replace/rearm contract.
    void expectAdditionalEcho(std::int64_t deviceId, std::int32_t paramIndex,
                              double value, std::int64_t nowMs);
    void cancelEcho(std::int64_t deviceId, std::int32_t paramIndex);
    /// Consumer: discard an already-drained gesture while retaining expected echoes.
    void discardGesture(std::int64_t deviceId, std::int32_t paramIndex);
    /// Consumer: cancel already-drained gesture state. Queued producer events
    /// remain queued. ParamOps uses this for its synchronous UI capture only.
    void cancel(std::int64_t deviceId, std::int32_t paramIndex);
    std::size_t drain(std::int64_t nowMs, std::vector<ParamEdit>& out);
    /// ADR-0142: the drain for an interval in which the plugin signalled a
    /// state change (a preset load). Explicit gestures that END in it are
    /// still edits; every ungestured edit open at the end of it is ABSORBED:
    /// no edit, `last` moves to where it went, and the state snapshot the
    /// caller takes next carries the change.
    std::size_t drainAbsorbing(std::int64_t nowMs, std::vector<ParamEdit>& out);
    /// ADR-0154: the parameter most recently touched in the plug-in's own
    /// window -- Live's "temporary entry" and the Master Focus Dial's target
    /// (ADR-0130). Updated by a drain; -1 before any touch. An echo of our own
    /// set is not a touch, and neither is a preset's broadcast absorbed into a
    /// snapshot (drainAbsorbing), unless it was inside an explicit gesture.
    [[nodiscard]] std::int32_t lastTouched() const noexcept {
        return touches_.empty() ? -1 : touches_.back().index;
    }
    /// Owner-only sequence of the latest native touch, including repeat
    /// touches of the same parameter. Zero means no current touch.
    [[nodiscard]] std::uint64_t lastTouchSequence() const noexcept {
        return touches_.empty() ? 0 : touches_.back().sequence;
    }
    /// Chronological native touches owned by this capture. Adjacent touches
    /// of the same parameter keep their newest sequence. A drain or attachment
    /// change can invalidate the span.
    [[nodiscard]] std::span<const ParameterTouch> recentTouches() const noexcept { return touches_; }
    /// A new instance can reuse a ring for outstanding capture ownership.
    /// Its predecessor's events no longer supply the latest touch.
    void clearLastTouch() noexcept;
    void setQuietMs(std::int64_t ms);
    void setEchoTtlMs(std::int64_t ms);
    void setEchoTolerance(double tol);
    struct Stats {
        std::int64_t pushed = 0, dropped = 0, edits = 0, implicitEdits = 0,
                     echoesSwallowed = 0, guardsExpired = 0, strayBegins = 0,
                     strayEnds = 0, unseeded = 0, absorbed = 0;
    };
    // Consumer snapshot; the returned reference is refreshed by the next call.
    // `pushed` and `dropped` are the producer's, copied in only WHEN this is
    // called: a pointer held across pushes reads stale values (ADR-0141).
    // pushed counts accepted events. dropped counts rejected push attempts.
    [[nodiscard]] const Stats& stats() const noexcept;
    /// Consumer-only snapshot: events published after a drain's boundary may
    /// already be included in stats().pushed while still waiting in the ring.
    [[nodiscard]] bool hasPendingEvents() const noexcept {
        return read_.load(std::memory_order_relaxed) != write_.load(std::memory_order_acquire);
    }
    /// Consumer-only: true when a drained native gesture is currently open on this parameter.
    [[nodiscard]] bool isOpen(std::int64_t deviceId, std::int32_t paramIndex) const noexcept;

private:
    struct Parameter {
        struct Echo { double value = 0.0; std::int64_t armedMs = 0; };
        bool known = false, open = false, implicit = false, hasValue = false;
        bool guarded = false, tracked = false;
        bool promoteEarlierActivity = false; // scratch for an absorbing drain's reverse pass
        double last = 0.0, before = 0.0, after = 0.0, echo = 0.0;
        std::int64_t lastValueMs = 0, armedMs = 0;
        std::vector<Echo> echoes; // consumer only; never inspected by push
    };
    using Key = std::pair<std::int64_t, std::int32_t>;
    struct Maintenance {
        Key key;
        Parameter* parameter;
    };
    void track(const Key&, Parameter&);
    void close(const Key&, Parameter&, std::vector<ParamEdit>&);
    std::size_t drainImpl(std::int64_t nowMs, std::vector<ParamEdit>& out, bool absorb,
                          std::vector<ParamActivity>* activity = nullptr, bool finishOpen = false);
    struct Slot {
        ParamEvent event;
        gesture::detail::ProducerFence* fence = nullptr;
        bool afterNavigation = false;
    };
    std::vector<Slot> ring_; // one additional sentinel slot
    std::vector<std::shared_ptr<gesture::detail::ProducerFence>> fenceOwners_;
    std::atomic<std::size_t> read_{0}, write_{0};
    std::atomic_flag producerActive_ = ATOMIC_FLAG_INIT;
    // Only the producer writes these counters; no contended RMW or retry loop.
    std::atomic<std::int64_t> pushed_{0}, dropped_{0};
    std::map<Key, Parameter> parameters_;
    // Map entries stay in place. Only armed echoes and open implicit gestures
    // need clock-driven work. Keep key order for simultaneous completions.
    std::vector<Maintenance> maintenance_;
    bool maintenanceOrdered_ = true;
    std::int64_t quietMs_ = 150, echoTtlMs_ = 500;
    std::vector<ParameterTouch> touches_;
    std::uint64_t touchSequence_ = 0;
    std::size_t priorAttachmentEvents_ = 0;
    double echoTolerance_ = 1e-6;
    mutable Stats stats_{};
};

} // namespace adi::engine
