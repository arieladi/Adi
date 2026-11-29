// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/link_driver_offer.hpp"

#include <atomic>
#include <cstdint>

namespace adi::engine {

// Graph lifetime owns the receipt. The validated driver slice and the
// serialized owner compete only for a pending receipt, before handover.
class LinkFirstSlice final {
public:
    LinkFirstSlice() = default;
    explicit LinkFirstSlice(LinkCaptureKey key) : request(key) {}
    const LinkCaptureKey request{};

    enum class State : std::uint8_t { Waiting, Rendering, Rendered, Rejected };
    [[nodiscard]] State state() const noexcept {
        return state_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool claim() noexcept { return transition(State::Waiting, State::Rendering); }
    [[nodiscard]] bool reject() noexcept { return transition(State::Waiting, State::Rejected); }
    [[nodiscard]] bool completed() noexcept { return transition(State::Rendering, State::Rendered); }

private:
    [[nodiscard]] bool transition(State prior, State next) noexcept {
        return state_.compare_exchange_strong(prior, next, std::memory_order_acq_rel);
    }
    static_assert(std::atomic<State>::is_always_lock_free);
    std::atomic<State> state_{State::Waiting};
};
} // namespace adi::engine
