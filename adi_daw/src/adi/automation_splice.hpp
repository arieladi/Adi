// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/blob.hpp"
#include "adi/engine/curves.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace adi::automation {
/// Owned decoded values in one lane's native clock. The owner supplies the
/// corresponding absolute sample positions from the same captured tempo map.
struct SpliceKnot {
    AutomationPoint point{};
    std::int64_t sample = 0;
    std::optional<engine::CurveSlice> slice;
    std::optional<double> beatPosition{};
};
struct SplicePosition {
    std::int64_t native = 0, sample = 0;
    std::optional<double> beatPosition{};
};
struct SpliceBounds {
    SplicePosition begin, end;
};
enum class SplicePart { Original, Replacement, Guard };
struct SpliceOrigin {
    SplicePart part = SplicePart::Guard;
    std::size_t index = 0;
    bool operator==(const SpliceOrigin &) const = default;
};
struct SplicedKnot {
    SpliceKnot knot;
    SpliceOrigin pointOrigin;
    /// Origin of an outgoing curve range, including a newly sliced domain.
    /// Two pieces can derive from one old range; its persistent ID may only
    /// survive on one piece. The owner allocates the other through CopyIds.
    std::optional<SpliceOrigin> rangeOrigin;
};
struct SplicePlan {
    bool ok = false;
    std::string error;
    std::vector<SplicedKnot> knots;
};
inline constexpr std::size_t kSplicePointBudget = 1u << 20;
/// Pure owner-side foundation for AU-05. Replace [begin,end), retaining the
/// old rendered curve outside it and incoming values inside it. Replacement
/// includes both exact boundary positions; its final knot is an incoming End
/// value, with no outgoing slice. Coincident guards preserve discontinuities.
///
/// Original/replacement IDs are values, never allocated or repaired here.
/// Guards have ID zero and distinct provenance, even beside legacy ID zero.
/// The owner assigns persistent point/range IDs and retains complete native
/// rows/header/trailer when assembling its single captured transaction. It
/// validates the AAUT layout before decoding; this API cannot carry unknown
/// record tails. No Store, SQL, settings, transport, file or callback access.
///
/// `laneFloor` is the lane's (engine::automationFloor): the values at the cuts
/// are the ones the engine plays (SPEC §6.3.3).
[[nodiscard]] SplicePlan planEnvelopeSplice(std::span<const SpliceKnot> original,
                                            double defaultValue, SpliceBounds,
                                            std::span<const SpliceKnot> replacement,
                                            std::size_t pointBudget = kSplicePointBudget,
                                            double laneFloor = engine::kNoFloor);
/// One knot cut into the segment that holds `at` strictly between its two points (SC-518). It takes
/// the value the segment plays there and the segment's curve and tension, and each piece keeps its
/// part of the segment's curve, so the envelope plays as before. Every other knot is retained. The
/// new knot's ID is zero and its origin is Replacement 0; the owner assigns its identity.
[[nodiscard]] SplicePlan planEnvelopeKnot(std::span<const SpliceKnot> original, SplicePosition at,
                                          std::size_t pointBudget = kSplicePointBudget,
                                          double laneFloor = engine::kNoFloor);
/// Simplify only whole segments whose authored endpoints are inside the bounds.
/// An empty successful plan means no point count reduction. On a lane with a
/// fader scale, the fit uses meter depth and bounds its error in dB. Runs
/// crossing a clamped end keep their original segments.
[[nodiscard]] SplicePlan planEnvelopeSimplification(std::span<const SpliceKnot> original,
                                                    SpliceBounds, double maxValueError,
                                                    std::size_t pointBudget = kSplicePointBudget,
                                                    double laneFloor = engine::kNoFloor);
} // namespace adi::automation
