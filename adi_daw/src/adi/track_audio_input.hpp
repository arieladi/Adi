// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ops.hpp"
#include "adi/store_rows.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace adi {

[[nodiscard]] bool hasTrackAudioInputStorage(const Store&);
[[nodiscard]] bool supportsTrackAudioInputSource(std::string_view kind) noexcept;
[[nodiscard]] std::optional<engine::Tap> trackAudioTapFromKey(std::string_view key) noexcept;
[[nodiscard]] const char* trackAudioTapLabel(engine::Tap) noexcept;
[[nodiscard]] OpRequest setTrackAudioInput(std::int64_t destination, std::optional<rows::TrackAudioInput>);
[[nodiscard]] std::span<const OpDescriptor> trackAudioInputOps();

/// True when the song holds at least one Audio From route.
[[nodiscard]] bool storesTrackAudioInputs(const Store&);

/// Guards an op against closing a feedback loop through an Audio From route
/// (`engine::GraphPlan::cycleWithInputs`). Made before the op writes, it reads
/// which tracks are already on such a loop; `refuseAdded` after the write
/// throws when the write put another track on one (`engine::addsLoopTrack`).
/// So a loop already stored never blocks an unrelated edit, the edit that
/// clears it stays possible, and a second loop elsewhere is still refused. An
/// inactive guard (replay, or an op that cannot reach a loop) reads nothing.
class AudioLoopGuard {
public:
    AudioLoopGuard(const Store&, bool active);
    void refuseAdded(const char* error) const;
    /// The tracks the song has on a loop now that were not on one before.
    [[nodiscard]] std::vector<std::int64_t> addedLoopTracks() const;

private:
    const Store& store_;
    bool active_;
    std::vector<std::int64_t> before_;
};

/// For a commit that stored the song's first Audio From route, so that no
/// `AudioLoopGuard` was made before it: throws `error` when a track is now on
/// a loop through an Audio From. Such a loop cannot have been there before.
/// A loop of the plan's own (`cycle`) is left as the ops left it.
void refuseFirstAudioLoop(const Store&, const char* error);
/// The tracks on a loop through an Audio From, for a commit that stored the
/// song's first one: those not on a loop once every Audio From is left out.
[[nodiscard]] std::vector<std::int64_t> firstAudioLoopTracks(const Store&);

/// The ops that can add, move or bring back an edge the plan counts for
/// `GraphPlan::cycleWithInputs`, or one the realiser joins before an Audio
/// From route. Clip, mixer and parameter edits cannot, so they skip the check.
[[nodiscard]] bool movesAudioEdges(std::string_view op);

/// 1.31: whether a whole batch puts a track on a feedback loop through an
/// Audio From. The routing ops refuse one each, with their own sentence. This
/// asks once more for the batch, so an op that moves an edge without asking (a
/// track deleted, a device moved, a drum send) and a batch whose steps pass
/// alone cannot store one either. An op that removes or restores an edge which
/// a later op may replace (a route removed or switched off, a track's output
/// back to Normal) leaves its sentence in `OpContext::loopRefusal` and is
/// judged here. The journal asks this for each commit, and an agent's preview
/// asks it the same way, so the review shows what Apply refuses.
///
/// Make it inside the batch's transaction, before the first op. Call
/// `applied` after each op and `refuseAdded` after the last.
class CommitLoopCheck {
public:
    CommitLoopCheck(const Store&, std::span<const OpRequest> requests, std::span<const OpDescriptor* const> descs);
    /// Keeps each sentence an op left in `OpContext::loopRefusal`, after the
    /// op's name and with the track it touched, and clears it for the next op.
    void applied(std::string_view opType, OpContext&);
    /// Throws when the batch put a track on a loop that was not on one: with
    /// the first kept sentence whose track is on the added loop, else with
    /// "This edit would create a feedback loop.".
    void refuseAdded() const;

private:
    struct Refusal {
        std::string sentence;
        std::int64_t track = 0;
    };
    const Store& store_;
    bool asks_ = false;
    std::optional<AudioLoopGuard> loops_;
    std::vector<Refusal> refusals_;
};

/// True when giving `receiver` an Audio From `source` would put a track on a
/// feedback loop that `loopsBefore` (the song's `GraphPlan::loopTracks`) does
/// not hold: the test `routing.setTrackAudioInput` makes. Every tap counts the
/// same there, so a menu asks once for each source. `model` is changed for the
/// test and given back as it was.
[[nodiscard]] bool audioInputAddsLoop(rows::Model& model, std::span<const std::int64_t> loopsBefore,
                                      std::int64_t receiver, std::int64_t source);

} // namespace adi
