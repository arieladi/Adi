# Take lanes and comping: what to build, and in what order

ADR-0269 decision 4 ("M a", "N b"); PLAN rows CT-01 to CT-05. Written 28 November 2026, from the local
repository only (GitHub closed). Nothing was built or run.

## Summary for the director

1. Much of this already exists on main: take lanes, Show Take Lanes (Ctrl+Alt+U), Insert Take Lane, a
   take heard alone (T or a click on the lane's header), a range dragged on a lane and copied to the
   main lane with Enter in one Undo step, and loop recording that keeps every pass on its own lane.
2. Every loop pass on main plays late by the audio device's round trip. The fix is written and
   tested on `basics/review-recording-chain` (51e58600f) but is not on main. It must land first.
3. Missing for day one: the swipe in Draw Mode, the one-click whole pass, the short fade on comp
   edges, saving which lane is heard and which lanes are shown, and the names of passes (every pass
   of a loop recording today carries the same name).
4. Two of your rulings pull against each other: 19 November said "no crossfades at comp seams, as
   Live"; 28 November says "a short fade on every comp edge". Choice A below.
5. "MIDI passes as today": today the window refuses loop recording when a MIDI track is armed.
   The engine part for MIDI passes is built but nothing calls it. Choice D below.
6. No change to the project file's format is needed for any of day one.

---

## 1. What I read, and how to read this document

- Branch `origin/main` at `411b3a5ca` (28 November 2026, 20:36) for all code, unless a line says
  otherwise. Line numbers are from that commit.
- `origin/win/adr-0269`, `adi_daw/docs/DECISIONS.md`: ADR-0267 to ADR-0271 (the file there also holds
  everything up to ADR-0266, which I read for ADR-0037, ADR-0203 d7/d12/d13, ADR-0225, ADR-0246 d7,
  ADR-0247 d1, ADR-0258 d14).
- `origin/basics/review-recording-log` (`adi_daw/collab/basics/review-recording.md`) and
  `origin/basics/review-recording-chain` (its diff against main).
- Live 12's manual, chapter 21 "Comping", in the local text extract
  `adi_daw/reference/DOCS/_text/Ableton_live12/21 - Comping [p424-429].txt` (I paraphrase it; I do
  not quote it at length), and the Live 12.4 readings recorded in `adi_daw/collab/engine-win.md`
  on main (the entry "2026-11-19 · Publication policy and the take-lane readings", lines 754-771).

Every statement is marked: **read in the code** (or "read in the manual", "read in the readings"),
or **my inference**. Where Live's behaviour is neither in the manual extract nor in the readings, it is
listed as a reading owed, never guessed.

---

## 2. What exists today (read in the code, origin/main)

| Piece | Where | State |
|---|---|---|
| The `lanes` table (id, track_id, ord, name, kind, muted, is_comp_target) and `clips.lane_id` (NULL = the main lane) | `adi_daw/docs/format/schema.sql:279-288`, `:398` (schema 1.23) | in the format since 1.0 |
| Lane operations: `lane.create` (at the top), `lane.delete` (takes the lane's clips with it), `lane.reorder`, `lane.rename`, `lane.setMute`, `clip.setLane`, and their one inverse `lane.restore` | `adi_daw/src/adi/take_lane_ops.cpp:156-162`; default name "Lane" at `take_lane_ops.hpp:9`; `docs/OPS.md:538-548` | built, tested (`tests/test_take_lane_ops.cpp`) |
| One reader for "the clips that play": the main lane, or the lane being auditioned on that track | `adi_daw/src/adi/engine/timeline_clips.hpp` (whole file); used by audio, MIDI, controllers, clip envelopes, gain staging and freeze (`git grep timelineClips(`: 8 files) | built |
| Audition: one lane per track, heard instead of the main lane, outside Undo | `Session::auditionTakeLane`, `adi_daw/src/adi/engine/session.cpp:2301-2331`; held only in memory, `session.hpp:773` (`auditionedTakeLanes_`); dropped when a lane goes, `session.cpp:1761-1768` | built; **not saved** |
| Test: the main lane plays sample-exact while a take overlaps it; audition swaps in the take with no Undo entry; audition off restores the comp exactly | `adi_daw/tests/test_clip_playback.cpp:487-523` (`takeLanePlayback`) | passes on main (by its presence in the suite; I did not run it) |
| Audio loop recording into take lanes: one media row; one take clip per pass on a new or reused lane; the main lane gets the last pass, and an incomplete last pass replaces only what it covers; one Undo step per pass | `recording::prepareLoopCommit`, `adi_daw/src/adi/recording_commands.cpp:1230-1347`; contract `recording_commands.hpp:181-196`; called by `ProjectDocument::landTake`, `adi_daw/src/adi/ui/project_document.cpp:3983-4060` | built, wired |
| Tests of it: 3.5 passes give one media row, four take clips, four Undo steps each restoring exact sound; lane reuse; partial edges | `tests/test_recording_commands.cpp:1188` (`loopPassesAndHistory`), `:1250`, `:1331`, `:1369`, `:1392` | on main |
| **The loop takes are late.** With the loop on, the latency correction is set to zero | `project_document.cpp:3588` (`spec.placementOffsetSamples = spec.loop ? 0 : deviceLatencySamples;`) | fault on main; fixed on the chain (below) |
| A linear take over existing audio: the covered clip is kept whole on a new take lane (SC-252, part) | `tests/test_recording_commands.cpp:790-830` | on main (#830) |
| MIDI loop passes: `recording::prepareMidiLoopCommit` (a lane and a clip per pass, held notes closed at each pass end, one Undo per pass) | `recording_commands.cpp:1349-1440`; test `tests/test_recording_commands.cpp:348` | built; **no caller** outside its own file and test |
| The window refuses loop recording with a MIDI track armed: "Loop recording supports audio tracks. Disarm MIDI tracks or turn off the loop." | `project_document.cpp:3542-3546` | today's behaviour |
| Window: take lanes drawn under the track (40 px each), Show/Hide Take Lanes (menu and Ctrl+Alt+U), Insert Take Lane (menu), a click on a lane's header toggles its audition, T toggles it, a click in a lane selects the take under it, a drag selects a range, Enter or "Copy Selection to Main Lane" copies it, Esc clears | `adi_daw/src/juce/ui_arrangement.cpp:1826-1898`, `:1961-1966`, `:2914-2930`, `:5947-5985`, `:6267-6273`, `:7272-7286`; geometry `adi_daw/src/adi/ui/arrangement_geometry.hpp:498-523` | built |
| Copy to the main lane: a range copy from one take lane pasted onto the main lane, replacing what it covers, one Undo step, label "Copy Take to Main Lane" | `clip_edit::prepareTakeToMain`, `adi_daw/src/adi/clip_commands.cpp:1516-1540` | built |
| Window test: show lanes, audition one alone, Enter copies a new independent main clip named after the take, one Undo restores, Insert Take Lane, Hide | `adi_daw/tests/test_ui_shell.cpp:14909-15050` (`arrangementTakeLanes`) | on main |
| Media in use: `media.unlink` refuses while any `audio_clips` row refers to the file, on any lane, or a frozen track does | `adi_daw/src/adi/media/media_ops.cpp:273` | built |

Not on main, on `origin/basics/review-recording-chain` (read in the code and in its log):
`engine::loopPassPlacement` (test `8af6a051d`, fix `51e58600f`) makes each pass keep the timeline it
was heard at and read the shared file one round trip later; a last pass shorter than the round trip
lands no take. Files: `src/adi/engine/audio_recording.cpp`, `.hpp`, `src/adi/recording_commands.cpp`
(the `prepareLoopCommit` hunk at its lines 1295-1365), `src/adi/ui/project_document.cpp`. The log says
its slot check was still pending when written.

Small faults found by reading (read in the code):

1. The window's Insert Take Lane names the lane "Take" (`ui_arrangement.cpp:1858`); the engine's
   default and the Live reading say "Lane" (`take_lane_ops.hpp:9`; `engine-win.md:764`).
2. Every pass of an audio loop recording gets the same clip name, the track's name
   (`project_document.cpp`, in `landTake`: `target.passes.push_back({rows.next("lanes"),
   rows.next("clips"), clipName})`, with `clipName` the track name). The engine's own default would be
   "Audio", "Audio 2" ... (`recording_commands.cpp`, `prepareLoopCommit`), but the document overrides
   it. All recorded lanes are named "Lane". So the main lane's pieces, which carry their take's name
   (Live does this, ADR-0246 d7), cannot tell the passes apart.
3. The schema's comment above `lanes` still says a comp is an "active-region selection", the model
   ADR-0225 replaced (`schema.sql:277-278`). `kind='comp'` and `is_comp_target` are retired by ADR-0248
   (DECISIONS, "the legacy comp-target op is retired") but remain in the CHECK and the table.
4. A MIDI gesture's live update finds its clip by id among all clips, take lanes included
   (`session.cpp:2158`). My inference: a gesture on a take-lane MIDI clip might reach playback while
   that lane is not auditioned. To check with a test; not proved.

---

## 3. The day-one behaviours, one by one

Each part gives: what Live 12 does, what ADI does today, the data, the operations, the engine, the
tests. "One Undo step" means one journal transaction with one label.

### B1. Every pass of an audio loop recording kept as its own lane, aligned

**Live 12.** Read in the manual (21.3): recording over existing clips, by single passes or in a loop,
adds a new take lane per pass; an existing lane is reused when nothing in it lies after the punch-in
point; the last recorded clip is always copied to the main lane. Read in the readings
(`engine-win.md:766`): one file for four takes including the incomplete last pass; one Undo removed the
last pass and restored the previous comp.

**ADI today.** All of that is built (section 2), with one fault: the passes are late by the device's
round trip (`project_document.cpp:3588`). "Aligned" in the director's sense (each pass where it was
heard) holds only after the chain's fix lands.

**Data.** No schema change. One `media_files` row per armed input; per pass one `clips` row with
`lane_id` set and one `audio_clips` row whose `src_start_frames` is the pass's offset in the shared file
(plus the round trip, after the fix); main-lane copies with `lane_id` NULL.

**Operations.** Existing: `media.import`, `lane.create`, `lane.reorder`, `clip.duplicate` (the take),
`arranger.splice` (the main lane), grouped one Undo step per pass, label "Record"
(`recording_commands.cpp:1295-1342`). No new operation.

**Engine.** Land the chain's `loopPassPlacement`. Then fix the names (fault 2): the document should
pass an empty name so the engine's per-pass default applies, or a name rule the director chooses
(open question 3). The lane name stays "Lane" until a reading says what Live calls a recorded lane.

**Tests.** Keep `loopPassesAndHistory` and the lane-reuse tests. Add, from the chain:
`loopRecordWithDeviceLatency` (`tests/test_ui_document.cpp` on the chain: three passes with 192
samples of round trip; each take's source starts 192 later; first and last sample of each take are the
pass that was heard) and `loopPassPlacement` cases (`tests/test_recording_commands.cpp` on the chain).
New: the names of four passes differ and the main lane's pieces carry them.

**Readings owed.** The order of recorded lanes (ADI puts pass 1 on top, test "recording presents its
take lanes in pass order", `test_recording_commands.cpp:1231`; Live inserts an empty lane at the top,
`engine-win.md:764`, but its order for recorded passes is not in the manual extract or the readings);
the names Live gives a recorded lane and its clip.

### B2. One whole pass chosen as the take

**Live 12.** Read in the manual (21.6): selected take material is copied to the main lane with Enter or
"Copy Selection to Main Lane"; Ctrl+Up or Ctrl+Down replaces the clips in a main-lane selection (or a
selected clip's header) with the previous or next take, and empty lanes are skipped. The manual
describes no single click that copies a whole take. So "one click" is either Live's Draw Mode gesture
(B3) used as a click, or an addition (choice C).

**ADI today.** A click in a lane selects the whole take under the click (`ui_arrangement.cpp:5956-5962`),
then Enter copies it (`:7280-7281`): two actions. Ctrl+Up/Down on takes is not built (no handler in
`ArrangementCanvas::keyPressed`, `:7272-7286`).

**Data.** None new.

**Operations.** No new journal operation. Two prepared commands composing the existing ones:
- `clip_edit::prepareTakeToMain` (exists) over the clip's span. Rename its label to Live's words,
  "Copy Selection to Main Lane" (today "Copy Take to Main Lane", `clip_commands.cpp:1533`).
- New `clip_edit::prepareReplaceWithAdjacentTake(store, track, range, direction)`: finds the next or
  previous non-empty take lane in `ord` order that has material in the range, then calls the same copy.
  One Undo step, label "Replace with Next Take" / "Replace with Previous Take" (my wording; Live's menu
  wording is a reading owed). Inverse: the splice's captured inverse (`arranger.splice` is "cap",
  `OPS.md`).

**Engine.** The copy writes independent main-lane clips (read in the manual: the copies are
independent; read in the code: the test checks a new id, `test_ui_shell.cpp:15004-15008`), then the
edge fades of B5 in the same transaction.

**Tests.** (1) One click (choice C) on pass 2 makes the main lane play pass 2's samples exactly over its
span; one Undo restores the earlier main clip byte-for-byte (`digestProject`). (2) Ctrl+Down over a
main-lane range taken from lane 1 replaces it with lane 2's material, skipping an empty lane between;
at the last lane it refuses with a Status Bar sentence and no journal entry. (3) The command never
reads the audition state (ADR-0269 d10): the same command with and without an auditioned lane gives the
same rows.

### B3. A range dragged or swiped on a lane put into the comp

**Live 12.** Read in the manual (21.6): a dragged selection and then Enter; in Draw Mode, click, drag
and release copies that material to the main lane in one gesture; with a time selection on the main
lane, clicking a take lane puts that take's portion into the selection.

**ADI today.** Drag then Enter is built. The Draw Mode swipe is not: the canvas's take-lane press
(`ui_arrangement.cpp:5947-5985`) does not look at `root.drawMode()`; Draw Mode exists for automation
(`:4037`, `:6240`). Clicking a take lane to fill a main-lane selection is not built.

**Data.** None new.

**Operations.** The swipe calls `prepareTakeToMain` once, on release, with the swiped range: one Undo
step. During the drag nothing is committed; the window only draws the range. A second form,
`prepareTakeIntoMainSelection(store, track, lane, mainSelection)`, is the same copy over the main
lane's selected range.

**Engine.** Snap: the swiped edges follow the grid as any range selection does (my inference: Live's
Draw Mode follows the grid; a reading owed). A swipe across a gap in the take copies only the material
and leaves the main lane's silence or earlier pieces in the gap as they were? or clears them? This is
CT-04's open M6-A6H-030 reading ("painting across silence, an edge past a take's end"); until it is
read, ADI does what `preparePasteRange` does today with a range copy: it replaces the whole range on
the main lane (my inference from `clip_commands.cpp:1528-1531`; to confirm with a test).

**Tests.** (1) A swipe from bar 2 to bar 3 on lane 2 commits exactly one journal transaction on release,
none during the drag, and the main lane plays lane 2's samples in that range and the old comp outside
it. (2) Escape during the swipe commits nothing. (3) A swipe on a frozen track refuses. (4) A click on
lane 3 with a main-lane selection of bars 5 to 6 fills exactly that range from lane 3.

### B4. A lane and the comp each heard alone

**Live 12.** Read in the manual (21.5): a speaker button in the lane's header, or T; one lane per
track; lanes on several tracks may be auditioned at once. Read in the readings (`engine-win.md:765`):
audition greys the main lane; Undo's wording did not change; the on-state was saved with the Set.

**ADI today.** Built in the engine and the window (section 2). Two differences from Live, read in the
code: a plain click anywhere on the lane's header toggles audition (`ui_arrangement.cpp:2914-2930`;
Live has a button for it, choice E); and copying to the main lane turns audition off
(`ui_arrangement.cpp:1896-1897`; what Live does then is a reading owed). "The comp alone" is ordinary
playback with no lane auditioned.

**Data (choice B).** Saved in the project, outside Undo: one `ui_view` row per auditioned track,
`scope_kind='track'`, `scope_id=<track>`, `key='takes.audition'`, `value=<lane id>`. `ui_view` exists
(`schema.sql:1043-1050`), is outside the journal and outside the replay digest (`src/adi/digest.cpp:26`)
and outside the text projection (`src/adi/textproj_store.cpp:161`). No schema change.

**Operations.** None in the journal. The window writes the row through its view-state store (as
`src/adi/ui/window_state.cpp:62-95` does for other keys) and calls `Session::auditionTakeLane`. On
open, the document reads the rows and calls `auditionTakeLane` for each; a row naming a lane that is
gone, muted, or on a frozen track is ignored and deleted.

**Engine.** As today. One rule to add and test: a render (export, freeze, bounce) never hears the
audition; it plays the comp. Freeze already reads only `lane_id IS NULL`
(`src/adi/render/freeze_capture.cpp:137-140`, read); for export my inference is that a fresh render
Session starts with no audition, which a test must prove. This follows ADR-0269 d3's rule that tools
used only while judging are never in a render; what Live exports while a lane is auditioned is a
reading owed.

**Tests.** (1) Audition lane 2, save, reopen: lane 2 is still heard and the journal head is unchanged.
(2) Undo the creation of an auditioned lane: audition falls back to the main lane, as today
(`session.cpp:1761`). (3) Export with lane 2 auditioned equals export with none, sample for sample.
(4) Two tracks auditioned at once each play their own lane.

### B5. A short default fade on every comp edge

**Live 12.** Read in the manual (21.6): with the setting "Create Fades on Clip Edges" on, Live makes
four-millisecond crossfades between adjacent clips; Ctrl+Alt+F makes them by hand. Whether that
setting is on in a fresh install is AWAITING row 14 in PLAN (not run).

**ADI today.** The setting exists, off by default (`src/adi/settings/registry.cpp:942`), by the
director's deliberate deviation ADR-0203 d7/d12 ("so a render nulls against its source"). It applies to
imported clips with a 5 ms fade (`src/adi/material_commands.cpp:219-223`), not 4 ms. Comp copies get
no fade: `prepareTakeToMain` copies the take clip's own fades, which are zero for a recorded take.

**The conflict.** ADR-0247 d1 (19 November): "Crossfades at a comp's seams: off by default. His words:
'as live'." ADR-0269 d4 (28 November): "every edge of a comp has a short fade by default". ADR-0269's
table of amendments does not name ADR-0247. CT-05 still says "off by default". Choice A.

**Proposal (if choice A is "a").** Every edge a comp command writes or touches gets a 4 ms fade, in the
same Undo step, whatever the global switch says (the switch stays off for imports). At a seam between
two main-lane pieces the left piece's fade-out and the right piece's fade-in meet at the boundary,
exactly as Create Crossfade does today (`src/adi/ui/fade_edits.hpp:95-140`, read). At an edge that
meets empty space, a 4 ms fade in or out. A fade never exceeds half its piece. CT-05's longer
crossfade over the source handles stays a separate command, off by default.

**Data.** `clips.fade_in_ticks`, `fade_out_ticks`, `fade_*_curve` (`schema.sql:421-424`) and, where
used, `clip_playback_details` / `clip_warp_fade_domains`. No schema change. The 4 ms becomes ticks at
the edge's position through the tempo map, as `material_commands.cpp:221` does with 5 ms.

**Operations.** `prepareTakeToMain` and the B2/B3 commands gain an option `edgeFades` (default on for
comp commands) that adds the fade rows to the same splice. The fade logic now in the window's
`fade_edits.hpp` moves to (or is mirrored in) the engine so the command owns it.

**Tests.** (1) A comp of lane 1 then lane 2 at bar 3: the left piece fades out over the last 4 ms before
bar 3, the right fades in over the first 4 ms, measured in samples at 48 kHz (192 frames), at 120 and
at 90 BPM. (2) One Undo removes copy and fades together. (3) With the option off, the comp nulls
against its takes (CT-05's existing test, "an unfaded comp nulls against its takes"). (4) A piece
shorter than 8 ms gets two fades of half its length. (5) Imports still get no fade with the switch off.

### B6. The choice saved in the project, not in Undo; each change one Undo step

**Reading (choice B).** The comp is clips on the main lane, ordinary project rows; each comp command is
one Undo step. This is Live's (read in the readings: "One Undo removed the last pass and restored the
previous comp", `engine-win.md:766`) and ADI's today (`test_ui_shell.cpp:15009-15013`). What is saved
and outside Undo is the view of the takes: which lane is auditioned (B4) and whether a track shows its
lanes. Show Take Lanes is outside Undo and stored per track in Live (read in the readings,
`engine-win.md:764`). In ADI it is held only in memory (`arrangement_geometry.hpp:499`).

**Data.** `ui_view` rows `key='takes.shown'`, `value='1'`, per track. No schema change.

**Tests.** (1) Show lanes on track 1 only, save, reopen: track 1 shows them, track 2 does not, journal
head unchanged. (2) Toggling Show, audition, or the lane height makes no journal entry. (3) ADR-0269
d10's guard: every comp command run twice, once with a different audition and shown state, gives
identical journal rows.

### B7. A take a lane refers to counts as used media

**ADI today.** `media.unlink` already refuses while any clip on any lane refers to the file
(`media_ops.cpp:273`). Collect and Export work on every `media_files` row
(`src/adi/media/collect_export.cpp:89`). No function yet computes "files that are reachable", which
ADR-0271 d8 needs for the trash.

**Live 12.** Read in the manual (21.2): "Delete All Unused Take Lanes" removes lanes holding nothing
that is in the comp. That is a different meaning of "unused" (a lane not used by the comp). It removes
lanes, not files.

**Proposal.** One engine function `media::referencedMedia(db)`: every `audio_clips.media_id` whatever
its `lane_id`, every `tracks.freeze_media_id`, and the frozen renders. ADR-0271 d8's trash and d6's
package use it, together with snapshots and reachable branches. A take on a lane keeps its file even
when no part of it is in the comp.

**Tests.** (1) Record four passes, comp only pass 2, delete nothing: the one file is referenced.
(2) Delete lanes 1, 3, 4: still referenced (lane 2 and the main lane). (3) Delete every lane and the
main clips: not referenced by the present state, but still kept while Undo can reach it (today's test
"undoing all passes ... keeps owned audio for Redo", `test_recording_commands.cpp:1245`).
(4) The package of ADR-0271 d6 includes a file used only by a take lane.

### B8. MIDI passes as today

**Today (read in the code).** With the loop on and a MIDI track armed, Record is refused with the
sentence quoted in section 2 (`project_document.cpp:3542-3546`). A linear MIDI take over an existing
clip merges into it, or is kept on a new take lane named "Overdub Take" when merging would change other
material (`recording_commands.cpp:640-651`; message at `project_document.cpp:3837-3838`). The MIDI
loop engine (`prepareMidiLoopCommit`) is built and tested but has no caller.

**Live 12.** Read in the manual (21.3): take lanes are made for armed audio and MIDI tracks alike. Read
in the readings (`engine-win.md:767`): Arrangement MIDI Overdub on merges each pass; off replaces;
one Undo per pass; Record Quantize its own step.

**Spec.** Day one changes nothing for MIDI (his word). Choice D asks whether he knew that "today" means
refused. Whatever lands for audio comping must not break MIDI take lanes that already exist (a linear
"Overdub Take" lane, or one inserted by hand): the comp commands of B2 and B3 work on MIDI clips the
same way, as `prepareTakeToMain` already does (the window test uses MIDI clips,
`test_ui_shell.cpp:14915-14928`).

---

## 4. The order to build it in

Each piece is one branch, one failing test first and then the fix, as the review streams work.

| # | Seat | Piece | Needs | Rows |
|---|---|---|---|---|
| 1 | win (merge) | Land `basics/review-recording-chain`'s loop latency fix (`8af6a051d`, `51e58600f`) once its check is green; keep its log's advice about the refused-block collision | none | CT-02, SC-22 |
| 2 | engine | Pass names: each pass's clip a distinct name (rule from open question 3); window's Insert Take Lane says "Lane" | 1 | CT-01, CT-02 |
| 3 | engine | Comp edge fades in `prepareTakeToMain` (B5), the fade logic moved engine-side; label "Copy Selection to Main Lane" | choice A | CT-04, CT-05 |
| 4 | engine | `prepareReplaceWithAdjacentTake` and `prepareTakeIntoMainSelection` (B2, B3) | 3 | CT-04 |
| 5 | engine | Saved audition at open; the render-never-hears-audition test; ADR-0269 d10 guard for comp commands (B4, B6) | none | CT-01 |
| 6 | engine | `media::referencedMedia` and its four tests (B7) | none | CT-02; ADR-0271 d8 |
| 7 | window | Save and restore `takes.shown` and `takes.audition` in `ui_view` (B4, B6) | 5 | CT-01 |
| 8 | window | Draw Mode swipe on take lanes, one commit on release; click on a lane fills a main selection (B3) | 4, picture | CT-04 |
| 9 | window | One-click whole pass (choice C); Ctrl+Up/Down (B2) | 4, picture | CT-04 |
| 10 | window | Audition by the speaker button and T, header click selects (choice E) | picture | CT-01 |
| 11 | window | Source highlights and dragging a highlight's edge to move a split (Live 21.7; CT-04; after day one) | 3, 4, picture | CT-04 |

Pieces 2, 5 and 6 can start at once beside 1. Piece 11 is Live's but not in ADR-0269 d4's day-one
list; it is placed last.

---

## 5. What a picture of the lanes must settle

The take-lanes sheet of 19 November is agreed (ADR-0247 d1; `collab/window/design/proposals/
take-lanes-comping.png` and `.html`). It shows the main lane, lanes named "Take N", the speaker, the
highlighted spans and the Status Bar hints. What it does not show, and a picture must settle:

1. The Draw Mode swipe while it is under way: how the range being swiped is shown on the take lane and
   on the main lane before release.
2. The one-click whole pass (choice C): what the pointer and the take look like when a click will take
   the whole pass.
3. The 4 ms edge fades on main-lane pieces: drawn or not at normal zoom, and how they look when zoomed in.
4. The main lane while a lane is auditioned (Live greys it, read in the readings): how grey.
5. A selected lane header against an auditioned one (if choice E separates them).
6. A recording in progress into new lanes: where the new pass's live waveform appears, and when the new
   lane row appears (at each wrap, or at stop).
7. The names: lane names ("Lane", "Take 3", or a number) and how a main-lane piece's take name is cut
   when the piece is short.
8. MIDI take lanes: notes drawn in a 40 px lane.
9. Many lanes: the lane height, Live's resize (Alt + plus/minus, read in the manual 21.2), and scrolling
   when a track's lanes are taller than the window.
10. An empty lane, a muted lane (ADI has `lane.setMute`; the manual extract names no lane mute), and a
    lane on a frozen track.
11. The lane header's context menu (Live: Duplicate, Delete, Delete All Take Lanes, Delete All Unused
    Take Lanes, Rename, Insert Take Lane, read in the manual 21.2).
12. Take lanes hidden in Automation Mode, and what Show Take Lanes does then (Live leaves Automation
    Mode, read in the manual 21.1).

---

## For the director

**A. Fades at the edges of a comp.** On 19 November you said no crossfades at comp seams, "as live". On
28 November you said every comp edge gets a short fade. Live makes a 4-millisecond fade at every clip
edge when its "Create Fades on Clip Edges" setting is on.
- a) Every edge a comp makes gets a 4 ms fade, always, even though imports stay unfaded. Longer
  crossfades stay a separate command, off. **Recommended**: it is your newest word and it stops clicks.
  Cost: small engine work. A comp no longer cancels exactly against its takes at its edges.
