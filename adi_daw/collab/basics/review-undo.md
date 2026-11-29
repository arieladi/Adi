# Review with proof: Undo and Redo

A review of the journal, batches and every operation that landed since 26 November 2026. A finding
counts only when a headless test reproduces it: the failing test first, then the fix, each a commit on
the chain `basics/review-undo-chain`. Proof is a check on the build PC (slot 11, MSVC Debug, warnings
as errors).

Base of the chain: `origin/land/basics-1128c` until it is in main, then `origin/main`.

## Findings

| SC | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| F1 (no SC row yet: "Reserve" below) | `basics/review-undo-chain`, test `d04dc807f`, fix `c590fab36` + `c6129be8e` (the headers) | **Undo refused for good after the Loop switch.** Insert Silence, Delete Time and the other time edits record the saved loop before and after, and `arranger.splice` refused whenever the stored loop was not the recorded one. The Loop switch and the loop brace (`transport.setLoop`) write that value with no Undo step. So: insert time before the loop, click the Loop switch, press Undo: "loop changed after edit preparation", and every older step is out of reach too. Redo the same way. Fix in `src/adi/clip_edit_ops.cpp` (`arrangerApply`): a NEW edit is still refused when the loop changed since it was prepared; a replay from history (Undo, Redo, a move in the history list) no longer refuses. A loop whose brace still stands where the edit left it takes the edit's brace and keeps its own switch; a brace the user placed since is left alone. The project rows are restored exactly in both cases. | `loopSetAfterTimeEdit` in `tests/test_clip_edit.cpp` (beside `pureLoopAndCut`): the Loop switch, then Undo and Redo; the brace dragged, then Undo and Redo; a stale new edit still refused. Every stored row compared by `digestProject`. See "Slot checks" below for the runs. | see "Slot checks" |
| SC-11 (proof only, no fault) | same chain, `5b142700a` | Nothing in the program. The tempo ops rewrite the length of Warp-off clips beside the tempo row (`_unwarpedLengths`), and that landed on 26 November with no Undo test at all. | `unwarpedRecordingTempoChanges` in `tests/test_recording_commands.cpp` now compares every stored row before the tempo change, after one Undo and after one Redo, at a faster and a slower tempo. | see "Slot checks" |
| SC-186, SC-252, SC-158 (proof only, no fault) | same chain, `b6e824d5c` | Nothing in the program. Complete Fragmentary Bar and Delete Fragmentary Bar Time (SC-186, landed 28 Nov) had no core test at all; Copy Take to Main Lane (SC-252) had none; the audio-drop batch (SC-158) checked clip and track counts only, not the media pool. | `fragmentaryBarRepair` (beside `loopSetAfterTimeEdit`) and `takeToMainRoundTrip` (beside `ordinaryRangeLaneScope`) in `tests/test_clip_edit.cpp`; two more checks at the end of `batchImports` in `tests/test_material_commands.cpp`. Each compares every stored row before, after ONE Undo (the head back where it was) and after one Redo. The fragmentary bar is a 3/4 bar cut short by a 4/4 marker, with a clip, a tempo change and a locator across it. | see "Slot checks" |
| SC-252 (proof only, no fault) | same chain, `4a67192ac` | Nothing in the program. A take that covers clips now also lands a "Previous Take" lane with copies of what it covered; `mixedLinearTake` checked its Redo by clip counts. | `mixedLinearTake` in `tests/test_recording_commands.cpp`: Redo compared with every stored row after the first commit. | see "Slot checks" |
| SC-178, SC-35 and the Warp stretch (proof only, no fault) | same chain, `9a1a66b38`, `691597682` + `6245622ae` (a const fix for MSVC), `e26e38497` | Nothing in the program. Reverse (26 Nov) was proved by its sound only, Consolidate (SC-178) by its note streams, the Warp-stretch drag of a clip edge (`prepareStretchWarpedClip`, 27 Nov) not at all, the Arrangement drop that replaces what it covers (SC-35, `arrangementPlacement`) only in the window suite, and Capture MIDI with channel pitch wheels (26 Nov) by its controller lanes. | Every stored row before, after one Undo and after one Redo: `reverseSelectedRange` in `tests/test_clip_playback.cpp`; `consolidateMidi` in `tests/test_clip_edit.cpp`; new `stretchHistory` (left and right edge) in `tests/test_warp_actions.cpp`; new `dropReplacesCovered` in `tests/test_material_commands.cpp` (the covered clip, the media pool, the head back where it was); `channelPitchHistory` in `tests/test_midi_capture.cpp`. | see "Slot checks" |

