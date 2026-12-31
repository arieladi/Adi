// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/audio/warp_map.hpp"
#include <algorithm>
#include <utility>
#include <vector>

namespace adi::engine {
// DF-W83. Store changes only. Until the first change the clip's original
// projection applies. The audio thread reads an immutable, ordered table.
template<class T> using LapChanges = std::vector<std::pair<double,T>>;
using WarpLaps = LapChanges<std::vector<WarpMarker>>;

template<class T>
const T& forLap(const LapChanges<T>& changes, double lap, const T& first) noexcept {
    if (changes.empty()) return first;
    const auto* begin = changes.data();
    const auto* next = std::upper_bound(begin,begin + changes.size(),lap,
        [](double n,const auto& change){ return n < change.first; });
    return next == begin ? first : next[-1].second;
}
} // namespace adi::engine
