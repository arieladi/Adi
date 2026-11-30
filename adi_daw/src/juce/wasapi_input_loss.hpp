// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/input_loss.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace adi::device {
namespace wasapi {

struct PacketPosition {
    std::uint64_t first;
    bool valid;
    bool discontinuity;
};

struct PacketLoss {
    std::uint64_t missing = 0;
    engine::InputLoss first = engine::InputLoss::None;
};

// The native capture position is independent of the output callback clock.
// Inspecting a packet does not consume it. WASAPI can return the same packet
// again after ReleaseBuffer(0) while there is insufficient FIFO room.
class PacketClock {
public:
    [[nodiscard]] PacketLoss inspect(PacketPosition position) const noexcept {
        if (!seenPacket_) return {};
        if (position.valid && expected_) {
            if (position.first > *expected_) return {position.first - *expected_};
            if (position.first < *expected_) return {0, engine::InputLoss::Unmeasured};
            if (position.first == gapPacket_) return {};
        }
        return {0, position.discontinuity ? engine::InputLoss::Unmeasured : engine::InputLoss::None};
    }

    // Account only for Missing zeros already queued. If the packet is held
    // for a later callback, the next inspection sees the unqueued remainder.
    void addMissing(std::uint64_t frames, std::uint64_t nextPacket) noexcept {
        if (expected_ && frames <= std::numeric_limits<std::uint64_t>::max() - *expected_) {
            *expected_ += frames;
            gapPacket_ = nextPacket;
        } else {
            forgetPosition();
        }
    }

    void accept(PacketPosition position, std::uint32_t frames) noexcept {
        seenPacket_ = true;
        gapPacket_.reset();
        if (position.valid && frames <= std::numeric_limits<std::uint64_t>::max() - position.first)
            expected_ = position.first + frames;
        else
            forgetPosition();
    }

    // JUCE can emit a zero prefix if its input reservoir runs short. Its
    // native interval is unknown and may overlap a later position jump.
    void forgetPosition() noexcept {
        expected_.reset();
        gapPacket_.reset();
    }

private:
    std::optional<std::uint64_t> expected_;
    std::optional<std::uint64_t> gapPacket_;
    bool seenPacket_ = false;
};

// One byte beside each prepared PCM FIFO frame, plus a prepared callback
// view. JUCE supplies the same wrapped FIFO slices to both copies.
class LossBuffer {
public:
    void prepare(std::size_t reservoirFrames, std::size_t maxCallbackFrames) {
        reservoir_.assign(reservoirFrames, engine::InputLoss::None);
        callback_.assign(maxCallbackFrames, engine::InputLoss::None);
        frames_ = 0;
    }

    void write(std::size_t start, std::size_t frames, engine::InputLoss fill) noexcept {
        std::ranges::fill(std::span(reservoir_).subspan(start, frames), fill);
    }

    void flag(std::size_t start, engine::InputLoss loss) noexcept { reservoir_[start] = loss; }

    void beginCallback(std::size_t frames, std::size_t zeroPrefix) noexcept {
        frames_ = frames;
        std::ranges::fill(std::span(callback_).first(zeroPrefix), engine::InputLoss::Unmeasured);
    }

    void read(std::size_t start, std::size_t frames, std::size_t callbackOffset) noexcept {
        std::ranges::copy(std::span(reservoir_).subspan(start, frames),
                          std::span(callback_).subspan(callbackOffset, frames).begin());
    }

    void markSuppressedCallback() noexcept {
        if (frames_ > 0) callback_.front() = engine::InputLoss::Unmeasured;
    }

    [[nodiscard]] std::span<const engine::InputLoss> callback() const noexcept {
        return std::span(callback_).first(frames_);
    }

private:
    std::vector<engine::InputLoss> reservoir_, callback_;
    std::size_t frames_ = 0;
};

struct SkippedDelivery {
    std::int32_t frames = 0;
    bool unmeasured = false;
};

// JUCE may consume the prepared buffers while its callback lock is busy.
// This counts logical callback frames independently of native input packets.
class SkippedCallbacks {
public:
    void skip(std::int32_t frames) noexcept {
        if (!delivered_ || frames <= 0 || pending_.unmeasured) return;
        if (frames > std::numeric_limits<std::int32_t>::max() - pending_.frames)
            pending_ = {0, true};
        else
            pending_.frames += frames;
    }

    [[nodiscard]] SkippedDelivery deliver() noexcept {
        const auto result = pending_;
        pending_ = {};
        delivered_ = true;
        return result;
    }

private:
    SkippedDelivery pending_;
    bool delivered_ = false;
};

struct CallbackEvidence {
    std::span<const engine::InputLoss> input;
    std::int32_t skipped = 0;
};

inline constinit thread_local CallbackEvidence callbackEvidence{};

// Same-thread, borrowed for just this JUCE callback. No public JUCE type or
// ABI changes, and other backends always see the default empty span.
class ScopedInputLoss {
public:
    explicit ScopedInputLoss(std::span<const engine::InputLoss> loss, std::int32_t skipped = 0) noexcept
        : previous_(callbackEvidence) { callbackEvidence = {loss, skipped}; }
    ~ScopedInputLoss() { callbackEvidence = previous_; }
    ScopedInputLoss(const ScopedInputLoss&) = delete;
    ScopedInputLoss& operator=(const ScopedInputLoss&) = delete;

private:
    CallbackEvidence previous_;
};
} // namespace wasapi

[[nodiscard]] inline std::span<const engine::InputLoss> wasapiInputLoss() noexcept {
    return wasapi::callbackEvidence.input;
}

[[nodiscard]] inline std::int32_t wasapiSkippedFrames() noexcept {
    return wasapi::callbackEvidence.skipped;
}

} // namespace adi::device
