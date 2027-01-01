// SPDX-License-Identifier: GPL-3.0-or-later
//
// Step 7.1: the UI's two seams, headless. ADR-0180 d2, ADR-0050 d3, ADR-0124.
//
// No JUCE, no window, no component. `SnapshotReader` is tested against a
// HAND-BUILT `Snapshot` with no Store at all, which is the point of the
// no-committed-state rule: if the read half needs a database to be exercised,
// the shell above it will need one too.
//
// The check that matters most is `outlivesItsOwner`. The read half exists
// because the obvious implementation -- hold the publisher's pointer -- is a
// use-after-free, and an earlier draft of this file's header did exactly that.
// That check builds a snapshot, hands a reader its own owning reference, drops
// every other reference, and then reads. It passes here and would be a
// use-after-free under the design this one replaced.

#include "temp_directory.hpp"
#include "return_project_fixture.hpp"

#include "adi/automation_lanes.hpp"
#include "adi/clip_commands.hpp"
#include "adi/engine/project_view.hpp"
#include "adi/engine/realize.hpp"
#include "adi/history.hpp"
#include "adi/ops.hpp"
#include "adi/store.hpp"
#include "adi/ui/fade_edits.hpp"
#include "adi/ui/op_submitter.hpp"
#include "adi/ui/arrangement_geometry.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/audio/wav_file.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/textproj.hpp"
#include "adi/ui/loop_edits.hpp"
#include "adi/ui/meters.hpp"
#include "adi/ui/shared_analysis.hpp"
#include "adi/ui/midi_tracks.hpp"
#include "adi/ui/range_edits.hpp"
#include "adi/ui/meter_edits.hpp"
#include "adi/ui/momentary_latch.hpp"
#include "adi/ui/tap_tempo.hpp"
#include "adi/ui/tempo_edits.hpp"
#include "adi/ui/time_ruler.hpp"
#include "adi/ui/reference_audition.hpp"
#include "adi/ui/session_state.hpp"
#include "adi/ui/send_edits.hpp"
#include "adi/row_ids.hpp"
#include "adi/ui/audio_drop.hpp"
#include "adi/ui/automation_mode.hpp"
#include "adi/ui/automation_override.hpp"
#include "adi/ui/snapshot_reader.hpp"
#include "adi/ui/track_edits.hpp"
#include "adi/ui/routing_commit.hpp"
#include "adi/ui/return_hearing.hpp"
#include "adi/ui/track_order.hpp"
#include "adi/ui/track_tree.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <array>

#include <cstdio>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace adi;

int g_checks = 0, g_failures = 0;

void check(bool cond, const std::string& what) {
    ++g_checks;
    if (!cond) { ++g_failures; std::printf("  FAIL  %s\n", what.c_str()); }
}
void section(const char* s) { std::printf("[%s]\n", s); }

// A requires-expression only substitutes in a dependent context, so the "this
// member must not exist" checks below need a template to hang on.
template <typename T>
concept HasPublish = requires(T& t) { t.publish(); };
template <typename T>
concept HasCollect = requires(T& t) { t.collect(); };
template <typename T>
inline constexpr bool kHasPublish = HasPublish<T>;
template <typename T>
inline constexpr bool kHasCollect = HasCollect<T>;

// --- the hand-built snapshot -------------------------------------------------

ui::SnapshotPtr makeSnapshot(std::uint64_t seq, int sampleRate,
                             std::vector<std::pair<std::int64_t, bool>> tracks) {
    auto s = std::make_shared<engine::Snapshot>();
    s->seq = seq;
    s->sampleRate = sampleRate;
    auto tempo = std::make_shared<engine::TempoMap>();
    tempo->events.push_back(engine::TempoEvent{0, 120.0, 0});
    s->tempo = tempo;
    for (const auto& [id, soloed] : tracks) {
        auto t = std::make_shared<engine::TrackNode>();
        t->id = id;
        t->name = "track " + std::to_string(id);
        t->soloed = soloed;
        s->tracks.push_back(std::move(t));
    }
    return s;
}

// --- SnapshotReader ----------------------------------------------------------

void theWrongThingDoesNotCompile() {
    section("a component cannot store a reader (UI-ARCHITECTURE.md)");
    static_assert(!std::is_copy_constructible_v<ui::SnapshotReader>);
    static_assert(!std::is_move_constructible_v<ui::SnapshotReader>);
    static_assert(!std::is_copy_assignable_v<ui::SnapshotReader>);
    static_assert(!std::is_move_assignable_v<ui::SnapshotReader>);
    static_assert(!std::is_default_constructible_v<ui::SnapshotReader>);
    check(true, "SnapshotReader is neither copyable nor movable");

    // The read half must not have grown a publish path. ADR-0180 d2 and the
    // plan both say nothing in adi::ui publishes; this pins it so that adding
    // one later fails the build rather than a review.
    static_assert(!kHasPublish<ui::SnapshotReader>);
    static_assert(!kHasCollect<ui::SnapshotReader>);
    check(true, "SnapshotReader has neither publish() nor collect()");
}

void invalidReaderAnswersEmpty() {
    section("a reader before the first publication");
    const ui::SnapshotReader r{nullptr};
    check(!r.valid(), "invalid");
    check(!static_cast<bool>(r), "falsey");
    check(r.seq() == 0, "seq is 0");
    check(r.sampleRate() == 0, "sampleRate is 0");
    check(r.tempo() == nullptr, "tempo is null");
    check(r.get() == nullptr, "get() is null");
    check(r.trackCount() == 0, "no tracks");
    check(r.tracks().empty(), "tracks() is an empty range, not a crash");
    check(r.findTrack(1) == nullptr, "findTrack finds nothing");
    check(!r.anySoloed(), "nothing is soloed");
}

void readsTheModel() {
    section("a reader over a hand-built snapshot -- no Store");
    const auto snap = makeSnapshot(7, 44100, {{10, false}, {20, true}});
    const ui::SnapshotReader r{snap};
    check(r.valid(), "valid");
    check(r.seq() == 7, "carries the publication's seq");
    check(r.sampleRate() == 44100, "sampleRate");
    check(r.trackCount() == 2, "two tracks");
    check(r.tempo() != nullptr && r.tempo()->events.size() == 1, "tempo map is readable");
    check(r.findTrack(10) != nullptr, "finds track 10");
    check(r.findTrack(10) != nullptr && r.findTrack(10)->name == "track 10", "and it is the right one");
    check(r.findTrack(999) == nullptr, "does not find a track that is not there");
    check(r.anySoloed(), "sees the soloed track");
    check(r.get() == snap.get(), "get() is the same object, not a copy");

    const auto quiet = makeSnapshot(8, 48000, {{10, false}});
    const ui::SnapshotReader r2{quiet};
    check(!r2.anySoloed(), "anySoloed is false when none is");
}

void onePublicationIsCheckable() {
    section("ADR-0050 d3: every component in one drain reads ONE snapshot");
    const auto snap = makeSnapshot(3, 48000, {{1, false}});
    const ui::SnapshotReader a{snap};
    const ui::SnapshotReader b{snap};
    check(a.sameAs(b) && b.sameAs(a), "two readers over one publication are identical");

    const auto other = makeSnapshot(4, 48000, {{1, false}});
    const ui::SnapshotReader c{other};
    check(!a.sameAs(c), "readers over different publications are not");
    check(a.seq() != c.seq(), "and the skew is visible in the seq");
}

void outlivesItsOwner() {
    section("the reader owns what it reads -- the use-after-free that was");
    // Build a snapshot, give the reader its own owning reference, then drop
    // every other reference. A design that held the publisher's raw pointer
    // reads freed memory here; this one reads its own root.
    std::unique_ptr<ui::SnapshotReader> reader;
    std::uint64_t seqBefore = 0;
    {
        auto snap = makeSnapshot(42, 96000, {{5, true}});
        seqBefore = snap->seq;
        check(snap.use_count() == 1, "one reference before the reader");
        reader = std::make_unique<ui::SnapshotReader>(snap);
        check(snap.use_count() == 2, "the reader took its own reference");
        snap.reset();   // the publisher, the cell, everyone else: gone
    }
    check(reader->valid(), "still valid after every other reference is gone");
    check(reader->seq() == seqBefore, "still the same publication");
    check(reader->sampleRate() == 96000, "still reads its fields");
    check(reader->trackCount() == 1, "still reads its tracks");
    check(reader->findTrack(5) != nullptr, "still resolves a track");
    check(reader->findTrack(5) != nullptr && reader->findTrack(5)->name == "track 5",
          "and the track's own storage is alive too");
    check(reader->anySoloed(), "and its nodes are intact");
}

// --- OpSubmitter -------------------------------------------------------------

std::unique_ptr<Store> freshProject(const fs::path& p) {
    StoreError err = StoreError::Ok;
    auto st = Store::createEmpty(p, err);
    if (st) st->db().exec("INSERT INTO project(id,name) VALUES (1,'Untitled')");
    return st;
}

OpRequest trackCreate(std::int64_t id, const char* name) {
    OpRequest r;
    r.opType = "track.create";
    r.payload = {{"id", id}, {"kind", "audio"}, {"name", name}};
    r.label = std::string("Create ") + name;
    r.targetKind = "track";
    r.targetId = id;
    return r;
}

std::int64_t countTracks(Store& s) {
    SQLite::Statement st(s.db(), "SELECT COUNT(*) FROM tracks");
    return st.executeStep() ? st.getColumn(0).getInt64() : -1;
}

void submitsOneOp() {
    section("one op, one undo step");
    adi::test::TempDirectory temp("ui_seams", "one");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    const auto r = sub.submit(trackCreate(1, "Drums"));
    check(r.ok, "submit succeeded");
    check(static_cast<bool>(r), "and is truthy");
    check(r.txnId != 0, "carries a transaction id");
    check(r.seqs.size() == 1, "one op, one seq");
    check(r.error.empty(), "no error");
    check(!r.stale, "not stale");
    check(countTracks(*store) == 1, "the track is in the project");
}

void batchIsOneUndoStep() {
    section("a batch is ONE undo step, and reverts as one");
    adi::test::TempDirectory temp("ui_seams", "batch");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    std::vector<OpRequest> batch{trackCreate(1, "Drums"), trackCreate(2, "Bass")};
    batch[0].selBefore = Payload{{"tracks", Payload::array()}};
    batch[1].selBefore = Payload{{"tracks", Payload::array({1})}};

    const auto r = sub.submit(std::move(batch));
    check(r.ok, "batch committed");
    check(r.seqs.size() == 2, "two ops");
    check(countTracks(*store) == 2, "both tracks exist");

    check(sub.canUndo(), "there is something to undo");
    const auto step = sub.nextUndo();
    check(step.has_value(), "and the history can describe it");
    check(step && step->opCount == 2, "ONE undo step covering both ops");
    check(step && step->txnId == r.txnId, "and it is the transaction we committed");

    const auto undone = sub.undo();
    check(undone.ok, "undo applied");
    check(countTracks(*store) == 0, "both tracks went together");

    const auto redone = sub.redo();
    check(redone.ok, "redo applied");
    check(countTracks(*store) == 2, "and both came back together");
}

// The submitter relies on this and deliberately does not re-implement it: a
// planted defect showed that stripping selBefore in the submitter changed
// nothing, because ops.cpp writes the column only for i == 0. What is checked
// here is therefore the JOURNAL's guarantee, which is the contract the
// submitter leans on -- not the submitter's own behaviour.
void selBeforeOnlyOnTheFirst() {
    section("ADR-0021: the journal records sel_before on the FIRST op only");
    adi::test::TempDirectory temp("ui_seams", "sel");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    std::vector<OpRequest> batch{trackCreate(1, "A"), trackCreate(2, "B")};
    batch[0].selBefore = Payload{{"tracks", Payload::array()}};
    batch[1].selBefore = Payload{{"tracks", Payload::array({1})}};
    const auto r = sub.submit(std::move(batch));
    check(r.ok, "committed");

    SQLite::Statement st(store->db(),
        "SELECT COUNT(*) FROM ops WHERE txn_id = ? AND sel_before IS NOT NULL");
    st.bind(1, r.txnId);
    const auto withSel = st.executeStep() ? st.getColumn(0).getInt64() : -1;
    check(withSel == 1, "exactly one op in the transaction carries sel_before");
}

void emptyBatchWritesNothing() {
    section("an empty batch is a no-op, not an error and not an undo entry");
    adi::test::TempDirectory temp("ui_seams", "empty");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    const auto r = sub.submit(std::vector<OpRequest>{});
    check(r.ok, "reports success");
    check(r.txnId == 0, "opened no transaction");
    check(r.seqs.empty(), "wrote no ops");

    check(!sub.canUndo(), "and left nothing to undo");
}

void stampsTheActor() {
    section("the submitter says who acted, without a call site repeating it");
    adi::test::TempDirectory temp("ui_seams", "actor");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter agent(*store, view, Actor::Agent, "adi-vst");
    check(agent.actor() == Actor::Agent, "the submitter reports its actor");
    const auto r = agent.submit(trackCreate(1, "Agent track"));
    check(r.ok, "committed");

    SQLite::Statement st(store->db(), "SELECT actor, actor_detail FROM ops WHERE txn_id = ?");
    st.bind(1, r.txnId);
    const bool got = st.executeStep();
    check(got, "the op was logged");
    if (got) {
        check(st.getColumn(0).getString() == std::string(toString(Actor::Agent)),
              "logged as the agent, not as the user");
        check(st.getColumn(1).getString() == "adi-vst", "with the detail it was given");
    }
}

void aRefusedOpWritesNothing() {
    section("a refused op reports why, and leaves no trace");
    adi::test::TempDirectory temp("ui_seams", "refuse");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    OpRequest bad;
    bad.opType = "track.create";
    bad.payload = {{"id", 1}};   // no `kind`, which the catalogue requires
    const auto r = sub.submit(std::move(bad));
    check(!r.ok, "refused");
    check(!r.error.empty() || !r.issues.empty(), "and said why");
    check(countTracks(*store) == 0, "no track was written");

    check(!sub.canUndo(), "and no undo entry was left behind");
}


// --- the ADR-0201 refresh contract -------------------------------------------

void everyWriteRefreshesTheView() {
    section("ADR-0201: a successful write rebuilds the view, a refused one does not");
    adi::test::TempDirectory temp("ui_seams", "refresh");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);

    check(view.generation() == 0, "nothing published before the first write");
    check(view.current() == nullptr, "and current() is null");
    check(!ui::SnapshotReader{view.current()}.valid(), "a reader over it is simply invalid");

    const auto a = sub.submit(trackCreate(1, "Drums"));
    check(a.ok, "committed");
    check(view.generation() == 1, "the commit refreshed the view");
    check(a.generation == 1, "and the result reports the generation it produced");
    {
        const ui::SnapshotReader r{view.current()};
        check(r.valid(), "the frame now has a snapshot");
        check(r.trackCount() == 1, "which contains the new track");
        check(r.findTrack(1) != nullptr, "by id");
    }

    // A refused op must not burn a generation: nothing was written, so telling
    // every component to re-read would be a lie about the project moving.
    OpRequest bad;
    bad.opType = "track.create";
    bad.payload = {{"id", 2}};   // no `kind`
    const auto refused = sub.submit(std::move(bad));
    check(!refused.ok, "refused");
    check(refused.generation == 0, "a refused write reports no generation");
    check(view.generation() == 1, "and did NOT refresh the view");

    const auto undone = sub.undo();
    check(undone.ok, "undo applied");
    check(view.generation() == 2, "undo refreshed the view too");
    check(ui::SnapshotReader{view.current()}.trackCount() == 0, "and the track is gone from it");

    const auto redone = sub.redo();
    check(redone.ok, "redo applied");
    check(view.generation() == 3, "redo refreshed the view too");
    check(ui::SnapshotReader{view.current()}.trackCount() == 1, "and the track is back");
}

void aSubmitterFollowsTheSessionsOverrides() {
    section("N26: every refresh the submitter makes carries the session's overridden lanes");
    adi::test::TempDirectory temp("ui_seams", "overrides");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    check(sub.submit(trackCreate(1, "Drums")).ok, "a track to own a lane");
    automation::LaneSpec spec;
    spec.id = 7;
    spec.ownerKind = "track";
    spec.ownerId = 1;
    spec.paramRef = "volume";
    spec.paramName = "Volume";
    spec.valueDomain = "real";
    spec.unit = "dB";
    check(sub.submit(automation::createLane(spec)).ok, "and a lane on its volume");
    auto overriddenInView = [&] {
        const auto current = view.current();
        const auto* lane = current ? current->findAutomationLane(7) : nullptr;
        return current && current->automationOverridden && lane && lane->overridden;
    };
    check(view.current() && view.current()->findAutomationLane(7) != nullptr && !overriddenInView(),
          "without a session's set, the offline view: nothing overridden");

    // The set stands for the session's own (Session::overriddenLanes), read at each refresh.
    std::set<std::int64_t> overridden{7};
    sub.followOverrides(overridden);
    check(!overriddenInView(), "following the set rebuilds nothing by itself (the document reconciles)");
    check(sub.submit(trackCreate(2, "Bass")).ok && overriddenInView(),
          "the next commit's refresh marks the snapshot and the lane overridden");
    check(sub.undo().ok && overriddenInView(), "so does an undo's refresh");
    check(sub.redo().ok && overriddenInView(), "and a redo's");
    overridden.clear();
    check(sub.submit(trackCreate(3, "Keys")).ok && !overriddenInView() && view.current()->findAutomationLane(7) != nullptr,
          "the set cleared (Re-Enable Automation): the next refresh reads nothing overridden, the lane still there");
    OpRequest bad;
    bad.opType = "track.create";
    bad.payload = {{"id", 4}};
    overridden.insert(7);
    const auto generation = view.generation();
    check(!sub.submit(bad).ok && view.generation() == generation && !overriddenInView(),
          "a refused write refreshes nothing, so the set is not read either");
}

void aFrameKeepsItsSnapshot() {
    section("ADR-0201: a snapshot a frame holds never changes under it");
    adi::test::TempDirectory temp("ui_seams", "frame");
    auto store = freshProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    check(sub.submit(trackCreate(1, "Drums")).ok, "first track");

    // The frame takes ONE reference and every component shares it (ADR-0050 d3,
    // closed by ADR-0201 d2). A commit lands while the frame is still drawing.
    const ui::SnapshotReader frame{view.current()};
    const ui::SnapshotReader alsoThisFrame{view.current()};
    check(frame.sameAs(alsoThisFrame), "two components in one frame read one snapshot");
    check(frame.trackCount() == 1, "the frame sees one track");

    check(sub.submit(trackCreate(2, "Bass")).ok, "a second track commits mid-frame");
    check(frame.trackCount() == 1, "the frame STILL sees one track");
    check(frame.findTrack(2) == nullptr, "and cannot see the new one");
    check(view.generation() == 2, "while the view has moved on");

    const ui::SnapshotReader nextFrame{view.current()};
    check(nextFrame.trackCount() == 2, "the next frame sees both");
    check(!frame.sameAs(nextFrame), "and is a different publication");
}


// --- A2: a prepared batch through the submitter (ADR-0153) -------------------
//
// The engine prepares an edit as ops plus the head it expects, and its own
// helper commits it. The submitter's part is what `submit` does around a
// commit: the stamp, the refresh, `stale` and `headFound`. These checks pin
// that, and the one op of the window's own that may ride on the end.

// A project with one audio clip, as test_clip_edit.cpp builds it. Store::create
// seeds the project row and the tempo map a clip edit reads.
constexpr std::int64_t kClipTicks = 5765760;
constexpr std::int64_t kHalfTicks = kClipTicks / 2;

std::unique_ptr<Store> clipProject(const fs::path& p) {
    StoreError err = StoreError::Ok;
    auto st = Store::create(p, err);
    if (!st) return st;
    st->db().exec("INSERT INTO tracks(id,kind,name) VALUES(21,'audio','Guitar')");
    st->db().exec("INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks) VALUES(7,21,'audio',0,5765760)");
    return st;
}

/// The clip's length in ticks, or -1 when there is no such clip.
std::int64_t clipLength(Store& s, std::int64_t id) {
    SQLite::Statement st(s.db(), "SELECT length_ticks FROM clips WHERE id = ?");
    st.bind(1, id);
    return st.executeStep() ? st.getColumn(0).getInt64() : -1;
}

bool clipMuted(Store& s, std::int64_t id) {
    SQLite::Statement st(s.db(), "SELECT muted FROM clips WHERE id = ?");
    st.bind(1, id);
    return st.executeStep() && st.getColumn(0).getInt64() != 0;
}

/// Split clip 7 in half; the right part becomes clip `rightId`.
clip_edit::PreparedEdit splitInHalf(Store& s, std::int64_t rightId) {
    return clip_edit::prepareSplit(s, 7, rightId, {0, kHalfTicks}, 48000);
}

/// How many ops of transaction `txnId` are stamped agent/adi-vst, as the
/// agent submitter above stamps them.
std::size_t stampedRows(Store& s, std::int64_t txnId) {
    SQLite::Statement st(s.db(),
                         "SELECT COUNT(*) FROM ops WHERE txn_id = ? AND actor = ? AND actor_detail = 'adi-vst'");
    st.bind(1, txnId);
    st.bind(2, std::string(toString(Actor::Agent)));
    return st.executeStep() ? static_cast<std::size_t>(st.getColumn(0).getInt64()) : 0;
}

void aPreparedBatchCommitsAsOneStep() {
    section("A2: a prepared batch whose head still matches commits as ONE step and refreshes once");
    adi::test::TempDirectory temp("ui_seams", "prepared");
    auto store = clipProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    check(view.generation() == 0, "nothing published before the first write");

    auto split = splitInHalf(*store, 17);
    check(split.ok, "the engine prepared the split");
    check(split.options.expectHead.has_value(), "with the head it expects (ADR-0153)");
    const auto prepared = split.requests.size();
    check(prepared > 0, "and it is more than nothing");

    const auto r = sub.commitPrepared(std::move(split), &clip_edit::commitPrepared);
    check(r.ok, "committed");
    check(!r.stale, "not stale");
    check(r.txnId != 0, "in a transaction");
    check(r.seqs.size() == prepared, "every prepared op, and nothing else");
    check(view.generation() == 1, "the commit refreshed the view once");
    check(r.generation == 1, "and the result reports the generation it produced");
    check(clipLength(*store, 7) == kHalfTicks, "the clip was cut at the split");
    check(clipLength(*store, 17) == kHalfTicks, "and the right part is a clip");

    const auto step = sub.nextUndo();
    check(step.has_value(), "the history can describe it");
    check(step && step->txnId == r.txnId, "as the transaction we committed");
    check(step && static_cast<std::size_t>(step->opCount) == prepared, "ONE undo step covering the batch");
    check(sub.undo().ok, "undo applied");
    check(clipLength(*store, 7) == kClipTicks && clipLength(*store, 17) == -1, "and the clip is whole again");
    check(view.generation() == 2, "undo refreshed the view");
}

void aPreparedBatchTakesOneOpOfTheWindows() {
    section("A2: the window's one op rides on the end of the batch, stamped like the rest");
    adi::test::TempDirectory temp("ui_seams", "appended");
    auto store = clipProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter agent(*store, view, Actor::Agent, "adi-vst");

    auto split = splitInHalf(*store, 17);
    check(split.ok, "the engine prepared the split");
    const auto prepared = split.requests.size();

    // E1's case: 0 over a clip's right edge splits it and deactivates the part
    // inside, in one undo step. The deactivation is the window's own op.
    OpRequest mute;
    mute.opType = "clip.setMute";
    mute.payload = {{"id", 17}, {"muted", true}};
    mute.label = "Deactivate Clip";
    mute.targetKind = "clip";
    mute.targetId = 17;
    const auto r = agent.commitPrepared(std::move(split), &clip_edit::commitPrepared, std::move(mute));
    check(r.ok, "committed");
    check(r.seqs.size() == prepared + 1, "the split's ops plus the window's, in one transaction");
    check(clipLength(*store, 17) == kHalfTicks, "the right part is a clip");
    check(clipMuted(*store, 17), "and it is deactivated");
    check(!clipMuted(*store, 7), "the left part is not");
    check(stampedRows(*store, r.txnId) == prepared + 1,
          "every op of the transaction, the window's included, is stamped as submit stamps");

    const auto step = agent.nextUndo();
    check(step && static_cast<std::size_t>(step->opCount) == prepared + 1, "ONE undo step");
    check(agent.undo().ok, "undo applied");
    check(clipLength(*store, 7) == kClipTicks && clipLength(*store, 17) == -1, "and takes both back together");
}

void aHelperOwnedBatchIsStampedThroughItsRequests() {
    section("A2: a batch the helper owns is stamped through its requests, detail included (E5's form)");
    adi::test::TempDirectory temp("ui_seams", "owned");
    auto store = clipProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter agent(*store, view, Actor::Agent, "adi-vst");

    // commitMaterial's shape: the helper takes the edit it was given, not a
    // batch the submitter hands it. The requests are in reach, so they are
    // stamped before the helper runs, as `MaterialEdit::edit.requests` will be.
    auto split = splitInHalf(*store, 17);
    check(split.ok, "the engine prepared the split");
    const auto prepared = split.requests.size();
    const auto r = agent.commitPrepared(split.requests, [&split](Store& s, Actor a) {
        return clip_edit::commitPrepared(s, split, a);
    });
    check(r.ok, "committed");
    check(r.seqs.size() == prepared, "every prepared op, and nothing else");
    check(stampedRows(*store, r.txnId) == prepared,
          "every row of the transaction carries the agent and its detail");
    check(r.generation == 1 && view.generation() == 1, "the commit refreshed the view once");
    check(clipLength(*store, 17) == kHalfTicks, "and the right part is a clip");
}

