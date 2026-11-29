// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
// SC-483, the Sampler's layer list (parity rows 21 to 31): what Live's zone
// list does to its layers, as functions over the Sampler's zone table (the
// state stream "zones", src/adi/dsp/sampler.cpp) and its sample slots.
//
// The table functions work on the stream's own object, {"version":1,
// "zones":[{"slot":n,...}]}, ranges as positions (low, high, where the rise
// ends, where the fall begins): what a field they do not touch holds, and any
// field a newer build wrote, stays as it was. Each project edit is ONE journal
// batch of ordinary `device.loadState` ops (role "zones", and "sample:n" when
// a layer's sample moves), so it is one Undo step; no op type is new.
#include "adi/sample_slots.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>
namespace adi::sampler {
inline constexpr std::int32_t kLayerSlots = 32;
enum class RangeKind { Key, Velocity, Select };
/// A range as the stream writes it: low, high, where the rise ends, where the fall begins.
using Positions = std::array<std::int32_t, 4>;

/// The table a Sampler nobody shaped has.
[[nodiscard]] Payload freshTable();
/// The slot's object in the table, or {"slot": slot} when it is not listed.
[[nodiscard]] Payload layerOf(const Payload& table, std::int32_t slot);
/// The table with that slot's object replaced (listed in slot order).
[[nodiscard]] Payload withLayer(Payload table, Payload layer);
/// The table without that slot's object: the slot is a fresh zone again.
[[nodiscard]] Payload withoutLayer(Payload table, std::int32_t slot);
/// A layer's range of that kind (no field: the whole range, no fades).
[[nodiscard]] Positions rangeOf(const Payload& layer, RangeKind);

/// Row 24, Distribute Ranges Equally: the selected layers, in the order given,
/// share 0..127 in equal adjoining parts, without fades.
[[nodiscard]] Payload distributeEvenly(const Payload& table, std::span<const std::int32_t> slots, RangeKind);
/// Row 25, Distribute Ranges Around Root Key: each selected layer's key range
/// reaches halfway to the next root below and above it (the lower layer takes
/// the middle key of an odd gap); the lowest starts at 0, the highest ends at
/// 127, without fades. Layers with one root share one range.
[[nodiscard]] Payload distributeAroundRoots(const Payload& table, std::span<const std::int32_t> slots);
/// Row 30: of the candidates, the slots whose range of that kind is the same
/// (all four positions) as `slot`'s, `slot` included when it is a candidate.
[[nodiscard]] std::vector<std::int32_t> matchingRange(const Payload& table, std::int32_t slot,
                                                      RangeKind, std::span<const std::int32_t> candidates);
/// Row 23: the layer's own name ("name"); empty removes it, and the layer is
/// called by its sample's file name again.
[[nodiscard]] Payload renamed(const Payload& table, std::int32_t slot, std::string_view name);
/// A sample's peak on each channel (a mono sample gives both the same), over
/// the part of it between the fractions start and end. Reads the sample
/// state's own float backup ("source_f32le"); an empty slot peaks at 0.
[[nodiscard]] std::array<double, 2> samplePeaks(const Payload& sample, double start = 0, double end = 1);
/// Row 28, Normalize Volume: the layer's gain set so that its peak plays at
/// 0 dBFS (gain -90..24 dB). A silent layer keeps its gain.
[[nodiscard]] Payload normalizedGain(const Payload& table, std::int32_t slot, std::array<double, 2> peaks);
/// Row 29, Normalize Pan: the layer's pan set so that both channels peak
/// alike under the Sampler's pan law (each side times sqrt(1 -+ pan)).
[[nodiscard]] Payload normalizedPan(const Payload& table, std::int32_t slot, std::array<double, 2> peaks);

// ---- Project edits: each one batch, committed by commitSampleAssignment ----

/// The device's zone table as the project holds it (a fresh one without a row).
[[nodiscard]] Payload readZones(Store&, std::int64_t device);
/// The device's sample state of one slot (empty when the slot has no row).
[[nodiscard]] Payload readSample(Store&, std::int64_t device, std::int32_t slot);
/// Whether a slot holds a sample.
[[nodiscard]] bool filled(const Payload& sample);
/// A layer's name as the list shows it: its own, else its sample's file name.
[[nodiscard]] std::string layerName(Store&, const Payload& table, const Payload& sample, std::int32_t slot);
/// One zone-table edit: one device.loadState of "zones".
[[nodiscard]] PreparedSampleAssignment prepareZones(Store&, std::int64_t device, const Payload& table,
                                                    std::string_view label = "Edit Sampler Zones");
/// Row 21: the selected layers are deleted: their slots empty, their zones fresh.
[[nodiscard]] PreparedSampleAssignment prepareDeleteLayers(Store&, std::int64_t device,
                                                           std::span<const std::int32_t> slots);
/// Row 22: each selected filled layer is copied, sample and zone, into the
/// lowest empty slot. Refused when the slots run out.
[[nodiscard]] PreparedSampleAssignment prepareDuplicateLayers(Store&, std::int64_t device,
                                                              std::span<const std::int32_t> slots);
enum class SortBy { Name, Key, Velocity, Select };
/// Row 31: the filled layers, ordered by name (case-insensitive) or by the
/// low end of a range (then its high end), ascending or descending, move into
/// the filled slots in that order; empty slots stay where they are, and
/// equal layers keep their order.
[[nodiscard]] PreparedSampleAssignment prepareSortLayers(Store&, std::int64_t device, SortBy, bool descending);
/// Rows 28 and 29 over the project: the selected layers' gain, or pan, from their samples.
[[nodiscard]] PreparedSampleAssignment prepareNormalize(Store&, std::int64_t device,
                                                        std::span<const std::int32_t> slots, bool pan);
} // namespace adi::sampler
