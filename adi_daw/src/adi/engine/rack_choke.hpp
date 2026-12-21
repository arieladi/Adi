// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/realize.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace adi::engine {

// DEV-04. The branch gate writes a tag at the hit sample. Read it immediately
// after the instrument, at the corresponding audio sample. Downstream
// effects can finish their own tails.
// The graph orders these two nodes. No cross-branch access on workers.
class RackChoke final : public Node {
public:
    bool processesDouble() const noexcept override { return true; }
    bool canProcessOnWorker() const noexcept override { return true; }
    std::int64_t tailSamples() const noexcept override { return 0; }
    const char* name() const noexcept override { return "drum choke"; }
    void process(const NodeIo& io) noexcept override {
        copy_.process(io);
        if (io.wide()) apply(io, io.out64);
        else apply(io, io.out);
    }
    void silenceTaps(const NodeIo& io) noexcept override { apply<float>(io, nullptr); }
    void prepare(double rate, std::int32_t maxFrames) override {
        if (maxFrames > 0 && static_cast<std::size_t>(maxFrames) > tags_.size())
            tags_.resize(static_cast<std::size_t>(maxFrames));
        // Budget events rather than samples: a long instrument delay does
        // not require a correspondingly long delay line. Never grow live.
        const auto capacity = static_cast<std::size_t>(std::max(8192, Graph::deriveEventCapacity(rate, maxFrames, 32)));
        if (capacity > pending_.size()) {
            std::vector<Pending> larger(capacity);
            for (std::size_t i = 0; i < count_; ++i)
                larger[i] = pending_[(head_ + i) % pending_.size()];
            pending_.swap(larger);
            head_ = 0;
        }
    }
    void reset() noexcept {
        gain_ = 1.0;
        step_ = 0.0;
        head_ = count_ = 0;
        tagged_ = false;
    }
    void begin(const NodeIo& io) noexcept {
        if (io.blockOffset == 0 || block_ != io.renderBlock) {
            block_ = io.renderBlock;
            gateArrival_ = io.inputArrival;
            tagged_ = false;
        }
    }
    enum class Tag : std::uint8_t { None, Choke, Attack };
    void tag(std::int32_t frame, Tag value) noexcept {
        const auto index = static_cast<std::size_t>(frame);
        if (index >= tags_.size()) return;
        if (!tagged_) {
            std::fill(tags_.begin(), tags_.end(), Tag::None);
            tagged_ = true;
        }
        tags_[index] = value;
    }
private:
    struct Pending {
        std::uint64_t due = 0;
        Tag action = Tag::None;
    };
    void schedule(Tag action, std::uint64_t due) noexcept {
        // If a shorter latency overtakes queued hits, the newer action
        // supersedes them. A full queue still keeps the final pad state.
        while (count_ && pending_[(head_ + count_ - 1) % pending_.size()].due >= due) --count_;
        // Repeating the same action cannot change the envelope again.
        if (count_ && pending_[(head_ + count_ - 1) % pending_.size()].action == action) return;
        if (count_ == pending_.size()) --count_;
        pending_[(head_ + count_) % pending_.size()] = {due, action};
        ++count_;
    }
    template<class T>
    void apply(const NodeIo& io, T* const* out) noexcept {
        const bool tagged = tagged_ && block_ == io.renderBlock;
        if (!tagged && count_ == 0 && gain_ == 1.0 && step_ == 0.0) return;
        // Use the active graph, never a plug-in query. Shared upstream
        // latency cancels, as does everything after this voice.
        const auto delay = static_cast<std::uint64_t>(std::max(0, io.inputArrival - gateArrival_));
        for (std::int32_t i = 0; i < io.frames; ++i) {
            const auto at = static_cast<std::size_t>(io.blockOffset + i);
            if (tagged && at < tags_.size() && tags_[at] != Tag::None)
                schedule(tags_[at], clock_ + delay);
            if (count_ && pending_[head_].due == clock_) {
                const auto action = pending_[head_].action;
                head_ = (head_ + 1) % pending_.size();
                --count_;
                if (action == Tag::Attack) {
                    gain_ = 1.0;
                    step_ = 0.0;
                } else if (action == Tag::Choke) {
                    // A8D-004: the first sample already falls, silence after 1 ms.
                    step_ = 1.0 / std::max(1.0, io.sampleRate * .001);
                }
            }
            ++clock_;
            if (step_ > 0.0) {
                gain_ = std::max(0.0, gain_ - step_);
                if (gain_ == 0.0) step_ = 0.0;
            }
            if (out && gain_ != 1.0)
                for (std::int32_t c = 0; c < io.channels; ++c)
                    out[c][at] *= static_cast<T>(gain_);
        }
    }
    MixNode copy_;
    std::vector<Tag> tags_;
    std::vector<Pending> pending_;
    std::size_t head_ = 0, count_ = 0;
    std::uint64_t clock_ = 0;
    std::int32_t gateArrival_ = 0;
    std::uint64_t block_ = 0;
    bool tagged_ = false;
    double gain_ = 1.0, step_ = 0.0;
};

} // namespace adi::engine