void aStalePreparedBatchIsRefused() {
    section("A2: with the head moved, a prepared batch is refused as stale; nothing written or refreshed");
    adi::test::TempDirectory temp("ui_seams", "stale");
    auto store = clipProject(temp.path() / "p.adi");
    if (!store) { check(false, "store created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);

    auto split = splitInHalf(*store, 17);
    check(split.ok, "the engine prepared the split");

    // Another edit lands first, as a second window or an agent would.
    const auto moved = sub.submit(trackCreate(22, "Bass"));
    check(moved.ok, "an intervening edit committed");
    check(view.generation() == 1, "and refreshed the view");

    // The helper-only form, for a batch whose ops the helper keeps.
    const auto r = sub.commitPrepared([&split](Store& s, Actor a) { return clip_edit::commitPrepared(s, split, a); });
    check(!r.ok, "refused");
    check(r.stale, "as stale");
    check(r.headFound.has_value(), "with the head it found");
    check(r.headFound && !moved.seqs.empty() && *r.headFound == moved.seqs.back(),
          "which is the intervening edit's last op");
    check(r.generation == 0, "a refused write reports no generation");
    check(view.generation() == 1, "and did NOT refresh the view");
    check(clipLength(*store, 7) == kClipTicks && clipLength(*store, 17) == -1, "nothing was written");
    const auto step = sub.nextUndo();
    check(step && step->txnId == moved.txnId, "the history's top is still the edit that moved the head");
}

void aHelpersRefusalLeavesTheView() {
    section("A2: a helper's refusal (another source file) leaves the view as it was");
    adi::test::TempDirectory temp("ui_seams", "elsewhere");
    auto here = clipProject(temp.path() / "here.adi");
    auto there = clipProject(temp.path() / "there.adi");
    if (!here || !there) { check(false, "stores created"); return; }

    engine::ProjectView view;
    ui::OpSubmitter sub(*here, view);
    check(sub.submit(trackCreate(22, "Bass")).ok, "a first edit here");
    check(view.generation() == 1, "published the view");

    // Prepared on the other project, committed against this one: the helper's
    // own check, not the journal's.
    auto split = splitInHalf(*there, 17);
    check(split.ok, "the engine prepared the split there");
    const auto r = sub.commitPrepared(std::move(split), &clip_edit::commitPrepared);
    check(!r.ok, "refused");
    check(!r.error.empty(), "and said why");
    check(r.stale && !r.headFound,
          "stale with no head found: the file, not the head, so E1 can word the two apart");
    check(r.generation == 0, "a refused write reports no generation");
    check(view.generation() == 1, "the view is as it was");
    check(clipLength(*here, 17) == -1 && clipLength(*there, 17) == -1, "neither project was written");

    // A prepared batch with nothing in it is a no-op, as an empty submit is:
    // success, no transaction, no refresh.
    auto empty = splitInHalf(*here, 17);
    check(empty.ok, "a batch prepared here");
    empty.requests.clear();
    const auto none = sub.commitPrepared(std::move(empty), &clip_edit::commitPrepared);
    check(none.ok, "an empty prepared batch reports success");
    check(none.seqs.empty() && none.txnId == 0, "opened no transaction");
    check(none.generation == 0 && view.generation() == 1, "and did not refresh the view");
    check(clipLength(*here, 7) == kClipTicks, "the clip is untouched");
}

}  // namespace

void projectViewTree() {
    section("Bitwig's project view: groups in groups, a view keeps Main (Master Reference 10)");
    // Figure 32's project: Drums holds Clap/Snare/Rimshot and Hats; Body holds Bass, Synths and
    // Fx And Hits, which holds Rises and Hits; Main last.
    const adi::ui::TrackTree tree({{1, 0, true, false, 0x40e0e0, "Drums", 0},
                                   {2, 1, false, false, 0, "Clap/Snare/Rimshot", 0},
                                   {3, 1, false, false, 0, "Hats & Percs", 1},
                                   {4, 0, true, false, 0xe080c0, "Body", 1},
                                   {5, 4, false, false, 0, "Bass", 0},
                                   {6, 4, false, false, 0, "Synths", 1},
                                   {7, 4, true, false, 0x4080ff, "Fx And Hits", 2},
                                   {8, 7, false, false, 0, "Rises", 0},
                                   {9, 7, false, false, 0, "Hits", 1},
                                   {10, 0, false, true, 0, "Main", 0}});
    const auto groups = tree.groups();
    check(groups.size() == 3 && groups[0].id == 1 && groups[0].depth == 0 && groups[1].id == 4 &&
              groups[1].depth == 0 && groups[2].id == 7 && groups[2].depth == 1 &&
              groups[2].row->name == "Fx And Hits",
          "the groups in the arrangement's order, each with how deep it sits");
    check(tree.shows(7) == std::set<std::int64_t>{7, 8, 9, 10}, "a group shows itself, what is in it, and Main");
    check(tree.shows(4) == std::set<std::int64_t>{4, 5, 6, 7, 8, 9, 10}, "and what is in the groups inside it");
    check(tree.shows(0).size() == 10, "0 is the whole project");
    check(tree.isGroup(7) && !tree.isGroup(8) && !tree.isGroup(99), "only a group is a group");
    // A parent that loops back must not hang the window.
    const adi::ui::TrackTree loop({{1, 2, true, false, 0, "a", 0}, {2, 1, true, false, 0, "b", 0}});
    check(loop.groups().size() == 2 && loop.shows(1).count(2) == 1, "a loop in the parents ends the walk");
    // Until the snapshot carries groups (N6), every track stands alone.
    const adi::ui::TrackTree alone({{1, 0, false, false, 0, "Main", 0}, {2, 0, false, false, 0, "Track", 0}});
    check(alone.groups().empty() && alone.shows(0).size() == 2, "without groups, nothing to choose");
}

void projectViewRowsFromTheSnapshot() {
    section("the tracks' tree from the snapshot (#299; the project file until then)");
    adi::test::TempDirectory temp("ui_seams", "rows");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    auto create = [&sub](std::int64_t id, const char* kind, const char* name, std::int64_t parent) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        if (parent != 0) r.payload["parent"] = parent;
        r.label = "Create track";
        return sub.submit(std::move(r)).ok;
    };
    check(create(1, "master", "Main", 0) && create(2, "group", "Body", 0) && create(3, "group", "Fx And Hits", 2) &&
              create(4, "audio", "Hits", 3) && create(5, "midi", "Lead", 0),
          "Main, Body holding Fx And Hits holding Hits, and Lead alone");
    const ui::SnapshotReader reader(view.current());
    std::vector<ui::TrackRow> rows;
    ui::rowsFromSnapshot(reader, rows);
    auto row = [&rows](std::int64_t id) -> const ui::TrackRow* {
        for (const auto& r : rows)
            if (r.id == id) return &r;
        return nullptr;
    };
    check(rows.size() == reader.tracks().size() && rows.size() == 5, "a row for every track the snapshot shows");
    bool inOrder = true;
    for (std::size_t i = 0; i < rows.size(); ++i)
        inOrder = inOrder && rows[i].id == reader.tracks()[i]->id;
    check(inOrder, "in the snapshot's order");
    check(row(1) && row(1)->main && !row(1)->group && row(2) && row(2)->group && row(2)->parent == 0 && row(3) &&
              row(3)->group && row(3)->parent == 2 && row(4) && row(4)->parent == 3 && !row(4)->group && row(5) &&
              !row(5)->main && row(5)->parent == 0 && row(4)->name == "Hits",
          "each with what it sits in, and whether it is a group or Main");
    const ui::TrackTree tree(rows);
    check(tree.groups().size() == 2 && tree.shows(3) == std::set<std::int64_t>{1, 3, 4},
          "the tree: Fx And Hits shows itself, Hits and Main");

    // Live's order (UI-ARCHITECTURE §4, manual 18.3): each group, then what it holds; Main last.
    ui::TrackOrder order;
    auto places = [&order] {
        std::vector<std::pair<std::int64_t, std::uint32_t>> out;
        for (const auto& p : order.places()) out.emplace_back(p.id, p.depth);
        return out;
    };
    order.build(reader, rows);
    check(order.fits(reader) && places() == std::vector<std::pair<std::int64_t, std::uint32_t>>{
                                              {2, 0}, {3, 1}, {4, 2}, {5, 0}, {1, 0}},
          "the order: Body, Fx And Hits inside it, Hits inside that, Lead, then Main");
    check(order.places()[2].parent == 3 && order.places()[1].group && order.places()[4].main &&
              reader.tracks()[order.places()[2].at]->id == 4,
          "each place knows its group, whether it is one or Main, and its track in the snapshot");
    // Rows a broken project could give: a loop, a group that is gone, a track inside itself.
    std::vector<ui::TrackRow> broken{{1, 0, false, true, 0, "Main", 0}, {2, 3, true, false, 0, "a", 0},
                                     {3, 2, true, false, 0, "b", 0},    {4, 99, false, false, 0, "c", 0},
                                     {5, 5, false, false, 0, "d", 0}};
    order.build(reader, broken);
    check(places() == std::vector<std::pair<std::int64_t, std::uint32_t>>{{4, 0}, {5, 0}, {1, 0}, {2, 0}, {3, 0}},
          "a missing group or a track in itself at the top; a loop after the rest, each once");
    // Without rows, the snapshot's own order.
    order.build(reader, {});
    bool same = order.places().size() == reader.tracks().size();
    for (std::size_t i = 0; same && i < reader.tracks().size(); ++i)
        same = order.places()[i].id == reader.tracks()[i]->id;
    check(same, "without rows, the snapshot's order");
    const ui::SnapshotReader other(nullptr);
    check(!order.fits(other), "an order fits only the snapshot it was built for");

    // Refilled in place: the same tracks again change nothing and keep the names the snapshot gives.
    auto again = rows;
    for (auto& r : again) r.name = "old";
    ui::rowsFromSnapshot(reader, again);
    bool sameRows = again.size() == rows.size();
    for (std::size_t i = 0; sameRows && i < rows.size(); ++i)
        sameRows = again[i].id == rows[i].id && again[i].parent == rows[i].parent && again[i].name == rows[i].name &&
                   again[i].group == rows[i].group && again[i].main == rows[i].main;
    check(sameRows, "refilled from the same snapshot, the rows are the same, names included");
}

void metersCountBars() {
    section("bars, beats and sixteenths in the project's meters (#299; Live 12 manual 6.1)");
    using textproj::Meter;
    constexpr std::int64_t q = textproj::kPPQ;
    // 4/4 from zero, 3/4 from bar 3 (eight quarters), then 6/8 a quarter into a bar of 3/4.
    const std::vector<Meter> meters{{0, 4, 4}, {8 * q, 3, 4}, {15 * q, 6, 8}};
    check(ui::barPosition(0, meters) == ui::BarPosition{1, 1, 1} &&
              ui::barPosition(9 * q + q / 4, meters) == ui::BarPosition{3, 2, 2},
          "4/4 then 3/4: bar 3 begins at the change, its second beat a sixteenth in");
    // Bar 4 of 3/4 is 11 to 14 quarters; the change at 15 cuts bar 5 after one quarter, and that
    // short bar still counts, so 6/8 begins bar 6. A beat of 6/8 is an eighth: two sixteenths.
    check(ui::barPosition(15 * q, meters) == ui::BarPosition{6, 1, 1} &&
              ui::barPosition(15 * q + q / 2 + q / 4, meters) == ui::BarPosition{6, 2, 2},
          "a change part-way through a bar starts a new one; a beat of 6/8 holds two sixteenths");
    bool agrees = true;
    for (std::int64_t t = 0; t < 24 * q; t += q / 4) {
        const auto at = ui::barPosition(t, meters);
        const auto text = textproj::renderPosition(t, meters);
        agrees = agrees && text.rfind(std::to_string(at.bar) + "|" + std::to_string(at.beat) + "|", 0) == 0;
    }
    check(agrees, "every sixteenth agrees with the text projection's bar and beat");
    check(ui::barPosition(5 * q, {}) == ui::BarPosition{2, 2, 1} && ui::meterAt(5 * q, {}).numerator == 4,
          "without meters, 4/4 throughout");
    check(ui::meterAt(10 * q, meters).numerator == 3 && ui::meterAt(20 * q, meters).denominator == 8,
          "the signature in force at a tick");
    check(ui::barSpan(8 * q, 4 * q + q / 4, meters) == ui::BarPosition{1, 1, 1} &&
              ui::barSpan(0, 6 * q, meters) == ui::BarPosition{1, 2, 0},
          "a length in the start's signature: 3/4 makes four quarters and a sixteenth 1.1.1");
    std::vector<std::pair<std::int64_t, std::int64_t>> bars;
    ui::forEachBar(0, 18 * q, meters, [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); });
    const std::vector<std::pair<std::int64_t, std::int64_t>> expected{
        {0, 1}, {4 * q, 2}, {8 * q, 3}, {11 * q, 4}, {14 * q, 5}, {15 * q, 6}, {18 * q, 7}};
    check(bars == expected, "every bar line, numbered, across both changes");
    bars.clear();
    ui::forEachBar(10 * q, 16 * q, meters, [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); });
    check((bars == std::vector<std::pair<std::int64_t, std::int64_t>>{{11 * q, 4}, {14 * q, 5}, {15 * q, 6}}),
          "only the bars in the range, still numbered from the start");
    bars.clear();
    constexpr std::int64_t far = 1'000'000'000LL * q;
    ui::forEachBar(far, far + 8 * q, {}, [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); });
    check((bars == std::vector<std::pair<std::int64_t, std::int64_t>>{
              {far, 250'000'001}, {far + 4 * q, 250'000'002}, {far + 8 * q, 250'000'003}}),
          "forEachBar skips directly to far-right views with exact bar numbers");
    bars.clear();
    constexpr std::int64_t maxTick = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t barTicks = 4 * q;
    constexpr std::int64_t lastBarIndex = maxTick / barTicks;
    ui::forEachBar((lastBarIndex - 1) * barTicks, maxTick, {},
                   [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); });
    check((bars == std::vector<std::pair<std::int64_t, std::int64_t>>{
              {(lastBarIndex - 1) * barTicks, lastBarIndex},
              {lastBarIndex * barTicks, lastBarIndex + 1}}),
          "forEachBar visits bars near INT64_MAX without signed overflow");
    bars.clear();
    ui::forEachBar(-6 * q, 4 * q, meters, [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); });
    check((bars == std::vector<std::pair<std::int64_t, std::int64_t>>{{0, 1}, {4 * q, 2}}),
          "forEachBar keeps clamping negative ticks at zero by default");
    bars.clear();
    ui::forEachBar(-6 * q, 4 * q, meters, [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); }, -6 * q);
    check((bars == std::vector<std::pair<std::int64_t, std::int64_t>>{{-4 * q, 0}, {0, 1}, {4 * q, 2}}),
          "forEachBar visits negative bars when minTick allows pre-origin clip coordinates");
    ui::ArrangementGeometry negativeGeo;
    negativeGeo.clipEditor = true;
    negativeGeo.left = -2.;
    negativeGeo.minLeft = -2.;
    negativeGeo.scale = 120.;
    negativeGeo.grid.fixed = true;
    negativeGeo.grid.fixedQuarters = 0.5;
    std::vector<std::pair<std::int64_t, ui::BarPosition>> subs;
    negativeGeo.forEachRulerSubdivision(-2 * q, 0, meters, [&](std::int64_t tick, const std::optional<ui::BarPosition> &at) {
        if (at)
            subs.emplace_back(tick, *at);
    });
    check(!subs.empty() && subs.front().first == -2 * q + q / 2 && subs.front().second == ui::BarPosition{0, 3, 3},
          "forEachRulerSubdivision labels sub-beat ticks before song tick zero when minLeft is negative");
    const std::vector<Meter> threeFour{{0, 3, 4}, {12 * q, 4, 4}};
    check(ui::meterAt(-q, threeFour).numerator == 3 && ui::meterAt(-q, threeFour).denominator == 4 &&
              ui::barPosition(-q, threeFour) == ui::BarPosition{0, 3, 1} &&
              ui::barPosition(-3 * q, threeFour) == ui::BarPosition{0, 1, 1} &&
              ui::barPosition(-4 * q, threeFour) == ui::BarPosition{-1, 3, 1},
          "negative ticks inherit the opening non-4/4 meter in meterAt and barPosition");
    bars.clear();
    ui::forEachBar(-6 * q, 3 * q, threeFour, [&bars](std::int64_t tick, std::int64_t bar) { bars.emplace_back(tick, bar); }, -6 * q);
    check((bars == std::vector<std::pair<std::int64_t, std::int64_t>>{{-6 * q, -1}, {-3 * q, 0}, {0, 1}, {3 * q, 2}}),
          "forEachBar steps pre-origin bars in 3/4 using the opening meter");
    ui::ArrangementGeometry threeFourGeo;
    threeFourGeo.clipEditor = true;
    threeFourGeo.meters = &threeFour;
    threeFourGeo.left = -6.;
    threeFourGeo.minLeft = -6.;
    threeFourGeo.scale = 120.;
    threeFourGeo.grid.fixed = true;
    threeFourGeo.grid.fixedQuarters = 4.0;
    check(threeFourGeo.snap(-q, false) == -3 * q && threeFourGeo.snap(-q, true) == 0 &&
              threeFourGeo.snap(-4 * q, false) == -6 * q && threeFourGeo.snap(-4 * q, true) == -3 * q,
          "1-bar grid snaps pre-origin ticks to 3/4 bar lines");
    threeFourGeo.grid.triplet = true;
    check(threeFourGeo.snap(-q, false) == -2 * q && threeFourGeo.snap(-q, true) == 0,
          "triplet 1-bar grid snaps pre-origin ticks by two-thirds of a 3/4 bar");
    threeFourGeo.grid.triplet = false;
    threeFourGeo.grid.fixedQuarters = 2.0;
    check(threeFourGeo.snap(-q / 2, false) == -q && threeFourGeo.snap(-q / 2, true) == 0 &&
              threeFourGeo.snap(-2 * q, false) == -3 * q && threeFourGeo.snap(-2 * q, true) == -q,
          "sub-bar grid aligns to pre-origin 3/4 bar starts and caps at bar 1");
    threeFourGeo.grid.fixedQuarters = 0.5;
    subs.clear();
    threeFourGeo.forEachRulerSubdivision(-3 * q, 0, threeFour, [&](std::int64_t tick, const std::optional<ui::BarPosition> &at) {
        if (at)
            subs.emplace_back(tick, *at);
    });
    check(!subs.empty() && subs.front().first == -3 * q + q / 2 && subs.front().second == ui::BarPosition{0, 1, 3} &&
              subs.back().first == -q / 2 && subs.back().second == ui::BarPosition{0, 3, 3},
          "forEachRulerSubdivision labels pre-origin 3/4 subdivisions from bar 0 beat 1");
}

void soloReturnAudibility() {
    section("SC-806: Return activators follow planned sends and cue mode");
    engine::Snapshot snapshot;
    for (int id=1; id<=5; ++id) {
        auto track = std::make_shared<engine::TrackNode>();
        track->id = id;
        track->kind = id==1 ? "master" : id<4 ? "audio" : "return";
        track->soloed = id==2;
        snapshot.tracks.push_back(track);
    }
    const auto send = [&](int source,int destination,double db) {
        auto route = std::make_shared<engine::SendRoute>();
        route->sourceKind = route->destinationKind = "track";
        route->id = static_cast<std::int64_t>(snapshot.sends.size())+1;
        route->sourceId = source;
        route->destinationId = destination;
        route->gainDb = db;
        snapshot.sends.push_back(route);
    };
    const auto heard = [&](int id){return ui::returnHeard(snapshot,*snapshot.findTrack(id));};
    snapshot.cue.soloInPlace = true;
    send(2,4,-12);
    check(heard(4) && !heard(5),"an unreachable Return stays grey");
    send(2,3,ui::kSendSilenceDb);
    send(3,5,0);
    check(!heard(5),"a silent send to a non-Return does not open the next Return");
    auto lane = std::make_shared<engine::AutomationLaneNode>();
    lane->ownerId = 2;
    lane->ownerKind = "routing";
    lane->paramRef = "gain_db";
    lane->valueDomain = "real";
    lane->defaultValue = -3;
    lane->enabled = true;
    snapshot.automationLanes.push_back(lane);
    check(heard(5),"send automation opens a path above silence");
    lane->overridden = true;
    check(!heard(5),"the overridden lane no longer opens the path");
    lane->overridden = false;
    auto loop = std::make_shared<engine::TrackNode>(*snapshot.findTrack(5));
    loop->audioOutput = 3;
    snapshot.tracks.back() = loop;
    check(!heard(5),"a dropped cyclic send cannot open its destination");
    loop->audioOutput.reset();
    snapshot.sends.resize(1);
    send(5,4,ui::kSendSilenceDb);
    send(4,5,0);
    check(heard(5),"legal Return feedback remains audible");
    snapshot.cue.soloInPlace = false;
    check(!heard(5),"Solo in Place off silences the unselected Return");
    snapshot.cue.cueMode = true;
    check(heard(5),"Cue Switches bypass the hidden solo");
}

void checkTrackMoveRouting() {
    section("SC-800: moving tracks checks the final graph, including default outputs");
    test::TempDirectory temp("ui_seams","move_routes");
    for (const auto nested : {false,true}) {
        const auto path = temp.path()/(nested ? "nested.adi" : "drag.adi");
        auto song = freshProject(path);
        check(song != nullptr,"create track layout project");
        if (!song) return;
        auto& db = song->db();
        db.exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                "(1,'master','Main',3),(2,'group','Outer',0),(3,'audio','Target',1);"
                "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,origin) VALUES"
                "(1,'track',2,'track',3,'main','user')");
        if (nested)
            db.exec("INSERT INTO tracks(id,kind,name,index_in_parent,parent_id) VALUES(4,'group','Inner',0,2);"
                    "UPDATE tracks SET parent_id=4 WHERE id=3;"
                    "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,origin) VALUES"
                    "(2,'track',4,'track',1,'main','user')");
        engine::ProjectView view;
        view.refresh(*song);
        ui::OpSubmitter submitter(*song,view);
        const auto prior = view.current();
        const auto before = OpJournal(*song).headSeq();
        const auto cycle = [&] { return engine::planGraph(rows::readModel(*song)).cycle; };
        auto edit = nested ? ui::ungroupTrack(prior->tracks,4) : ui::moveTracks(prior->tracks,{3},{2,0});
        check(edit.refusal.empty() && !edit.ops.empty() && !cycle(),"legal baseline and concrete reparent batch");
        const auto refused = ui::submitRoutingBatch(submitter,std::move(edit.ops));
        check(!refused.ok && refused.error.find("loop")!=std::string::npos && !cycle() &&
              prior==view.current() && OpJournal(*song).headSeq()==before,
              nested ? "Ungroup rolls back when the new parent feeds its child"
                     : "dragging a destination into its source cannot commit a main loop");
        if (refused.ok) continue;
        // A previous version could already have saved this loop. Refuse
        // to realise it, allow a repair, and leave the user's output intact.
        db.exec("UPDATE tracks SET parent_id=2 WHERE id=3");
        song.reset();
        StoreError error{};
        song = Store::open(path,error);
        check(song != nullptr,"reopen the legacy project store");
        if (!song) return;
        engine::ProjectView reopened;
        reopened.refresh(*song);
        ui::OpSubmitter repairer(*song,reopened);
        const auto graph = [&] { return engine::realize(engine::planGraph(rows::readModel(*song))); };
        check(cycle() && !graph()->ok(),"a saved main loop cannot be realised");
        auto repair = ui::moveTracks(reopened.current()->tracks,{3},{0,0});
        const auto fixed = ui::submitRoutingBatch(repairer,std::move(repair.ops));
        check(fixed.ok && !cycle() && graph()->ok() &&
              song->db().execAndGet("SELECT dst_id FROM routing WHERE id=1").getInt()==3,
              "moving out opens the loop and keeps the explicit Audio To choice");
    }
}


void filterListenWeighting() {
    section("SC-807: Filter Listen follows the actual Main meter weighting");
    using Weight = dsp::StereoEnvelopeMeter::Weighting;
    for (const auto mode : {Weight::Standard, Weight::A, Weight::C, Weight::K}) {
        ui::SharedAnalysis::StereoMeterProfile profile;
        profile.weighting = mode;
        profile.kScale = true;
        check(profile.effectiveWeighting() == Weight::Standard, "K-scale always auditions Flat");
        profile.kScale = false;
        check(profile.effectiveWeighting() == mode, "dBFS restores the selected weighting");
    }
}

