// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/builtin_catalog.hpp"
#include "adi/device_presets.hpp"
#include <functional>

namespace adi::preset {
// SC-308. A rack's children can be dormant. Read their committed settings
// directly and keep the resources in the User Library, outside the song.
Preset captureChain(const Store &, const rows::Model &, std::int64_t rack, std::int64_t chain);
using ResolvePlugin = std::function<std::optional<rows::PluginRef>(const Identity &, bool midi)>;
struct RackLoad {
    PreparedBuiltinInsert insert;
    std::vector<std::pair<std::int64_t, Preset>> settings;
};
RackLoad prepareChain(Store &, Preset &, std::int64_t track, std::optional<std::int64_t> selected,
                      std::int64_t retainedDeviceId, const ResolvePlugin &);
} // namespace adi::preset
