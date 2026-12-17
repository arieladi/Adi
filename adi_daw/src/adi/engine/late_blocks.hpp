// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "adi/engine/graph.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace adi::engine {

// One scope per physical device callback. Graph adoption and disk clip sources
// run on its driver thread. Worker timings join it only after the graph barrier.
struct BlockWork {
    BlockWork() noexcept : previous(current) { current = this; }
    ~BlockWork() { current = previous; }
    BlockWork(const BlockWork&) = delete;
    BlockWork& operator=(const BlockWork&) = delete;

    ProcessingPeaks peaks{};
    std::uint64_t rebuildNs = 0;
    bool disk = false;
    static inline thread_local BlockWork* current = nullptr;
private:
    BlockWork* previous;
};

enum class LateCause { Processing, Graph, Disk, Device };
struct LateBlock {
    LateCause cause = LateCause::Processing;
    std::int64_t sample = 0;
    std::int32_t frames = 0;
    std::uint64_t elapsedNs = 0, deadlineNs = 0, rebuildNs = 0;
    ProcessingPeaks peaks{};
};

class LateBlocks {
public:
    struct History {
        std::array<LateBlock, 8> blocks{}; // newest first
        std::size_t size = 0;
    };

    // Driver only. A silent buffer caused by missing data need not run over time.
    bool record(const AudioIo& io, std::uint64_t elapsedNs, std::uint64_t deadlineNs, const BlockWork& work) noexcept {
        LateCause cause = LateCause::Processing;
        if (io.unmeasuredInputGap || std::ranges::any_of(io.inputLoss.frames, [](InputLoss mark) {
                return mark != InputLoss::None;
            }))
            cause = LateCause::Device;
        else if (work.disk)
            cause = LateCause::Disk;
        else if (elapsedNs <= deadlineNs)
            return false;
        else if (work.rebuildNs >= elapsedNs - deadlineNs && work.rebuildNs > work.peaks.track.nanoseconds)
            cause = LateCause::Graph;
        append({cause, io.streamTimeSamples, io.frames, elapsedNs, deadlineNs, work.rebuildNs, work.peaks});
        return true;
    }

    void dropout(std::int64_t sample, std::int32_t frames) noexcept {
        append({LateCause::Device, sample, frames});
    }

    void reset() noexcept {
        latest_ = {};
        publish();
    }

    // One owner. Each side owns a private slot and trades it for the middle
    // slot in one exchange. Even a stalled window cannot stall the driver.
    const History& read() noexcept {
        if (middle_.load(std::memory_order_acquire) & ready)
            reader_ = middle_.exchange(reader_, std::memory_order_acq_rel) & ~ready;
        return slots_[reader_];
    }

private:
    void append(const LateBlock& entry) noexcept {
        latest_.size = std::min(latest_.size + 1, latest_.blocks.size());
        for (auto i = latest_.size - 1; i > 0; --i) latest_.blocks[i] = latest_.blocks[i - 1];
        latest_.blocks[0] = entry;
        publish();
    }
    void publish() noexcept {
        slots_[writer_] = latest_;
        writer_ = middle_.exchange(writer_ | ready, std::memory_order_acq_rel) & ~ready;
    }
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    static constexpr unsigned ready = 4;
    History latest_{};
    std::array<History, 3> slots_{};
    unsigned reader_ = 0, writer_ = 1;
    std::atomic<unsigned> middle_{2};
};

} // namespace adi::engine
