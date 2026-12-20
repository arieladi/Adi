// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "adi/engine/graph.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace adi::engine {

// DEV-04. The branch gate writes a tag at the hit sample. The same branch's
// strip reads it after the instrument and effects, before post-fader sends.
// The graph orders these two nodes. No cross-branch access on workers.
class RackChoke {
public:
    void prepare(std::int32_t maxFrames) {
        if (maxFrames > 0 && static_cast<std::size_t>(maxFrames) > tags_.size())
            tags_.resize(static_cast<std::size_t>(maxFrames));
    }
    void reset() noexcept {
        gain_ = 1.0;
        step_ = 0.0;
        tagged_ = false;
    }
    void begin(const NodeIo& io) noexcept {
        if (io.blockOffset == 0 || block_ != io.renderBlock) {
            block_ = io.renderBlock;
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
    template<class T>
    void apply(const NodeIo& io, T* const* out) noexcept {
        const bool tagged = tagged_ && block_ == io.renderBlock;
        if (!tagged && gain_ == 1.0 && step_ == 0.0) return;
        for (std::int32_t i = 0; i < io.frames; ++i) {
            const auto at = static_cast<std::size_t>(io.blockOffset + i);
            if (tagged && at < tags_.size()) {
                const auto action = tags_[at];
                if (action == Tag::Attack) {
                    gain_ = 1.0;
                    step_ = 0.0;
                } else if (action == Tag::Choke) {
                    // Provisional short linear release until the A8D-004 reading.
                    step_ = 1.0 / std::max(1.0, io.sampleRate * .002);
                }
            }
            if (step_ > 0.0) {
                gain_ = std::max(0.0, gain_ - step_);
                if (gain_ == 0.0) step_ = 0.0;
            }
            if (out && gain_ != 1.0)
                for (std::int32_t c = 0; c < io.channels; ++c)
                    out[c][at] *= static_cast<T>(gain_);
        }
    }
private:
    std::vector<Tag> tags_;
    std::uint64_t block_ = 0;
    bool tagged_ = false;
    double gain_ = 1.0, step_ = 0.0;
};

} // namespace adi::engine