void groupAndUngroupAsBatches() {
    section("Group Tracks and Ungroup Tracks: one batch each, from the snapshot (Live 12 manual 18.3)");
    adi::test::TempDirectory temp("ui_seams", "groups");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    // Every index 0, as a file from before index_in_parent was kept: the order falls to the ids.
    bool made = true;
    for (const auto& [id, kind, name] : {std::tuple{1, "master", "Main"}, std::tuple{2, "audio", "Kick"},
                                         std::tuple{3, "audio", "Snare"}, std::tuple{4, "midi", "Bass"}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        r.label = "Create track";
        made = sub.submit(std::move(r)).ok && made;
    }
    check(made, "Main, Kick, Snare and Bass, all at index 0");
    auto order = [&view] {
        const ui::SnapshotReader reader(view.current());
        std::vector<ui::TrackRow> rows;
        ui::rowsFromSnapshot(reader, rows);
        ui::TrackOrder built;
        built.build(reader, rows);
        std::vector<std::pair<std::int64_t, std::uint32_t>> out;
        for (const auto& p : built.places()) out.emplace_back(p.id, p.depth);
        return out;
    };
    using Order = std::vector<std::pair<std::int64_t, std::uint32_t>>;
    const Order flat{{2, 0}, {3, 0}, {4, 0}, {1, 0}};
    check(order() == flat, "Kick, Snare, Bass, then Main");

    auto edit = ui::groupTrack(view.current()->tracks, 3);
    check(edit.refusal.empty() && edit.select == 5 && edit.ops.size() == 4 && edit.ops[0].opType == "track.create" &&
              edit.ops[0].payload["index"] == 1 && edit.ops[0].payload["parent"].is_null() &&
              edit.ops[1].opType == "track.setParent" && edit.ops[2].opType == "track.reorder" &&
              edit.ops[2].payload["id"] == 4 && edit.ops[2].payload["index"] == 2 &&
              edit.ops[3].opType == "track.reorder" && edit.ops[3].payload["id"] == 1 && edit.ops[3].payload["index"] == 3,
          "Snare grouped: the group at Snare's place, Snare into it, Bass's index put after it; Main's 0, Kick's too, "
          "put last (walk-A A23)");
    const auto groupOps = static_cast<int>(edit.ops.size());
    check(sub.submit(std::move(edit.ops)).ok && sub.nextUndo() && sub.nextUndo()->opCount == groupOps &&
              sub.nextUndo()->label == "Group Tracks",
          "one undo step, named as Live's Edit menu names it");
    check(order() == Order{{2, 0}, {5, 0}, {3, 1}, {4, 0}, {1, 0}}, "Kick, the group holding Snare, Bass, Main");
    check(sub.undo().ok && order() == flat, "undo puts it back");
    check(sub.redo().ok, "redo");

    auto undo = ui::ungroupTrack(view.current()->tracks, 5);
    check(undo.refusal.empty() && undo.select == 3 && undo.ops.back().opType == "track.delete",
          "Ungroup: Snare out, then the group removed, last");
    const auto ungroupOps = static_cast<int>(undo.ops.size());
    check(sub.submit(std::move(undo.ops)).ok && order() == flat && sub.nextUndo()->opCount == ungroupOps &&
              sub.nextUndo()->label == "Ungroup Tracks",
          "Snare back where the group stood; one more step");
    check(sub.undo().ok && order() == Order{{2, 0}, {5, 0}, {3, 1}, {4, 0}, {1, 0}}, "undo brings the group back");

    // A group inside a group: Ungroup puts its tracks in the outer one, where it stood.
    auto nested = ui::groupTrack(view.current()->tracks, 5);
    check(nested.select == 6 && sub.submit(std::move(nested.ops)).ok &&
              order() == Order{{2, 0}, {6, 0}, {5, 1}, {3, 2}, {4, 0}, {1, 0}},
          "the group grouped: groups nest");
    auto inner = ui::ungroupTrack(view.current()->tracks, 5);
    check(sub.submit(std::move(inner.ops)).ok && order() == Order{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {1, 0}},
          "the inner group ungrouped: Snare in the outer one");

    check(ui::groupTrack(view.current()->tracks, 1).refusal == "Main can't be grouped." &&
              ui::groupTrack(view.current()->tracks, 99).refusal == "Select a track to group." &&
              ui::ungroupTrack(view.current()->tracks, 2).refusal == "Select a group track to ungroup.",
          "Main, a missing track and a track that is not a group are refused, with the reason");
    check(ui::canGroup(view.current()->tracks, 4) && !ui::canGroup(view.current()->tracks, 1) &&
              ui::canUngroup(view.current()->tracks, 6) && !ui::canUngroup(view.current()->tracks, 4),
          "what the menu offers follows the same rules");

    // Live's Group Tracks on several selected tracks (manual 18.3): Kick and the group after it into
    // one new group, in their order; Snare, selected with its group, goes with it.
    auto several = ui::groupTracks(view.current()->tracks, {2, 6, 3});
    check(several.refusal.empty() && several.select == 7 && sub.submit(std::move(several.ops)).ok &&
              order() == Order{{7, 0}, {2, 1}, {6, 1}, {3, 2}, {4, 0}, {1, 0}} && sub.nextUndo()->label == "Group Tracks",
          "Kick and the group holding Snare grouped together, one step; Snare goes with its group");
    check(ui::groupTracks(view.current()->tracks, {3, 4}).refusal == "Select tracks in one group to group them together.",
          "tracks in different groups are refused, with the reason");
    check(sub.undo().ok && order() == Order{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {1, 0}}, "undo puts them back");

    // Live's track drag (the Arrangement View: "dragging them above or below other tracks"; 18.3:
    // "dragged into or out of the group"): one batch, one step.
    const Order before{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {1, 0}};
    auto moved = ui::moveTracks(view.current()->tracks, {4}, {0, 2});
    check(moved.refusal.empty() && sub.submit(std::move(moved.ops)).ok &&
              order() == Order{{4, 0}, {2, 0}, {6, 0}, {3, 1}, {1, 0}} && sub.nextUndo()->label == "Move Track",
          "Bass dragged above Kick: first, one step named Move Track; Main stays last");
    check(sub.undo().ok && order() == before, "undo puts Bass back");
    auto into = ui::moveTracks(view.current()->tracks, {2}, {6, 0});
    check(into.refusal.empty() && into.ops.front().opType == "track.setParent" && into.ops.front().payload["parent"] == 6 &&
              sub.submit(std::move(into.ops)).ok && order() == Order{{6, 0}, {3, 1}, {2, 1}, {4, 0}, {1, 0}},
          "Kick dragged into the group: after Snare in it, routed by track.setParent");
    check(sub.undo().ok && order() == before, "undo takes Kick out again");
    auto out = ui::moveTracks(view.current()->tracks, {3}, {0, 0});
    check(out.refusal.empty() && out.ops.front().payload["parent"].is_null() && sub.submit(std::move(out.ops)).ok &&
              order() == Order{{2, 0}, {6, 0}, {4, 0}, {3, 0}, {1, 0}},
          "Snare dragged out of the group below the last track: at the top level, before Main");
    check(sub.undo().ok && order() == before, "undo puts Snare back in its group");
    auto pair = ui::moveTracks(view.current()->tracks, {4, 2}, {0, 6});
    check(pair.refusal.empty() && sub.submit(std::move(pair.ops)).ok &&
              order() == Order{{2, 0}, {4, 0}, {6, 0}, {3, 1}, {1, 0}} && sub.nextUndo()->label == "Move Tracks",
          "Kick and Bass selected and dragged above the group: side by side, in their order, one step");
    check(sub.undo().ok && order() == before, "undo");
    auto whole = ui::moveTracks(view.current()->tracks, {3, 6}, {0, 0});
    check(whole.refusal.empty() && sub.submit(std::move(whole.ops)).ok &&
              order() == Order{{2, 0}, {4, 0}, {6, 0}, {3, 1}, {1, 0}},
          "the group dragged below Bass, Snare selected with it: Snare goes with its group");
    check(sub.undo().ok && order() == before, "undo");
    check(ui::moveTracks(view.current()->tracks, {2}, {0, 2}).ops.empty() &&
              ui::moveTracks(view.current()->tracks, {2}, {0, 6}).ops.empty() &&
              ui::moveTracks(view.current()->tracks, {3}, {6, 0}).ops.empty(),
          "dropped where they stand, nothing moves and no step is made");
    // Live's Insert Track (manual 18.2): right after the selected track, in its group; the tracks
    // after it move down one, in the same step.
    auto inserted = ui::insertTrack(view.current()->tracks, 2, false);
    check(inserted.refusal.empty() && inserted.select == 7 && inserted.ops.front().payload["index"] == 1 &&
              inserted.ops.front().payload["parent"].is_null() && sub.submit(std::move(inserted.ops)).ok &&
              order() == Order{{2, 0}, {7, 0}, {6, 0}, {3, 1}, {4, 0}, {1, 0}} &&
              sub.nextUndo()->label == "Insert Audio Track",
          "an audio track inserted with Kick selected: right after Kick, the group and Bass after it, one step");
    const auto *insertedTrack = view.current()->findTrack(7);
    check(insertedTrack && insertedTrack->monitorMode == 0, "SC-249: Insert Audio Track starts with Monitor Off");
    check(sub.undo().ok && order() == before, "undo removes it");
    auto inGroup = ui::insertTrack(view.current()->tracks, 3, true);
    check(inGroup.ops.front().payload["parent"] == 6 && sub.submit(std::move(inGroup.ops)).ok &&
              order() == Order{{2, 0}, {6, 0}, {3, 1}, {7, 1}, {4, 0}, {1, 0}} &&
              view.current()->findTrack(7)->kind == "midi" && sub.nextUndo()->label == "Insert MIDI Track",
          "a MIDI track inserted with Snare selected: in Snare's group, after it");
    check(sub.undo().ok, "undo");
    for (const std::int64_t selected : {std::int64_t{1}, std::int64_t{0}}) {
        auto last = ui::insertTrack(view.current()->tracks, selected, false);
        check(sub.submit(std::move(last.ops)).ok && order() == Order{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {7, 0}, {1, 0}},
              selected == 1 ? "with Main selected, after the last track, before Main"
                            : "with nothing selected, after the last track");
        check(sub.undo().ok && order() == before, "undo");
    }
    check(ui::moveTracks(view.current()->tracks, {6}, {6, 0}).refusal == "A group can't go inside itself." &&
              ui::moveTracks(view.current()->tracks, {1}, {0, 2}).refusal == "Main stays last." &&
              ui::moveTracks(view.current()->tracks, {2}, {4, 0}).refusal == "Tracks go into a group track only." &&
              ui::moveTracks(view.current()->tracks, {}, {0, 0}).refusal == "Select a track to move.",
          "a group into itself, Main, a track that is not a group and nothing are refused, with the reason");

    // The returns are reordered among themselves, at the foot (Live drags them as it drags tracks).
    bool returnsMade = true;
    for (const auto& [id, name] : {std::pair{20, "A Return"}, std::pair{21, "B Return"}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", "return"}, {"name", name}, {"index", id}};
        r.label = "Insert Return Track";
        returnsMade = sub.submit(std::move(r)).ok && returnsMade;
    }
    const Order withReturns{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {20, 0}, {21, 0}, {1, 0}};
    check(returnsMade && order() == withReturns, "two returns, after the tracks, before Main");
    auto swapped = ui::moveTracks(view.current()->tracks, {21}, {0, 20});
    check(swapped.refusal.empty() && sub.submit(std::move(swapped.ops)).ok &&
              order() == Order{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {21, 0}, {20, 0}, {1, 0}} && sub.nextUndo()->label == "Move Track",
          "B dragged above A: first of the returns, one step; the tracks and Main stay");
    check(sub.undo().ok && order() == withReturns, "undo");
    auto last = ui::moveTracks(view.current()->tracks, {20}, {0, 0});
    check(sub.submit(std::move(last.ops)).ok && order() == Order{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {21, 0}, {20, 0}, {1, 0}},
          "A dragged below the last return: after B, before Main");
    check(sub.undo().ok && ui::moveTracks(view.current()->tracks, {21}, {0, 0}).ops.empty(),
          "B dropped where it stands: no step");
    check(ui::moveTracks(view.current()->tracks, {20, 2}, {0, 0}).refusal == "Return tracks move among the returns only.",
          "a return with a track is refused, with the reason");
    // A return dragged into a group (ADR-0247 d2): after what the group holds, one step; and out again.
    auto intoGroup = ui::moveTracks(view.current()->tracks, {20}, {6, 0});
    check(intoGroup.refusal.empty() && sub.submit(std::move(intoGroup.ops)).ok &&
              order() == Order{{2, 0}, {6, 0}, {3, 1}, {20, 1}, {4, 0}, {21, 0}, {1, 0}} && sub.nextUndo()->label == "Move Track",
          "A dragged into the group: after the group's track, the foot keeps B and Main; one step");
    auto outOfGroup = ui::moveTracks(view.current()->tracks, {20}, {0, 21});
    check(outOfGroup.refusal.empty() && sub.submit(std::move(outOfGroup.ops)).ok &&
              order() == Order{{2, 0}, {6, 0}, {3, 1}, {4, 0}, {20, 0}, {21, 0}, {1, 0}},
          "and dragged out before B: back at the foot");
    check(sub.undo().ok && sub.undo().ok && order() == withReturns, "both undone");
    check(sub.undo().ok && sub.undo().ok && order() == before, "the returns undone");

    // A group holding a soloed track (manual 18.3: its Solo shows half coloured).
    OpRequest solo;
    solo.opType = "track.setSolo";
    solo.payload = {{"id", 3}, {"soloed", true}};
    solo.label = "Solo Track";
    check(sub.submit(std::move(solo)).ok && ui::holdsSoloed(view.current()->tracks, 6) &&
              !ui::holdsSoloed(view.current()->tracks, 3) && !ui::holdsSoloed(view.current()->tracks, 4),
          "the group holding soloed Snare holds a soloed track; Snare and Bass hold none");
    check(sub.undo().ok && !ui::holdsSoloed(view.current()->tracks, 6), "unsoloed, the group holds none");

    // Live's colour chooser (manual 2.3.2): one op per track whose colour differs; what a group holds.
    auto coloured = ui::colourTracks(view.current()->tracks, {2, 6}, 5, "Recolour Track");
    check(coloured.refusal.empty() && coloured.ops.size() == 2 && coloured.ops[0].opType == "track.setColor" &&
              coloured.ops[0].payload["color"] == 5 && coloured.ops[1].payload["id"] == 6,
          "Kick and the group coloured 5: one op each");
    check(sub.submit(std::move(coloured.ops)).ok &&
              ui::colourTracks(view.current()->tracks, {2, 6}, 5, "Recolour Track").ops.empty(),
          "coloured again with the same colour, nothing changes");
    check(ui::colourTracks(view.current()->tracks, {}, 5, "Recolour Track").refusal == "Select a track to colour.",
          "with nothing selected, the reason");
    check(ui::heldBy(view.current()->tracks, 6) == std::vector<std::int64_t>{3} && ui::heldBy(view.current()->tracks, 2).empty(),
          "the group holds Snare; Kick holds nothing");
    // DF-W35 (c): a parent that loops back, which the project should never hold, ends the walk rather
    // than hanging the window. The snapshot's tracks are copied and two of them made each other's parent.
    {
        auto looped = view.current()->tracks;
        for (auto &t : looped)
            if (t && (t->id == 6 || t->id == 3)) {
                auto copy = std::make_shared<engine::TrackNode>(*t);
                copy->parent = t->id == 6 ? 3 : 6;
                copy->soloed = false;
                t = copy;
            }
        auto held = ui::heldBy(looped, 6);
        std::sort(held.begin(), held.end());
        check(!ui::holdsSoloed(looped, 2) && ui::heldBy(looped, 2).empty() && held == std::vector<std::int64_t>{3, 6},
              "a parent loop ends the walks: nothing hangs");
    }
    check(sub.undo().ok, "undo");
}

void cyclicSendBatches() {
    section("SC-804: validate send batches before committing");
    test::TempDirectory temp("ui_seams","cyclic_send");
    for (int action=0; action<4; ++action) {
        auto song = freshProject(temp.path()/("send"+std::to_string(action)+".adi"));
        check(song != nullptr,"create send project");
        if (!song) return;
        song->db().exec("INSERT INTO tracks(id,kind,name,index_in_parent) VALUES"
                        "(1,'master','Main',3),(2,'return','A',1),(3,'audio','Target',0),(4,'return','B',2);"
                        "INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind) VALUES"
                        "(1,'track',2,'track',3,'main')");
        if (action >= 2)
            song->db().exec("INSERT INTO routing(id,src_kind,src_id,dst_kind,dst_id,kind,gain_db,enabled) VALUES"
                            "(2,'track',3,'track',2,'send',-150,0)");
        engine::ProjectView view;
        view.refresh(*song);
        ui::OpSubmitter sub(*song,view);
        const auto initial = view.current();
        const auto head = OpJournal(*song).headSeq();
        auto edit = action == 0 ? ui::setSend(*initial,3,2,-6) :
                    action == 1 ? ui::prepareSendAutomation(*initial,3,2) :
                    action == 2 ? ui::enableSend(*initial,3,2,true) :
                                  ui::enableAllSends(*initial,3,{2,4},true);
        check(edit.refusal.empty() && !edit.ops.empty(),"send action produced a concrete batch");
        const auto result = ui::submitRoutingBatch(sub,std::move(edit.ops));
        check(!result.ok && !result.error.empty() && initial == view.current() &&
              head == OpJournal(*song).headSeq(),"refuse cyclic send action "+std::to_string(action));
        if (!result.ok && action == 0) {
            for (const auto source : {2,4}) {
                auto feedback = ui::enableSend(*view.current(),source,6-source,true);
                check(ui::submitRoutingBatch(sub,std::move(feedback.ops)).ok,
                      "Return to Return feedback remains legal");
            }
            const auto plan = engine::planGraph(rows::readModel(*song));
            check(!plan.cycle && std::ranges::any_of(plan.edges,[](const auto& edge){return edge.feedback;}),
                  "the planner keeps the return feedback edge");
        }
    }
}

void selectedSendTargets() {
    section("SC-805: selection follows the same Return, not its knob position");
    auto snapshot = engine::Snapshot{};
    for (int id = 1; id <= 8; ++id) {
        auto track = std::make_shared<engine::TrackNode>();
        track->id = id;
        track->kind = id == 1 ? "group" : id == 2 || id == 8 ? "return" : id == 5 ? "midi" : "audio";
        track->parent = id == 1 || id == 6 || id == 8 ? 0 : 1;
        snapshot.tracks.push_back(track);
        if (id < 3) continue;
        for (const auto destination : {2,8}) {
            auto route = std::make_shared<engine::SendRoute>();
            route->id = 10*id+destination;
            route->sourceKind = route->destinationKind = "track";
            route->sourceId = id;
            route->destinationId = destination;
            route->enabled = id != 7;
            snapshot.sends.push_back(route);
        }
    }
    const auto targets = [&](std::int64_t driver, const std::vector<std::int64_t>& picked) {
        return ui::selectedSendRows(snapshot,driver,picked,[](const auto& track){return !ui::isMidiTrack(track);});
    };
    const std::vector<std::int64_t> selection{3,4,5,6,7};
    check(targets(32,selection)==std::vector<std::int64_t>{32,42},
          "only enabled audio peers inside the group can follow its Return");
    check(targets(38,selection)==std::vector<std::int64_t>{38,48,68},
          "a top-level Return also follows the outside track");
    check(targets(38,{4,6}).empty(),"an unselected send acts alone");
}

void sendsAsBatches() {
    section("Sends: one knob per return, a new send's row and level as one batch (ADR-0203 d3)");
    adi::test::TempDirectory temp("ui_seams", "sends");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    bool made = true;
    // B Delay made first at index 1, A Reverb at index 0: the arrangement's order is A, then B.
    for (const auto& [id, kind, name, index] :
         {std::tuple{1, "master", "Main", 0}, std::tuple{2, "audio", "Kick", 0}, std::tuple{3, "group", "Drums", 1},
          std::tuple{11, "return", "B Delay", 1}, std::tuple{10, "return", "A Reverb", 0}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}, {"index", index}};
        r.label = "Create track";
        made = sub.submit(std::move(r)).ok && made;
    }
    check(made, "Main, Kick, a group and two returns");
    const auto& tracks = view.current()->tracks;
    std::vector<std::int64_t> returns;
    ui::returnsInOrder(tracks, returns);
    check(returns == std::vector<std::int64_t>{10, 11}, "the returns in the arrangement's order: A, then B");
    check(!ui::hasSends(*view.current()->findTrack(1)) && ui::hasSends(*view.current()->findTrack(3)) &&
              ui::hasSends(*view.current()->findTrack(10)),
          "every track has sends but Main; groups and returns too");
    const auto* kick = view.current()->findTrack(2);
    const auto* reverb = view.current()->findTrack(10);
    check(ui::findSend(view.current()->sends, 2, 10) == nullptr && ui::sendLevel(nullptr) == ui::kSendSilenceDb &&
              ui::sendOn(*kick, nullptr) && !ui::sendOn(*reverb, nullptr),
          "without a row: fully down; a track's send on, a return's off until Enable Send");

    // A routing row of another kind, which the snapshot's `sends` leave out: a sidechain from Kick into
    // the group, with an id above every send's. A new send's id comes from the highest routing id of
    // any kind, `Snapshot::maxRoutingId` (#403, N39), never from the sends alone.
    auto sidechain = [&sub](std::int64_t id) {
        OpRequest r;
        r.opType = "routing.connect";
        r.payload = {{"id", id}, {"srcKind", "track"}, {"src", 2}, {"dstKind", "track"}, {"dst", 3}, {"kind", "sidechain"}};
        r.label = "Connect";
        return sub.submit(std::move(r)).ok;
    };
    check(sidechain(500) && view.current()->maxRoutingId == 500 && view.current()->sends.empty(),
          "a sidechain row, id 500: the highest routing id, and no send");

    // Turning Kick's send A up writes the row, then its level: one undo step.
    auto edit = ui::setSend(*view.current(), 2, 10, -12);
    check(edit.refusal.empty() && edit.ops.size() == 2 && edit.ops[0].opType == "routing.connect" &&
              edit.ops[0].payload["kind"] == "send" && edit.ops[0].payload["src"] == 2 &&
              edit.ops[0].payload["dst"] == 10 && edit.ops[1].opType == "routing.setGain" &&
              edit.ops[1].payload["id"] == edit.ops[0].payload["id"] && edit.ops[1].payload["db"] == -12.0,
          "a new send: the row, then its level");
    check(edit.ops.size() == 2 && edit.ops[0].payload["id"] == 501, "its id is one past the highest routing id, past the sidechain's");
    check(sub.submit(std::move(edit.ops)).ok && sub.nextUndo() && sub.nextUndo()->opCount == 2 &&
              sub.nextUndo()->label == "Change \"A-Reverb\"",
          "one undo step, named");
    const auto* send = ui::findSend(view.current()->sends, 2, 10);
    check(send != nullptr && send->gainDb == -12.0 && send->enabled && !send->preFader &&
              ui::sendOn(*view.current()->findTrack(2), send),
          "the snapshot holds Kick's send A at -12 dB, on, post fader");
    const auto first = send != nullptr ? send->id : 0;

    // A row that exists: its level only. The bottom stop writes silence; the top stays at 0 dB.
    auto again = ui::setSend(*view.current(), 2, 10, ui::kSendFloorDb);
    check(again.ops.size() == 1 && again.ops[0].opType == "routing.setGain" && again.ops[0].payload["id"] == first &&
              again.ops[0].payload["db"] == ui::kSendSilenceDb,
          "fully down writes silence (-150 dB), on the same row");
    check(sub.submit(std::move(again.ops)).ok && ui::findSend(view.current()->sends, 2, 10)->gainDb == ui::kSendSilenceDb,
          "and lands");
    check(ui::setSend(*view.current(), 2, 10, -90).ops.empty() &&
              ui::setSend(*view.current(), 3, 10, ui::kSendFloorDb).ops.empty(),
          "a level that would not change writes nothing: no empty undo step, no row left fully down");
    auto top = ui::setSend(*view.current(), 2, 10, 6);
    check(top.ops.size() == 1 && top.ops[0].payload["db"] == ui::kSendTopDb, "past the top stays at 0 dB");
    check(sub.undo().ok && ui::findSend(view.current()->sends, 2, 10)->gainDb == -12.0, "undo brings -12 dB back");
    check(sub.undo().ok && ui::findSend(view.current()->sends, 2, 10) == nullptr, "and then removes the row");
    check(sub.redo().ok && ui::findSend(view.current()->sends, 2, 10) != nullptr, "redo");

    // A second send gets the next id.
    auto second = ui::setSend(*view.current(), 3, 11, -6);
    check(second.ops.size() == 2 && second.ops[0].payload["id"] == first + 1 && sub.submit(std::move(second.ops)).ok &&
              ui::findSend(view.current()->sends, 3, 11) != nullptr &&
              ui::findSend(view.current()->sends, 3, 11)->gainDb == -6.0 &&
              sub.nextUndo() && sub.nextUndo()->label == "Change \"B-Delay\"",
          "the group's send B: a row with the next id");

    // A return's send: off until Enable Send, which makes the row fully down; Enable Send again
    // (unticked) switches it off; a return may send to itself.
    auto enable = ui::enableSend(*view.current(), 10, 11, true);
    check(enable.refusal.empty() && enable.ops.size() == 2 && enable.ops[0].opType == "routing.connect" &&
              enable.ops[1].payload["db"] == ui::kSendSilenceDb && sub.submit(std::move(enable.ops)).ok &&
              sub.nextUndo()->label == "Enable Send",
          "Enable Send on A's send B: the row, fully down, one step");
    const auto* ab = ui::findSend(view.current()->sends, 10, 11);
    check(ab != nullptr && ab->enabled && ui::sendOn(*view.current()->findTrack(10), ab), "A's send B is on");
    check(ui::enableSend(*view.current(), 10, 11, true).refusal == "The send is on already." &&
              ui::enableSend(*view.current(), 10, 10, false).refusal == "The send is off already.",
          "nothing to do is said, not written");
    auto off = ui::enableSend(*view.current(), 10, 11, false);
    check(off.ops.size() == 1 && off.ops[0].opType == "routing.setEnabled" && sub.submit(std::move(off.ops)).ok &&
              !ui::findSend(view.current()->sends, 10, 11)->enabled &&
              !ui::sendOn(*view.current()->findTrack(10), ui::findSend(view.current()->sends, 10, 11)),
          "unticked: the row switched off, kept");
    auto on = ui::enableSend(*view.current(), 10, 11, true);
    check(on.ops.size() == 1 && on.ops[0].opType == "routing.setEnabled" && sub.submit(std::move(on.ops)).ok &&
              ui::findSend(view.current()->sends, 10, 11)->enabled,
          "ticked again: the same row back on");
    auto loop = ui::enableSend(*view.current(), 10, 10, true);
    check(sub.submit(std::move(loop.ops)).ok && ui::findSend(view.current()->sends, 10, 10) != nullptr,
          "A may send to itself (Live's feedback loop)");

    // DF-W35 (a): one rule for the tick and for what Enable Send writes. A track's send with no row
    // reads on, so Enable Send has nothing to do and Disable Send makes the row, fully down as the knob
    // shows it, and switched off; ticked again, the same row back on.
    check(ui::findSend(view.current()->sends, 2, 11) == nullptr &&
              ui::enableSend(*view.current(), 2, 11, true).refusal == "The send is on already.",
          "Kick's send B, no row: on already");
    auto trackOff = ui::enableSend(*view.current(), 2, 11, false);
    check(trackOff.refusal.empty() && trackOff.ops.size() == 3 && trackOff.ops[0].opType == "routing.connect" &&
              trackOff.ops[1].opType == "routing.setGain" && trackOff.ops[1].payload["db"] == ui::kSendSilenceDb &&
              trackOff.ops[2].opType == "routing.setEnabled" && trackOff.ops[2].payload["enabled"] == false &&
              trackOff.ops[2].payload["id"] == trackOff.ops[0].payload["id"] && sub.submit(std::move(trackOff.ops)).ok &&
              sub.nextUndo()->label == "Disable Send",
          "Disable Send on it: the row, fully down, switched off, one step");
    const auto *kb = ui::findSend(view.current()->sends, 2, 11);
    check(kb != nullptr && !kb->enabled && kb->gainDb == ui::kSendSilenceDb && !ui::sendOn(*view.current()->findTrack(2), kb) &&
              ui::enableSend(*view.current(), 2, 11, false).refusal == "The send is off already.",
          "Kick's send B reads off now, and unticking again only says so");
    auto trackOn = ui::enableSend(*view.current(), 2, 11, true);
    check(trackOn.ops.size() == 1 && trackOn.ops[0].opType == "routing.setEnabled" && sub.submit(std::move(trackOn.ops)).ok &&
              ui::findSend(view.current()->sends, 2, 11)->enabled,
          "ticked again: the same row on");
    check(sub.undo().ok && sub.undo().ok && ui::findSend(view.current()->sends, 2, 11) == nullptr, "both undone: no row again");
    check(ui::enableAllSends(*view.current(), 2, {10, 11}).refusal == "Every send of this return is on already.",
          "a track's sends with no row read on: Enable All Sends makes no row for them");

    const auto preservedGain = ui::findSend(view.current()->sends, 2, 10)->gainDb;
    auto disableBoth = ui::enableAllSends(*view.current(), 2, {10, 11}, false);
    check(disableBoth.refusal.empty() && sub.submit(std::move(disableBoth.ops)).ok &&
              sub.nextUndo() && sub.nextUndo()->label == "Disable All Sends",
          "SC-460: disabling a stored and an implicit send is one edit");
    const auto *storedOff = ui::findSend(view.current()->sends, 2, 10);
    const auto *implicitOff = ui::findSend(view.current()->sends, 2, 11);
    check(storedOff && !storedOff->enabled && storedOff->gainDb == preservedGain &&
              implicitOff && !implicitOff->enabled && implicitOff->gainDb == ui::kSendSilenceDb &&
              ui::enableAllSends(*view.current(), 2, {10, 11}, false).ops.empty(),
          "SC-460: preserve a stored level, create silence and skip an already disabled send");
    check(sub.undo().ok && ui::findSend(view.current()->sends, 2, 10)->enabled &&
              ui::findSend(view.current()->sends, 2, 11) == nullptr,
          "SC-460: Undo restores both send states and removes only the new route");

    // A return's Pre/Post (ADR-0203 d3) is the return's own (#405, N42): one switch on the return, read
    // from `TrackNode::returnSendTap`, written as one `return.setSendTap` that the engine spreads over
    // every send into the return; it holds with no send, and a send made afterwards follows it.
    const auto *reverbTap = view.current()->findTrack(10)->returnSendTap ? &*view.current()->findTrack(10)->returnSendTap : nullptr;
    check(reverbTap != nullptr && !reverbTap->explicitChoice && !ui::returnPre(view.current()->tracks, 10) &&
              !ui::returnPre(view.current()->tracks, 11) && !ui::returnPre(view.current()->tracks, 2) &&
              !ui::returnPre(view.current()->tracks, 12),
          "a return with no choice yet reads Post from its sends; a track, or no track, reads Post");
    // An older file whose sends into A disagree, one Pre and one Post, no choice on the return: the
    // engine reads it mixed, and so does the switch (ADR-0247 d2); its first click sets every send to
    // Post. Undone.
    {
        OpRequest r;
        r.opType = "routing.setPreFader";
        r.payload = {{"id", first}, {"pre", true}};
        r.label = "Older file";
        check(sub.submit(std::move(r)).ok, "one send into A written Pre, the other left Post");
        check(ui::returnTapMixed(*view.current(), 10), "A's switch reads mixed");
        check(sub.submit(adi::clickReturnSendTap(10)).ok && !ui::returnTapMixed(*view.current(), 10) &&
                  !ui::returnPre(view.current()->tracks, 10) && !ui::findSend(view.current()->sends, 2, 10)->preFader,
              "its first click (the engine's) sets every send to Post");
        check(sub.undo().ok && ui::returnTapMixed(*view.current(), 10) && sub.undo().ok &&
                  !ui::returnTapMixed(*view.current(), 10), "undone: mixed, then not");
    }
    // An older file: every send into A written Pre by the per-send op with no choice on the return
    // (what `allowSendEdgeTapEdit` allows while none is held). The return reads Pre without holding
    // it, and a new send into it still carries `routing.setPreFader`, as the engine's own
    // `prepareSendToReturn` adds it. Undone again before the return's own switch is thrown.
    {
        std::vector<OpRequest> older;
        for (const auto id : {first, ui::findSend(view.current()->sends, 10, 10)->id}) {
            OpRequest r;
            r.opType = "routing.setPreFader";
            r.payload = {{"id", id}, {"pre", true}};
            r.label = "Older file";
            older.push_back(std::move(r));
        }
        check(sub.submit(std::move(older)).ok && ui::returnPre(view.current()->tracks, 10) &&
                  !view.current()->findTrack(10)->returnSendTap->explicitChoice &&
                  ui::findSend(view.current()->sends, 2, 10)->preFader && ui::findSend(view.current()->sends, 10, 10)->preFader,
              "an older file's sends into A all Pre with no choice written: the return reads Pre without holding it");
        auto inherited = ui::setSend(*view.current(), 3, 10, -9);
        check(inherited.ops.size() == 3 && inherited.ops[0].opType == "routing.connect" &&
                  inherited.ops[1].opType == "routing.setPreFader" &&
                  inherited.ops[1].payload["id"] == inherited.ops[0].payload["id"] && inherited.ops[1].payload["pre"] == true &&
                  inherited.ops[2].opType == "routing.setGain",
              "a new send into it carries routing.setPreFader, as the engine's prepareSendToReturn does");
        check(sub.submit(std::move(inherited.ops)).ok && sub.nextUndo()->opCount == 3 &&
                  ui::findSend(view.current()->sends, 3, 10)->preFader && sub.undo().ok &&
                  ui::findSend(view.current()->sends, 3, 10) == nullptr && sub.undo().ok &&
                  !ui::returnPre(view.current()->tracks, 10) && !ui::findSend(view.current()->sends, 2, 10)->preFader,
              "it lands before the fader as one step; undone, and the older file's Pre with it");
    }
    auto pre = ui::setReturnPre(10, true);
    check(pre.refusal.empty() && pre.ops.size() == 1 && pre.ops[0].opType == "return.setSendTap" &&
              pre.ops[0].payload["id"] == 10 && pre.ops[0].payload["pre"] == true && sub.submit(std::move(pre.ops)).ok &&
              sub.nextUndo()->label == "Change Pre/Post" && sub.nextUndo()->opCount == 1 &&
              ui::returnPre(view.current()->tracks, 10) && view.current()->findTrack(10)->returnSendTap->explicitChoice &&
              ui::findSend(view.current()->sends, 2, 10)->preFader && ui::findSend(view.current()->sends, 10, 10)->preFader,
          "Pre on A: one op, one undo step; the return holds the choice and both sends into it tap before the fader");
    auto newPre = ui::setSend(*view.current(), 3, 10, -9);
    check(newPre.ops.size() == 2 && newPre.ops[0].opType == "routing.connect" && newPre.ops[1].opType == "routing.setGain" &&
              sub.submit(std::move(newPre.ops)).ok && ui::findSend(view.current()->sends, 3, 10)->preFader &&
              ui::returnPre(view.current()->tracks, 10),
          "a new send into a Pre return taps before the fader, with nothing added to its batch: the row reads the return's choice");
    // A third return, C, that no send reaches: Pre is one op and holds; a send made afterwards follows it.
    {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", 12}, {"kind", "return"}, {"name", "C Return"}, {"index", 2}};
        r.label = "Create track";
        check(sub.submit(std::move(r)).ok && view.current()->findTrack(12)->returnSendTap &&
                  !view.current()->findTrack(12)->returnSendTap->explicitChoice && !ui::returnPre(view.current()->tracks, 12),
              "C Return, no send into it: Post, no choice held");
    }
    auto emptyPre = ui::setReturnPre(12, true);
    check(emptyPre.refusal.empty() && emptyPre.ops.size() == 1 && sub.submit(std::move(emptyPre.ops)).ok &&
              sub.nextUndo()->label == "Change Pre/Post" && sub.nextUndo()->opCount == 1 &&
              ui::returnPre(view.current()->tracks, 12) && view.current()->findTrack(12)->returnSendTap->explicitChoice,
          "Pre on a return no send reaches: one op, one undo step, and the return holds it");
    auto later = ui::setSend(*view.current(), 2, 12, -3);
    check(later.ops.size() == 2 && sub.submit(std::move(later.ops)).ok && ui::findSend(view.current()->sends, 2, 12) != nullptr &&
              ui::findSend(view.current()->sends, 2, 12)->preFader && ui::returnPre(view.current()->tracks, 12),
          "a send made afterwards taps before the fader");
    auto post = ui::setReturnPre(12, false);
    check(post.ops.size() == 1 && sub.submit(std::move(post.ops)).ok && !ui::returnPre(view.current()->tracks, 12) &&
              view.current()->findTrack(12)->returnSendTap->explicitChoice && !ui::findSend(view.current()->sends, 2, 12)->preFader,
          "Post again moves the send after the fader; the choice stays the return's");
    check(sub.undo().ok && ui::returnPre(view.current()->tracks, 12) && ui::findSend(view.current()->sends, 2, 12)->preFader &&
              sub.undo().ok && sub.undo().ok && !ui::returnPre(view.current()->tracks, 12) && sub.undo().ok &&
              view.current()->findTrack(12) == nullptr,
          "undo: Pre again, the send gone, C back to Post, then C gone");
    check(sub.undo().ok && sub.undo().ok && !ui::returnPre(view.current()->tracks, 10) &&
              !view.current()->findTrack(10)->returnSendTap->explicitChoice && !ui::findSend(view.current()->sends, 2, 10)->preFader,
          "undo puts A back to Post, its choice gone and its sends after the fader");

    const auto beforeDelay = view.current()->findTrack(2)->delaySamples;
    auto delayEdit = ui::setTrackDelay(view.current()->tracks, view.current()->sampleRate, 2, 5.);
    check(sub.submit(std::move(delayEdit.ops)).ok && sub.nextUndo() && sub.nextUndo()->label == "Change Value",
          "SC-525: track delay is recorded as Change Value");
    check(sub.undo().ok && view.current()->findTrack(2)->delaySamples == beforeDelay,
          "SC-525: Undo restores the original delay in samples");

    // Enable All Sends on B Delay (Live 12 §18.4): a row to A and to itself, each with its own id, fully
    // down, one step; again, nothing to do. A second sidechain row, above every send's id again: the
    // batch's ids are consecutive from the highest routing id.
    check(sidechain(700) && view.current()->maxRoutingId == 700, "a second sidechain row, id 700, above every send's");
    const std::vector<std::int64_t> both{10, 11};
    auto all = ui::enableAllSends(*view.current(), 11, both);
    check(all.refusal.empty() && all.ops.size() == 4 && all.ops[0].opType == "routing.connect" &&
              all.ops[2].opType == "routing.connect" && all.ops[0].payload["id"] == 701 && all.ops[2].payload["id"] == 702 &&
              sub.submit(std::move(all.ops)).ok && sub.nextUndo()->label == "Enable All Sends" &&
              ui::findSend(view.current()->sends, 11, 10) != nullptr && ui::findSend(view.current()->sends, 11, 11) != nullptr &&
              view.current()->maxRoutingId == 702,
          "Enable All Sends: B to A and B to itself, two new rows with consecutive ids past the sidechain's, one undo step");
    check(ui::enableAllSends(*view.current(), 11, both).refusal == "Every send of this return is on already.",
          "again: every send is on already");

    // No id left: a routing row at INT64_MAX. A new send, from a knob, Enable Send or Enable All Sends,
    // is refused with the reason and writes nothing; an existing row's level still moves. The row
    // undone, the next send takes the id after the highest again.
    constexpr auto lastId = std::numeric_limits<std::int64_t>::max();
    check(sidechain(lastId) && view.current()->maxRoutingId == lastId, "a routing row at INT64_MAX: the highest id the file can hold");
    {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", 12}, {"kind", "return"}, {"name", "C Return"}, {"index", 2}};
        r.label = "Create track";
        check(sub.submit(std::move(r)).ok, "C Return again, which no send of B reaches");
    }
    auto noId = ui::setSend(*view.current(), 2, 11, -6);
    check(noId.ops.empty() && noId.refusal == ui::kSendNoIdLeft, "a new send from a knob is refused: no routing id is left");
    auto noIdEnable = ui::enableSend(*view.current(), 3, 10, false);
    check(noIdEnable.ops.empty() && noIdEnable.refusal == ui::kSendNoIdLeft, "Disable Send on a send without a row: refused the same");
    const auto noIdDisable = ui::enableAllSends(*view.current(), 2, {10, 11}, false);
    check(noIdDisable.ops.empty() && noIdDisable.refusal == ui::kSendNoIdLeft,
          "SC-460: Disable All Sends cannot partially disable an existing route when no new ID fits");
    auto noIdAll = ui::enableAllSends(*view.current(), 11, {10, 11, 12});
    check(noIdAll.ops.empty() && noIdAll.refusal == ui::kSendNoIdLeft,
          "Enable All Sends needing one new row: refused whole, nothing switched on");
    auto level = ui::setSend(*view.current(), 2, 10, -20);
    check(level.refusal.empty() && level.ops.size() == 1 && sub.submit(std::move(level.ops)).ok &&
              ui::findSend(view.current()->sends, 2, 10)->gainDb == -20.0,
          "an existing row's level still moves");
    check(sub.undo().ok && sub.undo().ok && sub.undo().ok && view.current()->maxRoutingId == 702 &&
              view.current()->findTrack(12) == nullptr,
          "undo: the level, C Return and the INT64_MAX row");
    // DF-W35 (b): the last new row may take INT64_MAX itself, with no id counted past it.
    check(sidechain(lastId - 1) && view.current()->maxRoutingId == lastId - 1, "a routing row one below INT64_MAX");
    {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", 12}, {"kind", "return"}, {"name", "C Return"}, {"index", 2}};
        r.label = "Create track";
        check(sub.submit(std::move(r)).ok, "C Return once more");
    }
    auto lastRow = ui::enableAllSends(*view.current(), 11, {10, 11, 12});
    check(lastRow.refusal.empty() && lastRow.ops.size() == 2 && lastRow.ops[0].payload["id"] == lastId &&
              sub.submit(std::move(lastRow.ops)).ok && ui::findSend(view.current()->sends, 11, 12) != nullptr &&
              ui::findSend(view.current()->sends, 11, 12)->id == lastId,
          "Enable All Sends needing one row: it takes INT64_MAX and lands");
    check(sub.undo().ok && sub.undo().ok && sub.undo().ok && view.current()->maxRoutingId == 702 &&
              view.current()->findTrack(12) == nullptr,
          "undo: the row, C Return and the sidechain");
    // Two rows ending at INT64_MAX: consecutive ids, the last the maximum itself.
    check(sidechain(lastId - 2) && view.current()->maxRoutingId == lastId - 2, "a routing row two below INT64_MAX");
    {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", 12}, {"kind", "return"}, {"name", "C Return"}, {"index", 2}};
        r.label = "Create track";
        check(sub.submit(std::move(r)).ok, "C Return, then");
    }
    check(ui::enableAllSends(*view.current(), 12, {10, 11, 12}).refusal == ui::kSendNoIdLeft,
          "three new rows from two below INT64_MAX do not fit: refused whole");
    auto twoRows = ui::enableAllSends(*view.current(), 12, {10, 12});
    check(twoRows.refusal.empty() && sub.submit(std::move(twoRows.ops)).ok &&
              ui::findSend(view.current()->sends, 12, 10) != nullptr &&
              ui::findSend(view.current()->sends, 12, 10)->id == lastId - 1 &&
              ui::findSend(view.current()->sends, 12, 12) != nullptr &&
              ui::findSend(view.current()->sends, 12, 12)->id == lastId,
          "two new rows: INT64_MAX - 1, then INT64_MAX itself, and they land");
    check(sub.undo().ok && sub.undo().ok && sub.undo().ok && view.current()->maxRoutingId == 702 &&
              view.current()->findTrack(12) == nullptr,
          "undo: the rows, C Return and the sidechain");
    auto after = ui::setSend(*view.current(), 2, 11, -6);
    check(after.refusal.empty() && after.ops.size() == 2 && after.ops[0].payload["id"] == 703 && sub.submit(std::move(after.ops)).ok &&
              ui::findSend(view.current()->sends, 2, 11) != nullptr && ui::findSend(view.current()->sends, 2, 11)->id == 703,
          "the next send takes 703, one past the highest again, and commits");
}

void audioDropAsOneStep() {
    section("An audio file dropped on the arrangement: the pool row, the clip and its audio, one step (#308)");
    adi::test::TempDirectory temp("ui_seams", "drop");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    bool made = true;
    for (const auto& [id, kind, name] : {std::tuple{1, "audio", "Drums"}, std::tuple{2, "midi", "Bass"},
                                         std::tuple{3, "return", "A Reverb"}, std::tuple{4, "master", "Main"}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", name}};
        r.label = "Create track";
        made = sub.submit(std::move(r)).ok && made;
    }
    check(made, "an audio track, a MIDI track, a return and Main");
    const auto& snap = *view.current();
    check(ui::audioDropRefusal(snap, 1).empty() && ui::audioDropRefusal(snap, 0).empty() &&
              ui::audioDropRefusal(snap, 2).empty() && !ui::audioDropRefusal(snap, 3).empty() &&
              !ui::audioDropRefusal(snap, 4).empty() && !ui::audioDropRefusal(snap, 99).empty(),
          "an audio track, an empty MIDI track (SC-567) or the drop area takes the file; a return, Main or no "
          "track refuses it");
    // Half a second at 44.1 kHz: a beat at the default 120 BPM.
    const auto wav = temp.path() / "snare.wav";
    {
        std::vector<float> samples(22050, .25f);
        audio::WavWriter writer(wav, 44100, 1, audio::WavFormat::Pcm16);
        writer.write(samples.data(), static_cast<std::uint32_t>(samples.size()));
    }
    auto capture = [&store, &wav](std::int64_t id) {
        ui::AudioImport import;
        OpRequest captured;
        const auto r = media::prepareImport(*store, wav, id, 1, captured);
        if (r.ok && r.audio) {
            import.mediaId = r.mediaId;
            import.sampleRate = r.audio->sampleRate;
            import.frames = r.audio->frames;
            import.media = std::move(captured);
        }
        return import;
    };
    const auto bar2 = textproj::kWhole;
    auto edit = ui::dropAudio(*view.current(), 1, bar2, "snare", capture(1));
    check(edit.refusal.empty() && edit.ops.size() == 3 && edit.ops[0].opType == "media.import" &&
              edit.ops[1].opType == "clip.create" && edit.ops[1].payload["kind"] == "audio" &&
              edit.ops[1].payload["pos"] == bar2 && edit.ops[2].opType == "clip.attachAudio" &&
              edit.ops[2].payload["frames"] == 22050 && edit.select == 1 && edit.clip == 1,
          "on Drums at bar 2: the pool row, the clip, its audio");
    const auto length = edit.ops[1].payload["length"].get<std::int64_t>();
    check(std::abs(length - textproj::kPPQ) <= 1, "half a second at 120 BPM is one beat long");
    check(sub.submit(std::move(edit.ops)).ok && sub.nextUndo()->opCount == 3 &&
              sub.nextUndo()->label == "Insert Audio Clip",
          "one undo step, named");
    const auto* drums = view.current()->findTrack(1);
    check(drums != nullptr && drums->clips.size() == 1 && drums->clips[0]->name == "snare" &&
              drums->clips[0]->posTicks == bar2,
          "the snapshot has the clip on Drums at bar 2");

    // The same file again, below the tracks: the pool row is reused, and a new audio track holds it.
    auto again = ui::dropAudio(*view.current(), 0, 0, "snare", capture(2));
    check(again.refusal.empty() && again.ops.size() == 3 && again.ops[0].opType == "track.create" &&
              again.ops[0].payload["kind"] == "audio" && again.ops[0].payload["id"] == 5 &&
              again.ops[1].payload["track"] == 5 && again.ops[2].payload["media"] == 1 && again.select == 5 &&
              again.clip == 2,
          "the drop area creates a new audio track and reuses the pool row");
    check(sub.submit(std::move(again.ops)).ok && view.current()->findTrack(5) != nullptr &&
              view.current()->findTrack(5)->clips.size() == 1 && view.current()->findTrack(5)->monitorMode == 0,
          "SC-249: the drop lands on a new audio track with Monitor Off");
    check(sub.undo().ok && view.current()->findTrack(5) == nullptr, "undo takes the new track away with its clip");
    check(sub.undo().ok && view.current()->findTrack(1)->clips.empty(), "and the first drop");
    check(ui::dropAudio(*view.current(), 1, 0, "x", ui::AudioImport{}).refusal == "That file holds no audio ADI can play." &&
              !ui::dropAudio(*view.current(), 3, 0, "x", capture(3)).refusal.empty(),
          "no audio, or a return track, is refused with the reason");
}

void rangeEditsSplitCrossingClips() {
    section("E1: Delete over half a clip trims it; 0 over a clip's right edge, or inside it, splits it and deactivates the part inside");
    {
        adi::test::TempDirectory temp("ui_seams", "range-delete");
        auto store = clipProject(temp.path() / "p.adi");
        if (!store) { check(false, "store created"); return; }
        engine::ProjectView view;
        ui::OpSubmitter sub(*store, view);
        view.refresh(*store);
        // The selection: the clip's second half, on its track.
        const auto content = ui::rangeContent(view.current()->tracks, {21}, kHalfTicks, kClipTicks);
        check(content.inside.empty() && content.crossing == 1 && content.crossers.size() == 1 &&
                  content.crossers.front()->id == 7,
              "half a clip selected: no clip inside, the one clip crossing the selection's start");
        clip_edit::RangeSelection range{{21}, {0, kHalfTicks}, {0, kClipTicks}};
        auto prepared = clip_edit::prepareDeleteRange(*store, range, 48000);
        check(prepared.ok && prepared.options.expectHead.has_value(), "the engine prepared the delete, with the head it expects");
        const auto ops = prepared.requests.size();
        const auto r = sub.commitPrepared(std::move(prepared), &clip_edit::commitPrepared);
        check(r.ok && r.txnId != 0 && r.seqs.size() == ops, "committed in one transaction, every prepared op");
        check(clipLength(*store, 7) == kHalfTicks, "the outside half stays as a clip");
        const auto step = sub.nextUndo();
        check(step && step->txnId == r.txnId && static_cast<std::size_t>(step->opCount) == ops, "one undo step");
        check(sub.undo().ok && clipLength(*store, 7) == kClipTicks, "undo makes the clip whole again");
    }
    {
        adi::test::TempDirectory temp("ui_seams", "range-zero");
        auto store = clipProject(temp.path() / "p.adi");
        if (!store) { check(false, "store created"); return; }
        engine::ProjectView view;
        ui::OpSubmitter sub(*store, view);
        view.refresh(*store);
        // From the clip's middle past its end: the right edge is inside the selection.
        const auto content = ui::rangeContent(view.current()->tracks, {21}, kHalfTicks, kClipTicks + kHalfTicks);
        const auto split = ui::edgeSplit(content, kHalfTicks, kClipTicks + kHalfTicks);
        check(split && split->clip == 7 && split->at == kHalfTicks && split->insideIsRight,
              "the split falls at the selection's start, the right part inside it");
        const auto right = ui::audio_drop_detail::newClipId(*view.current());
        auto prepared = clip_edit::prepareSplit(*store, 7, right, {0, kHalfTicks}, 48000);
        OpRequest mute;
        mute.opType = "clip.setMute";
        mute.payload = {{"id", right}, {"muted", true}};
        mute.label = "Deactivate Clip";
        mute.targetKind = "clip";
        mute.targetId = right;
        const auto ops = prepared.requests.size() + 1;
        const auto r = sub.commitPrepared(std::move(prepared), &clip_edit::commitPrepared, std::move(mute));
        check(r.ok && r.seqs.size() == ops, "the split and the window's deactivation in one batch");
        check(clipLength(*store, 7) == kHalfTicks && clipLength(*store, right) == kHalfTicks && !clipMuted(*store, 7) &&
                  clipMuted(*store, right),
              "the left part plays, the right part is deactivated");
        const auto step = sub.nextUndo();
        check(step && static_cast<std::size_t>(step->opCount) == ops, "one undo step");
        check(sub.undo().ok && clipLength(*store, 7) == kClipTicks && clipLength(*store, right) == -1 && !clipMuted(*store, 7),
              "undo puts the whole clip back, playing");
        // A selection inside the clip (both edges in it): the two-point split, the middle deactivated,
        // one batch.
        view.refresh(*store);
        const auto inside = ui::rangeContent(view.current()->tracks, {21}, kHalfTicks / 2, kHalfTicks);
        const auto two = ui::edgeSplit(inside, kHalfTicks / 2, kHalfTicks);
        check(two && two->clip == 7 && two->at == kHalfTicks / 2 && two->second == kHalfTicks,
              "a selection inside one clip cuts at both of its edges");
        const auto middle = ui::audio_drop_detail::newClipId(*view.current());
        auto both = clip_edit::prepareSplit(*store, 7, middle, middle + 1, {0, kHalfTicks / 2}, {0, kHalfTicks}, 48000);
        OpRequest off;
        off.opType = "clip.setMute";
        off.payload = {{"id", middle}, {"muted", true}};
        off.label = "Deactivate Clip";
        const auto count = both.requests.size() + 1;
        const auto r2 = sub.commitPrepared(std::move(both), &clip_edit::commitPrepared, std::move(off));
        check(r2.ok && r2.seqs.size() == count, "the two cuts and the deactivation in one batch");
        check(clipLength(*store, 7) == kHalfTicks / 2 && clipLength(*store, middle) == kHalfTicks / 2 &&
                  clipLength(*store, middle + 1) == kClipTicks - kHalfTicks && clipMuted(*store, middle) &&
                  !clipMuted(*store, 7) && !clipMuted(*store, middle + 1),
              "three pieces, the middle one deactivated");
        const auto step2 = sub.nextUndo();
        check(step2 && static_cast<std::size_t>(step2->opCount) == count, "one undo step");
        check(sub.undo().ok && clipLength(*store, 7) == kClipTicks && clipLength(*store, middle) == -1,
              "undo puts the whole clip back");
        // Over the edges of two clips, or of one beside a whole one: no split; the note says why.
        engine::ClipNode first, second, whole;
        first.id = 1, first.posTicks = 0, first.lengthTicks = 100;
        second.id = 2, second.posTicks = 150, second.lengthTicks = 100;
        whole.id = 3, whole.posTicks = 110, whole.lengthTicks = 20;
        ui::RangeContent pair;
        pair.crossing = 2;
        pair.crossers = {&first, &second};
        check(!ui::edgeSplit(pair, 50, 200), "0 over two clips' edges: no split");
        ui::RangeContent beside;
        beside.crossing = 1;
        beside.crossers = {&first};
        beside.inside = {&whole};
        check(!ui::edgeSplit(beside, 50, 140), "0 over one clip's edge beside a whole clip: no split");
        check(ui::range_edits_detail::crossingNote(1).find("one clip") != std::string::npos,
              "the note names the limit: one clip, no whole one beside it");
    }
}
void rangeEditsAsBatches() {
    section("A time selection across tracks: Delete and 0 on its whole clips, one step each (Live 12 manual 6.9)");
    adi::test::TempDirectory temp("ui_seams", "range");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    const auto bar = textproj::kWhole;
    bool made = true;
    for (std::int64_t id = 1; id <= 3; ++id) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", "midi"}, {"name", "Track " + std::to_string(id)}, {"index", id - 1}};
        r.label = "Create track";
        made = sub.submit(std::move(r)).ok && made;
    }
    // Track 1: bar 1; Track 2: bar 2; Track 3: from bar 2.5 to 3.5, across the selection's end.
    for (const auto& [id, track, pos, length] :
         {std::tuple<std::int64_t, std::int64_t, std::int64_t, std::int64_t>{1, 1, 0, bar},
          {2, 2, bar, bar}, {3, 3, bar + bar / 2, bar}}) {
        OpRequest r;
        r.opType = "clip.create";
        r.payload = {{"id", id}, {"track", track}, {"kind", "midi"}, {"pos", pos}, {"length", length}};
        r.label = "Create clip";
        made = sub.submit(std::move(r)).ok && made;
    }
    check(made, "three tracks, a clip on each");

    // The tracks a selection covers: from its track to its far track, either way round.
    const ui::SnapshotReader reader(view.current());
    ui::ArrangementGeometry geo;
    geo.selection.track = 1;
    check(geo.selectedTracks(reader) == std::vector<std::int64_t>{1} && !geo.inSelection(reader, 2),
          "without a far track, the selection is its one track");
    geo.selection.toTrack = 3;
    check(geo.selectedTracks(reader) == std::vector<std::int64_t>{1, 2, 3} && geo.inSelection(reader, 2),
          "with one, every track between");
    geo.selection.track = 3;
    geo.selection.toTrack = 1;
    check(geo.selectedTracks(reader) == std::vector<std::int64_t>{1, 2, 3}, "dragged upwards too");

    const std::vector<std::int64_t> all{1, 2, 3};
    const auto content = ui::rangeContent(view.current()->tracks, all, 0, 2 * bar);
    check(content.inside.size() == 2 && content.crossing == 1, "bars 1 and 2: two clips inside, one across the end");
    auto off = ui::deactivateRange(view.current()->tracks, all, 0, 2 * bar);
    check(off.refusal.empty() && off.ops.size() == 2 && off.ops[0].opType == "clip.setMute" &&
              off.ops[0].payload["muted"] == true,
          "0 deactivates the two clips inside");
    const auto note = ui::rangeNote(view.current()->tracks, all, 0, 2 * bar);
    check(note.find("1 clip crosses") != std::string::npos && note.find("split") != std::string::npos,
          "and says the one across the edge waits for Split");
    check(sub.submit(std::move(off.ops)).ok && sub.nextUndo()->opCount == 2 &&
              sub.nextUndo()->label == "Deactivate Clips",
          "one undo step, named");
    auto on = ui::deactivateRange(view.current()->tracks, all, 0, 2 * bar);
    check(on.ops.size() == 2 && on.ops[0].payload["muted"] == false && on.ops[0].label == "Activate Clips" &&
              sub.submit(std::move(on.ops)).ok, // submitted: undo restores a deleted clip exactly, muted included (chain)
          "0 again, every one deactivated: activates them");
    auto gone = ui::deleteRange(view.current()->tracks, all, 0, 2 * bar);
    check(gone.ops.size() == 2 && gone.ops[0].opType == "clip.delete" && sub.submit(std::move(gone.ops)).ok &&
              sub.nextUndo()->label == "Delete Clips" && view.current()->findTrack(1)->clips.empty() &&
              view.current()->findTrack(2)->clips.empty() && view.current()->findTrack(3)->clips.size() == 1,
          "Delete removes the clips inside, on every track; the one across the edge stays");
    check(sub.undo().ok && view.current()->findTrack(1)->clips.size() == 1 && view.current()->findTrack(2)->clips.size() == 1,
          "one undo brings both back");
    check(ui::deleteRange(view.current()->tracks, {3}, 0, 2 * bar).refusal.find("crosses") != std::string::npos &&
              ui::deleteRange(view.current()->tracks, all, 5 * bar, 6 * bar).refusal ==
                  "There is nothing in the selection to delete.",
          "only a clip across the edge, or nothing: refused, with the reason");

    // The far track is kept with the rest of the selection, and a selection written without one
    // reads as one track.
    {
        ui::SessionState session(*store);
        ui::Selection chosen;
        chosen.track = 1;
        chosen.toTrack = 3;
        chosen.start = 0;
        chosen.end = bar;
        std::string why;
        check(session.select(chosen, why), "a selection across tracks is kept");
    }
    check(ui::SessionState(*store).selection().toTrack == 3, "and read back with its far track");
    // The tracks picked with Ctrl/Cmd+click are kept too, so an undo puts them back.
    {
        ui::SessionState session(*store);
        ui::Selection chosen;
        chosen.track = 1;
        chosen.picked = {3, 4};
        std::string why;
        check(session.select(chosen, why), "a selection with picked tracks is kept");
    }
    check(ui::SessionState(*store).selection().picked == std::vector<std::int64_t>{3, 4},
          "and read back with them");

    // Clips picked with Ctrl/Cmd+click (Live's "Select Multiple Items", §42.5): the geometry counts
    // them, Delete and 0 act on them all, and the session keeps them.
    geo.selection = {};
    geo.selection.clip = 1;
    geo.selection.pickedClips = {3, 1};
    check(geo.clipSelected(1) && geo.clipSelected(3) && !geo.clipSelected(2) &&
              geo.selectedClips() == std::vector<std::int64_t>{1, 3},
          "the clicked clip and the one picked besides it are selected, the clicked one first");
    auto quiet = ui::deactivateClips(view.current()->tracks, geo.selectedClips());
    check(quiet.refusal.empty() && quiet.ops.size() == 2 && quiet.ops[0].label == "Deactivate Clips" &&
              sub.submit(std::move(quiet.ops)).ok && view.current()->findTrack(1)->clips[0]->muted &&
              view.current()->findTrack(3)->clips[0]->muted && !view.current()->findTrack(2)->clips[0]->muted,
          "0 deactivates both picked clips, one step; the third stays");
    auto loud = ui::deactivateClips(view.current()->tracks, geo.selectedClips());
    check(loud.ops.size() == 2 && loud.ops[0].label == "Activate Clips" && loud.ops[0].payload["muted"] == false,
          "0 again, both off: activates them");
    auto one = ui::deactivateClips(view.current()->tracks, {2});
    check(one.ops.size() == 1 && one.ops[0].label == "Deactivate Clip", "one clip is named as one");
    auto both = ui::deleteClips(view.current()->tracks, geo.selectedClips());
    check(both.ops.size() == 2 && both.ops[0].label == "Delete Clips" && sub.submit(std::move(both.ops)).ok &&
              view.current()->findTrack(1)->clips.empty() && view.current()->findTrack(3)->clips.empty() &&
              view.current()->findTrack(2)->clips.size() == 1,
          "Delete removes both picked clips, one step");
    check(sub.undo().ok && sub.undo().ok && view.current()->findTrack(1)->clips.size() == 1 &&
              !view.current()->findTrack(1)->clips[0]->muted,
          "two undos bring them back, active");
    check(ui::deleteClips(view.current()->tracks, {99}).refusal == "Select a clip to delete.",
          "no clip left to act on: refused, with the reason");
    // Dragged together (§6.7): each keeps its track, by the same offset; none before the start.
    auto later = ui::moveClips(view.current()->tracks, {1, 3}, bar);
    check(later.ops.size() == 2 && later.ops[0].label == "Drop Clip(s)" && later.ops[0].payload["to"] == bar &&
              later.ops[0].payload["track"] == 1 && later.ops[1].payload["to"] == bar + bar / 2 + bar &&
              later.ops[1].payload["track"] == 3 && sub.submit(std::move(later.ops)).ok &&
              view.current()->findTrack(1)->clips[0]->posTicks == bar,
          "two clips moved a bar later together, each on its own track, one step");
    check(sub.undo().ok && view.current()->findTrack(1)->clips[0]->posTicks == 0, "undo");
    auto early = ui::moveClips(view.current()->tracks, {2, 3}, -2 * bar);
    check(early.ops.size() == 2 && early.ops[0].payload["to"] == 0 && early.ops[1].payload["to"] == bar / 2,
          "moved earlier than the start allows: the offset stops where the earliest reaches bar 1");
    check(ui::moveClips(view.current()->tracks, {1}, -bar).ops.empty() &&
              ui::moveClips(view.current()->tracks, {99}, bar).refusal == "Select a clip to move.",
          "a clip already at the start moves nowhere; a missing one is refused");
    // Across tracks, each by the same rows, while every one lands on a track that can take it.
    const std::vector<std::int64_t> lanes{1, 2, 3};
    const auto down = ui::clipsAcross(view.current()->tracks, lanes, {1, 2}, 1);
    check(down && *down == ui::ClipTracks{{1, 2}, {2, 3}}, "two clips a row down: track 1's to 2, track 2's to 3");
    check(!ui::clipsAcross(view.current()->tracks, lanes, {1, 2}, 2) &&
              !ui::clipsAcross(view.current()->tracks, {1, 2}, {3}, 0) &&
              ui::clipsAcross(view.current()->tracks, lanes, {1}, 0)->empty(),
          "past the last lane, or from a track not in the lanes: none moves across; no rows: none changes track");
    auto lower = ui::moveClips(view.current()->tracks, {1, 2}, 0, *down);
    check(lower.ops.size() == 2 && lower.ops[0].payload["track"] == 2 && lower.ops[1].payload["track"] == 3 &&
              !sub.submit(std::move(lower.ops)).ok && view.current()->findTrack(1)->clips.size() == 1 &&
              view.current()->findTrack(3)->clips.size() == 1,
          "a raw batch that would cover another clip refuses both moves");
    auto touching = ui::moveClips(view.current()->tracks, {1}, 0, {{1, 2}});
    check(touching.ops.size() == 1 && sub.submit(std::move(touching.ops)).ok &&
              view.current()->findTrack(1)->clips.empty() && view.current()->findTrack(2)->clips.size() == 2,
          "a plain move onto the next track can touch the clip already there");
    check(sub.undo().ok && view.current()->findTrack(1)->clips.size() == 1, "undo");
    {
        ui::SessionState session(*store);
        ui::Selection chosen;
        chosen.track = 1;
        chosen.clip = 1;
        chosen.pickedClips = {3};
        std::string why;
        check(session.select(chosen, why), "a selection with picked clips is kept");
    }
    check(ui::SessionState(*store).selection().pickedClips == std::vector<std::int64_t>{3}, "and read back with them");
}

// Undo of Delete Track and of Ungroup Tracks brings the track, or the group, back WHOLE: the
// engine's `track.delete` captures the subtree and its children (OPS.md §6.3; #401, window log
// N37). The window's two batches are unchanged by that; this pins what they rely on, through the
// window's own requests: Delete Track as `AdiRootComponent::deleteTrack` sends it, Ungroup as
// `ungroupTrack` builds it. Live 12 manual 18.2 ("Tracks are deleted using the Edit menu's Delete
// command"), 18.3 (Ungroup Tracks), 41.5 (Undo, Ctrl/Cmd+Z). Parity-7.3 row 33.
void deleteTrackAndUngroupComeBackWhole() {
    section("Delete Track and Ungroup Tracks undone: the track, or the group, comes back whole (OPS.md 6.3, N37)");
    adi::test::TempDirectory temp("ui_seams", "whole");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    // A device's plug-in reference is the catalogue's row, not an op (as test_ui_document.cpp seeds it).
    store->db().exec("INSERT INTO plugin_refs(id,format,uid,name) VALUES(1,'internal','test','Test effect')");
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    auto request = [](const char* type, Payload payload, const char* label) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.label = label;
        return r;
    };
    bool made = true;
    for (const auto& [id, kind, name, index] : {std::tuple{1, "master", "Main", 0}, std::tuple{2, "return", "A Reverb", 0},
                                                std::tuple{3, "midi", "Lead", 0}, std::tuple{4, "audio", "Kick", 1}})
        made = sub.submit(request("track.create", {{"id", id}, {"kind", kind}, {"name", name}, {"index", index}},
                                  "Create track"))
                   .ok &&
               made;
    check(made, "Main, A Reverb, Lead and Kick");
    const auto track = [&view](std::int64_t id) { return view.current()->findTrack(id); };
    // The devices a track holds, read from the file: the snapshot carries no devices.
    auto devicesOn = [&store](std::int64_t id) {
        SQLite::Statement st(store->db(), "SELECT COUNT(*), COALESCE(MAX(d.name), '') FROM devices d "
                                          "JOIN device_chains c ON d.chain_id = c.id WHERE c.track_id = ?");
        st.bind(1, id);
        std::pair<std::int64_t, std::string> out{-1, ""};
        if (st.executeStep()) out = {st.getColumn(0).getInt64(), st.getColumn(1).getString()};
        return out;
    };
    auto order = [&view] {
        const ui::SnapshotReader reader(view.current());
        std::vector<ui::TrackRow> rows;
        ui::rowsFromSnapshot(reader, rows);
        ui::TrackOrder built;
        built.build(reader, rows);
        std::vector<std::pair<std::int64_t, std::uint32_t>> out;
        for (const auto& p : built.places()) out.emplace_back(p.id, p.depth);
        return out;
    };
    using Order = std::vector<std::pair<std::int64_t, std::uint32_t>>;

    // Lead dressed: a clip, a device, a colour and a send into A Reverb, as one step.
    constexpr std::int64_t bar = 4 * textproj::kPPQ;
    std::vector<OpRequest> dress;
    dress.push_back(request("clip.create", {{"id", 1}, {"track", 3}, {"kind", "midi"}, {"pos", 0}, {"length", bar}},
                            "Dress Lead"));
    dress.push_back(request("chain.create", {{"id", 1}, {"track", 3}, {"ord", 0}, {"name", "Devices"}}, "Dress Lead"));
    dress.push_back(request("device.insert",
                            {{"id", 1}, {"chain", 1}, {"ord", 0}, {"ref", 1}, {"name", "Test effect"}, {"latency", 0}},
                            "Dress Lead"));
    dress.push_back(request("track.setColor", {{"id", 3}, {"color", 26}}, "Dress Lead"));
    auto send = ui::setSend(*view.current(), 3, 2, -6.0);
    check(send.refusal.empty() && send.ops.size() == 2, "the send's row and its level");
    for (auto& r : send.ops) dress.push_back(std::move(r));
    check(sub.submit(std::move(dress)).ok, "Lead dressed");
    // Lead as dressed, under `parent` (0 at the top; the group, once it is in one), first in it.
    auto leadWhole = [&](std::int64_t parent) {
        const auto* lead = track(3);
        const auto* toReverb = ui::findSend(view.current()->sends, 3, 2);
        return lead != nullptr && lead->kind == "midi" && lead->name == "Lead" && lead->parent == parent &&
               lead->indexInParent == 0 && lead->color && *lead->color == 26 && lead->clips.size() == 1 &&
               lead->clips[0]->id == 1 && devicesOn(3) == std::pair<std::int64_t, std::string>{1, "Test effect"} &&
               toReverb != nullptr && toReverb->gainDb == -6.0 && toReverb->enabled;
    };
    check(leadWhole(0), "Lead holds its clip, its device, colour 26 and a send into A Reverb at -6 dB");
    check(order() == Order{{3, 0}, {4, 0}, {2, 0}, {1, 0}}, "Lead, Kick, A Reverb, then Main");

    // Delete Track, the window's one request (ui_shell.cpp, AdiRootComponent::deleteTrack).
    check(sub.submit(request("track.delete", {{"id", 3}}, "Delete Track")).ok && track(3) == nullptr &&
              devicesOn(3).first == 0 && ui::findSend(view.current()->sends, 3, 2) == nullptr &&
              order() == Order{{4, 0}, {2, 0}, {1, 0}} && sub.nextUndo() && sub.nextUndo()->label == "Delete Track" &&
              sub.nextUndo()->opCount == 1,
          "Delete Track takes Lead, its device and its send; one step, named as the Edit menu names it");
    check(sub.undo().ok && leadWhole(0) && order() == Order{{3, 0}, {4, 0}, {2, 0}, {1, 0}} && sub.nextRedo() &&
              sub.nextRedo()->label == "Delete Track",
          "undo brings Lead back whole, where it stood: clip, device, colour and send");
    check(sub.redo().ok && track(3) == nullptr && sub.undo().ok && leadWhole(0), "redone and undone again, still whole");
    check(track(4) != nullptr && track(4)->indexInParent == 1 && devicesOn(4).first == 0, "Kick untouched throughout");

    // A group with a device, a colour and its strip's settings; Ungroup; undo.
    auto grouped = ui::groupTrack(view.current()->tracks, 3);
    check(grouped.refusal.empty() && grouped.select == 5 && sub.submit(std::move(grouped.ops)).ok &&
              order() == Order{{5, 0}, {3, 1}, {4, 0}, {2, 0}, {1, 0}},
          "Lead grouped: the group where Lead stood");
    std::vector<OpRequest> strip;
    strip.push_back(request("chain.create", {{"id", 2}, {"track", 5}, {"ord", 0}, {"name", "Devices"}}, "Dress Group"));
    strip.push_back(request("device.insert",
                            {{"id", 2}, {"chain", 2}, {"ord", 0}, {"ref", 1}, {"name", "Group effect"}, {"latency", 0}},
                            "Dress Group"));
    strip.push_back(request("mixer.setVolume", {{"id", 5}, {"db", -3.5}}, "Dress Group"));
    strip.push_back(request("mixer.setPan", {{"id", 5}, {"pan", 0.25}}, "Dress Group"));
    strip.push_back(request("track.setColor", {{"id", 5}, {"color", 7}}, "Dress Group"));
    check(sub.submit(std::move(strip)).ok, "the group dressed");
    auto groupWhole = [&] {
        const auto* g = track(5);
        const auto* lead = track(3);
        return g != nullptr && g->kind == "group" && g->parent == 0 && g->indexInParent == 0 && g->volumeDb == -3.5f &&
               g->pan == 0.25f && g->color && *g->color == 7 &&
               devicesOn(5) == std::pair<std::int64_t, std::string>{1, "Group effect"} && lead != nullptr &&
               lead->parent == 5;
    };
    check(groupWhole(), "the group holds a device, colour 7, its fader at -3.5 dB and its pan at 0.25, Lead inside it");

    auto ungroup = ui::ungroupTrack(view.current()->tracks, 5);
    check(ungroup.refusal.empty() && sub.submit(std::move(ungroup.ops)).ok && track(5) == nullptr &&
              devicesOn(5).first == 0 && track(3) != nullptr && track(3)->parent == 0 &&
              order() == Order{{3, 0}, {4, 0}, {2, 0}, {1, 0}} && sub.nextUndo()->label == "Ungroup Tracks",
          "Ungroup Tracks puts Lead where the group stood and removes the group, device and strip with it");
    check(sub.undo().ok && groupWhole() && leadWhole(5) && order() == Order{{5, 0}, {3, 1}, {4, 0}, {2, 0}, {1, 0}},
          "undo brings the group back whole, Lead inside it, Lead itself untouched");
    check(sub.redo().ok && track(5) == nullptr && sub.undo().ok && groupWhole(), "redone and undone again, still whole");
}

