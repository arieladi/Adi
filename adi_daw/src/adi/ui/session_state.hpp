// SPDX-License-Identifier: GPL-3.0-or-later
//
// Selection is session state (ADR-0021, UI-ARCHITECTURE §2): one per project, in
// Layer 3's `session_state`, never an op and never an input to one. The UI resolves
// it to literals when it builds an op; an op carries it only as the advisory
// `sel_before` of its transaction, so undo can put the selection back.
//
// One source of truth for every window. A window presents a copy per frame, as it
// presents one snapshot per frame, and writes go back through here.
#pragma once
#include "adi/ops.hpp"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
namespace adi {
class Store;
}
namespace adi::ui {
struct Selection {
    std::int64_t track = 0, clip = 0;
    // The far track of a time selection across tracks (Live 12 manual 6.9): the selection runs from
    // `track` to it in the lanes' order. 0, or `track` itself: the one track.
    std::int64_t toTrack = 0;
    // Tracks picked apart from the others with Ctrl/Cmd+click on their titles (Live: non-adjacent
    // tracks), selected besides `track` and the run to `toTrack`. A plain click lets them go.
    std::vector<std::int64_t> picked;
    // Clips picked apart from the selected one with Ctrl/Cmd+click (Live: "Select Multiple Items",
    // §42.5), selected besides `clip`. Anything that selects a clip, or none, lets them go.
    std::vector<std::int64_t> pickedClips;
    std::int64_t start = 0, end = 0; // a time selection, in ticks; start == end is none
    std::int64_t insert = 0;         // the insert marker
    bool marked = false;             // the insert marker has been placed
    void clearMaterial() {
        clip = 0;
        pickedClips.clear();
        start = end = insert;
    }
    bool operator==(const Selection &) const = default;
};
class SessionState {
  public:
    explicit SessionState(Store &);
    const Selection &selection() const noexcept { return selection_; }
    // Changes whenever the selection does, so a window knows to present it again.
    std::uint64_t generation() const noexcept { return generation_; }
    // The document's owner-thread hook for its active track, including the
    // initial selection read from the Store.
    void followSelectedTrack(std::function<void(std::int64_t)> change);
    // Always takes effect for this session; written to the file when it can be (a
    // read-only project keeps its selection in memory). False only on a write error.
    bool select(const Selection &, std::string &error);
    // In-memory reconciliation for frame() without touching SQLite (safe during Save As / Export).
    void reconcile(const Selection &);
    // The advisory blob for an op's `sel_before` (ADR-0021).
    Payload advisory() const;
    // After an undo: the selection the undone transaction recorded, if any.
    void restore(const Payload &);

  private:
    Store &store_;
    Selection selection_;
    std::function<void(std::int64_t)> trackChanged_;
    std::uint64_t generation_ = 1;
};
} // namespace adi::ui