- b) No fades by default, as 19 November. Cost: none; clicks at seams stay possible.

**B. What "saved, not in Undo" means.**
- a) Building the comp is undoable, one step per change, as Live. Which lane you hear and which tracks
  show their lanes are saved with the song and are not undoable. **Recommended**: it is Live's and
  ADI's today. Cost: small (saving two settings per track).
- b) Comp changes outside Undo too. Cost: unlike Live; a mistaken swipe could not be undone.

**C. "One click makes a whole pass the take".** Live has no single click for it: you select the take
and press Enter, or press Ctrl+Down to swap to the next take.
- a) In Draw Mode, a click on a take without dragging takes the whole take; Live's ways stay too.
  **Recommended**: one click, no new button. Cost: small; a reading of Live's Draw Mode click first.
- b) Only Live's ways (click, then Enter; Ctrl+Up/Down). Cost: none; two actions.

**D. MIDI.** "As today" means loop recording refuses when a MIDI track is armed. The engine part for
MIDI passes is built but nothing uses it.
- a) Leave it refused for day one. **Recommended**: your word; audio first. Cost: none.
- b) Wire MIDI loop passes into take lanes now, as Live. Cost: window work and the Overdub readings.

**E. Hearing a lane.** Today a click anywhere on a lane's header switches its audition. Live has a
speaker button for that, and a header click selects the lane.
- a) As Live: the speaker button and T. **Recommended**. Cost: a small window change and its test.
- b) Keep the whole header as the switch. Cost: none; unlike Live.

## Open questions

1. Live's order of recorded passes among the lanes (pass 1 on top, or the newest on top). Not in the
   manual extract or the readings.
2. What Live does with audition when material is copied to the main lane (ADI turns audition off).
3. The names Live gives a recorded take lane and its clip, so ADI's passes can be named the same way.
4. Whether Live's Draw Mode swipe snaps to the grid, and what a swipe over a gap in a take does to the
   main lane (CT-04's M6-A6H-030).
5. What Live exports while a lane is auditioned.
6. Whether "Create Fades on Clip Edges" is on in a fresh Live 12 install (PLAN's AWAITING row 14); it
   decides whether choice A(a) is Live's own default or an ADI addition.
7. Whether the passes of a loop recording on the main lane (pass 4 over the head of pass 3) count as
   "comp edges" for B5. My inference: yes, but nobody has ruled it.
8. Whether `session.cpp:2158` lets a gesture on a take-lane MIDI clip reach playback (fault 4); a test
   should settle it.
9. The chain's loop fix: its slot check was pending in the log I read; the result is not in the
   repository.