void returnsStandBeforeMain() {
    section("the returns after the tracks, Main last: Live's foot (manual 6.1)");
    adi::test::TempDirectory temp("ui_seams", "returns");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    bool made = true;
    for (const auto& [id, kind, parent, index] :
         {std::tuple{1, "master", 0, 0}, std::tuple{2, "return", 0, 0}, std::tuple{3, "audio", 0, 0},
          std::tuple{4, "group", 0, 1}, std::tuple{5, "audio", 4, 0}}) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", kind}, {"name", "t"}, {"index", index}};
        if (parent != 0) r.payload["parent"] = parent;
        r.label = "Create track";
        made = sub.submit(std::move(r)).ok && made;
    }
    check(made, "Main and a return at index 0, a track, a group holding one");
    const ui::SnapshotReader reader(view.current());
    std::vector<ui::TrackRow> rows;
    ui::rowsFromSnapshot(reader, rows);
    ui::TrackOrder order;
    order.build(reader, rows);
    std::vector<std::int64_t> ids;
    for (const auto& p : order.places()) ids.push_back(p.id);
    check((ids == std::vector<std::int64_t>{3, 4, 5, 2, 1}), "the tracks and the group, then the return, then Main");
    check(order.places()[3].ret && order.places()[3].foot() && order.places()[4].foot() && !order.places()[2].foot(),
          "the return and Main make the foot");
    ui::ArrangementGeometry geometry;
    geometry.order = order;
    const auto all = geometry.rows(reader);
    check(geometry.footStart(all) == 3 && geometry.footTop(reader) == 3 * geometry.height,
          "without its view, the foot follows the tracks");
    geometry.lanesHeight = 1000;
    check(geometry.footTop(reader) == 1000 - 2 * geometry.height &&
              geometry.rowTop(reader, 1) == 1000 - geometry.height && geometry.rowTop(reader, 3) == 0,
          "with its view, it stands at the bottom of the lanes");
    {
        // A return may go into a group now (DF-W33; ADR-0247 d2): Group Tracks makes the group and
        // moves the return into it. Not submitted: the checks after this one read the foot as it is.
        const auto grouped = ui::groupTrack(view.current()->tracks, 2);
        check(grouped.refusal.empty() && !grouped.ops.empty() && grouped.ops.front().opType == "track.create" &&
                  std::any_of(grouped.ops.begin(), grouped.ops.end(),
                              [](const OpRequest &o) { return o.opType == "track.setParent" && o.payload.at("id") == 2; }),
              "a return can be grouped: a new group, and the return moved into it");
    }

    // A track's own colour (ADR-0211): an index into Live's palette, or none.
    auto colour = [&sub](std::int64_t id, std::int64_t value) {
        OpRequest r;
        r.opType = "track.setColor";
        r.payload = {{"id", id}, {"color", value}};
        r.label = "Recolour Track";
        return sub.submit(std::move(r)).ok;
    };
    check(colour(3, 26) && colour(5, 0xff0000), "one track given palette colour 26, another an RGB value");
    const ui::SnapshotReader coloured(view.current());
    ui::rowsFromSnapshot(coloured, rows);
    auto colourOf = [&rows](std::int64_t id) {
        for (const auto& r : rows)
            if (r.id == id) return r.colour;
        return -2;
    };
    check(colourOf(3) == 26 && colourOf(5) == -1 && colourOf(4) == -1 && colourOf(1) == -1,
          "the rows carry the index; none, or a value outside the palette, is -1");
}