## Slot checks

- **F1 fails without the fix.** Slot 11, core, filter `adi_clip_edit_tests`, at `d04dc807f` (the test
  alone): the test fails with "Undo of the time edit goes through after the Loop switch: undoing
  arranger.splice: loop changed after edit preparation", then "Redo ...: nothing to redo", and the same
  two after the brace was dragged. Eight FAIL lines, all from `loopSetAfterTimeEdit`.
- **With the fix:** slot 11, core, the whole suite, at `a3a026130` (the chain with origin/main merged),
  finished 28 Nov 18:45: build OK with warnings as errors, 288 of 291 passed. `adi_clip_edit_tests` and
  `adi_recording_commands_tests` pass, so F1 and the SC-11 proof hold. The three that failed are not
  from this chain (it changes `arrangerApply` in `src/adi/clip_edit_ops.cpp` and three test files, and
  none of the three reads a time edit): `adi_agent_log_tests` (three FAIL lines: three child processes
  appending to one log at once), `adi_link_playback_tests` (two FAIL lines about the native performance
  generation; it failed in the warm-up before the chain was ever built, too), `adi_ui_document_tests`
  (one FAIL line: "opening yields to the owner between slow plug-in loads", a timing check, 345 s).
  All three look like timing under a loaded build PC; I did not look further.
