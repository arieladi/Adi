// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <chrono>
#include <cstdio>
#include <thread>

namespace adi::test {
// For owner-thread APIs that publish through poll/tick, not a condition
// variable. Always observe the event before checking the hang guard, even
// after a long descheduling. Never submit the operation a second time.
template <class Poll>
[[nodiscard]] bool waitForEvent(const char *event, Poll poll,
                                std::chrono::milliseconds guard = std::chrono::seconds(90)) {
    using Clock = std::chrono::steady_clock;
    const auto until = Clock::now() + guard;
    while (!poll()) {
        if (Clock::now() >= until) {
            std::fprintf(stderr, "Timed out after %lld ms waiting for %s\n",
                         static_cast<long long>(guard.count()), event);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
} // namespace adi::test