void newSongColours() {
    section("SC-662: Main and the first four tracks follow one of Live's 17-colour cycles");
    test::TempDirectory temp("ui_seams", "song-colours");
    StoreError err{};
    const auto path = temp.path() / "song.adi";
    auto store = Store::createNewProject(path, err);
    check(store != nullptr, "new song for automatic colours");
    if (!store) return;
    const auto colours = [&store] {
        std::vector<int> result;
        SQLite::Statement tracks(store->db(), "SELECT color FROM tracks ORDER BY id");
        while (tracks.executeStep()) result.push_back(tracks.getColumn(0).getInt());
        return result;
    };
    const auto first = colours(); // Main, MIDI, MIDI, Audio, Audio
    constexpr int cycles[][17] = {
        {22,3,2,19,18,6,20,7,17,16,1,4,5,21,10,9,23},
        {24,11,0,16,2,1,3,15,17,6,20,23,22,10,25,26,12},
        {14,1,4,19,18,20,21,6,17,16,3,2,0,25,10,12,26},
        {17,16,3,1,2,15,0,26,14,12,24,10,25,8,20,22,21},
        {21,7,22,8,10,9,24,23,25,11,12,0,26,2,1,16,3},
        {1,14,16,0,3,2,26,24,11,25,12,9,10,23,20,6,8},
        {19,4,2,17,1,3,18,6,5,21,20,8,7,10,9,11,25},
        {0,1,2,16,15,17,18,6,4,3,7,8,10,22,24,12,25}
    };
    bool matched = false;
    for (const auto& cycle : cycles)
        for (int start = 0; start < 17; ++start)
            matched |= first == std::vector<int>{cycle[(start+16)%17], cycle[start], cycle[(start+1)%17],
                                                  cycle[(start+2)%17], cycle[(start+3)%17]};
    check(matched, "Main precedes the first MIDI track and the four tracks go forward in a measured cycle");
    store.reset();
    store = Store::open(path, err);
    check(store && colours() == first, "reopening a song never draws its colours again");
    if (!store) return;
    bool exact = true;
    for (int seed = 0; seed < 136; ++seed)
        for (int i = -19; i <= 34; ++i)
            exact &= trackColourAt(seed, i) == cycles[seed % 8][(seed / 8 + i + 34) % 17];
    check(exact, "all eight cycles wrap in both directions from each start");

    store->db().exec("UPDATE adi_meta SET value=0 WHERE key='track_colour_seed'");
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    view.refresh(*store);
    const auto insert = [&](ui::TrackEdit edit, int expected) {
        ui::colourNewTrack(store->db(), edit.ops, [](std::int64_t) { return -1; });
        if (!sub.submit(std::move(edit.ops)).ok) return false;
        const auto* track = view.current()->findTrack(edit.select);
        return track && track->color == expected;
    };
    check(insert(ui::insertReturnTrack(view.current()->tracks, 0, 6), 9) &&
              insert(ui::insertReturnTrack(view.current()->tracks, 0, 7), 10), "returns run backwards from Main");
    check(insert(ui::insertTrack(view.current()->tracks, 2, false, nullptr, 8), 18) &&
              sub.submit(ui::track_edits_detail::op("track.delete", {{"id", 8}}, "Delete Track")).ok &&
              insert(ui::insertTrack(view.current()->tracks, 4, true, nullptr, 9), 6),
          "deleting a source does not rewind the shared counter");
    check(sub.undo().ok && insert(ui::insertTrack(view.current()->tracks, 2, false, nullptr, 10), 6),
          "undoing the MIDI creation steps back for audio on another branch");

    store->db().exec("DELETE FROM adi_meta WHERE key GLOB 'track_colour_*'");
    check(insert(ui::insertTrack(view.current()->tracks, 2, true, nullptr, 11), 6) &&
              sub.submit(ui::track_edits_detail::op("track.delete", {{"id", 11}}, "Delete Track")).ok &&
              insert(ui::insertTrack(view.current()->tracks, 2, false, nullptr, 12), 20),
          "in an older song count the five existing sources once, then follow creation even after deletion");
}

