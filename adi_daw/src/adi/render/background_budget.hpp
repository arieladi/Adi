// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <chrono>

namespace adi::render {

// Invoke once on the dedicated render worker. On Linux changing a thread's
// nice level is intentionally left in force until that worker exits.
[[nodiscard]] bool lowerCurrentWorkerPriority() noexcept;
[[nodiscard]] bool backgroundWorkerPriorityLowered() noexcept;

// Periodically leave a scheduling interval available to the live driver.
// Call between offline render blocks, outside an audio callback.
class BackgroundBudget {
public:
    void yieldIfNeeded() noexcept;

private:
    std::chrono::steady_clock::time_point next_ =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
};

} // namespace adi::render
