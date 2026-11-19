// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Core.hpp"
#include <atomic>
#include <memory>
#include <optional>
#include <utility>

namespace adi::mix::carve {

struct ReductionFrame {
    std::uint64_t renderBlock = 0, transportRevision = 0;
    std::int64_t keyRoute = 0;
    std::optional<ReductionSnapshot> reduction;
};

// One serialized audio producer and one owner thread. All leases read through
// the owner and see the same latest complete frame. Audio never waits or owns
// the lease lifetime. Copies and calculation are requested only while leased.
class ReductionMailbox final {
  public:
    class Lease {
      public:
        Lease() = default;
        ~Lease() { reset(); }
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept
            : source_(std::move(other.source_)), epoch_(std::exchange(other.epoch_, 0)) {}
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                reset();
                source_ = std::move(other.source_);
                epoch_ = std::exchange(other.epoch_, 0);
            }
            return *this;
        }
        [[nodiscard]] explicit operator bool() const noexcept {
            return source_ && source_->observationEpoch() == epoch_;
        }
        [[nodiscard]] std::optional<ReductionFrame> read() const noexcept {
            return source_ ? source_->read(epoch_) : std::nullopt;
        }
        void reset() noexcept {
            if (source_)
                source_->unobserve(epoch_);
            source_.reset();
            epoch_ = 0;
        }

      private:
        friend class ReductionMailbox;
        Lease(std::shared_ptr<ReductionMailbox> source, std::uint64_t epoch) noexcept
            : source_(std::move(source)), epoch_(epoch) {}
        std::shared_ptr<ReductionMailbox> source_;
        std::uint64_t epoch_ = 0;
    };

    // Owner thread. Prepare/release and document source changes retire old leases.
    void setPrepared(bool prepared) noexcept {
        revokeObservers();
        prepared_ = prepared;
    }
    void revokeObservers() noexcept {
        demand_.store(0, std::memory_order_relaxed);
        observers_ = 0;
    }
    [[nodiscard]] static Lease observe(std::shared_ptr<ReductionMailbox> source) noexcept {
        if (!source || !source->prepared_)
            return {};
        if (source->observers_++ == 0) {
            if (++source->nextEpoch_ == 0)
                ++source->nextEpoch_;
            source->demand_.store(source->nextEpoch_, std::memory_order_relaxed);
        }
        const auto epoch = source->nextEpoch_;
        return Lease(std::move(source), epoch);
    }
    [[nodiscard]] std::uint64_t observationEpoch() const noexcept {
        return demand_.load(std::memory_order_relaxed);
    }

    // Audio side captures its demand epoch before doing optional observation.
    void publish(std::uint64_t epoch, const ReductionFrame &frame) noexcept {
        if (!epoch || epoch != observationEpoch())
            return;
        auto &slot = slots_[back_];
        slot.epoch = epoch;
        slot.frame = frame;
        back_ = middle_.exchange(back_ | ready, std::memory_order_acq_rel) & slotMask;
    }

  private:
    struct Slot {
        std::uint64_t epoch = 0;
        ReductionFrame frame;
    };
    // The writer and reader each own one distinct slot. An exchange gives up
    // only the caller's slot and acquires the middle one. Unread frames may be
    // replaced, but the writer can never touch a slot the owner is copying.
    static constexpr unsigned ready = 4, slotMask = 3;
    void unobserve(std::uint64_t epoch) noexcept {
        if (epoch != 0 && epoch == observationEpoch() && --observers_ == 0)
            revokeObservers();
    }
    [[nodiscard]] std::optional<ReductionFrame> read(std::uint64_t epoch) noexcept {
        if (!epoch || epoch != observationEpoch())
            return std::nullopt;
        if (middle_.load(std::memory_order_acquire) & ready)
            front_ = middle_.exchange(front_, std::memory_order_acq_rel) & slotMask;
        const auto &slot = slots_[front_];
        return slot.epoch == epoch ? std::optional{slot.frame} : std::nullopt;
    }

    bool prepared_ = false;
    std::size_t observers_ = 0;
    std::uint64_t nextEpoch_ = 0;
    std::atomic<std::uint64_t> demand_{0};
    Slot slots_[3]{};
    unsigned front_ = 0, back_ = 2;
    std::atomic<unsigned> middle_{1};
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
};

} // namespace adi::mix::carve