void returnNamesOnOpen() {
    section("SC-612: a saved return's name and current letter");
    test::TempDirectory temp("ui_seams", "return-names");
    StoreError err{};
    const auto path = temp.path() / "p.adi";
    auto store = test::createProjectWithReturns(path, err);
    store.reset();
    store = Store::open(path, err);
    check(store != nullptr, "reopen a song with authored returns");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    view.refresh(*store);
    const auto named = [&view](int id, const char* title) {
        const auto* track = view.current()->findTrack(id);
        return track && track->name == title;
    };
    check(named(6, "A Reverb") && named(7, "B Delay") && !sub.nextUndo() &&
              store->db().execAndGet("SELECT count(*) FROM tracks WHERE name IN ('A Reverb','B Delay')").getInt() == 2,
          "opening preserves both display names and stored text without an edit");
    const auto edit = [&sub](const char* type, Payload payload) {
        return sub.submit(ui::track_edits_detail::op(type, std::move(payload), "Edit Return")).ok;
    };
    const bool deleted = edit("track.delete", {{"id", 6}});
    check(deleted && named(7, "A Delay") && ui::sendLevelLabel(view.current()->tracks, 7) == R"(Change "A-Delay")",
          "deleting A promotes B in the title and send");
    check(deleted && sub.undo().ok && named(7, "B Delay"), "undo restores both letters");
    const bool moved = edit("track.reorder", {{"id", 7}, {"index", 3}});
    check(moved && named(7, "A Delay") && named(6, "B Reverb"), "moving B ahead of A exchanges letters");
    check(moved && sub.undo().ok && named(6, "A Reverb"), "undo restores return order");
    check(edit("track.rename", {{"id", 6}, {"name", "Verb"}}) && named(6, "A Verb"),
          "an unlettered rename immediately shows the current letter");
    check(edit("track.rename", {{"id", 6}, {"name", "A Wash"}}) && named(6, "A Wash"),
          "typing the prefix does not double it");
}

void returnFollowsDevice() {
    section("SC-635: an unrenamed return follows its first device");
    test::TempDirectory temp("ui_seams", "return-device");
    StoreError err{};
    auto store = test::createProjectWithReturns(temp.path() / "p.adi", err);
    if (!store) { check(false, "create a song with A Reverb"); return; }
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    view.refresh(*store);
    const auto title = [&] { return view.current()->findTrack(6)->name; };
    const auto edit = [&](const char* type, Payload payload) {
        return sub.submit(ui::track_edits_detail::op(type, std::move(payload), "Edit Return")).ok;
    };
    check(edit("device.rename", {{"id", 1}, {"name", "Hall"}}) && title() == "A Hall",
          "SC-635: renaming the first device updates the automatic return name");
    check(edit("device.remove", {{"id", 1}}) && title() == "A Return",
          "SC-635: removing the renamed device restores A Return");
    check(sub.undo().ok && title() == "A Hall", "SC-635: Undo restores the renamed device and return");
    check(sub.undo().ok && title() == "A Reverb", "SC-635: Undo restores the original device and return");
    check(title() == "A Reverb" && edit("device.remove", {{"id", 1}}) && title() == "A Return",
          "removing the sole Reverb empties the return title");
    check(sub.undo().ok && title() == "A Reverb" && sub.redo().ok && title() == "A Return",
          "the automatic name follows Undo and Redo with the device");
    check(edit("device.insert", {{"id", 3}, {"chain", 1}, {"ord", 0}, {"ref", 2}, {"name", "Delay"}, {"latency", 0}}) &&
              title() == "A Delay", "a new effect names the empty return");
    check(edit("device.move", {{"id", 2}, {"chain", 1}, {"ord", 1}}) && title() == "A Delay" &&
              view.current()->findTrack(7)->name == "B Return" && sub.undo().ok &&
              view.current()->findTrack(7)->name == "B Delay", "moving a device updates only the affected titles");
    check(edit("track.rename", {{"id", 6}, {"name", "Space"}}) &&
              edit("device.rename", {{"id", 3}, {"name", "Echo"}}) && title() == "A Space" &&
              edit("device.remove", {{"id", 3}}) && title() == "A Space", "a user name survives device rename and removal");
}

void insertReturnTrackStandsBeforeMain() {
    section("Insert Return Track: after the returns, before Main; every index its own (manual 18.2)");
    adi::test::TempDirectory temp("ui_seams", "insert-return");
    StoreError err = StoreError::Ok;
    auto store = test::createProjectWithReturns(temp.path() / "p.adi", err);
    check(store != nullptr, "a saved project with two returns");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    view.refresh(*store);
    using Ix = std::vector<std::pair<std::int64_t, std::int64_t>>;
    // The top level by index alone, as the control projection and the engine's snapshot order it.
    auto file = [&store] {
        Ix out;
        SQLite::Statement st(store->db(),
                             "SELECT id,index_in_parent FROM tracks WHERE parent_id IS NULL ORDER BY index_in_parent,id");
        while (st.executeStep()) out.emplace_back(st.getColumn(0).getInt64(), st.getColumn(1).getInt64());
        return out;
    };
    auto shared = [&store] {
        return store->db().execAndGet("SELECT COUNT(*) FROM (SELECT 1 FROM tracks GROUP BY parent_id,index_in_parent "
                                      "HAVING COUNT(*)>1)").getInt();
    };
    // TrackOrder's top level: the tracks, the returns, Main.
    auto order = [&view] {
        const ui::SnapshotReader reader(view.current());
        std::vector<ui::TrackRow> rows;
        ui::rowsFromSnapshot(reader, rows);
        ui::TrackOrder built;
        built.build(reader, rows);
        std::vector<std::int64_t> out;
        for (const auto& p : built.places())
            if (p.parent == 0) out.push_back(p.id);
        return out;
    };
    auto ids = [](const Ix& ix) {
        std::vector<std::int64_t> out;
        for (const auto& [id, index] : ix) out.push_back(id);
        return out;
    };
    auto consistent = [&] { return shared() == 0 && ids(file()) == order(); };
    auto submit = [&sub](ui::TrackEdit edit) { return edit.refusal.empty() && sub.submit(std::move(edit.ops)).ok; };
    auto name = [&view](std::int64_t id) {
        for (const auto& t : view.current()->tracks)
            if (t->id == id) return t->name;
        return std::string();
    };
    // 1 MIDI 2, 2 MIDI 3, 3 Audio 4, 4 Audio 5, A Reverb 6, B Delay 7, Main 1.
    const Ix before{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {7, 5}, {1, 6}};
    check(file() == before && consistent(), "1 MIDI .. 4 Audio, A Reverb, B Delay, Main: indexes 0..6");

    const bool insertedAfterA = submit(ui::insertReturnTrack(view.current()->tracks, 6, 8));
    check(insertedAfterA && name(6) == "A Reverb" && name(8) == "B Return" && name(7) == "C Delay" &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {8, 5}, {7, 6}, {1, 7}},
          "SC-620: insert after the selected return and advance the later return's letter");
    if (insertedAfterA) {
        check(sub.undo().ok && name(7) == "B Delay" && file() == before,
              "SC-620: Undo restores the previous order and letters");
        OpRequest renamed;
        renamed.opType = "track.rename";
        renamed.payload = {{"id", 7}, {"name", "Wash"}};
        check(sub.submit(renamed).ok && submit(ui::insertReturnTrack(view.current()->tracks, 6, 8)) &&
              name(7) == "C Wash" && name(8) == "B Return",
              "SC-620: insertion prefixes the new letter to the custom return title");
        check(sub.undo().ok && sub.undo().ok && file() == before && name(7) == "B Delay",
              "Undo the insertion and custom name independently");
    }

    // The walk's steps: two returns, then 3 Audio and 4 Audio grouped, then ungrouped.
    check(submit(ui::insertReturnTrack(view.current()->tracks, 0, 8)) && name(8) == "C Return" &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {7, 5}, {8, 6}, {1, 7}} && consistent(),
          "C Return at 6, after B Delay; Main down one to 7");
    check(submit(ui::insertReturnTrack(view.current()->tracks, 0, 9)) && name(9) == "D Return" &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {7, 5}, {8, 6}, {9, 7}, {1, 8}} && consistent(),
          "D Return at 7, after C Return; Main at 8");
    check(sub.nextUndo() && sub.nextUndo()->label == "Insert Return Track", "one undo step, Insert Return Track");
    check(submit(ui::groupTracks(view.current()->tracks, {4, 5}, 10)) &&
              file() == Ix{{2, 0}, {3, 1}, {10, 2}, {6, 3}, {7, 4}, {8, 5}, {9, 6}, {1, 7}} && consistent(),
          "3 Audio and 4 Audio grouped: the returns and Main up one with the rest; Main alone at 7");
    check(submit(ui::ungroupTrack(view.current()->tracks, 10)) &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {7, 5}, {8, 6}, {9, 7}, {1, 8}} && consistent(),
          "ungrouped: every track at its place, Main last");
    check(sub.undo().ok && sub.undo().ok && sub.undo().ok && sub.undo().ok && file() == before,
          "undo, four times, puts every index back");

    // In a group: after what the group holds; the top level keeps its indexes.
    check(submit(ui::groupTracks(view.current()->tracks, {4, 5}, 10)), "3 Audio and 4 Audio grouped");
    const auto top = file();
    check(submit(ui::insertReturnTrack(view.current()->tracks, 10, 11)) && name(11) == "GA Return" && file() == top &&
              shared() == 0,
          "Insert Return Track in Group: GA Return in the group, after its tracks; the top level untouched");
    check(sub.undo().ok && sub.undo().ok && file() == before, "undo, twice");

    // A file an earlier build left with a return after Main, and one sharing Main's index: the next
    // structural edit puts them in order rather than keeping, or adding, a shared index.
    auto raw = [&sub](std::int64_t id, const char* name, std::int64_t index) {
        OpRequest r;
        r.opType = "track.create";
        r.payload = {{"id", id}, {"kind", "return"}, {"name", name}, {"index", index}};
        r.label = "Insert Return Track";
        return sub.submit(std::move(r)).ok;
    };
    check(raw(8, "C Return", 7) && raw(9, "D Return", 6) && shared() == 1, "C Return at 7, after Main; D Return at 6, Main's");
    check(submit(ui::insertReturnTrack(view.current()->tracks, 0, 12)) &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {7, 5}, {9, 6}, {8, 7}, {12, 8}, {1, 9}} &&
              consistent(),
          "the next return renumbers the top level: the returns in their order, Main last");
    check(sub.undo().ok && shared() == 1, "undo");
    check(submit(ui::groupTracks(view.current()->tracks, {4, 5}, 10)) && consistent(),
          "Group Tracks on that file: no index shared, Main last");
}

void referenceTapAndHold() {
    section("the Reference's [REF] and Shift+R: a tap latches, a hold auditions (ADR-0209 d9)");
    ui::ReferenceAudition ref;
    check(!ref.on(), "off to begin with");
    ref.press(0);
    check(ref.on() && ref.held() && !ref.latched(), "down: on, held");
    ref.press(30);
    ref.release(199);
    check(ref.on() && ref.latched() && !ref.held(), "up within 200 ms: a tap latches it; a repeat changed nothing");
    ref.press(1000);
    check(ref.on() && !ref.latched(), "down again: on, held, the latch let go");
    ref.release(1100);
    check(!ref.on(), "a second tap lets it go");
    ref.press(2000);
    ref.release(2200);
    check(!ref.on(), "a hold of 200 ms or more auditions only while held");
    ref.release(2300);
    check(!ref.on(), "an up with nothing down changes nothing");
    ref.press(3000);
    ref.release(3010);
    ref.press(4000);
    ref.release(5000);
    check(!ref.on(), "latched, then held and let go: off");
}

void adaptiveArrangementGrid() {
    section("SC-577: Narrow follows the measured Live 12 zoom thresholds");
    ui::ArrangementGeometry geo;
    check(geo.grid.narrow == 1, "SC-577: a new Arrangement starts one step from Narrowest");
    const auto step = [&](double barPixels) {
        geo.scale = barPixels / 4;
        return geo.gridQuarters();
    };
    check(step(6.) == 16 && step(12.) == 8 && step(18.5) == 4 && step(36.) == 2 && step(72.) == 1,
          "SC-577: Narrow selects four bars, two bars, a bar, a half and a quarter");
    check(step(12.) == 8 && geo.gridReadout() == "2/1" && step(18.5) == 4 && geo.gridReadout() == "1/1",
          "SC-577: the adaptive readout names whole bars as fractions");
    check(step(14.1) == 8 && step(14.2) == 4 && step(28.2) == 4 && step(28.3) == 2,
          "SC-577: the closest power of two changes at 20 pixels divided or multiplied by sqrt(2)");
    check(step(2560.) == 1. / 32, "SC-577: zooming in reaches a 1/128 adaptive grid");
    const auto labelsSixteenth = [&](double pixels) {
        geo.scale = pixels * 4;
        bool labelled = false;
        geo.forEachRulerSubdivision(0, textproj::kPPQ / 4, {}, [&](auto tick, const auto &label) {
            if (tick == textproj::kPPQ / 4)
                labelled = label == ui::BarPosition{1, 1, 2};
        });
        return labelled;
    };
    check(!labelsSixteenth(73.) && labelsSixteenth(83.8), "SC-577: a sub-beat label needs about 80 pixels");
}

void adaptiveTriplets() {
    section("SC-578: triplets return when the adaptive grid goes below a bar");
    ui::ArrangementGeometry geo;
    geo.grid.triplet = true;
    geo.scale = 9.;
    check(geo.gridReadout() == "1/2T" && geo.nextGridLine(0, true) == textproj::kWhole / 3,
          "SC-578: a half-note grid takes triplets");
    geo.zoom(.5, 0.);
    check(geo.gridReadout() == "1/1" && geo.nextGridLine(0, true) == textproj::kWhole,
          "SC-578: zooming to a bar suspends triplets for display and snapping");
    const std::vector<textproj::Meter> threeFour{{0, 3, 4}};
    geo.meters = &threeFour;
    geo.zoom(.5, 0.);
    check(geo.gridReadout() == "2/1" && geo.nextGridLine(0, true) == 6 * textproj::kPPQ,
          "SC-578: a two-bar grid follows the song's meter even with triplets remembered");
    geo.zoom(4., 0.);
    check(geo.gridReadout() == "1/2T" && geo.nextGridLine(0, true) == textproj::kWhole / 3,
          "SC-578: zooming back in restores the triplet spacing");
    geo.scale = 640.;
    check(geo.gridReadout() == "1/128T", "SC-578: the finest measured triplet grid");
}

void meterGrid() {
    section("the editing grid in the project's meters: from each bar line, bars of the meter (Live 12 manual 6.10)");
    const auto q = textproj::kPPQ;
    ui::ArrangementGeometry geo;
    geo.scale = 60;
    geo.grid.fixed = true;
    geo.grid.fixedQuarters = 4; // 1 Bar
    check(geo.snap(5 * q, false) == 4 * q && geo.snap(5 * q, true) == 8 * q, "no meters: 1 Bar is four quarters");
    const std::vector<textproj::Meter> plain{{0, 4, 4}};
    geo.meters = &plain;
    check(!geo.metered() && geo.snap(5 * q, true) == 8 * q, "4/4 throughout: the same");
    const std::vector<textproj::Meter> threeFour{{0, 3, 4}};
    geo.meters = &threeFour;
    check(geo.metered() && geo.snap(4 * q, false) == 3 * q && geo.snap(4 * q, true) == 6 * q && geo.snap(6 * q, true) == 6 * q,
          "3/4: 1 Bar is three quarters");
    geo.grid.fixedQuarters = 2; // 1/2
    check(geo.snap(5 * q / 2, false) == 2 * q && geo.snap(5 * q / 2, true) == 3 * q && geo.snap(4 * q, true) == 5 * q,
          "a half in 3/4 runs from each bar line: 0, 2, 3, 5, 6");
    std::vector<std::int64_t> lines;
    geo.forEachGridLine(0, 6 * q, [&](std::int64_t t) { lines.push_back(t); });
    check(lines == std::vector<std::int64_t>{0, 2 * q, 3 * q, 5 * q, 6 * q}, "the lines drawn are the same");
    check(geo.nextGridLine(3 * q, true) == 5 * q && geo.nextGridLine(3 * q, false) == 2 * q, "the arrows step by them");
    geo.grid.fixedQuarters = 8; // 2 Bars
    check(geo.snap(4 * q, true) == 6 * q && geo.snap(7 * q, false) == 6 * q && geo.snap(7 * q, true) == 12 * q,
          "2 Bars in 3/4: every second bar line from bar 1");
    geo.grid.fixedQuarters = 4;
    geo.grid.triplet = true;
    check(geo.snap(q, true) == 2 * q && geo.snap(5 * q, false) == 4 * q, "1 Bar triplet in 3/4: two thirds of a bar, two quarters");
    geo.grid.triplet = false;
    const std::vector<textproj::Meter> changing{{0, 4, 4}, {6 * q, 3, 4}};
    geo.meters = &changing;
    check(geo.snap(5 * q, true) == 6 * q && geo.snap(7 * q, true) == 9 * q && geo.snap(10 * q, false) == 9 * q,
          "a change part-way through bar 2 ends it there, and 3/4's bars run on from it");
    check(geo.barHolding(5 * q).index == 1 && geo.barHolding(5 * q).end == 6 * q && geo.barHolding(7 * q).index == 2,
          "bar 2 is cut short; the next is bar 3");
    // DF-W30 (a): a long bar and a wide grid. In 23/4 on the 8 Bars grid a tick is less than 1e-9 of a
    // cell; the lines are still every eight bars, and the arrows still step by them.
    const std::vector<textproj::Meter> long23{{0, 23, 4}};
    geo.meters = &long23;
    geo.grid.fixedQuarters = 32; // 8 Bars
    const auto eight = 8 * 23 * q;
    lines.clear();
    geo.forEachGridLine(0, 3 * eight, [&](std::int64_t t) { lines.push_back(t); });
    check(lines == std::vector<std::int64_t>{0, eight, 2 * eight, 3 * eight} && geo.snap(1, true) == eight &&
              geo.snap(eight - 1, false) == 0 && geo.snap(eight + 1, false) == eight,
          "in 23/4 on 8 Bars a line is every eight bars, a tick past one snaps back to it");
    check(geo.nextGridLine(eight, true) == 2 * eight && geo.nextGridLine(eight, false) == 0,
          "and the arrows step from one to the next");
    geo.grid.fixedQuarters = 4;
    const std::vector<textproj::Meter> long180{{0, 180, 4}};
    geo.meters = &long180;
    check(geo.nextGridLine(0, true) == 180 * q && geo.nextGridLine(180 * q, true) == 360 * q,
          "a bar of 180 quarters on 1 Bar steps a whole bar");
    // DF-W30 (c): a fade already that long is no op, unless an edit pinned its clock, so it plays at
    // another length (its handles say so): then Create Fade puts it back on its ticks.
    {
        auto clip = std::make_shared<engine::ClipNode>();
        clip->id = 9;
        clip->posTicks = 0;
        clip->lengthTicks = 1000;
        clip->audio.emplace();
        clip->fadeInTicks = 200;
        clip->fadeInHandles = {0, 200};
        auto track = std::make_shared<engine::TrackNode>();
        track->id = 1;
        track->kind = "audio";
        track->clips = {clip};
        const ui::SnapshotTracks fadeTracks{track};
        const auto plainFade = ui::createFades(fadeTracks, {1}, -10, 200);
        check(plainFade.ops.empty() && plainFade.refusal == "The fades are already that long.",
              "a plain fade already that long: no op, and says so");
        clip->fadeInHandles = {0, 300}; // the clock a split pinned, at a new tempo
        const auto pinnedFade = ui::createFades(fadeTracks, {1}, -10, 200);
        check(pinnedFade.ops.size() == 1 && pinnedFade.refusal.empty(),
              "a fade of that length playing at another (its clock pinned) still takes the op");
    }
}

void fadeAcrossEdge() {
    auto clip = std::make_shared<engine::ClipNode>();
    clip->id = 1;
    clip->posTicks = 1000;
    clip->lengthTicks = 1000;
    clip->audio.emplace();
    clip->fadeInHandles = clip->fadeOutHandles = {125, 250};
    auto track = std::make_shared<engine::TrackNode>();
    track->id = 1;
    track->clips = {clip};
    engine::Snapshot snapshot;
    snapshot.tracks = {track};
    const std::array<std::int64_t, 1> selected{1};
    for (const bool in : {false, true}) {
        track->clips = {clip};
        const auto drag = [&](bool start, bool touching) {
            std::vector<clip_edit::CrossfadePlan::Join> joins;
            const auto targets = ui::planFadeDrag(snapshot, selected, 1, in, start, 0, in ? 990 : 2010,
                clip_edit::FadeRelation::SameLength, false, {}, 0, joins);
            check(targets.size() == 1 && targets[0].handles.zeroTicks == 0 &&
                  targets[0].handles.peakTicks == (start ? 250 : 0),
                  "SC-196: past the edge, clamp the dragged handle even when the source cannot extend");
            check(joins.size() == (touching && !start ? 1u : 0u),
                  "SC-196: only a peak dragged over a neighbour asks for a crossfade");
        };
        drag(false, false);
        auto neighbour = std::make_shared<engine::ClipNode>();
        neighbour->id = 2;
        neighbour->posTicks = in ? 0 : 2000;
        neighbour->lengthTicks = 1000;
        neighbour->audio.emplace();
        track->clips.push_back(neighbour);
        drag(false, true);
        drag(true, true);
    }
}

void closeZoomClipColumns() {
    section("Arrangement clip columns at extreme zoom");
    using ui::ArrangementGeometry;
    ArrangementGeometry geo;
    geo.scale = ArrangementGeometry::kMaxScale;
    geo.left = 450.;
    constexpr auto q = textproj::kPPQ;
    constexpr int width = 800;
    const double left = geo.x(0), right = geo.x(900 * q);
    check(left < static_cast<double>(std::numeric_limits<int>::min()) &&
              right > static_cast<double>(std::numeric_limits<int>::max()) &&
              ArrangementGeometry::visibleColumns(left, right, 0, width) == std::pair{0, width},
          "a clip spanning the view still covers every column when both edges exceed the integer pixel range");
    check(ArrangementGeometry::visibleColumns(geo.x(0), geo.x(q), 0, width) == std::pair{0, 0} &&
              ArrangementGeometry::visibleColumns(geo.x(900 * q), geo.x(901 * q), 0, width) == std::pair{width, width},
          "clips that are far off either edge contribute no columns");
    check(ArrangementGeometry::visibleColumns(left, 63.25, 20, width) == std::pair{20, 64} &&
              ArrangementGeometry::visibleColumns(31.75, right, 20, width) == std::pair{31, width},
          "intersecting each edge keeps the floor of the first column and the ceiling of the last");
}

void positionsTyped() {
    section("Arrangement Position fields: a typed position in the project's meters (Live 12 manual 6.1)");
    const auto q = textproj::kPPQ;
    const std::vector<textproj::Meter> meters{{0, 4, 4}, {8 * q, 6, 8}, {12 * q, 5, 4}};
    using P = ui::BarPosition;
    for (const auto &[text, ok, bar, beat, sixteenth] :
         {std::tuple<const char *, bool, int, int, int>{"5", true, 5, 1, 1}, {"5.2", true, 5, 2, 1}, {"5.2.3", true, 5, 2, 3},
          {" 5 2 3 ", true, 5, 2, 3}, {"5:2,3", true, 5, 2, 3}, {"5 . 2", true, 5, 2, 1}, {"", false, 0, 0, 0},
          {"5.", false, 0, 0, 0}, {"0.1.1", false, 0, 0, 0}, {"5.2.3.4", false, 0, 0, 0}, {"5x", false, 0, 0, 0},
          {"123456", false, 0, 0, 0}}) {
        const auto at = ui::parsePosition(text);
        check(at.has_value() == ok && (!ok || *at == P{bar, beat, sixteenth}), text);
    }
    check(ui::tickOf(P{1, 1, 1}, meters) == 0 && ui::tickOf(P{2, 3, 2}, meters) == 4 * q + 2 * q + q / 4,
          "4/4: bar 2, beat 3, sixteenth 2");
    check(ui::tickOf(P{3, 1, 1}, meters) == 8 * q && ui::tickOf(P{3, 4, 2}, meters) == 8 * q + 3 * q / 2 + q / 4,
          "6/8 from bar 3: its beats are eighths, of two sixteenths each");
    check(!ui::tickOf(P{3, 7, 1}, meters) && !ui::tickOf(P{3, 1, 3}, meters), "6/8 has no beat 7, nor an eighth a third sixteenth");
    check(ui::tickOf(P{4, 2, 1}, meters) == 11 * q + q / 2 && !ui::tickOf(P{4, 3, 1}, meters),
          "bar 4, cut short by the 5/4 on quarter 12: beat 2 there, beat 3 past it");
    check(ui::tickOf(P{5, 1, 1}, meters) == 12 * q && ui::tickOf(P{7, 5, 4}, meters) == 22 * q + 4 * q + 3 * q / 4,
          "5/4 from bar 5, on and on");
    for (const auto tick : {std::int64_t{0}, 7 * q, 11 * q + q / 2, 30 * q + q / 4})
        check(ui::tickOf(ui::barPosition(tick, meters), meters) == tick, "tickOf undoes barPosition");
    {
        constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
        const auto noopNext = [](std::int64_t tick, bool forward) { return forward ? kMax : tick; };
        const ui::LoopRange huge{kMax - 100, kMax};
        check(!ui::braceKey(huge, ui::BraceKey::Up, false, noopNext).has_value() &&
                  !ui::braceKey(huge, ui::BraceKey::Right, false, noopNext).has_value() &&
                  !ui::braceKey({0, kMax / 2 + 1}, ui::BraceKey::Up, true, noopNext).has_value(),
              "braceKey refuses shifts and doublings that would overflow signed 64-bit ticks");
        const auto last = ui::braceKey({kMax - 200, kMax - 100}, ui::BraceKey::Up, false, noopNext);
        check(last && *last == huge, "braceKey allows a move ending exactly at the last tick");
        check(!ui::braceKey({-1, 4}, ui::BraceKey::Up, false, noopNext),
              "braceKey refuses an invalid starting range before measuring its length");
        const auto halved = ui::braceKey({0, kMax - 1}, ui::BraceKey::Down, true, noopNext);
        check(halved && halved->start == 0 && halved->end == (kMax - 1) / 2,
              "braceKey still halves a very large loop brace without overflow");
    }
}

