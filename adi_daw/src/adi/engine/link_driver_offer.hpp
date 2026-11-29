// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/link_session.hpp"
#include "adi/engine/process.hpp"
#include <cstdint>
#include <optional>

namespace adi::engine {

enum class LinkCaptureClock : std::uint8_t { Supplied, Link };

// Owner and driver compare the whole value. The incarnation distinguishes a
// different adapter even if its serial and graph generation restart together.
struct LinkCaptureKey {
    std::uint64_t adapter = 0, serial = 0, generation = 0;
    std::int64_t capturedMicros = 0, boundaryTick = 0;
    std::optional<double> tempo;
    bool reset = false;
    LinkCaptureClock clock = LinkCaptureClock::Supplied;
    friend bool operator==(const LinkCaptureKey&, const LinkCaptureKey&) = default;
};

inline constexpr std::int64_t maximumLinkPreparationAge = 2'000'000;
inline constexpr std::int64_t linkCaptureClockLimit = std::int64_t{1} << 50;
[[nodiscard]] constexpr bool linkCaptureTimeInRange(std::int64_t micros) noexcept {
    return micros >= -linkCaptureClockLimit && micros <= linkCaptureClockLimit;
}

struct LinkAdmissionBasis {
    std::uint64_t publisher = 0, timing = 0, revision = 0;
    friend bool operator==(const LinkAdmissionBasis&, const LinkAdmissionBasis&) = default;
};

struct LinkDeferredIdentity {
    LinkCaptureKey request;
    LinkAdmissionBasis base;
};

enum class LinkDriverDecision : std::uint8_t { Hold, Reject, Admit };

// Borrows exactly one callback's observation. No borrowed data can enter an
// owner draft. The graph host may call this only with the still-audible basis.
struct LinkDriverOffer {
    const AudioIo& io;
    const LinkCaptureKey& pending;
    const LinkFrame& frame;
    const LinkCommand& command;
    LinkCaptureClock clock;
    double pendingPeerTempo;
    bool validInput, continuous, pendingStart, pendingStop;
    mutable bool rejectedPending = false;

    void noteRejection(const LinkCaptureKey& request) const noexcept {
        if (request == pending) rejectedPending = true;
    }

    [[nodiscard]] LinkDriverDecision decide(const LinkDeferredIdentity& candidate,
                                            LinkAdmissionBasis audible) const noexcept {
        const auto captured = frame.capturedMicros.value_or(frame.audibleMicros);
        if (!validInput || !frame.valid || !linkCaptureTimeInRange(captured))
            return LinkDriverDecision::Hold;
        const auto& request = candidate.request;
        if (!request.adapter || !request.serial || request.reset ||
            !linkCaptureTimeInRange(request.capturedMicros) || request.clock != clock ||
            request != pending || candidate.base != audible || !continuous)
            return LinkDriverDecision::Reject;
        // A rolling authored resume belongs to a still-disabled capture.
        // Its authority comes from the saved timeline rather than peer BPM.
        if (frame.enabled != request.tempo.has_value() || (frame.enabled && frame.tempo != pendingPeerTempo) ||
            command.transport == LinkTransport::Stop ||
            (frame.enabled && frame.startStopSync && !frame.requestedPlaying) || pendingStart || pendingStop)
            return LinkDriverDecision::Reject;
        if (captured - request.capturedMicros > maximumLinkPreparationAge)
            return LinkDriverDecision::Reject;
        if (captured < request.capturedMicros || command.requestBeat || command.transport == LinkTransport::Play ||
            (clock == LinkCaptureClock::Supplied && command.tempo != 0))
            return LinkDriverDecision::Hold;
        return LinkDriverDecision::Admit;
    }
};

} // namespace adi::engine
