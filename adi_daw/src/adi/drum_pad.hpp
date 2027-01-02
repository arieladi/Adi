// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/sample_slots.hpp"
#include "adi/builtin_catalog.hpp"
#include <span>

namespace adi {
inline constexpr char kDrumRackUid[] = "org.adidaw.builtin.drum-rack";
// A structural instrument. It has a Browser identity but no plug-in reference.
inline constexpr BuiltinInfo kDrumRackInfo{kDrumRackUid, "Drum Rack", "Instruments", "Instruments", 0, true, true, true};
struct DrumTarget {
    std::int64_t track, rack;
    int key;
    std::int64_t returnChain = 0;
};
[[nodiscard]] PreparedBuiltinInsert prepareDrumDevice(Store&, DrumTarget, const rows::PluginRef&,
    std::int64_t retainedDeviceId = 0, PluginInsertOptions = {});
namespace detail {
inline constexpr char kPadLayersUid[] = "org.adidaw.rack.instrument";
// Only for a chain that the same transaction creates or whose owner the caller verified.
[[nodiscard]] PreparedBuiltinInsert preparePadBuiltin(Store&, std::string_view uid, std::int64_t track,
    std::int64_t chain, std::int64_t retainedDeviceId);
}

[[nodiscard]] PreparedSampleAssignment prepareDrumSamples(Store&, std::int64_t track, std::int64_t rack,
    int firstKey, std::span<const std::filesystem::path> files, double rate, std::int64_t utc,
    audio::DecodeCache* = nullptr, std::int64_t retainedDeviceId = 0, bool layer = false, bool copyIn = true,
    std::stop_token = {}, std::string_view instrument = "org.adidaw.builtin.oneshot");
}