void fragmentaryBars() {
    section("fragmentary bars: a change before the previous bar is complete cuts it short (Live 12 manual 6.5)");
    const auto q = textproj::kPPQ;
    // 4/4 from the start; 6/8 at bar 3 (a whole bar line); 5/4 a quarter into 6/8's second bar.
    const std::vector<textproj::Meter> meters{{0, 4, 4}, {8 * q, 6, 8}, {12 * q, 5, 4}};
    std::vector<std::pair<std::int64_t, std::int64_t>> found;
    ui::forEachFragmentaryBar(meters, [&](std::int64_t a, std::int64_t b) { found.emplace_back(a, b); });
    check(found == std::vector<std::pair<std::int64_t, std::int64_t>>{{11 * q, 12 * q}},
          "6/8's bars are three quarters: its second bar, from quarter 11, is cut at the 5/4 on 12");
    check(ui::fragmentAt(11 * q, meters) == std::pair<std::int64_t, std::int64_t>{11 * q, 12 * q} &&
              ui::fragmentAt(12 * q, meters).first == -1 && ui::fragmentAt(8 * q, meters).first == -1,
          "the fragment holds its start, not the change");
    found.clear();
    ui::forEachFragmentaryBar(std::vector<textproj::Meter>{{0, 4, 4}, {8 * q, 3, 4}},
                              [&](std::int64_t a, std::int64_t b) { found.emplace_back(a, b); });
    check(found.empty(), "a change on a bar line cuts nothing");
    found.clear();
    ui::forEachFragmentaryBar(std::vector<textproj::Meter>{}, [&](std::int64_t a, std::int64_t b) { found.emplace_back(a, b); });
    check(found.empty(), "no meters: none");
}

void tapTempo() {
    section("Tap Tempo: the tempo follows the taps, from a run's second (Live 12 manual 9.1.2)");
    ui::TapTempo taps;
    check(!taps.tap(1000) && taps.taps() == 1, "the first tap gives no tempo yet");
    const auto second = taps.tap(1500);
    check(second && std::abs(*second - 120) < 1e-9, "a second half a second later: 120 BPM");
    taps.tap(1980);
    const auto fourth = taps.tap(2500);
    check(fourth && std::abs(*fourth - 120) < 1e-9 && taps.taps() == 4,
          "uneven taps are averaged over the run: 1.5 s over three beats, 120");
    check(taps.tap(3530).has_value() && taps.taps() == 5, "SC-585: taps 1.03 s apart still form one run");
    check(!taps.tap(4780) && taps.taps() == 1, "SC-585: a 1.25 s pause starts a fresh run");
    check(taps.tap(5000).has_value(), "the second tap of the fresh run gives a tempo");
    std::optional<double> last;
    for (std::int64_t t = 5600; t <= 5000 + 600 * 30; t += 600)
        last = taps.tap(t);
    check(last && std::abs(*last - 100) < 1e-9 && taps.taps() == 17, "a long run keeps its last sixteen intervals: 100 BPM");
    check(!taps.tap(5000 + 600 * 30) && taps.taps() == 1, "a tap at the same moment starts again");
}

void timeRulerFormat() {
    using ui::timeRulerText;
    check(timeRulerText(10., 0) == "0:10" && timeRulerText(60., 0) == "1:00" &&
              timeRulerText(10.667, 0, true) == "0:10:667", "SC-361: default ruler and status time");
    constexpr std::array<const char *, 5> status{"00:00:10:16", "00:00:10:17", "00:00:10:20",
                                                 "00:00:10:20", "00:00:10:20"};
    for (int format = 1; format <= 5; ++format)
        check(timeRulerText(10.667, format, true) == status[static_cast<std::size_t>(format - 1)],
              "SC-361: insert time rounds to a frame in the selected format");
    const auto dropFrame = [](double elapsed, const char *label) {
        return timeRulerText(elapsed, 4) == label && timeRulerText(elapsed, 4, true) == label;
    };
    check(dropFrame(50., "00:00:50:00") && dropFrame(60., "00:01:00:02") && dropFrame(70., "00:01:10:02"),
          "SC-361: ruler and status agree across the first drop-frame minute");
    check(dropFrame(600., "00:10:00:00") && dropFrame(3600., "01:00:00:00"),
          "SC-361: drop-frame time stays aligned at ten minutes and one hour");
    constexpr std::array<const char *, 8> nonDrop{"00:00:09:29", "00:00:19:29", "00:00:29:28", "00:00:39:28",
                                                 "00:00:49:27", "00:00:59:26", "00:01:09:26", "00:01:19:25"};
    int seconds = 0;
    for (const auto *label : nonDrop) {
        seconds += 10;
        check(timeRulerText(seconds, 5) == label, "SC-361: measured Non-Drop ruler labels");
    }
}

void tempoField() {
    section("the control bar's Tempo field: 20 to 999 BPM, at the play location (Live 12 manual 9.1.1)");
    for (const auto &[text, ok, bpm] :
         {std::tuple<const char *, bool, double>{"128", true, 128}, {"97.5", true, 97.5}, {" 97.55 ", true, 97.55},
          {"97,5", true, 97.5}, {" 128,25 ", true, 128.25}, {"97,5,1", false, 0}, {"97.5,1", false, 0}, {",5", false, 0},
          {"20", true, 20}, {"999", true, 999}, {"97.555", false, 0}, {"19.99", false, 0}, {"1000", false, 0},
          {"12a", false, 0}, {".5", false, 0}, {"", false, 0}, {"-120", false, 0}}) {
        const auto value = ui::parseTempo(text);
        check(value.has_value() == ok && (!ok || std::abs(*value - bpm) < 1e-9), text);
    }
    const auto q = textproj::kPPQ;
    const std::vector<engine::TempoEvent> plain{{0, 120., 0}};
    check(!ui::tempoSurelyStored(plain) && ui::tempoSurelyStored({{0, 128., 0}}) && ui::tempoSurelyStored({{0, 120., 1}}),
          "the start's 120 jump may be the snapshot's own; any other is stored");
    const auto inserted = ui::setTempoAt(plain, 3 * q, "128", false);
    check(inserted.ops.size() == 1 && inserted.ops[0].opType == "project.insertTempoEvent" &&
              inserted.ops[0].payload.at("pos").get<std::int64_t>() == 0 &&
              std::abs(inserted.ops[0].payload.at("bpm").get<double>() - 128) < 1e-9 && inserted.ops[0].label == R"(Change "Song Tempo")",
          "none stored: the start's tempo inserted with the Song Tempo undo label");
    const auto replaced = ui::setTempoAt(plain, 0, "128", true);
    check(replaced.ops.size() == 2 && replaced.ops[0].opType == "project.removeTempoEvent", "stored: replaced");
    check(ui::setTempoAt(plain, 0, "120.00", false).ops.empty() && ui::setTempoAt(plain, 0, "120", false).refusal.empty(),
          "the same tempo: no edit");
    check(!ui::setTempoAt(plain, 0, "1000", false).refusal.empty(), "out of range: refused with the reason");
    const std::vector<engine::TempoEvent> ramp{{0, 120., 0}, {8 * q, 140., 1}};
    const auto later = ui::setTempoAt(ramp, 9 * q, "150", false);
    check(later.ops.size() == 2 && later.ops[1].payload.at("pos").get<std::int64_t>() == 8 * q &&
              later.ops[1].payload.at("curve").get<int>() == 1,
          "past a tempo change: that change takes the value, its curve kept");
    const std::vector<engine::TempoEvent> curved{{0, 90., 2, -.75}, {4 * q, 210., 0}};
    const auto anchor = ui::setTempoAt(curved, 0, "110", true);
    check(anchor.ops.size() == 2 && anchor.ops.back().payload.value("tension", 0.) == -.75,
          "SC-734: editing a Bezier anchor keeps its outgoing tension");
    const auto inside = ui::setTempoAt(curved, 2 * q, "90", true);
    check(inside.ops.size() == 1 && inside.ops.front().opType == "project.insertTempoEvent" &&
              inside.ops.front().payload.at("pos") == 2 * q && inside.ops.front().payload.at("curve") == 2 &&
              inside.ops.front().payload.value("tension", 0.) == -.75,
          "SC-734: setting the start BPM midway through a ramp edits the playhead, leaving both anchors");
    const std::vector<engine::TempoEvent> linear{{0, 90., 1}, {4 * q, 210., 0}};
    check(ui::setTempoAt(linear, 2 * q, "150", true).ops.empty(),
          "SC-734: typing the current interpolated tempo creates no history entry");
}

void meterMarkers() {
    section("time signature markers: Insert, Edit and Delete, one step each (Live 12 manual 6.5)");
    for (const auto &[text, ok, num, den] :
         {std::tuple<const char *, bool, int, int>{"3/4", true, 3, 4}, {" 7 , 8 ", true, 7, 8}, {"12.16", true, 12, 16},
          {"5   4", true, 5, 4}, {"6 / 8", true, 6, 8}, {"99/1", true, 99, 1}, {"34", false, 0, 0},
          {"0/4", false, 0, 0}, {"100/4", false, 0, 0}, {"3/3", false, 0, 0}, {"3/32", false, 0, 0},
          {"3//4", false, 0, 0}, {"3/4x", false, 0, 0}, {"", false, 0, 0}, {"/4", false, 0, 0}}) {
        const auto value = ui::parseMeter(text);
        check(value.has_value() == ok && (!ok || (value->numerator == num && value->denominator == den)), text);
    }
    adi::test::TempDirectory temp("ui_seams", "meters");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    const auto bar = textproj::kWhole;
    auto meters = [&view] { return ui::SnapshotReader(view.current()).meters(); };
    check(meters().size() <= 1 && ui::markerAt(meters(), 0) == 0, "no marker yet");
    const auto atStart = ui::insertMeter(meters(), 0, "3/4");
    check(atStart.ops.empty() && !atStart.refusal.empty(), "at the start: the control bar's, refused with the reason");
    const auto badText = ui::insertMeter(meters(), 2 * bar, "3/5");
    check(badText.ops.empty() && badText.refusal.find("3/4") != std::string::npos, "a value Live takes not: refused");
    auto inserted = ui::insertMeter(meters(), 2 * bar, "3/4");
    check(inserted.ops.size() == 1 && inserted.ops[0].label == "Insert Time Signature Change" &&
              sub.submit(std::move(inserted.ops)).ok,
          "Insert Time Signature Change at bar 3, one op");
    check(meters().size() == 2 && meters()[1].start_ticks == 2 * bar && meters()[1].numerator == 3 &&
              ui::markerAt(meters(), 2 * bar) == 1 && sub.nextUndo()->label == "Insert Time Signature Change",
          "a 3/4 marker at bar 3, one step");
    auto again = ui::insertMeter(meters(), 2 * bar, "6/8");
    check(again.ops.size() == 2 && again.ops[0].label == "Edit Time Signature" && sub.submit(std::move(again.ops)).ok &&
              meters().size() == 2 && meters()[1].numerator == 6 && meters()[1].denominator == 8,
          "inserted where a marker stands: it takes the value, as an edit");
    check(ui::editMeter(meters(), 2 * bar, "6 8").ops.empty() && ui::editMeter(meters(), 2 * bar, "6 8").refusal.empty(),
          "the same value is no edit");
    check(!ui::editMeter(meters(), bar, "2/4").refusal.empty() && !ui::editMeter(meters(), 0, "2/4").refusal.empty(),
          "no marker there, or the start's: Edit is refused");
    auto edited = ui::editMeter(meters(), 2 * bar, "5/4");
    check(sub.submit(std::move(edited.ops)).ok && meters()[1].numerator == 5 && meters()[1].denominator == 4 &&
              sub.nextUndo()->label == "Edit Time Signature" && sub.nextUndo()->opCount == 2,
          "Edit Time Signature: 5/4, one step of two ops");
    check(sub.undo().ok && meters()[1].numerator == 6 && meters()[1].denominator == 8, "undo: 6/8 again");
    check(!ui::deleteMeter(meters(), bar).refusal.empty() && !ui::deleteMeter(meters(), 0).refusal.empty(),
          "no marker there, or the start's: Delete is refused");
    auto removed = ui::deleteMeter(meters(), 2 * bar);
    check(removed.ops.size() == 1 && removed.ops[0].label == "Delete Time Signature Change" &&
              sub.submit(std::move(removed.ops)).ok && meters().size() == 1,
          "Delete: the marker gone, one step");
    check(sub.undo().ok && meters().size() == 2 && meters()[1].numerator == 6, "undo: it is back");
    // Moved by the mouse or the arrow keys: its value kept, one step; not onto the start nor onto
    // another marker; in place, no edit.
    auto other = ui::insertMeter(meters(), 5 * bar, "7/8");
    check(sub.submit(std::move(other.ops)).ok && meters().size() == 3, "a 7/8 at bar 6 besides");
    check(!ui::moveMeter(meters(), bar, 3 * bar).refusal.empty(), "no marker there: Move is refused");
    check(ui::moveMeter(meters(), 2 * bar, 2 * bar).ops.empty() && ui::moveMeter(meters(), 2 * bar, 2 * bar).refusal.empty(),
          "in place: no edit");
    check(!ui::moveMeter(meters(), 2 * bar, 0).refusal.empty() && !ui::moveMeter(meters(), 2 * bar, 5 * bar).refusal.empty(),
          "onto the start, or onto another marker: refused with the reason");
    auto moved = ui::moveMeter(meters(), 2 * bar, 3 * bar + bar / 4);
    check(moved.ops.size() == 2 && moved.ops[0].label == "Move Time Signature Change" && sub.submit(std::move(moved.ops)).ok &&
              meters().size() == 3 && meters()[1].start_ticks == 3 * bar + bar / 4 && meters()[1].numerator == 6 &&
              meters()[1].denominator == 8 && sub.nextUndo()->opCount == 2,
          "6/8 moved a bar and a quarter later, its value kept, one step of two ops");
    check(sub.undo().ok && meters()[1].start_ticks == 2 * bar, "undo: back at bar 3");
    // The control bar's field (manual 6.5): the signature in force at the play location.
    check(!ui::startSurelyStored(meters()), "the start's 4/4 may be the snapshot's own");
    const auto inMarker = ui::setMeterAt(meters(), 2 * bar + 1, "2/4", false);
    check(inMarker.ops.size() == 2 && inMarker.ops[0].opType == "project.removeTimeSignature" &&
              inMarker.ops[0].payload.at("pos").get<std::int64_t>() == 2 * bar,
          "past bar 3: the 6/8 marker's edit");
    const auto markerNumerator = ui::setMeterAt(meters(), 2 * bar + 1, "5/8", false);
    check(markerNumerator.ops.size() == 2 && markerNumerator.ops.front().label == R"(Change "Time Signature Numerator")",
          "SC-530: changing the numerator in force uses its parameter name");
    const auto markerDenominator = ui::setMeterAt(meters(), 2 * bar + 1, "6/4", false);
    check(markerDenominator.ops.size() == 2 && markerDenominator.ops.front().label == "Edit Time Signature",
          "changing only the denominator preserves the signature edit label");
    auto first = ui::setMeterAt(meters(), bar, "3/4", false);
    check(first.ops.size() == 1 && first.ops[0].opType == "project.insertTimeSignature" && sub.submit(std::move(first.ops)).ok &&
              sub.nextUndo()->label == R"(Change "Time Signature Numerator")" && meters()[0].numerator == 3 && ui::startSurelyStored(meters()),
          "before it, with none stored: the start's 3/4 inserted, and now surely stored");
    check(ui::setMeterAt(meters(), 0, "3/4", true).ops.empty(), "the same value: no edit");
    check(!ui::setMeterAt(meters(), 0, "3/5", true).refusal.empty(), "a value Live takes not: refused");
    auto replaced = ui::setMeterAt(meters(), 0, "4/4", ui::startSurelyStored(meters()));
    check(replaced.ops.size() == 2 && sub.submit(std::move(replaced.ops)).ok && meters()[0].numerator == 4 &&
              !ui::startSurelyStored(meters()),
          "stored: replaced, 4/4 again, which may again be either");
    auto clash = ui::setMeterAt(meters(), 0, "2/4", false);
    check(!sub.submit(std::move(clash.ops)).ok && meters()[0].numerator == 4,
          "a stored 4/4 refuses the insert, and nothing changes");
}

void momentaryLatch() {
    section("momentary latching: a key held 500 ms or more goes back on release (Live 42.25)");
    ui::MomentaryLatch latch;
    check(!latch.held() && !latch.release('s', 0), "nothing held: an up changes nothing");
    check(latch.press('s', 7, 1000) && latch.held() && latch.key() == 's', "down: the first press acts");
    check(!latch.press('s', 7, 1030) && !latch.press('s', 7, 1400), "a repeat while held does nothing");
    latch.made(42);
    check(!latch.release('s', 1499) && !latch.held(), "up within 500 ms: a tap stays");
    check(latch.press('s', 7, 2000), "down again: it acts again");
    latch.made(43);
    const auto back = latch.release('s', 2500);
    check(back && back->command == 7 && back->step == 43 && !latch.held(),
          "up after 500 ms: back from the command and the step it made");
    check(latch.press('z', 9, 3000) && !latch.release('s', 4000) && latch.held(),
          "another key's up lets nothing go");
    check(latch.press(1, 11, 3100) && latch.key() == 1, "another key's press takes over");
    const auto zoom = latch.release(1, 3700);
    check(zoom && zoom->command == 11 && zoom->step == 0, "a press that made no step goes back with none");
    check(!latch.release('z', 3800), "the first key, taken over, stays as it is");
    latch.press('s', 7, 5000);
    latch.made(44);
    latch.letGo();
    check(!latch.held() && !latch.release('s', 6000) && latch.press('s', 7, 6000),
          "let go unseen: nothing goes back, and the next press acts");
}

// Live's MIDI track: no audio mixer until it holds an instrument (look-live11 difference row 3); what
// it holds decides, not its kind's hint alone (ADR-0045).
void midiTrackMixer() {
    section("midi track mixer");
    struct Dev {
        std::int64_t track;
        bool instrument;
    };
    engine::TrackNode midiTrack, audioTrack, instrumentTrack;
    midiTrack.id = 1;
    midiTrack.kind = "midi";
    audioTrack.id = 2;
    audioTrack.kind = "audio";
    instrumentTrack.id = 3;
    instrumentTrack.kind = "instrument";
    const std::vector<Dev> nothing, effect{{1, false}}, synth{{1, true}, {2, false}};
    check(ui::isMidiTrack(midiTrack) && ui::isMidiTrack(instrumentTrack) && !ui::isMidiTrack(audioTrack),
          "a midi or instrument track is a MIDI track; an audio one is not");
    check(!ui::hasAudioMixer(midiTrack, &nothing) && !ui::hasAudioMixer(midiTrack, &effect) &&
              !ui::hasAudioMixer(midiTrack, static_cast<const std::vector<Dev> *>(nullptr)),
          "a MIDI track holding no instrument has no audio mixer");
    check(ui::hasAudioMixer(midiTrack, &synth) && !ui::hasAudioMixer(instrumentTrack, &synth),
          "an instrument on it gives it one; an instrument on another track does not");
    check(ui::hasAudioMixer(audioTrack, &nothing), "an audio track always has one");
    // A clip's drag across tracks (Live 12 manual 6.7): MIDI to MIDI, audio to audio; never onto a
    // group, a return or Main.
    engine::TrackNode group, ret, main;
    group.kind = "group";
    ret.kind = "return";
    main.kind = "master";
    check(ui::canTakeClip(instrumentTrack, midiTrack) && ui::canTakeClip(midiTrack, midiTrack) &&
              ui::canTakeClip(audioTrack, audioTrack),
          "a clip moves among MIDI tracks, or among audio tracks");
    check(!ui::canTakeClip(audioTrack, midiTrack) && !ui::canTakeClip(midiTrack, audioTrack),
          "never from a MIDI track onto an audio one, or back");
    check(!ui::canTakeClip(group, audioTrack) && !ui::canTakeClip(ret, audioTrack) && !ui::canTakeClip(main, midiTrack),
          "never onto a group, a return or Main");
    // SC-567 (ADR-0283 d2, measured in Live 12): an empty track of the other family turns into one
    // of the content's to take it; one that holds anything keeps its kind.
    check(ui::convertsToTake(midiTrack, false) && ui::convertsToTake(instrumentTrack, false) &&
              ui::convertsToTake(audioTrack, true),
          "SC-567: an empty MIDI track takes audio, and an empty audio track MIDI, by changing kind");
    auto held = audioTrack, taken = midiTrack;
    held.clips.push_back(std::make_shared<engine::ClipNode>());
    taken.takeClips.push_back(std::make_shared<engine::ClipNode>());
    check(!ui::convertsToTake(held, true) && !ui::convertsToTake(taken, false) &&
              !ui::convertsToTake(midiTrack, false, true) && !ui::convertsToTake(audioTrack, false) &&
              !ui::convertsToTake(midiTrack, true) && !ui::convertsToTake(group, true) &&
              !ui::convertsToTake(ret, false) && !ui::convertsToTake(main, false),
          "SC-567: a clip in any lane or a device keeps the kind; content of its own family, a group, a "
          "return or Main changes nothing");
    auto routedAudio = audioTrack, routedMidi = midiTrack;
    routedAudio.audioInput = rows::TrackAudioInput{1, engine::Tap::PostMixer};
    routedAudio.inputRef = "ext:mono:2";
    routedMidi.inputRef = "midi:All Ins:1";
    const auto toMidi = ui::kindChangeOps(routedAudio, {}, "Import MIDI File");
    check(toMidi.size() == 3 && toMidi[0].opType == "routing.setTrackAudioInput" && toMidi[0].payload == Payload{{"id", 2}} &&
              toMidi[1].opType == "track.setInput" && toMidi[1].payload == Payload{{"id", 2}, {"input", nullptr}} &&
              toMidi[2].opType == "track.setKind" && toMidi[2].payload == Payload{{"id", 2}, {"kind", "midi"}} &&
              std::ranges::all_of(toMidi, [](const OpRequest &r) { return r.label == "Import MIDI File"; }),
          "SC-567: an audio track lets go of its Audio From route and input, then becomes MIDI, under the drop's name");
    const std::array<std::int64_t, 1> midiTo{40};
    const auto toAudio = ui::kindChangeOps(routedMidi, midiTo, "Move Clip");
    check(toAudio.size() == 3 && toAudio[0].opType == "routing.disconnect" && toAudio[0].payload == Payload{{"id", 40}} &&
              toAudio[1].opType == "track.setInput" && toAudio[1].payload == Payload{{"id", 1}, {"input", nullptr}} &&
              toAudio[2].payload == Payload{{"id", 1}, {"kind", "audio"}} && toAudio[2].label == "Move Clip",
          "SC-567: a MIDI track lets go of its MIDI To route and input, then becomes audio");
    const auto plain = ui::kindChangeOps(instrumentTrack, {}, "Move Clip");
    check(plain.size() == 1 && plain[0].payload == Payload{{"id", 3}, {"kind", "audio"}},
          "SC-567: a track with nothing routed changes only its kind");
    // Several clips dragged across tracks together take an empty track of the other kind too, but
    // only when the store agrees (`takes`): the snapshot carries neither devices nor Session clips.
    ui::SnapshotTracks across;
    for (const auto &[id, kind, clip] : {std::tuple<std::int64_t, const char *, std::int64_t>{1, "audio", 11},
                                         {2, "audio", 12}, {3, "midi", 0}, {4, "midi", 0}}) {
        auto t = std::make_shared<engine::TrackNode>();
        t->id = id;
        t->kind = kind;
        if (clip != 0) {
            auto c = std::make_shared<engine::ClipNode>();
            c->id = clip;
            t->clips.push_back(std::move(c));
        }
        across.push_back(std::move(t));
    }
    const std::vector<std::int64_t> shown{1, 2, 3, 4};
    const auto anyTakes = [](std::int64_t, bool) { return true; };
    const auto threeHolds = [](std::int64_t track, bool) { return track != 3; };
    const auto oneDown = ui::clipsAcross(across, shown, {11, 12}, 1, anyTakes);
    const auto twoDown = ui::clipsAcross(across, shown, {11, 12}, 2, anyTakes);
    check(oneDown && *oneDown == ui::ClipTracks{{11, 2}, {12, 3}} && twoDown &&
              *twoDown == ui::ClipTracks{{11, 3}, {12, 4}},
          "SC-567: two audio clips dragged down land on the empty MIDI tracks below them, which change kind");
    check(!ui::clipsAcross(across, shown, {11, 12}, 1, threeHolds) &&
              !ui::clipsAcross(across, shown, {11, 12}, 2, threeHolds) &&
              ui::clipsAcross(across, shown, {12}, 2, threeHolds) == ui::ClipTracks{{12, 4}},
          "SC-567: a MIDI track the store says holds something (an instrument, a Session clip) takes none");
}

