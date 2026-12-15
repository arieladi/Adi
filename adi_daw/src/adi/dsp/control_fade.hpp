// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <utility>

namespace adi::dsp {
// Both paths own their storage before audio starts. Retarget at fade
// boundaries, coalescing edits to the same control during the previous fade.
template<class Path>
class ControlFade : public Path {
    using Key = typename Path::Param;
    Path old_;
    std::array<double, Path::Count> requested_{};
    std::bitset<Path::Count> pending_;
    std::size_t length_ = 1, left_ = 0;
    bool playing_ = false;

    void apply() noexcept {
        for (std::size_t i = 0; i < requested_.size(); ++i)
            if (pending_[i]) Path::set(static_cast<Key>(i), requested_[i]);
        pending_.reset();
    }

  public:
    void prepare(double rate) noexcept(noexcept(std::declval<Path&>().prepare(rate))) {
        apply();
        Path::prepare(rate);
        old_.prepare(rate);
        length_ = static_cast<std::size_t>(std::clamp(std::isfinite(rate) ? rate : 48000., 8000., 384000.) * .005);
        left_ = 0;
        playing_ = false;
    }
    void set(Key id, double value) noexcept {
        const auto i = static_cast<std::size_t>(id);
        if (i >= requested_.size() || !std::isfinite(value)) return;
        if (!playing_) return Path::set(id, value);
        requested_[i] = value;
        pending_[i] = true;
    }
    void process(const float* l, const float* r, float* outL, float* outR, std::size_t frames,
                 const float* sideL = nullptr, const float* sideR = nullptr) noexcept {
        std::array<float, 64> a{}, b{};
        while (frames) {
            if (!left_ && pending_.any()) {
                old_ = static_cast<const Path&>(*this);
                apply();
                this->beginTransition(old_);
                left_ = length_;
            }
            playing_ = true;
            const auto n = left_ ? std::min({frames, left_, a.size()}) : frames;
            if (left_) old_.process(l, r, a.data(), b.data(), n, sideL, sideR);
            Path::process(l, r, outL, outR, n, sideL, sideR);
            if (left_) {
                for (std::size_t i = 0; i < n; ++i) {
                    const double t = double(length_ - left_--) / double(length_);
                    outL[i] = static_cast<float>(a[i] + t * (outL[i] - a[i]));
                    outR[i] = static_cast<float>(b[i] + t * (outR[i] - b[i]));
                }
            }
            if (l) l += n;
            if (r) r += n;
            if (sideL) sideL += n;
            if (sideR) sideR += n;
            outL += n;
            outR += n;
            frames -= n;
        }
    }
};
} // namespace adi::dsp
