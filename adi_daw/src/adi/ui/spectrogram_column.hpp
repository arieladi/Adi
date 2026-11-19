// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace adi::ui {

// Groups consecutive windows from one spectral stream. Reset when the source
// or transport epoch changes, even if the next stamp follows the previous one.
class SpectrogramColumnAccumulator {
  public:
    struct Column {
        std::int64_t firstWindowStart, lastWindowStart, firstWindowStamp;
        std::span<const float> binsDbfs;
    };

    // An invalid configuration leaves the previous configuration intact.
    bool prepare(std::size_t binCount, std::size_t groupSize, std::int64_t hop) noexcept {
        constexpr auto maxStamp = std::numeric_limits<std::int64_t>::max();
        if (binCount == 0 || binCount > bins_.max_size() || groupSize == 0 || hop <= 0 ||
            groupSize - 1 > static_cast<std::uint64_t>(maxStamp / hop))
            return false;
        try {
            bins_.resize(binCount);
        } catch (...) {
            return false;
        }
        groupSize_ = groupSize;
        hop_ = hop;
        reset();
        return true;
    }

    void reset() noexcept { count_ = 0; }

    // A wrong bin count or non-finite input breaks the group and skips that window.
    // Any other nonconsecutive start begins a new group. On completion, the
    // returned bins stay valid until the next append, prepare or destruction.
    std::optional<Column> append(std::int64_t start, std::span<const float> bins, std::int64_t stamp = 0) noexcept {
        if (groupSize_ == 0 || bins.size() != bins_.size()) {
            reset();
            return {};
        }
        constexpr auto maxStamp = std::numeric_limits<std::int64_t>::max();
        if (count_ != 0 && (lastStart_ > maxStamp - hop_ || lastStart_ + hop_ != start))
            reset();
        const bool firstInGroup = count_ == 0;
        if (firstInGroup) { firstStart_ = start; firstStamp_ = stamp; }
        for (std::size_t bin = 0; bin < bins.size(); ++bin) {
            const float value = bins[bin];
            if (!std::isfinite(value)) {
                reset();
                return {};
            }
            if (firstInGroup || bins_[bin] < value) bins_[bin] = value;
        }
        lastStart_ = start;
        if (++count_ != groupSize_) return {};
        reset();
        return Column{firstStart_, lastStart_, firstStamp_, bins_};
    }

  private:
    std::vector<float> bins_;
    std::size_t groupSize_ = 0, count_ = 0;
    std::int64_t hop_ = 0, firstStart_ = 0, lastStart_ = 0, firstStamp_ = 0;
};

} // namespace adi::ui
