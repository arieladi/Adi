// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/render/background_budget.hpp"

#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(__linux__)
#include <cerrno>
#include <sys/resource.h>
#endif

namespace adi::render {
namespace {
thread_local bool lowered = false;

bool setBackgroundPriority() noexcept {
#if defined(_WIN32)
    const auto thread = GetCurrentThread();
    const auto current = GetThreadPriority(thread);
    return current != THREAD_PRIORITY_ERROR_RETURN &&
           (current <= THREAD_PRIORITY_BELOW_NORMAL ||
            SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL) != 0);
#elif defined(__APPLE__)
    return pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0) == 0;
#elif defined(__linux__)
    errno = 0;
    const int current = getpriority(PRIO_PROCESS, 0);
    return errno == 0 && (current >= 12 || setpriority(PRIO_PROCESS, 0, 12) == 0);
#else
    return false;
#endif
}
} // namespace

bool lowerCurrentWorkerPriority() noexcept {
    lowered = setBackgroundPriority();
    return lowered;
}

bool backgroundWorkerPriorityLowered() noexcept { return lowered; }

void BackgroundBudget::yieldIfNeeded() noexcept {
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_) {
        std::this_thread::sleep_for(1ms);
        next_ = std::chrono::steady_clock::now() + 2ms;
    }
}

} // namespace adi::render
