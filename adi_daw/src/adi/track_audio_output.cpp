// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/track_audio_output.hpp"

#include "adi/engine/plan.hpp"
#include "adi/row_capture.hpp"
#include "adi/store.hpp"
#include "adi/store_rows.hpp"
#include "adi/track_audio_input.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace adi {
namespace {
using rows::TrackAudioOutputMode;
constexpr std::string_view modeOp = "routing.setTrackAudioOutputMode";

bool isAudioOutputTrack(std::string_view kind) {
    return kind == "audio" || kind == "group" || kind == "return" || kind == "instrument" || kind == "midi";
}

std::string_view modeKey(TrackAudioOutputMode mode) {
    const auto index = static_cast<std::size_t>(mode);
    if (index >= rows::kTrackAudioOutputModeKeys.size())
        throw std::runtime_error("Unknown audio output mode.");
    return rows::kTrackAudioOutputModeKeys[index];
}

bool applyMode(OpContext& context, const Payload& payload, std::string& error) {
    try {
        if (!hasTrackAudioOutputStorage(context.store))
            throw std::runtime_error("Track output mode storage is unavailable.");
        const auto id = detail::signedInteger(payload.at("id"));
        const auto mode = payload.at("mode").get<std::string>();
        const auto& keys = rows::kTrackAudioOutputModeKeys;
        if (std::ranges::find(keys, std::string_view(mode)) == keys.end())
            throw std::runtime_error("Unknown audio output mode.");
        const auto ref = payload.value("ref", std::string{});
        if ((mode == "ext_out") != payload.contains("ref") ||
            (mode == "ext_out" && !rows::validOutputRef(ref)))
            throw std::runtime_error("Only Ext. Out takes a channel. Choose a mono channel or a stereo pair.");
        SQLite::Statement track(context.db, "SELECT kind FROM tracks WHERE id=?");
        track.bind(1, id);
        if (id <= 0 || !track.executeStep() || !isAudioOutputTrack(track.getColumn(0).getString()))
            throw std::runtime_error("Choose a track with an audio output.");
        // Back to Normal restores the edge to the parent, or a main route the
        // mode bypassed, which can close a loop. The other modes only remove
        // it. A later op of the same commit may route the track elsewhere (the
        // window's Audio To switches the mode back first, then moves the
        // route), so the journal judges the whole commit (`CommitLoopCheck`).
        if (mode == keys.front() && !context.replay) {
            context.loopRefusal = "This output would create a routing loop.";
            context.loopRefusalTrack = id;
        }
        if (mode == keys.front()) {
            SQLite::Statement erase(context.db, "DELETE FROM track_outputs WHERE track_id=?");
            erase.bind(1, id);
            erase.exec();
        } else {
            SQLite::Statement write(context.db, "INSERT INTO track_outputs(track_id,mode,output_ref) VALUES(?,?,?) "
                                                 "ON CONFLICT(track_id) DO UPDATE SET mode=excluded.mode,output_ref=excluded.output_ref");
            write.bind(1, id);
            write.bind(2, mode);
            if (!ref.empty()) write.bind(3, ref);
            else write.bind(3);
            write.exec();
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool inverseMode(OpContext& context, const Payload& payload, Payload& inverse, std::string& error) {
    try {
        if (!hasTrackAudioOutputStorage(context.store))
            throw std::runtime_error("Track output mode storage is unavailable.");
        const auto id = detail::signedInteger(payload.at("id"));
        SQLite::Statement row(context.db, "SELECT mode,output_ref FROM track_outputs WHERE track_id=?");
        row.bind(1, id);
        const auto previous = row.executeStep() ? row.getColumn(0).getString() : std::string(modeKey(TrackAudioOutputMode::Normal));
        inverse = {{"id", id}, {"mode", previous}};
        if (previous == "ext_out") inverse["ref"] = row.getColumn(1).getString();
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

constexpr Field modeFields[]{
    {"id", FieldType::Int, true, "Source track"},
    {"mode", FieldType::Text, true, "Audio output mode", rows::kTrackAudioOutputModeKeys},
    {"ref", FieldType::Text, false, "Ext. Out physical channel or stereo pair"},
};
const OpDescriptor modeOps[]{
    {modeOp, "Choose a track's audio output mode", Scope::Edit, EngineImpact::GraphRebuild,
     modeFields, false, false, applyMode, inverseMode, ""},
};
} // namespace

bool hasTrackAudioOutputStorage(const Store& store) { return store.db().tableExists("track_outputs"); }

std::span<const OpDescriptor> trackAudioOutputOps() { return modeOps; }

TrackAudioOutputEdit prepareTrackAudioOutputMode(const Store& store, std::span<const std::int64_t> sources,
                                               TrackAudioOutputMode mode, std::string_view ref) {
    TrackAudioOutputEdit edit;
    try {
        const auto key = modeKey(mode);
        if (mode == TrackAudioOutputMode::ExtOut ? !rows::validOutputRef(ref) : !ref.empty())
            throw std::runtime_error("Only Ext. Out takes a channel. Choose a mono channel or a stereo pair.");
        const std::set<std::int64_t> selected(sources.begin(), sources.end());
        if (selected.empty() || selected.size() != sources.size())
            throw std::runtime_error("Select distinct tracks to route.");
        if (mode != TrackAudioOutputMode::Normal && !hasTrackAudioOutputStorage(store))
            throw std::runtime_error("Track output mode storage is unavailable.");
        edit.candidate = rows::readModel(store);
        const auto before = engine::planGraph(edit.candidate);
        for (const auto id : selected) {
            const auto track = std::ranges::find(edit.candidate.tracks, id, &rows::Track::id);
            if (id <= 0 || track == edit.candidate.tracks.end() || !isAudioOutputTrack(track->kind))
                throw std::runtime_error("Choose a track with an audio output.");
            if (track->audioOutputMode == mode && track->outputRef == ref)
                continue;
            track->audioOutputMode = mode;
            track->outputRef = ref;
            OpRequest request;
            request.opType = modeOp;
            request.payload = {{"id", id}, {"mode", key}};
            if (!ref.empty()) request.payload["ref"] = ref;
            request.label = "Change Audio To";
            request.targetKind = "track";
            request.targetId = id;
            edit.requests.push_back(std::move(request));
        }
        if (!edit.requests.empty()) {
            const auto after = engine::planGraph(edit.candidate);
            // A loop through an Audio From that was already there does not
            // block another track's Audio To; the op asks the same.
            if (after.cycle || engine::addsLoopTrack(before.loopTracks, after))
                throw std::runtime_error("This output would create a routing loop.");
            for (const auto& problem : after.problems)
                if (std::ranges::find(before.problems, problem) == before.problems.end())
                    throw std::runtime_error(problem);
        }
        edit.ok = true;
    } catch (const std::exception& exception) {
        edit.requests.clear();
        edit.error = exception.what();
    }
    return edit;
}

} // namespace adi
