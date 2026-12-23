// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/builtin_catalog.hpp"
#include "adi/device_presets.hpp"
#include <functional>

namespace adi::preset {
// SC-480. The presence of Low Cut distinguishes a full eleven-choice preset.
[[nodiscard]] bool hasFilterLowCut(const Preset &);

// SC-308. Attached children supply their current parameters and state. A
// false return means dormant, not a failed live capture (which must throw).
using ReadChild = std::function<bool(std::int64_t, Preset &)>;
// A chain preset selects one child. A track default keeps the entire rack.
Preset captureChain(const Store &, const rows::Model &, std::int64_t rack, std::optional<std::int64_t> chain,
                    const ReadChild &readChild = {});
using ResolvePlugin = std::function<std::optional<rows::PluginRef>(const Identity &, bool midi)>;
struct RackLoad {
    PreparedBuiltinInsert insert;
    std::vector<std::pair<std::int64_t, Preset>> settings;
};
RackLoad prepareTrackDefault(Store &, std::vector<OpRequest>, TrackDefault &, std::int64_t retainedDeviceId,
                             const ResolvePlugin &);
RackLoad prepareChain(Store &, Preset &, std::int64_t track, std::optional<std::int64_t> selected,
                      std::int64_t retainedDeviceId, const ResolvePlugin &);
} // namespace adi::preset