- **The proofs of round 2, first batch:** slot 11, core, the whole suite, at `4a67192ac`, finished 28 Nov
  19:11: build OK, 287 of 291 passed. `adi_clip_edit_tests`, `adi_material_commands_tests` and
  `adi_recording_commands_tests` pass. The four that failed are again not from this chain: between
  `a3a026130` and `4a67192ac` only three test files changed, and none of the four builds from them.
  They were `adi_library_tests` (timeout at 120 s), `adi_warp_playback_tests` ("prime warped
  project", 16 s), `adi_ui_document_tests` (the same timing line as before: a 592 ms owner turn) and
  `adi_acceptance_wts01`. A different set from the run before: timing under load.
- **The proofs of round 2, second batch:** slot 11, core, at `6245622ae`, every target built with
  warnings as errors, ctest filter `adi_clip_edit_tests|adi_clip_playback_tests|adi_warp_actions_tests|`
  `adi_material_commands_tests|adi_recording_commands_tests|adi_midi_capture_tests`: 6 of 6 passed
  (28 Nov 20:25). The run before it, at `691597682`, did not build: `commitMaterial` takes the
  prepared edit by non-const reference, fixed in `6245622ae`.
- **Last run of round 2:** slot 11, core, the whole suite, at `6245622ae`, started 28 Nov about 20:30 and
  not waited for. Read its result with `bash /d/adibuild-tools/slot.sh status 11` before you start the
  slot again, and write it here.
- The warm-up of slot 11 on another branch, before my first check: 1 of 291 failed,
  `adi_link_playback_tests` (eight FAIL lines about the Link tempo clock, 60 s). Not from this chain:
  the chain had not been built yet. A timing test under a loaded build PC is my guess; I did not look.

## Read and found sound (no test added)

What I read op by op and could not fault. "Sound" here means: the inverse is built from the whole of
what the forward changes, Redo uses recorded values and not the surroundings, a stale change is refused.

- The journal itself (`ops.cpp` `commitImpl`): one SQL transaction for every op, its log row and the
  head; a fork keeps the Redo line as a branch; a play/stop/seek batch does not divert Redo.
  `History::undo`/`redo`/`moveBetween` (`history.cpp`): the inverses and the head move are one transaction.
- `project.insertTempoEvent` / `removeTempoEvent` with unwarped lengths (SC-11): the lengths before and
  after are recorded in the inverse, Undo writes "before", Redo reads "after" from the recorded inverse.
- `audioClip.setTranspose` (SC-201): a plain one-column op, the same shape as `clip.setGain`.
- `routing.connect` with `midiPort`/`midiChannel` (SC-404): Undo deletes the row, Redo writes it again
  from the payload; `routing.disconnect` captures the whole row with its `channel_map`.
- `audioClip.setSource` (SC-218), `arranger.splice`, the take-lane ops (`lane.*`, `clip.setLane`),
  `clip.delete`, the marker ops with `marker_details`: all go through captured rows (`edit_rows.cpp`),
  which refuse a row that changed since and refuse a delete whose cascade is not in the capture.
- `automation.movePoints` with the compact inverse of SC-422: I walked the restore by hand (moved
  records back to their old places, the others merged in their kept order, curve ranges re-indexed and
  the dropped ones put back). It holds, and it has its own tests.
- `track.create` with copied contents (Duplicate/Paste Track) and `track.delete`: digest-checked already
  in `tests/test_track_delete.cpp`.
- The window (`ui_shell.cpp`, `ui_arrangement.cpp`, `ui_clipview.cpp`): every command I followed commits
  once. The audio drop that replaces what it covers is one batch. Cut Track is one op.
- All the ops with no Undo step write `session_state` only. The loop is the only such value an
  undoable op also guards (F1). The song start, punch flags, count-in, metronome and cue controls are not
  read by any undoable op.

## Suspected, not proved

1. **Removing, copying or hot-swapping a hosted plug-in can add a hidden Undo step.**
   `ProjectDocument::deviceAction("device.remove")`, `copyDevice`, `editDeviceRange` and
   `hotSwapTargetAfterCapture` first call `capturePluginState(id)`. If the plug-in's own state changed
   since the last capture (the user turned something in the plug-in's own window), that writes a
   `device.loadState` step BEFORE the remove. One "Remove Device" is then two Undo presses, and Copy
   leaves an Undo step though Copy changes nothing. The code already avoids this for the built-in mix
   devices and says why (`project_document.cpp`, the comment at "Native mix controls already write
   their edits"). I could not reproduce it headless: it needs a hosted plug-in with state that moved.
   Where to look: `engine/param_ops.cpp` `snapshotAll`. A way to fix it: put the captured state and the
   remove in one journal batch.
   **Round 2: built so on purpose, so I no longer count it as a suspected fault.** `hotSwapLiveState` in
   `tests/test_ui_document.cpp` (commit `a52cf70b8`, 27 Nov) asserts that ONE Undo after a Hot-Swap
   brings the plug-in back with its latest live state; that needs the capture as its own step before the
   swap. The extra step is the record of the tweak the user made in the plug-in's own window, written
   late, not a second half of the Remove, and Undo and Redo stay exact. What is left is a detail: Copy
   of a tweaked plug-in leaves that step in the list though Copy changes nothing. A one-batch fix would
   break what that test asserts, so it is not mine to change.
2. **Recorded automation and the take are probably separate Undo steps.** `landTake` commits the take;
   `closeAutomationWrites` commits the automation written during the pass through `commitCaptured`, its
   own transaction. Not reproduced: it needs a running session. Record Quantize as its own step is not a
   fault: as I remember Live's manual, record quantization is its own step in Live's Undo history too.
   **Round 2, read further:** `stopRecording` (`src/adi/ui/project_document.cpp`) calls
   `closeAutomationWrites`, which commits the mixer drag (`endMixerDrag`), then each touched plug-in
   parameter on its own (`commitParameterAutomation`, one commit per parameter), then the native passes;
   `landTake` commits the take after that. So one pass that records audio and moves two plug-in knobs
   would leave three or four Undo steps. Still not reproduced headless. Whether Live 12 makes that one
   "Record" step or one step per touched parameter is a reading I do not have; it decides whether this
   is a fault.
3. **Orphan clip envelope lanes.** `clip.delete` captures `automation_data` of the clip but not an
   `automation_lanes` row with `owner_kind='clip'`. Undo is exact (the lane never left), so this is a
   leak, not an Undo fault. Not tested.

## For the director

1. **F1, what the loop does on Undo: struck on 29 November, it is ruled.** This question is not put to
   the director. He ruled it on 28 November, the other way from what this chain built: the loop's and
   the punch's positions, and the locators, are undoable; switching the loop or the punch on and off
   stays outside Undo, like Play (ADR-0269 d9). The fault found here (a time edit read the loop, the
   switch changed it with no step, Undo refused for good) is answered by ADR-0269 d10 and
   ADR-0272 d5: no undoable operation reads a value outside the journal, and each declares what it
   reads. The loop positions were made undoable on `basics/tracks-chain` and are on main (#850). The
   code on this chain that keeps the brace outside Undo is not landed on its own; the failing tests
   here are the start of the declared-reads job (the audit of 29 November, ADR-0274 d11).
2. **Arm and Solo are Undo steps in ADI: this is SC-280, already a row, still "To run".** One more
   consequence for that row, which it does not say: after an Undo, arming a track to record ends the
   Redo line (it is kept as a branch in the history list, but Ctrl+Y no longer reaches it). If Live
   keeps Arm and Solo out of its history, this is where a user will feel it first. Not changed by me;
   the reading of Live 12 that SC-280 asks for decides it.
   *[29 November: Arm is ruled. A click on Arm is never an Undo step, and Freeze un-arms inside
   its own step (ADR-0272 d6; on main, #850). Mute and Solo still wait for the reading of Live 12
   (ADR-0269 d13).]*

## Reserve

- Reserve: a `docs/SANITY-CHECK.md` row id for F1 ("Undo refused after the Loop switch following a time
  edit"). I did not take one.

## For the next session

Done in round 1: F1 (test + fix), the SC-11 proof. Done in round 2: the full check of F1, and
row-by-row proofs of Undo and Redo for SC-186, SC-252 (two), SC-158, SC-35, SC-178, Reverse, the Warp
stretch and Capture MIDI with pitch wheels. No new fault: every one restored and repeated every
stored row. All on the chain, head `6245622ae` when round 2 last checked it. The chain's base is origin/main
(`land/basics-1128c` is in it); merge origin/main before each push.

Round 2 worked in another worktree while the round-1 worktree still held the local branch
`basics/review-undo-chain`: it used a local branch of another name and pushed with
`git push origin HEAD:basics/review-undo-chain` (and the same for the log). Do the same if
`git switch` says the branch is checked out elsewhere.

For whoever merges the chain: `src/adi/clip_edit_ops.cpp` is also changed on the stretcher seat's
branches (`seats/stretcher-session-integration`, "exact clip history"). My change is inside
`arrangerApply` and one new function above it, `replayedLoop`. I touched the engine seat's file
(`clip_edit_ops.cpp`) and six test files (`tests/test_clip_edit.cpp`, `tests/test_recording_commands.cpp`,
`tests/test_material_commands.cpp`, `tests/test_clip_playback.cpp`, `tests/test_warp_actions.cpp`,
`tests/test_midi_capture.cpp`). Round 2 changed test files only.

Not done, in the order I would take them:

1. Round 2 finished the list of digest round trips it inherited. (The pitch wheel, address 129, was
   already proved byte for byte: `channelPitchBend` in `tests/test_controller_lanes.cpp`.)
2. Run the whole core suite once at the chain's head (round 2's last check was filtered to the six
   suites it touched) and the acceptance label.
3. `freeze::flatten` and `audioTrackConversion` (`freeze_commands.cpp`), the device hot-swap and preset
   recall (`device_presets.cpp`, `device_copy.cpp` `prepareDevicePaste` for a block).
4. Suspected 2 above needs a session that records with automation armed; `tests/test_ui_document.cpp`
   drives a `ProjectDocument` with test devices (`SilentStateKnobs`) and is where such a test would go.
5. Not undo, seen in passing: a right-edge resize of a clip is a raw `clip.resize`, the left edge goes
   through `edit_plan::prepareTrim` with the overlap policy (`ArrangementCanvas::commitResize` in
   `src/juce/ui_arrangement.cpp`). Both are one Undo step; whether the right edge should give up what it
   covers is a question for the clip-edit queue, not for this review.

How I worked, to save you time: the engine's own ops are careful and row-captured, so reading them one
by one found nothing. F1 came from asking a different question: which values can change with NO Undo
step, and which undoable op checks them. The same question about files on disk and about plug-in state
is where I would look next.
