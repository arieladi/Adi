// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/automation_time_edit.hpp"
#include "adi/automation_splice_store.hpp"
#include "adi/automation_lanes.hpp"
#include "adi/clip_commands.hpp"
namespace adi::edit {
// The clip-relative envelope recorded into a single Arrangement run.
struct ClipEnvelopeRun { std::int64_t track, begin, end, sourceTick, loopBegin, loopEnd; };
void stageClipAutomation(Store&, RowEdits&, clip_edit::CopyIds&, const TimeMap& placement,
                         const TimeMap& source, const Payload& children, ClipEnvelopeRun, double rate);
// Owned clipboard data. Preparation remains inside the caller's read snapshot.
Payload copyAutomationTime(Store&,const TimeMap&,std::int64_t beginTicks,std::int64_t endTicks,
                           std::int64_t beginNanos,std::int64_t endNanos,double rate);
void pasteAutomationTime(Store&,RowEdits&,clip_edit::CopyIds&,const Payload&,
                        std::int64_t atTicks,std::int64_t ticks,std::int64_t atNanos,
                        std::int64_t nanos,double rate);
// A musical time selection in literal automation lanes, in display order.
struct AutomationRangeCopy {
    bool ok=false;
    std::string error;
    std::int64_t ticks=0;
    std::vector<Payload> envelopes;
};
[[nodiscard]] AutomationRangeCopy copyAutomationRange(Store&,std::span<const automation::LaneSpec>,
    std::int64_t begin,std::int64_t end,double rate);
[[nodiscard]] clip_edit::PreparedEdit prepareDeleteAutomationRange(Store&,std::span<const automation::LaneSpec>,
    std::int64_t begin,std::int64_t end,double rate);
[[nodiscard]] clip_edit::PreparedEdit preparePasteAutomationRange(Store&,const AutomationRangeCopy&,
    std::span<const automation::LaneSpec>,std::int64_t at,double rate);

// Display value bounds before the gesture, and the new bottom/top values at
// the left and right time edges. Equal maps at the two edges stretch vertically;
// different maps skew. Values are in the lane's own units.
//
// A fader's lane (a track's Volume, a send; engine::automationFloor) is drawn
// on the fader's scale (SC-513), so its points move by height on that scale
// (engine::faderHeight from the foot, minimum, to maximum): a knot keeps its
// place between the new bottom and top as the lane draws it. With
// `faderHeights` the four edges are such heights themselves, 0 at the foot and
// 1 at maximum, and may run past the lane as a dragged handle does.
struct AutomationValueTransform {
    double minimum=0,maximum=1;
    double leftMinimum=0,leftMaximum=1,rightMinimum=0,rightMaximum=1;
    bool faderHeights=false;
};

// With `pushLater` (Shift on a side handle, as in Live; SC-552) the envelope
// after the source span moves by the change of its end instead of being cut.
struct AutomationTransform {
    std::int64_t sourceBegin=0,sourceEnd=0,destinationBegin=0,destinationEnd=0;
    std::optional<AutomationValueTransform> values;
    bool pushLater=false;
};

// Transform one existing musical Arrangement envelope. Outside the combined
// source and destination span the splice preserves native rows and curve domains.
// A narrower destination holds its nearer transformed endpoint in vacated time.
[[nodiscard]] automation::PreparedEnvelopeSplice prepareAutomationTransform(
    Store&,std::int64_t laneId,const AutomationTransform&,double rate,
    std::string_view label="Transform Automation",std::optional<Payload> selection={});

// Independent material snapshot, including all global envelopes on the track.
void captureClipTargets(Store&,Payload& image);
void stageFilterClip(Store&, RowEdits&, clip_edit::CopyIds&, const Payload& image, bool finish);
bool remapClipTargets(Store&,Payload& image,Payload& envelopes,clip_edit::CopyIds&);
Payload copyAutomationMaterial(Store&,const TimeMap&,std::int64_t track,
                               clip_edit::TimePoint begin,clip_edit::TimePoint end,double rate);
// Replace the destination span, preserving its envelope outside both edges.
// An empty clipboard clears the selected span.
void placeAutomationMaterial(Store&,RowEdits&,clip_edit::CopyIds&,const TimeMap&,
                             std::int64_t track,clip_edit::TimePoint begin,clip_edit::TimePoint end,
                             const Payload& clipboard,double rate,
                             automation::ClipMove move=automation::ClipMove::None,bool deleteRange=false);
}