// Live's Solo rules (manual 18.1, §42.19): Exclusive Solo, Ctrl/Cmd for several, the selected tracks
// together; Main has no Solo.
void soloRules() {
    section("solo rules");
    ui::SnapshotTracks tracks;
    auto add = [&tracks](std::int64_t id, const char *kind, bool soloed) {
        auto t = std::make_shared<engine::TrackNode>();
        t->id = id;
        t->kind = kind;
        t->soloed = soloed;
        tracks.push_back(t);
    };
    add(1, "master", false);
    add(2, "audio", true);
    add(3, "audio", false);
    add(4, "midi", false);
    auto ops = [](const ui::TrackEdit &e) {
        std::vector<std::pair<std::int64_t, bool>> out;
        for (const auto &o : e.ops)
            out.emplace_back(o.payload["id"].get<std::int64_t>(), o.payload["soloed"].get<bool>());
        return out;
    };
    using Ops = std::vector<std::pair<std::int64_t, bool>>;
    check(ops(ui::soloTracks(tracks, 3, {3}, true, false)) == Ops{{2, false}, {3, true}},
          "exclusive: soloing Snare unsolos Kick, one batch");
    check(ops(ui::soloTracks(tracks, 3, {3}, true, true)) == Ops{{3, true}}, "Ctrl/Cmd adds Snare, Kick stays");
    check(ops(ui::soloTracks(tracks, 3, {3}, false, false)) == Ops{{3, true}}, "Exclusive Solo off: Snare joins Kick");
    check(ops(ui::soloTracks(tracks, 3, {3, 4}, true, false)) == Ops{{2, false}, {3, true}, {4, true}},
          "with Snare and Bass selected, both solo together, Kick unsoloed");
    check(ops(ui::soloTracks(tracks, 2, {3, 4}, true, false)) == Ops{{2, false}},
          "Kick, soloed and not selected, unsolos alone");
    check(ui::soloTracks(tracks, 1, {}, true, false).refusal == "Main has no Solo." &&
              ui::soloTracks(tracks, 9, {}, true, false).refusal == "Select a track to solo.",
          "Main and a missing track are refused, with the reason");
    check(ui::soloTracks(tracks, 3, {3}, true, false).ops.front().label == "Solo Track" &&
              ui::soloTracks(tracks, 2, {}, true, false).ops.front().label == "Unsolo Track",
          "named Solo Track or Unsolo Track, as before");

    // Live's Track Activator (manual 18.1): the selected tracks together; Main has none.
    auto mutes = [](const ui::TrackEdit &e) {
        std::vector<std::pair<std::int64_t, bool>> out;
        for (const auto &o : e.ops)
            out.emplace_back(o.payload["id"].get<std::int64_t>(), o.payload["muted"].get<bool>());
        return out;
    };
    check(mutes(ui::activateTracks(tracks, 3, {3})) == Ops{{3, true}}, "Snare deactivated alone");
    check(mutes(ui::activateTracks(tracks, 3, {2, 3, 4})) == Ops{{2, true}, {3, true}, {4, true}},
          "with Kick, Snare and Bass selected, all three together");
    check(mutes(ui::activateTracks(tracks, 3, {2, 4})) == Ops{{3, true}}, "Snare, not among the selected, alone");
    check(ui::activateTracks(tracks, 1, {}).refusal == "Main has no Track Activator." &&
              ui::activateTracks(tracks, 3, {3}).ops.front().label == "Deactivate Track",
          "Main refused; the step named as before");
    engine::Snapshot muteSnap;
    muteSnap.tracks = tracks;
    auto muteLane = std::make_shared<engine::AutomationLaneNode>();
    muteLane->id = 40;
    muteLane->ownerKind = "track";
    muteLane->ownerId = 3;
    muteLane->paramRef = "mute";
    muteLane->valueDomain = "enum";
    muteLane->enabled = true;
    auto muteData = std::make_shared<engine::AutomationEnvelopeNode>();
    engine::AutomationPointNode p0{};
    p0.id = 1;
    p0.time = 0;
    p0.value = 1.0;
    p0.curve = 1;
    engine::AutomationPointNode p1{};
    p1.id = 2;
    p1.time = 1000;
    p1.value = 0.0;
    p1.curve = 0;
    muteData->points = {p0, p1};
    muteLane->envelopes.push_back(muteData);
    muteSnap.automationLanes.push_back(muteLane);
    const auto followedMute = ui::followedLane(muteSnap, "track", 3, "mute", 750);
    check(followedMute.automated && !followedMute.overridden && followedMute.value &&
              *followedMute.value == 1.0,
          "followedLane evaluates track mute automation with Hold semantics");
    check(followedMute.value && ui::activateTracks(tracks, 3, {3}, *followedMute.value >= 0.5).ops.empty(),
          "clicking an automated-off Track Activator targets Active instead of muting it");
}

// Live's Undo History (manual 5.4.2; A5): a step restored is undone or redone to, or its branch
// switched to, and the view is refreshed once.
void undoHistoryRestores() {
    section("the Undo History restores a step with one refresh");
    adi::test::TempDirectory temp("ui_seams", "history");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    view.refresh(*store);
    ui::OpSubmitter sub(*store, view);
    std::vector<std::int64_t> txns;
    for (std::int64_t id = 1; id <= 4; ++id)
        txns.push_back(sub.submit(trackCreate(id, ("T" + std::to_string(id)).c_str())).txnId);
    auto timeline = sub.timeline();
    check(timeline.error.empty() && timeline.steps.size() == 4 && timeline.steps[0].step.txnId == txns[3] &&
              timeline.steps[3].step.txnId == txns[0] && timeline.steps[0].applied,
          "the timeline lists the four steps newest first, all applied");
    auto generation = view.generation();
    auto r = sub.restore(timeline.steps[2].step.txnId); // the third from the top: T2
    check(r.ok && countTracks(*store) == 2 && view.generation() == generation + 1 &&
              view.current()->tracks.size() == 2,
          "restoring the third step from the top undoes two, and refreshes once");
    timeline = sub.timeline();
    check(!timeline.steps[0].applied && !timeline.steps[1].applied && timeline.steps[2].applied &&
              timeline.steps[0].onCurrentLine,
          "the two undone are greyed (not applied) and still on the current line");
    generation = view.generation();
    r = sub.restore(txns[3]);
    check(r.ok && countTracks(*store) == 4 && view.generation() == generation + 1,
          "restoring a greyed step redoes down to it, one refresh");
    generation = view.generation();
    r = sub.restore(txns[3]);
    check(r.ok && view.generation() == generation, "restoring the head moves nothing and refreshes nothing");
    // A new edit after two undos starts a branch; T4 is then on the other one.
    sub.undo();
    sub.undo();
    const auto t5 = sub.submit(trackCreate(5, "T5")).txnId;
    timeline = sub.timeline();
    const History::TimelineStep* four = nullptr;
    for (const auto& s : timeline.steps)
        if (s.step.txnId == txns[3]) four = &s;
    check(t5 != 0 && four != nullptr && !four->onCurrentLine && !four->branchIds.empty() && timeline.branches.size() >= 2,
          "after an edit on undone steps, T4 is on another branch");
    const auto branchBefore = timeline.currentBranchId;
    generation = view.generation();
    r = sub.restore(txns[3]);
    timeline = sub.timeline();
    check(r.ok && countTracks(*store) == 4 && view.current()->findTrack(4) != nullptr &&
              view.current()->findTrack(5) == nullptr && timeline.currentBranchId != branchBefore &&
              view.generation() == generation + 1,
          "a step on another branch switches to that branch, one refresh");
    r = sub.restore(txns[1]);
    check(r.ok && countTracks(*store) == 2, "and undoes along it to an earlier step");
    r = sub.restore(t5);
    check(r.ok && countTracks(*store) == 3 && view.current()->findTrack(5) != nullptr,
          "and back to T5's branch");
    generation = view.generation();
    r = sub.restore(0);
    check(r.ok && countTracks(*store) == 0 && !sub.canUndo() && view.generation() == generation + 1,
          "the root (0) undoes every step on the line, one refresh");
    r = sub.restore(999999);
    check(!r.ok && !r.error.empty(), "a step not in the history is refused, with a reason");
}

// The registry's recording defaults ride the new-track batch (#397, N31): Insert MIDI Track's batch
// carries Rec-Q and Keep Monitoring Latency as the settings name them, one undo step.
void recordingDefaultsRideTheBatch() {
    section("a new track's batch carries the registry's recording defaults");
    ui::SnapshotTracks none;
    const ui::RecordingDefaults defaults{"1/8", false};
    const auto edit = ui::insertTrack(none, 0, true, &defaults);
    bool record = false, keep = false, labelled = true;
    for (const auto &op : edit.ops) {
        labelled = labelled && op.label == "Insert MIDI Track";
        if (op.opType == "track.setRecordQuantize")
            record = op.payload.at("on").get<bool>() && op.payload.at("grid").get<std::string>() == "1/8";
        if (op.opType == "track.setKeepMonitoringLatency")
            keep = !op.payload.at("on").get<bool>();
    }
    check(edit.ops.front().opType == "track.create" && record && keep && labelled,
          "Insert MIDI Track: the track, then Rec-Q 1/8 and Keep Monitoring Latency off, one label");
    const ui::RecordingDefaults free{"off", true};
    bool off = false;
    for (const auto &op : ui::insertTrack(none, 0, false, &free).ops)
        if (op.opType == "track.setRecordQuantize")
            off = !op.payload.at("on").get<bool>() && !op.payload.contains("grid");
    check(off, "record.quantize off: Rec-Q Free");
    check(ui::insertTrack(none, 0, true).ops.size() == 2 && ui::insertTrack(none, 0, true).ops[1].opType == "track.setMonitorMode" &&
              ui::insertTrack(none, 0, true).ops[1].payload["mode"] == 2,
          "without defaults, the track and its monitoring on Auto, as Live's (N67)");
}

void reenableFindsThePlayedLane() {
    section("Re-Enable Automation finds the lane the engine plays (AU-04)");
    engine::Snapshot snap;
    const auto lane = [&snap](std::int64_t id, const char *kind, std::int64_t owner, const char *param, const char *domain,
                              bool enabled) {
        auto l = std::make_shared<engine::AutomationLaneNode>();
        l->id = id;
        l->ownerKind = kind;
        l->ownerId = owner;
        l->paramRef = param;
        l->valueDomain = domain;
        l->enabled = enabled;
        snap.automationLanes.push_back(std::move(l));
    };
    lane(5, "track", 3, "pan", "real", false);         // disabled: never played
    lane(7, "track", 3, "pan", "normalized", true);    // the wrong domain for a track: never played
    lane(9, "track", 3, "pan", "real", true);          // the one played
    lane(11, "track", 3, "pan", "real", true);         // a second: the first plays
    lane(12, "routing", 40, "gain_db", "real", true);
    lane(13, "device", 8, "1", "real", true);           // a device lane in real units: never played
    lane(14, "device", 8, "1", "normalized", true);
    const auto *pan = ui::laneOf(snap, "track", 3, "pan");
    check(pan != nullptr && pan->id == 9, "a track's pan: the first enabled lane in real units");
    check(ui::laneOf(snap, "routing", 40, "gain_db") != nullptr && ui::laneOf(snap, "routing", 40, "gain_db")->id == 12,
          "a send's level, owned by its routing row");
    const auto *device = ui::deviceLaneOf(snap, 8, "clap", "00000001");
    check(device != nullptr && device->id == 14, "a CLAP's parameter by its decimal id, in normalized units");
    check(ui::laneOf(snap, "track", 4, "pan") == nullptr && ui::deviceLaneOf(snap, 8, "clap", "zz") == nullptr,
          "no lane: none; an id a CLAP cannot spell: none");
    // DF-W38: a device lane stored with a non-canonical ref ("001", a hand-made or older file) is the
    // parameter it parses to, as the engine binds it.
    lane(20, "device", 9, "001", "normalized", true);
    check(ui::laneOf(snap, "device", 9, "1") != nullptr && ui::laneOf(snap, "device", 9, "1")->id == 20 &&
              ui::deviceLaneOf(snap, 9, "test", "1") != nullptr && ui::laneOf(snap, "device", 9, "2") == nullptr,
          "\"001\" is parameter 1; parameter 2 has no lane");
    lane(21, "track", 4, "Pan", "real", true);
    check(ui::laneOf(snap, "track", 4, "pan") == nullptr, "a track's ref is compared as written");
}

void heldIdsAreSkipped() {
    section("A deleted row's id that a remark still holds is never given again (DF-E16, window half)");
    adi::test::TempDirectory temp("ui_seams", "held");
    auto store = freshProject(temp.path() / "p.adi");
    check(store != nullptr, "store created");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    auto request = [](const char* type, Payload payload, const char* label) {
        OpRequest r;
        r.opType = type;
        r.payload = std::move(payload);
        r.label = label;
        return r;
    };
    bool made = true;
    for (const auto& [id, kind, name, index] : {std::tuple{1, "master", "Main", 0}, std::tuple{3, "midi", "Lead", 0},
                                                std::tuple{4, "audio", "Kick", 1}})
        made = sub.submit(request("track.create", {{"id", id}, {"kind", kind}, {"name", name}, {"index", index}},
                                  "Create track")).ok && made;
    made = sub.submit(request("clip.create", {{"id", 7}, {"track", 3}, {"kind", "midi"}, {"pos", 0}, {"length", 3840}},
                              "Create clip")).ok && made;
    // Remarks on Kick and on the clip, then both deleted: the remarks stay, holding ids 4 and 7.
    check(made, "tracks and a clip");
    auto r1 = sub.submit(request("remark.add", {{"id", 1}, {"kind", "track"}, {"target", 4}, {"author", "user"}, {"text", "kick"}, {"created", 40}},
                              "Add remark"));
    check(r1.ok, "remark on Kick: " + r1.error);
    auto r2 = sub.submit(request("remark.add", {{"id", 2}, {"kind", "clip"}, {"target", 7}, {"author", "user"}, {"text", "riff"}, {"created", 41}},
                              "Add remark"));
    check(r2.ok, "remark on the clip: " + r2.error);
    auto r3 = sub.submit(request("clip.delete", {{"id", 7}}, "Delete clip"));
    check(r3.ok, "clip deleted: " + r3.error);
    auto r4 = sub.submit(request("track.delete", {{"id", 4}}, "Delete Track"));
    check(r4.ok, "Kick deleted: " + r4.error);
    made = r1.ok && r2.ok && r3.ok && r4.ok;
    check(made && view.current()->findTrack(4) == nullptr && view.current()->remarks.size() == 2,
          "Kick and the clip deleted, their remarks kept");
    // The window's ids: past the live rows and past what the remarks hold.
    check(ui::audio_drop_detail::newTrackId(*view.current()) == 5 && ui::audio_drop_detail::newClipId(*view.current()) == 8,
          "the snapshot's next track is 5 (not 4), its next clip 8 (not 1)");
    RowIds rows(store->db());
    const auto next = rows.next("tracks");
    auto made2 = ui::insertTrack(view.current()->tracks, 0, false, nullptr, next);
    check(next == 5 && !made2.ops.empty() && made2.ops.front().payload["id"] == 5, "Insert Audio Track takes 5 from RowIds");
    ui::AudioImport preparedAudio;
    preparedAudio.mediaId = 1;
    preparedAudio.sampleRate = 48000;
    preparedAudio.frames = 480;
    const auto dropped = ui::dropAudio(*view.current(), 0, 0, "Sample", std::move(preparedAudio));
    check(!dropped.ops.empty() && dropped.ops.front().payload["id"] == 5, "a dropped file's new track takes 5 too");
    check(sub.submit(std::move(made2.ops)).ok && view.current()->findTrack(5) != nullptr, "and lands");
    check(sub.undo().ok && sub.undo().ok && view.current()->findTrack(4) != nullptr, "Undo brings Kick back, with its id");
    check(sub.redo().ok && view.current()->findTrack(4) == nullptr && sub.redo().ok && view.current()->findTrack(5) != nullptr,
          "Redo deletes it again and puts the new track back as 5");
}

void takesStayOffTheMainRow() {
    section("DF-E35 (a): the Arrangement's readers take the main row; a new clip's id passes the takes");
    adi::test::TempDirectory temp("ui_seams", "takes");
    StoreError err = StoreError::Ok;
    auto store = Store::create(temp.path() / "p.adi", err);
    check(store != nullptr, "store created");
    if (!store) return;
    // Clip 1 on the main row and clip 2 on take lane 7, both at 0-960; clip 3 on the take at quarter 100,
    // past the end's floor of 16 quarters, so an end() that read the takes would move.
    store->db().exec("INSERT INTO tracks(id,kind,name) VALUES(1,'audio','Vocal');"
                     "INSERT INTO lanes(id,track_id,kind) VALUES(7,1,'take');"
                     "INSERT INTO clips(id,track_id,kind,pos_ticks,length_ticks,lane_id) VALUES"
                     "(1,1,'audio',0,960,NULL),(2,1,'audio',0,960,7),(3,1,'audio',576576000,960,7);");
    engine::ProjectView view;
    view.refresh(*store);
    const ui::SnapshotReader reader(view.current());
    const auto *track = reader.findTrack(1);
    check(track && track->clips.size() == 1 && track->takeClips.size() == 2, "one clip on the main row, two on the take");
    if (!track) return;
    ui::ArrangementGeometry geometry;
    const auto *hit = geometry.hit(*track, 480);
    check(hit && hit->id == 1, "hit(track 1, 480) is clip 1, not the take over it");
    const auto content = ui::rangeContent(view.current()->tracks, {1}, 0, 960);
    check(content.inside.size() == 1 && content.inside.front()->id == 1 && content.crossing == 0,
          "a time selection over 0-960 holds clip 1 only");
    check(geometry.end(reader) == 16 * textproj::kPPQ, "a take past the last clip does not extend the end");
    check(ui::audio_drop_detail::newClipId(*view.current()) == 4, "the next clip is 4: past the takes' ids, not 2");
}

// Live's rename with an empty name (walk-A A34, DF-W57): the track takes its default name back.
void anEmptyRenameGivesTheDefaultNameBack() {
    section("a track renamed to nothing takes its default name back");
    engine::TrackNode midi, audio, group, ret, main;
    midi.kind = "midi";
    midi.name = "Bass";
    audio.kind = "audio";
    audio.name = "Vox";
    group.kind = "group";
    group.name = "Drums";
    ret.kind = "return";
    ret.name = "A Reverb";
    main.kind = "master";
    main.name = "Main";
    check(ui::renamedTrackName(midi, "Lead") == "Lead" && ui::renamedTrackName(audio, " x ") == " x ",
          "a name with anything in it is stored as typed");
    check(ui::renamedTrackName(midi, "") == "# MIDI" && ui::renamedTrackName(audio, "") == "# Audio" &&
              ui::renamedTrackName(group, "") == "# Group",
          "an empty name gives a MIDI, audio or group track its numbered default");
    check(ui::renamedTrackName(audio, "  \t") == "# Audio", "a name of spaces alone is empty");
    check(ui::renamedTrackName(ret, "") == "A Reverb" && ui::renamedTrackName(main, "") == "Main",
          "a return and Main keep the name they have");
}
void insertTrackMovesTheReturnsAndMainDown() {
    section("Insert Track in a saved project: every later track down one, the returns and Main too (manual 18.2)");
    adi::test::TempDirectory temp("ui_seams", "insert-foot");
    StoreError err = StoreError::Ok;
    auto store = test::createProjectWithReturns(temp.path() / "p.adi", err);
    check(store != nullptr, "a saved project with two returns");
    if (!store) return;
    engine::ProjectView view;
    ui::OpSubmitter sub(*store, view);
    view.refresh(*store);
    using Ix = std::vector<std::pair<std::int64_t, std::int64_t>>;
    // The top level as the file holds it, by index alone, as the control projection and the
    // engine's snapshot read it.
    auto file = [&store] {
        Ix out;
        SQLite::Statement st(store->db(),
                             "SELECT id,index_in_parent FROM tracks WHERE parent_id IS NULL ORDER BY index_in_parent,id");
        while (st.executeStep()) out.emplace_back(st.getColumn(0).getInt64(), st.getColumn(1).getInt64());
        return out;
    };
    auto shared = [&store] {
        return store->db().execAndGet("SELECT COUNT(*) FROM (SELECT 1 FROM tracks GROUP BY parent_id,index_in_parent "
                                      "HAVING COUNT(*)>1)").getInt();
    };
    auto order = [&view] {
        const ui::SnapshotReader reader(view.current());
        std::vector<ui::TrackRow> rows;
        ui::rowsFromSnapshot(reader, rows);
        ui::TrackOrder built;
        built.build(reader, rows);
        std::vector<std::int64_t> out;
        for (const auto& p : built.places()) out.push_back(p.id);
        return out;
    };
    auto ids = [](const Ix& ix) {
        std::vector<std::int64_t> out;
        for (const auto& [id, index] : ix) out.push_back(id);
        return out;
    };
    // 1 MIDI 2, 2 MIDI 3, 3 Audio 4, 4 Audio 5, A Reverb 6, B Delay 7, Main 1.
    const Ix before{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {6, 4}, {7, 5}, {1, 6}};
    check(file() == before && shared() == 0, "1 MIDI .. 4 Audio, A Reverb, B Delay, Main: indexes 0..6");

    // '3 Audio' selected, the walk's case: the new track at 3; 4 Audio, A Reverb, B Delay and Main down one.
    auto third = ui::insertTrack(view.current()->tracks, 4, false, nullptr, 8);
    check(third.ops.front().payload["index"] == 3 && sub.submit(std::move(third.ops)).ok, "Insert Audio Track after 3 Audio");
    check(file() == Ix{{2, 0}, {3, 1}, {4, 2}, {8, 3}, {5, 4}, {6, 5}, {7, 6}, {1, 7}} && shared() == 0,
          "after 3 Audio: 4 Audio, A Reverb, B Delay and Main each down one; no index shared");
    check(ids(file()) == order(), "the file's order by index is the arrangement's");
    check(sub.undo().ok && file() == before, "undo puts every index back");

    // '4 Audio' selected: the new track at 4, where A Reverb stood.
    auto fourth = ui::insertTrack(view.current()->tracks, 5, true, nullptr, 8);
    check(fourth.ops.front().payload["index"] == 4 && sub.submit(std::move(fourth.ops)).ok &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {8, 4}, {6, 5}, {7, 6}, {1, 7}} && shared() == 0 &&
              ids(file()) == order(),
          "Insert MIDI Track after 4 Audio: after it, before the returns and Main; no index shared");
    // A second insert after 1 MIDI: the first new track must not fall among the returns.
    auto again = ui::insertTrack(view.current()->tracks, 2, false, nullptr, 9);
    check(sub.submit(std::move(again.ops)).ok &&
              file() == Ix{{2, 0}, {9, 1}, {3, 2}, {4, 3}, {5, 4}, {8, 5}, {6, 6}, {7, 7}, {1, 8}} && shared() == 0 &&
              ids(file()) == order(),
          "a second insert after 1 MIDI: every track after it down one, the returns and Main still last");
    check(sub.undo().ok && sub.undo().ok && file() == before, "undo, twice");

    // Main or nothing selected: after the last track, before the returns.
    for (const std::int64_t selected : {std::int64_t{1}, std::int64_t{0}}) {
        auto last = ui::insertTrack(view.current()->tracks, selected, false, nullptr, 8);
        check(sub.submit(std::move(last.ops)).ok &&
                  file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {8, 4}, {6, 5}, {7, 6}, {1, 7}} && shared() == 0,
              selected == 1 ? "with Main selected: after 4 Audio, the returns and Main down one"
                            : "with nothing selected: after 4 Audio, the returns and Main down one");
        check(sub.undo().ok && file() == before, "undo");
    }

    // Group Tracks, an insert, then Ungroup Tracks: the tracks come back more than the top level held,
    // and Main, moved up by the insert, must move down with them rather than keep a taken index.
    auto grouped = ui::groupTracks(view.current()->tracks, {2, 3, 4}, 8);
    check(sub.submit(std::move(grouped.ops)).ok && shared() == 0, "1 MIDI, 2 MIDI and 3 Audio grouped");
    auto between = ui::insertTrack(view.current()->tracks, 5, false, nullptr, 9);
    check(sub.submit(std::move(between.ops)).ok && shared() == 0, "an audio track inserted after 4 Audio");
    auto ungrouped = ui::ungroupTrack(view.current()->tracks, 8);
    check(sub.submit(std::move(ungrouped.ops)).ok &&
              file() == Ix{{2, 0}, {3, 1}, {4, 2}, {5, 3}, {9, 4}, {6, 5}, {7, 6}, {1, 7}} && shared() == 0 &&
              ids(file()) == order(),
          "ungrouped: every track at its place, Main last; no index shared");
    check(sub.undo().ok && sub.undo().ok && sub.undo().ok && file() == before, "undo, three times");

    // The new track in sight: inserted after 4 Audio, its row would stand under the foot (the
    // returns and Main pinned at the bottom of the lanes) until the tracks scroll.
    auto hidden = ui::insertTrack(view.current()->tracks, 5, false, nullptr, 8);
    check(sub.submit(std::move(hidden.ops)).ok, "Insert Audio Track after 4 Audio");
    const ui::SnapshotReader reader(view.current());
    std::vector<ui::TrackRow> rows;
    ui::rowsFromSnapshot(reader, rows);
    ui::ArrangementGeometry geometry;
    geometry.order.build(reader, rows);
    geometry.lanesHeight = 600; // 3 rows of foot at 88: it starts at 336
    const int h = geometry.height;
    check(geometry.footTop(reader) == 336 && geometry.rowTop(reader, 8) == 4 * h,
          "the new track's row starts at 352, under the foot");
    check(geometry.reveal(reader, 8) && geometry.scrollY == 5 * h - 336 && geometry.rowTop(reader, 8) >= 0 &&
              geometry.rowTop(reader, 8) + h == geometry.footTop(reader),
          "reveal scrolls it just above the foot");
    check(!geometry.reveal(reader, 8) && !geometry.reveal(reader, 6) && !geometry.reveal(reader, 1),
          "a track in sight, a return and Main: no scroll");
    check(geometry.reveal(reader, 2) && geometry.scrollY == 0, "1 MIDI, scrolled above the top: back to 0");
    geometry.lanesHeight = 0;
    check(!geometry.reveal(reader, 8), "a geometry without its view: nothing to scroll");
}

int main() {
    theWrongThingDoesNotCompile();
    heldIdsAreSkipped();
    anEmptyRenameGivesTheDefaultNameBack();
    takesStayOffTheMainRow();
    reenableFindsThePlayedLane();
    invalidReaderAnswersEmpty();
    readsTheModel();
    onePublicationIsCheckable();
    outlivesItsOwner();

    submitsOneOp();
    batchIsOneUndoStep();
    selBeforeOnlyOnTheFirst();
    emptyBatchWritesNothing();
    stampsTheActor();
    aRefusedOpWritesNothing();
    everyWriteRefreshesTheView();
    aSubmitterFollowsTheSessionsOverrides();
    aFrameKeepsItsSnapshot();
    aPreparedBatchCommitsAsOneStep();
    aPreparedBatchTakesOneOpOfTheWindows();
    aHelperOwnedBatchIsStampedThroughItsRequests();
    aStalePreparedBatchIsRefused();
    aHelpersRefusalLeavesTheView();
    projectViewTree();
    projectViewRowsFromTheSnapshot();
    metersCountBars();
    soloReturnAudibility();
    checkTrackMoveRouting();
    filterListenWeighting();
    groupAndUngroupAsBatches();
    insertTrackMovesTheReturnsAndMainDown();
    deleteTrackAndUngroupComeBackWhole();
    returnsStandBeforeMain();
    cyclicSendBatches();
    selectedSendTargets();
    sendsAsBatches();
    audioDropAsOneStep();
    rangeEditsAsBatches();
    rangeEditsSplitCrossingClips();
    referenceTapAndHold();
    momentaryLatch();
    adaptiveArrangementGrid();
    adaptiveTriplets();
    meterGrid();
    fadeAcrossEdge();
    closeZoomClipColumns();
    positionsTyped();
    fragmentaryBars();
    tapTempo();
    timeRulerFormat();
    tempoField();
    meterMarkers();
    midiTrackMixer();
    soloRules();
    undoHistoryRestores();
    recordingDefaultsRideTheBatch();
    newSongColours();
    returnNamesOnOpen();
    returnFollowsDevice();
    insertReturnTrackStandsBeforeMain();

    std::printf("%s -- %d checks, %d failure(s)\n", g_failures ? "FAIL" : "PASS", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
