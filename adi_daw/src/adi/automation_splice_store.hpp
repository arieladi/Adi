// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/automation_splice.hpp"
#include "adi/ops.hpp"
#include <string_view>

namespace adi {
struct OpTransactionInputs;
namespace clip_edit { class CopyIds; }
namespace edit { class RowEdits; class TimeMap; }
}
namespace adi::automation {
/// Absolute positions in the destination lane's declared native clock. No
/// projected sample positions or persistent IDs are accepted from the caller.
struct NativeSpliceKnot {
    AutomationPoint point{};
    std::optional<engine::CurveSlice> slice;
};
// Menu input and clipboard data use the source's scale. A stored ten-choice
// destination is promoted only by a point on the eleventh choice.
void mapFilterKnots(std::span<NativeSpliceKnot>, double (*convert)(double));
void stageFilterKnots(Store&, edit::RowEdits&, clip_edit::CopyIds&, std::int64_t,
                      std::span<NativeSpliceKnot>);
/// The floor an `automation_lanes` row is played from (engine::automationFloor,
/// SPEC §6.3.3): what an edit evaluates at a cut, so the cut plays as before.
[[nodiscard]] double laneFloor(const Payload &lane);
// SC-461. A same-track move reconnects the exposed line. At a boundary
// inside the old span the moved point itself ends that line.
enum class ClipMove { None, Vacate, Place, OverlapLeft, OverlapRight };
/// Add a replacement to the caller's row plan using its read snapshot and
/// shared ID allocator. Earlier staged replacements and new lanes are visible.
/// Optional guards describe the stored snapshot. Discard the plan on failure.
void stageEnvelopeSplice(Store &, edit::RowEdits &, clip_edit::CopyIds &, const edit::TimeMap &,
                         std::int64_t laneId, std::int64_t begin, std::int64_t end,
                         std::span<const NativeSpliceKnot> replacement, double sampleRate,
                         OpTransactionInputs *guards = nullptr,
                         std::size_t pointBudget = kSplicePointBudget,
                         ClipMove move = ClipMove::None);
/// Remove authored knots in the native half-open interval, leaving time in place (ADR-0283).
void stageEnvelopeDelete(Store &, edit::RowEdits &, clip_edit::CopyIds &, const edit::TimeMap &,
                         std::int64_t laneId, std::int64_t begin, std::int64_t end, double sampleRate);
struct PreparedEnvelopeSplice {
    bool ok = false;
    std::string error;
    std::vector<OpRequest> requests;
};
/// Owner-thread storage adapter for AU05. Explicit incoming values include
/// begin and end; no move/copy/delete material policy is selected here. Captures
/// complete lane/data/range/tempo rows in one read snapshot and returns one
/// sealed arranger.splice. Ordinary journal/submitter commit enforces the same
/// source/head/read-set guards. A rollback requires fresh preparation.
///
/// Only current AAUT v1/32-byte records are editable. Header flags and opaque
/// trailer/SQL columns survive; future layouts refuse before any write. Outside
/// original point IDs survive literally, incoming and guard IDs are fresh in
/// this stream; split range rows retain their identity on at most one piece.
/// With `beginsAt` or `endsAt`, no knot before or after that native time (nor its outer guard) is kept.
[[nodiscard]] PreparedEnvelopeSplice
prepareEnvelopeSplice(Store &, std::int64_t laneId, std::int64_t begin, std::int64_t end,
                      std::span<const NativeSpliceKnot> replacement, double sampleRate,
                      std::size_t pointBudget = kSplicePointBudget,
                      std::string_view label = "Replace Automation", std::optional<Payload> selection = {},
                      std::optional<std::int64_t> endsAt = {}, bool menuInput = false,
                      std::optional<std::int64_t> beginsAt = {});
/// One breakpoint cut into the segment of the lane's stream that holds `at` (native clock), strictly
/// between two points, at the value the engine plays there, as one sealed edit (SC-518). Both pieces
/// keep their part of the segment's curve in a retained range, so the lane plays as before; every
/// other point keeps its ID and every other range its row.
[[nodiscard]] PreparedEnvelopeSplice
prepareEnvelopeKnot(Store &, std::int64_t laneId, std::int64_t at, double sampleRate,
                    std::string_view label = "Add Breakpoint", std::optional<Payload> selection = {});
/// The Arrangement command's default tolerance as a fraction of the
/// displayed parameter range. Live's reduction tolerance is unmeasured.
inline constexpr double kSimplifyRelativeTolerance = .005;
/// Prepare one sealed edit in the lane's native clock, or return an empty
/// request list when no reduction fits. Existing endpoint identities and
/// authored curves outside the fitted intervals stay in place.
[[nodiscard]] PreparedEnvelopeSplice
prepareSimplifyEnvelope(Store &, std::int64_t laneId, std::int64_t begin, std::int64_t end,
                        double sampleRate, double maxValueError, std::optional<Payload> selection = {});
/// Vacate `[sourceBegin, sourceEnd]` and splice `replacement` into `[begin, end]` in one sealed edit.
[[nodiscard]] PreparedEnvelopeSplice
prepareEnvelopeMove(Store &, std::int64_t laneId, std::int64_t sourceBegin, std::int64_t sourceEnd,
                    std::int64_t begin, std::int64_t end, std::span<const NativeSpliceKnot> replacement,
                    double sampleRate, std::size_t pointBudget = kSplicePointBudget,
                    std::string_view label = "Move Automation Segment", std::optional<Payload> selection = {},
                    bool menuInput = false);
} // namespace adi::automation
