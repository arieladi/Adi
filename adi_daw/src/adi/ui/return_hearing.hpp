// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/engine/mixer.hpp"
#include "adi/engine/plan.hpp"
#include "adi/engine/snapshot.hpp"
#include <map>
#include <set>

namespace adi::ui {
// For views without a live Session. The attached window reads the actual
// strip gate, which also accounts for device sends and solo defeat.
inline bool returnHeard(const engine::Snapshot& snapshot, const engine::TrackNode& track) {
    if (snapshot.cue.cueMode)
        return track.id != snapshot.cue.projectReferenceTrack;
    bool anySolo = false;
    for (const auto &t : snapshot.tracks)
        if (t && t->soloed && t->id != snapshot.cue.projectReferenceTrack &&
            t->kind != "master" && t->kind != "vca") {
            anySolo = true;
            break;
        }
    if (!anySolo)
        return track.id != snapshot.cue.projectReferenceTrack;

    // Match MixerStrips::sync (ADR-0203 d3): plan the graph and run engine::hearing
    // over planned (non-cyclic) sends and active send automation rather than walking raw rows.
    rows::Model model;
    model.tracks.reserve(snapshot.tracks.size());
    std::int64_t syntheticMainId = 0;
    for (const auto &t : snapshot.tracks) {
        if (!t)
            continue;
        rows::Track row;
        row.id = t->id;
        if (t->parent != 0)
            row.parentId = t->parent;
        row.kind = t->kind;
        row.name = t->name;
        row.muted = false; // Activator is combined at the strip, as in MixerStrips::sync.
        row.soloed = t->soloed;
        row.audioOutputMode = t->audioOutputMode;
        row.outputRef = t->outputRef;
        row.returnSendTap = t->returnSendTap;
        row.midiTrackOutput = t->midiTrackOutput;
        row.audioInput = t->audioInput;
        row.monitorMode = t->monitorMode;
        row.recordArmed = t->recordArmed;
        row.frozen = t->frozen || t->frozenByGroup != 0;
        model.tracks.push_back(std::move(row));
        if (t->audioOutput) {
            rows::Routing mainRoute;
            mainRoute.id = --syntheticMainId;
            mainRoute.srcKind = "track";
            mainRoute.srcId = t->id;
            mainRoute.dstKind = "track";
            mainRoute.dstId = *t->audioOutput;
            mainRoute.kind = "main";
            mainRoute.origin = "user";
            mainRoute.enabled = true;
            model.routing.push_back(std::move(mainRoute));
        }
    }
    std::set<std::int64_t> seenSendLanes;
    std::map<std::int64_t, bool> automatedSendCarries;
    for (const auto &lane : snapshot.automationLanes) {
        if (!lane || lane->ownerKind != "routing" || lane->paramRef != "gain_db" ||
            lane->valueDomain != "real" || !lane->enabled)
            continue;
        // First enabled gain_db lane per send wins, even when overridden (matching bindStripAutomation).
        if (!seenSendLanes.insert(lane->ownerId).second || lane->overridden)
            continue;
        bool arrangementPoints = false;
        bool carries = false;
        for (const auto &env : lane->envelopes) {
            if (!env || env->points.empty())
                continue;
            if (!env->clipId)
                arrangementPoints = true;
            for (const auto &pt : env->points)
                carries = carries || pt.value > engine::kSilenceDb;
        }
        if (!arrangementPoints && lane->defaultValue > engine::kSilenceDb)
            carries = true;
        automatedSendCarries.emplace(lane->ownerId, carries);
    }
    for (const auto &s : snapshot.sends) {
        if (!s)
            continue;
        rows::Routing route;
        route.id = s->id;
        route.srcKind = s->sourceKind;
        route.srcId = s->sourceId;
        route.dstKind = s->destinationKind;
        route.dstId = s->destinationId;
        route.kind = "send";
        route.preFader = s->preFader;
        route.sendTap = s->sendTap;
        route.enabled = s->enabled;
        route.gainDb = s->gainDb;
        route.pan = s->pan;
        if (const auto it = automatedSendCarries.find(s->id); it != automatedSendCarries.end())
            route.gainDb = it->second ? 0.0 : engine::kSilenceDb;
        model.routing.push_back(std::move(route));
    }
    const engine::GraphPlan plan = engine::planGraph(model);
    engine::HearingFlags flags;
    flags.soloInPlace = snapshot.cue.soloInPlace;
    flags.soloIsCue = snapshot.cue.cueMode;
    flags.referenceTrack = snapshot.cue.projectReferenceTrack;
    const engine::Hearing hears = engine::hearing(model, plan, flags);
    const auto it = hears.track.find(track.id);
    return it != hears.track.end() ? it->second : true;
}
} // namespace adi::ui
