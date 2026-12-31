// SPDX-License-Identifier: GPL-3.0-or-later
#include "volume.hpp"
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#else
#include <cerrno>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
namespace adi::library {
bool lowerWorkerPriority() noexcept {
#if defined(_WIN32)
    return SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != 0;
#elif defined(__APPLE__)
    return pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0) == 0;
#else
    // A worker inherits its creator's niceness. Setting 10 on a thread
    // already at 15 would raise priority and normally fails without privilege.
    const auto thread = static_cast<id_t>(syscall(SYS_gettid));
    errno = 0;
    const int current = getpriority(PRIO_PROCESS, thread);
    return errno == 0 && (current >= 10 || setpriority(PRIO_PROCESS, thread, 10) == 0);
#endif
}
}
