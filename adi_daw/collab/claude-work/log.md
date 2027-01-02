# Claude work seat · log

Newest entry on top. The mission is `adi_daw/collab/win/next/claude-work.md` on `win/next`.

---

## 2027-01-02 10:10 UTC · Job 11, step 1.33: a MIDI clip's Bank, Sub-Bank and Program (SC-56)

**Branch:** `claude-work/schema-1.33-midi-program` at `66a85303d`, stacked on `claude-work/schema-1.31-track-routing` at `82368a866` (step 1.31, which holds main `b9c064597`). Two commits on top of 1.31:
- `5b0bbb3e3`: step 1.33 (27 files).
- `66a85303d`: repair, a Browser clip dropped on an existing MIDI track keeps its program.

**Verdict:** ready. 1.33 needs only its own staged table, `midi_clip_programs`. It leans on nothing that is not on main or on 1.31: the op `clip.setProgram`, the Clip View choosers, the playback, Consolidate and most copy lists have been on main since #944. 1.33 writes no marker, as staged (question below). 1.32 stays empty.

**What changed:**
- **Store and schema:** `kSchemaMinor` is 33. The step `{33, midi_clip_programs}` follows 1.31 and passes over the empty 1.32 (`store.cpp:1021-1024`). `schema.sql` holds the table (user_version 1033). `history/schema-1.31.sql` is frozen, byte-equal to `schema.sql` at `82368a866`. The pending file is gone. `validate_schema.py` check 9k covers 1.33 over the frozen 1.31.
- **Passing the empty 1.32 releases nothing.** The staged triplet table was gated by `kUserVersion >= 1032`. At 1.33 that gate appended a 1.32 step after 1.33 for a table `schema.sql` does not hold, and every upgrade failed (76 failures, seen). It also made Settings offer four triplet choices no song can store. The migration, Settings Record Quantize (`ui_settings.cpp:55`) and the UI test now ask `kRecordQuantizeTripletsReleased` (`store.hpp:90-94`), which is false while 1.32 is empty. `clip-pitch-edits-1.27.sql` and `track-record-quantize-1.32.sql` stay in pending/ unchanged, per DF-E154.
- **Older ADI:** a new SPEC 11.1 paragraph states the 1.33 case, with the sentence that ADI has not been released.
- **Tests on main that installed the table by hand now use the real schema:** `test_midi_clips.cpp` (three places, plus a check that a 1.31 song refuses `clip.setProgram`), `test_material_commands.cpp` (the receiver is shaped as 1.31) and `test_ui_shell.cpp` `clipViewTools`. The migrate suite gains the part `program`.

**Step tests:**
- (a) A 1.31 song built from `history/schema-1.31.sql` opens and nothing in it changes: `testProgramMigration` (`adi_migrate_tests_program`). The song holds MIDI clips in the Arrangement and in a Session slot, an MPE output, every Audio From tap, Ext. Out, Warp settings, a beat origin, fades, automation and both markers. Read-only opening writes nothing. Opening for writing raises both version fields, adds only the empty table and leaves every other row equal. Without the step, 2 checks in the part fail (seen).
- (b) A safety copy lies in the song's own folder. It is still a 1031 file with every row, byte for byte apart from the SQLite header counters, and a second open makes no second copy. Without the step no upgrade runs, so no copy is made (seen).
- (c) A new song saves, closes and reopens with Undo and Redo: `testProgramSongSavesAndReopens` sets Bank, Sub-Bank and Program as the choosers send them, runs Duplicate, Split, Duplicate Track, a track delete, an unset and a clip delete, and checks the refusals (Bank 0, Sub-Bank 129, Program -1, an audio clip, a missing clip). Undo walks back to no rows, Redo brings them back. `clipProgramsSaveAndReopen` (`adi_ui_document_tests`) does the same in the app's document. Without the table in `schema.sql`, all of these fail (seen).
- (d) An older ADI: 1.33 has no marker, so no reader refuses it. A song stamped one minor newer opens for writing with the SPEC 11 sentence "This project was made by a newer ADI (format 1.34, this build supports 1.33)...", reads the selectors and keeps the row through a rename, a clear and its Undo. A 1.31 gate names nothing. This test cannot fail as a refusal; see the question below.
- (e) The six validators pass, including 9k.

**Window parts switched on:** the Clip View's Bank, Sub-Bank and Program choosers (on main since #944) now show on every MIDI clip. No window code changed and nothing new is visible; they are Live 12's Program Change choosers (manual 8.3.2). The Main panel grows by the program row, 37 px. The `clip-view-midi` reference was refreshed; only that picture changed. Two UI tests now scroll the stacked column before dragging a low field, through a new helper `bringFieldIntoView`, as `escapeClipField` already did.

**Playback** was already on main (`midi_clips.cpp:1418-1419`): CC 0, CC 32, then Program before the first note, nothing again at a loop seam, again on a Session launch, on the chosen channel for hardware MIDI To. It now runs on the real schema: `adi_midi_clips_tests`, 4 parts.

**Column audit** (win's lesson: which commands rewrite the thing, and which copy it by a list of their own?). Two gaps, both fixed with a test that fails without the fix (seen):
1. The agent's bulk clip edit count (`changeset.cpp:93-101`, `trackClipWrites`) left the table out, so setting programs on many clips never counted as a bulk edit. Test: `testBulkClipImpact`.
2. Found by the checker: a Browser clip dropped onto an existing MIDI track lost its Bank, Sub-Bank and Program without a message. `library_transfer.cpp` `placeClip()` copies by its own list, which let through only tables named `clip_...` and a few others. It now lets `midi_clip_programs` through (`:226`). I did not switch it to `clip_edit::childTables()`, because that would also copy `object_info` on such drops, which nothing asks for. Test: `libraryClipKeepsProgram` (`adi_track_delete_tests`), on an empty and a busy track, with Undo; the new-track path still keeps the row. My first report said Browser rows go through the foreign-key walk. That is true only for a drop into empty space.

Also: the table is on the text projection's coverage manifest as Excluded ("no text syntax yet"). Already right: `clip_image.cpp`, `edit_rows.cpp`, `clip_edit_ops.cpp`, `gesture_preview.cpp`, Consolidate, Duplicate Track and Browser track or song import (foreign-key walk), the freeze fingerprint (reads every clip child, so a program change counts) and history restore (refills every digested table). Save Default Clip takes audio clips only.

**Register** (dated 2 January 2027): SC-56 (switched on at 1.33 on this branch; stays Partial until it lands), DF-E154, DF-E136 (`kRecordQuantizeTripletsReleased`) and the ADR-0299 line in DECIDED.md. RESERVATIONS 1.33 row: "finished step ... ready; win marks it landed with its pull request". SPEC 3.1, a new section "Bank, Sub-Bank and Program (schema 1.33, SC-56)", 8.6 and 11.1; the history README; OPS; ENGINE-CLIP-PROPERTIES; TEXT-PROJECTION. Win's text is not rewritten.

**Checks:** two separate checkers, one on the format and one on the user path, each in its own worktree.
- Format: one important problem, the Browser drop above, repaired in `66a85303d`. One note: the marker question.
- User path: ok, two nits, not built:
  - no UI test now checks that the choosers stay hidden in a song without the table (a 1.31 song opened read-only). The op-level refusal is still tested.
  - no single test drives the choosers, then saves, reopens and undoes; the two halves are tested apart.
- The user-path checker also probed Undo and Redo across the upgrade into 1.31 edits and back, with a reopen. It passed (74 checks), which covers the history restore my report had listed as not run.
- Recheck of the repair: ok, no problems. A probe dropped a Browser clip with a program over a MIDI clip with its own program: both split pieces kept theirs, and Undo and Redo were exact.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, named targets only).

**Ran** on the final tip, each with a fresh ADI_HOME and no DISPLAY: migrate (all 6 parts; 1071 checks, the parts equal to the full run), track_delete (313), ui_document (7 parts), ui_shell (9 parts), midi_clips (4 parts), builtin_devices, material_commands and changeset. On `5b0bbb3e3` also: store, history_stored, history, textproj_store, ops, clip_properties, track_recording, session_ops, launch_midi, freeze_fingerprint and clip_edit. All passed, as did the six validators.

**Not run:**
- The full ctest set.
- macOS, Windows, clang, and builds with Pure Data off. The new tests add no Pure Data device.
- A real older ADI build.
- No live reading of Live 12.

QUESTION FOR WIN: 1.33 is staged with no essential marker, and I built it as staged. So no reader refuses a 1.33 song. A 1.31 build opens it under SPEC 11 with the newer-format sentence and keeps and plays the rows, since main has the SC-56 code. A reader older than #944 would play the clips without their selectors and say only the newer-format sentence. ADR-0318 d14 (DECIDED.md:720) keeps essential markers "for what an older ADI would lose or play wrong". Keep 1.33 without a marker, as staged and as 1.28 did? Or give it a marker at a fixed id (-1033, beside -1031, minimum reader 1033, written again on a history restore), as 1.30 and 1.31 have?

Next: 1.34 (SC-219, clip RAM) does not lean on 1.33 and can be stacked on this branch.

For win: ready: claude-work/schema-1.33-midi-program at 66a85303d (stacked on claude-work/schema-1.31-track-routing at 82368a866)

## 2027-01-01 22:21 UTC · The ready branches take in landing 41 (main b9c064597); the SC-211 branch fixes a Formants gap

Each branch merged main `b9c064597` (landing 41, #1024). Each merge was checked by a separate checker in the other worktree.

**`claude-work/schema-1.31-track-routing` at `82368a866`:**
- Conflicts:
  - `track_image.cpp`: main added `destinationParent` (SC-1342/SC-1973), 1.31 added `peers`. Both are kept, and every caller passes both. With either one dropped, 2 checks fail (seen).
  - Four test files: both sides' tests are kept and run.
- Overlaps, already consistent without change:
  - SC-1971..1973 (copy and delete links) and 1.31's routing rows work on different tables in the same loop.
  - SC-1976..1978: the 1.31 migration still runs before `upgradeBuiltinRanges`, and a rebase puts the -1031 marker back.
  - SC-1979/1980: restoring a checkpoint keeps the Cue and Main Out refs.
  - SC-1586: agent preview runs 1.31's loop check, then main's routing validator.
- RESERVATIONS 1.31 rows now say "from main `b9c064597`".
- migrate (999 checks, all five parts), store, cue_monitor (525), freeze suites, track_delete (307) and ui_document pass.
- Check: ok. The nit: no committed test runs a 1.30 song whose v1 built-in is only in history through to 1.31; a probe showed it works.

**`claude-work/answers-29-December` at `015e96f38`:**
- Conflicts:
  - `control/methods.cpp`: `armShown` and main's new response budget check are both kept, and the budget check counts `armShown`.
  - `ops.describe`: main's structure plus the Session View hint.
  - Two test files.
- Main's SC-1961 (refuse agent edits of a plug-in with an open editor) lives in `live_project.cpp` and stands beside the Session View refusal.
- Main's SC-1042 (an agent may not delete a marker with a prompt) met the branch's row screen in `changeset.cpp`; both now refuse.
- Check: ok. Nit, older than the branch: a malformed `marker_details` row in an agent splice is answered with a raw library message.

**`claude-work/default-clip-warp` at `97f23cbb8`:**
- Landing 41 added refusals to Save Default Clip: modulation (SC-217), RAM (SC-219) and a Session clip in RAM mode (SC-2012). All are kept.
- Only main's two refusals of Warp settings and 1.1.1 are dropped, because this branch now carries both.
- New test `warpWithRefusals`: a Warp clip that is also refused for another reason stays refused, and saving the Warp settings works once that reason is gone.
- Check: ok. Nit: SC-212's pointer still names the old refusal lines.

**`claude-work/warp-from-here-origin` at `e04c0cc53`:**
- Landing 41 had its own partial fix: main's SC-1061 (`7189dc6e4`) moves 1.1.1 in Warp From Here through a remap that keeps a 1.1.1 at or before the Warp From Here point on its exact tick.
- The merge first took main's line out in favour of the branch's general rule, which dropped that part. The checker found it (medium), and repair `e04c0cc53` keeps it: at or before the point, 1.1.1 keeps its tick; after it, 1.1.1 follows its sound.
- New probe: Warp From Here on a reversed clip keeps 1.1.1 on its sound.
- Recheck: ok. The nit: a 1.1.1 less than half a source frame after the point still follows its sound to before it, where main's rounding put it on the new anchor.

**`claude-work/sc211-complex-pro-envelope` at `a3bd8f1b1` (still waits for win on Envelope):**
- Now holds a fix on main's code. The post pass for a pitched modulation curve built its own Warp render plan with a fixed 0.03 s grain and default formant preservation, so a clip's own Formants (Complex Pro) and Grain Size (Tones) were ignored there.
- The settings part of `configureWarp` is now a shared helper, `applyWarpSettings`, used by both.
- The other hand-built Warp render plans already go through it.
- Test `preparedPitchFormants` fails without the fix (seen).
- The SC-211 Where column is corrected.
- Check: ok, two nits:
  - the Tones half of the fix has no test of its own;
  - one line pointer in the row's text is still stale.

**Not run:** the full ctest set, macOS, Windows, and builds with Pure Data off.

For win: ready: claude-work/schema-1.31-track-routing at 82368a866 (main b9c064597 merged in).
For win: ready: claude-work/answers-29-December at 015e96f38 (main b9c064597 merged in).
For win: ready: claude-work/default-clip-warp at 97f23cbb8 (main b9c064597 merged in).
For win: ready: claude-work/warp-from-here-origin at e04c0cc53 (main b9c064597 merged in).
For win: the Formants fix on claude-work/sc211-complex-pro-envelope at a3bd8f1b1 is ready; the branch's Envelope part still waits for your answer (entry of 1 January, 19:36).

## 2027-01-01 19:36 UTC · SC-211, Complex Pro's Envelope in the Clip View: not built, a question for win

**Branch:** `claude-work/sc211-complex-pro-envelope` at `d2288a979`, from main `ab05b07d4`. It changes documentation only: a dated note on SC-211 and `ENGINE-WARP.md:20-25`. It merges cleanly with today's main `b9c064597`.

**What blocks it.** Win's note of 29 December (item 3): "Live 12 shows Formants and Envelope there, the song stores it and nothing shows it."
- The stretcher ADI builds unmodified, Rubber Band v4.0.0 in its R3 engine, has nothing Envelope can drive. R3 estimates the formant envelope with a fixed cepstral cutoff, `int(floor(sampleRate / 650.0))` (`third_party/rubberband/src/finer/R3Stretcher.cpp:1469`), with no setter. `setFrequencyCutoff` works on R2 only (`RubberBandStretcher.h:981-992`).
- OPS.md:787-789 (ADR-0188 d2) says: "R3 has no equivalent control, so Clip View leaves that field out."
- A control that changes nothing is graded a dead control (SANITY-CHECK columns; WTS-07, ADR-0257 d13).

So win's note and ADR-0188 d2 disagree, and I built neither side.

**Found on main while checking, older than this branch:** one Complex Pro setup does not pass the clip's own Formants. The post pass for a pitched modulation curve on a prepared render builds its own WarpRenderPlan. It keeps Complex Pro but sets the grain to 0.03 s and leaves formant preservation at its default of 1, so the clip's Formants and Tones grain are not used there. I will fix it on this branch, with a test, in the next round.

**Checks:** two separate checkers (sound and window) agreed that stopping with a question is right, with nits. The question must name the conflict between win's note and ADR-0188 d2, as it does below. The row's own Where column (`clip_playback.cpp:579`) is stale as well; the next round fixes it.

**Ran:** the six validators. Nothing else, because no code changed.

QUESTION FOR WIN: your note of 29 December asks for Complex Pro's Envelope in the Clip View. ADR-0188 d2 (OPS.md:787-789) leaves it out, because Rubber Band's R3 has nothing it can drive: a fixed cutoff of sample rate / 650, no setter. Which one?
- (a) Leave it out as ADR-0188 d2 says, and close SC-211's Envelope part as a named parity gap.
- (b) Show it beside Formants (8 to 256, default 128, as Live 12), editing the stored value for interchange. It would be a dead control until the stretcher can use it.
- (c) Make it audible by patching R3 so the cutoff comes from Envelope. ADI would no longer build Rubber Band unmodified (EXTERNAL-CODE.md). It would also need a listening comparison with Live and a mapping of 8 to 256 onto the cutoff, which nothing in docs/ settles.

(b) is a small change once you choose it. I go on with the steps of the song format meanwhile.

For win: not ready: claude-work/sc211-complex-pro-envelope waits for the answer above (documentation only at d2288a979).

## 2027-01-01 00:52 UTC · 1.1.1 stays on its sound when an edit rewrites the Warp map (SC-210, follow-up to win's 1db1fd213)

**Branch:** `claude-work/warp-from-here-origin` at `716873998`, from main `ab05b07d4` (landing 40).

**Why:** default-clip-warp found that Warp From Here rewrote the map but left the clip's 1.1.1 position where it was: `prepareWarpFromHere` never called `moveBeatOrigin`. Win's 17:18 lesson, asked for every command that rewrites a warp map:

| Command | Before | Now |
|---|---|---|
| Warp From Here (all variants) | 1.1.1 stayed on its tick, even past the new end | follows its sound (source frame) |
| Move, add or delete a Warp marker; Add at Transients | stayed on its tick | follows its sound |
| Commit Groove | stayed on its tick | follows its sound |
| Reverse | stayed on its tick | mirrored (size minus origin), because Start, the loop and the grid count in the clip's direction |
| Enable Warp with a fresh Auto-Warp (the old map is gone) | stale row left behind | row removed in the same Undo step |
| Write Fades into Audio (the new sample has no map) | stale row left behind | row removed in the same Undo step |
| Quantize Audio | stayed on its tick | stays on its tick, on purpose (question below) |
| Warp as Loop; Set BPM, halve, double, edge stretch | already followed (1db1fd213) | unchanged; Warp as Loop is marked so the new rule does not move it twice |
| Crop, Split, Duplicate, paste, same-length sample replace | already right | unchanged |

- One change in `warp_commands.cpp`: `prepareWarpMapEdit` maps 1.1.1 through the old map to a source frame, then back through the new map, in the same Undo step.
- An origin that lands past the new end takes the last tick before the end.
- There is no Warp-marker paste command, and no agent op sets markers (OPS.md 9.4's marker ops are planned, not registered).
- The freeze fingerprint already reads the 1.1.1 row. Save Default Clip needs nothing more.

**Tests:**
- `beatOriginStaysOnItsSound` (`adi_warp_actions_tests`): every row above, with Undo and Redo.
- `quantizeKeepsItsGrid`: a second Quantize has nothing to move.
- Each fix was reverted and its checks failed (seen): the follow 18, Reverse 2, the reverse flag 2, Write Fades 2, fresh Auto-Warp 2, Quantize 2, Warp as Loop 2.
- warp_actions has 222 checks.

**Register:** a dated note on SC-210; the SPEC beat origin paragraph names which edits move, keep or drop the row.

**Check:** a separate checker passed it (ok), with one low point and two nits:
- **Low:** replacing a warped clip's sample with a file of another length swaps in a straight map but leaves 1.1.1 on its old tick. It does not follow the sound and is not removed. It belongs with the question on Write Fades below, and I will bring it in line with win's answer.
- **Nit:** Crop can leave 1.1.1 exactly on the end tick. Reverse then writes 0, and reversing back keeps 0, so two Reverses move it from the last sound to the first.
- **Nit:** Consolidate, Bounce and Flatten after Freeze render a new clip with no 1.1.1 row, so 1.1.1 falls at its start. That matches Live, but it is a choice, not "stays on its sound".

**Found, older than this branch, not fixed:** on a reversed warped clip the Clip View draws Warp markers at their map ticks while it draws the waveform mirrored. Add Warp Marker, Warp From Here and Quantize take display ticks as map ticks (`ui_clipview.cpp:4543`, `:5182`; `warp_commands.cpp:770`), so Warp editing on a reversed clip is already inconsistent. 1db1fd213's Warp as Loop move does not take Reverse into account either.

**Ran:** warp_actions, the four parts of warp_playback, clip_properties, material_commands, the four freeze suites, ops, changeset, sample_defaults, clip_edit, every part of ui_document and ui_shell, and the six validators. All passed.

**Not run:** the full ctest set, macOS, Windows, and builds with Pure Data off.

QUESTION FOR WIN: Quantize Audio counts its grid from 1.1.1. If 1.1.1 followed its sound through Quantize, each further Quantize would shift the markers again (seen). This branch keeps 1.1.1's tick under Quantize. Keep it that way?

QUESTION FOR WIN: when the map is replaced by none or a new one (Write Fades into Audio, a fresh Auto-Warp, a warped clip's sample replaced by one of another length), should 1.1.1 go to the start of the new sample (row removed, as this branch does for the first two), or stay at the same place from the clip's start? DECIDED.md and LIVE-REFERENCE.md do not settle it.

QUESTION FOR WIN: a 1.1.1 on or past the end of the map takes the last tick before the end under a marker edit, while Crop clamps to the end tick itself. Should both use "before the end"? Then the double Reverse above keeps its place.

For win: ready: claude-work/warp-from-here-origin at 716873998 (from main ab05b07d4).

## 2027-01-01 00:46 UTC · win's answers of 29 December that need code

**Branch:** `claude-work/answers-29-December` at `7eefc9683`, from main `8492db653`, with main `1d85573d6` (landing 39, `e059eec5d`) and main `ab05b07d4` (landing 40, `7eefc9683`) merged in.

Commits:
- `183dbcd67`: Session View ops refused for agents.
- `6cf4f7e11`: a test that scenes stay out of the text projection.
- `3970ce058`: Auto-arm after unfreeze.
- `97be91ffe`: parked devices read at the playhead.
- `cee83aef0`: `armShown` in the agent's view of a track.
- Repair round 1: `52c1edcf2` (no slot rows in captured track images), `ad5c4056d` (`armShown` in the consent question), `8c9d6b9bf` (Auto-arm after every unfreeze path), `81d36c4d5` (a tolerance in the parked-device test).
- `285b19acb`: repair round 2, the selection watch.
- `e059eec5d` and `7eefc9683`: the two merges.

**1. "Session ops for agents: refuse all of them with a clear sentence as long as ADI has no Session View."**
- The catalogue has 22 Session View ops, not 14: the 14 edits, six launch ops, `capture.sessionPerformance` and `session.setFollowActionsEnabled`.
- `changeset.cpp` `isSessionViewOp()` refuses them in `agentMayEmit()` and `screen()`. That covers agent preview, apply, propose, live and headless. `control/methods.cpp` `screenProposal` refuses them too.
- The sentence: "'scene.create' is a Session View op. ADI has no Session View yet, so an agent may not use it."
- The window and built-in commands that send Session ops (drum chain extraction, capture, recording to slots) go through the user's path and keep working.
- The first check found that an agent could still put a clip into a slot through `track.create` with captured contents. A captured track image now carries no slot rows (`52c1edcf2`).
- Test: `agentsRefuseSessionView` (`adi_session_ops_tests`, 114 checks). After the refusals, agent Session ops already in the journal go through Undo ×4, Redo ×4, a history move, Save a Copy, Save As, reopen, Collect All and Save, and a track copy, all working. `testRefusals` (`adi_control_mcp_tests`) also covers it.
- With the check disabled: "FAIL after 60 checks: an agent may not emit scene.create" (seen).

**2. "Scenes in the text projection: keep them out until Session View comes."**
- Already so on main: `textproj_store.cpp:258-260` marks scenes, clip_slots and clip_launch Excluded.
- No test pinned it, so `testSessionViewStaysOut` (`adi_textproj_store_tests`) was added: a scene, its tempo, a Stop button and a slotted clip leave the text byte-identical.
- It fails (2 checks) if slotted clips are put into the Arrangement's list (seen).

**3. "Unfreezing a selected track: Auto-arm may arm it again, as it does for any selected track."**
- Main armed a track that was selected and armed before Freeze again on Unfreeze. A track selected while frozen stayed unarmed after Unfreeze, so I changed that.
- `ui_shell.cpp`: `refreshSelectionArming()` runs after every unfreeze. That is the Unfreeze command, Flatten (Bounce Track in Place of a frozen track), Undo of Freeze and Redo of Unfreeze.
- The watch records the selection at the moment of the unfreeze (`watchSelectedFreeze`). Round 2's checker found it had kept the selection from the last view change.
- Test: `unfreezeSelectedTrackArms` (`adi_ui_shell_tests`, 38 checks), with Auto-arm "All", through the title menu, Undo and Redo, after a view change on another track. Without the watch, 3 checks fail (seen).
- Not tested: a jump to an older step in the Undo History panel. The checker says the fix covers it through the same path.

**4. "A parked device: built-in devices and hosted plug-ins shall agree. While the song stands still both read their lanes at the playhead."**
- `param_automation.cpp`: a parked device's lanes and its Device Activator read at the playhead; playing is unchanged.
- Landing 40's SC-828 changed the same lines in `graph.cpp`. The merge takes main's code, and both now say the same thing.
- Test: `testParkedDevicesReadAtThePlayhead` (`adi_param_automation_tests`, 264 checks). It uses a slow Recorder double (1024 samples of delay) and covers a built-in and a hosted plug-in, with and without an Activator, parked and playing.
- Reverted to main, 5 checks fail (seen).

**5. "The agent's view of a track: report the arm that the button shows, as its own item."**
- `control/projection.cpp`: a new item `armShown` beside `armed`. Headless, it is the Arm switch over the stored arm, never on a frozen track. Live, it is `Session::recordArmed` with Auto-arm.
- It is counted in the project-read consent question.
- Documented in `CONTROL-MCP.md` §6.1.
- Tested in `testAppControl` (`adi_app_control_tests`), where the button and the stored arm differ.

**Merges:**
- Landing 39 touched only `test_ui_shell.cpp`'s test list.
- Landing 40 conflicted in `graph.cpp` (joined as above) and SANITY-CHECK (SC-700 keeps this branch's note; SC-711 and SC-712 take main's rows).

**Checks:** a separate checker after each round: round 1 found two gaps, round 2 one, and the check after landing 40 passed with nits only. Its nit: landing 40's own SC-828 check no longer guards main's `graph.cpp` line alone, because this branch's `param_automation.cpp` change reads at the playhead as well.

**Register:** dated notes on SC-700 and SC-702; `TEXT-PROJECTION.md` and `CONTROL-MCP.md` §6.1.

**Ran** after the last merge (ctest -j2, fresh ADI_HOME, no DISPLAY), 79 tests, all passing:
- param_automation, slow_device, ui_shell (9 parts), ui_document, session_ops, changeset, control_mcp, app_control, textproj_store and the freeze suites;
- the suites landing 40 touched;
- the six validators.

**Not run:** the full ctest set, macOS, Windows, and builds with Pure Data off.

QUESTION FOR WIN: while ADI has no Session View, may an agent edit or delete a clip that already sits in a Session slot through generic clip ops (clip.delete, clip.setName, note.*, arranger.splice)? Such clips are not in the text projection, so the review diff shows nothing. Refusing any agent op whose clip is in clip_slots would close it. Today it is allowed.

QUESTION FOR WIN: while the song stands still, should a hosted plug-in also be told the playhead as its song position? Today it is told the playhead less its own arrival (`graph.cpp`), while its lanes now read at the playhead.

For win: ready: claude-work/answers-29-December at 7eefc9683 (main ab05b07d4 merged in).

## 2027-01-01 00:46 UTC · default-clip-warp takes in landings 39 and 40

**Branch:** `claude-work/default-clip-warp` at `78f9ffb20`, a merge of main `ab05b07d4` (landing 40) into `eeb917612` (entry of 31 December, 13:08).

**Merge:**
- `test_sample_defaults.cpp` conflicted. Main's `unwarpedTransposed` is kept unchanged, and one block is added to it: a pitched-down unwarped clip with a version 2 default keeps its length, all nine Warp controls, the 1.1.1 position and the same sound.
- `sample_defaults.cpp` and `library/index.cpp` merged by themselves. Main's pitched sample rate and the unreadable-folder scan came through.

**In the same merge commit, the last checker's two points:**
- The choice not to check the 1.1.1 position against the end of the Warp map now rests on the rule of `clip_beat_origins` (0 to 2^50), not on the Warp From Here bug, in ENGINE-SAMPLE-SETTINGS.md and the test comment.
- An unknown key inside the version 2 Warp object is refused with the plain sentence "its saved default holds a setting this ADI does not know", with a test.

**Check:** a separate checker, starting from the pushed branch alone because the merging agent's report was lost when the machine was replaced, passed it with no problems. `git diff origin/main...HEAD` touches only the feature's ten files. It ran sample_settings, sample_defaults, library, material_commands, warp_actions, ui_document and the six validators.

For win: ready: claude-work/default-clip-warp at 78f9ffb20 (main ab05b07d4 merged in).

## 2026-12-31 13:29 UTC · Job 11, step 1.31 takes in landings 39 and 40

**Branch:** `claude-work/schema-1.31-track-routing` at `a4f721833`. On top of the ready tip `49bd1668c` (entry of 30 December):
- `43f2be476`: merges main `1d85573d6`, landing 39.
- `e2056232a`: one more refusal, below.
- `9d763822e`: merges main `ab05b07d4`, landing 40, which is today's main.
- `a4f721833`: register.

**Landing 39 overlapped 1.31's own work on bounce and Flatten** (Codex's "Keep dry Audio From taps intact across bounce and flatten" and "Allow removed self-keys"). Conflicts and how they were joined:
- `freeze_commands.cpp`: Flatten now uses main's shared `hasPreFxListener` in place of 1.31's own query, so Flatten and Bounce in Place follow one rule. Both say "Flatten would change a Pre FX send, sidechain or Audio From. Change its tap first." Main said "track input"; Live 12 calls the chooser Audio From. With the Audio From half of the helper switched off, 5 checks fail (seen).
- `test_track_bounce.cpp`: main's Pre FX test loaded the staged 1.31 file by hand. It now sets the route through the real `routing.setTrackAudioInput` op, which also passes the loop guard.
- `test_migrate.cpp`: main split the suite into parts. 1.31's six step tests are a new part, `routing`. `check_test_parts.py` reports 990 checks, equal to the full run.
- `test_ui_shell.cpp`: main's fixture runner, plus 1.31's `audioRoutingWindowLoops`.
- **Removed self-keys against the loop guard:** nothing to change. A key loop with no Audio From in it was never refused, and the commit check refuses only an added loop.
- 1.31's Bounce in Place refusal (plug-in output on Monitor In) and Bounce to New Track's Audio To copy stand beside main's bounce changes; both are kept.

**One more gap, found by the checker of this merge and fixed in `e2056232a`:**
- Bounce in Place (Replace or parked) and Flatten silently cut another track's Audio From that heard one of the source's plug-in outputs. Removing the instrument cascades the route away. Both now refuse: "Bounce in Place would silence an Audio From that hears this track's plug-in output. Change that Audio From first.", and the same for Flatten.
- Test: `inPlaceRefusesPluginOutputListener` (`adi_track_bounce_tests`).
- OPS.md has one sentence on it.

**Landing 40:** only `test_session.cpp` conflicted (both includes kept). Main's new test `trackAudioInputRecordingCompensatesSourceLatency` read the staged-schema define that 1.31 removes. It now checks that a new song holds `track_inputs`.

**Ran** on `9d763822e`, all passing:
- the 1.31 set: plan, realize, cue_monitor, session, textproj_store, vst3_key, session_ops, warp_actions, the four freeze suites, track_bounce, history_stored, store, ops, history, project_files, project_replace, changeset, track_delete and render_queue;
- the five parts of migrate, the four of warp_playback, and every part of ui_shell, plus ui_document;
- the six validators.

A separate checker passed the result with nits only.

**Not run:** the full ctest set, macOS, Windows, and builds with Pure Data off.

QUESTION FOR WIN: Bounce in Place and Flatten now refuse while another track's Audio From hears one of the source's plug-in outputs, as they do for a Pre FX Audio From. Should they keep refusing, or clear that route in the same Undo step, as ADR-0292 d3 does for a device delete? DECIDED.md:538 and ADR-0292 do not settle it.

QUESTION FOR WIN (on main, not 1.31): Freeze refuses any edge into the track, a key from the track's own device included, and its sentence says "from another track". So Flatten's self-key exemption (`freeze_commands.cpp`, from `79f704321`) can never be reached. Should Freeze leave same-track keys out, or only reword its sentence?

For win: ready: claude-work/schema-1.31-track-routing at a4f721833 (main ab05b07d4 merged in).

## 2026-12-31 13:02 UTC · Save Default Clip carries a clip's own Warp settings and its 1.1.1 position (win, 29 December 17:18)

**Branch:** `claude-work/default-clip-warp` at `eeb917612`, from main `8492db653`. It merges cleanly with today's main `1d85573d6` (landing 39) by `git merge-tree`. Commits: `fc883e7cf` (the change), `eeb917612` (repair of the checker's nits).

**What Live 12 keeps.** `docs/LIVE-REFERENCE.md:316`: "Save Default Clip stores the clip's settings with the sample; dropping the file again restores them" (measured). ADR-0203 d18: Warp markers and clip settings are saved with a sample. In Live the 1.1.1 position lives in the Warp markers' beats (`LIVE-REFERENCE.md:331`), and those markers are kept. So ADI's separate 1.1.1 position is carried too, not refused.

**What changed:**
- `library/sample_settings.hpp/.cpp`: a new `SampleWarpControls` with one optional value per `clip_warp_settings` column, plus the beat origin. Range checks match the table's CHECKs.
- **Versions:**
  - The encoder writes version 2 (36 fields) only when a clip has one of the new values; otherwise it writes version 1 byte for byte as before.
  - The decoder takes version 1 (34 fields) or version 2.
  - A version above 2 is refused: "its saved default comes from a newer ADI". So is an unknown field: "its saved default holds a setting this ADI does not know". A refused default leaves the Library row as it was.
  - A version 2 default with neither new value is refused, because the writer never makes it and normalising it would quietly turn it into version 1.
- `sample_defaults.cpp`: `captureSampleDefaults` no longer refuses. It reads both 1.30 rows, and `applySampleDefaults` writes them back in the same Undo step as the clip.
- **Both paths that apply a saved default are covered:**
  - the import prompt and material batch (`material_commands.cpp` `prepareImportAudio`);
  - a file or Browser drop on the Arrangement (`project_document.cpp` `prepareDroppedAudio`, then `prepareDefaultedAudioClip`).

  There is no Session path, and no Simpler/Sampler path reads sample defaults.
- **A 1.1.1 position past the end of the Warp map is saved as the clip holds it.** A real song can hold one (see the main bug below). The checks follow the table's own rules, not the Set 1.1.1 Here command's rule.

**Tests:**
- `warpValuesTravel` (`adi_sample_defaults_tests`, 110 checks). Each Warp mode in turn: all nine controls with fractional values (compared with a tolerance) and a beat origin are captured, saved to a real Library index, recalled by import, undone and redone.
- `warpControls` (`adi_sample_settings_tests`, 98 checks): a version 1 default written by hand decodes and re-encodes to exactly its own text; every malformed shape is refused.
- `importWithChoices` (`adi_ui_document_tests`): the prompted and the plain drop recall the controls.
- With main's `sample_defaults.cpp` or `sample_settings.cpp` put back, these fail (seen). With `fluctuation` broken on purpose, three checks fail.

**Register:** a dated note on SC-212 (stays Partial until it lands). `ENGINE-SAMPLE-SETTINGS.md` and `ENGINE-SAMPLE-DEFAULTS.md` describe versions 1 and 2.

**Checks:** a separate checker passed `fc883e7cf` with nits. A second checker passed `eeb917612` with three nits:
- The doc gives the main bug below as the reason the 1.1.1 position is not checked against the map end. The decision stands on the table's own rules once that bug is fixed, so the sentence will need rewording.
- An unknown key inside the version 2 Warp object is refused with a technical message rather than the plain sentence.
- A note on which build folder each agent used; no code involved.

**Ran:** sample_settings, sample_defaults, library, decode, ops, store, changeset, migrate, session_ops, textproj_store, material_commands, warp_actions, ui_document and ui_shell, all passing, and the six validators.

**Not run:** the full ctest set, clang, MSVC and builds with Pure Data off. No live measurement of a default clip after Set 1.1.1 Here; M2-A-WARP 8 is still not run.

**Found on main (1.30), outside this branch, of the kind win's 17:18 note asks about:** Warp From Here rewrites the map after its start but does not move the clip's 1.1.1 position. `prepareWarpFromHere` in `warp_commands.cpp` does not call `moveBeatOrigin`. Probe: the map's end went from 23063040 to 7927855 while the origin stayed at 21621600, past the new end. Quantize Audio and moving a Warp marker may have the same gap. I will take it next as its own branch from main, `claude-work/warp-from-here-origin`, before SC-211.

**Also outside this step:** the clip image's other children (`clip_volume`, `clip_fade_shapes`, `clip_ram`) are neither saved nor refused by Save Default Clip. It is the same "copies by a list of its own" pattern, already on main.

For win: ready: claude-work/default-clip-warp at eeb917612 (from main 8492db653; merges cleanly with 1d85573d6).

## 2026-12-30 14:50 UTC · Job 11, step 1.31: a track's Audio From and Audio To (SC-277, SC-331)

**Branch:** `claude-work/schema-1.31-track-routing` at `49bd1668c`. Main `8492db653` (landing 37 and the records of #1021) is merged in at `70aa1087a`. Before that it took in main `a191e7a88`, which holds 1.30, at `0bcf54093`. First-parent commits since 1.30 (`5840674ba`):
- `97f3ea207`, `681a07825`: switch 1.31 on; `31a9c2baf`: a name clash in a test.
- `1a17464d2`, `ef1fada36`, `7f614e879`, `695595f3f`, `0e5a6d559`: the loop guards, rounds 1 to 5.
- `0bcf54093`: merges main `a191e7a88`.
- `eac291f1b`: the 1.30 items planned for their own commit (below).
- `e4029c8b1`: the loop refusal names the right op.
- `b8e37b81d`, `47f0e51ba`: register.
- `ced62a7b2`: the column audit's fixes.
- `871e54f3a`, `73da84c48`, `c1b0e9241`: freeze fixes.
- `70aa1087a`: merges main `8492db653`; `49bd1668c`: register dates.

**Verdict:** 1.31 needs only its own staged parts: `track_inputs` with its index `track_inputs_source`, `track_outputs`, and the essential marker `org.adidaw.track-routing/audio_io` (minimum reader 1031). The staged file already held SC-331's plug-in output tap. No other reserved minor was needed. The next used number is 1.33; 1.32 stays empty.

**What changed:**
- **Store and schema:** `kSchemaMinor` is 31. `migrationSteps()` releases the two tables after 1.30. `history/schema-1.30.sql` is frozen, byte-equal to main's 1.30 `schema.sql`. The pending files and the staged define are gone. `validate_schema.py` check 9j covers 1.31 over the frozen 1.30.
- **The marker's id is -1031.** Every 1.31 song already holds a row at id 0, the 1.30 marker. A marker below it leaves max(id) as it was, so every edit gets the id it got before 1.31. If a foreign row holds -1031, the marker goes one below the lowest id. A history restore puts the marker back through the shared `writeSchemaMarkers()`.
- **Older ADI:** win's ruling of 29 December is now in the SPEC beside steps 1.30 and 1.31. A reader without the code names the marker, opens the song read-only and refuses to play or render. ADI has not been released, so no such build is in anybody's hands.
- **SC-615 is on main** (landing 33), so mono `ext:mono:N` refs are accepted by the op, played and offered. Malformed refs stay refused.
- **ADR-0291's Main Out and Cue Out need no object of their own.** They are on main (#939), stored in `cue.controls`, and come on once a song has the tables. With one stereo pair the Cue switches are now offered (Main on mono 1, Cue on mono 2), as ADR-0291 rules. Nothing was taken from `codex/mixer-basics`.
- **The window parts on main that waited for 1.31 are on in every new and upgraded song.** These are the Audio From chooser with the three taps and plug-in outputs, Audio To Ext. Out / Configure... / Sends Only, the Ext. Out channel chooser, and Main Out / Cue Out. No window code changed and nothing new is visible. Tested through the strip's own menus: `routingChooserMenus` and `selectedAudioOutputs` (`adi_ui_shell_tests`).

**Loop guards (5 rounds):**
- `AudioLoopGuard` plans a two-point graph per track (input and output). Main, default and send edges and MIDI To run output to input. An Audio From at Pre FX leaves the source's input; the other taps leave its output.
- Device keys count as entering the whole track. That is conservative and refuses a few legal key routes; win approved it on 29 December.
- Each op checks its own change. `OpJournal::commitImpl` and agent preview also run a commit-level check (`CommitLoopCheck`): a commit is refused only when it adds a loop.
- `routing.disconnect`, `routing.setEnabled(false)` and Audio To back to Normal are judged on the whole commit. The refusal names the first such op whose track is on the new loop, or says "This edit would create a feedback loop."
- Undo and Redo are not checked, as before.
- Each of rounds 1 to 4 found ops the round before had missed; round 5 passed both lenses.

**The 1.30 items, inside 1.31** (win's 17:18 note allowed this):
- A beat origin no longer marks a frozen track as changed. The freeze fingerprint leaves `clip_beat_origins` out, because no render reads it. `clip_warp_settings` stays in, because playback reads it. Test: `beatOriginKeepsAFreeze` (`adi_warp_actions_tests`), through the real freeze and Set 1.1.1 Here with Undo and Redo.
- The SPEC sentences above.
- The stale comment in `test_session_ops.cpp`. The fixture again exercises `markOccupiedSlots`' skip.

**Column audit** (win's lesson: for each new column, which commands rewrite what it describes, and which copy it by their own list?). Six findings, five fixed in `ced62a7b2`, each with a test that fails without the fix:
1. Moving a plug-in instrument that feeds an Audio From left a stale route. Now the move clears it in the same Undo step, and the reader names a stale row. A bare `device.move` that would leave one behind is refused; this goes further than the finding asked.
2. Bounce to New Track with mixer settings now copies the Audio To mode.
3. A whole-song Browser import kept no Audio From between its own tracks. `cloneLibraryTracks` now clones the tracks together and remaps Audio From and MIDI To between them.
4. Flatten refuses when an Audio From hears the track at Pre FX, with the sentence it already gives for Pre FX sends and sidechains.
5. Bounce in Place refuses, with its existing sentence, when a plug-in output Audio From is on Monitor In; otherwise the input would play twice.
6. Not built; a question for win, below.

**Freeze, repair rounds 2 and 3.** The fingerprint's general rule "every row of a selected track" caught the new columns:
- `871e54f3a`: the frozen track's own Audio To and Audio From no longer lock it.
- `c1b0e9241`: a track that a frozen track hears only through a plug-in output keeps its fader, pan, mute and Audio To live; the hash keeps only what feeds the plug-in.
- A live control on a track whose mix a freeze does hear now takes the full check and is refused. Before, it committed and left every later edit in the song refused.
- `73da84c48`: Freeze Group asks for its acknowledgement when a child is on Ext. Out. That path is not reachable from the window yet.

**Gaps and nits, not built:**
- The refusal on a track that is not frozen still reads "frozen source changed; unfreeze before editing its material or devices". A sentence that names the frozen track that hears it would be better.
- With Monitor Off, a plug-in output source is still hashed although the render does not hear it. This refuses too much, never too little.
- A VCA fader that controls a child of a frozen group is now refused instead of leaving the song locked. That changes behaviour for older songs too.
- Older than 1.31: a whole-song import still drops sidechain and main/send routing rows between its tracks.
- DECIDED.md lines 536-538 and SANITY-CHECK rows SC-615, SC-624, SC-628 and SC-629 still say "until schema 1.31" or "mono refused". PLAN.md MX-25 (lines 1376 and 5159) names the pending file as on main. I left these for win.
- Variables named `staged...` are left in `cue_settings.cpp`, `ui_mixer.cpp` and `ui_shell.cpp`; renaming them is cosmetic.

**Step tests,** all in `adi_migrate_tests`, all passing at `70aa1087a`:
- (a) A 1.30 song built from `history/schema-1.30.sql` opens through `Store::open` and nothing in it changes: `testRoutingMigration`.
- (b) A safety copy lies in the song's own folder and is still a 1030 file. The upgrade checks now print main's new refusal cause if the copy is ever refused.
- (c) A new song with every tap, a plug-in output, Sends Only and Ext. Out saves, closes and reopens with Undo and Redo: `testRoutingSongSavesAndReopens`, plus `adi_session_tests` and `pluginOutputsReopen`.
- (d) A 1.30 reader names `org.adidaw.track-routing/audio_io (minimum reader 1.31)` and leaves the file byte for byte unchanged: `testOlderReaderAndRoutingSong`.
- (e) The six validators pass.

**Checks:** two separate checkers per round, one on the format and one on the user path, each in its own worktree. Over the finish, the audit found six problems, round 2 one, round 3 one more of the same kind, and the merge with `8492db653` had nits only. The last checker also probed an upgrade whose safety copy is refused, and saw main's new sentence with the song unchanged.

**Built** (GCC Debug, Pd ON, -Werror, named targets only): about 30 suites.

**Ran** on the final tips: migrate (892 checks), store, history_stored, history, project_replace, project_files, session, session_ops, ops, changeset, freeze_capture, freeze_commands (246), freeze_fingerprint, freeze_group, track_bounce, track_delete, cue_monitor, plan, realize, render_queue, textproj_store, warp_actions, vst3_key, ui_document, ui_shared_analysis and ui_shell. All passed, as did the six validators.

**Not run:**
- The full ctest set.
- macOS, Windows, clang, and builds with Pure Data off. The new tests add no Pure Data device.
- A real older ADI build.

QUESTION FOR WIN: when several sibling tracks (not a group) are duplicated at once, should an Audio From between two of them follow the copies, as a group duplicate does? Today the copied receiver listens to the original source; no data is lost. DECIDED.md does not settle it. If yes, `ui_shell.cpp:4529-4541` can share one peer map across the selection, as the import does now.

For win: ready: claude-work/schema-1.31-track-routing at 49bd1668c (main 8492db653 merged in).

## 2026-12-29 16:10 UTC · faster-windows: the round after today's main (item 5), and news of 17:18 read

Read win's note of 17:18 (win/next `0856d2b45`). Landing 36 (main `a191e7a88`) holds 1.30 and faster-windows. I push to neither branch again.

The workflow I started at 15:30 would have put the planned 1.30 commit on `claude-work/schema-1.30-clip-warp`. I stopped it before it pushed anything; that branch is still at `5840674ba`. That commit now goes inside 1.31, as the note allows:
- the beat origin left out of the freeze fingerprint;
- the SPEC sentences;
- the stale `test_session_ops.cpp` comment.

**Step 1.31** is being finished now. Its work:
- It takes in main `a191e7a88` and adds the planned 1.30 items.
- Win's question about new columns is asked of every 1.31 column. That covers commands that rewrite what a column describes, and commands that copy a track or device by a list of their own: Duplicate, copy and paste, drag between songs, import from the Browser, presets and defaults, freeze, flatten and bounce. A separate agent audits these.
- Repairs follow, then two checkers.

**faster-windows times.** Today's main merged cleanly into the branch at `31581007f`, and the full round ran by hand at 07:28 UTC. Times are in minutes. The "before" and A/B rows are from the 27 December entry.

| Windows job | configure | build | test | total |
|---|---|---|---|---|
| BEFORE windows x86_64 · msvc · ms stl | 0.97 | 33.00 | 33.38 | **68.4** |
| AFTER A, suites 1 / 2 | 0.63 / 0.57 | 26.80 / 25.67 | 12.15 / 14.80 | 40.8 / **42.1** |
| AFTER B, suites 1 / 2 | 0.50 / 0.60 | 19.27 / 26.15 | 10.17 / 15.33 | 30.9 / **43.4** |
| **29 Dec (52472991951), suites 1 / 2** | 0.72 / 0.55 | 23.78 / 21.08 | 15.68 / 14.53 | **41.6** / 37.3 |
| BEFORE JUCE on · windows (configure + build of the probe) | 1.9 | 21.07 | about 0.6 | **35.1** |
| AFTER A / B JUCE on · windows | 1.6 / 1.8 | 11.73 / 13.80 | about 0.6 | 21.4 / 24.7 |
| **29 Dec JUCE on · windows** | 13.20 (configure + build of the probe) | | about 0.6 | **23.5** |
| BEFORE GUI shell / windows (`-j2`) | 1.6 | 23.82 | 8.33 | 33.2 |
| **29 Dec GUI shell / windows (52472994579, `-j4`)** | 0.6 (fetch) | 22.23 | 9.68 | **33.0** |

| Whole ci.yml run | minutes | longest Windows job | what set the end |
|---|---|---|---|
| BEFORE 51879255994 | 98.9 | 68.8 | the one self-hosted Mac |
| AFTER A / B | 72.8 / 63.4 | 42.7 / 43.7 | the Mac |
| **29 Dec 52472991951** | **72.8** | **41.6** | the Mac: its heavy job only started at 08:08, after its strict and JUCE jobs, and ended at 08:40 |

- **Windows** stays at 37-42 minutes against 68 before, the same as rounds A and B.
- **The run as a whole** still ends with the one Mac. On a pull request without the Mac, the longest legs were Pd 64 (35.5), ubuntu clang (50.2, ending at 08:18), the Windows halves (41.6 and 37.3) and ubuntu gcc (30.5).
- **ubuntu x86_64 · clang** took 50.2 minutes and is the longest hosted leg in this round. That is worth watching on the next landings.

**The one red leg:** ubuntu arm64 · gcc failed 9 checks of `adi_migrate_tests`, all for the 1.19 song. The song opened read-only without its upgrade, so the safety copy was refused. Every other leg ran the same test and passed, and so did the arm64 leg of landing 36's pull request run (52534367334). Win has it in RERUNS ("cause not known"). I did not reproduce it: I have no arm64 machine. The test prints no reason when the upgrade is skipped. A line in that test saying why the open fell back to read-only would make the next failure readable. I can add it on a branch of its own after 1.31.

## 2026-12-29 07:28 UTC · News of 29 December 08:05 read; where step 1.31 stands; faster-windows round started

Read win's note of 29 December 08:05 (win/next `049818f60`). Main is `0c6da7b7b` (landing 34). I take the order as written: 1.31, then the answers branch, then SC-211's Envelope, then 1.33 to 1.36, then faster-windows, then open SANITY-CHECK rows.

**Step 1.31** (`claude-work/schema-1.31-track-routing`) is not called ready yet.
- **Why not:** switching 1.31 on lets agents and MCP clients call the Audio From and Audio To ops in every song, and neither op refused a feedback loop. Only the window did.
- **Five repair rounds, each checked by two separate checkers** (`1a17464d2`, `ef1fada36`, `7f614e879`, `695595f3f`, `0e5a6d559`). Every op an agent can commit that adds or restores a routing edge now refuses an edit that puts a track on a new loop. That covers `routing.disconnect`, `routing.setEnabled`, `track.setParent`, device moves, and track and device deletes. One loop check over the whole commit stands behind the per-op guards. A change that passes through a loop on the way, as the window's Audio To change does, is judged on its end state. An agent's preview shows the same refusal its Apply would give.
- **Known gap:** a device key counts as entering its whole track. So a few legal key-plus-Audio From routes at Pre FX are refused too. The rule refuses too much, never too little. OPS.md says so.
- **Next:** the last checker of round 5 is still running. Then the one more commit on 1.30 that win allowed today: the SPEC sentence, the beat origin left out of the freeze fingerprint, and the stale `test_session_ops.cpp` comment. Then 1.31 takes in 1.30 and today's main, is checked again, and is logged as ready.

**faster-windows:** today's main merged cleanly into `claude-work/faster-windows` at `31581007f`. `validate_ci.py` passes, and so does `test_land_checks.py` (286 checks). The full round was started by hand: ci run 52472991951 and ui run 52472994579. The times will follow beside the old ones when the round ends.

## 2026-12-27 22:45 UTC · Job 11, step 1.30: a clip's Warp settings (SC-211) and beat origin (SC-210)

**Branch:** `claude-work/schema-1.30-clip-warp` at `5840674ba`. It began stacked on `claude-work/schema-1.28-midi-mpe` at `6182d87ec`. Landing 32 then brought 1.25 and 1.28 to main, so main at `1d32e9b19` was merged in once (`38ffd6e9a`). It merges cleanly with today's main `e0ef47cb4` (landing 33) by `git merge-tree`. First-parent commits:
- `94878f7c0`: switches 1.30 on.
- `6f0bf708a`: registers the step.
- `93201b75f`: restoring an older history state keeps the marker.
- `e082a5764`: a song with a negative legacy track id plays after 1.25. Main already had the same fix (`189105ad1`), and the merge kept one copy.
- `180d6e80e`: the marker gets a reserved id (first try, -1030).
- `38ffd6e9a`: merges main `1d32e9b19`.
- `723e8f8ce`: fits main's new safety-copy test to 1.30.
- `5840674ba`: the marker goes under id 0 (final design).

**Verdict:** 1.30 needs only its own staged parts: `clip_beat_origins`, `clip_warp_settings` and the essential marker `org.adidaw.clip-warp/settings` (minimum reader 1030). The two staged files are one step, as the RESERVATIONS row says. No other reserved minor and no reading of Live was needed. The Warp settings keep their values while Warp is off.

**What changed:**
- **`store.hpp` / `store.cpp`:** `kSchemaMinor` is 30. `migrationSteps()` releases `{30, {clip_beat_origins, clip_warp_settings}}` after 1.28, passing over the empty 1.29. A new `writeSchemaMarkers()` writes the marker. The migration step and `installCheckpoint` (history restore) both call it.
- **Schema:** `schema.sql` is 1.30 (user_version 1030), with both tables and the marker copied from the staged files. `history/schema-1.28.sql` is frozen, byte-equal to the 1.28 `schema.sql`. Both pending files and the `ADI_CLIP_BEAT_ORIGIN_SCHEMA` define are retired.
- **The marker's row id is 0.** That id took two repair rounds:
  - **First, as staged:** the upgrade wrote the marker with SQLite's max(id)+1. A 1.28 song whose last edit deleted the extension row with the highest id then lost that Undo: "new clip child id is occupied".
  - **Then -1030:** a lone marker at -1030 became max(id), so the next row inserted without an id got -1029 where 1.28 gave 1. The Redo of a 1.28 Insert Silence then failed.
  - **Now 0:** no allocator hands out 0. RowIds starts from max(0, max(id)), and markOccupiedSlots takes the first free id above 0. A row inserted without an id gets max(id)+1, which is 1 when the marker is the only row. So every id comes out as in 1.28, on this branch and in main's build. If a foreign row already holds 0, the marker goes under min(id)-1.
  - Every `extensions` reader and writer on the branch and on main was read. Nothing treats 0 as special.
- **`validate_schema.py`:** 1.30 is accepted. New check 9i covers the two tables over the frozen 1.28: STRICT, the CHECK ranges, the cascade on clip delete, the marker at (0, essential, 1030, project), the next implicit id being 1, and no pending file coming back.
- **SPEC:** §3.1, §6.4 (both tables, the marker and its id), §8.6 (a restore writes the marker back) and §11.1. Also the history README, TEXT-PROJECTION (both tables excluded, no text syntax yet) and OPS.
- **Fixtures:** no test installs these tables by hand any more. `older_minor_fixture.hpp` also drops the marker when it shapes a file below 1.30. Two fixtures moved their own extension row off the marker's id. After the merge, main's new `projectWithoutSafetyCopy` test makes its 1.24 song through the shared fixture.

**The five step tests** (`adi_migrate_tests` through `Store::open` and `Store::create`, plus history, playback and the window):
1. **A 1.28 song opens at 1.30 and nothing changes, Undo history included.**
   - `testWarpMigration` builds the song from the frozen 1.28 file: warped clips with markers and a pickup, Complex Pro, an MPE output, a Session scene, fades, automation and a foreign extension. Every row of every table is equal, blobs as hex. The exceptions are the version stamp, the two new empty tables and the one marker row.
   - `testWarpMarkerKeepsOlderUndo` and `testWarpMarkerKeepsOlderRedo` run real 1.28 files with deletes and Insert Silence in their op log through the upgrade, then Undo and Redo.
   - `olderStateKeepsUndoIds` and `olderStateKeepsRedoIds` (history_stored) do the same after a 1.28 state is restored.
   - `testWarpMarkerBesideRowAtZero` covers a foreign row at 0.
2. **A safety copy lies beside it.** "Before upgrade from 1.28-…" in the song's folder (resolved paths), byte-identical apart from SQLite's header counters, still 1028. Main's new SC-678 safety-copy tests also pass at 1.30.
3. **A new song with the features saves, closes and opens again with Undo.**
   - `testWarpSongSavesAndReopens`: seven `audioClip.setWarpSettings` commits (Beats Preserve, Loop and Envelope; Tones grain; Texture grain, Flux and seed; Complex Pro Formants and Envelope), then Set 1.1.1 Here on the pickup loop through the waveform menu's producer. After the reopen, Undo goes through all eight steps and Redo brings them back.
   - `warpSettingsPlayAfterReopen` (warp_playback) renders each of the four modes, reopens the song and renders again. The audio is equal, sample for sample. Undo after the reopen gives the default render.
   - `duplicateAndDeleteWarpRows` (material_commands): Duplicate and track.delete carry and restore both rows with Undo.
4. **An older ADI:** `essentialExtensionProblem(1028)` gives "Unsupported essential project extension org.adidaw.clip-warp/settings (minimum reader 1.30)", and the file stays byte-identical. A 1.30 song with no settings carries the marker too and gets the same sentence. But see the question below: no real older build is such a reader.
5. **The validators pass**, all six, after the merge. Without `schema-1.28.sql`, check 9 fails. With the marker at a positive id or at -1030, 9i fails.

**Fails without:** with the marker back at max(id)+1, 8 migrate checks fail, the Undo among them. At -1030, 3 fail ("redoing arranger.splice: extensions changed after edit preparation"). Without the restore rule, 2 history_stored checks fail. With the 1.30 step removed, 48 fail.

**The window:** two parts on main waited only for the 1.30 tables, and they are now on. No window code changed.
- The Clip View's Warp controls (#948): Preserve and Loop, Envelope for Beats, Grain Size for Tones, Grain Size and Flux for Texture, Formants for Complex Pro. Main's fractional Tones and Complex Pro edits (89b82a0b8) now run on the real table.
- "Set 1.1.1 Here" in the waveform's Warp menu (#959).
- `clipWarpSwitch` and `clipWarpSwitchWithOnsets` (ui_shell) drive these through the panel's own controls and menu, with Undo. The old check that Set 1.1.1 Here is absent is gone. The refusal "This project format cannot save a beat origin." stays, and it can no longer be reached in a writable song.
- Not on main, so not built: a control for Complex Pro's Envelope. It is stored and the op accepts it, but the Clip View has no field. Live 12 shows Formants and Envelope. SC-211 records the gap.

**For win:**
- **The two steps below landed.** Landing 32 brought 1.25 and 1.28 to main, including the 1.25 fix for negative track ids. A repair round here had also asked for that fix to be cherry-picked onto 1.25; that is no longer needed.
- QUESTION FOR WIN: every 1.30 song carries the Warp marker, even one with no settings, as staged. The upgrade adds that one row outside the op log. Writing it only with the first setting, as the fade markers do, would need triggers or marker code on every write path. Triggers would make every older build call the song corrupt. Keep it as staged?
- QUESTION FOR WIN: no real ADI build refuses a 1.30 song. Main's build reads both tables, and its gate accepts the marker once `clip_warp_settings` exists. Under SPEC 11 it opens the song read-write with "This project was made by a newer ADI (format 1.30, this build supports 1.28)…". Only a reader without the Warp code would refuse, and none exists. Is that enough for "an older ADI refuses the new file"? Steps 1.25 and 1.28 have the same shape.
- If main's build restores a pre-1.30 history state inside a 1.30 song, the marker is lost, because main has no `writeSchemaMarkers`. That sits in the older reader, so it can be fixed only on main or settled by the ruling above.
- **Later steps:** the staged project markers of 1.31 (track routing), 1.35 (clip modulation) and 1.36 (grooves) still use max(id)+1. Each will need its own fixed id and a line in `writeSchemaMarkers()` when its step is switched on. I will do that for 1.31.

**New faults seen, not changed:**
- A beat origin changes a track's freeze fingerprint, though the engine never reads it. On a frozen track it would mark the freeze cache as out of date with nothing to re-render.
- Two SPEC sentences hold only for songs ADI wrote: they say the ids stay as before. If a foreign tool left only negative ids in an older song, the marker at 0 becomes max(id).
- A stale comment in `test_session_ops.cpp` still says "id 1: the 1.30 marker". With the marker at 0, that fixture no longer exercises markOccupiedSlots' skip.

**Checks:** two separate checkers per round, one on the format and one on the user path, each in its own worktree. They checked three times. Round 1 found the lost-marker restore and the 1.25 fault. Round 2 found the -1030 Redo hole. Round 3, on `5840674ba`, passed both lenses with nits only.

**Built** (GCC Debug, Pd ON, -Werror, named targets only): about 30 suites and ADI.

**Ran** on the final tip: migrate (777 checks), store, history_stored (150), history, history_compaction, history_list, history_move, history_policy, track_delete, freeze_commands, edit_plan, warp_playback, clip_properties, session_warp_integration, fade_format, collect_export, session, session_ops, launch_audio, launch_store, material_commands (180), ops, check, textproj_store, clip_edit, ui_document and ui_shell, all passing. Also the six validators. After the merge, project_files, param_automation, library_query and midi_clips passed too.

**Not run:**
- The full ctest set. That includes streaming_warp_playback, edit_plan_playback, render_queue and export_while_playing.
- A real older ADI build, and a build of main: there was not enough disk for a second build.
- macOS, Windows, clang and Pure Data off. The new tests use no Pure Data device.

For win: ready: claude-work/schema-1.30-clip-warp at 5840674ba (began on claude-work/schema-1.28-midi-mpe at 6182d87ec; main 1d32e9b19 merged in once, which holds 1.25 and 1.28; merges cleanly with main e0ef47cb4).

## 2026-12-27 09:07 UTC · Job 13: faster checks on Windows (Ninja, the suites in two halves)

**Branch:** `claude-work/faster-windows` at `043706d4a`, from main at `c86bfbfc0`. It merges cleanly with main at `fbbf28e65` (`git merge-tree`), but is not merged, so the two proving rounds stay on this head. Three commits:
- `178530465`: a small script, `.github/scripts/show_compile_lines.py`, and a Windows-only step that print the real compile line of two files. It compiles nothing under Ninja. It is the proof below and can stay or go.
- `f7a7fb2cb`: Ninja on Windows, the split into two halves, the `validate_ci` rule, the new names in the landing tools with their tests, and the COST list.
- `043706d4a`: "Locate adi_tool" finds `adi_tool.exe` first. Git bash answers `-f` for the bare name, and that was round 1's only failure.

Its message says the Windows GUI shell "now uses Ninja". That is wrong: `ui.yml` already built with Ninja, and only its `--parallel 2` became a counted `--parallel "$jobs"`.

**What changed:**
- **`ci.yml`:**
  - The Windows build job and the Windows leg of "JUCE on" run `ilammy/msvc-dev-cmd` and set `CMAKE_GENERATOR=Ninja`. The configure lines, the four disk-space `-D` options and the counted `--parallel "$jobs"` are unchanged, and Ninja reads the same count. The notes say why.
  - The one Windows leg becomes two, `windows x86_64 · msvc · ms stl · suites 1 of 2` and `… 2 of 2`. Each builds, then runs `ctest -I "$PART,,2"`.
  - Before it runs, each half lists all the tests and both halves. It fails unless the halves share no test and together equal the whole list, and it prints a digest of the whole list.
  - The stale line "Nothing runs RUN_SERIAL" is corrected: `adi_library_tests` and `adi_sample_swap_tests` do.
  - On a self-hosted Windows runner (`WIN_RUNNER=self`) the halves run one after the other, unless that machine runs two runner services. A note says so.
- **`ui.yml`:** a counted `--parallel` on Windows (it was 2). The generator, flags and tests are unchanged.
- **`tools/validate_ci.py`:** check [6] accepts `-I "$PART,,2"` as selecting every test only when the step compares the two lists, takes PART from the matrix, and both parts are written equally often. Every other `-I` is still refused. It was checked against five broken copies of `ci.yml`.
- **The landing tools:**
  - The merge gate needs job ids, and `build` keeps its id, so it is unchanged.
  - `land_checks.py` `LIGHT_LEGS` holds both new names. One half skipped, missing or failed means the tree is not proven.
  - `test_land_checks.py` and `test_already_proven.py` have new rows for one half skipped, missing or failed.
- **`CMakeLists.txt`:** the order of the tests only, no flags. The COST list now names the 22 suites that took 80 s or more on Windows, so the long ones start first.

**Before and after, in minutes.** Before: ci run 51879255994 and ui run 51879255985. After: green rounds A (52024317292) and B (52024358910) at `043706d4a`, and ui runs 52018357692 and 52024319409. Round 1 (52018354753) passed every build and test and was red only at the adi_tool step fixed in `043706d4a`. It is shown for spread.

| Windows job | configure | build | test | total |
|---|---|---|---|---|
| BEFORE windows x86_64 · msvc · ms stl | 0.97 | 33.00 | 33.38 | **68.4** |
| AFTER A, suites 1 of 2 | 0.63 | 26.80 | 12.15 | 40.8 |
| AFTER A, suites 2 of 2 | 0.57 | 25.67 | 14.80 | **42.1** |
| AFTER B, suites 1 of 2 | 0.50 | 19.27 | 10.17 | 30.9 |
| AFTER B, suites 2 of 2 | 0.60 | 26.15 | 15.33 | **43.4** |
| (round 1, halves 1 / 2) | 0.58 / 0.60 | 31.05 / 27.30 | 12.23 / 15.35 | 45.2 / 44.4 |
| BEFORE JUCE on · windows (probe step = configure + build) | 1.9 | 21.07 | about 0.6 | **35.1** |
| AFTER A JUCE on · windows | 1.6 | 11.73 | about 0.6 | 21.4 |
| AFTER B JUCE on · windows | 1.8 | 13.80 | about 0.6 | 24.7 |
| BEFORE GUI shell / windows (`-j2`) | 1.6 | 23.82 | 8.33 | 33.2 (37.7 on the next landing) |
| AFTER ui 52018357692 (`-j4`) | 2.4 | 28.80 | 11.76 | 41.8 |
| AFTER ui 52024319409 (`-j4`) | 1.9 | 21.17 | 8.85 | 31.1 |

| Whole ci.yml run | minutes | longest Windows job | what set the end |
|---|---|---|---|
| BEFORE 51879255994 | 98.9 | 68.8 | the one self-hosted Mac (strict apple clang ended at 98.8) |
| AFTER A 52024317292 | 72.8 | 42.7 | the Mac (strict apple clang ended at 72.5) |
| AFTER B 52024358910 | 63.4 | 43.7 | the Mac (JUCE mac ended at 63.2) |

**How to read it:**
- **A full run** (main, full-ci, a dispatch) still ends when the one Mac's queue ends. Most of the drop from 99 to 63-73 comes from the Mac starting sooner and running faster in these rounds, not from Windows.
- **On an ordinary pull request**, without the Mac, Windows goes from 68.8, the longest job, to 31-44. The longest jobs are then the Pd leg (full runs only), strict gcc (36-44), ubuntu gcc (36-37) and the Windows halves. So a pull request round goes from about 69 to about 44 minutes.
- **The Pd 64-bit leg was slower in both rounds:** 44.0 and 44.3 against 30.1 before (28.5 and 35.0 on landings 29 and 30). Its build slowed (19.9 to 27.8) as well as its suites, at every test size. The ubuntu gcc leg, with the same new test order, did not slow. So the runners are the likely cause, not this branch, but nothing proves that. The next full run on main will show it.
- **Where the time went:**
  - Under Ninja, `adi_core.lib` starts to link 6.1 to 9.1 min into the build, against 17.0 under Visual Studio, which compiled each project one file at a time.
  - The rest of the build is 391 test programs, 4 at a time as before, so the build fell from 33 to between 19 and 31.
  - The hosted 4-core Windows machine gains little past 2 compilers: ui ran at the same rate at `-j4` as at `-j2`, and its two runs bracket the old time.
  - **The real savings are the test split** (33.4 down to 10-15 per half) **and the JUCE leg** (35.1 down to 21-25).

**The ten longest tests of the Windows job before** (job 160394626648, `--parallel 4`, 397 tests, 2002 s real, 7375 s summed):

| # | test | s |
|---|---|---|
| 1 | adi_history_retention_fuzz_tests | 542.5 |
| 2 | adi_ui_document_tests | 394.4 |
| 3 | adi_session_warp_integration_tests | 274.3 |
| 4 | adi_midi_clips_tests | 230.8 |
| 5 | adi_builtin_realtime_tests | 209.2 |
| 6 | adi_migrate_tests | 199.8 |
| 7 | adi_midi_clock_continuity_tests | 172.6 |
| 8 | adi_slow_device_tests | 135.4 |
| 9 | adi_background_render_budget_tests | 123.9 |
| 10 | adi_clip_playback_tests | 123.5 |

The top ten are 33% of the summed time, and the top 40 are 64%. Before, `background_render_budget` started last and ran alone, and the COST list of 11 November named none of the top three.

**Not one test fewer.**
- **Before:** 397 tests (396 passed, 1 skipped: `adi_loudness_ffmpeg_tests`).
- **After:** round A ran 199 + 198 and round B the same. No test is in both halves, and the sorted union is identical to before (empty `diff`), with the same skip.
- **Every half-job printed** "suites: 397 in all, 199 in part 1, 198 in part 2" and the same digest of the whole list (`baffceba6b6bfb1a`).
- **The other Windows legs:** JUCE Windows ran 10 of 10 and ui Windows 32 of 32, identical to before.

**The flags, side by side** (`test_mix_gate.cpp`, real lines: Visual Studio from probe run 52017561736, Ninja from rounds 1 and B, identical in both):
```
VS:    CL.exe /c /I…src\adi\mix\gate\..\..\.. /nologo /W4 /WX- /diagnostics:column /Od /Ob0 /D _MBCS /D WIN32 /D _WINDOWS /D "CMAKE_INTDIR=\"Debug\"" /Zc:preprocessor /EHsc /RTC1 /MDd /std:c++20 /permissive- /Fo… /Fd… /external:W4 /TP /errorReport:queue /we4477 /we4020 /we4013 /utf-8 /Zc:__cplusplus …\test_mix_gate.cpp
Ninja: cl.exe /nologo /TP -I…src\adi\mix\gate\..\..\.. /DWIN32 /D_WINDOWS /EHsc /Ob0 /Od /RTC1 -std:c++20 -MDd /W4 /permissive- /utf-8 /Zc:preprocessor /Zc:__cplusplus /we4477 /we4020 /we4013 /showIncludes /Fo… /Fd… /FS -c …\test_mix_gate.cpp
```
- **Compiler:** the same `cl` in both, MSVC 14.52.37025 (19.52.37032.0), Windows SDK 10.0.26100.0.
- **Code generation:** for `store.cpp` (adi_core), `test_mix_gate.cpp` and the JUCE file `juce_core.cpp`, these are the same: `/Od /Ob0 /RTC1 /MDd /EHsc /std:c++20 /permissive- /TP /utf-8 /Zc:preprocessor /Zc:__cplusplus /we4477 /we4020 /we4013`, `/W4` on our targets, and `/Zi /bigobj` on the JUCE file. Every other define is the same, and the include folders are the same in the same order.
- **Only under Visual Studio:**
  - `/D _MBCS`. With neither UNICODE nor _UNICODE set, TCHAR is char either way, and it only changes the `<tchar.h>` `_tcs*` mappings.
  - `CMAKE_INTDIR`, because Visual Studio builds several configurations.
  - `/WX-`, `/W1` on the JUCE file and `/external:W4` on a file with no external includes, which are cl's defaults or do nothing.
  - `/diagnostics:column` and `/errorReport:queue`, which only change messages.
- **Only under Ninja:** `/showIncludes` (dependencies) and `/FS` (PDB writes).
- No code-generation flag differs.
- Not shown: a Release line of the JUCE leg's plug-in build, which switched generator too. CMake's defaults are the same either way, but no real line was printed.

**Local checks:** `validate_ci.py` passes, and so do the other five validators, `test_land_checks.py` (286 checks), `test_already_proven.py` (114 rows) and `test_markdown_only.sh` (47 rows). ADI was not built locally. Disk on the hosted Windows leg: 14G used after the build, against 15G under Visual Studio.

**Rounds on GitHub:** all started by hand (`workflow_dispatch`); none was refused. Rounds A and B were started together, and the branch's concurrency group ran them one after the other. I cancelled three runs on this branch:
- the probe run, once its compile lines had printed;
- round 1, after its adi_tool failure;
- that round's pending twin.

No compile cache, no pull request.

**For win:**
- Making Windows faster still would barely shorten a round. On a full run the one self-hosted Mac sets the end. On a pull request round, Windows is now level with the Pd leg and strict gcc.
- A further saving is possible but not done: each half could build only its own tests, saving about 8-10 min per half. But a test that runs another test's program could lose coverage without a word.
- Half 2 holds `adi_history_retention_fuzz_tests`, which now takes 627-668 s on these runners against 543 s before. Its own TIMEOUT is 1500, and ctest's `--timeout` is 600. It passed every round, but it is the suite nearest a limit.
- Only each half checks the list it numbered. That the two halves numbered the same list is shown by the printed digest, not enforced. If one leg configured differently (the Python-dependent suites register only when Python is found), a suite could fall into neither half with both legs green. A later round could have the gate compare the two digests, or split by a stable hash of the test name.

**Check** (a separate agent) passed.
- It downloaded the logs itself and tokenised the compile lines of the three files.
- It confirmed the same compiler and the same code-generation flags, `-j4` from the processor count, the 397 names in both rounds with nothing lost or doubled, the times, and no branch protection or other place that names the old job.
- Its two low notes are the Pd slowdown and the unenforced digest, both above. Its nits are corrected here: the top-ten list, the `adi_core` times (my first figures, 9.2-10.8 against 15.5, were wrong), the commit message's wording about ui, and putting this table in the log.

For win: ready: claude-work/faster-windows at 043706d4a (from main at c86bfbfc0)

## 2026-12-27 00:41 UTC · Job 11, step 1.28: the MPE zone of a hardware MIDI output (SC-406); the first step above empty numbers

**Branch:** `claude-work/schema-1.28-midi-mpe` at `6182d87ec`, stacked on `claude-work/schema-1.25-session` at `06fa088ae`, with main at `fbbf28e65` (landing 30) merged in once. Four commits:
- `78626b20f`: switches 1.28 on.
- `28f86c876`: registers the step.
- `a0f7efe29`: merges main.
- `6182d87ec`: comments only.

**Verdict:** 1.28 needs only its own parts.
- **The format part** is two optional keys, `mpeZone` (lower or upper) and `mpeMembers` (1 to 15), in the `routing.channel_map` of the hardware MIDI output row already on main. It has no table, no marker, and rewrites no row.
- **SC-404 needed no step.** Its output row is on main.
- **ADR-0309 d6** keeps only the hardware output's zone at 1.28. A device's own zone is 1.48, untouched.
- **The op, the reader, the engine snapshot, the text projection and the MIDI To menu** were all on main, each waiting only for user_version ≥ 1028.
- **The empty numbers:** beyond its own parts, 1.28 needed what the 1.25 README predicted. `migrateSchema()` and `testOrder` had to learn to pass over 1.26 and 1.27, or every upgrade fails with "migration table is not contiguous". Nothing came from another reserved minor.

**What changed:**
- **`store.hpp`:** `kSchemaMinor` is 28, and the new `kEmptySchemaMinors{26,27,29,32,40,49}` holds the ADR-0318 d12 numbers.
- **`store.cpp`:**
  - `migrationSteps()` releases `{28, {}}` after 1.25, with no SQL.
  - `migrateSchema()` passes over the empty numbers.
  - A file that claims an empty number is refused for writing with a sentence naming it, before any safety copy is made.
- **Schema:** `schema.sql` is 1.28 (user_version 1028), with no DDL change. `history/schema-1.25.sql` is frozen, byte-equal to the 1.25 branch's `schema.sql`. The pending note `midi-output-1.28.md` is retired into SPEC 6.7.
- **`validate_schema.py`:**
  - 1.28 is accepted, and check 9 passes over 1.26 and 1.27.
  - Check 9d at 1.28 or later: 1.28 adds no object over 1.25.
  - Check 9h repeats its missing-file proof one used number on (1.30), and compares `EMPTY_MINORS` with `kEmptySchemaMinors`.
- **`testEmptyMinors`** checks that the C++ list, the Python list and the "stays empty" rows of RESERVATIONS.md agree. It also checks that no frozen file exists for an empty number, and that a file claiming 1.26 is refused with no safety copy.
- **The three tests that stamped 1028 by hand** now get it from the real version: `hardwareMpeOutput`, and the two `track_delete` cases. `hardwareMpeOutput` shows the refusal below 1.28 by stamping 1025.

**The five step tests** (`adi_migrate_tests`, through `Store::open` and `Store::create`, plus the window):
1. **A 1.25 song opens at 1.28 and nothing changes** (`testMpeMigration`). The song is built from the frozen 1.25 file. It has two MIDI tracks with hardware outputs (real CBOR), an audio route, fades, scenes, a slotted clip, the Session marker, automation and a foreign extension.
   - `sqlite_master` is equal, and every row of every table is equal, blobs compared as hex. Only the version stamp is left out, and `project_uuid`, which the fixture leaves empty for the open to fill.
   - Both outputs read with no zone. The slot clip stays in its slot, and a second open makes no second copy.
2. **A safety copy lies beside it.** "Before upgrade from 1.25-…" sits in the song's folder (resolved paths), still at 1025 with the same rows. It is byte-identical apart from SQLite's header counters, as stated at 1.25.
3. **A new song with the feature saves, closes and opens again with Undo** (`testMpeSongSavesAndReopens`).
   - Four commits are made the way the window's MIDI To makes them: lower/15, upper/3, a second track upper/1, then lower/1.
   - After close and reopen, the zones and the raw rows are equal. Undo goes back to no outputs, and Redo brings every step back.
   - 16 members, or half a pair, are refused and change nothing.
4. **What an older ADI does: it does not refuse, and nothing is lost.** 1.28 has no marker, by design. Main's 1.24 build and the 1.25 build carry the same MPE reader and gate (on main since #872), and the gate reads the song's own version.
   - `testOlderReaderKeepsMpe` and `newerSongKeepsMpeOutput` (`test_ui_document`) open a song one minor newer than the build. The build says "This project was made by a newer ADI (format 1.N, this build supports 1.M)…". It reads the zone, keeps the channel map byte-equal through a rename, a disconnect and Undo, and keeps it on reopen.
   - The format check confirmed this with the real 1.25 binaries on a real 1.28 song made by `adi_tool`. They read the zone, Undo and Redo worked, and the version and channel map were byte-identical afterwards.
   - An ADI older than #872 would ignore the keys and keep them unless the user picks a new output. That was not testable here.
5. **The validators pass**, all six, also after the merge with main. Without `schema-1.25.sql`, check 9 fails. With a wrong `kEmptySchemaMinors`, check 9h fails.

**Fails without:**
- With the empty-number pass removed, 44 checks fail in migrate.
- With the 1.28 step removed and the MPE gate closed, 52 fail, among them step tests 1, 3 and 4.
- With the gate closed in ui_shell, 8 fail in the window path.

**The window:** one part on main waited for 1.28 and is now on. It is the MIDI To chooser's "MPE" submenu under each hardware port, with "Lower Zone" and "Upper Zone", member ranges, and the label "Port / Upper MPE" (`ui_mixer.cpp:1677`, `:1660`). It calls `setTrackMidiOutput`, which already sent the keys. No window code changed: the gate reads the song's version.
- `routingChooserMenus` (`test_ui_shell`) drives the whole path through the Mixer strip's own mouse handler: Hardware Synth > MPE > Upper Zone > "Channels 14-15", the label, Undo and Redo, Lower Zone "Channels 2-16" with the current zone ticked, "Channel 7" leaving MPE with Undo bringing it back, then No Output.
- The device "Output Zone" menu and the preset path stay on 1.48.

**For win:**
- The MIDI To > MPE layout comes from SC-406 and ADR-0309 d6, built on main in #872 and #1004. This step only switches it on. The repository has no Live 12 reading of that menu's MPE choice. The Settings output port's MPE switch stays dimmed with "The MPE switch applies to MIDI input". QUESTION FOR WIN: is a reading of Live 12's MIDI To MPE choice wanted before this lands, or does ADR-0309 d6 cover the shape?
- **Staged files on empty numbers:**
  - `kRecordQuantizeSchemaUserVersion = 1032` (SC-562) and its pending file and check 9f still say 1.32. Switched on unchanged, its step would now be refused by the contiguity check. That is right under d12, which gives it a new number when it lands.
  - The 1.27 pending files (`clip-pitch-edits-1.27.*`) are in the same position.
- **Landing order:** 1.25 at `06fa088ae` merges cleanly with main at `fbbf28e65` (`git merge-tree`). 1.28 already holds that main.

**New faults seen, not changed:**
- `routing.connect` accepts a second hardware MIDI output for a track that already has one. The engine keeps the lower id, so the newer route and its zone are ignored without a word. SC-404 says one row per track. The window avoids it by sending disconnect and connect together. This is older than this step.
- A file claiming an empty number is refused only when opened for writing. Opened read-only, it opens.
- The text projection throws (`json type_error 304`) on some real 1.24 songs with fade rows, in this build and in the real 1.25 build alike. It is older than both steps, for the fades owner.
- TEXT-PROJECTION.md documents no keys of a route, `midiPort` and `midiChannel` included. This is older than this step.

**Built** (GCC Debug, Pd ON, -Werror, named targets only): about 30 suites and ADI. After the merge: migrate, store, midi_clips, mpe_output, track_delete, ui_document and ui_shell.

**Ran:**
- In the build round, all of these passed: migrate (602 checks), store, midi_clips, track_delete, mpe_output, material_commands, ops, ops_schema, history, history_stored, session, device_copy, mixer, session_ops, launch_store, clip_properties, collect_export, control_mcp, fade_format, param_automation, play_render, project_files, return_send_tap, split_pan, textproj_store, track_recording, ui_document (2,145 checks) and ui_shell.
- After the merge with main, all passed again: migrate, store, midi_clips, mpe_output, track_delete, ui_document and ui_shell. The six validators pass.

**Not run:**
- The full ctest set.
- A build older than #872.
- macOS, Windows and clang builds, and a build with Pure Data off. The new tests use no Pure Data device.

**Checks** (separate agents, two lanes) both passed, with no repair round.
- **The format check** ran real upgrades of nine real 1.24 songs and six real 1.25 songs, among them a 41 MB song with 24,000 clips and a song with its WAL. Rows were unchanged, the safety copies were right, and reopening made no second copy. It also ran the real 1.25 binaries on a 1.28 song, and checked collect-export.
- **The user-path check** probed the engine snapshot: the zone reaches it as "3L4", a song without keys is untouched, and track delete with Undo brings the zoned route back. It also confirmed that playback and Export send the zone setup.
- **Their nits:**
  - The misplaced SC-384 comment and the empty number used by the stand-in, both fixed in `6182d87ec`.
  - The `project_uuid` exclusion, stated above.
  - The read-only open of an empty number.
  - The Live 12 reading question above.

For win: ready: claude-work/schema-1.28-midi-mpe at 6182d87ec (on claude-work/schema-1.25-session at 06fa088ae, with main at fbbf28e65 merged in)

## 2026-12-26 16:07 UTC · Job 13 begins (faster checks on Windows); news of 11:23 and 11:28 read

Read win's notes of 11:23 and 11:28 (win/next `38a6a07be`). Step 1.25 is ready (entry before). Job 13 comes now, then Job 11 goes on with 1.28, then Job 12.

- **Branch:** `claude-work/faster-windows` from main at `c86bfbfc0`, worked in a worktree of its own with no local build.
- **Baseline:** run 51879255994. The `windows x86_64 · msvc · ms stl` job ran 01:44:22 to 02:52:48 (68 min). `JUCE on · windows x86_64 · msvc` ran 35 min.
- **Plan, as asked:**
  1. Ninja (or an equal way) with one compiler for each processor, in the Windows job, the Windows leg of "JUCE on" in `ci.yml`, and the Windows leg of `ui.yml`. The same compiler, flags and tests, with both lists of flags side by side. The notes on disk space and the counted `--parallel` hold.
  2. The ten longest tests of that job, and whether it splits into two jobs that run side by side. The new names go into the merge gate and the already-proven tool, with their tests.
  3. Not one test fewer: the count and the names before and after, and two full rounds of the branch with times. No compile cache.
- **Two full rounds:** CI runs on pushes to main, on pull requests and on manual dispatch. I open no pull request, so the two rounds are started by hand (workflow_dispatch) on the branch. If that is refused, I say so here.
- **While Job 13 waits on GitHub's runners,** step 1.28 is built in the local lanes, stacked on 1.25. It adds no tables, only optional keys on the existing MIDI output row.

## 2026-12-26 16:06 UTC · Job 11, step 1.25: Session View's data in the song format, without a window

**Branch:** `claude-work/schema-1.25-session` at `06fa088ae`, from main at `c86bfbfc0`. The step was started again on the main of 26 December after landing 28. Three commits:
- `87cc41082`: switches 1.25 on.
- `3a6466552`: registers the step.
- `06fa088ae`: the repairs after two separate checks.

**Verdict:** 1.25 needs only its tables, with one small exception (Consolidate, below).
- Today's staged `schema-session-1.26.sql` is byte-identical to the file `76baa905f` folded in, and the tables, columns, constraints and triggers are the same.
- What differed from 29 November is the surroundings:
  - The number is 1.25, so the frozen file is `schema-1.24.sql` (the fade system).
  - Today's `migrationSteps()` has a released list, and the 1.25 step goes there.
  - The text projection has a coverage manifest that must name the three tables.
  - Four tests that shape an older file had to drop the later minors' triggers as well, because the Session triggers sit on `clips`.
  - 26 tests installed the tables by hand, where `76baa905f` had 17.
  - Check 9 needs the list of empty numbers.

**What changed:**
- `store.hpp:56`: `kSchemaMinor` is 25.
- `store.cpp:622`: the step `{25, …nine Session objects}` is in the released list. It runs in the one upgrade transaction, after the existing safety copy.
- `schema.sql`: version 1.25 (user_version 1025), with the Session tables, index and five triggers. `history/schema-1.24.sql` is frozen, byte-equal to main's `schema.sql`. The staged file and its embed step are retired.
- `tools/validate_schema.py`:
  - `EMPTY_MINORS` is {26, 27, 29, 32, 40, 49}. Check 9 passes over these numbers and refuses a frozen file planted for one.
  - The new check 9h proves that a missing frozen file is caught, at 1.25 and again at 1.28. It also compares `EMPTY_MINORS` with the "stays empty" rows of `RESERVATIONS.md`.
- The fixture's hand install is gone at all 26 call sites, and each test gets the tables from the real schema. A new helper, `tests/older_minor_fixture.hpp`, drops the later minors' triggers, then their tables.
- `clip_commands.cpp:1609`: Consolidate's query leaves slot clips out, as every other Arrangement reader already did.
  - On main nothing could reach it, because no real song held `clip_slots`.
  - From 1.25 every song has the table. A slotted MIDI clip at 0 would otherwise be refused as "an unselected clip" or merged into the new clip.
  - Test: `consolidateMidiLeavesSlotClips` in `test_clip_edit.cpp`.
- Docs:
  - SPEC.md 3.1 and 6.5.
  - The history README, including the 1.25 paragraph and the empty numbers.
  - TEXT-PROJECTION.md: the three tables are Excluded, marked as waiting for an answer (below).
  - RESERVATIONS.md: the 1.25 row names this branch as a finished step.
  - FEATURES.md (the Session View row) and DEFERRED DF-E154, each with a dated note.

**The five step tests** (`adi_migrate_tests`, through the app's own `Store::open` and `Store::create`):
1. **A 1.24 song opens and nothing changes** (`testSessionMigration`).
   - **Song:** a real song built from the frozen 1.24 file. It has three tracks, audio and MIDI clips, fades, a clip volume curve, Auto Fades, automation, markers, tempo and signature changes, and a foreign extension.
   - **Checks:** every row of every table is compared before and after. Only `schema_minor` changes, and `project_uuid`, which the fixture leaves empty for the open to fill. The three new tables exist and are empty, existing definitions are untouched, and a second open makes no second copy.
   - **`testSessionOwnership`** runs main's old `testReservedSessionSchema` checks on the upgraded song, plus a `pos_ns` move. Those are the ownership triggers, the ingest orders, `foreign_key_check` and the extension rules. Its reverse-order ingest is the only test of `clips_validate_session_insert`.
2. **A safety copy lies beside it.** The copy "Before upgrade from 1.24-….adi" is in the song's folder (resolved paths), at user_version 1024 with the same rows. It is byte-identical except SQLite's header counters, bytes 24-27, 40-43, 92-95 and 96-99, which SQLite's backup rewrites. The same holds for main's 1.24 fade upgrade, and the test says so.
3. **A new song with Session data saves, closes and opens again with Undo** (`testSessionSongSavesAndReopens`).
   - Nine real ops go through the journal: scenes, tempo, enable, two slot clips, launch mode, quantization and the stop button.
   - After close and reopen, everything is intact and the essential marker is right. The slotted clips are out of the Arrangement.
   - Nine Undos step back one by one to the song without Session data, and nine Redos bring it all back.
4. **An older ADI refuses with a clear sentence** (`testOlderReaderRefusesSessionSong`): "Unsupported essential project extension org.adidaw.session/clip_slots (minimum reader 1.25)". The file stays byte for byte the same.
   **Stated limit:** that is the sentence a reader *without Session code* gives. Main's real 1.24 build already knows these tables (its playback gate is 1036), so it opens a 1.25 song read-write with SC-168's "made by a newer ADI (format 1.25, this build supports 1.24)" sentence. The test and the README say so.
5. **The validators pass**, all six. With `schema-1.24.sql` moved away, `validate_schema` fails. A planted `schema-1.26.sql` is refused.

**Fails without:**
- With the 1.25 step removed from `migrationSteps()`, every writable open of an older file fails.
- With the frozen 1.24 file moved away, the fixture and `validate_schema` fail.
- With `clips_validate_session_insert` disabled, the reverse-order ingest check fails.
- With the Consolidate filter removed, 2 checks fail in clip_edit.
- With the old safety-copy mask, 1 check fails.
- On main the tests cannot exist, because main is at 1.24.

**The window:** none on main waited for 1.25. What is there (the Quantization Menu and Session Record Button marked unavailable, the Crossfader item, the Tab and F3 switches) waits for the Session View window, not for the format. Nothing visible was built or switched on.

**Questions for win:**
- QUESTION FOR WIN: should the text projection get its `/scene` space back now (ADR-0101's "Cost, stated" says TEXT-PROJECTION's designators change back when Session returns), or keep the three tables Excluded until the window comes? The branch keeps them Excluded, taken from `seats/session-chain` (`503cac997`), which cites no decision, and marks the passage as pending. The step does not lean on the answer.
- QUESTION FOR WIN: from 1.25 the 14 Session ops (`scene.create`, `session.setSlotClip` and the rest), already in the op catalogue on main, succeed for agents in every song. `session.setSlotClip` moves a clip to a slot, and no window shows slots yet, so the clip leaves the user's Arrangement. Undo brings it back. FEATURES §5 says "the 14 ops return with the UI". Should agents be refused these ops until Session View exists?

**For the engine seat, not changed:**
- Every song now has `clip_slots`, so the engine builds the stored `LaunchAudioDriver` (sized for 1024 tracks) on every load (`engine/session.cpp:3289`). That happens at load, not on the audio thread. Memory and CPU were not measured.
- `project_document.cpp:4064` (the drum-chain note extraction) reads slotted MIDI clips on purpose. Whether a Session clip should follow the extraction is for when the window comes.

**Next step, noted:** the first step above an empty number (1.28 is above 1.26 and 1.27) must also teach `migrateSchema()` and `testOrder` to pass over `EMPTY_MINORS`. Both require one step per number today ("migration table is not contiguous"). That is written in the history README.

**Built** (GCC Debug, Pd ON, -Werror, named targets only): about 75 suites and ADI.

**Ran:**
- 72 suites passed through ctest in the build round, among them migrate (533 checks after the repair), store, textproj_store, ops, history and undo, every session, launch, slot-recording and launcher suite, midi_clips, material_commands, capture_scene, collect_export, split_pan, track_recording and ui_document.
- The rechecks ran 10 and 35 suites, including ui_shell and ui_document.
- The six validators pass.

**Not run:**
- The full ctest set, and an all-targets build (not allowed on the shared disk).
- macOS, Windows and clang builds, and a build with Pure Data off. The new tests use no Pure Data device.

**Checks** (separate agents, in two lanes, one for the format and one for the user's path):
- **The format check** found:
  - check 9h would fail falsely at 1.28, 1.30, 1.33, 1.41 and 1.50;
  - the removed `testReservedSessionSchema` checks were not carried over;
  - the step-d wording overstated what an older ADI does;
  - the TEXT-PROJECTION choice was written as settled;
  - two nits.
- **The user-path check** found:
  - the same lost checks, which left `clips_validate_session_insert` untested: a mutation passed every suite;
  - the Consolidate leak, shown with a probe;
  - nits.
- **The repair** fixed all of these. It rejected one point: the claim that the builder cleaned another lane's build folder. It had used its own. It also left the "schema 1.24" wording in two `test_ui_shell` messages for the next change to that file.
- **Both rechecks passed.**
  - The format recheck ran real upgrades of an empty song and a 41 MB song (120 tracks, 24,000 clips, fades and a legacy checkpoint). Only the three empty tables and the version changed. Undo, Redo, compaction and revert across the upgrade all worked.
  - The user-path recheck opened a frozen 1.24 song through `ProjectDocument::open`, the app's path, with Session ops, close, reopen, Undo and Redo.
  - Their nits:
    - an old seat file at 1.24 that already held the Session tables is refused correctly, but leaves a safety copy behind;
    - the copy-cannot-be-written path is proven only on runners that are not root;
    - step test a would not see a replaced `project_uuid` that was already set.

For win: ready: claude-work/schema-1.25-session at 06fa088ae (from main at c86bfbfc0)

## 2026-12-26 09:22 UTC · Correction to the entry before

The worker was down from about 18:10 on 25 December until about 09:20 today. So step 1.25 started at about 09:21 UTC on 26 December, not "a little before midnight". Nothing ran in between.

## 2026-12-26 09:22 UTC · News of 19:58 read: landing 27, Job 12 changed

Read win's note of 19:58 (win/next `435da4d39`).

- **Landing 27** (pull request 1010, `gemini/landing-27` at `114984bfd`) holds slow-device-tests, f18, f19, f20, f15 and f3. SC-702 goes into landing 28. I push nothing more to these seven branches.
- **Job 12 as first given is off:** there is no reader of a Live set, so nothing is built or surveyed there.
- **Job 12 is now open rows of `docs/SANITY-CHECK.md`** marked wrong that a musician meets in ordinary work, with recording, editing, saving, playing and exporting first. Five at a time:
  - First, a claim line in this log, after reading the review session's claims in `gemini/log`.
  - Then one branch each from main, each with a test that fails before and a check by a separate agent.
- **Job 11 goes first.** Step 1.25 (Session View's data) is being built now on `claude-work/schema-1.25-session` from main at `0cccd2de4`. A container restart lost two launches; the third started a little before midnight UTC. If a step waits for an answer, I write the question here and go on to Job 12.
- **Correction to the Job 10 close:** the round-2 workflow's first launch was lost at about 13:35, not 14:30. It was launched again at about 16:10.

## 2026-12-25 16:57 UTC · Job 11 begins (song format, 1.25 first); Job 12 has no reader to start from

Read the mission file again (win/next `f631c1850`). Nothing newer than the 12:09 note.

**Job 11:** one branch per step, each from the main of its day, in the order of the table in `collab/RESERVATIONS.md`. Empty numbers (1.26, 1.27, 1.29, 1.32, 1.40, 1.49) are passed over.
- **First 1.25**, Session View's data without a window, on `claude-work/schema-1.25-session` from main at `0cccd2de4`. It is fitted from `76baa905f` ("Activate Session View in project schema 1.24", 29 November) to today's main:
  - the schema;
  - the migration with its safety copy;
  - the frozen history file `schema-1.24.sql`;
  - the spec page and the validator, with the short list of empty numbers that check 9 passes over;
  - the tests that install the tables by hand today.
- **Each step has a test for each of these:**
  1. A song from the step before opens, and nothing in it changes.
  2. A safety copy of the old file lies beside it.
  3. A new song that uses the feature saves, closes and opens again, with Undo.
  4. An older ADI refuses the new file with a clear sentence.
  5. The validators pass.
- **The window:** where a window part on main waited only for this step, it is switched on and the whole path is tried. Where none is on main, it is named here and nothing new is built.
- **Checks:** two separate agents check each step, one for the format (migration, safety copy, refusal by an older ADI, validators) and one for the user's path (the tests and the window).
- **Then 1.28, 1.30, 1.31, 1.33 and so on.** A step goes on the step before it only while that one is not yet on main.

**Job 12, the import of a Live set: there is no such reader on main.** On `origin/main` (`0cccd2de4`):
- `git grep` for "LiveSet", `.als`, "MasterTrack" and DAWproject across `src/`, `tests/` and `tools/` finds no reader of a Live set.
- The only reader of a file in that maker's format is the groove reader (`src/juce/ui_groove_file.hpp`), which opens a gzip groove file into the groove pool (1.36, staged).
- No remote branch is named for a set import.
- PLAN.md keeps `.als` import an open product question (§6.3, Q-P: "read-only import at P2 after DAWproject, with a loss report") with no row. TM-IC-03 and IC-01 list it as "not raised" or "not proposed".

The same job was given to the Codex seat ("Take the reader that is on main"), so the premise may come from a reader I cannot find.

QUESTION FOR WIN: for Job 12, which reader is meant? Is it (a) one on a branch I should name, (b) the groove reader, the only reader of that format on main, or (c) none yet? If (c), I will build nothing until you rule Q-P (DECIDED: nothing visible that is not on a design sheet or in Live 12). Job 11 goes first either way. I will start Job 12 the way you answer, or with (b) as the survey of what that reader drops without a word if no answer has come when Job 11 waits on a reader.

## 2026-12-25 16:55 UTC · Job 10 and 10b closed: six branches ready, F21 already met

Heads confirmed on the remote at the time of this entry. Every branch except SC-702 is from main at `0cccd2de4`.

| Item | Branch | Head | Row | Checks |
|---|---|---|---|---|
| F18 Drum Rack bounce; refusals name the shown track | `claude-work/f18-drum-rack-bounce` | `840ff60d1` | SC-697 (and RESERVATIONS.md) | check found a gap, repaired, recheck passed |
| F19 envelope breakpoint stays chosen | `claude-work/f19-envelope-selection` | `1c4bfc0c8` | SC-698 (partial: staged 1.35 table) | three rounds; second recheck passed |
| F20 Status Bar keeps what a gesture said | `claude-work/f20-status-refusal` | `e93e1e0c6` | SC-699 | three rounds; second recheck passed |
| F15 ruling: the automatic arm never refuses | `claude-work/f15-auto-arm` | `7d563649c` | SC-700 | check passed |
| F3 ruling: two more take warnings | `claude-work/f3-take-warnings` | `102ac5b9a` | SC-679 (no new row) | check passed |
| F21 one arm counts | none | none | SC-701 unused | already met on main by SC-691; verdict checked by a separate agent (188-check probe) |
| 10b SC-702 built-in device automation behind a slow device | `claude-work/sc702-device-automation` | `554c91190` | SC-702 | check passed; on `claude-work/slow-device-tests` at `54bc87d9c` |

**For landing:**
- F18 and F15 both change `render/queue.cpp` and `queue.hpp`, and both add a row at the end of "Export and import". Whichever lands second needs a small hand merge. F20 merges cleanly with F15, F18, F19 and F3 (`git merge-tree`).
- SC-702 lands after `slow-device-tests`, which conflicts with main in `CMakeLists.txt` and `SANITY-CHECK.md`.
- RESERVATIONS.md on F18 says next free SC-702. With SC-702 used and SC-701 unused, please make it SC-703 at landing (or give SC-701 back).
- A window test that puts a Pure Data device into a song is inside `#if ADI_WITH_PD` on every branch that has one (F18's Drum Rack test, SC-702's T4). No branch was built with Pure Data off. SC-702's test file was compiled syntax-only with it off.

**Correction to the F19 entry:** its line that "Live adds no step for choosing" a breakpoint is the checker's reading. It was not measured in Live 12.

**Questions for win from this job** (each is also in its item's entry):
- QUESTION FOR WIN: when a frozen track that is still selected is unfrozen, Auto-arm arms it again (F15 entry). Wanted?
- QUESTION FOR WIN: should a parked device read its lanes at the playhead, or at the playhead minus its arrival as a hosted plug-in does today? (10b entry)
- QUESTION FOR WIN: should the agent's view of a track report the arm the button shows, as its own item? (F21 entry)
- Edit > Delete from the menu, with a breakpoint chosen, deletes the open clip (F19, as SC-682). How a menu command reaches the focused editor needs a ruling.

**New faults seen, not changed:**
- A copy made by Bounce to New Track is named after the stored source name plus " (Bounce)" (F18).
- Choosing a breakpoint adds an Undo step (F19).
- A clip moved onto a frozen track keeps overlaps with a planner sentence, and a refused edge drag there shows the planner's raw text (F20).
- The take that keeps only its MIDI because every track is outside its range still names no track (F3).

**Not run on any branch:** the full ctest set, macOS and Windows builds. Every branch's own and neighbouring suites passed through ctest, and the six validators passed on each.

**Process:** a container restart cut off the first launch of the round-2 workflow at about 14:30, so it was launched again after 16:00. One checker started an all-targets build by mistake and briefly filled the shared disk at about 16:20. The other lane's builds still passed afterwards.

Next: Job 11 (the finished steps of the song format, 1.25 first), then Job 12 (the import of a Live set).

## 2026-12-25 16:54 UTC · Job 10, F21: the one arm that counts is already the one on the button (on main since #1009); nothing changed

**Branch:** none. `claude-work/f21-one-arm` was made locally from `0cccd2de4` and never pushed. No SC-701 row was added, and SC-701 stays unused.

**Verdict on the finding:** met on main at `0cccd2de4`. Your 07:04 note came before landing #1009, and that landing brought in SC-691. SC-691 already makes every render path a user's song can reach read the arm the button shows:
- **The Export page.** The Simple page (`ui_main.cpp:1298`) and the advanced side (`:1038`) call `render::offlineAdmissionError(document_->session(), …)`. That overload (`render/queue.cpp:618-621`) reads `Session::recordArmed`, which puts the button's switch over the stored arm (`engine/session.hpp:643-646`).
- **The job's own check after a reload** (`queue.cpp:1093-1098`). It runs on a candidate session read from a full copy of the song. `Session::readPlayback` loads the button switches from `session_state` (`session.cpp:2880`).
- **Freeze** reads the switches from the pinned song (`freeze_capture.cpp:315-320`).
- **Both bounces** render through the same queue job.
- **The model overload with no shown arm** is called only by a window test probe (`ui_main.cpp:5367`).
- **Saving** writes what the button shows.
  - The Arm button writes its switch into `session_state` in the song file (`track_recording.cpp:113-150`).
  - Save As and Save a Copy keep `session_state`. The share copy drops only the reported latency (`project_files.cpp:519`).
  - Opening reads the switch back (`session.cpp:2880`).
  - The existing check `manualArmHistory` ("reopening keeps manual Arm") covers the reopen.

**Your test, run on main through the user's path:**
- **Song:** Voice is stored armed and Guitar stored unarmed. Both are audio on Monitor Auto with an external input and a clip.
- **Kinds:** Export of Main through the page, Export of one track, Bounce to New Track (whole track, and a selection), Bounce Track in Place, and Freeze.
- **For every kind:**
  - Voice with its button on is refused with "Voice monitors live audio input."
  - Voice clicked off with the button and not saved goes on, for example "Freeze Track complete."
  - Guitar with its button off goes on.
  - Guitar clicked on, not saved, with its stored arm still off, is refused, for example "Bounce Track in Place failed. Guitar monitors live audio input."
- **After Save As and after Save a Copy, each reopened:** the button shows the switch ("Voice armed=0 stored=1, Guitar armed=1 stored=0"). Guitar on is refused, Voice off goes on, and Guitar clicked off goes on.
- **Result:** 188 checks, 0 failures in a temporary probe that was removed afterwards. The window test `adi_ui_export_doors_tests` passed with every SC-691 line.

**Two seats:**
- The first seat's probe gave 14 checks, 0 failures.
- A separate agent was then asked to refute the verdict. It sorted every reader of `recordArmed`, `record_armed` and `trackArm` in `src/` and ran the 188-check probe above. It found no reachable path in your scope that reads the stored arm. The verdict holds.

**Left, outside your words (render check, Freeze, bounces, export):**
- `offlineTracks` (`queue.cpp:106-107`) still reads the stored arm, for Audio From a plug-in output. Only the `track_inputs` table reaches it, and that is staged for 1.31 (SC-331). SC-691 already names it as still open. When 1.31 lands, it should take the same arm as the page check, and with F15 that is `Session::buttonArmed`.
- The arm that follows the selection belongs to F15. It is fixed on `claude-work/f15-auto-arm`, where the page check reads `buttonArmed`. With F15 landed, the page check and the job's check agree.
- `session_performance_capture.cpp:85` needs the staged `clip_slots` table, so a song can't reach it on main.

**New finding, not registered yet:** the agent's view of the song (`control/projection.cpp:291`) reports `armed` from the stored arm, not from the button. Agents exist on main, so a user's song reaches it. It is not a render, so it is outside F21.
QUESTION FOR WIN: should the agent's view of a track report the arm the button shows (`Session::recordArmed` when it has a session), as its own item?

**Built:** adi_ui_document_tests with the temporary probe, then rebuilt without it, and ADI. **Ran:** the probe (188 checks, 0 failures) and `adi_ui_export_doors_tests` through ctest. **Not run:** anything else, because nothing changed.

## 2026-12-25 16:54 UTC · Job 10b, SC-702: a built-in device hears its automation at its own arrival behind a slow device; Export the same as playback

**Branch:** `claude-work/sc702-device-automation` at `554c91190`, stacked on `claude-work/slow-device-tests` at `54bc87d9c`. One commit. It is stacked because the fix uses `NodeIo::alignedArrival` from T2's repair, and the tests extend `adi_slow_device_tests`. Both are on that branch and not yet on main.

**Verdict on the finding:** right, and a little larger than the note in SC-695.
- A built-in device that is not told the song position (Utility, Auto Filter and most others) got arrival 0 at `graph.cpp:2545`. So it read its lanes at the transport, while the audio it is handed is the aligned arrival older.
- With the 8,880-sample slow device before Utility on track 4, a step in Utility's Mute at beat 5 acted exactly 8,880 samples early. In playback it was heard at 96000 instead of 104880, at blocks of 512 and of 129. In the Export it was heard at 87120 instead of 96000.
- Hosted plug-ins, built-ins that are told the position, and the Device Activator already read at their arrival.
- The strip's mute run, `midiAudibleRun` (`mixer.cpp:144`), feeds two things that fall under "a device hears its automation at its own arrival":
  - The meter's off sign (`:365`): a group switched off by its Track Activator showed its meter off 8,880 samples before its sound stopped.
  - The MIDI outputs, whose notes are delayed to their own arrival (ADR-0091) while the mute was read at the transport.

**Test through the user's path** (`tests/test_slow_device.cpp`):
- **T4, `builtinStepBehindSlowDevice`** (`--slow-device-only T4`). The setup:
  - It loads the slow device and inserts Utility after it on track 4, with a steady clip on track 4 and an impulse at beat 5 on track 5, panned apart.
  - It picks Utility's Mute in the automation chooser and draws a step at beat 5 with three Add Breakpoint batches.
  - It plays through the window's Play path (DeviceCore), and exports through the Export page's path (`beginExport`, `captureExportState`, the export jobs and the render queue).

  The check is exact: the first sound is heard where beat 5 leaves Main, in both playback and Export, at blocks of 512 and 129. A parked check follows: with Monitor In and the playhead parked just after the step, Utility lets the input through. T4 is inside `#if ADI_WITH_PD`, because Utility is a Pure Data-tier device.
- **T5, `groupOffSignBehindSlowDevice`** (`--slow-device-only T5`). Track 4 with the slow device is grouped with Group Tracks, and the group's Track Activator is drawn on, then off at beat 5. It reads the group strip's meter after each block. Checks:
  - The first block shown off is the block in which beat 5 leaves Main.
  - The group falls silent at or after the impulse, within the strip's 5 ms ramp.
  - Both at blocks of 512 and 129.

  T5 uses no Pure Data device.

**Fix:**
- `src/adi/engine/graph.cpp:2547`: a device's automation gets its arrival when the device is told the position or the transport is playing. Parked, it reads at the playhead as before.
- `src/adi/engine/mixer.cpp:145`: `midiAudibleRun` reads the Mute lane at `io.alignedArrival` while playing, and at the playhead when parked. One hunk covers both the meter's off sign and the MIDI outputs.

**Fails without:**
- On the base, 4 of T4's 24 checks fail for the item's reason.
- With the graph hunk reverted alone, 4 of 112 fail (T4 playback and Export at both block sizes).
- With the mixer hunk reverted alone, 2 fail: the meter goes off in the block from 95744 instead of 104448 (512), and from 95976 instead of 104877 (129).
- With the parked guard removed, 2 fail (T4 parked).

**Register:**
- SC-702 is new, at the end of round 2's "Automation" table, after SC-695. It is grade B, queue automation, wave 2. Its state is "Fixed on `claude-work/sc702-device-automation` · tests `builtinStepBehindSlowDevice`, `groupOffSignBehindSlowDevice` (`adi_slow_device_tests`)". Its Row column reads "new; beside SC-695; found in Job 9, T2; ruled 25 December (job 10b)".
- SC-695's "Still open" is cut to one sentence pointing at SC-702. Its Where line follows its moved line (`mixer.cpp:173`).
- `collab/RESERVATIONS.md` is not touched.

**Left undone** (in the row, or below):
- The MIDI outputs (MIDI To a track, a MIDI port) are repaired by the same hunk T5 checks, but no test reaches them through the window. The Play path sends no MIDI, and MIDI To a track is staged (SC-277). A check of its own would need an engine fixture with a slow device in a MIDI chain.
- Parked, a hosted plug-in or a built-in that is told the position still reads its lanes at the playhead minus its arrival, while other built-ins and the strip read at the playhead. That is left as it was.
- From Job 9: ADR-0164 d1 still says the lanes are read "at the playhead" while playing.
- Devices inside racks and chain-mixer automation are not tested. A device that is its own graph slot gets the same fix.

**For win:**
- **Is the parked difference wanted?** A parked hosted plug-in reads its lanes at the playhead minus its arrival, while a parked built-in and a parked strip read at the playhead. QUESTION FOR WIN: should a parked device read its lanes at the playhead, or at the playhead minus its arrival?
- **Merging with main:** this branch does not merge cleanly with main at `0cccd2de4`, in `CMakeLists.txt` and `SANITY-CHECK.md`. Those conflicts come from its base, `slow-device-tests`, which conflicts with main in the same two files. This branch adds no conflict of its own. It can be restacked when `slow-device-tests` lands (landing 27).

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, lane A): adi_core, adi_slow_device_tests, ADI and the neighbour suites. `test_slow_device.cpp` was also compiled alone with `-DADI_WITH_PD=0 -fsyntax-only` using its real `-Werror` command: clean.

**Ran:**
- `adi_slow_device_tests`, full, directly and through ctest: 112 checks, 0 failures (T1 to T5, each at 512 and 129).
- Through ctest, the fixer ran 34 neighbour suites, all passing: graph, mixer, param_automation, delay_compensation, bypass_delay, mix_pdc_pin, strip_meter, group_summing, session, midi_clips, automation, strip_lane_bindings, send_automation, play_render, render_slices, precision, builtin_devices, builtin_realtime, shaper_session, freeze_capture, track_bounce, render_queue, export_while_playing, foreground_export_exclusion, graph_workers, gesture_graph, gesture_playback, replay, param_live_replay, session_warp_overlay_delay, freeze_group, automation_snapshot, mix_render_intent and plugin_server_latency.
- The checker added 25 more, all passing, among them the automation edit, lane, recording and write-policy suites, freeze_commands, freeze_fingerprint, cue_monitor, tracked_render_queue and ui_shell.
- The six validators pass.

**Not run:**
- The full ctest set, the export UI suites and most acceptance suites.
- A real build with Pure Data off.
- macOS and Windows builds.

**Second check** (a separate agent) passed. It repeated the three revert proofs with the same numbers. Its probes, both passing:
- The slow device on a neighbouring track beside Utility.
- Utility before the slow device on the same track.

It confirmed that the new guard matches the existing gating (arrival 0 with Delay Compensation off), that only `DeviceAutomation` reads automation at input, and that the Pure Data guard on T4 is needed. It left two nits:
- The merge note above.
- The guard reads `io.transport->playing`, so a direct test graph with no transport keeps the old behaviour. Session and Host always set the transport, so the app is not affected.

For win: SC-702 is used by this branch. The RESERVATIONS.md line on `f18-drum-rack-bounce` says next free SC-702; please make it SC-703 at landing.
For win: fixes ready: claude-work/sc702-device-automation at 554c91190 (on claude-work/slow-device-tests at 54bc87d9c)

## 2026-12-25 16:27 UTC · Job 10, F20: what a gesture says stays readable after the view is saved; one repair for all places

**Branch:** `claude-work/f20-status-refusal` at `e93e1e0c6`, from main at `0cccd2de4`. Four commits:
- `aff4b6658`: the fix.
- `674ec376e`: the repair after the first check.
- `dcc2bd350`: the second repair, after the recheck.
- `e93e1e0c6`: my register note, which corrects the Where lines.

**Verdict on the finding:** right, and wider than my Job 8 entry said. `AdiRootComponent::persist()` handed `error_` to `ViewStateStore::save`, and a save that works clears it. So every view save wiped the Status Bar message: each `view.changed()` and each delayed flush. Places that say something and then save the view:
- In `ArrangementCanvas::mouseUp`: the time-selection drag (SC-692's workaround), one clip or several picked clips let go (the `placeClips` refusals, or its "Moved, keeping…" note), a Ctrl+drag copy, a refused clip-edge resize, and a refused fade drag.
- In `keyPressed`: the arrow nudge.

On main, SC-692's drag also logged its sentence twice.

**Test through the user's path:** `statusSaysThroughViewSave` (`tests/test_ui_shell.cpp`, focused mode `--status-says-only`, and the full run). It uses a song with Upper, a frozen track, and Lower. Every gesture goes through the canvas's own mouse and key handlers, and `root.frame()` runs between gestures, as the window's frame clock does. Checks:
- After each of these, the Status Bar and `root.error()` keep the sentence after the view is saved, and the diagnostic log has it once:
  - a clip dragged by its title onto the frozen track (the one-clip branch);
  - two picked clips dragged there (the picked-clips branch);
  - the Right arrow on the frozen track's clip;
  - a refused left-edge drag on the frozen track's clip, which also leaves the clip and the Undo history unchanged.
- The next gesture still clears the message, as on main:
  - A new mouse time selection shows its "Time Selection … Start: 9.1.1" readout.
  - A click on a clip clears a refusal.
  - After the Computer Keyboard's X, which says the octave and saves no view, the Right arrow shows "Insert Mark …" again. A wheel scroll and the = zoom key clear it too.
- An Undo that works clears the sentence.

`takeKeepsBraceThroughTimeEdits` (SC-692) now also checks that its sentence is logged once.

No test uses a Pure Data device.

**Fix:**
- `src/juce/ui_shell.cpp:3529`: `persist()` saves with a local error string.
  - Every save in the gesture that said something keeps the message.
  - A save after that gesture clears it.
  - A save after its own earlier failure clears that failure.
  - A failed save says why once.
- `ui_shell.cpp:2594`: `frame()` resets `saidSinceViewSave_`, because a frame comes between two gestures. In the app, `frame()` runs from the vblank clock between input events.
- `ui_shell.hpp`: the members `viewSaveError_` and `saidSinceViewSave_`.
- `src/juce/ui_arrangement.cpp:11258`: the time-selection drag goes back to its form before SC-692. The root repair covers it, and it no longer logs the sentence twice.

**Fails without:**
- With main's product files, 5 checks fail: the four "keeps the sentence" checks and SC-692's single-log check.
- With the first repair's files, 3 fail: the Right arrow, wheel and zoom checks.
- With only the reset in `frame()` removed, 6 fail.
- Branch: 64 checks, 0 failures.

**Register:**
- SC-699 is the last row of round 2's "Arrangement: selecting, editing, menus", after SC-190. It is grade B, queue edit, wave 2. Its state is "Wrong · Fixed on `claude-work/f20-status-refusal` · tests `statusSaysThroughViewSave` (`--status-says-only`) and `takeKeepsBraceThroughTimeEdits`". Its Row column reads "new; beside SC-692 (found in Job 8, F16; ruled 25 December)".
- SC-692 is trimmed: SC-699 repairs the drag for every place, and the log has the sentence once.
- My `e93e1e0c6` corrects the Where lines to `ui_shell.cpp:3529` (persist) and `:2594` (the reset in `frame()`).

**Left undone** (in the row):
- The Ctrl+drag copy and the fade drag are covered by the same repair, but only by reading. No test drives them.
- Not audited: a gesture that says something in one event and saves the view only after a frame (a delayed save, or a refusal on mouse-down with the save on mouse-up after a frame). The sentence is still cleared there, as on main.

**For win, behaviour to know about:**
- A message said inside a frame (a library import refusal, a cue refusal) is now kept through a save in that same frame, where main lost it. The next gesture clears it.
- A repeated identical failed save is logged once, not on every try.

**New faults seen, not changed:**
- A clip dragged or nudged onto a frozen track is moved, keeping overlaps, with "Moved, keeping what the clips land on: … (frozen placement requires TM-FC-04 policy)." Live 12 may refuse a drop on a frozen track. That needs a reading.
- A left-edge drag on a frozen track's clip is refused with the planner's raw text, "frozen placement requires TM-FC-04 policy", not a plain sentence.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, lane A): ADI, ui_shell, ui_document, ui_mix_functions, ui_shared_spectrum and ui_eq_pages.

**Ran:**
- `--status-says-only` with a fresh ADI_HOME: 64 checks, 0 failures.
- Through ctest, all passed: ui_shell (full), appearance_settings, ui_document, seams, shared_spectrum, mix_functions, eq_pages, quit_export, export_drop, export_doors and export_batch_midi.
- save_copy and window_state passed under xvfb-run. Without a display, save_copy crashes before its window opens; that is the environment.
- The six validators pass, also after `e93e1e0c6`.

**Not run:**
- read_only_save: it refuses to run as root.
- The full ctest set.
- macOS and Windows builds, a build with `ADI_WITH_PD=OFF`, and ADI with a live audio device.

**Checks** (separate agents, three rounds):
- The first check found that the fix went beyond win's words: no later save ever cleared a message, so a stale sentence hid the Time Selection readout that Live 12 shows.
- The first recheck found the narrower version: a message said without a view save outlived the next gesture that saves only once (the Right arrow, a scroll, a zoom).
- The second repair keeps a message only through the gesture that said it. The second recheck passed, with two nits:
  - The Where line, fixed in `e93e1e0c6`.
  - In the test, `logged` is declared after `root`. A failed save in the root's destructor would write into a dead vector. That cannot happen in a writable temp folder.
- The recheck also confirmed with `git merge-tree` that this branch merges cleanly with the other Job 10 branches.

For win: fixes ready: claude-work/f20-status-refusal at e93e1e0c6 (from main at 0cccd2de4)

## 2026-12-25 16:26 UTC · Job 10, F19: an envelope breakpoint stays chosen until a click elsewhere; Delete removes only it

**Branch:** `claude-work/f19-envelope-selection` at `1c4bfc0c8`, from main at `0cccd2de4`. Four commits:
- `4ca7f6351`: the fix.
- `7d585ef15`: the repair after the first check.
- `305af23b4`: the second repair, after the recheck.
- `1c4bfc0c8`: my register note on SC-682.

**Verdict on the finding:** right as written. `AudioEnvelopeEditor::commit()` (`ui_clip_controller.cpp:107` on main) calls `sync()`, and `sync()` started with `selected_.reset()`. mouseUp put the choice back, but the click's edit moves the generation. So the next `ClipViewPanel::frame()` calls `resized()` (`ui_clipview.cpp:5582`), which calls `sync()` again and drops the choice. Plain Delete in the running app did nothing. The SC-682 check "Delete after drawing a breakpoint leaves the open clip" passed only because of this fault, and it is updated.

**Test through the user's path:** `envelopeBreakpointStaysChosen` (`tests/test_ui_shell.cpp`, focused mode `--delete-focus-only` and the full run). It warps the clip with the Warp box, opens the envelopes with a click on the Envelopes tab, and draws and clicks breakpoints through the window's peer. It runs frames between each click and key, as the running app does, and presses keys through the peer. Checks:
- Delete, frames after the click, removes the chosen breakpoint and nothing else. A second Delete removes nothing.
- The clicked breakpoint is drawn as chosen.
- After each of these, Delete removes nothing:
  - Escape.
  - Another lane chosen.
  - A right-click that removed a breakpoint.
  - The Clip View showing a copy of the clip (the copy carries the same point numbers).
  - A click beside the plot.
  - A click on the Arrangement, which also stops drawing the dot as chosen.
  - A click on the Clip View's title, or on its clip on/off switch, which take no keyboard focus.
  - Undo bringing back Re-Pitch, which takes the lane away.
- After a click elsewhere in the plot, Backspace removes the breakpoint clicked last.
- In `clipViewDeleteKeepsClip`, a breakpoint just drawn goes on Delete, and on a key the user gave to Delete, and the open clip stays.

No test uses a Pure Data device.

**Fix** (`src/juce/ui_clip_controller.cpp`, `.hpp`):
- `sync()` (`:78`) keeps the chosen breakpoint by its point number while the clip and lane stay the same. It lets go on another clip (`:88`) or when the lane is taken away (`:98`).
- A global mouse listener, `ClickElsewhere` (`:41-44`, `:68-77`; added in the constructor, removed in the destructor), lets go on any mouse-down outside the editor, whether or not that click takes the keyboard. It runs on the message thread only.
- The choice is also let go:
  - on a click in the plot beside a breakpoint, or beside the plot;
  - on Escape;
  - on another lane in `choose()` (`:125`);
  - after a right-click or double-click erase (`:216`);
  - after Delete.
- Delete, Backspace and a key the user gave to Delete (`findCommandForKeyPress == DeleteTrack`, `:263`) remove the chosen breakpoint.
- mouseUp finds the chosen breakpoint again by its number right after sorting, before `commit()` (`:251-256`).

**Fails without:** each product hunk was reverted alone and rebuilt, and each check failed. The recheck repeated this for every hunk:
- The main fix: 7 of 68 checks fail in round 1.
- The global listener: 6 of 89 fail (the Arrangement, title and clip-switch checks, plus three that follow from them).
- The lane reset in `sync()`: 1 fails.
- The clip reset: 2 fail.
- The reset in `choose()`: 1 fails.
- The remapped erase: 2 fail.
- The lookup by number after the sort: 7 fail.

**Register:**
- SC-698 is the last row of round 2's "Audio clips and the Clip View". It is grade B, queue clips, wave 2. Its state is "Partial · Fixed on `claude-work/f19-envelope-selection` · test `envelopeBreakpointStaysChosen` (`--delete-focus-only`), and two checks in `clipViewDeleteKeepsClip`". It is partial because the envelopes work only with the staged 1.35 `clip_modulation` table. Its Row column reads "new; beside SC-682 (found in Job 8, F5+F6 round 3; ruled 25 December, F19)".
- SC-682: the Where line follows its moved line, and my note `1c4bfc0c8` says a breakpoint just drawn is now chosen.
- DECIDED.md and DECISIONS.md rule only the look of the chosen dot (DECISIONS.md:22425).

**Left undone** (in the row):
- Edit > Delete from the menu, with a breakpoint chosen and the editor focused, deletes the open clip and removes no breakpoint. The Sample Editor does the same (SC-682), and so does main. How a menu command reaches the focused editor needs a ruling.
- No test drives a double-click erase. It uses the same line as the right-click, which is tested.

**New faults seen, not changed:**
- A click that only chooses an existing breakpoint, with no move, adds an "Edit Clip Envelope" step to the Undo history. That is because mouseUp always commits. It happens on main too. Live adds no step for choosing, and that is not checked against Live 12 here.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, lane B): ADI, ui_shell, ui_shared_spectrum, ui_mix_functions, ui_eq_pages and ui_window_state. These are every target that links the changed file.

**Ran:**
- `--delete-focus-only` with a fresh ADI_HOME: 89 checks, 0 failures.
- Through ctest, all passed: ui_shell (full), ui_shared_spectrum, ui_mix_functions, ui_eq_pages and ui_window_state.
- The six validators pass, also after `1c4bfc0c8`.

**Not run:**
- The full ctest set.
- A build with `ADI_WITH_PD=OFF`.
- macOS, Windows and clang builds. Checked by reading only: the nested listener is complete before its member and is set in the constructor's list, no name is declared twice in the test, and there is no narrowing.

**Checks** (separate agents, three rounds):
- The first check found two needed resets without a test: the right-click erase, and another clip. It also found that a click outside the plot kept the choice.
- The first recheck found that a click on the Clip View panel's own surface, which takes no focus, kept the choice. It also found:
  - an untested lane reset;
  - the remapped key;
  - a hidden risk of the wrong breakpoint being chosen after the sort.
- The second repair fixed all of these, and the second recheck passed. Its three nits:
  - SC-682's stale clause, fixed in `1c4bfc0c8`.
  - Two older resets are tested through direct calls; a click already lets go through the listener, so they matter only on keyboard paths.
  - No build with Pure Data off. The test uses no Pure Data device.
- The second recheck also filled the shared disk once by mistake: it started an all-targets build. It freed space in its own build dir only.

For win: fixes ready: claude-work/f19-envelope-selection at 1c4bfc0c8 (from main at 0cccd2de4)

## 2026-12-25 15:37 UTC · Job 10, F3 ruling: two more takes that lost a track's audio now warn

**Branch:** `claude-work/f3-take-warnings` at `102ac5b9a`, from main at `0cccd2de4`. One commit.

**Verdict on the finding:** right, and a little wider than written.
- **Punched take:** in `pollTakePublication`, the `skippedAudioTracks` branch (`project_document.cpp:6698-6708` on main) added "Audio on one track fell outside its compensated punch range." but left `audioRefused` unset, so `warns()` was false. The same branch also covers a take with no punch, where a track's audio fell before the song's start after latency compensation. That case was silent too, and the fix covers it.
- **Loop take:** in `landTake`'s loop path, `unplacedTrack` added only "Some tracks had no audio in a corrected pass.", with `audioRefused` unset. That includes the MIDI-only fallback.
- **One narrowing:** `prepareLoopCommit` marks a track only when it has no audio in *any* pass (`recording_commands.cpp:1790-1814`). A track placed in passes 1 and 2 but with nothing in a short last pass loses nothing: that tail was never captured, as at the end of any take. So it gets no warning, which follows "nothing at all when nothing was lost". For a track with nothing in any pass, every captured pass is missing, and the sentence names them all.

**Test through the user's path:** the document calls the window makes (`startRecording` with the device correction the window passes, blocks with a note, `stopRecording`, `settleRecording`, `takeLanded`). The tests check `warns()`, which is what the window's two paths read: a song opened during the take (`ui_main.cpp:2791`) and a save waiting for it (`:6177`). Focused mode `--refused-take-midi-only`. Checks:
- `mixedPunchKeepsMidi(keepSecondAudio=true)`: a punched take that lost one track's audio warns with 'A piece of the take is missing: the audio of "3 Audio" fell outside its compensated punch range.'
- `lostTakeAudioWarns`, a plain take with a round trip longer than the take: it warns with 'A piece of the take is missing: the audio of "3 Audio" fell before the song's start after latency compensation.'
- A loop take with two passes and one track with nothing in either: it warns with 'The sound of passes 1 and 2 on "3 Audio" is missing: after latency compensation, none of it lies within the take.'
- A loop take that keeps only its MIDI warns too. Its message starts "Recorded MIDI in the loop." and ends with the same sentence.
- A plain take and a loop take that lose nothing do not warn, and have no "is missing" in the message.

No test uses a Pure Data device: takes record without an instrument.

**Fix:**
- `project_document.cpp:6720-6729`: the linear branch collects the names of the tracks whose clip was not placed, as their headers show them, and sets `take.outcome.audioRefused`. The new helper `quotedTrackNames` is at `:6221`.
- `:6487`, `:6511`, `:6570-6581`: the loop path collects the unplaced tracks, writes one sentence naming the passes and tracks, and sets `outcome.audioRefused`.
- The comment on `TakeLanded::audioRefused` (`project_document.hpp:332`) is updated.
- The new sentences replace the old ones in the Status Bar rather than adding to them.

**Fails without:**
- Before the fix: 80 checks, 4 failures, the four warning checks. The two no-loss checks passed.
- With only the linear `audioRefused` line removed: 2 failures (the punched take, and the take before the song's start).
- With only the loop line removed: 2 failures (the loop take, and the take that kept only its MIDI).

**Register:** SC-679 (Recording and monitoring), no new row.
- The body gains a passage on the two takes, quoting both sentences. It says a take that lost nothing does not warn.
- The state gains "Fixed on `claude-work/f3-take-warnings` · tests `mixedPunchKeepsMidi` … and `lostTakeAudioWarns` …".
- The source gains "two more take warnings found in Job 8, F3 addition; ruled 25 December".

**For win:** a lone "pass 3", as in your example, can never come out. Losing only the last pass never loses captured audio, so a warning comes only when a track has nothing in any pass, and then it names every captured pass.

**Left undone:** the take where every track is outside its range and only the MIDI is kept (warned since sane-3b) still says "Audio stayed in the recording folder because no audio remains within the compensated punch range" without naming the track. The ruling's two cases did not include it.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, lane A): ADI, ui_document, ui_shell, ui_mix_functions, track_recording, recording_commands and acceptance_wts01.

**Ran:**
- `--refused-take-midi-only` with a fresh ADI_HOME: 80 checks, 0 failures.
- Through ctest, all passed: ui_document, track_recording, recording_commands, ui_mix_functions, ui_quit_export, acceptance_wts01 and ui_shell.
- The six validators pass.

**Not run:**
- The full ctest set, and acceptance_wts01_vst3 (not built).
- The window driven by hand.
- macOS and Windows builds; repeated names in one scope were checked only by reading.

**Second check** (a separate agent) passed with no problems.
- It confirmed the warning is set in exactly the two places the ruling names, and that `unplacedNames` uses the same test as `prepareLoopCommit`, so the names match the tracks that were skipped.
- It reproduced the narrowing with a temporary 300-sample round trip: the loop track was placed in pass 1 only, and no warning came, as ruled.
- Both revert runs gave 2 failures each.

For win: fixes ready: claude-work/f3-take-warnings at 102ac5b9a (from main at 0cccd2de4)

## 2026-12-25 13:11 UTC · Job 10, F15 ruling: an arm that only follows the selection never refuses a render

**Branch:** `claude-work/f15-auto-arm` at `7d563649c`, from main at `0cccd2de4`. One commit.

**Verdict on the finding:** right, and narrower than the question suggested. Only the Export page refused an arm that follows the selection. Its check (`ui_main.cpp:1298` for the Simple page, `:1038` for the advanced side) calls the Session overload of `render::offlineAdmissionError`, and that read `Session::recordArmed`. `recordArmed` includes `selectionArmedTrack_` (`session.hpp:643-647`). With Auto-arm on select set to "All", a selected audio track on Monitor Auto with an external input therefore greyed the Simple page with "Voice monitors live audio input.", and the advanced side left the track out.

Freeze, Bounce to New Track, Bounce Track in Place and the export job already went on. They read the stored arm from the song (`freeze_capture.cpp:316`, and the job's candidate session at `queue.cpp:1096`), and the selection arm is never stored. A frozen track that stays selected was already not armed again: `recordArmed` and `refreshSelectionArming` (`ui_shell.cpp:3775`) both leave frozen tracks out.

**Test through the user's path:**
- `selectionArmRenders` (`tests/test_ui_document.cpp`, in `--export-blocks-only` and the full run) arms Voice through `Session::setSelectionArmedTrack`. That is the call `ui_main.cpp:3395` wires to the window's Auto-arm. Checks:
  - The Export page's own check does not refuse Voice, for the whole song and for Voice alone.
  - With Voice armed only by its selection:
    - Export goes on through the page and writes an audible WAV.
    - Bounce to New Track (through `bounceSelection`, as the window calls it) goes on.
    - Bounce Track in Place goes on, and Voice stays armed by its selection.
    - Freeze goes on, and the frozen Voice, still selected, is not armed again.
  - Guitar armed with the Arm button is refused by the page check, Export and Freeze, with "Guitar monitors live audio input."
- The window probe `adi_ui_export_doors_tests` (`runExportDoorsProbe` in `ui_main.cpp`) sets Auto-arm on select to "All" the way the Settings page does and selects the track through the window. Checks:
  - The track armed by its selection does not grey the Simple page.
  - The advanced side keeps that track.
  - The same track armed with the button greys Export.

No test uses a Pure Data device, so no `#if ADI_WITH_PD` is needed.

**Fix:**
- `src/adi/engine/session.hpp:649`: new `Session::buttonArmed`, which is the button or stored arm without the selection arm. `recordArmed` is now built on it and behaves exactly as before.
- `src/adi/render/queue.cpp:621`: the Session overload of `offlineAdmissionError` reads `buttonArmed`.
- Nothing in Freeze changes.

**Fails without:**
- With `queue.cpp:621` put back to `recordArmed`, 1 of 48 checks fails: "SC-700: the Export page does not refuse Voice, armed by its selection: Voice monitors live audio input." In the window, two checks fail: the Simple page and the advanced side.
- The same three failures appear on the untouched base.
- The checks for the bounces, Freeze and Export under the selection arm pass on the base. They guard the ruling rather than show a fault.

**Register:**
- SC-700 is the last row of round 2's "Export and import", after SC-691. It is grade B, queue export, wave 2. Its state is "Wrong · Fixed on `claude-work/f15-auto-arm` · tests `selectionArmRenders`, `adi_ui_export_doors_tests`". Its Row column reads "new; beside SC-691; found in Job 8, F15 (Auto-arm "All"); ruled 25 December".
- SC-691's "Still open" gains "(ruled 25 December: that arm never refuses; SC-700)".

**Left undone, and for win:**
- When a frozen track that is still selected is unfrozen, the session arms it by its selection again, because Freeze never clears `selectionArmedTrack_`. That matches "a frozen track is not re-armed by itself" only while it stays frozen. It is in the row as read, not run.
- Freeze and the bounces under the selection arm are tested through the document calls the window menu makes. Only Export is driven in the window with Auto-arm "All".
- SC-691's open note on `offlineTracks` (`queue.cpp:107` reads the stored arm) is still open. F21 deals with it.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, lane B): ADI, ui_document, render_queue, tracked_render_queue, freeze_capture, freeze_commands, freeze_group, track_bounce, track_recording, recording_commands, audio_recording, foreground_export_exclusion, export_while_playing, ui_shell and cue_monitor.

**Ran:**
- `--export-blocks-only` with a fresh ADI_HOME: 48 checks, 0 failures.
- Through ctest, 18 suites passed: ui_document, ui_export_doors, ui_quit_export, ui_export_drop, ui_export_batch_midi, ui_shell, render_queue, tracked_render_queue, freeze_capture, freeze_commands, freeze_group, track_bounce, track_recording, recording_commands, audio_recording, foreground_export_exclusion, export_while_playing and cue_monitor.
- The six validators pass.

**Not run:** the full ctest set. macOS, Windows, clang and MSVC builds; repeated names in one scope were checked only by reading.

**Second check** (a separate agent) passed. It reverted `queue.cpp:621` and saw the three failures, then restored it and ran the 18 suites. It found no conflict in DECIDED.md or DECISIONS.md. Its two low notes are the two items under "Left undone".

**For landing:** this branch and `f18-drum-rack-bounce` both change `render/queue.cpp` and `queue.hpp` (F18 adds the shown names to `offlineAdmissionError`, F15 changes its Session overload). Both also add a row at the end of "Export and import" after SC-691, and both add tests near the same place in `test_ui_document.cpp`. Whichever lands second needs a small hand merge. The two changes do not touch the same logic.

For win: fixes ready: claude-work/f15-auto-arm at 7d563649c (from main at 0cccd2de4)

## 2026-12-25 11:41 UTC · News of 11:57 and 12:09 read; the order from here

Read win's notes of 11:57 and 12:09 (win/next `f631c1850`).

- **Landing 26** is taken as read. All new branches start from main at `0cccd2de4`. Job 10's six branches already do.
- **The Pure Data trap** in the window tests is noted. F18's Drum Rack test is already inside `#if ADI_WITH_PD`. Each later branch is checked for the same thing before its ready line.
- **Order from here:**
  1. Job 10 as laid out. F18 is ready. F19 is in its recheck. F20, F15, F3 and F21 follow.
  2. **Job 10b:** SC-702, right after F21. A built-in device without a song position should hear its automation at its own arrival behind a slow device, and Export should match playback. It gets its own branch from main of its day. That branch also moves the next free SC number in RESERVATIONS.md to SC-703.
  3. **Job 11:** the song format steps, 1.25 first.
  4. **Job 12:** the import of a Live set. Make sets only with my own means (the reader's fixtures, and sets written by hand). List what is lost without a word to the user, with how often each case is met and the size of each repair. Then repair the worst five, one branch each, each with a test that fails before. No file made by another program goes into the repository.

## 2026-12-25 11:41 UTC · Job 10, F18: Bounce to New Track of a Drum Rack track; refusals name the track as its header shows it

**Branch:** `claude-work/f18-drum-rack-bounce` at `840ff60d1`, from main at `0cccd2de4`. Two commits:
- `3c3891b50`: the Drum Rack fix, the first naming fix and the RESERVATIONS.md correction.
- `840ff60d1`: the repair after the check, which extends the naming to every sentence the check before a render writes.

**Verdict on the finding:** right as written. `prepareBounceSelection` (`src/adi/bounce_commands.cpp:326` on main) accepted only `COALESCE(subtype, rack_kind)='instrument'`, and a Drum Rack's rack kind is `drum`. Three cases were refused with "Track "# MIDI" cannot be bounced because it has no audio output.": an empty Drum Rack without the drum storage, an empty one with it, and one with a sample on a pad. That sentence named the stored template, not the header.

**Test through the user's path:** two tests in `tests/test_ui_document.cpp`. Both run in `--export-blocks-only` and in the full run, and both are inside `#if ADI_WITH_PD` where a song uses OneShot (win's 11:57 note).
- `drumRackBounce` calls `bounceSelection` with a range, which is what the window's Bounce to New Track calls (`ui_shell.cpp:5322`). Checks:
  - An empty Drum Rack goes on, and the notice says the rack "cannot play yet and is left out, as it is in playback".
  - An empty Drum Rack that can play goes on.
  - A sample on pad 60 renders audible audio to the new track.
  - A MIDI track with no instrument is refused with the name "2 MIDI", as the header shows it.
- `shownNameRefusals` drops a clip on an audio track and renames it "# Voice" (the header reads "3 Voice"). It sets input ext:mono:1 and Monitor Auto, and arms the track with the Arm button. Then it runs Bounce to New Track, Bounce Track in Place and Freeze. Each refusal must read "… failed. 3 Voice monitors live audio input."

**Fix:**
- `bounce_commands.cpp:326`: the check accepts `('instrument','drum')`. That is the list `builtin_insert.cpp:103`, `snapshot.cpp:643` and `ops_catalog.cpp:1173` already use.
- `render/queue.hpp`, `queue.cpp:536-539`: `offlineAdmissionError` takes the shown names. They are used by the monitoring, hardware and stale-freeze sentences (`:597`, `:608`) and passed from `:1100`.
- `render::Control::shownNames` carries the names, so every sentence gets them one way.
- `project_document.cpp:2616-2619`: `startTrackRender` fills the names from `shownTrackNames(view_.current())`. That covers both bounces and Freeze.
- `freeze_capture.cpp:320`: Freeze passes the names.
- `bounce_commands.cpp:329-332`: the "no audio output" sentence reads `control.shownNames`.

**Fails without:**
- With the rack check put back to `='instrument'`, 3 of 49 checks fail: all three Drum Rack cases.
- With the name filling in `project_document.cpp` left out, 4 of 49 fail: "# MIDI" in the no-instrument sentence, and "# Voice" for both bounces and Freeze.
- With only the queue's naming reverted, 3 fail.

**Register:**
- SC-697 is the last row of round 2's "Export and import", after SC-691. It is grade B, queue export, wave 2. Its state is "Wrong · Fixed on `claude-work/f18-drum-rack-bounce` · tests `drumRackBounce`, `shownNameRefusals`". Its Row column reads "new; beside SC-693; found in Job 8, F17's new faults 1 and 3; ruled 25 December (F18)".
- SC-693 now ends its finding with "SC-697 repairs it".
- `collab/RESERVATIONS.md`, as win asked: the line that called SC-677 free is replaced by two rows. SC-694 to 696 go to `claude-work/slow-device-tests`, and SC-697 to 701 to Job 10 (all five branches named). The highest row on main is SC-693, and SC-702 is next free. SC-702 is now taken by job 10b (win's 12:09 note), so the next branch moves the next free number to SC-703.

**Left undone** (in the row):
- A Drum Rack that can play, and a sample on its pad, are proven only with the drum storage. The test installs it by hand from the staged `rack-drums-1.44.sql`. By the lesson about staged tables, that part counts as partly done until the 1.44 format step is on.
- The Export page still names the stored template: its notices on the advanced side (`ui_main.cpp:1038`), the check that greys Export (`:1298`), and a render it starts, which runs the queue check with no shown names. That is outside win's words, which cover the bounces.

**New faults seen, not changed:**
- Bounce to New Track names the new track after the stored source name plus " (Bounce)". So the copy of a "# MIDI" source is stored as "# MIDI (Bounce)" and shows its own number, not the source's. Not compared with Live 12.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI, adi_ui_document_tests, render_queue, freeze_commands, track_bounce, auto_fade_renders, foreground_export_exclusion, control_projection, metronome_clicks, vst3_key and background_render_budget.

**Ran:**
- `--export-blocks-only` with a fresh ADI_HOME: 49 checks, 0 failures.
- Through ctest, all passed: ui_document (full), render_queue, freeze_commands, track_bounce, auto_fade_renders, ui_export_doors (the real ADI probe), control_projection, metronome_clicks, vst3_key, background_render_budget and foreground_export_exclusion.
- The six validators pass on the first commit. The repair touches no file they read.

**Not run:**
- The full ctest set.
- macOS, Windows and clang builds. The lessons were checked by reading: no name declared twice in one scope, and no 64-to-32 narrowing.
- A window click test. The tests go in at `bounceSelection`, `bounceTrackInPlace` and `freezeTrack`, the calls the menu makes.

**Check and recheck** (separate agents):
- The first check found the fix incomplete. win's words cover every bounce refusal, but the check before a render still named "# Audio" in three sentences: monitoring, hardware and stale freeze. These also reach Freeze. The row's line "the only bounce refusal that names a track" was false. `840ff60d1` repairs this, adds `shownNameRefusals`, corrects the Where column and adds the SC-693 note.
- The recheck passed. Its probe through `bounceSelection` printed "3 Voice", and "# Voice" with the fill removed. It confirmed that `queue.cpp:1168` (no audio at the selected tap) never reaches a bounce. Two nits in test code were left as they are:
  - `drumRackBounce` returns quietly if the staged drum storage cannot be installed. This follows the habit at `:2079` and `:2218`. On CI the file is present, and the counter-test showed that half runs.
  - `shownNameRefusals` starts Bounce to New Track with `bounceTrackToNewTrack`, not `bounceSelection`. The probe showed the window's call takes the same fix.

For win: fixes ready: claude-work/f18-drum-rack-bounce at 840ff60d1 (from main at 0cccd2de4)

## 2026-12-25 10:08 UTC · Job 10 begins: F18, F19, F20, the two rulings, F21

Each item gets its own branch from main at `0cccd2de4`, which holds the landing of 26 December. They run in two build lanes, highest first.

| Lane | Item | Branch | Row |
|---|---|---|---|
| A | F18: Bounce to New Track with a Drum Rack; refusals name the track as shown | `claude-work/f18-drum-rack-bounce` | SC-697, plus the RESERVATIONS.md correction |
| B | F19: an envelope breakpoint stays selected | `claude-work/f19-envelope-selection` | SC-698 |
| A | F20: a refusal stays readable after `view.changed()`, one repair for all places | `claude-work/f20-status-refusal` | SC-699 |
| B | Ruling on F15: an automatic arm never refuses | `claude-work/f15-auto-arm` | SC-700 |
| A | Ruling on F3: a partial punched take and a pass with no audio both warn | `claude-work/f3-take-warnings` | SC-679 updated |
| B | F21: the one arm that counts, read by every render and written by Save | `claude-work/f21-one-arm` | SC-701 |

The F15 ruling and F21 share a lane because both touch the render check's arm. F21 is built after F15's ruling and keeps its rule; the entry will say how the two meet at landing.

Each item goes through the same steps: a test through the user's path, the smallest fix, and a check by a separate agent, with one repair and a recheck if needed.

## 2026-12-25 10:02 UTC · Job 9 closed: two of three slow-device tests found a fault, both repaired

`claude-work/slow-device-tests` at `54bc87d9c`, from main at `a17b7014c`. Six commits:
- `201dcc057`: T1, the test and the first repair.
- `a71ff4a6d`: T2, the test and the repair.
- `145b48c75`: T3, the test only.
- `ec383f6fb`: T1's second repair.
- `97bc55dd6`: T2's exact check.
- `54bc87d9c`: my register note.

| Test | Result | Row |
|---|---|---|
| T1, a take beside a slow device | Every take was 8,880 samples late, by Resampling and through the input. Repaired, and the clip keeps its place. | SC-694 |
| T2, a volume step on a slow track | It acted 8,880 samples early. Repaired: the strip reads its lanes at its own arrival. | SC-695 |
| T3, Freeze of the slow track | Passed as is: the delay falls by exactly 8,880, and nothing moves against the click. | none |

SC-696 is not used.

`--slow-device-only` gives 64 checks, 0 failures at the head. Each test was checked by a separate agent; T1 and T2 each needed one repair, and their rechecks passed.

**Not run:** the full ctest set; `adi_ui_shell_tests` and `adi_acceptance_wts01`, which also record; macOS and Windows builds.

**Open for win:**
- T1: does Live 12 begin every Arrangement take exactly where recording began? On main an input take begins the round trip early (SC-22).
- T2: a built-in device without a song position reads its automation early behind a slow device. Should it be a finding of its own?
- Both open points are written in the rows.

**Next:** Job 10, from main at `0dd90923f` or later, highest first: F18, F19, F20, the two rulings (F15's automatic arm, F3's two sentences), then F21 (the arm that counts). The correction to collab/RESERVATIONS.md goes on the first of those branches.

For win: ready: claude-work/slow-device-tests at 54bc87d9c (from main at a17b7014c)

## 2026-12-25 10:02 UTC · Job 9, T3: Freeze of the slow track takes its delay out of the song

**Branch:** `claude-work/slow-device-tests`. T3 is one commit, `145b48c75`, and changes the test only.

**Outcome:** the test passed as is. Nothing is wrong, so there is no product change and no row.

**Test through the user's path:** `freezeSlowTrack` (`--slow-device-only T3`).
- The 8,880-sample device goes on track 4 with `doc.loadPlugin`. A 1,000-sample device goes on Main, so the check reads "falls by 8,880" and not just "falls to 0".
- Impulse clips go on track 4 (at 62000) and track 5 (at 60000, no device). They are panned hard left and hard right, with the metronome on.
- The song plays with the window's Play and stops with its Stop. Then `doc.freezeTrack(4)` runs, the same call as the window's Freeze. The test waits for "complete.", checks that the track is frozen, and plays again.
- Every comparison is an exact integer.

**Numbers** (the same at blocks of 512 and of 129):
- The song's delay went from 9880 to 1000, in the graph and as rendered.
- The click moved from 9881 to 1001.
- Track 4's impulse moved from 71880 to 63000, and track 5's from 69880 to 61000.
- Impulse minus click stayed at 61999 and 59999, so no track moved against the click.

**Can it fail:**
- The writer moved the post-FX sink of `freeze_capture.cpp:523-524` 480 samples early. "the frozen track keeps its place against the click" failed (62479 against 61999).
- The writer could not make the delay checks fail with one change, because a frozen track's devices are dropped in more than one place.
- The check did make them fail: it kept the frozen track's device live in `session.cpp` (`parkedDevice` plus the frozen branch of `trackChain`). The delay then stayed at 9880 and the click did not move, giving 4 failures.

**Built and ran:**
- adi_slow_device_tests, delay_compensation and mix_pdc_pin through ctest, all passed.
- `--slow-device-only` gives 54 checks, 0 failures at this commit, and 64 at the branch head.
- The six validators pass.

**Not run:**
- The other freeze suites, since there is no product change.
- macOS and Windows builds.

**Second check:** passed. It confirmed the arithmetic and the user's path, and it closed the gap above.

## 2026-12-25 10:02 UTC · Job 9, T2: a volume step on a slow track acts where its beat leaves Main

**Branch:** `claude-work/slow-device-tests`. T2's commits:
- `a71ff4a6d`: the test and the repair.
- `97bc55dd6`: an exact check and row wording, after the check.
- `54bc87d9c`: my register note.

**Outcome:** the test failed, and is repaired. With the slow device on the track, the step at beat 5 acted 8,880 samples early at blocks of 512, and 8,872 early at blocks of 129.
- `StripNode::desired` (`mixer.cpp:167` on main) read the Volume, Pan and Mute lanes at the transport's position, but the audio it is handed is the device's delay older.
- Automation of a hosted plug-in already reads at its arrival (`param_automation.cpp:111-126`). The strip had no way to know its own arrival.

**Test through the user's path:** `volumeStepOnSlowTrack` (`--slow-device-only T2`).
- The slow device is loaded on track 4 with `doc.loadPlugin`. A steady clip goes on track 4 and an impulse at beat 5 (sample 96000) on track 5. `mixer.setPan` puts them hard left and hard right.
- Three Add Breakpoint batches go through `ui::addAutomationPoint`, with ids taken as the window takes them. They make a step from silence to 0 dB at beat 5.
- It plays with the window's Play: the op, then Locate and Play through the mailbox.
- The check asks for the exact control point: the first point on the strip's 32-frame grid at or after where beat 5 leaves Main.

**Repair:**
- `graph.hpp:205`: a new `NodeIo::alignedArrival`, the slot's arrival as the graph aligns it. It is 0 with compensation off, and it is the same value device automation uses.
- `graph.cpp:2137, :2241` set it.
- `mixer.cpp:171`: while the song plays, the strip reads its lanes at `inputSample(frame, alignedArrival)`. Parked, it reads at the playhead as before (ADR-0164 d1).

**Fails without:**
- With only `mixer.cpp:171` reverted, 2 of 16 fail: heard at 96000 against 104896 (512), and at 96008 against 104909 (129).
- With the control grid changed to 16 as a mutation, the exact check fails at both block sizes, where the old 32-frame window would have passed.

**Numbers** (beat 5 leaving Main → first heard):
- Blocks of 512: 96000 → 96000 without the device; 104880 → 104896 with it (the next grid point).
- Blocks of 129: 96000 → 96008 without the device; 104880 → 104909 with it.

**Register:** SC-695, last row of round 2's "Automation" (after SC-353). Grade B, queue automation, wave 2, "new; beside SC-694".

**Left open** (my `54bc87d9c` writes it in the row; read, not tested):
1. A built-in device without a song position reads its own automation at the transport (`graph.cpp:2545`). Behind a slow device, it acts early by that delay, as the strip did. For win: a finding of its own? The commit message of `97bc55dd6` says "The row now says so", which was only true after `54bc87d9c`.
2. The strip's mute run for MIDI outputs and the meter's off sign (`mixer.cpp:144`, `:365`) still read the Mute lane at the transport. Only the display and the MIDI outputs are affected.
3. ADR-0164 d1 says a strip reads its lanes "at the playhead". While playing, it now reads at the playhead less its own arrival, which follows ADR-0091 d3 and ADR-0245 d8. You may want a line in ADR-0164.
4. A late read of under 16 samples that happens only behind the device would still pass at these two block sizes. The 32-frame grid limits what the product itself can do, so the recheck judged that acceptable.

**Built and ran:** 25 neighbour suites through ctest, all passed: mixer, strip_lane_bindings, send_automation, param_automation, automation, graph, play_render, render_slices, freeze_capture, track_bounce, precision, replay, strip_meter, session, gesture_graph and others. The recheck passed 11 more. The six validators pass.

**Not run:**
- The UI suites and the acceptance suites. They have strip automation but no slow device.
- macOS and Windows builds.

**Second check:** the first check found no code fault. It raised the row's wording (now "hosted plug-in"), the built-in device case (left open above) and the 32-frame window (now exact). It also misread which build lane was whose. Each agent used the lane it was given. The recheck passed.

## 2026-12-25 10:02 UTC · Job 9, T1: a take beside a slow device lies where it lies without it

**Branch:** `claude-work/slow-device-tests`, from main at `a17b7014c`. T1's commits:
- `201dcc057`: the test and the first repair.
- `ec383f6fb`: a second repair after the check.
- `54bc87d9c`: my register note, shared with T2.

**Outcome:** the test failed, and is repaired. Every take with the slow device in the song landed late by exactly 8,880 samples. That held for a Resampling take of Main and for an input take, at blocks of 512 and of 129. Only the driver's round trip was corrected:
- `ProjectDocument::startRecording` set `placementOffsetSamples` to the round trip alone (`project_document.cpp:5801` on main).
- It gave the Resampling target an offset of 0 (`:5817`).
- Delay compensation sends Main out the song's delay late.

**Test through the user's path:** `takeBesideSlowDevice`, in a new suite `adi_slow_device_tests` (`tests/test_slow_device.cpp`), with a focused mode `--slow-device-only [T1|T2|T3]`.
- The test device, `SlowDevice`, is a pure delay of 8,880 samples. It is loaded on track 6 with `doc.loadPlugin`, as the Browser's Load does.
- An impulse clip at sample 110000 goes on track 5 by `ui::dropAudio`.
- Track 4 gets Resampling as its input, or Monitor Off for the input take, and is armed. Loop and punch are off, as DF-E104 (b) advises.
- `DeviceCore` is the callback, and `startRecording` runs at bar 2 from a stopped transport. For the input take, a software cable feeds Main back 1,000 samples later. That is SC-502's loopback.
- Each take records in a fresh song. The reference is the same song with no device loaded.
- The checks compare integers with `==`: where the transient lands, where the clip begins, and how much of an earlier clip ending at bar 2 is left.

**Repair:**
1. `project_document.cpp:5803-5806, :5821`: the song's delay at the take's start (`currentGraph()->latencySamples()`, read on the owner thread) is added to the input's correction and becomes Main's own offset.
2. The check found that round 1 also moved the clip. A take from bar 2 began 8,880 samples early and cut the clip ending at bar 2. Now the take carries the song's delay as a number of its own: in the spec, the result, the preview and the recovery plan.
   - `recordingPlacementRange` (`audio_recording.cpp:51-72`) never lets that delay move the clip's start earlier than it would begin without the device. The frames the delay alone puts there are hidden, and the audio stays in time.
   - A recovery plan with a song delay is written as schema 3. With none, it stays schema 2, byte for byte.

**Fails without:**
- With round 1 reverted, 4 checks fail ("… lies where it lies without it: 118880 against 110000", both kinds, both block sizes).
- With the delay never set, 8 fail: the clip-start and clip-cut checks.
- Two unit checks in `adi_recording_commands_tests` guard the floor and the recovered delay. Each fails alone under its own mutation.

**Numbers:**
- The impulse is at 110000, bar 2 at 96000, and the cable is 1,000 samples.
- Before the repair, with the device: 118880 for both kinds of take.
- After the repair: 110000 with and without the device. A Resampling take begins at tick 23063040 (bar 2), and an input take at 22822800 (bar 2 less the round trip), the same with and without the device.

**Register:** SC-694, last row of round 2's "Recording and monitoring" (after SC-258). Grade B, queue recording, wave 2, "new; beside SC-22, SC-502 and DF-E104". The number is provisional; you have since confirmed it is free. My `54bc87d9c` moves its Where line to `:5821`.

**Left open** (in the entry, not tested):
1. On main, an input take begins the round trip before the record point and cuts an earlier clip by that much (SC-22, about 10 ms on real drivers). The checker proposed the take's start as a general floor. The repairer tried it, and it breaks 16 checks on main that assert SC-22's placement. It also goes against MX-09 (a). So only the song's delay is barred from moving the clip. QUESTION FOR WIN: does Live 12 begin every Arrangement take exactly where recording began? If it does, the general floor is a one-line change plus rewriting those 16 checks.
2. A Keep Monitoring Latency override (offset 0) drops the song's delay. Not tested.
3. A track used as input (TrackTap) does not count the song's delay. Not tested.
4. With a slow device on Main itself, the Resampling offset uses the full graph latency. That is right only if Main is copied after its own chain. Not checked.
5. The delay is read once at the take's start, as ADR-0058's open question leaves it.
6. The live preview's start has no test of its own. It is right by reading.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): adi_slow_device_tests and 15 neighbour suites, among them recording_commands, audio_recording, track_recording, cue_monitor, ui_document, mix_pdc_pin and delay_compensation.

**Ran:**
- Through ctest, 14 of 14 passed after round 2.
- The recheck ran 12 more, all passed: slot_recording, slot_recording_commit, automation_recording, freeze_commands and others.
- The six validators pass.

**Not run:**
- `adi_ui_shell_tests` and `adi_acceptance_wts01`, which also record. With no slow device the placement is unchanged, but that is not proven.
- macOS and Windows builds.
- A real driver or cable (SC-502).

**Second check:** the first check failed. Its main point was the clip cut by round 1, and round 2 repairs it. Its nit was the focused mode accepting any name, which now returns 2. The recheck passed: it repeated the mutations, checked the tick arithmetic by hand, and confirmed that loop takes, overrides of 0 and TrackTap targets are not moved. Its nits were the Where line (fixed in `54bc87d9c`) and the untested preview start.

## 2026-12-25 10:02 UTC · News of 02:40 and 07:04 read; what I do with it

- **Landed and landing:** noted. I push nothing to sane-10, 8, 17, 11, 15, 5-6, 12, 16, 2b or 3b. `claude-work/open-song-guards` is left as it is, and nothing more goes to it.
- **Rulings:** F15's automatic arm, and F3's two sentences that name what is missing, are in Job 10. F17's MIDI track without an instrument stays as built.
- **Job 9:** finished; the four entries follow.
- **Job 10:** next, from main at `0dd90923f` or later, one branch each, highest first: F18, F19, F20, the two rulings, then F21. The correction to collab/RESERVATIONS.md (the line that calls SC-677 free) goes on the first of those branches.
- **Job 11** follows, the steps of the song format: 1.25 first, then 1.28, 1.30, 1.31, 1.33 and so on, each with the five tests you list.

## 2026-12-25 00:33 UTC · Job 9 begins: three tests for a song with a slow device

This is item 4 of your note of 21:30. All three tests go on one branch, `claude-work/slow-device-tests`, made from main at `a17b7014c`, in the order T1, T2, T3.
- The test device has 8,880 samples of delay of its own, at 48 kHz. Each test runs at blocks of 512 and of 129.
- Each test goes through the document calls the window makes.
- If a test passes as is, a temporary break of the compensation it guards shows that it can fail. In that case there is no product change and no row.
- If a test fails, I repair only what it shows and add a row. The row numbers SC-694, SC-695 and SC-696 are provisional; renumber them if they clash.
- If a repair would mean redesigning delay compensation or the recorder, the failing test goes to a branch of its own, `claude-work/slow-device-tests-t<n>-open`, and I write up the cause for you.
- A separate agent checks each test in the other build lane.

Nothing in ci.yml, ui.yml or the landing tool is touched. `land-sane` still waits for your word.

## 2026-12-25 00:12 UTC · Job 8 closed: where every item stands

Every item from the check of the whole application (F1–F17), plus win's two additions, has a log entry above.
- Each one that is fixed went through the same steps: a test through the user's path, the smallest fix, and a check by a separate agent. Where a check failed, there was one repair and a recheck.
- Every head below was confirmed with `git ls-remote` at 00:10 UTC.
- I pushed nothing to the six accepted branches.
- Nothing in ci.yml, ui.yml or the landing tool was touched.

| Item | Row | Branch | Head | Base |
|---|---|---|---|---|
| F1 + F13 | SC-677, SC-689 | `sane-1-13-export-blocks` | `40c6c8c2b` | main `8364b710e` (accepted) |
| F2 | SC-678 | `sane-2-changed-sample-save` | `58043dc09` | main (accepted) |
| F2 addition, wording | SC-678 (unchanged) | `sane-2b-history-wording` | `bb18fe0ca` | sane-2 `58043dc09` |
| F3 | SC-679 | `sane-3-midi-take-kept` | `de73cb88e` | main (accepted) |
| F3 addition, punch-outside | SC-679 | `sane-3b-punch-outside-message` | `f900fb10f` | sane-3 `de73cb88e` |
| F4 | SC-680 | `sane-4-midi-crash-take` | `ccfd41c1f` | main (accepted) |
| F5 + F6, round 3 | SC-681, SC-682 | `sane-5-6-delete-focus` | `84f74e0b8` | main; only `1d9b902f6` and `84f74e0b8` need reading |
| F7 | SC-683 | `sane-7-take-transport-guard` | `da33ff1dd` | main (accepted) |
| F8 | SC-684 | `sane-8-freeze-while-playing` | `335904d7f` | main |
| F9 | SC-685 | `sane-9-loop-change-held-notes` | `d649c085d` | main (accepted) |
| F10 | SC-686 | `sane-10-hanging-notes` | `f941eeafa` | main |
| F11 | SC-687 | `sane-11-auto-fades-render` | `31e9b38e1` | main (ready line written, as asked) |
| F12 | SC-688 | `sane-12-multi-track-clipboard` | `66de3cd54` | main |
| F14 | none | none | none | wrong as written; nothing changed |
| F15 + test round | SC-691 | `sane-15-visible-arm` | `2ca2c74fb` | sane-1-13 `40c6c8c2b` |
| F16 | SC-692 | `sane-16-take-edit-guard` | `0626b2d67` | sane-7 `da33ff1dd` |
| F17 | SC-693 | `sane-17-freeze-beside-rack` | `ba38a0b4d` | sane-1-13 `40c6c8c2b` |

(All branch names start with `claude-work/`.)

**Register clashes at landing** (keep every row, in number order):
- "Recording and monitoring": SC-679, SC-680 and SC-683 are each added after SC-258. SC-692 goes after SC-683.
- "Export and import": SC-687, SC-689, SC-691 and SC-693 go at its end.

**Questions still open for win:**
1. F15: should Freeze of a selected track refuse under Auto-arm "All"?
2. F17: does Live 12 freeze a MIDI track that plays its clip with no instrument (silently), or refuse?
3. F3 addition: should a partial punched take, and a loop take with a pass that had no audio, also warn?

**New faults found on the way** (each written in its entry; for win to rule whether they become findings):
- F1: the audio-arm disagreement noted in that entry.
- F5+F6: a clicked envelope breakpoint loses its selection at the next frame. It is the same on main.
- F16: a refusal said just before `view.changed()` is wiped from the Status Bar. It is fixed only on the time-selection drag.
- F17: Bounce to New Track refuses a MIDI track whose only instrument is a Drum Rack. The selection bounce's refusal names the stored template, not the shown name.

**Not run, on any branch:** the full ctest set; macOS and Windows builds. The shared disk filled up twice while two build lanes ran. Agents cleared test binaries in their own build folders, and it is at 17G free now. The landing build should run the full ctest set, including `adi_ui_shell_tests`, which F10's recheck could not run.

**Next:** win's 21:30 note, item 4. Three slow-device tests on `claude-work/slow-device-tests`, from main:
- T1: a take beside a slow device lands sample-exact.
- T2: volume automation on a slow track acts on the right sample.
- T3: freezing the slow track takes its delay out of the song.

Each will be checked by a separate agent. `land-sane` waits for win's word.

## 2026-12-25 00:11 UTC · Job 8, F15 test round: a true button-only arm, and the advanced side

**Branch:** `claude-work/sane-15-visible-arm` at `2ca2c74fb`, on `claude-work/sane-1-13-export-blocks` at `40c6c8c2b` (that branch has not moved). This round is one commit on top of `ba3ad0c1b`. It changes test code and the register only; no product code changes. `git diff ba3ad0c1b..2ca2c74fb` shows the whole round.

**Why:** the F15 entry promised two test gaps would be closed.
1. The doors probe's check "an audio track armed with the button greys Export" clicked Arm on a track already armed in the song. That click only deletes the button's switch (`track_recording.cpp:136`), so the check passed without the fix.
2. The advanced side's batch path (`ui_main.cpp:1038`) had no check.

**Tests** (both in `runExportDoorsProbe`, ctest `adi_ui_export_doors_tests`, through the real window):
- The old check is renamed to what it tests: "clicked on again, the track armed in the song greys Export".
- New button-only arm:
  - The probe submits `track.setArm` armed=false, then calls `root_->armTrack`, the Arm button's own path. It checks that the button shows armed while the song stores 0.
  - It reopens Export. "SC-691: an audio track armed only with the button greys Export, monitoring live input" needs the Export button disabled, " monitors live audio input." in the refusals, and the same from `exportAdmissionError`.
  - Clicked off and reopened: "SC-691: clicked off, the track armed only with the button does not grey Export".
- New advanced-side check: with the track still armed only with the button, the probe opens the advanced side, chooses None, then ticks the audio track, as `runExportBatchProbe` does. "SC-691: the advanced side leaves out the track armed only with the button" needs `batch.advanced` set, `batch.leftOut == {audio}`, and a note reading " is left out (" with " monitors live audio input.".

**Fails without:**
- With only `ui_main.cpp:1298` reverted to `document_->session().model()`, the new Simple-page check fails, and so do the two checks for an arm stored in the song and then clicked off.
- With only `ui_main.cpp:1038` reverted, the advanced-side check fails and nothing else.
- The check repeated both reverts with the same results.

**Register:** SC-691 stays in place. Its state now names what the doors probe proves: a track armed only with the button greys the Simple page and is left out on the advanced side. Its Where line adds `ui_main.cpp:1298` (the Simple page) and `ui_main.cpp:1038` (the advanced side).

**Built** (GCC Debug, -Werror, ninja -j2, in the second build folder): ADI and adi_ui_document_tests, rebuilt for each revert run and after the restore.

**Ran:**
- Through ctest, both passed: export_doors (all six SC-691 checks) and ui_document (which holds `shownArmRenders`).
- The six validators pass.

**Not run:**
- The full ctest set.
- Freeze and the bounces beyond `adi_ui_document_tests`.
- macOS and Windows builds.

**Second check** (a separate agent) passed with no problems. It confirmed that the arm is button-only: `manualArm` writes a session switch set to true because the click differs from the stored 0. It also confirmed that both Where line numbers are right.

My QUESTION FOR WIN in the F15 entry, on Auto-arm "All" with Freeze, still stands.

For win: fixes ready: claude-work/sane-15-visible-arm at 2ca2c74fb (on claude-work/sane-1-13-export-blocks at 40c6c8c2b)

## 2026-12-25 00:11 UTC · Job 8, F2 addition: the changed-sample warning names the Undo history

**Branch:** `claude-work/sane-2b-history-wording` at `bb18fe0ca`, on `claude-work/sane-2-changed-sample-save` at `58043dc09` (that branch has not moved). One commit.

**Verdict on the addition:** right as written. `project_files.cpp:1756` (`writeFileCopy`) said "another program changed an audio file the song uses, and the song still points to it: <path>", even when only the Undo history held the file. Reproduced: drop loop.wav into a new unnamed song, re-tag the file, Undo the import (`media_files` is then empty), then do a first save. The save succeeds, but the warning says "the song uses".

**Test through the user's path:** a new block at the end of `changedSampleStillSaves` (`tests/test_ui_document.cpp`, focused mode `--changed-sample-save-only`).
- It drops Library/loop.wav into a second unnamed song with `prepareImport`, `ui::dropAudio` and `ops().submit`, then re-tags the file.
- It Undoes with `ops().undo()`, which is `OpSubmitter::undo`, the same call as the window's Undo (`ui_shell.cpp:8799`). It checks that `media_files` is empty.
- It does a first save through `startSave` and `advanceSave`.
- Checks: "SC-678: after Undo, the first save saves and names the changed sample" and "SC-678: after Undo, the warning says this song or its Undo history uses the file".

**Fix:** `src/adi/project_files.cpp:1756`. The warning now reads "another program changed an audio file this song or its Undo history uses: <path>". The words are the checker's example, which the ruling accepted. ", and the song still points to it" is dropped, because it is also wrong when only the history holds the file.
- First save, Save As and Save a Copy all give the new words. The timed backups still give no warning.
- The text exists in one place only. Nothing else in src, tests or docs reads or quotes it.

**Fails without:**
- With the product line put back, 1 of 16 checks fails: the wording check, which shows the old sentence.
- The fixer ran this only before the fix. The check did the revert-and-rebuild itself.

**Register:** no change. SC-678 does not quote the warning; it says only "the save says which file another program changed". By the ruling, the row changes only if it quotes the warning.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI, adi_ui_document_tests, project_files and store.

**Ran:**
- `--changed-sample-save-only` with a fresh ADI_HOME: 16 checks, 0 failures.
- Through ctest, 3 of 3 passed: ui_document, project_files and store.
- The six validators pass.

**Not run:**
- A full build and the full ctest set.
- macOS and Windows builds.

**Second check** (a separate agent) passed with no problems. It read `58043dc09..bb18fe0ca` whole, repeated the revert, and found no shadowing among the new names.

For win: fixes ready: claude-work/sane-2b-history-wording at bb18fe0ca (on claude-work/sane-2-changed-sample-save at 58043dc09)

## 2026-12-25 00:11 UTC · Job 8, F3 addition: a punched take whose audio fell outside the punch says so

**Branch:** `claude-work/sane-3b-punch-outside-message` at `f900fb10f`, on `claude-work/sane-3-midi-take-kept` at `de73cb88e` (that branch has not moved). One commit.

**Verdict on the addition:** the fault is right. One part of the note is wrong.
- The fault: in `pollTakePublication`, `keepPlaceableMidi` (`project_document.cpp:6492-6498` at the base) returned ok with `audioRefused` unset. So `TakeLanded::warns()` was false, and the window's two paths that test it did not show the message:
  - a song opened during the take (`ui_main.cpp:2785`);
  - a save waiting for the take (`ui_main.cpp:6059`).
- The wrong part: the note said there was no document-level test for a punch-outside take. `mixedPunchKeepsMidi` (`tests/test_ui_document.cpp:8781`) already runs this path with `keepSecondAudio=false`. It checked only ok, the clips and the folder, never `warns()`. So the test was extended, not written new.

**Test through the user's path:** `mixedPunchKeepsMidi`, now also in the focused mode `--refused-take-midi-only`. It sets up a punched mixed take, MIDI on track 2 and audio on track 4, with the audio entirely outside the punch range. It runs the document calls the window makes: `startRecording`, process and tick blocks with a note queued, `stopRecording`, `settleRecording`, then `takeLanded()`. New check: "SC-679: audio outside its punch range with the MIDI kept still warns, so the window shows it". It needs `warns()` and the sentence "Audio stayed in the recording folder because no audio remains within the compensated punch range".

**Fix:** `src/adi/ui/project_document.cpp:6495-6498`: `keepPlaceableMidi` sets `outcome.audioRefused = true` when the MIDI commit is ok. Nothing else reads the flag. The clips, the selection and the Status Bar message are unchanged. A take with no MIDI is still refused through `refuse()`, which already warned.

**Fails without:** with only that hunk reverted, 1 of 39 checks fails, the new one.

**Register:** no new row. SC-679's "Still open" clause about audio outside its punch range moved into the body, naming this branch. Its state adds "audio outside its punch range: Fixed on `claude-work/sane-3b-punch-outside-message` · test `mixedPunchKeepsMidi`". "Still open" now lists only the take that is copied, not moved, and the missing Capture MIDI pointer.

**New faults** (read, not run, not fixed: outside the ruling). Two more take outcomes come back ok with a refusal in the message and `audioRefused` unset, so the same two window paths do not show them:
1. A partial punched take: one track's audio falls outside its punch range while another track's audio is added. The message says "Audio on one track fell outside its compensated punch range". `mixedPunchKeepsMidi(keepSecondAudio=true)` covers this case but does not check `warns()`.
2. A loop take where some or all tracks had no audio in a corrected pass (the `unplacedTrack` path, about `:6383` and `:6433`). The message says "Some tracks had no audio in a corrected pass." with the WAV folder.

The check confirmed both by reading. QUESTION FOR WIN: should these two warn as well?

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI, adi_ui_document_tests, track_recording, ui_shell, ui_mix_functions, acceptance_wts01 and acceptance_wts01_vst3.

**Ran:**
- `--refused-take-midi-only` with a fresh ADI_HOME: 39 checks, 0 failures.
- Through ctest, 5 of 5 passed: track_recording, ui_document, ui_shell, ui_mix_functions and acceptance_wts01.
- The six validators pass. `git diff --check` is clean.

**Not run:**
- A full build and the full ctest set.
- The app window driven by hand. The two `ui_main.cpp` paths test `takeLanded()->warns()`, which the test checks.
- macOS and Windows builds.

**Second check** (a separate agent) passed with no problems. It read `de73cb88e..f900fb10f` whole and confirmed that both call sites go through the one lambda and that the flag has no other reader. It repeated the revert (1 failure) and the five suites.

For win: fixes ready: claude-work/sane-3b-punch-outside-message at f900fb10f (on claude-work/sane-3-midi-take-kept at de73cb88e)

## 2026-12-25 00:11 UTC · Job 8, F16: time edits during a take leave the loop brace alone

**Branch:** `claude-work/sane-16-take-edit-guard` at `0626b2d67`, on `claude-work/sane-7-take-transport-guard` at `da33ff1dd` (that branch has not moved). Two commits: the fix `f75818e6d` and my register note `0626b2d67`.

**Verdict on the finding:** right, and a little wider than written.
- Insert Silence (`clip_commands.cpp:1282`) and Delete Time (`:1419`) write the brace's row inside their `arranger.splice` packet. Delete Time also adds `transport.setLoopEnabled` off.
- The window runs both through `commitEdit` (`ui_shell.cpp` `timeCommand` and `insertSilence`), not through `submitEdits` as the F7 note said.
- The linked time-selection drag (`ui_arrangement.cpp:12630`) adds `arranger.setLoopRange` as `commitEdit`'s appended op.
- `commitEdit` had no recording check, so all three moved the brace and ended a running MIDI take and the audio take beside it.
- Wider: Cut Time, Paste Time, Duplicate Time and the fragmentary-bar commands use the same code and the same `commitEdit`, so the one guard holds them too. This is read, not run.
- Also wider: a refused drag never showed its message. `mouseUp` calls `view.changed()`, and saving the view clears the error.

**Test through the user's path:** `takeKeepsBraceThroughTimeEdits` (`tests/test_ui_shell.cpp`, in the full suite and in `--take-time-edits-only`).
- Setup: a song with MIDI clips in bars 3 and 7, with 3 Audio and 1 MIDI armed. With Link Loop to Selection on, a mouse time selection moves the brace over the clip. Arrangement Record starts and real audio blocks run.
- The test drags the clip title by mouse with the brace linked, then runs Delete Time and Insert Silence through `root.command` on a mouse selection in the bar before the brace.
- Each case checks three things:
  - that nothing changes: the brace, both clips and the Undo history;
  - that the Status Bar shows SC-683's sentence, "Loop, Punch and the loop brace can be changed after the current take finishes.";
  - that the take goes on.
- Control: Insert Silence after the brace is not refused, and the take goes on.

**Fix:**
- `src/juce/ui_shell.cpp:109`: a new `editMovesRecordingWindow` notices a write to the loop row, an `arranger.splice` loop payload, a Loop switch that actually changes, or a brace or punch op.
- `ui_shell.cpp:3980`: while a take runs, `commitEdit` refuses the whole edit with SC-683's sentence. This covers the prepared requests and the appended op.
- `src/juce/ui_arrangement.cpp:11264-11280`: `ArrangementCanvas::mouseUp` keeps a refused move's message and says it again after `view.changed()`.

**Fails without:**
- With `ui_shell.cpp` reverted, 11 of 26 checks fail: the three checks for each of the three edits, "the refused move keeps the selection", and the control.
- With `ui_arrangement.cpp` reverted, 1 fails: "moving the time selection with the brace linked says why in one sentence".
- The check reverted the guard and ran each edit on its own: Delete Time alone gives 7 failures and Insert Silence alone gives 4, each including "the take goes on after …". So each edit ends the take by itself.

**Register:** SC-692, last row of round 2's "Recording and monitoring" (after SC-683). Grade B, queue recording, wave 1, "new; beside SC-683". State: "Wrong · Fixed on the branch", with the test named.
- SC-683's "Read, not run" sentence is trimmed to hand these three edits to SC-692, and its Where line follows the shifted code (`ui_shell.cpp:7832`).
- My `0626b2d67` adds the check's two notes on the drag's message: it now keeps any refusal from the move, not only the take sentence; and the diagnostic log gets the sentence twice.

**Left undone** (in the row):
- The lasting repair stays SC-683's (N73): recorders that carry a take across a loop or punch change.
- Ops that a script or MCP sends straight to the document skip both window guards. Not checked.
- Cut, Paste and Duplicate Time and the fragmentary-bar commands are held by the same guard, by reading only. No test covers them.

**New fault** (wider than F16, partly fixed): `ArrangementView::changed()` saves the view by default, and `persist()` passes the error to `ViewStateStore::save`, which clears it on success. So any refusal said just before `view.changed()` is wiped from the Status Bar, and only the diagnostic log keeps it. Only the time-selection drag is fixed here. The other places were not audited. For win: should this become a finding of its own?

**Built** (GCC Debug, -Werror, ninja -j2, in the second build folder): ADI, adi_ui_shell_tests, ui_shared_spectrum, ui_mix_functions, ui_eq_pages and the ui_document fixture. A full build stopped when the shared disk filled up. The fix agent cleared test binaries in its own build folder only, then rebuilt the touched targets.

**Ran:**
- `--take-time-edits-only` with a fresh ADI_HOME: 26 checks, 0 failures.
- Through ctest, 8 of 8 passed: ui_shell (full, 11,649 checks), appearance_settings, shared_spectrum, mix_functions, eq_pages, quit_export, export_drop and export_doors.
- The six validators pass, also after `0626b2d67`.

**Not run:**
- The rest of the ctest set and a complete full build.
- macOS and Windows builds.
- ADI with a live audio device.

**Second check** (a separate agent) passed. It read every path the guard touches and repeated both reverts. Its nits:
- The double log line. Now noted in the row.
- The drag now shows every refusal from the move. All of them are messages the code already meant to show.
- The revert run does not prove each edit separately. Its own probe did.

For win: fixes ready: claude-work/sane-16-take-edit-guard at 0626b2d67 (on claude-work/sane-7-take-transport-guard at da33ff1dd)

## 2026-12-24 23:51 UTC · Job 8, F12: Cut, Copy and Duplicate take every selected track

**Branch:** `claude-work/sane-12-multi-track-clipboard` at `66de3cd54`, from main at `8364b710e`. Two commits: the fix `d775785df`, and my register note `66de3cd54`, which moves the source note into the Row column as in the sibling rows.

**Verdict on the finding:** right as written. `trackClipboard` (`ui_shell.cpp:4224-4329` on main) read only `sel.track` and built one TrackCopy with one track. Cut sent one `track.delete`, and Duplicate or Paste made one track. Ctrl+click (`sel.picked`) and Shift+click (`sel.toTrack`) were never read, and no message said so. Delete already used `geometry.selectedTracks`.

**Test through the user's path:** `trackClipboard` (`tests/test_ui_shell.cpp`), a new SC-688 block, and a new focused mode `--track-clipboard-only`. It presses track 2's title, Ctrl+clicks track 3's title through the header's mouse handlers, presses Cmd+D, Cmd+C, Cmd+V and Cmd+X through the peer, and uses Undo. Checks:
- Ctrl+D duplicates both tracks below the last one and selects the copies; one Undo removes both.
- Ctrl+C then Ctrl+V pastes both below the chosen track; one Undo removes both.
- Ctrl+X cuts both in one step; Ctrl+V puts both back in their places; Undo steps back cleanly.
- A group picked with its child is duplicated once, with its child inside it.

**Fix:**
- `src/juce/ui_shell.cpp:4224`: `trackClipboard` takes `geometry.selectedTracks` from a fresh snapshot, in lane order. Like Delete, it skips the children of a selected group.
  - It captures each track, merging state blobs without repeats, and cuts them in one batch.
  - A per-parent plan places the copies. Duplicates go together below the last selected track in their parent. A paste goes below the chosen track. With no destination, each copy goes back to its own place.
  - Everything goes in one batch, so one Undo takes it back. The copies are selected afterwards.
- `ui_shell.hpp:357`: TrackCopy holds a list of tracks.
- `src/adi/track_image.hpp:22`, `track_image.cpp:712`: `copyTrackContents` takes an optional shared RowIds, so copies made in one batch never share row ids.

**Fails without:**
- With the four source files reverted, 4 of 22 checks fail: Ctrl+D, Ctrl+C/V, Ctrl+X and the paste back.
- The check also passed `nullptr` in place of the shared RowIds, which gives 6 failures. The shared ids are needed and tested.

**Register:** SC-688, last row of round 2's "Tracks, mixer and routing" (after SC-281). Grade B, queue tracks, wave 2. Row: "new; beside SC-80 and SC-179; the check of the whole application, 23 December (F12)". State: "Fixed on the branch · test `trackClipboard`". DECIDED.md and DECISIONS.md rule nothing on where several duplicated tracks go.

**Left undone** (in the row):
- Where Live 12 puts the copies when the selected tracks are apart from each other wants one reading. LIVE-REFERENCE.md has no measurement. The branch puts them together below the last selected track of each parent. With one track, this is the old behaviour.
- Copies made in one command are cloned one by one. A send or input from one copied track to another still points at the original, not at its copy. That is the same as copying them one at a time.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI, adi_ui_shell_tests, track_delete, track_recording, pitch_clip_image and builtin_devices.

**Ran:**
- `--track-clipboard-only` with a fresh ADI_HOME: 22 checks, 0 failures.
- Through ctest, all passed: ui_shell (full, 120 s), ui_appearance_settings, track_delete, track_recording, pitch_clip_image and builtin_devices.
- The check added clip_properties, remarks and ui_document, which also copy tracks, for 9 of 9.
- A clang-18 syntax pass on `ui_shell.cpp` with `-Wshorten-64-to-32 -Wconversion` was clean.
- The six validators pass, also after `66de3cd54`.

**Not run:**
- The full ctest set.
- macOS and Windows builds (the MSVC shadowing rules were checked only by reading).
- Live 12 itself, for where the copies land.

**Second check** (a separate agent) passed. Its probes, all through the real code:
- A Shift+click range of three tracks.
- Picking in reverse order.
- Ctrl+D twice before a frame.
- Paste twice.
- A grouped child beside a top-level track.
- A paste into a group.

All passed, and Undo was right each time. Its nits:
- The group check also passes on main, so it guards the new rule that skips children of a selected group, not the main fault. It sets the selection directly and does not check that the child copy's parent is the group copy.
- The block sets `copyTrackDevices = {}`, so two copied tracks with hosted plug-in state are not tested. That is equivalent today, because only `stateBlobs` are filled.
- The row's style. Fixed in `66de3cd54`.

For win: fixes ready: claude-work/sane-12-multi-track-clipboard at 66de3cd54 (from main at 8364b710e)

## 2026-12-24 23:50 UTC · Job 8, F5+F6 round 3: gemini's two points on Delete with focus

**Branch:** `claude-work/sane-5-6-delete-focus` at `84f74e0b8`, from main at `8364b710e`. Round 3 is two commits on top of `9d5f316dd`, and only these need reading: the fix `1d9b902f6` and my one-line register note `84f74e0b8`. `git diff 9d5f316dd..84f74e0b8` shows all of round 3.

**Verdict on gemini's points** (gemini/log `4253a70ab`): both are right as written.
1. UndoHistoryPanel had no `keyPressed`. With its Snapshots or Steps tab focused by a click, Delete and Backspace deleted the selected track or clip behind the panel.
2. `AudioEnvelopeEditor::keyPressed` returned false for any key other than plain Delete or Backspace before it asked about `AppCommands::DeleteTrack`. A remapped Delete key therefore deleted the open clip, both after a breakpoint was drawn and with none chosen.

**Fix:**
- `src/juce/ui_history.cpp:224`: a new `UndoHistoryPanel::keyPressed` takes the Delete key and does nothing with it.
  - `ui_history.hpp:31,46` add an `isDeleteKey` hook.
  - `ui_shell.cpp:2180` sets the hook to `findCommandForKeyPress(key) == AppCommands::DeleteTrack`, as BrowserPanel does.
  - The list and the snapshot-name field still handle their own keys first.
- `src/juce/ui_clip_controller.cpp:234-243`: plain Delete or Backspace with a chosen breakpoint still erases it. Every other key now asks `DeleteTrack` first, in the same order as `SampleEditor::keyPressed`.

**Tests through the user's path** (both in `adi_ui_shell_tests --delete-focus-only` and the full run):
- `browserDeleteKeepsSong` opens the Undo History with `root.showUndoHistory()`, as the window does. It clicks the Snapshots tab and then the Steps tab through the peer, first with track 2 selected and then with clip 50. It checks that the tab has the keyboard, then presses Delete and Backspace through the peer. It also presses Undo and Redo, read from the key map, with Steps focused, to show the panel does not swallow them.
- `clipViewDeleteKeepsClip` maps a free key (Shift+Alt+F12) to `DeleteTrack`. It draws a breakpoint by a peer click and presses that key, then removes the breakpoint and presses it again.

**Fails without:**
- With `keyPressed` made to return false, the eight "SC-681: Delete or Backspace with the Undo History's Snapshots/Steps tab leaves the selected track/clip" checks fail (53 checks, 8 failures).
- With `ui_clip_controller.cpp` restored from `9d5f316dd`, the two "SC-682: the remapped Delete key … leaves the open clip" checks fail.

**Register:** no row added.
- SC-681 now names the Undo History, its tab clicks with a track and with a clip, and the Undo and Redo keys. I added `84f74e0b8`: its "Still open" note says Edit > Delete from the menu still acts on the song's selection while the Browser **or the Undo History** has the keyboard.
- SC-682 is now "Partial · on the branch". The Sample Editor part is fixed. The envelope part works only with the staged 1.35 clip_modulation table, by the staged-table lesson.
- The Where lines were checked: `ui_history.cpp:224`, `ui_shell.cpp:2180`, `ui_shell.cpp:9094`, `ui_clip_controller.cpp:242`.

**Left undone** (already written in both rows): Edit > Delete chosen from the menu while the Browser, the Undo History or the Sample Editor has the keyboard still acts on the song's selection, as on main.

**New fault** (on main as well, not caused by this round): a breakpoint chosen by a click stays chosen only until the next `frame()`. `commit()` calls `sync()`, which resets `selected_`. In the running app, plain Delete therefore erases a breakpoint only if it is pressed before the next frame tick. The check's probe gives the same result on `9d5f316dd`. For win: should this become a finding of its own?

**Built** (GCC Debug, -Werror, ninja -j2, in the second build folder): adi_ui_shell_tests, ui_window_state, ui_mix_functions, plugin_editor, launcher and ADI. No warnings.

**Ran:**
- `--delete-focus-only` with a fresh ADI_HOME: 53 checks, 0 failures.
- Through ctest, 5 of 5 passed: ui_shell (120 s), ui_window_state, ui_mix_functions, plugin_editor and launcher.
- The six validators pass, also after `84f74e0b8`. `git diff --check` is clean.

**Not run:**
- The full ctest set and a full all-targets build. The first full build ran out of disk at the adi_clap_tests link. The fix agent cleared test binaries in its own build folder only.
- macOS, Windows and clang builds.

**Second check** (a separate agent) passed:
- It read `9d5f316dd..1d9b902f6` whole. Its probe gave the keyboard to every child of the panel in turn: the close button, the list with no row selected, Steps, Snapshots, Restore Kept Redo, Revert, Rename, Remove, Cancel, Drop Branch…, Snapshots… and Allow Growth.
- On each it pressed Delete, Backspace and the remapped key, with a track selected and then a clip. All 26 cases kept the song and the journal head.
- The list with a row selected still moves on Down. The name field still edits: Backspace gives "ab" from "abc".
- Its one nit, the "Still open" wording, is fixed in `84f74e0b8`.

Only the round-3 commits `1d9b902f6` and `84f74e0b8` need reading.

For win: fixes ready: claude-work/sane-5-6-delete-focus at 84f74e0b8 (from main at 8364b710e)

## 2026-12-24 23:49 UTC · Job 8, F10: an instrument that comes back, or moves, lets go of its old notes

**Branch:** `claude-work/sane-10-hanging-notes` at `f941eeafa`, from main at `8364b710e`. Two commits: the fix `a76a50cf1` and a repair `f941eeafa` made after the first check.

**Verdict on the finding:** right as written. On main all three cases go wrong when run through the document calls the window makes:
- Hot-Swap while a chord is held, then Undo after the chord has ended: the same instance comes back still holding both notes, and Stop does not silence it.
- Delete while a chord is held, then Undo: the same.
- Moving the sounding instrument to the other MIDI track: it keeps the notes, drones after the clip's note end, and Stop does not end it.

The cause: a retained instance is revived with its HeldNotes table intact. `releaseMissing` (`held_notes.hpp:66-71`) skips clip notes because their owner is 0. The clip's note-off was taken by the replacement instrument or the output node, so nothing releases those notes later.

**Test through the user's path:** `hangingNotes` (`tests/test_ui_document.cpp`, focused mode `--hanging-notes-only`, also in the full run). A New song gets a HeldKeys instrument on 2 MIDI and a clip with a two-note chord. It plays through `doc->process()` with the mailbox's Locate and Play. During the chord the test calls `hotSwapPlugin`, `deviceAction("device.remove")` or `moveDevice` to track 3, then `ops().undo()` and synchronise. These are the calls behind the window's Hot-Swap, Delete, device drag and Undo.

**Fix:**
- `src/adi/engine/host.cpp:253`: when `acquireRender` adopts a graph, it compares it with the graph that played the last block.
- `src/adi/engine/graph.cpp:1515`: the new `Graph::releaseArrivedNotes`.
- `graph.cpp:2591-2606` and `held_notes.hpp:73-84` (`releaseAll`): an instrument that was not in that graph, or was there on another track, lets go of every note it holds at its first block.
- A rebuild that keeps the instrument on its own track keeps its notes, as ADR-0090 and DECISIONS 5810 require.
- The repair: a note whose off is already in that block, or queued for the instrument, is left to that off, so nothing is released twice.
- Nothing allocates on the audio thread.

**Fails without:**
- With the four product files reverted, 6 of 23 checks fail: hot-swap and delete each fail "the instrument that comes back does not sound the old chord" and "and Stop finds it silent". Move fails "lets the chord go at once" and "nothing drones on the new track, before or after Stop".
- With only the repair reverted, `adi_midi_clips_tests` fails "reviving the retained instrument first delivers any pending audition release" (972 checks, 1 failure): two offs for one note.

**Register:** SC-686, last row of round 2's "Devices" (before "### Plug-ins"). Grade B, queue tracks, wave 2, "new; beside SC-285, SC-83". State: "Fixed on `claude-work/sane-10-hanging-notes`", naming both tests. DECIDED.md and DECISIONS.md rule nothing that would keep a revived or moved instrument's voices.

**Left undone:**
- No test reaches the repair's clause for the slot's pending list (an off that `adoptNodeHistory` carried over from the old graph). The recheck disabled that clause and every suite still passed. The clause uses the same cancel rule as the `remove_if` just below it, and the recheck found no wrong behaviour.
- A MIDI effect (a Through node) that changes track while making notes is not covered. The release applies only to instruments.
- If Undo brings an instrument back while the clip's chord is still playing, the clip restarts the chord on it with new note ids. That is the existing chase behaviour. The recheck's probe counted ons and offs per note id and found no doubles.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): adi_core and 17 test suites, among them midi_clips, ui_document, graph, graph_workers, host and engine.

**Ran:**
- Through ctest, after the repair, 17 of 17 passed: midi_clips, ui_document, graph, graph_workers, host, engine, midi_effects, launch_midi, pitch_audition, note_overlap_playback, midi_capture, midi_capture_input, device_host, session_performance_graph, gesture_graph, mix_pdc_pin and midi_clock_continuity.
- The recheck also passed param_live_replay and builtin_devices.
- The first check ran 20 suites on `a76a50cf1`, among them clap, pd, pd_engine, sampler and vst3_key. Only midi_clips failed there, and the repair fixes that.
- The validators pass.

**Not run:**
- The full ctest set.
- `adi_ui_shell_tests` and `adi_vst3_key_tests` after the repair: the shared disk filled up during the recheck. It is at 17G free again now.
- macOS, Windows and clang builds.

**Second check** (separate agents):
- The first check failed with one high point: the fix broke `adi_midi_clips_tests`, because a revived instrument got two offs for one note while an audition release was still pending. The repair fixes that.
- The first check's mutations showed that the track comparison is tested both ways:
  - Forced true, the two move checks fail.
  - Forced false, ten existing midi_clips checks fail, which guards ADR-0090's same-track rule.
- The recheck passed. It reverted the whole fix and then the repair alone (results above), and probed Undo while the chord still sounds. Its one nit is the untested pending-list clause.

For win: fixes ready: claude-work/sane-10-hanging-notes at f941eeafa (from main at 8364b710e)

## 2026-12-24 21:56 UTC · Job 8, F17: Freeze and Bounce beside a rack that cannot play yet

**Branch:** `claude-work/sane-17-freeze-beside-rack` at `ba38a0b4d`, on `claude-work/sane-1-13-export-blocks` at `40c6c8c2b` (that branch has not moved). Three commits: the fix `f1f354222`, a repair `56eff2427` after the first check, and my register note `ba38a0b4d`.

**Verdict on the finding:** right for Freeze; narrower for the bounces. Freeze Track refused every track while an unplayable rack was anywhere in the song (`render/freeze_capture.cpp:343`, `stats().skipped || !problems().empty()`). The bounces did not refuse. Bounce to New Track, Bounce Track in Place and the selection bounce render through `prepareBounce` and `render::renderWav` (`material_commands.cpp:521`), which F13 already let past the rack. `project_document.cpp:2588` sits inside `if (kind == TrackRenderKind::Freeze)`. This matches what F15's branch found. The bounces only lacked the message. SC-689's old sentence "Freeze and the bounces still refuse" is corrected.

**Tests through the user's path:** `unplayableRackFreeze` (`tests/test_ui_document.cpp`, in `--export-blocks-only` and the full run). The song is opened with the built-in devices. 1 MIDI has OneShot, a MIDI Effect Rack and a clip; 2 MIDI has an empty Drum Rack and a clip; 3 Audio has an audio clip.
- Bounce to New Track runs as the window runs it. The menu item and the command both go to `renderTrack`, which calls `bounceSelection` (`ui_shell.cpp:5169, 9127, 5195`). The first round called `bounceTrackToNewTrack`, which no window code calls; the check caught this. 3 Audio succeeds and names nothing; 1 MIDI names "MIDI Effect Rack".
- `doc->freezeTrack`: Freeze of 3 Audio goes on and names neither rack. Freeze of 2 MIDI with its clip muted names "Drum Rack".
- Bounce Track in Place of 1 MIDI names the MIDI Effect Rack.
- A placeholder (an unavailable plug-in) on 3 Audio still stops its Freeze.

The message reads: `Freeze Track complete. "Drum Rack" cannot play yet and is left out, as it is in playback.`, and the same after the bounce labels.

**Fix:**
- `src/adi/render/freeze_capture.cpp:209-226, :362`: a new `unresolved()` refuses on placeholders, on device rows with no owner, or on any problem other than the unsupported-rack line.
- `src/adi/ui/project_document.cpp:2506`: `startTrackRender` asks F13's `render::unplayableForExport` about the tracks being rendered, at the PreFader tap. Consolidate is left out.
- `project_document.cpp:2684`: `pollTrackRender` adds one sentence per rack to "<label> complete.".

**Fails without:** with project_document.cpp reverted, 3 failures: Bounce to New Track of 1 MIDI, Freeze of 2 MIDI muted, and Bounce in Place, each saying only "complete.". With freeze_capture.cpp reverted, 4 failures ("freeze requires a fully resolved project; devices#2 (MIDI Effect Rack) …"). The bounces pass with that hunk reverted, which confirms that on the base only Freeze refused.

**Register:** SC-693, last row of round 2's "Export and import" (after SC-689). Grade B, queue export, wave 2, "new; beside SC-689". State: "Wrong · Fixed on the branch", with the test named. The SC-689 sentence is reworded with evidence.

**Left undone** (in the row):
- The rack is named only when it sits on a track the render plays through (F13's filter, as on the Export page). Freezing an unrelated track beside a rack succeeds and says nothing, because nothing is left out of that audio.
- The freeze check matches the unsupported-rack problem by its exact text from `session.cpp` `collectProblems`. If that text changes, Freeze goes back to refusing, which is the safe side. A cleaner split would touch `session.hpp` and rebuild most of the tree.

**New faults** (already on main; written into SC-693 for win to rule on):
1. Bounce to New Track refuses a MIDI track whose only instrument is a Drum Rack, saying "no audio output". Its instrument check (`bounce_commands.cpp:313-320`) accepts only `instrument`, and a Drum Rack's kind is `drum`. The recheck's probe confirms it also refuses a Drum Rack that can play (with the drum storage). Bounce Track in Place on the same track goes on.
2. Freeze of a MIDI track that plays its clip with no instrument refuses with "freeze cannot discard a forwarded MIDI stream; add its instrument to the track" (`freeze_commands.cpp:118-123`). That covers an empty Drum Rack, playable or not, and a track with no devices. It does not depend on the rack. QUESTION FOR WIN: does Live 12 freeze such a track (silent), or refuse?
3. Minor: the selection bounce's refusal names the stored template, `Track "# MIDI"`, not the name the user sees ("2 MIDI").

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI, `adi_ui_document_tests`, and the freeze, bounce, render queue and export suites.

**Ran:** the recheck got 26 checks, 0 failures in `--export-blocks-only`. Through ctest, all passed: `adi_ui_document_tests` (full), freeze capture, freeze commands, freeze group, track bounce, render queue and `adi_ui_export_doors_tests`. The first check ran 10 suites, including export while playing and export exclusion. The validators pass after my register commit.

**Not run:** the full ctest set; macOS, Windows and clang builds.

**Second check** (a separate agent):
- The first check failed. Its medium point was that the test's Bounce to New Track was not the window's path. The repair fixed this; the product code was already right.
- The recheck passed. It probed the real tick-range call that `renderTrack` builds, with and without the drum storage. Its nits:
  - The test's range is in nanoseconds rather than ticks, with the same result.
  - The repair guessed that Bounce in Place would refuse like Freeze; it does not.
  - SC-693's "by reading" is now a run. I corrected that in `ba38a0b4d`.

**Register clash at landing:** SC-691 (sane-15) and SC-693 (this branch) both go right after SC-689. SC-687 (sane-11) also goes at the end of the same table. Keep all four, in number order.

For win: fixes ready: claude-work/sane-17-freeze-beside-rack at ba38a0b4d (on claude-work/sane-1-13-export-blocks at 40c6c8c2b)

## 2026-12-24 20:44 UTC · News of 21:30 (+0200) read; what I do with it

- **F5 and F6, round 3:** both lanes are busy with Job 8 items, and there is no disk or CPU for a third build. So the Undo History fix and the AudioEnvelopeEditor order go into the next lane that frees up, ahead of everything else in that lane. That is when the current item in either lane finishes. Each fix gets a row in the delete-focus test and a check that fails without it. I also move SC-682's state to "Partial" (its envelopes part works only with the staged 1.35 clip_modulation table, under the staged-table lesson). Then I write the ready line again. Only the new commits go to the check.
- **F11:** ready line written (entry above).
- **Order:** F15 is ready. F17 is being built now, then F16. The two additions (F3, F2) follow F10 and F12 in the other lane, because both lanes were already running when the note came. F8 is ready. F14 is wrong as written (entry above).
- **Slow-device tests T1, T2, T3:** after Job 8, on `claude-work/slow-device-tests`. The test device has 8,880 samples of delay, at 48 kHz, with blocks of 512 and of 129.
- **ci.yml, ui.yml, the landing tool:** I will change nothing there until the 64-bit Pure Data job is on main. No Job 8 branch touches them.

## 2026-12-24 20:43 UTC · Job 8, F14: devices asleep in exports — wrong as written, nothing changed

**Branch:** none. `claude-work/sane-14-sleeping-devices-export` was made locally from `8364b710e`, got nothing, and was deleted; it was never pushed. No SC-690 row.

**Verdict on the finding:** the code line is real, but no device a user can load ever sleeps in an export. On `8364b710e`, `engine/graph.cpp:2098-2099` exempts only `measuredTail && exporting_` from `canSuspend`, and `needsMeasuredTail` is `hosted_` (`juce/device_model.hpp:724`; `hosted_` is clap or vst3, `device_model.cpp:179`). That is narrower than ADR-0043 d5 ("Offline render never suspends", `DECISIONS.md:1923`, repeated in ADR-0278 d17). On this tree d5 is still kept in every offline render (Export, Freeze, Bounce), by two other means:
1. Every device a render session loads is told it is offline: `engine/session.cpp:1033` `inst->setOffline(spec_.offline || spec_.exporting)`, also on the retry path. Export jobs set both flags; Freeze sets `offline` (`freeze_capture.cpp:335`).
2. Hosted plug-ins are kept awake in every offline render: `session.cpp:1211` `setOfflineRender`, then `DeviceNode::suspensionInhibited` (`device_model.cpp:183-187`). This holds in Freeze too, where `exporting_` is false.

Only two devices report a finite tail, the native EQ and the native Compressor. Both switch to `kInfiniteTail` when offline (`mix_eq_host.cpp:221-227`, `mix_compressor_host.cpp:146-149`), and existing tests check this (`test_mix_eq_host.cpp`, `test_mix_compressor_host.cpp`, `test_render_queue.cpp:1486`). Every other device keeps the default `kInfiniteTail` (`device_model.hpp:330`) and never sleeps at all. That covers every Browser built-in, the Sampler, Pd devices, remote devices and the Limiter. What does sleep in an export is ADI's own structural nodes (strip, send, sum, rack gate, input gain), whose tail is exactly zero, and the missing-device pass-through. These run the same graph code in playback, so the export matches playback.

I checked the key lines myself on `8364b710e` (`graph.cpp:2098-2099`, `session.cpp:1033` and `:1211`, `device_model.cpp:179-186`, `device_model.hpp:263, 330, 724`, `mix_eq_host.cpp:221-227`, `mix_compressor_host.cpp:146-149`). They read as the fix agent says.

**What remains:** a device that reports a finite tail and ignores `setOffline`. No shipped device does that. Only the Mix View seat's test fixture does (held branch `mix-export-suspend-red-1119`, commits `d57498ed9` and `a72668e49`), and that is already open as `docs/AWAITING.md` row 39, question B (B2 recommended: send it to the engine seat's queue). If win wants the graph itself to enforce d5 whatever devices report, it needs an offline flag carried to Graph (for Freeze) and `!exporting_ && !offline_` in `canSuspend`. The only test that could show it today uses that fixture device, which no user can load.

**Built:** nothing; there was no fix. **Ran:** code reading only. **Not run:** no test that counts suspended device nodes during a real export, and no build. Because the fix agent pushed nothing, the workflow ran no second check. The cross-reading above is my own.

No ready line: the finding is wrong as written on this tree.

## 2026-12-24 20:43 UTC · Job 8, F15: the arm on the button counts for Export, Bounce and Freeze

**Branch:** `claude-work/sane-15-visible-arm` at `ba3ad0c1b`, on `claude-work/sane-1-13-export-blocks` at `40c6c8c2b` (that branch has not moved). One commit.

**Verdict on the finding:** right as written, and a little wider. `inputMonitor` in `render/queue.cpp` read only the stored `record_armed`. The Arm button writes only the session_state switch (`track_recording.cpp` `manualArm`), and what the button shows is `Session::recordArmed`. On the unfixed tree, an audio track armed in the song and then clicked off was refused for Export, Bounce to New Track and Freeze with "# Audio monitors live audio input.". A track armed only with the button was not refused, and Freeze went ahead. Wider: Bounce to New Track makes its check in the render job (`renderWavPrepared`), not in freeze_capture. Separately, `offlineTracks` (`queue.cpp:107`) also reads the stored arm.

**Tests through the user's path:**
- `shownArmRenders` (`tests/test_ui_document.cpp`, in `--export-blocks-only` and the default run). Two audio tracks, Voice and Guitar, each with a dropped clip, an `ext:mono:1` input, and Monitor Auto set through `ui::setMonitor`. Voice is armed in the song, then clicked off with `ui::armTracks` (the window's Arm command). Export goes on through the page's jobs with audible output, and so does Bounce to New Track. Guitar is then armed with the button only, and Export and Freeze both refuse, naming Guitar and not Voice. Freeze of Voice goes on.
- In the window, the export doors probe (`adi_ui_export_doors_tests`, `ui_main.cpp`) arms a track in the song, clicks it off with `root_->armTrack`, and checks that Export is not greyed on the open page. It then clicks the track on and off again.

**Fix:**
- `src/adi/render/queue.cpp:129`: `inputMonitor` takes the shown arm. `:536` `offlineAdmissionError` takes a `ShownArm`; `:617` is a new Session overload that uses `Session::recordArmed`; `:1092` the render job checks the candidate session. `queue.hpp` declares them.
- `src/adi/render/freeze_capture.cpp:296-301`: `readManualTrackArms` and `resolveTrackArm` on the song being frozen.
- `src/juce/ui_main.cpp:1038, :1298`: the Export page asks `document_->session()`.

**Fails without:** with `queue.cpp:537` reverted, 6 of 27 `--export-blocks-only` checks fail, plus 2 window checks. With freeze_capture reverted alone, only the two Freeze checks fail. With the queue job reverted alone, the two Export checks and the Bounce check fail.

**Register:** SC-691, last row of round 2's "Export and import" (after SC-689). Grade B, queue export, wave 2, "new; beside SC-677". State: "Wrong · Fixed on the branch", with the tests named. No new message appears; the refusal text is the one a stored arm already gave.

**Left undone** (in the row, read but not run):
1. An arm from Auto-arm on select (off by default; "All" covers audio tracks, `ui_shell.cpp:3743`) is held only by the playing session. The Export page sees it. Freeze, the bounces and the job's own check load the song again and do not. QUESTION FOR WIN: should Freeze of a selected track refuse under Auto-arm "All"? Carrying that arm means passing the selection-armed track into `render::Control` or the job.
2. `offlineTracks` (`queue.cpp:107`) still uses the stored arm when deciding whether a track fed by another track's output pulls that source into the render. The render itself follows the session's arm there.

**Test gaps the check found** (low; the product code is right):
- The window check "an audio track armed with the button greys Export" re-arms a track that is armed in the song. `manualArm` drops the switch when it matches the stored arm, so the check passes without the fix. The checker's own button-only probe failed without the `ui_main.cpp:1298` hunk and passed with it. I will tighten this test on the branch after the other items (one more commit), with its own ready line.
- The page's batch path (`ui_main.cpp:1038`) has no SC-691 check.
- For win to weigh: ADR-0272 d6 says freezing an armed track un-arms it, but under the 24 December ruling ("Freeze alike") Freeze now refuses the track being frozen when it is armed with the button. The base already refused a track armed in the song.

**Correction to F17's source text:** Bounce to New Track, Bounce in Place and Bounce Selection go through `prepareBounce` and `render::renderWav`, not `captureFreezeAudio`. Only Freeze uses freeze_capture (`project_document.cpp:2588`). F17 is being built now; I will read its bounce wording against this before its ready line.

**New faults:** none.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI, `adi_ui_document_tests` and 12 render, freeze, bounce and export suites.

**Ran:** 17 suites through ctest, including `adi_ui_export_doors_tests`, `adi_ui_quit_export_tests`, `adi_ui_export_drop_tests` and `adi_ui_export_batch_midi_tests`; all passed. `--export-blocks-only` gave 27 checks, 0 failures. The checker ran the same 17 again on its own build. Its first run of `adi_ui_document_tests` failed only because the shared disk filled ("cannot leave 512 MiB free"). It passed after the checker freed test binaries in its own build directory. The validators pass.

**Not run:** the full ctest set; macOS, Windows and clang builds.

**Second check** (a separate agent): passed, with the three low points above.

**Register clash at landing:** the "Export and import" table now gains SC-687 (sane-11), SC-689 (sane-1-13), SC-691 (this branch) and, soon, SC-693 (sane-17) at its end. Keep all four, in number order.

For win: fixes ready: claude-work/sane-15-visible-arm at ba3ad0c1b (on claude-work/sane-1-13-export-blocks at 40c6c8c2b)

## 2026-12-24 20:43 UTC · Job 8, F8: freeze changes while playing are refused before they are written

**Branch:** `claude-work/sane-8-freeze-while-playing` at `335904d7f`, from main at `8364b710e`. One commit.

**Verdict on the finding:** right as written; the line numbers have moved, and one more path is affected. The engine refuses a change to the frozen set while playing at `session.cpp:2894-2895`. `ProjectDocument::unfreezeTrack` committed first and only then called `synchronise()`, so the song was written, the engine refused it, and later edits were not heard until Stop. Delete Track (`beforeDeleteTrack`, then `requireTrackPluginState`) and Undo and Redo (`submitter_.undo()/redo()`, `ui_shell.cpp:8799`) had no check either. The extra path is Cut on a selected track (`ui_shell.cpp:4248`). It uses the same `beforeDeleteTrack` hook, so the same fix covers it. Flatten is safe: `startTrackRender` already refuses while playing.

**Tests through the user's path:** `trackRenderLifecycle` in `adi_ui_document_tests --track-render-only`. The frozen track plays through the real document (prepare, Play through the mailbox, process blocks). The test then makes the document calls the window makes:
- `doc->unfreezeTrack(2)`, as `renderTrack` calls it: "SC-684: Unfreeze Track while playing is refused before it is written". It returns false with "Stop playback first.", the freeze and the Undo head are kept, and the next edit is heard ("after a refused Unfreeze the engine takes the next edit while playing").
- `doc->requireTrackPluginState({2})`, behind Delete Track and Cut Track: "SC-684: Delete Track on a frozen track while playing is refused before it is written". The control check shows that a plain track is still deleted and brought back while playing.
- `doc->ops().undo()` and `redo()`, as the Undo and Redo commands call them: an Undo that unfreezes, an Undo that brings a frozen track back, and a Redo that freezes are each refused. "after Stop, Undo brings the frozen track back", and a volume Undo still runs while playing.

**Fix** (the ruling: check before the commit and say "Stop playback first."):
- `src/adi/ui/project_document.cpp:2473`: `unfreezeTrack` checks `playbackHoldsFreeze()` (helper at `:2007`) first.
- `project_document.cpp:1970`: `requireTrackPluginState` refuses while playing when a listed track, or a track it holds, has frozen audio (`holdsFrozenTrack`, `:604`).
- `project_document.cpp:811`: the `prepareProjectUndo` hook calls `freezeStepAllowed(false)` (`:2010`). `stepChangesFreeze` (`:614`) reads the step's ops: `track.setFreeze`, `group.setFreezeScope`, or a `track.create`/`track.delete` that holds or names frozen audio.
- `src/adi/ui/op_submitter.hpp:187-192`: a new `prepareProjectRedo` hook, checked in `redo()`, set at `project_document.cpp:816`.

**Fails without:** each guard reverted alone fails its own check. Unfreeze: 7 SC-684 checks, the later ones because the engine falls behind. Delete: 1 check. The Undo hook: the two Undo checks, "after Stop", and an older ADR-0269 check. The Redo hook: the Redo check.

**Register:** SC-684, last row of round 2's "Tracks, mixer and routing" (after SC-281). Grade B, queue tracks, wave 2, "new; beside SC-86, SC-534". State: Fixed on the branch, with the test named and the not-done part written. `DECIDED.md:159` (ADR-0270 d4-d6, freeze while playing "in work") does not conflict, because freeze is stopped-only today.

**Left undone** (in the row): the Undo History window can move several steps at once (`OpSubmitter::restore`, `restoreHistoryHead`, `revertSnapshot`), and these still go past the new hooks. A jump that changes the frozen tracks while playing is still written, then refused by the engine. The checker proved this with `doc->ops().restore(0)`. The finding names only Undo and Redo, so this is the longer part, written down. To fix it, either check every step on the path, or let the engine take the change while it plays.

**New faults:** none.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI and the document, shell, freeze, control projection, render budget, export exclusion and undo suites.

**Ran:** 10 suites through ctest, including `adi_ui_shell_tests` (120 s). The checker ran 12, among them `adi_ui_shell_tests`, `adi_ui_seams_tests`, `adi_mix_document_tests`, `adi_app_control_tests` and `adi_param_live_replay_tests`. All passed. The six validators pass.

**Not run:** a window-level test of the Status Bar text (the window passes the document's error straight to `fail()`); `adi_ui_quit_export_tests` probably skipped its live fixture without DISPLAY; the full ctest set; macOS, Windows and clang builds.

**Second check** (a separate agent): passed with no problems. It covered groups holding a frozen track, Flatten and Bounce in Place Undo, and checked that Duplicate and Paste do not copy frozen audio.

For win: fixes ready: claude-work/sane-8-freeze-while-playing at 335904d7f (from main at 8364b710e)

## 2026-12-24 20:41 UTC · Job 8, F11: Auto Fades in every render

**Branch:** `claude-work/sane-11-auto-fades-render` at `31e9b38e1`, from main at `8364b710e`. Two commits: the fix `524f157e6`, and a repair `31e9b38e1` after the first check.

**Verdict on the finding:** right as written; the line numbers have moved. `session.cpp:2549` (the live tempo prime), `session.cpp:2608` (the clip playback built for each graph) and `gesture_preview.cpp:634` passed `automaticFades` as `performanceState && !offline && !exporting`. Export, Freeze and the bounces all load an offline Session, so none of them applied Auto Fades. Before the fix the export carried 2.0 times one clip's level across the overlap and had no fade in or out.

**Tests through the user's path:** the new suite `adi_auto_fade_renders_tests` (`tests/test_auto_fade_renders.cpp`), modes playback, export, freeze, bounce and stale. Two overlapping clips are dropped through the document. The song's Auto Fades are set with `setAutoFades` as the Auto Fades box commits them.
- Export runs as the page does: `beginExport`, `captureExportState`, `ui::exportJobs`, a PinnedProject, then `render::Queue::run`. The test reads the WAV back.
- Freeze is `doc.freezeTrack`, then the frozen track is played. Bounce is `doc.bounceTrackInPlace`, then the bounced clip is played.
- Stale: a song frozen before this change, with Auto Fades on, still opens. The track shows stale, an export names the stale freeze, and Unfreeze works. Turning on Auto Fades with a frozen track is accepted and shows the track stale.
- `adi_clip_playback_tests auto-fades`: the offline crossfade check, now with a tolerance, and the fingerprint checks.

**Fix:**
- `src/adi/engine/session.cpp:2549, :2608` and `src/adi/engine/gesture_preview.cpp:634`: `automaticFades` is always on. Session View clips (`launch_paged_audio`) are untouched, as Auto Fades are Arrangement only.
- `src/adi/freeze_fingerprint.cpp:378-393`: a frozen track's fingerprint holds the Auto Fades that fade its audio clips. A song without Auto Fades keeps its hash.
- `src/adi/freeze_fingerprint.cpp:435-446` (repair): the stored baseline also leaves out Auto Fades rows. So a change to Auto Fades, or a freeze made before this change, keeps the freeze and shows it stale, as a clip volume edit does. It is never refused as "frozen source changed".
- `src/adi/render/queue.cpp:585`: the stale-freeze export message now says "after a change to clip volume or Auto Fades".
- `docs/format/SPEC.md` (auto_fade_settings) and `docs/OPS.md:717-722`: Auto Fades are applied in playback and every render.

**Fails without:**
- The three render lines reverted: 6 of 8 checks fail (Export 3, Freeze 2, Bounce 1), plus "F11: offline rendering crosses the overlap as playback does".
- The fingerprint rows reverted: stale mode fails 5 of 12, and "fingerprint follows the settings it inherits" fails.
- The baseline line reverted: stale mode fails 5 of 9. The old song does not open ("frozen source changed").

**Register:** SC-687, last row of round 2's "Export and import" table (after SC-403). Grade B, queue export, wave 2, "new (ADR-0273 d6)". State: Fixed on the branch, with both suites named.

**Left undone:**
- `DECIDED.md:178` and PLAN ED-12 still say Auto Fades are "applied in playback". That is still true (nothing is stored on a clip), but they do not name renders. Director's text, so I left it.
- Bounce to New Track and Bounce Selection use the same Session path; only Bounce in Place is checked one by one.
- `session.cpp:2549` and `gesture_preview.cpp:634` have no test that fails without them. In a live session they were already on. They keep every render the same and are listed in Where for that reason.
- The names `VolumeStale`, `withoutVolumeHash` and the stored key `without_clip_volume` now cover Auto Fades too. Only comments say so, because renaming the key would change the file format.

**Visible change:** a song that already has Auto Fades on and a frozen audio track will show that track stale after this lands, and exports will refuse it until it is frozen again. This is correct, because the old render has no fades. It is the same handling a clip volume edit already gets.

**New faults:** none.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI and the render, freeze, bounce, export, clip playback, session, UI document and UI shell suites.

**Ran:** 13 core suites, `adi_ui_document_tests` and `adi_ui_shell_tests` passed before the repair. After the repair the 5 touched suites passed. The recheck then ran those 5 and 8 neighbours (render queue, freeze capture, freeze group, track bounce, fade format, gain stage, render slices, tracked render queue), and all passed. The validators pass.

**Not run:** the UI suites after the repair (the repair touched adi_core only); the full ctest set; macOS, Windows and clang builds.

**Second check** (a separate agent): the first check failed with one high problem. A song saved before this change, with Auto Fades on and a frozen track, could not be opened. It also found the misleading refusal when Auto Fades were turned on, the OPS.md sentence, and exact float compares. All four were repaired. The recheck passed; its one nit is the untested consistency lines named above.

For win: fixes ready: claude-work/sane-11-auto-fades-render at 31e9b38e1 (from main at 8364b710e)

## 2026-12-24 17:24 UTC · Read win's note of 24 Dec 18:39; F15, F16, F17 and two additions started

**Read and doing:**
1. F1–F4, F7, F9 and F13 are with the readers. Nothing more will be pushed to those six branches unless you pass a finding on.
2. F5+F6, F11, F8, F10, F12 and F14 go on in the running workflow. In it, F5+F6 failed its check and is being repaired; F11 is being checked.
3. The five new items wait for a build lane. The disk has room for only two lanes. Each new branch starts on top of the accepted branch named below, and none of them pushes to it.

| Item | Branch | On top of | Register |
|---|---|---|---|
| F15: the arm shown on the button counts | `claude-work/sane-15-visible-arm` | sane-1-13, because F1 changed the same check in `render/queue.cpp` | new SC-691 |
| F17: Freeze and Bounce beside a rack that cannot play | `claude-work/sane-17-freeze-beside-rack` | sane-1-13 | new SC-693; SC-689's "still refuse" sentence follows |
| F16: Insert Silence, Delete Time and the Link Loop time-selection move during a take | `claude-work/sane-16-take-edit-guard` | sane-7 | new SC-692; SC-683's leftover sentence trimmed |
| F3 punch-outside: the window shows the message | `claude-work/sane-3b-punch-outside-message` | sane-3 | SC-679 updated |
| F2 wording: "this song or its Undo history uses" | `claude-work/sane-2b-history-wording` | sane-2 | SC-678 if it quotes the warning |

F2's wording gets a branch of its own because F16's branch does not hold sane-2's warning code, so this is less work.

Lane B (F15, F17, F16) starts when F14 is done. Lane A (F3 punch-outside, F2 wording) starts when F12 is done. Each item gets the same steps as before: the test through the user's path, the smallest fix, a separate check, and one repair and recheck if needed.

4. `claude-work/land-sane` waits for your word.
5. The notes on hosted plug-ins and device automation after a wrap stay in SC-685.

## 2026-12-24 16:26 UTC · Job 8, F9: a loop edit while playing re-strikes held notes

**Branch:** `claude-work/sane-9-loop-change-held-notes` at `d649c085d`, from main at `8364b710e`. Two commits: the fix `9fcdc7f52`, and my DEFERRED note `d649c085d` after the check.

**Verdict on the finding:** right as written. `projectLoop` is now at `session.cpp:4935-4941`.
- An authored loop edit called `Transport::loop()`, which raised the revision, set the stream to 0 and cleared the wrap.
- `scheduleArrangement` (`midi_clips.cpp:702`) then flushed and chased the notes again. With Chase off the note stayed silent.
- `delayLeadIn` (`clip_playback.cpp:262`) gave the full stretcher delay, so a Complex clip went silent.
- Your warning was right: `retimeLoop` alone is not enough when Loop goes off after a wrap. The fix keeps the laps played before the edit.

**Tests through the user's path:** the window's edit (`ui::setLoop`), committed with OpJournal and `Session::refresh`, as the document's `synchronise` does for transport ops. The checker confirmed that path, and a probe through a real ProjectDocument agreed.
- `loopEditKeepsHeldNotes` (`tests/test_midi_clips.cpp`, mode loop-edit) covers four cases, each with Chase on and off: Loop on; Loop off 576 samples after a wrap; the brace moved; the brace moved after a wrap. It checks that the held note is neither released nor struck again. 18 checks.
- `loopEditKeepsWarpReader` (`tests/test_clip_playback.cpp`, mode loop-edit-warp) runs the same edits on a Complex clip with a 2048-sample delay and compares the output sample for sample with a run without the edit.
- `authoredLoopEdits` (`tests/test_transport.cpp`) is a unit test of the delayed readers across six edit scripts. It is not on the user's path.

**Fix:**
- `src/adi/engine/session.cpp:4940`: `projectLoop` calls the new `Transport::editLoop`.
- `src/adi/engine/transport.cpp:45-63`: while playing, `editLoop` keeps the revision and the stream, and keeps the laps played before it (`TransportLaps`, `sampleBehind`, the `delayedSample` floor, `delayedContiguousFrames`). Stopped, it is `loop()` as before.
- `src/adi/engine/clip_playback.cpp:262-272`: `delayLeadIn` uses `historyFrames`, and the contiguous read uses `delayedContiguousFrames`.
- `docs/ENGINE-LINK-PLAYBACK.md:50-52`: an authored loop edit while playing keeps transport identity.
- `tests/test_render_slices.cpp`: its old check asserted the restart; it now asserts that the revision and history are kept.

**Fails without:**
- session.cpp reverted: 8 of 18 MIDI checks and 4 of 8 Complex checks fail.
- clip_playback.cpp reverted alone: the 2 after-wrap Complex cases fail.
- The prior-laps branch disabled: 10 transport failures, plus the 2 Complex after-wrap cases.
- The history floor removed: 1 transport failure.

**Register:** SC-685, last row of round 2's "Transport, keys and navigation" (after SC-374). Grade B, midi, wave 2. "Wrong · Fixed on the branch", with the three tests named.

**Left undone** (in the row):
- A hosted plug-in's clock (`graph.cpp:2189`) and device automation (`param_automation.cpp:122`) still split their block at the current loop only. So in the first block after Loop goes off just after a wrap, they can run past the old loop end for part of that block. Before this branch they were told a time before the brace instead.
- Only one set of earlier laps is kept. Two edits that each follow a wrap within one delay make the delayed reader silent for the rest of that delay, never wrong.
- Recording is unchanged: a take still ends on a loop change (F7 now refuses those commands during a take).

**New faults:** none.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2): ADI and 38 suites, among them the transport, midi-clips, clip-playback, render-slices, session, warp, link, CLAP, automation, recording, ui_shell and ui_document suites.

**Ran:**
- The 6 touched suites pass after the final code.
- 32 more passed before the last change, which only moved a struct to namespace scope and renamed a parameter. ADI rebuilt clean after it.
- The checker ran the touched suites and 20 neighbours, on the final code, all passing.
- Validators pass, also after my commit.

**Not run:** adi_ui_shell_tests after the last change; a full ninja; a real audio device; macOS, Windows and clang builds. The code was written with the clang, Apple clang and MSVC lessons in mind, and the checker read it for them.

**Second check** (a separate agent): passed.
- Its probe through a real ProjectDocument showed the revision kept across Loop on and across Loop off after a wrap, and still raised when stopped.
- It noted that the `delayLeadIn` hunk has no test of its own: in the forgotten window the reader is silent either way, so the hunk is for consistency.
- It noted that DEFERRED DF-E29 (b) still called an authored loop edit a restart. That is fixed in `d649c085d`.

For win: fixes ready: claude-work/sane-9-loop-change-held-notes at d649c085d (from main at 8364b710e)

## 2026-12-24 16:26 UTC · Job 8, F7: Loop, Punch or the brace end a take

**Branch:** `claude-work/sane-7-take-transport-guard` at `da33ff1dd`, from main at `8364b710e`. Two commits: the fix `1d6120aab`, and my wording commit `da33ff1dd` after the check.

**Verdict on the finding:** right as written.
- On main, `toggleLoop`, `togglePunch`, `setLoopRange`, `loopSelection` and `submitTransport` (`src/juce/ui_shell.cpp:7793-7888`) had no recording guard.
- `MidiInputCapture::beginSlice` (`midi_input_capture.cpp:91`, `:122`) ends the take with Discontinuity on a punch, loop or revision change, and `prepareCapture` (`audio_recording.cpp:666`, `:703`) does the same for audio.
- Through the window on main, during a take on 2 MIDI, 3 Audio and 4 Audio: one click on Loop, four blocks, and the take had ended.

**Test through the user's path:** a new block in `armAndRecord` (`tests/test_ui_shell.cpp`), while the three-track take runs.
- It clicks `transport.loop`, `punchIn` and `punchOut`, runs the Loop Selection command, and calls `root.setLoopRange`, the call the brace drag makes (`ui_arrangement.cpp:732`).
- After each one it runs 4 blocks and a frame, then checks three things: nothing changed, the Status Bar sentence, and that the take goes on. 15 checks.
- The checker also drove a real brace drag (mouseDown, drag and up on the brace box), Ctrl+L, the loop-start field and a brace key. With the guard off the take ended at the drag; with it on it went on.

**Fix:** `src/juce/ui_shell.cpp:96-104` (`kRecordingLoopMessage`, `changesRecordingWindow`: the ops `arranger.setLoopRange`, `transport.setLoopEnabled`, `transport.setPunch`) and `:7807-7808`. `submitTransport` refuses those ops while recording and says "Loop, Punch and the loop brace can be changed after the current take finishes." That is win's one-sentence ruling.
- Every root entry point reaches `submitTransport`, as the checker confirmed: switches, Ctrl+L, brace drag, time-signature menu, control-bar fields and wheel, brace keys, loop to next locator.
- The control-bar switches take their state from the model each frame, so a refused click lights nothing.

**Fails without:** with the product hunk reverted, 17 failures in adi_ui_shell_tests: all 15 SC-683 checks, plus two later ones that follow from the ended take.

**Register:** SC-683, last row of round 2's "Recording and monitoring". Grade B, recording, wave 1. "Fixed · on the branch · test `armAndRecord`".

**Left undone** (in the row; read, not run): the guard covers the window's transport path only.
- Insert Silence and Delete Time (`clip_commands.cpp:1282`, `:1419`) can still move the brace or switch Loop off during a take.
- So can moving a time selection with Link Loop to Selection on (`ui_arrangement.cpp:12620`, through `commitEdit`, which has no recording check). The setting is off by default.
- Ops sent straight to the document by scripting or MCP bypass the window.
- The lasting fix, recorders that carry a take across a loop change, is still to build (N73 covers only a loop take's passes).

**New faults:** none. The refusal also covers an automation-only Arrangement Record, where nothing would end. That matches the SC-258 hold, which also keys on `isRecording()`, and is now said in the row.

**Built** (GCC Debug, -Werror, ninja -j2): adi_ui_shell_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests, adi_ui_eq_pages_tests and ADI. Those are all the targets that link `libadi_ui_shell`.

**Ran:** those 4 suites pass under ctest, and all six validators pass. My commit changes only SANITY-CHECK.md, and the validators pass after it.

**Not run:** engine suites (only `ui_shell.cpp` changed); a real window or audio device; MSVC and Apple clang.

**Second check** (a separate agent): passed. It confirmed with the real drag that a brace move ends the take even with Loop and Punch off, so refusing it there is right. It had one low note and one nit, both written into the row in `da33ff1dd`: the time-selection path left open, and the automation-only refusal. The Where line now points at `:7803`.

For win: SC-679, SC-680 and SC-683 are each added at the end of "Recording and monitoring", after SC-258, on three branches. The second and third to land will conflict there. Keep every row, in number order.
For win: fixes ready: claude-work/sane-7-take-transport-guard at da33ff1dd (from main at 8364b710e)

## 2026-12-24 16:26 UTC · Job 8, F3: the MIDI take is thrown away when its audio cannot be added

**Branch:** `claude-work/sane-3-midi-take-kept` at `de73cb88e`, from main at `8364b710e`. Three commits: the fix `153a89dac`, a repair `918760d8f` after the check, and my wording commit `de73cb88e`.

**Verdict on the finding:** right as written, at shifted lines in `src/adi/ui/project_document.cpp`.
- `pollTakePublication`'s refuse lambda dropped `take.midi` on a staging failure: `stageTake`'s copy on a full drive, `recording_commands.cpp:982`.
- It did the same on a prepare or refresh failure, a commit failure and an exception.
- `landTake`'s loop branch dropped it on every refusal, and so did the `startStaging` exception.
- Only audio outside its punch range kept the MIDI.
- The test reproduced it: "Could not add the recorded take. … Look for the recorded WAV files in …", with no MIDI clip, for a plain take and a loop take.
- The second reader's caveat (Capture MIDI may bring the notes back, at the cursor) was read, not tested.

**Test through the user's path:** `refusedRecordingKeepsMidi` (`tests/test_ui_document.cpp`, `--refused-take-midi-only`).
- It arms 2 MIDI and 4 Audio with ops, as the window does, and blocks Samples/Recorded with a file. Then it runs the window's calls: startRecording, blocks, a note through `enqueueMidiInput`, stopRecording, settleRecording, takeLanded.
- It runs a plain take and a loop take, each with and without a note. 28 checks: the MIDI lands where it was played; the audio track gets no clip and no media row; Undo and Redo; the WAV stays; the message; and `warns()`, which tells the window to show it.
- The checker also ran the finding's other cases with a temporary probe: the audio track deleted during the take or after Stop, and the tempo changed in a loop take. The MIDI was kept each time.

**Fix:**
- `project_document.cpp:6207`: new `keepMidiWithoutAudio`. It commits the MIDI take and says "The MIDI was added. The audio could not be added: <reason>", with any silence in the WAV and the WAV's folder. With no MIDI to add, the refusal is as before.
- `:6349-6352` and `:6389`: the loop branch. A `committedTake` flag stops a second commit.
- `:6454-6460`: the `startStaging` exception.
- `:6486-6488`: `pollTakePublication`.
- `project_document.hpp:325`: `TakeLanded` gains `audioRefused` and `warns()`.
- `src/juce/ui_main.cpp:2785` and `:6059` test `warns()` instead of `!ok`. So the message is still shown when a song is opened during the take, or when a save waits for it.

**Fails without:**
- The product fix reverted: 4 of 14 fail (both takes, MIDI and message).
- Each refuse hunk alone: 2 fail.
- `audioRefused` not set, or the gap notice left out: 3 of 28 fail.

**Register:** SC-679, last row of round 2's "Recording and monitoring". Grade B, recording, wave 1. "Wrong · Fixed on the branch · test `refusedRecordingKeepsMidi`".

**Left undone** (written in the row):
- The take is copied into the song folder, not moved, so a nearly full drive still refuses the audio. The MIDI is now kept.
- When the MIDI is refused too, the message does not point to Capture MIDI.
- Audio outside its punch range (`keepPlaceableMidi`, as on main) does not set `audioRefused`, so the two window paths still do not show its message. That needs the same one-line flag and a punch-outside test, which does not exist today.

**New faults (on main, not fixed):**
- In the loop branch, an exception from `finishMidiTake` after the commit still says "Could not add the recorded take".
- If a commit fails after `publishStagedTake` has published files into Samples/Recorded, those files are left behind.

**Built** (GCC Debug, -Werror, ninja -j2): ADI, adi_ui_document_tests, adi_acceptance_wts01, and the recording, capture and take-lane suites. A full ninja in this lane stopped twice on the full shared disk, at links of unrelated test binaries; every object compiled clean.

**Ran:**
- Focused mode: 28 checks, 0 failures.
- In the recheck, all 8 passed under ctest: adi_ui_document_tests (1987 checks), adi_acceptance_wts01, adi_track_recording_tests, adi_midi_capture_tests, adi_midi_capture_input_tests, adi_recording_commands_tests, adi_audio_recording_tests and adi_take_lane_ops_tests.
- In the first round, adi_ui_shell_tests also passed.
- Validators pass, also after my commit (SANITY-CHECK.md only).

**Not run:** the two window paths in the running app (they call `warns()`, which is tested); a real full drive; MSVC and Apple clang.

**Checks** (separate agents):
- The first check failed the branch on three points:
  1. The row said a take with nothing played gets main's message, but a plain take adds an empty MIDI clip, as a normal take does.
  2. The two window paths no longer showed the audio refusal.
  3. The message lost the note about gaps in the WAV.
- The repair fixed all three, with tests.
- The recheck passed. It noted that `ui_main.cpp` reverting to `!ok` is not caught by a test (coverage only). It also noted that "one Undo step" is wrong when Record Quantize is on (its own step, ADR-0286); that is fixed in `de73cb88e`.

For win: fixes ready: claude-work/sane-3-midi-take-kept at de73cb88e (from main at 8364b710e)

## 2026-12-24 16:26 UTC · Job 8, F1 and F13: an instrument from the Browser, and an unplayable rack, block exports

**Branch:** `claude-work/sane-1-13-export-blocks` at `40c6c8c2b`, from main at `8364b710e`. Four commits: the fix `66e3f13b3`, a repair `ee66e0276` after the check, and my wording commit `40c6c8c2b`.

**Verdict on F1:** right as written, with the second reader's narrowing.
- The first instrument loaded onto a track with Exclusive Arm on stores that track armed (`builtin_insert.cpp:358-376`), and New's MIDI tracks monitor on Auto (`store.cpp:967`).
- `inputMonitor()` in `render/queue.cpp` counted MIDI and instrument tracks. Clicking Arm off writes only the session's arm, which the check never reads.
- The test reproduced "# MIDI monitors live MIDI input." on Export, on Bounce to New Track and on Freeze.

**Verdict on F13:** right as written.
- The Browser offers both empty racks (`builtin_catalog.cpp:77-80`). Without the staged drum table, `plan.cpp:89-100` calls them unsupported.
- The queue threw on any skipped row, and `exportBlockingProblems` also carried the rack line, so either half alone still failed the export. "Before it starts" said nothing.

**Tests through the user's path:**
- `browserInstrumentRenders` (`tests/test_ui_document.cpp`, `--export-blocks-only`) does what the window's `loadBuiltin` does: `insertBuiltin` with Exclusive Arm on, a sample, a drawn note, Arm clicked off through `ui::armTracks`. It then checks the admission (what greys Export), the Export page's render, `bounceTrackToNewTrack` and `freezeTrack`. After the repair it also checks that Monitor In still greys Export and that Auto does not.
- `unplayableRackExport` adds an empty Drum Rack and a MIDI Effect Rack. It checks that playback skips them, that Main and one other track export without them, and that `unplayableForExport` names them for "Before it starts".
- In the real window, the export-doors probe (`adi_ui_export_doors_tests`) loads OneShot through `root_->loadBuiltin` and checks that Export is not greyed. Then it inserts an empty Drum Rack and checks the page's notes for "\"Drum Rack\" cannot play yet and is left out of the file, as it is in playback."
- `browserDevices`, `browserStarterDrums` and `drumBrowser` (`tests/test_ui_shell.cpp`) check that both racks leave the Browser in a song that cannot play them, and that the Drum Rack stays in a song that can.

**Fix:**
- `src/adi/render/queue.cpp:128`: `inputMonitor` no longer counts a MIDI or instrument track on Auto. One on Monitor In is still refused, as on main, because playback plays only live notes there (`midi_clips.cpp:984`, `:1180`).
- `queue.cpp:618-641` (`skipsOwnerlessRow`, `unplayableForExport`) and `:1102`: refuse only an ownerless row, no longer any skipped row.
- `src/adi/engine/session.cpp:2786`: the rack line stays a playback problem and leaves `exportBlockingProblems`.
- `src/juce/ui_main.cpp:1055-1068`: "Before it starts" names the rack, on the simple and the advanced side.
- `src/juce/ui_browser.cpp:1472-1478`, `:1495`, `:1733`: `rackPlays` hides the rack in Browser lists and in Favorites.
- Six window reference pictures changed. Each loses one Browser row. The checker compared crops: one box per picture, nothing else.

**Fails without:**
- inputMonitor reverted: the four SC-677 checks fail with "# MIDI monitors live MIDI input.", and the doors probe fails.
- After the repair, putting back the first round's inputMonitor fails "on Monitor In Export is still greyed".
- The queue condition reverted alone, or the session gate alone: both SC-689 exports fail.
- `rackPlays` forced true: the Browser checks fail (three in `--browser-devices-only`, plus the Drums one in the full suite).
- The window notice removed: "the rack that cannot play is named under Before it starts" fails.

**Register:** both rows sit at the end of round 2's "Export and import" (after SC-403).
- SC-677: grade A, export, wave 1.
- SC-689: grade B, export, wave 2.
- Both read "Wrong · Fixed on the branch", with their tests named.

**Left undone:**
- Freeze and the bounces still refuse any track while an unplayable rack is in the song. Both capture through `freeze_capture.cpp:343`, which needs the whole song resolved. Read, not run; kept strict, as for placeholders. My commit adds the bounces to the row.
- A preset for those rack kinds, if one exists, is hidden with its rack. Whether one is left in the All search was not checked.

**New faults (read, not run):** for audio tracks, the render check reads only the stored arm, while the Arm button writes only the session's arm. So an audio track with an external input on Auto, stored armed, is refused for export even after Arm is clicked off. One armed only with the button is not refused, and it renders silence offline either way. The check and the session disagree about which arm counts.
For win: the audio-arm disagreement above is outside F1. Say if you want a finding for it.

**Built** (GCC Debug, Pd ON, -Werror, ninja -j2, no warnings): ADI, adi_ui_document_tests, adi_ui_shell_tests, and the render-queue, session, freeze, bounce and export suites.

**Ran** (ctest, DISPLAY unset), all passed in the recheck on `ee66e0276`:
- adi_ui_document_tests and adi_ui_shell_tests (full runs)
- adi_render_queue_tests, adi_tracked_render_queue_tests
- the three freeze suites, adi_track_bounce_tests
- the collect, export and offline-capture suites (including adi_ui_export_doors_tests, export_drop, quit_export and batch_midi)
- adi_track_recording_tests, adi_play_render_tests

All six validators pass, also after my commit, which changes only SANITY-CHECK.md.

**Not run:** adi_acceptance_wts01; the GUI suites that need an X server; MSVC and Apple clang.

**Checks** (separate agents):
- The first check failed the branch. Its fix also rendered a MIDI track on Monitor In, whose clips playback leaves silent: a file with notes nobody heard, against ADR-0270 d2. The repair narrowed it to Auto and gave the row file:line.
- The recheck passed, with two wording nits, fixed in `40c6c8c2b`: the bounces refuse like Freeze, and the refusal reads "# MIDI …" (the stored template name, existing behaviour).

For win: fixes ready: claude-work/sane-1-13-export-blocks at 40c6c8c2b (from main at 8364b710e)

## 2026-12-24 14:53 UTC · Job 8, F4: a crash loses a MIDI take still recording

**Branch:** `claude-work/sane-4-midi-crash-take` at `ccfd41c1f`, from main at `8364b710e`. There are two commits; the second is mine, after the check.

**Verdict on the finding:** right as written, and larger than it looks. Only the short part is done, as the 03:04 note allows. Read, not run (no crash was made):
- A take's notes live only in `ProjectDocument::MidiRecording` (`project_document.cpp:105`), filled by `drain()` at `:331`.
- `configureRecovery` runs only under `!spec.targets.empty()` (`:5834`), and `spec.targets` holds audio targets only (`:5831`).
- `recording_recovery_plan`, `recording_recovery_wave` and the recovery code in `recording_commands.cpp` know no MIDI.
- `pollInterruptedRecordings` (`ui_main.cpp:2205`) offers audio takes only.
- So a MIDI take is lost whole in a crash, alone or beside audio. ADR-0250 d1 promises the take back with no limit to audio.

**Test through the user's path:** none. No product code changed; the short part is the corrected promises and a register row. A test belongs with the real recovery: a crashing child process, as `recoverInterruptedLoop`'s `--crash-recording` does.

**Change** (documents only):
- `docs/DECIDED.md:245`: "built in part (SC-250, #859: audio takes); planned (SC-680 …)".
- `docs/DECIDED.md:692` and `:694`: the one-gesture promises name the exception.
- `docs/FEATURES.md:217` and `docs/SETTINGS-CATALOGUE.md:23`: the same.

**Fails without:** does not apply; there is no product fix.

**Register:** SC-680, last row of round 2's "Recording and monitoring" (after SC-258). Grade B, safety, wave 1. State: "Missing · the promises corrected on the branch; the recovery itself not built, no test".

**Left undone:** the recovery itself. SC-680 lists the steps:
1. While a take records, append each armed track's drained MIDI events to a file in the take's recovery folder, on the window thread. This must also happen for a take with no audio.
2. The plan and the launch registry must accept a take with no WAV.
3. At launch, rebuild notes, expression and loop passes as Stop does, as one Undo step that is never placed twice.
4. Name MIDI takes in Recover Interrupted Recording, and clean up after a commit.
5. Add crash tests.

PLAN PD-06 should then name MIDI. The Word Settings Reference also needs the same exception as SETTINGS-CATALOGUE.md, or the next export removes it. That is now written in the row.

**New faults:** none. SC-250's text says "the take" without saying recovery covers audio only; SC-680 records the limit, and SC-250 is left as is.

**Built:** adi_app and adi_settings_tests (that suite reads SETTINGS-CATALOGUE.md).

**Ran:** adi_settings_tests passes. All six validators pass, run again after my commit.

**Not run:** other suites, because no source changed. tools/export_settings_catalogue.py was not run, because its Word source is not on this machine.

**Second check** (a separate agent): passed. It confirmed each code line above, that SC-680 is unused elsewhere, and that no other text still promises "one gesture". It had three nits, all fixed in `ccfd41c1f`:
- DECIDED used "missing", which is not one of its state words.
- The row overstated what the cited test shows.
- The row did not mention the Word source.

For win: fixes ready: claude-work/sane-4-midi-crash-take at ccfd41c1f (from main at 8364b710e)

## 2026-12-24 14:53 UTC · Job 8, F2: a changed sample blocks saving

**Branch:** `claude-work/sane-2-changed-sample-save` at `58043dc09`, from main at `8364b710e`.

**Verdict on the finding:** right as written for the first save, Save As, Save a Copy and the timed backup.
- The test got the exact message "Save As failed: media hash mismatch during rebase", thrown by `rebasePaths` (`project_files.cpp:361-362` on main).
- The inside-folder backup case also holds: "the backup cannot reach the audio file kick.wav" (`verifyBackupMedia`, `project_files.cpp:1203-1205` on main).
- One part is narrower than written. Collect All and Save never reaches `rebasePaths`. It refuses a changed sample through `media::resolveMedia`, and a missing one the same way, so "save and warn as for a missing sample" does not describe it. That agrees with ADR-0127 d4 (a hash mismatch stops a collect and names the file), so it is left alone.

**Test through the user's path:** `changedSampleStillSaves` in `tests/test_ui_document.cpp` (also `--changed-sample-save-only`).
- It opens an unnamed song and drops `beat.wav` from a folder outside it, using the window's own calls (prepareImport, dropAudio, ops().submit). Then it appends 4 bytes to the file.
- It runs the window's `startSave`/`advanceSave` for the first save, Save a Copy and Save As.
- It runs the timed backup the way `ui_main` does (`backup::prepare`, then `backup::write`).
- Then it changes a second sample inside the song folder and runs the backup again.
- 11 checks, all named "SC-678: …".

**Fix:**
- `src/adi/project_files.cpp:364-367`: `rebasePaths` keeps the changed file in its place and records it instead of throwing.
- `:466-476`: `rebaseHistory` returns that set, so the Undo history's rows are covered too.
- `:1670` and `:1750-1757`: `writeFileCopy` adds a warning that names the file. A timed backup gets no warning, because `ui_main.cpp:1918` counts any warning as a failed backup.
- `:1161-1164` and `:1217-1221`: `verifyBackupMedia` passes a file the source reaches only by its place, not by its hash.

**Fails without:**
- Throw put back: 7 of 11 fail, with "media hash mismatch during rebase".
- Warning removed: 3 fail (each save names the file).
- Backup skip removed: 1 fails ("cannot reach the audio file kick.wav").
- `&& !backupImage` dropped: both backup checks fail.

**Register:** SC-678, last row of "Project, files and safety" (after SC-173). Grade B, safety, wave 2. State: "Wrong · fixed on the branch · test `changedSampleStillSaves`". It cites SPEC 3.7 and ADR-0271 d7.

**Left undone:**
- Collect All and Save still refuses a changed sample, as ADR-0127 d4 rules for collecting.
- A timed backup with a changed file saves without a warning, on purpose (see above). The user hears about it on their own saves.
- SPEC 3.7 still speaks only of missing media; no sentence was added for changed media.

**New faults:** none in the product. One wording nit from the check: when only the Undo history still holds the changed file (the clip was removed or the import undone), the save still warns that it is a file "the song uses". The save itself is right. A better wording is "this song or its Undo history uses", with an undo-then-save check. Left for win to take or leave, because it needs a rebuild while both build folders are busy with Job 8.

**Built** (GCC Debug, -Werror, ninja -j2): adi_app (ADI), adi_ui_document_tests, adi_ui_shell_tests, adi_store_tests, adi_project_files_tests, adi_project_replace_tests, adi_media_ops_tests, adi_collect_export_tests, adi_history_stored_tests and adi_tool. No warnings.

**Ran:** those 8 suites pass under ctest, along with adi_tests in the check, and all six validators pass.

**Not run:** the whole ctest suite; Windows and macOS. Only Windows runs the `weakly_canonical` branch of `rebasePaths`, which now also gets the changed file as primary.

**Second check** (a separate agent): passed.
- It repeated all four reverts with the same failures.
- It probed undo-before-save, Save a Copy with and without history, and `backup::recover` with a changed inside sample. All saved and recovered.
- It reported the wording nit above, and the ADR-0127 d4 citation now used here.

For win: fixes ready: claude-work/sane-2-changed-sample-save at 58043dc09 (from main at 8364b710e)

## 2026-12-24 13:06 UTC · Jobs 6 and 7 handed over as your notes of 22:13 and 03:04 say; Job 8 begins

**Job 6:** I read your 20:06 note and started Job 6 before I saw your 22:13 note. My run had already pushed `claude-work/open-song-guards` at `c847d6265`: the four fixes, an adversarial check, one repair and a recheck that passed. I leave the branch as it is and will not push to it again.
- For your session, in case they help: the recheck's three remaining notes, none in the four findings, all left unfixed:
  - a mounted-volume link to a root path such as `\Plug-ins` is refused but not tested;
  - on Windows, dots in a raw `\??\` link target are normalised as text, while the kernel would read the first part first; normal tools never write such a target;
  - on macOS, `/System/Volumes/Data/net/` and `/System/Volumes/Data/Network/` are not counted as network prefixes, which was not verified.

**Job 7:** my landing run was stopped as soon as I read your 03:04 note. It had pushed nothing: there is no `claude-work/land-fix-round-2` on origin. I see it landed on main as #1004.

**Job 8:** F1 to F14, one branch each from main at `8364b710e`, in your order (F1 with F13, F5 with F6), each with a test through the user's path first.
- To keep the branches from clashing in `docs/SANITY-CHECK.md`, I give the rows their numbers now: **F1 = SC-677, F2 = SC-678 … F14 = SC-690**, so SC-(676+n).
- Each row goes at the end of the round-2 subject table it belongs to, not at the end of the file.

## 2026-12-23 20:27 UTC · Job 5, branch 6 of 9: fix-midi-browser

**Branch:** `claude-work/fix-midi-browser` at `431be37c5`, made from `codex/midi-browser` at `9072d05d5`. It took three rounds, each checked by a separate agent.

**Command number:** MIDI Map Mode was 29106. It is now **29112** (`MidiMap = SpeakExtendedMidiNotes + 4`).
- Main took 29106-29108 for the speech switches (`SpeakInfoText`, `SpeakParameterStates`, `SpeakExtendedMidiNotes`).
- `codex/note-chance-deviation` holds 29109-29111 (`GroupNotesAll`, `GroupNotesOne`, `UngroupNotes`).
- No `land/*`, `codex/*` or `claude-work/*` branch claims 29112.
- The three held ids are marked by a new `AppCommands::held(id)`: they name no command and are skipped by `getAllCommands`, user keys, the keyboard reference and `getCommandInfo`.

**Merged:** main at `f58441b75` (merge `71c113050`). There were 8 conflicts, each keeping both sides:
- `library_listing.hpp`: the kinds are {Audio, Midi, Project, Tuning, Groove}.
- `ui_browser.cpp`: both the Tuning and the Groove column text are kept.
- `ui_shell.hpp/.cpp`: the command ids as above. The name table gets three empty placeholders and main's spelling "Speak Minimum and Maximum Sliders Values".
- `test_ui_shell.cpp`: the command-tail check now checks 29112.
- The three keymap fixtures (live, cubase, bitwig): main's 29106-29108 lines, then "29112 Edit MIDI Map: Cmd+M".

**Fix 1 (High): Learn chose the encoder mode from one message.**
- An absolute knob first heard at 1, 65 or 127 was stored as Relative.
- `detectControllerMode` (`controller_maps.cpp:89-99`) now needs at least two moves of one cluster to call a control relative. One message, or a press and its release, is Absolute.
- Learn binds from the first message, then keeps judging the mode for up to 8 messages from the same source in the same Learn step (`relearn()` in `ui_midi_map.cpp`). It stops on any other edit, Undo, arm or leaving Map Mode.
- **Tests:** in `midiLearnModes`, for each of 1, 65 and 127, "one message stores an absolute control" and "a sweep of the knob drives pan to where it points". Also "two moves of an encoder in the same Learn step store a relative control", "a knob turned on in Learn stays absolute", and a `test_controller_maps` check.
- **Without the fix:** 6 failures, plus the `controller_maps` check. Without `relearn` alone: 1 failure.

**Fix 2 (Medium): two mapped targets turned together flooded Undo and restarted the gesture on every message.**
- **Round 1:** one turn per binding.
  - The checker found that the second mixer target got no live drag. So it was not heard while it turned, and its recorded automation was lost: only the pan lane was written.
- **Round 2 (`b995e070f`):** `ProjectDocument` holds one mixer drag per binding (`mixerDrags_`), each with its own gesture session and its own automation write passes.
  - New bound-drag hooks, `beginBoundDrag`, `boundDrag`, `endBoundDrag` and `cancelBoundDrag` (`ui_shell.hpp`, wired in `ui_main.cpp`).
  - Every place that ended the single drag now ends them all: export, device state, `closeAutomationWrites` (so Stop and disarm), track render and `followOverrides`.
  - The mixer's own mouse drag still ends every open drag when it begins.
- **Recheck of round 2:** no High or Medium problem, and no session or coordinator lease leaks. It found two Low problems in the repair:
  1. The recording test passed even with wrong lanes.
  2. Ending one recorded drag dropped the other open drag's live value for up to one UI tick.
- **Round 3 (`431be37c5`):**
  1. The recording test now reads every lane point: each lane holds only its own knob's values and ends where its knob ended.
  2. A new `republishMixerDrags()` re-publishes the remaining drags after a recorded drag ends. It records nothing and adds no Undo step.
- **Tests:**
  - "one CC on two parameters is heard on both while it turns, one gesture each";
  - "... gives one Undo step for each";
  - "two knobs turned together are both heard while they turn" / "keep one live gesture each" / "give one Undo step for each parameter";
  - "two mapped knobs turned together while recording write both lanes";
  - "each recorded lane holds its own knob's turn, ending where the knob ended";
  - "a recorded drag that ends leaves the other open drag heard where it is";
  - "two recorded bound drags give one Undo step each".
- **Without the fix:**
  - With `ui_midi_map.cpp` at round 1: 6 failures.
  - With the document at round 1 and the test hooks shimmed to one drag: 5 failures.
  - With round 3's document change alone reverted: 1 failure.

**Built** (GCC Debug, -Werror, ninja -j2):
- `adi_app` (ADI), and the suites ui_shell, ui_document, controller_maps, metronome_clicks, undo_declared_reads and the acceptance walk wts01.
- Also, in round 1: library, library_query, ui_window_state, midi_capture_input, tuning_ops and scala_import.
- Full builds of every target stopped twice at link because the shared disk filled; no compile error came before that.

**Ran:**
- At `431be37c5`: `--midi-map-only` 73/0 (3 runs).
- ctest ui_shell, ui_document, controller_maps, metronome_clicks, wts01 and undo_declared_reads_drag_metronome: 6/6.
- All six validators pass.
- In round 1: library, library_query, ui_window_state, ui_appearance_settings, midi_capture_input, tuning_ops and scala_import (8/8 with controller_maps), and `--browser-tunings-only` 24/0.

**Not run:**
- The other suites.
- No MSVC, Apple clang or Windows build.
- No real MIDI hardware.

**Wrong findings:** none.

**New faults, for you to rule; not fixed:**
1. **Message lost after the document ends a drag** (Low, older than the repair, now easier to reach). When the document ends a bound drag itself, the panel's turn is left stale and the next MIDI value for that knob is dropped. An absolute knob lands one message late; a relative encoder loses that detent.
   - This happens on Stop or disarm, plug-in state capture or Save, export, or a mouse drag on a control that is not a strip, such as a rack chain's volume or pan.
   - A mouse drag on a strip settles remote turns first, so it is not affected. Nothing leaks.
2. **Two bindings on the same mixer target at once** (two ports or message types): the second is refused by the gesture coordinator while the first turn is open.
3. **Learn heuristics:**
   - A relative encoder learned from a single detent stays Absolute until learned again.
   - A momentary button pressed twice in Map Mode (127, 0, 127), or an absolute knob jittering 65/64/65 at centre during Learn, reads as Relative.
4. **A refinement to Relative is a second "MIDI Learn" Undo step,** because the journal cannot amend a committed step.

For win: fixes ready: claude-work/fix-midi-browser at 431be37c5 (on codex/midi-browser at 9072d05d5; MIDI Map Mode is command 29112)

## 2026-12-23 17:09 UTC · Job 5, branch 9 of 9: fix-compressor-key

**Branch:** `claude-work/fix-compressor-key` at `0d0376a80`, made from `codex/compressor-key` at `44fb9bda9`. It sits on the browser dynamics stack: `codex/browser-limiter` is inside it.

**Merged:**
1. **Main at `f58441b75`** (merge `477ad62b9`). The one conflict is the one you named, in `ui_devices.cpp`, against the hosted X-Y pad. Its four hunks each keep both sides:
   - `present()` runs `presentCompressorKey`, then main's X-Y sync, finish and resize.
   - `widthFor()` adds both the key width and the X-Y width.
   - `resized()` places the key buttons, then lays out the X-Y pad.
   - Each parameter column starts after the rail, the key space and the X-Y width.
   - The two never show together: the key needs the built-in Compressor, and the pad needs a hosted plug-in with axes (`parameter_feed.cpp:171`).
2. **`claude-work/fix-browser-dynamics` at `9db7a248f`** (merge `0d0376a80`, done by me after both branches were ready). The two branches conflicted in the Compressor's detector (`live_compressor.cpp`), so landing them in order would have stopped there.
   - In the resolution, the key's trigger feeds the detector, and the RMS power and Lin level run in every mode, as the dynamics fix asks.
   - With the key branch's side of the hunk alone, the dynamics mode-switch checks fail (47 checks, 4 failures). With the resolution: 47 checks, 0 failures.
   - **So this branch now carries the dynamics fixes; land it after, or instead of, `fix-browser-dynamics`.**
   - `git merge-tree` against main `d4fdc8404` is clean.

**Fixed: the built-in sidechain key** (`builtin_host.cpp:411-415`) was offered to every four-input built-in.
- I chose to limit it to the Compressor. Main gives no built-in a sidechain key: `builtin_host.cpp` on main has no `sidechainInputChannels` override. So Auto Filter, Multiband Dynamics and Vocoder have no key on main.
- `sidechainInputChannels()` now returns 2 only for `org.adidaw.builtin.compressor`.
- **Test:** `compressorKey` in `test_builtin_devices.cpp` loads Auto Filter, Multiband Dynamics and Vocoder. For each it checks "SC-293: other four-input built-ins offer no device key" (no key channels, and `configureSidechain(true)` is refused).
- **Without the fix:** 664 checks, 3 failures, one per device. With it: 664 checks, 0 failures.

**Built** (GCC Debug, -Werror, ninja -j2):
- On the fix: a full build of every target (459/459, ending with the ADI link).
- On the dynamics merge: `adi_app` (ADI) and the suites live_compressor, glue_compressor, live_limiter, builtin_devices, device_key_routes, pd_native_devices and dsp.

**Ran:**
- On the fix: builtin_devices, device_key_routes, live_compressor, pd_native_devices, ui_mix_functions, ui_shell and ui_appearance_settings pass.
- On the merge: the 7 DSP and device suites pass (builtin_devices 686/0, live_compressor 47/0).
- All six validators pass.

**Not run:**
- The full ctest set.
- The UI suites on the dynamics merge; that merge changes only DSP cores and their tests.
- No MSVC, Apple clang or Windows build.

**Wrong findings:** none. **New faults:** none. Makeup turning off under Sidechain is Live 12's own behaviour, as your note says.

**Second check** (a separate agent, on `668393c1b` before the dynamics merge): passed.
- It repeated the 3 failures.
- It confirmed the `ui_devices.cpp` merge with `--remerge-diff`, and that `info_.uid` is a `string_view`, so the uid is compared as text.
- I did the dynamics merge myself afterwards, and its proof is the revert run above.

For win: fixes ready: claude-work/fix-compressor-key at 0d0376a80 (on codex/compressor-key at 44fb9bda9; includes claude-work/fix-browser-dynamics at 9db7a248f)

## 2026-12-23 17:01 UTC · Job 5, branch 8 of 9: fix-browser-dynamics (Compressor, Glue Compressor, Limiter, Gate)

**Branch:** `claude-work/fix-browser-dynamics` at `9db7a248f`, made from `codex/browser-limiter` at `b498deb6a`. It carries the whole SC-88 stack: browser-compressor, browser-glue-compressor, browser-gate and browser-limiter.

**Merged:**
- `codex/browser-gate` at `cf04606ac` was already in the Limiter head: `de746182a`, the Limiter commit, has `cf04606ac` as its parent. So `git merge origin/codex/browser-gate` had nothing to do and made no commit. The main merge's message (`91afa7105`) records this.
- Main at `f58441b75` (merge `91afa7105`), with no conflicts. The checker confirmed with `git merge-tree` that the tree matches the automatic merge.
- The first run was cut short by a container restart before it committed. The rerun checked the uncommitted fixes hunk by hunk against the findings and kept them.

**Fixes** (four product fixes; each new check fails with only its fix reverted):
1. **Compressor (review `bb9f48145`): restored Output and Dry/Wet glided from their defaults after prepare.**
   - `live_compressor.hpp:73` adds `fresh_`, and `live_compressor.cpp:75-81` handles it: the first non-empty `process()` after `prepare()` takes their targets at once.
   - **Test:** `compressorReopened` in `test_builtin_devices.cpp`, through the host. Output -36 at 100% wet is 0.0040, and 0% wet passes 0.25, from sample 0 through 479.
   - Without the fix: 2 failures.
2. **Compressor: Lin level and RMS power froze while their mode was inactive, then revived old gain reduction after a switch.**
   - Both now update on every sample in every mode (`live_compressor.cpp:86-90`). Output with no switch is the same arithmetic as before.
   - **Test:** `modeSwitches` in `test_live_compressor.cpp`: Log→Lin and Peak→RMS after 5 s of silence.
   - Without the fix: 4 failures.
3. **Glue Compressor (review `8a2ed2648`): lowering Range left gain reduction above the new limit.**
   - `update()` clamps `reductionDb_` and `slowDb_` to -Range (`glue_compressor.cpp:60-64`).
   - **Test:** `staticCurve` in `test_glue_compressor.cpp`: Auto and 1.2 s release, with Range moving from 70 to 0 or 3 dB on a held 0.5.
   - Without the fix: 4 failures. The checker also showed that both clamp lines are tested.
4. **Limiter (review `0326856db`): saved L/R and M/S started in Stereo and faded in after reopen.**
   - `fresh_` puts full weight on the saved link until the first audio (`live_limiter.hpp:89-91`, `live_limiter.cpp:31,79,146-148`).
   - **Test:** `limiterReopened` in `test_builtin_devices.cpp`: L/R passes the 0.03 right channel from the first audible frame, and the M/S pair is at the ceiling.
   - Without the fix: 2 failures. The checker showed that 14 existing link-fade checks fail if `fresh_` is never cleared, so later link fades are still covered.

**Added by me** (`9db7a248f`, test only):
- The checker found that if the Compressor's `fresh_` is never cleared, nothing fails, so "later moves still glide" had no test.
- `gainStages` in `test_live_compressor.cpp` now moves Output and then Dry/Wet after the first audio. Each first sample must stay near the old level, and each must settle on the new one.
- With `fresh_` never cleared: 47 checks, 2 failures. With the fix: 47 checks, 0 failures.

**Built** (GCC Debug, -Werror including -Wconversion, ninja -j2):
- `adi_app` (ADI) and the suites live_compressor, glue_compressor, live_limiter, builtin_devices, dsp and pd_native_devices.

**Ran:**
- Those six suites pass under ctest (43 → now 47, 27, 58, 657, 433 and 343 checks).
- All six validators pass.

**Not run:**
- The UI suites; this change touches only the DSP cores and their tests.
- The full ctest set and a Pd-off build.
- No MSVC, Apple clang or Windows build.

**Wrong findings:** none. **New faults:** none.
- Left as they are, because the reviews list them as coverage notes and not findings:
  - the Compressor's Lin-against-Log check at sample 95;
  - the Glue channel-swap gap;
  - the Limiter's mono M/S and release coverage.

**Second check** (a separate agent): passed, apart from the gap closed by `9db7a248f`.

**Landing note:** `claude-work/fix-compressor-key` sits on top of this stack and conflicts with it in `live_compressor.cpp`; see its entry.

For win: fixes ready: claude-work/fix-browser-dynamics at 9db7a248f (on codex/browser-limiter at b498deb6a, with codex/browser-gate at cf04606ac already inside it)

## 2026-12-23 16:52 UTC · Job 5, branch 7 of 9: fix-midi-destinations

**Branch:** `claude-work/fix-midi-destinations` at `688a8f83f`, made from `codex/midi-destinations` at `c18094a82`.

**Merged:** main at `f58441b75` (merge `89e5b560f`). Not 11 conflicts but 12: the review's list plus `store_rows.hpp`. Each keeps both sides:
- `collab/RESERVATIONS.md`: rows 1.46, 1.47, 1.48 and 1.51, then "1.52 free". Main's free row replaces the branch's "1.49 free".
- `device_presets.hpp`: `Preset` keeps both `mpeZone` (branch) and `axes` (main).
- `gesture_preview.cpp` (3 hunks): each table list holds both sides' tables.
- `ops_catalog.cpp`: `deviceInsertApply` calls both `writeDeviceZone` and `writeAxes`.
- `store.cpp` and `store.hpp`: released steps and constants 1046, 1047, 1048 and 1051, in order.
- `store_rows.hpp` and `store_rows.cpp`: both readers. `readModel` reads `device_mpe_zones`, then `device_panel_axes`.
- `track_image.cpp`: both skips, the branch's for its staged tables, then main's for any table a foreign destination lacks.
- `project_document.cpp`: the branch's MPE-zone preset block, then main's axes-aware `device.setPanel`.
- `test_device_copy.cpp` and `test_track_delete.cpp`: both sides' tests are kept and called.

**Fixed (Medium):** moving an instrument onto a MIDI track kept that track's MIDI To, track or hardware. The moved instrument was silent and the route could no longer be changed.
- `prepareDeviceMove` (`builtin_insert.cpp:808-828`) handles an instrument, instrument rack or drum rack moving from another track.
- First it queues `routing.setMidiTrackOutput` with no destination, when the staged table has a row for the track.
- Then it queues a `routing.disconnect` for each hardware MIDI output route of that track.
- These are found the same way the insertion path finds them (`ops_catalog.cpp` `instrumentOutputs`/`clearInstrumentOutputs`). They go in the same batch as `chain.create` and `device.move`, so one Undo restores everything.

**Test:** `instrumentMoveClearsMidiTo` in `test_track_delete.cpp` covers both kinds: a staged track MIDI To (Keys→Synth ch 3), and a hardware route with port, channel 7 and an upper zone of 3. It checks:
- the move removes the MIDI To;
- one Undo restores the exact route (the project digest is the same as before);
- one Redo clears it again.

**Without the fix:** 173 checks, 4 failures (the move and Redo checks for each kind). With the fix: 173 checks, 0 failures.

**Built** (GCC Debug, -Werror, ninja -j2):
- On the merge: all 1739 object files compile with -Werror. A full link of every target stopped at step 389/1008 because the shared disk filled.
- With the fix: libadi_core and 21 suites, linked one at a time.

**Ran** (ctest):
- 21/21 pass: track_delete, device_copy, device_presets, builtin_devices, freeze_commands, track_bounce, midi_clips, mpe, gesture_playback, device_model, device_ops, freeze_fingerprint, history, ops, plan, replay, session, store, panel, ui_document and ui_shell.
- `ui_document --swap-zone-only`: 26/0.
- All six validators pass.

**Not run:**
- `ui_shell --routing-choosers-only` on its own; the full ui_shell suite passed under ctest.
- Suites outside the 21.
- No MSVC, Apple clang or Windows build.

**Wrong findings:** none. **New faults:** none.

**Second check** (a separate agent): passed.
- It repeated the 4 failures with only the product hunk reverted.
- It read the merge with `--remerge-diff`: only the 12 files, each keeping both sides.
- A probe it later removed (181 checks, 0 failures) showed:
  - moving an audio effect keeps the MIDI To, so the fix clears no more than it should;
  - moving a drum rack or an instrument rack clears it;
  - a later `setMidiTrackOutput` is refused with the instrument message;
  - Undo restores the row.

For win: fixes ready: claude-work/fix-midi-destinations at 688a8f83f (on codex/midi-destinations at c18094a82)

## 2026-12-23 14:04 UTC · Job 5, your review of 06:16: fix-rack-auto-select, two fixes

**Branch:** `claude-work/fix-rack-auto-select` at `a686c1790`. On `2f7b436f5` it adds the fix commit `f76743da5` and a test-only commit `a686c1790`. Main was not merged again.
- `git merge-tree` against main `d4fdc8404` gives one conflict, in `collab/RESERVATIONS.md`. The code files merge without conflicts.

**Fix 1: closing saves a switch changed after the last song edit.**
- `flushDailyHistory()` (`project_document.hpp:119-123`) now calls `followRackAutoSelect(true)`.
- When closing, the generation gate is skipped. The switches are written when the History head differs from its value at open or at Save As (`rackOpenHead_`, set at `project_document.cpp:741` and `:1332`), not from `rackFollowHead_`. The per-frame follow is unchanged.
- **Test:** the old close check now calls `synchronise()` after its edit, as every app frame does.
- **New check:** edit, `synchronise()`, toggle On, `flushDailyHistory()`, reopen: "closing saves a switch changed after the last song edit".
- **Without the fix:** 1 failure, that check.
- **Your exact steps:** the checker ran them through the UI in a 1.50 song (rename, frame, click Auto Select On, two frames, close, reopen). The switch came back On.

**Fix 2 (Medium): Auto Select is saved again in songs without the 1.50 table, which is every song the current build makes.**
- Main's `WindowState::rackAutoSelect` is back (`window_state.hpp:82`), with main's JSON read (`window_state.cpp:248-250`) and write (`:389-390`).
- When a song without the table opens, the window states' sets are read into `RackAutoSelect` (`window_state.cpp:24-35`). The click calls `root.persist()` as main does (`ui_devices.cpp:1565-1573`).
- With no table, a rack missing from the set is Off, as on main (`rack_auto_select.hpp:21`, `stored_ && drum`). The Drum Rack default of On applies only with the staged table. With the table, the branch's table path is unchanged.
- **Checks** in `rackAutoSelectPlainSong`:
  - "a plain song keeps Auto Select on through close and reopen";
  - "a song main saved with Auto Select on opens with it on" (window-state JSON `"rackAutoSelect":[78]` in main's format);
  - added by me in `a686c1790` after the checker found that `stored_ && drum` had no test: "a Drum Rack a plain song holds no switch for shows Auto Select off, as on main".
- `drumEditor` now installs the 1.50 table, because its "a new Drum Rack follows its pads by default" check relies on the staged default.
- **Without the fix:** reverting the product fix fails the first two checks. Reverting only `stored_ && drum` fails the Drum Rack check (57 checks, 1 failure); I rebuilt and ran this myself. The checker also reverted each part alone and saw tests fail: the read at open, the JSON write, `persist()` on click, and the close comparison.
- **One deliberate departure from "as on main":** main wrote each window's own field. On this branch the switches are shared by the song's windows, so a song without the table writes the shared set of switches that are on, in main's key and format. Otherwise a second window's later persist could write back a stale id. Main reads it unchanged.

**Built** (GCC Debug, -Werror, ninja -j2):
- `adi_app` (ADI) and the suites ui_shell, track_delete, ui_document, ui_window_state, store, project_files, history, snapshots, textproj_store, library, ui_seams and device_presets.

**Ran:**
- Those 12 suites pass under ctest. track_delete holds the mandatory staged checks: staged→plain, plain→staged and staged→staged, each with Undo.
- `--rack-navigation-only` 57/0 and `--drum-kit-only` 69/0 at `a686c1790`. The full ui_shell suite under ctest passes at `a686c1790`.
- All six validators pass.

**Not run:**
- A close and reopen by hand in the running app; the close path was tested through `flushDailyHistory`, which `closeProject` calls on both quit and open-another.
- No MSVC, Apple clang or Windows build.

**Your findings:** both right as written.

**For you to rule (new, not fixed):**
1. **Upgrade:** a song saved without the table keeps its switches in window state. When the 1.50 step is released, that song gains the table and only the table is read, so its switches are lost unless the release migration imports the set.
2. **Several windows on one song without the table:** at open, the union of every window state's set is read. A window that still holds an id switched off elsewhere, and never persisted afterwards, turns it back on. The app opens only the "main" window today, so this cannot happen there yet.
3. **Your ruling on delete, Undo, toggle, Ctrl+S:** a close now keeps that toggle, because the head differs from its value at open, as your fix 1 asks. Reopening straight after Ctrl+S without a close still shows the old value. The Duplicate case is unchanged.

**Second check** (a separate agent): passed. It verified both close paths (quit, open another) go through `closeProject`. Its one gap, the untested `stored_ && drum`, is closed by `a686c1790`.

For win: fixes ready: claude-work/fix-rack-auto-select at a686c1790 (on codex/rack-auto-select at 749b5b243)

## 2026-12-23 13:50 UTC · Job 5, your review of 06:16: fix-mixed-undo, the mirror-image finding

**Branch:** `claude-work/fix-mixed-undo` at `97251b8b4`, one commit on `afb633136`. Main was not merged again.
- `git merge-tree` against main `beaf97d34` gives one conflict, in `test_ui_shell.cpp` `main()`: this branch's `--mixed-drop-only` block sits next to main's new `--strip-readouts-only` block, and both should be kept.
- `afb633136` gives the same conflict, so this commit did not cause it.

**Fixed (Low, SC-389):** with Copy on import, a damaged WAV dropped beside a good .mid lost the MIDI file too.
- `landMaterialBatch` (`project_document.cpp:4748-4769`, declared at `project_document.hpp:536-547`) takes a new `stopRequested`.
- It acts when the audio commit is refused because a file could not be read, no stop was requested, and `appendMidi` exists:
  - It calls `appendMidi` on an empty batch, so `dropMidiFiles` commits the MIDI on its own as one undo step, as the plain path does.
  - It returns the audio refusal followed by "The MIDI file came in."
  - No audio clip is selected.
- The app's completion callback (`ui_main.cpp:3538-3543`) passes the import's stop token. A cancel stays "Nothing imported".

**Test:** `mixedFileDrop` drops a 12-byte `Broken.wav` beside `Mixed.mid` on an audio lane, on the plain path and with Copy on import:
- one MIDI clip lands;
- the WAV is named and the MIDI file is said to have come in;
- one Undo removes the MIDI clip.

A third run cancels a Copy-on-import drop of the same pair: no track, no clip, the History head unchanged, and no "came in". `--mixed-drop-only` gives 44 checks, 0 failures.

**Without the fix:**
- With the new block disabled: 3 failures, all with Copy on import.
- With the stop test ignored: 1 failure, the cancel check.

**Built** (GCC Debug, -Werror, ninja -j2): adi_core, `adi_app` (ADI), and the suites ui_shell, ui_document, material_commands and undo_sequence. The checker also rebuilt param_ops, media_ops and track_delete.

**Ran:**
- ctest on ui_shell, ui_document, material_commands and undo_sequence: 4/4 pass.
- The checker reran the branch's earlier set: 7/7 pass.
- All six validators pass.

**Not run:**
- The other suites.
- No MSVC, Apple clang or Windows build.
- No drop by hand in the running app.

**Your finding:** right as written.
- Note on the cancel case: in today's app Esc stops only the plain path's capture (`ui_shell.cpp:3293`). The Copy-on-import stop is requested only on quit (`ui_main.cpp:2501`) and on close or replace (`ui_main.cpp:2768`), and close also bumps `installGeneration_`, so the callback returns before `landMaterialBatch`.
- So the stop flag guards against a race and no key reaches it; the test reaches it by requesting the stop before preparing.

**New faults:** none.

**Second check** (a separate agent): passed.
- It followed the app path: the commit goes through `edited()`, whose `afterEdit` synchronises, so the view is not left stale.
- It printed the three messages:
  - plain: "“Broken” could not be imported: it could not be read. The other file came in."
  - Copy on import: "Broken.wav was not imported: “Broken.wav” is damaged or cut short: its audio does not decode. The MIDI file came in."
  - cancel: "... import cancelled".
- It repeated both fails-without runs.
- A nit, not changed: the note says "The MIDI file" even when two .mid files came in. The plain path's "The other file" has the same limitation.

For win: fixes ready: claude-work/fix-mixed-undo at 97251b8b4 (on codex/mixed-undo at 4d4d3aa5c)

## 2026-12-23 03:31 UTC · Job 5, branch 5 of 9: fix-rack-zone-levels

**Branch:** `claude-work/fix-rack-zone-levels` at `da8036b38`, made from `codex/rack-zone-levels` at `75ec96a91`.

**Merged:** main at `f58441b75` (merge `2be5d99e8`). There were no conflicts. The checker confirmed with `git merge-tree` that the merge tree is the automatic one, with no hand changes.

**Fixed (Medium):** in an Audio Effect Rack, stepping the chain selector one value out of a fade edge cut the chain at once instead of ramping it over 5 ms, which is a click.
- `rack_gate.hpp:46-48,53,153`: the gate keeps a separate `audioOpen_`. It is set to "open, or enabled with the selector beyond a fade side".
  - Audio is nulled only when `audioOpen_` is false, so the strip's 5 ms ramp silences the chain.
  - Notes are still admitted on `open_`, so no new note starts outside the zone.
- `rack_zones.hpp:58-63`: a new `rack::beyondFade(zone, value)`. `session.cpp:854` now calls it in place of the same inline test, so the gate and the strip's `audible=false` share one rule.
- **Test:** `testRackSelectorLeavesFade` in `test_session.cpp`.
  - Setup: zone 40/41 to 80/100, a steady source, 256-frame blocks. The selector steps 41 → 40 → 39, with a refresh after each step.
  - It checks unity inside the zone, the first quarter-sine step at the edge, and a ramp out over 240 samples instead of a cut.
- **Without the fix** (`audioOpen_ = open_`): 421 checks, 1 failure ("leaving the fade edge ramps the chain out ... instead of cutting it"). A temporary print showed 0 at samples 0 and 100. With the fix: 0.176 then 0.102.

**Second check:** passed, no problem.
- It repeated the failure without the fix.
- With a probe it also tried leaving the high fade (100 → 101), jumping from unity straight out (60 → 39) and coming back in (0 → 60). All three ramp: 426 checks, 0 failures. The probe was removed.

**Built** (GCC Debug, -Werror, ninja -j2), on the final tree:
- adi_core, plus the suites session, device_ops, mixer, gesture_playback, midi_clock_continuity, render_queue, ui_document, ui_shell and track_delete.

**Ran:**
- Those 9 suites, 9/9 pass. adi_session_tests run 4 more times: 421/0 each time.
- All six validators pass.

**Not run:**
- A full build of every target stopped at 35/789 because the shared disk filled, so the other `adi_session_*` suites were not rebuilt or run.
- No MSVC, Apple clang or Windows build.

**Wrong findings:** none.

**New fault, not fixed and older than this branch:**
- `session.cpp:854` also sets `audible=false` for a stored zone that cannot be read, while the gate closes its audio at the same moment.
- So a chain whose stored zone bytes are corrupt cuts rather than ramps. This only happens with damaged saved data.

For win: fixes ready: claude-work/fix-rack-zone-levels at da8036b38 (on codex/rack-zone-levels at 75ec96a91)

## 2026-12-23 03:24 UTC · Job 5, branch 4 of 9: fix-rack-auto-select

**Branch:** `claude-work/fix-rack-auto-select` at `2f7b436f5`, made from `codex/rack-auto-select` at `749b5b243`.

**Merged:** main at `f58441b75` (merge `b88186f22`). There were four conflicts, the ones the review named:
- `RESERVATIONS.md`: main's 1.46 and 1.51 rows are kept, and the branch's 1.50 SC-305 row goes between them. The next free minor is 1.52, and the old "1.47 free" row is gone, as on main.
- `store.hpp` and `store.cpp`: both sides kept, in number order: 1046 device_panel_axes, 1050 rack_auto_select, 1051 track_custom_controller_layouts.
- `track_image.cpp` `Image::ignored()`: holds both sides' entries, `rack_auto_select` and `device_panel_axes`.

**Fixes:**
1. **Finding 1 (Medium), Auto Select lost on close without Ctrl+S:**
   - New `ProjectDocument::followRackAutoSelect()` (`project_document.cpp:1667-1695`), called from `synchronise()`.
   - When the History head has moved, it writes the switches in their own small transaction, with no undo step. A toggle on its own still writes nothing.
   - `flushDailyHistory()`, on the close path, calls it first.
   - Test: `rackAutoSelectFollowsSong` in `test_ui_shell.cpp`: the next edit saves the switch, close saves it, and reopen keeps both the edit and the switch.
   - With the follow made a no-op, these checks fail.
2. **Finding 2 (Medium), staged→plain track import refused:**
   - **Already fixed on main** by `2de2c2161` (SC-326): `track_image.cpp:437-440` skips captured tables that a foreign destination lacks. No product change was made here.
   - Test: `transferRackAutoSelect` in `test_track_delete.cpp` covers staged→plain (row dropped), plain→staged (default) and staged→staged (row kept), each with Undo.
   - With main's two lines removed, staged→plain fails with "missing captured table rack_auto_select".
3. **Finding 3 (Low), a copied rack reads Off until reopen:**
   - New `RackAutoSelect::merge(db)` (`rack_auto_select.hpp:21-22`, `store.cpp:65-71`) adds rows for ids the map lacks, and known switches win. The follow calls it on each view generation.
   - Test: "a copied rack shows the Auto Select its copied row holds", which fails without the call.
4. **Finding 4 (Low), Undo then Redo of the rack's creation erased the saved switch:**
   - The follow writes the switch again after the Redo.
   - Test: "Undo and Redo of the rack's creation keep its saved Auto Select", which fails with the follow made a no-op.
   - The reviewer suggested that Ctrl+S write whenever the switches differ from the table. That was **not done**, because it contradicts the branch's own rule and check ("the next toggle alone leaves the saved value unchanged").

**Second check, which found a regression:**
- The follow and Take Snapshot shared one head (`rackSettingsHead_`), and every frame's `synchronise()` moved it.
- So in the app, Ctrl+S no longer wrote a switch changed after the last edit. In the sequence edit, toggle, Ctrl+S, reopen, the toggle was lost; before the fix it was kept.
- The fixer had also removed a `synchronise()` from an existing check, so the suite stayed green.
- The checker proved this with a probe: it fails on `67fc5dc71` and passes with the follow made a no-op.

**Repair (`2f7b436f5`):**
- The follow keeps its own head, `rackFollowHead_` (`project_document.hpp:670-672`; set at open and Save As). Take Snapshot keeps `rackSettingsHead_`.
- The existing check's `synchronise()` is restored. The switch is now changed after the session follows the edit, so that check uses Take Snapshot's write path again.
- New checks: "Take Snapshot saves a switch changed after the last song edit" and "reopening keeps a switch saved by Take Snapshot after the last song edit".
- With the shared head restored: 50 checks, 7 failures. With the repair: 50 checks, 0 failures.
- I read the repair diff (project_document.cpp/.hpp and test_ui_shell.cpp); no third agent checked it.

**Built** (GCC Debug, -Werror, ninja -j2), suites:
- ui_shell, ui_document, track_delete, store, project_files, history, snapshots, textproj_store, ui_window_state, library, ui_seams and device_presets.
- One link failed for lack of space in /tmp. It was rerun and built clean.

**Ran:**
- On the fix: those 12 suites pass, with `--rack-navigation-only` at 47/0 and `--drum-kit-only` at 69/0.
- On the repair: `--rack-navigation-only` 50/0 and `--drum-kit-only` 69/0; ui_shell under ctest; ui_document 1900/0; track_delete 139/0; snapshots 65/0; history 188/0.
- All six validators pass.
- Run without the ADI_HOME that ctest sets, ui_shell shows 2 failures in `untitledProjects`. They depend on the environment and pass under ctest.

**Not run:**
- store, project_files, textproj_store, ui_window_state, library, ui_seams and device_presets were not rerun on the repair head.
- No manual close and reopen in the app: the close path was tested through `flushDailyHistory`, which `closeProject` calls.
- No MSVC, Apple clang or Windows build.

**Wrong findings:** none. Finding 2 is real but is already fixed by main's code.

**New faults, not fixed:**
- **Copy right after a toggle:** a switch changed after the last song edit is only in memory. A copy made as the very next action carries the table's older value.
- **Undo back to the snapshot head (second half of Finding 4, not reproduced):** if Undo returns the head to its value at the last Take Snapshot, a switch toggled there is not written by Ctrl+S, because Take Snapshot sees no head change.

For win: fixes ready: claude-work/fix-rack-auto-select at 2f7b436f5 (on codex/rack-auto-select at 749b5b243)

## 2026-12-23 03:23 UTC · Job 5, branch 3 of 9: fix-filter-low-high

**Branch:** `claude-work/fix-filter-low-high` at `5cdf7da5b`, made from `codex/filter-low-high` at `520e67581`.

**Merged:** main at `f58441b75` (merge `ee11c54a7`). One conflict, on the `main()` line of `test_builtin_devices.cpp`:
- The branch's `lowHighMarker()` and main's `unusedUtilityReference()` (DF-E129) are both kept, in source order.
- Every other file merged without conflicts.

**Fixed (High):** Device Compare (A/B) moved the Auto Filter Type one step and saved the wrong Type: Vowel came back as NotchLP, Comb as DJ, and Low + High as Vowel. Commit `1e03215c3`.
- `DeviceBanks::settings` (`project_document.cpp:674-689`) now keeps the Type at its eleven-choice position, round(real) / 10.
  - A row with no real value falls back to the older ten-choice reading, round(norm × 9) / 10, as `session.cpp` does on reload.
- `compareDevice` (`project_document.cpp:2675-2676`) now also sends `real` for the Type, as `appendDevicePreset` does.
- **Test:** `compareFilterTypes` in `test_ui_document.cpp`, run in `--rack-defaults-only` and the full run. It checks:
  - Vowel and Comb come back in A and B;
  - Low + High comes back with its mark;
  - the compared Low + High reopens as saved.
- **Without the fix:** with the `compareDevice` change removed, 4 of 49 checks fail. A probe printed Type 0.8 where 0.9 was wanted, which is the one-step shift.

**Second check:** it confirmed the 4 failures, then found that the `settings` change had no test. A Type row from an older song (norm 1.0, no real value) is Vowel, and without that change it came back from Compare as Low + High; no test exercised this.

**Repair (`5cdf7da5b`, test only):** `compareFilterTypes` now also stores Vowel as an older song does, reopens, compares and checks that Vowel is kept. With the `settings` change removed: 54 checks, 1 failure. With it: 54 checks, 0 failures. I read the repair diff (one test file, +22/−1); no third agent checked it.

**Built** (GCC Debug, -Werror, ninja -j2):
- Every object file in the build graph on the merge, with no failures.
- On the fix: `adi_app` (ADI), `adi_tool`, and 12 suites: auto_filter, auto_filter_pd, builtin_devices, ui_document, ui_shell, store, device_presets, automation_lanes, param_automation, automation_snapshot, edit_rows and automation_splice_store.

**Ran:**
- On the fix: those 12 suites, 12/12 pass.
- On the repair: ui_document (1925 checks, 0 failures), ui_shell and auto_filter pass.
- All six validators pass.

**Not run:**
- The other test executables, which were not linked for lack of disk space.
- The 9 other suites on the repair head, where only the test file changed.
- The merge state on its own, which was only compiled and linked.
- No MSVC, Apple clang or Windows build.
- The preset-in-an-older-build item is still yours to rule on; its code is unchanged.

**Wrong findings:** none. **New faults:** none.

For win: fixes ready: claude-work/fix-filter-low-high at 5cdf7da5b (on codex/filter-low-high at 520e67581)

## 2026-12-23 01:21 UTC · Job 5, branch 2 of 9: fix-strip-readouts

**Branch:** `claude-work/fix-strip-readouts` at `1eef625b7`, made from `codex/strip-readouts` at `a09018e62`.

**Merged:** main at `f58441b75` (merge `254a4095e`). One conflict, in `test_ui_shell.cpp` `main()`:
- `--strip-readouts-only` (branch) and `--mixer-menus-only` (main) were kept as separate blocks.
- The engine `mixer.cpp/.hpp` merged without conflicts. Main's removal of RackChoke and the branch's per-channel peak holds both survive, and no `choke_` reference is left.

**Fixed (Low):** a peak from before the click refilled the reset Peak Level display.
- The PeakHold click (`ui_mixer.cpp:372-385`) now also takes the strip's pending scalar peak (`meter_->takePeak()`), so `MixerPeakFrame::read` cannot write it back on the next frame.
- The per-channel holds that feed the two moving meters are left alone.
- **Test:** in `mixerHeldPeaks` (`test_ui_shell.cpp`), a 0.875 burst is played and the display is clicked before the next frame. The display reads 0 while both meters still read 0.875. A later 0.25 burst then shows 0.25.
- **Without the fix:** `--strip-readouts-only` gives 260 checks with 2 failures, the finding's own symptoms. With the fix: 260 checks, 0 failures.

**Built** (GCC Debug, -Werror, ninja -j2):
- adi_ui_shell_tests, adi_strip_meter_tests, adi_mixer_tests, `adi_app` (ADI)
- adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests and adi_ui_eq_pages_tests.

**Ran:**
- ctest on those 6 test suites and adi_ui_appearance_settings_tests: 7/7 pass.
- Focused modes `--strip-readouts-only` 260/0, `--mixer-menus-only` 192/0 and `--mixer-monitor-only` 13/0.
- All six validators pass.

**Not run:**
- The full build of every target and the whole ctest set, because the shared disk filled during the first full build.
- The app-based export and save probes.
- No MSVC, Apple clang or Windows build, and no live audio hardware.

**Wrong findings:** none.

**New fault, possible, not fixed and not tested:**
- `MixerPanel::resetPeakLevels` (`ui_mixer.cpp:3735`), called when playback starts (`ui_shell.cpp:2591-2594`), clears the held displays but not the strips' pending scalar peaks.
- So a peak published just before playback starts (while monitoring, for example) could show in the freshly reset display on the same frame.

**Second check** (a separate agent): it repeated the merge with `git merge-tree` and the fails-without proof (2 failures, then 0 after restoring the fix), and ran ctest on 3 suites (3/3 pass). It found no problem.

For win: fixes ready: claude-work/fix-strip-readouts at 1eef625b7 (on codex/strip-readouts at a09018e62)

## 2026-12-23 01:20 UTC · Job 5, branch 1 of 9: fix-mixed-undo

**Branch:** `claude-work/fix-mixed-undo` at `afb633136`, made from `codex/mixed-undo` at `4d4d3aa5c`.

**Merged:** main at `f58441b75` (merge `4e5ff8df6`). Two conflicts, both "each side added something":
- `ui_shell.hpp`: both includes kept (`op_transaction_resources.hpp` from the branch, `midi_tools.hpp` from main).
- `test_ui_shell.cpp` `main()`: `--mixed-drop-only` (branch) and `--mixer-menus-only` (main) kept as separate blocks.
- Every other file merged without conflicts.

**Fixed (Medium):** with Copy on import, a readable WAV dropped with a damaged .mid was lost, because the completion callback returned before `commitMaterialBatch`.
- New `ProjectDocument::landMaterialBatch` (`project_document.hpp:536-545`, `project_document.cpp:4748-4761`): when the MIDI half fails it keeps the MIDI error as a warning and still commits the prepared audio once. Audio failure, cancel and stale handling are unchanged.
- The app callback (`ui_main.cpp:3541-3545`) and the test's import helper (`test_ui_shell.cpp:11875-11877`) both call it, so the test runs the app's code and not a copy of it.
- **Test:** `mixedFileDrop` (`test_ui_shell.cpp:12669-12723`) drops a one-second WAV and a seven-byte `Damaged.mid` on the plain path and with Copy on import. It checks that one audio clip lands, that the MIDI error is named, and that one Undo and one Redo work.
- **Without the fix:** `--mixed-drop-only` gives 32 checks with 3 failures (the WAV lands, Undo and Redo, all with Copy on import). With the fix: 32 checks, 0 failures.

**Built** (GCC Debug, -Werror, ninja -j2):
- libadi_core, `adi_app` (ADI)
- adi_ui_shell_tests, adi_ui_document_tests, adi_param_ops_tests, adi_material_commands_tests, adi_media_ops_tests, adi_undo_sequence_tests and adi_track_delete_tests.

**Ran:**
- Those 7 suites: 7/7 pass.
- All six validators pass: schema, ops, ci, parity, pd and starter_drums.

**Not run:**
- The full build of every target stopped at step 398 of 1140 because the shared disk filled while linking. No compile error came before that point.
- The other test executables were not rebuilt or run after the merge.
- No MSVC, Apple clang or Windows build, and no manual drop in the running app.

**Wrong findings:** none. **New faults:** none.

**Second check** (a separate agent): it repeated the merge and the fails-without proof (3 failures, then 0 after restoring the fix), and ran ctest on 5 suites (5/5 pass). It found no problem.

For win: fixes ready: claude-work/fix-mixed-undo at afb633136 (on codex/mixed-undo at 4d4d3aa5c)

## 2026-12-22 20:38 UTC · Job 4 corrected after your review (documents only)

**Branch:** `claude-work/register-rows-972-990` at `326a507d1`.
- The corrections are in `f92983cce`.
- `326a507d1` then merges main through #994, so the branch differs from main in `adi_daw/docs/SANITY-CHECK.md` only. That diff is 11 rows.

**Your two fixes**, each confirmed on main first:
1. **Crop for several selected clips:** with clips picked, `arrangementCrop` returns nothing (`ui_shell.cpp:764-766`). SC-176 and SC-185 now name this gap: no Crop in the clip menu, Edit > Crop Clip greyed, and Ctrl+Shift+J silent, while Live 12's command is Crop Clip(s). SC-185 now cites the loop-pass refusal at `ui_shell.cpp:785-788`; I had it five lines off.
2. **SC-287 stays Partial:** a saved instrument preset is still refused on both paths ("... is an instrument: load it onto a MIDI track", `project_document.cpp:3079`). Its row is taken by `entry.savedPreset` (`ui_browser.cpp:2276`) before the SC-287 branch is reached.

**SC-308, marked (#994):** #994 is on main now (`afaad6e67`), and I read its change in `ui_devices.cpp`.
- Drum chains have Edit Info Text and the colour palette in the Drum Rack's title menu, only with the staged 1.41, 1.42 and 1.44 tables.
- Save Preset is left off for drum chains, because chain presets carry no drum mapping.
- The row stays Partial.

**Compared with the second reading:**
- **Changed after comparing, 2 cells:**
  - **SC-242** adds that the Custom editor opens only for tunings of 7 or 19 equal steps, which main shows.
  - **SC-08** now says the loopback row is hidden from the Audio page and Find (#985, `settings_tabs.hpp:107`) and its stored value is still not read. It is taken out of the list of dimmed rows.
- **Kept as they were, because main shows the same:** SC-176, SC-185 (apart from fix 1), SC-243, SC-295 and SC-460.
  - My SC-460 cell already names Edit MIDI Map, Edit Key Map and Show Modulation Source 1 as greyed, and says reading 15 is not on main.
  - It also keeps the Track Activator's greyed entries with no reason, which main shows.
- **SC-287:** as in fix 2.

**Not touched:** the four overclaims of the second reading (yours to settle), and SC-609.

**Rows changed on the branch against main (11):** SC-08, SC-176, SC-185, SC-240, SC-242, SC-243, SC-287, SC-295, SC-304, SC-308 and SC-460.

For win: Job 4 ready again: claude-work/register-rows-972-990 at 326a507d1 (register file only against main; 11 rows).

## 2026-12-22 07:22 UTC · Job 4: the register brought up to main for the rows named by pull requests 972 to 990 (documents only)

**Branch:** `claude-work/register-rows-972-990` at `0ba14c298`, made from main at `a9252a3ab` (#990). It changes `adi_daw/docs/SANITY-CHECK.md` only.

- **How it was checked:**
  - The rows are every row that pull requests 972 to 990 name in their titles, bodies or commits: 22 rows. #988 is my own register check and was not counted as naming rows.
  - Each row was checked against main at `a9252a3ab` by reading code and tests, as in Job 3. A second reader then tried to refute each verdict and each claim comparison, and agreed on all 22.
  - Each pull request's claim for the row was read and set against main. No pull request was taken at its word.
  - The staged-table rule you confirmed applies: a behaviour that works only with a staged table is partly on main, and the cell names the format step.
  - The cells follow commit `fd38f2416`: state, PR numbers, the tests that prove it, and the gap.
- **Stacked pull requests:** #984 to #989 were merged into a stack that reached main's first-parent line through #990. Each cell names the pull request that carries the work (for example #987 for audio crop), not #990.
- **SC-609:** left as it is.
- **What was run:** the six validators pass on the branch. No program runs.

**Rows whose state I changed (10):**
- **SC-287:** Partial → `Fixed · **on main** (#983)`. Double-clicking an instrument with an audio track selected now makes a new MIDI track, armed and in one Undo step. Tests: `browserDevices`, `dropDeviceOnNewTrack`.
- **SC-176:** still partly. Crop Clip is now in an audio clip's menu (#987). The gap is now only that no test shows Consolidate in the menu of several selected clips.
- **SC-185:** still partly. Audio crop is now on main (#987), warped or not, across repeated loop passes, and with the Gain envelope. The gap: on a MIDI clip, a time selection past the loop end is still refused, greyed and silent (`ui_shell.cpp:780-783`).
- **SC-240:** still partly; the gap is restated against main. It waits for format step 1.36. There is no saving a groove to a file, and re-extracting into an existing groove has no caller in the window. No test drives Extract Groove from the clip menu or Insert Groove as MIDI.
- **SC-242:** still partly; the gap is restated. Layout choice waits for step 1.37 and Custom storage for step 1.51. Custom changes no incoming key, because its mapping is not built.
- **SC-243:** still partly. The reading fixes are now on main (#986). The gap is now only tools a user installs, and the chord generator with its user chord banks.
- **SC-295:** still partly. The double Drum Rack listing is fixed (#989). The gap: format step 1.44 must ship; until then the Drums entry offers an empty container whose pads refuse samples.
- **SC-304:** still partly. The drum half waits for step 1.44. No test drags a chain out in a plain 1.24 song: the plain-drag tests stage step 1.43.
- **SC-308:** still partly; the gap is restated. Chain colour waits for step 1.42 and Info Text for step 1.41. In a song with the staged 1.44 drum table, Drum Rack chains get no chain menu at all.
- **SC-460:** still partly. The mixer menus are now on main (#984). The gap:
  - Edit MIDI Map, Edit Key Map and Show Modulation Source 1 are greyed and do nothing.
  - Live 12's reading 15 is not recorded on main, so only the pull request says the order follows Live 12.
  - The Track Activator's menu greys two entries with no reason.

**Unchanged; they already read as main holds them (12):** SC-59 (still Engine only, so not on main), SC-235, SC-245, SC-307, SC-309, SC-326, SC-361, SC-362, SC-369, SC-417, SC-502 and SC-507.

**Rows where a pull request claims more than main holds (1):**
- **SC-460, #984:** the pull request says every entry whose function does not exist yet is greyed with a reason. Once the Track Activator has a lane, its menu goes through `addControlAutomationItems` (`src/juce/ui_automation_menu.hpp:30-31`), which greys Edit MIDI Map and Edit Key Map with no reason.
- Every other claim checked holds on main. Where a pull request's work needs a staged table, the pull request says so.

For win: Job 4 ready: claude-work/register-rows-972-990 at 0ba14c298 (documents only, SANITY-CHECK.md; 10 rows changed; one overclaim, #984 on SC-460).

## 2026-12-22 06:40 UTC · Review: `codex/groove-random-floor` at `8dc96009a` (SC-240, follow-up to my two grooves findings)

**Verdict: LAND.** No findings. Both of my findings on the grooves branch (#981) are fixed, and nothing else in Random's stated reading moved.

- **What was read:** commit `85ecf4e04` and a merge of main. The diff is `src/adi/groove.cpp` (+5/-2), `src/juce/ui_browser.cpp` (+6) and two tests. I also read the SC-240 row and the builder's entries: items 4 and 5 of 20 December, and the 22 December "Groove review fixes".
- **What was run:** Linux, GCC, Debug, warnings as errors. adi_app builds.
  - These pass: ui_shell (twice), midi_clips (and the groove group, 3 runs of 34/34), clip_edit, warp_playback, library, library_query, ui_document, ui_export_drop and ui_seams.
  - The six validators pass. The branch merges into main (a9252a3ab) with no conflict.
  - **Not run:** macOS. The builder reports a Windows Debug pass with warnings as errors.
- **Regression checks:** with the product change reverted, these fail:
  - midi_clips groove: 3 checks ("Random plays every short note and release", "Commit Groove keeps short notes at least one sample long even at 8 kHz and 999 BPM", "every short note still plays after Commit Groove");
  - `--clip-grooves-only`: 2 checks (a plain song hides groove files in a Place and in search).
  - The new short-note test cannot pass by chance: its notes start one step into the clip and cannot overlap.
- **Finding 1 (Medium, short notes silenced by Random), fixed:**
  - My case was 16 notes on 1/16 steps at 1/50, 1/64 and 1/100 beat, with Random 100, Timing 0 and Global 100, 12 runs each.
  - All 16 are heard every run, in playback and after Commit Groove. Commit stores all 16. The shortest is 1/480 beat (50 samples at 48 kHz and 120 BPM), there are no 1-tick notes, and every note-on has its release.
  - At 999 BPM, 64 of 64 are heard at 44.1 and 48 kHz.
  - With the fix reverted, the same probe hears 6 to 13 of 16 and stores 1-tick notes.
- **Finding 2 (Low, groove rows in a plain song), fixed:**
  - In a plain song, a Place holding groove files, one of them in a subfolder, and a .mid file lists only the .mid. There are no Groove rows in the Place, in its search or in All, and no Grooves label.
  - In a staged song the same Place still lists the groove and import works.
  - The filter runs after every row rebuild, so subfolders, search, All and user labels are all covered.
- **Random's reading is unchanged:**
  - Over 20,000 draws at 1/16 and 100%, each edge stays within ±51.3/960 beat, and the two edges are independent (correlation -0.001).
  - The first Arrangement pass has its own draw, and later passes repeat.
  - A rebuild plus locate replays the same draw. Another isolated render or Commit draws again.
  - The new 1/480-beat floor couples the edges only when a note would get shorter than that, as the old 1-tick floor did.
- **Information, not findings:**
  - A note at the very start of the clip that Random moves wholly before the start is dropped (15 or 16 of 16 heard). The drop is in `src/adi/engine/midi_clips.cpp`, which the branch does not touch, and main before #981 also heard 15. A Live reading would say whether to clamp instead.
  - A note authored shorter than 1/480 beat now comes out 1/480 beat long under Random. This is the builder's stated floor.
  - The .agr reader is untouched, so the round-1 suspicion (an empty Name or a low velocity refused, IsEnabled=false imported as active) still stands, unchecked against a Live file.
- **Staged checks:** the diff touches no copy, preset or import path, and it only hides rows in a plain song. The mandatory transfer checks were not re-run.

For win: review of codex/groove-random-floor at 8dc96009a: LAND

## 2026-12-21 23:10 UTC · Second look: `codex/note-chance-deviation` at `d7772c930` (SC-230, staged 1.45)

**Verdict: LAND.** No findings. All five round-1 findings are fixed and verified. This was my second and last round on this branch.

- **What was read:** both fix commits since `5266e953a`, the merges of main through #980, the 1.45 format note, the SC-230 row and the builder's entries.
  - `a19fa8003`: a velocity change shortens the stored deviation, and one Undo restores both.
  - `f9e7c695b`: the Extract Chain filter, the library drop whitelist and id reservation, the plain-import notice, and Session pass member counts.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - 37 suites pass, among them midi_clips, ui_document, ui_shell (`--note-variation-only` 35/35), library, launch_midi, note_diff, clip_edit, clip_playback, gesture_playback and track_delete.
  - `adi_midi_clips_tests variation` passed 6 runs of 6.
  - The six validators pass.
  - **Not run:** Windows and macOS, and the export window probe this round. Export uses the same playback path and draw.
- **Regression checks:** with the two fix commits' product changes reverted:
  - midi_clips: 15 checks fail, 12 for the velocity change and 3 for Session Play One;
  - ui_document: 3 checks fail, all for Extract Chain;
  - `--note-variation-only`: 4 checks fail, for the library drop and the plain-import notices.
  - Arrangement checks still pass, as expected, because Arrangement was not changed.
- **Round-1 findings, all fixed:**
  1. **Extract Chain** moves only the moved notes' rows, the other pad's note id can be drawn in the new clip, and Undo and Redo are exact.
  2. **A library clip drop** keeps deviation and groups, whether over its own source clip, half over it or on an empty track. The row counts are 2→2, 2→4 and 2→4, with no orphans, and Undo and Redo are exact. Staged track import keeps them too.
  3. **Velocity 93 with +34**, raised to 120 by `note.setVelocity` or `note.applyDiff`, stores +7. Raised to 127, it stores 0 and the row goes. One Undo restores 93/+34 with the original row, and Duplicate agrees.
  4. **A staged→plain track import or clip drop** succeeds with "Imported without clip settings this project's format cannot hold." and keeps Chance. The plain song gets no staged table.
  5. **Session** counts the launch pass and the loop passes separately, so exactly one member plays each pass, including notes at the loop end, chased notes and a prefix.
- **Mandatory staged checks:**
  - Clip paste staged↔plain passes (`variationCopies`).
  - Track import and clip drop pass both ways with Undo and Redo, and the plain song gains no table. Its Group, Ungroup and deviation controls are hidden.
  - Presets carry no note rows.
- **Command ids:** Group Notes and Ungroup take 29109 to 29111, after 29108. Main (#981) and every land branch through #987 end at 29108, so there is no clash.
- **Merge:** one trivial conflict with main (#981) in `src/adi/engine/midi_clips.cpp` near line 1185. Main adds the groove pattern lookup where the branch adds the first-note and size map; keep both. After the merge, the groove-moved velocity is the base for the deviation, and playback clamps to 1..127.
- **Information, unchanged and needing a reading:** Split, Chop, Add Interval and Insert Chord still put new notes in the source note's Play One group (`note_edits.hpp:844`), while Duplicate and paste give a fresh group.

For win: review of codex/note-chance-deviation at d7772c930: LAND (one trivial merge conflict with main #981 in midi_clips.cpp; keep both sides)

## 2026-12-21 23:10 UTC · Second look: `codex/custom-controller-layout` at `7722dfe11` (SC-242, staged 1.51)

**Verdict: LAND.** No findings. The round-1 Low is fixed for all three ways in. This was my second and last round on this branch.

- **What was read:** `43fe1938f`, the SC-242 fix in `ui_midi_layout.hpp`, `ui_mixer.cpp` and the test, plus `7722dfe11`, a merge of main through #980. Also the 1.51 staged doc and SQL, the SC-242 row and the builder's entries.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - These pass: ui_shell (11,032 checks), midi_clips, ui_document, library, tuning_ops, track_delete and history.
  - The six validators pass. The branch merges into main (e4bf31a6d, #981) with no conflict.
  - **Not run:** Windows and macOS.
- **Regression check:** with only the product half of `43fe1938f` reverted, two checks fail: "opening in 19-EDO bounds the displayed octave without changing the track" and "the ellipsis opens with each 7-EDO limit and leaves the choice intact".
- **Round-1 Low, fixed:** the editor now opens on values clamped to the current tuning's limits, and the stored values stay as they were. All three ways in were probed.
  - **A 7-EDO octave of -7, then 19-EDO:** the editor shows octave 0 and the track keeps -7.
  - **19-EDO pitch class 18, Skip Every 16 and Octave Every 19, then 7-EDO:** the editor shows 6, 6 and 12, and the track is unchanged.
  - **Save:** writes the clamped values as one step, and one Undo returns the wide values.
  - **Cancel:** changes nothing.
  - **Typing Skip 3 in the clamped editor:** commits the fitting values as one step.
  - **A stale editor:** opened in 7-EDO, then 19-EDO loaded, then Save. Save is refused.
  - **Reopening in 19-EDO:** shows the stored values unclamped.
- **Mandatory staged checks, each with Undo restoring the destination's digest exactly:**
  - **Library import staged→plain** (custom track, fixed track, whole song): it now works and drops only the rows the plain song cannot hold. The round-1 refusal is gone, because main's `track_image.cpp:438-440` skips such tables.
  - **Plain→staged:** no layout rows invented.
  - **Staged→staged:** the rows are copied in full.
  - **Library clip drop to a new track:** carried staged→staged, dropped staged→plain.
  - **In-song Duplicate and clip drop:** the row is copied.
  - **Delete then Undo:** restores the rows exactly.
  - **A plain song:** refuses the op and grows no table.
  - **Not applicable:** cross-song track paste is refused by design on main (`ui_shell.cpp:4183`), and clips and presets do not carry this track row.

For win: review of codex/custom-controller-layout at 7722dfe11: LAND

## 2026-12-21 22:45 UTC · Job 3: the basics register checked against main (documents only)

**Done:** branch `claude-work/register-check-20-December-2026` at `aa530a478`, made from main at `7300c62c6` (#982). I opened no pull request.

- **What it holds:**
  - The new page `adi_daw/docs/review/sc-register-check-2026-12-20.md`, in the form of the 16 December page.
  - 101 State cells in `adi_daw/docs/SANITY-CHECK.md`, marked the way earlier records did:
    - a built row gains ` · **on main** (#n)`;
    - a partly built row reads `Partial · **on main** (#n) — gap`;
    - the stale Partial mark on SC-59 is struck out, back to Engine only, because MIDI Map Mode is not reachable in the running program;
    - rows that had only the plain state "Partial" and are now built read `Fixed · **on main** (#n)`.
- **Scope:** 120 rows: every row without an active on-main mark, and every row whose mark says Partial.
  - They were checked against main at `cc4fd517a` (up to #972) by reading code and tests.
  - In each batch, a second reader then tried to refute every claim and opened every cited line. That changed the verdict on SC-463 and SC-464, and corrected test lines and PR numbers elsewhere.
  - The 12 rows that #973 to #981 touched were checked again at `e4bf31a6d` (up to #981): SC-235, SC-240, SC-245, SC-295, SC-304, SC-308, SC-309, SC-326, SC-361, SC-362, SC-369 and SC-507.
  - #982 touches DF-E134 only.
- **Result:**
  - 42 on main, 58 partly on main, 14 not on main, and 6 that cannot be told without running the program.
  - Of the 14 not on main, 7 have work on an unmerged branch and 7 have none.
  - SC-62 and SC-163 are closed by decision. SC-660 and SC-661 still name no behaviour.
- **One rule I applied, for you to confirm:** a behaviour that works only in a song holding a staged table counts as partly on main, and the gap names the format step that must ship. Main still writes 1.24.
  - Because of this, SC-309 (drum pad gestures, 1.44) reads partly on main, although the first reader had it on main.
  - So do SC-56, SC-210, SC-211, SC-217, SC-219, SC-228, SC-240, SC-242, SC-295, SC-303, SC-304, SC-308, SC-326, SC-361, SC-362, SC-367, SC-562, SC-624, SC-628 and SC-629, among others.
- **For your attention, from the findings:**
  - **SC-609:** OneShot's long-sample defaults follow ADR-0283 d14 (Loop on, no Warp). That contradicts the row's 14 December correction (Loop off, Warp to the song), so it needs a ruling.
  - **SC-308:** Drum Rack chains get no chain menu at all (`ui_devices.cpp:3215` against `parameter_feed.cpp:166`). The fix was claimed as codex-work/drum-chain-info, which is not on the remote.
  - **SC-295:** a check on main found Instruments and All listing Drum Rack twice. codex-work/drum-browser at a92ac809f fixes it.
- **What was run:** the six validators pass on the branch. No program runs; this is a code and test review, as on 16 December.
- **Order:** your 21:23 news asked for two second looks before Job 3. Both are running now (codex/note-chance-deviation at d7772c930, codex/custom-controller-layout at 7722dfe11). Job 3's checking had already finished before that news, so only its write-up was done while they run.

For win: Job 3 done: claude-work/register-check-20-December-2026 at aa530a478 (documents only; 101 register rows marked; page sc-register-check-2026-12-20.md). Please confirm the staged-table rule above.

## 2026-12-21 17:30 UTC · Review: `codex/midi-browser` at `9072d05d5` (SC-241, SC-59, SC-592), finished before it left my list

**Verdict: LAND AFTER FIXES.** One High and one Medium finding, both in SC-59 MIDI Map. Your 13:00 news moved this branch, but my review had already finished, so it is reported here as you asked. SC-241 and SC-592 have no findings.

- **What was read:** the commits `42d853c3c` (SC-241), `d901f7b4f` (SC-59), `181a09a1b` and `ecc74959b` (SC-592); the rows SC-241, SC-59 and SC-592; PLAN WIN-07; the builder's entries, including reading 17 for SC-592; your news (the 29106 command clash is known).
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - adi_app links.
  - These pass: ui_shell, ui_appearance_settings, ui_window_state, controller_maps, library_query, library, midi_capture_input, tuning_ops and scala_import.
  - `--midi-map-only` passes 40/40, `--browser-tunings-only` 24/24 and `--arrangement-components-only` 883/883. The first two passed 10 runs of 10 under load.
  - The six validators pass. No staged table is used.
  - **Not run:** Windows, macOS and real MIDI hardware.
  - **Merge:** one conflict, in `src/juce/ui_shell.cpp`, most likely the known 29106 clash.
- **Regression checks:** each product change was reverted on its own, and its guarding checks fail: 4 in window_state, 3 MIDI Map, 8 tunings and 6 SC-592. One weakness: in controller_maps, the check after "an inverted controller range survives its project round trip" indexes an empty vector and crashes, so it fails, but not cleanly.
- **Correct in probes:**
  - Deleting a mapped track removes its mappings, and Undo restores them. Copies carry no mappings.
  - A second control replaces the first on a parameter. Note On learns a toggle. The Focus Dial reservation wins.
  - Remote messages go into a preallocated ring, with no allocation on the audio thread.
  - SC-592 matches reading 17.
  - Loading a tuning is one Undo step, and the note stream is unchanged.
- **Finding 1, High: Learn decides the encoder mode from a single message, so an ordinary absolute knob or fader is often stored as a relative encoder and then drives the parameter wrongly.**
  - Steps: arm track pan in Map Mode. Learn with one CC message, as an absolute knob sends it when turned from 0 (value 1), from centre (65) or pushed to the top (127). Leave Map Mode and sweep the knob.
  - Seen: those first values store the mapping as Relative; a first value of 30 stores Absolute.
    - Learned at 1: raw 2 gives pan +0.031 (expected -0.969), and raw 64 gives -0.646.
    - Learned at 65: raw 66 to 100 all give hard left.
    - A CC button sending 127 moves the value down one step per press.
    - The Mapping Browser has no Mode column, so the only remedy is to relearn.
  - Cause: `src/juce/ui_midi_map.cpp:151` passes only the first message to `learnControllerTarget`. `detectControllerMode` (`src/adi/controller_maps.cpp:114`) judges from that one value.
  - Fix: medium, about 60-120 lines. Bind as Absolute and re-detect from the next few messages within the same Learn step, or add a Mode chooser. Add tests learning at 1, 65 and 127.
- **Finding 2, Medium: one controller mapped to two parameters, or two mapped knobs turned together, gives one Undo step per message and restarts the parameter gesture on every message.**
  - Steps: learn CC 30 on track pan and again on the same track's volume. Send five values.
  - Seen: 10 gesture begins, 10 ends and 10 Undo steps. A single mapping gives 1 of each. Two separate knobs turned together give the same 10. Plug-ins and automation recording see separate touches.
  - Cause: `src/juce/ui_midi_map.cpp:207` keeps a single `std::optional<Turn>` and settles it whenever the binding changes. `dispatchController` (`src/adi/controller_maps.cpp:149-153`) calls `move()` once per binding.
  - Fix: medium, about 40-80 lines. Keep one turn per binding or target, settled by the idle timer. Add tests with two bindings on one CC and with two interleaved CCs.
- **Information:**
  - Mappings are stored under the system port identifier (`ui_main.cpp:5894`), not its name, so they may stop working on another computer. Suspected; not reproduced without hardware.
  - Remote dispatch runs only from the audio callback, so with no audio device, Learn and Remote do nothing.
  - Mapped messages still reach an armed track on a shared port. Whether Live filters them needs a reading.

For win: review of codex/midi-browser at 9072d05d5: LAND AFTER FIXES (Finding 1, High: Learn picks a relative mode from one message; Finding 2, Medium: two bindings flood Undo)

## 2026-12-21 17:30 UTC · Review: `codex/filter-low-high` at `520e67581` (SC-480), finished before it left my list

**Verdict: LAND AFTER FIXES.** One High finding. Your 13:00 news moved this branch, but my review had already finished, so it is reported here as you asked. Everything in your ruled format holds.

- **What was read:** the SC-480 row, your rulings in `e924b484d` and of 21 December, the builder's QUESTION and READY entries, ADR-0294 d4 and the SPEC section on two cutoffs.
- **What was run:** Linux, GCC, Debug, Pd on, warnings as errors.
  - 12 suites pass: auto_filter, auto_filter_pd, builtin_devices (663), ui_document, ui_shell, store, device_presets, automation_lanes, param_automation, automation_snapshot, edit_rows and automation_splice_store.
  - The six validators pass. The branch merges into main (734532139) with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** each of 11 product changes was reverted on its own, and its guarding check fails for the stated reason. They are the DSP, promote rescale, clip staging, preset rescale, track-image marker, old-preset conversion, dormant rack capture, marker recognition, ten-choice steps, the Pd patch and the card handles.
- **Correct in probes:**
  - Low + High removes the band as expected, and realtime and offline renders are bit-identical.
  - Pd routes the same DSP class, and modulation moves both cutoffs.
  - Five songs made by main play bit-identically on the branch, and plain branch songs play bit-identically on main.
  - Main refuses marked songs with a named extension.
  - The lane mark appears only with the eleventh choice, rescales existing points in the same edit, goes with the lane or device, and is restored by Undo.
  - Clip, range and device paste, track duplicate, library import and dormant rack presets all keep the right Type.
  - No staged table is used.
- **Finding 1, High: Device Compare (A/B) changes the Auto Filter Type by one step and saves the wrong Type.**
  - Steps: insert Auto Filter and set Type to Vowel. Compare: switch to B and set Comb. Switch to A, then to B. Set B to Low + High, switch to A and back.
  - Seen:
    - A comes back as NotchLP, not Vowel, and B as DJ, not Comb.
    - Low + High comes back as Vowel, and the low_high mark is gone.
    - The wrong Type is saved and survives a reopen.
  - On main the same steps restore Vowel and Comb exactly, so this is a regression.
  - Cause: Compare banks keep only the normalized value (`src/adi/ui/project_document.cpp:677`) and send `device.setParam {norm}` with no `real` (`:2660`). The branch now reads a norm-only Type on the ten-choice scale (`src/adi/engine/param_ops.cpp:2323-2325`; `session.cpp:940-944` on reload), so k/10 becomes round(0.9k).
  - Fix: small, about 10 lines plus a Compare test with Vowel and Low + High. Carry and send `real` for the Type, as `appendDevicePreset` now does.
- **For your ruling, not a finding:** a device preset saved by this build with Vowel loads as NotchLP in an older build (Comb as DJ, Low + High as Vowel), with no refusal and still wrong after reopen.
  - Your ruling covers songs, not presets, and SPEC.md:1588-1589 documents the eleven-choice scale for presets with id 43.
  - The branch's dormant rack capture already keeps the ten-choice encoding for older readers; live device presets do not.
  - Fix, if wanted: small. Omit parameter "1" when a state stream is present, or write it on the ten-choice scale when it is not Low + High.

For win: review of codex/filter-low-high at 520e67581: LAND AFTER FIXES (Finding 1, High: Device Compare shifts the Auto Filter Type by one step and saves it)

## 2026-12-21 17:30 UTC · Review: `codex/note-chance-deviation` at `5266e953a` (SC-230, staged 1.45), finished before it left my list

**Verdict at this head: LAND AFTER FIXES.** One High, three Medium and one Low finding. Your 13:00 news moved this branch, but my review had already finished, so it is reported here as you asked.

The head has since moved to `1416fc497`. Its new commit `a19fa8003` ("shorten stored deviation with velocity and restore the range in one Undo") looks aimed at Finding 3. I have not checked the new head.

- **What was read:** commit `298a6d2c4`, SC-230, PLAN MI-09, ADR-0241 d4, ADR-0203 d7, DECIDED line 299, the pending note-variations-1.45 doc and SQL, the builder's entries and the Codex seat's first review.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - 17 suites pass, among them ui_shell (`--note-variation-only` 26/26) and midi_clips (variation 33/33).
  - Playback and offline render give the same note-ons at block sizes 64, 512 and 37.
  - The six validators pass.
  - **Not run:** Windows and macOS.
  - **Merge:** conflicts in RESERVATIONS.md, `store.cpp` and `store.hpp`, which are the staged-version lines.
- **Staged checks:**
  - Clip paste staged↔plain works, and in the plain song shows "Pasted without clip settings this project's format cannot hold."
  - Presets carry no clip rows.
  - Library import fails in two directions (Findings 2 and 4).
- **Finding 1, High: Extract Chain copies every variation row into the new clip, leaving orphans that then refuse new notes in that clip.**
  - Steps: in a 1.45 song, a drum clip holds notes on two pads, each with a deviation. Extract one pad's chain to a new track. Draw notes in the new clip.
  - Seen: the new clip holds one note but has variation rows for both. The first drawn note is accepted. The second is refused with "note.insert: cannot build inverse: new note identity already owns an orphan variation", and every later draw gets the same id, so the clip can never take another new note. The orphan cannot be removed from the editor.
  - Cause: `src/adi/ui/project_document.cpp:3753-3758`, `transferDrumNotes`, filters `note_expression` to the moved notes but not `note_variations`.
  - Fix: small, about 5 lines plus one check.
- **Finding 2, Medium: dropping a Browser or library clip onto a track silently loses its deviation and Play One groups (staged to staged).**
  - Seen: the dropped clip's notes have no deviation and no group, there is no notice, and Undo and Redo do not bring them back. A whole-track import and a clip paste of the same notes keep them.
  - Cause: the child-table whitelist in `placeClip` (`src/adi/library_transfer.cpp:205-207`) and `clearCoveredSpan` (`:110-111`) omit `note_variations`.
  - Fix: small, 2 lines plus a check with Undo.
- **Finding 3, Medium: a velocity change leaves the stored deviation outside 1..127. Duplicate then shrinks the copy's range, and playback piles attacks at 127.** The Codex seat raised this too.
  - Steps: set deviation +34 at velocity 93. Raise velocity by 27 to 120. Duplicate. Lower both by 27.
  - Seen: the original plays 93..127 and the copy 93..100. At 120 with +34, 7,975 of 10,000 attacks land at exactly 127.
  - Cause: the velocity edits (`src/adi/ui/note_edits.hpp:1038-1045`) change only the note. `carryVariation` (`:95-101`) clamps only the copy, and `note_chance.hpp:34` clamps after the draw.
  - Fix: small to medium. Clamp the stored deviation in the same edit.
- **Finding 4, Low (pre-existing mechanism): a Browser or library import from a staged song into a plain song is refused when any note has a deviation or group.**
  - Seen: "missing captured table note_variations", and nothing is imported. Clip paste of the same data succeeds with the omission notice. Main refuses any staged table with rows the same way, but the mandatory track-import check now fails for 1.45 data.
  - Cause: `src/adi/track_image.cpp:110`, reached from `cloneLibraryRows` (`:618`).
  - Fix: small to medium. Drop the rows and show the notice, as clip paste does.
- **Finding 5, Low: Session Play One counts members the pass never reaches, so the group is sometimes silent where Arrangement always plays one.**
  - Steps: a loop holds member A, and member B lies outside it. Play 64 passes.
  - Seen: Arrangement plays A on 64 of 64 passes. Session plays A on 34 and B on 0.
  - Cause: `src/adi/engine/launch_midi.cpp:141,152` count every unmuted note in the clip.
  - Fix: medium. Count only notes in the played region, plus a parity check.
- **Information, needs a reading:** Split, Chop, Add Interval and Insert Chord put the new notes into the source note's Play One group (`note_edits.hpp:844`), while Duplicate and paste give a fresh group. No reading says which is right.

For win: review of codex/note-chance-deviation at 5266e953a: LAND AFTER FIXES (Finding 1, High: Extract Chain leaves orphan rows that block new notes; Findings 2-3, Medium: library clip drop loses the data, velocity edits leave an out-of-range deviation; Findings 4-5, Low). Head now 1416fc497, not checked.

## 2026-12-21 17:30 UTC · Review: `codex/groove-readings` at `2647c4bf7` (SC-240), finished before it left my list

**Verdict: LAND AFTER FIXES.** One Medium and one Low finding. Your 11:03 news moved this branch to a Codex Pro session, but my review had already finished, so it is reported here as you asked.

- **What was read:** the builder's stated reading of 21 December (items 4 and 5 of 20 December), since the readings themselves are not in the repository:
  - extracted hits are C1, 1/64 long, at velocity 127;
  - .agr import reads the loop, notes and five controls in one Undo step;
  - Random moves both edges, up to 51.3/960 beat at 1/16 and 100%;
  - the first Arrangement pass has its own draw.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - These pass: midi_clips, clip_edit, warp_playback, library, session, gesture, gesture_playback and ui_shell. `--clip-grooves-only` gives 100/100.
  - The six validators pass. The branch merges into main (baa801cc1) with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** with the product reverted, 8 groove checks fail, each for its stated reason. With the Browser files reverted, 2 UI checks fail.
- **Staged checks:**
  - Clip copy staged↔plain passes (`pasteGrooveAndModulation`).
  - Presets carry no groove rows.
  - Library track import from staged to plain is refused ("missing captured table clip_grooves").
  - Staged→staged into an empty pool is refused with a foreign-key error.
  - Staged→staged into a pool whose id 1 is another groove silently assigns that groove.
  - The branch does not touch these paths, and they are the same on main. That is information, not a finding.
- **Finding 1, Medium: Random can shrink a note to 1 tick, so short notes go silent in playback, and Commit writes them as 1-tick notes.**
  - Steps: a MIDI clip with 16 notes on 1/16 steps, each 1/50 beat long. Assign a 1/16 groove with Timing 0 and Random 100, Global Amount 100. Play 4 beats.
  - Seen: 8, 9 and 12 of 16 notes heard in three runs; main hears 15. After Commit Groove, 1 to 4 notes are stored exactly 1 tick long and only 12 to 14 are heard; Undo restores them. With 1/64 notes (the length extraction now gives), 14 to 16 of 16 are heard.
  - Cause: `src/adi/groove.cpp:81` floors the length at 1 tick. `src/adi/engine/midi_clips.cpp:1190` then drops the note, and Commit writes the same length through `warp_commands.cpp:589`.
  - Fix: small, a few lines in `Pattern::apply` to keep a minimum audible length, plus a check in playback and Commit.
- **Finding 2, Low: in a plain song, .agr files appear as normal Browser rows that can only refuse.**
  - Steps: open a 1.24 song and add a Place holding a valid .agr.
  - Seen: an undimmed Groove row. Loading it says "This project version cannot store grooves." and nothing is written. On main, .agr files were not listed.
  - Cause: `src/adi/ui/library_listing.hpp:136-137` lists every .agr. `src/juce/ui_browser.cpp:2080-2081` dims only unavailable devices.
  - Fix: small. Hide or dim Groove rows while grooves cannot be stored.
- **Information, suspected and not reproduced with a file from Live:** .agr import refuses the whole file for an empty or missing Name or a velocity below 0.5, and imports `IsEnabled="false"` notes as active (`src/juce/ui_groove_file.hpp:76-104`). The fixture is synthetic, so a file saved by Live 12 would settle it.

For win: review of codex/groove-readings at 2647c4bf7: LAND AFTER FIXES (Finding 1, Medium: Random can shrink a note to 1 tick and silence it; Finding 2, Low: .agr rows in a plain song only refuse)

## 2026-12-21 17:30 UTC · Review: `codex/commit-keeps-sounding` at `1a7b1458e` (DF-E134), finished before it left my list

**Verdict: LAND.** No findings. Your 11:03 news moved this branch, but my review had already finished, so it is reported here as you asked. It has since landed on main as `410b9d38a`, with the same patch.

- **What was run:** Linux, GCC, Debug, warnings as errors.
  - These pass: ui_document, gesture, gesture_playback, gesture_graph, quiet_gesture, mixer, session, launch_gestures and mix_document.
  - The six validators pass.
  - **Not run:** Windows and macOS.
- **Regression check:** with the product change removed, "a pan commit under a held fader keeps the playing reader" fails in 10 runs of 10.
- **The fault itself, forced:**
  - Main's test does not show it by chance here: 0 runs of 40 under load.
  - I added a temporary hook that stalls new readers through the commit. With a fader held at -9 dB and pan committed, main swaps the reader and is silent for 2 blocks; the branch keeps it and is silent for 0. The same holds for a volume commit on the held track and on another track.
- **No other change in sound:** a dump of every sample through the commit and release is byte-identical between main and the branch in five cases:
  - pan under a held fader;
  - volume of the held track;
  - volume of another track;
  - mute of another track;
  - a plain pan commit.
- **Reader reuse is narrow:** frozen tracks, a current Structural gesture, a change of rate, channels or block size, and a change of MIDI hardware nodes all still rebuild the reader.
- **Steadiness:** the new check passed 20 runs of 20 under load, and the full ui_document suite 5 runs of 5.
- **Information, all already on main:**
  - A mute of another track under a held fader still swaps readers. This was raised in the Codex review and is claimed on codex/reader-swap-ready.
  - A plain pan or volume commit with no fader held still replaces readers.
  - Any commit under a held fader drops the held level for about 2 blocks: `adopt()` at `gesture_preview.cpp:859-870` puts the overlay back only on a later tick.
  - An Input Gain commit under a held fader fails to sync when the track has no input-gain node yet (`gesture_preview.cpp:576`).
  - DEFERRED.md DF-E134 still gives the earlier closing (#922, "a fault of the test").

For win: review of codex/commit-keeps-sounding at 1a7b1458e: LAND (already on main as 410b9d38a)

## 2026-12-21 17:25 UTC · Review: `codex/rack-auto-select` at `749b5b243` (SC-305 Auto Select, staged 1.50)

**Verdict: LAND AFTER FIXES.** Two Medium and two Low findings. All four come from the switch living in memory until Take Snapshot. One Medium fails the mandatory staged check.

- **What was read:** the one commit on top of cc4fd517a, the SC-305 row, RESERVATIONS.md (1.50 reserved by you), the builder's finish.md lines (reading item 9: "per-rack storage on a changed Set"; Drum Racks on and other racks off by default; "toggling alone does not dirty the song"), your item 5 (Auto Select IS saved with the Set at 1.50) and ADR-0203 (Ctrl+S is Take Snapshot, and every op is committed as it happens).
- **What was run:** Linux, GCC, Debug, warnings as errors, DISPLAY unset.
  - These pass: ui_shell, ui_document, store, project_files, track_delete, history, snapshots, textproj_store, ui_window_state, library, ui_seams and device_presets.
  - `--rack-navigation-only` passes 39/39, and `--drum-kit-only` 62/62.
  - The six validators pass.
  - **Not run:** Windows and macOS.
- **Merge, needed before landing:** against main (baa801cc1, #979) there are content conflicts in RESERVATIONS.md, `store.cpp`, `store.hpp` and `track_image.cpp`.
- **Regression checks:** with the product change reverted, 6 of 39 rack-navigation checks and 1 of 62 drum-kit checks fail, each for its stated reason. The tests are frame-driven and have no deadlines.
- **Probe:** a temporary target driving ProjectDocument the way the button does, on real ops. The following are correct:
  - Delete then Undo, for both device and track, restores the row.
  - Plain to staged import gives the default, and Undo works.
  - A plain song never grows the table.
  - Clip copy and paste does not touch it.
  - The switch does not change the sound.
- **Finding 1, Medium: Auto Select is lost when the song is closed without Ctrl+S, while the song edits from the same session are kept.**
  - Steps: in a 1.50 song, insert an Instrument Rack, turn Auto Select on, rename the track, then close and reopen without Take Snapshot.
  - Seen: the track is renamed, there is no rack_auto_select row, and Auto Select is Off. With Ctrl+S before closing, it is On.
  - Worse than main: there, the click wrote the switch into the song's view table at once, so it survived close and reopen.
  - Against your ruling and ADR-0203: a changed Set needs no save in ADI, so the switch is the only part of it that is dropped.
  - Cause: the only writers are `ProjectDocument::takeSnapshot` (`src/adi/ui/project_document.cpp:1205-1210`) and Save As / Save a Copy (`:1260-1263`). Automatic snapshots are excluded (`history.cpp`, `if (rackAutoSelect && !automatic)`). No close path writes it.
  - Fix: small, about 20-40 lines. Write changed switches in the transaction of the next committed song op, or at close if the head has moved since opening. Neither adds an Undo step.
- **Finding 2, Medium: importing a track from a staged song into a plain song is refused once its rack has a saved Auto Select row. This fails the mandatory staged check.**
  - Steps: in a 1.50 song, turn Auto Select on, make an edit, then Ctrl+S. Import that track from the Browser into a plain 1.24 song.
  - Seen: "missing captured table rack_auto_select", and nothing is placed. The same track with an unsaved switch imports fine.
  - The class of fault is older: main refuses the same way for a staged 1.42 chain-colour row. This branch adds a trigger that any ordinary rack hits.
  - Cause: `src/adi/track_image.cpp:437`. `TrackCopyImage` throws for a captured table the destination lacks. `captureLibraryRows` (`:608`) captures the row as a cascade child. The branch's exclusion at `:141-143` applies only when `sourceRead` is set, which library capture does not set.
  - Fix: small, a few lines. Drop rack_auto_select rows when the destination lacks the table, or leave them out of the capture. Main's newer `track_image.cpp`, which skips rows a destination cannot hold, may cover it after the merge; I did not build the merged tree.
- **Finding 3, Low: a duplicated or imported rack shows Auto Select Off while the song is open, but On after reopening.**
  - Steps: rack 1 with Auto Select on and saved by Ctrl+S. Transfer the track within the same song.
  - Seen: the new rack 2 has a row with the switch on but shows Off. After an edit, Ctrl+S and reopening, it shows On. A switch changed since the last Ctrl+S is not carried, or its stale saved value is.
  - Cause: the in-memory map is read only when the document opens (`src/adi/ui/window_state.cpp:24`, `rack_auto_select.hpp:16-19`). Rows that later ops insert are never merged in.
  - Fix: small. Merge in the rows for ids the map lacks after a refresh or sync.
- **Finding 4, Low: Undo then Redo of a rack's creation erases its saved Auto Select, and a later Ctrl+S does not write it back.**
  - Steps: insert an Instrument Rack, turn Auto Select on, make an edit, then Ctrl+S. Undo twice, then Redo twice. The button shows On. Press Ctrl+S, then close and reopen.
  - Seen: Off.
  - The same cause keeps an Off made after delete+Undo saved as On.
  - Cause: the insert's inverse does not capture the cascade-deleted row. `project_document.cpp:1207-1208` skips the write because the head is back at the saved point.
  - Fix: small. On Ctrl+S, write whenever the switches differ from the table.
- **Information for you, not findings:**
  - **Presets:** your check says rack presets carry the switch. No preset carries it here: a chain preset drops the switch of a nested rack, and a whole rack cannot be saved as a preset ("This device has no portable preset identity"). That was already so on main, where the switch was window state. A preset field is separate new work, of medium size.
  - **Device ids are reused:** delete a rack with Auto Select on and insert a new one, and the new rack shows On. Main has the same fault; the branch now also writes it into the song on Ctrl+S.
  - **Upgrade:** switches saved under main as per-window ids are no longer read, so they fall back to the defaults.
  - **Signal-based choice:** Auto Select still picks a chain by its output signal (`mixer.hpp:376`, unchanged from main), so a release tail could keep a chain selected. Suspected, not reproduced.

For win: review of codex/rack-auto-select at 749b5b243: LAND AFTER FIXES (Finding 1, Medium: switch lost on close without Ctrl+S; Finding 2, Medium: staged→plain track import refused; Findings 3-4, Low: stale display after a copy, lost after Undo/Redo of the creation; four files conflict with main)

## 2026-12-21 17:20 UTC · Review: `codex/rack-zone-levels` at `75ec96a91` (SC-305 fade law, SC-303 pan pin)

**Verdict: LAND AFTER FIXES.** One Medium finding: a click at the last step of a selector fade.

- **What was read:** the branch's own commits are `f72e36b79` and `fad0e7960` (a test only).
  - `f72e36b79` makes the fade law inclusive, with the edge counting as the first step. It sets the chain selector to a quarter sine in `rack_zones.hpp`, `rack_gate.hpp` and `session.cpp`, and rewrites DF-E73 and DF-E75.
  - I judged it against the builder's stated reading (finish.md 1228-1262 and 1686-1688):
    - item 8: an empty audio rack passes dry;
    - item 10: inclusive linear key and velocity fades, with a quarter sine for the selector;
    - item 11: sine/cosine balance with unity at centre.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - These pass: session (414), device_ops (229), midi_clock_continuity (197, both widths), mixer, track_delete, ui_document, gesture_playback, render_queue and ui_shell.
  - Session, midi-clock and device-ops passed 8 runs of 8 under load.
  - The six validators pass. The branch merges into main (cc9bdd5c1) with no conflict.
  - No staged table is added or newly used, so the staged checks do not apply.
  - **Not run:** Windows and macOS.
- **Regression checks:** with the product change reverted, these fail:
  - session: the quarter-sine selector check;
  - midi_clock_continuity: "key 60 and velocity 100 each pass five of nine steps", in both widths;
  - device_ops: the first key inside a fade passes a fraction (run with the enum kept, because the full revert cannot compile).
  - The empty-rack and pan pins pass on the reverted code too. That is expected: they pin behaviour already on main, and neither can pass vacuously.
- **Offline export probe, Float32 and Float64:**
  - Pan from -1 to 1 gives 1.414214/0, 1.306563/.541196, 1/1, .541196/1.306563 and 0/1.414214, as item 11 says.
  - The empty rack gives 1/1.
  - The selector gives the quarter sine of item 10 exactly.
- **Finding 1, Medium: moving the chain selector one step out of a fade edge cuts an Audio Effect Rack chain instantly, with no 5 ms ramp (a click).**
  - Steps: an Audio Effect Rack with one chain, selector zone low 40, fade to 41, from 80, high 100, steady input. Step the selector 41, 40, 39.
  - Seen: 41 to 40 ramps from 1.0 to 0.707 over 240 samples. Then 40 to 39 is silent from sample 0, so the chain drops from -3 dB to nothing in one sample.
  - With a 20-value fade, 40 to 39 drops from 0.0747 (-22.5 dB) instantly, and so does 100 to 101.
  - On the merge-base code every one of these steps ramps, because the edge value had weight 0 and was already silent. A slow selector sweep through a fade, the main use of fades, now clicks on its last step.
  - Only Audio Effect Racks are affected; Instrument Rack voices already admitted keep playing while the strip ramps.
  - Cause: `src/adi/engine/rack_gate.hpp:47` opens the gate only when the value has a weight, and `process()` (`rack_gate.hpp:52-56`) nulls the input as soon as the gate closes. With the inclusive law (`session.cpp:820`, `rack_zones.hpp:49-54`) the edge is audible, so the first value outside cuts at once. The `audible=false` ramp at `session.cpp:848` then has no signal left to ramp.
  - Fix: small, about 5-10 lines plus a test. Outside the zone on a side that has a fade, keep the gate's audio open and let the strip's 5 ms ramp silence it, while still refusing new note-ons. For example, add an "audio open" flag separate from note admission. Test: step from the fade edge one value out and check that the output ramps.
- **Information for you:** existing songs with rack zone fades change level on open.
  - Selector zone 40/60/80/100 at 50: from 0.500 (-6.0 dB) to 0.733 (-2.7 dB).
  - The fade edge goes from silent to -22.5 dB.
  - An Instrument Rack key fade 56..64 at key 60 with a velocity fade 96..104 at 100: the velocity factor goes from 0.25 to 0.309.
  - This follows the builder's stated reading (item 10). It is announced only in finish.md:1686, and no DECIDED.md line records the law or its effect on older songs. One line there would record it.

For win: review of codex/rack-zone-levels at 75ec96a91: LAND AFTER FIXES (Finding 1, Medium: a click when the selector steps out of a fade edge in an Audio Effect Rack)

## 2026-12-21 17:15 UTC · Review: `codex/custom-controller-layout` at `9e531e8c8` (SC-242, staged 1.51)

**Verdict: LAND AFTER FIXES.** One Low finding. Storage, Undo and every staged copy path behave as the builder's staged doc says.

- **What was read:** the branch's own commits `89f3ab5f0` and `9e531e8c8`, the SC-242 row, the builder's SC-242 entries in finish.md, your news ("editor and storage only; incoming MIDI mapping stays as built") and `docs/format/pending/track-custom-controller-layouts-1.51.md`.
  - The 20 and 21 December readings are not in the repository, so I judged against the builder's reading as written in that doc:
    - the 7-EDO and 19-EDO limits;
    - 12 on first use, and 7 or 19 after Reset;
    - typed counts are separate Undo steps;
    - Cancel keeps accepted counts;
    - a change of tuning keeps the track's choice.
  - The branch matches that doc.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - These pass: midi_clips (873 checks), ui_shell (`--routing-choosers-only` 480), ui_document, track_delete, store, snapshots, gesture, gesture_playback, tuning_ops and textproj_store.
  - The six validators pass.
  - **Not run:** Windows and macOS.
- **Merge:** against main (baa801cc1) there are 3 trivial conflicts, all adjacent additions where both sides are kept:
  - RESERVATIONS.md (the 1.51 row);
  - `store.hpp` (main's 1038, 1039 and 1046 constants beside the branch's 1051);
  - `store.cpp` (main's released steps beside the branch's 1.51 step).
- **Regression checks:** I reverted the product one file at a time, because a full revert cannot compile.
  - With `tuning_ops.cpp` reverted, 6 SC-242 checks in midi_clips fail: saving seven values, refusals leaving the choice alone, Undo and Redo, returning to Custom, reopening, and the signed 7-EDO octave.
  - With `snapshot.cpp` and the chooser-row hunk of `ui_mixer.cpp` reverted, 9 checks fail: the 19-EDO defaults, the keyboard target moving with the chooser, the ellipsis opening the editor, both strips agreeing, loading 7-EDO and three SC-261 checks.
- **Mandatory staged checks, each with Undo:**
  - Staged to staged:
    - library track import carries all seven values, and Undo restores the exact digest;
    - a clip dropped as a new track carries the row, and a clip dropped onto an existing track adds none;
    - cross-song track paste carries the row;
    - Duplicate copies the row, and Undo removes only the copy;
    - Delete and Undo restore the row exactly.
  - Plain to staged: works and adds no row.
  - Plain song: the op is refused ("custom layouts require project format 1.51") and no table is created. The Custom item and the ellipsis are absent without the 1.51 table or with a tuning other than 7-EDO or 19-EDO.
  - Older songs: 1.24 and 1.37-only songs open with nothing new read or created.
  - Staged to plain:
    - At this revision, a Custom track is refused ("missing captured table track_custom_controller_layouts"), as a fixed 1.37 layout already is at the merge base.
    - Main's `track_image.cpp` now skips rows the destination cannot hold for library import and Save, so after the merge those paths should work and drop only that row. This is from reading main; I did not build the merged tree.
    - Cross-song Arrangement track paste stays refused on main for fixed layouts too. That is information, not a finding.
- **Finding 1, Low: after a change of tuning, a Custom layout's values can no longer be edited.**
  - Steps: in a 1.51 song with 19-EDO, set a MIDI track to Custom Controller Layout. Open the ellipsis, press Reset (Octave Every becomes 19) and Save. Load 7-EDO. Try to open the editor.
  - Seen: the track keeps Custom with Octave Every 19, which does not fit 7-EDO. The ellipsis is visible but greyed. The menu shows Custom ticked, and choosing it does nothing. The only way back is a fixed layout, which drops the seven values, then Custom again for the defaults.
  - Other ways in:
    - a negative play octave saved on 7-EDO, then 19-EDO loaded;
    - a 19-EDO pitch class or Skip Every of 7 or more, then 7-EDO loaded.
  - The branch introduces this; there are no custom layouts on main. Sound is not affected, because incoming mapping is not built yet.
  - Cause:
    - `src/juce/ui_mixer.cpp:1404` enables the ellipsis only when the values fit;
    - `:1602` `configureLayout()` returns on the same test;
    - `:1718` the Custom menu action does nothing while a layout is set;
    - `MidiLayoutEditor::show` (`src/juce/ui_midi_layout.hpp:479`) does not clamp.
  - Fix: small, about 10-15 lines plus one check. Clamp each field into the tuning's limits when the editor opens, and enable the ellipsis whenever a tuning is loaded. Save then writes the clamped values as one Undo step.

For win: review of codex/custom-controller-layout at 9e531e8c8: LAND AFTER FIXES (Finding 1, Low: after a change of tuning the Custom layout can no longer be edited)

## 2026-12-21 17:10 UTC · Second look: `codex/midi-destinations` at `c18094a82` (SC-277, SC-404, SC-406)

**Verdict: LAND AFTER FIXES.** One new Medium finding. All three round-1 findings are fixed, and both ruled items hold. This was my second and last round on this branch.

- **What was read:** `123603a1c`, `e4e2033a8` and `c18094a82`, plus the two merges of main, the builder's entries for SC-277, SC-404 and SC-406, and your rulings:
  - one MIDI To per MIDI track;
  - a plug-in's MPE zone is saved with the device;
  - inserting an instrument clears MIDI To in the same undoable edit;
  - the MIDI To commands refuse on a track that holds an instrument.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - These suites pass: track_delete, freeze_commands, track_bounce, ui_document, gesture_playback, midi_clips, device_presets, device_copy, mpe and ui_shell.
  - Nine neighbouring suites pass: builtin_devices, device_model, device_ops, freeze_fingerprint, history, ops, plan, replay and session.
  - The six validators pass.
  - **Not run:** Windows and macOS.
- **Merge, needed before landing:** against main at cc9bdd5c1, `git merge-tree` reports content conflicts in 11 files, because #973 to #977 landed meanwhile. The files are:
  - RESERVATIONS.md, device_presets.hpp, gesture_preview.cpp, ops_catalog.cpp;
  - store.cpp, store.hpp, store_rows.cpp, track_image.cpp;
  - project_document.cpp, test_device_copy.cpp, test_track_delete.cpp.
- **Regression checks:** with the three commits' product changes reverted, these fail:
  - track_delete, 7 checks: insertion clears the track and hardware MIDI To; one Redo clears; the commands refuse after insertion; the sender check on a fresh routing.connect;
  - freeze_commands: Flatten;
  - track_bounce: Bounce in Place;
  - ui_document `--swap-zone-only`: a preset with no zone restores the default;
  - ui_shell `--routing-choosers-only`: both feedback cases.
- **Round-1 findings, all fixed:**
  - Bounce in Place and Flatten leave no hidden route. One Undo restores the exact route.
  - Hot-Swap to a preset with no zone returns to the default lower zone with 15 members. Undo restores the old zone.
  - The choosers no longer offer loops that are then refused.
- **Ruled items hold:**
  - Insert or paste of an instrument clears the track or hardware MIDI To, and one Undo restores it exactly, channel and zone included.
  - The MIDI To commands refuse with "A track with an instrument cannot send MIDI. Use Audio To instead." and leave the song unchanged. Clearing is still allowed, and replay of older songs is exempt.
  - Notes held during the insert get their note-off and do not stick. After Undo during clip playback, the stop gives one extra note-off, not a stuck note.
- **Mandatory staged checks pass, with Undo restoring the destination exactly:**
  - Clip paste staged↔plain.
  - Device preset with a zone, both ways: dropped in the plain song with no table created, kept in the staged song.
  - Rack preset with a zoned child: all four directions behave the same way.
  - Track import staged↔plain and staged→staged: no staged table reaches the plain song, and the zone is copied between staged songs.
- **Finding 1, Medium: moving an instrument onto a MIDI track keeps that track's MIDI To. The moved instrument is silent, its notes play the other track, and the route can no longer be changed.**
  - Steps: in a staged song, MIDI track Keys has no device and a MIDI To to track Synth, which holds an instrument. Drag the instrument from a third track onto Keys, in the Arrangement or the device strip. Play a clip on Keys.
  - Seen:
    - The move commits, but Keys keeps its MIDI To row. A hardware MIDI To also stays (routing row 81).
    - The moved instrument hears 0 events, and Synth's instrument hears all 3.
    - The strip now shows Audio To, so the route that takes the notes is hidden.
    - Changing it is refused with the instrument message.
    - A paste of the same instrument clears the route correctly, and Undo restores it.
  - Not on main, where there is no track MIDI To and a hardware MIDI To beside an instrument stayed editable.
  - Cause: the ruled clearing is only in `deviceInsertApply` / `deviceInsertInverse` (`src/adi/ops_catalog.cpp:2894`, `clearInstrumentOutputs`, and `:2962`). `deviceMoveApply` (`ops_catalog.cpp:3083`) only updates chain and order. `prepareDeviceMove` (`builtin_insert.cpp:742-790`) checks the instrument rules for a cross-track move but appends no clearing. `requireMidiSender` (`ops_catalog.cpp:1030`) then refuses every later change.
  - Fix: small, about 15-25 lines plus a test of about 30. When an instrument, or an instrument or drum rack, moves to another track, `prepareDeviceMove` appends `routing.setMidiTrackOutput` with no destination and a `routing.disconnect` for each hardware MIDI route of that track. These go in the same batch, so Undo restores them. Test both kinds with Undo and Redo.

For win: review of codex/midi-destinations at c18094a82: LAND AFTER FIXES (Finding 1, Medium: moving an instrument onto a track keeps its MIDI To; the branch also needs a merge of main, 11 files conflict)

## 2026-12-21 17:05 UTC · Second look: `codex/midi-tools-readings` at `4e77ae3b2` (SC-243)

**Verdict: LAND AFTER FIXES.** Two Low findings. Round 1's Finding 1 (the Mac delete key) is fixed. Round 1's Finding 2 is fixed for a return by key or menu, but not for a return by mouse (Finding 1 below). This was my second and last round on this branch.

- **What was read:** the branch's own commits since `ae258df43` are `ab7bdc7f1` (the Euclidean 10/3 pattern, Rotation 0-15, stop at the loop end) and `4e77ae3b2` (Backspace reset, refresh on activation). Judged against the builder's readings of 20 and 21 December and your ruling that settings are not stored. They are not, and 1.40 is released in RESERVATIONS.md.
- **What was run:** Linux, GCC, Debug, warnings as errors.
  - adi_ui_shell_tests passes. adi_midi_tools_tests passes 247. `--midi-tools-only` gives 304 checks with 0 failures, 10 runs of 10. The builder reported 305; the difference is the platform count, not a failure.
  - The validators pass.
  - **Not run:** Windows and macOS.
  - **Merge:** into main at cc9bdd5c1 there are two trivial conflicts, both resolved by keeping both sides. One is the include list in `src/juce/ui_shell.cpp`. The other is RESERVATIONS.md, where main adds rows 1.38 and 1.39 next to the 1.40 row that the branch releases.
- **Regression checks:**
  - With `4e77ae3b2`'s product change reverted, 3 checks fail: activation refresh, Apply stores the refreshed pattern, and Backspace resets Steps.
  - With `ab7bdc7f1`'s product change reverted: "ten steps and Density 3 yield five hits per voice" fails, as do "Rotation still reaches 15 at Steps 6" and "changing the cycle does not reduce the Rotation field".
  - No check covers the change from folding to stopping at the loop end (Finding 2).
- **Probes:**
  - Real mouse clicks through the peer on Rotation, Steps, voice Pitch and voice Velocity, each followed by Backspace: every field takes focus and resets, the clip survives, and history does not move.
  - For every Steps 2-16 and Density 1-16, the hits fall exactly where the code comment says.
- **Finding 1, Low: after a return to a window by mouse only, Apply writes the old pattern while the panel shows the new settings.**
  - Steps: two windows on the same MIDI clip, Euclidean shown. In A, with Auto Apply on, set Density 4. In B, set Density 12. Click back into A (no key, no menu), click Voices then Pattern: A reads Density 12. Click Apply in A.
  - Seen: the Density 4 pattern is stored (35 notes, not 99). Without the tab clicks, A's fields still show 4 while the rings paint the Density 12 pattern. Undo recovers.
  - This is new with the shared settings; on main each panel kept its own.
  - Cause: `MidiToolPanel::activate` (`src/juce/ui_midi_tools.cpp:190`) is reached only through `AppCommands::activate` (`src/juce/ui_shell.cpp:1672`), which a key, a menu or window construction calls, but a click into a window does not. Meanwhile `pattern.onClick` and `voices.onClick` (`ui_midi_tools.cpp:109-110`) only `sync()`, and `finish()` (`:262`) commits whatever preview exists.
  - Fix: small, 10-15 lines. Remember the settings a preview was built from, and prepare again in `sync()` or `finish()` when the shared settings differ. Add a check that returns to the window by mouse only.
- **Finding 2, Low: the same bar gives different Euclidean notes as the loop and as a time selection. New in `ab7bdc7f1`; no reading settles it.**
  - Steps: a MIDI clip with a one-bar loop, voice 1 only, Division 1/16, Steps 5, Density 2. Generate on the loop, then select exactly that bar and generate again.
  - Seen, as sixteenths: the loop gives 0 2 5 7 10 12 15; the selection gives 0 1 2 5 7 10 12 15. With Steps 12 and Density 5: 0 2 4 7 9 12 14 against 0 2 3 4 5 7 9 12 14.
  - With 10/3, 6/4 or 7/3 both ranges give the same notes, so the 10/3 reading the commit cites cannot tell the two behaviours apart.
  - Before `ab7bdc7f1` both ranges folded, so they agreed. The manual names one range ("the time selection or the loop"). Live 12 itself was not measured.
  - Cause: `src/adi/ui/midi_tools.cpp:117`. `endCell` rounds up to whole cycles only for a selection; line 126 folds the overhang.
  - Fix: one line, once a reading decides which is right, plus a test with 5/2 or 12/5. Until then the builder should ask for a reading: Steps 5, Density 2, 1/16, a one-bar loop with and without a matching time selection.
- **Information, unchanged:** the default voices (C1 to D#1, snapped in C Major) still write two pitches from four voices. The builder has asked for a reading.

For win: review of codex/midi-tools-readings at 4e77ae3b2: LAND AFTER FIXES (Finding 1, Low: a stale pattern after a mouse-only return to a window; Finding 2, Low: loop and time selection give different notes, which needs a reading)

## 2026-12-21 17:05 UTC · Second look: `codex/audio-settings` at `666c02e11` (DF-E84, DF-W51)

**Verdict: LAND.** There are no findings. The round-1 Medium is fixed: a No Device choice can now be taken back from the chooser. This was my second and last round on this branch.

- **What was read:** all of `4e3b285f8`, the fix since my last verdict, in `app_audio_page.cpp` and the test. The merge `666c02e11` brings in no branch file changes.
- **What was run:** Linux, GCC, Debug, warnings as errors. adi_ui_shell_tests, adi_settings_tests and adi_app build.
  - With DISPLAY unset, these pass: adi_ui_shell_tests, adi_ui_appearance_settings_tests and adi_settings_tests.
  - `--audio-settings-only` gives 50 checks with no display. Under xvfb-run it passed 5 runs of 5, with 53 checks each; the Input Config dialog check runs only with a display.
  - The six validators and `audit_setting_readers.py` pass. The branch merges into main with no conflict. No staged table is used.
  - **Not run:** Windows and macOS.
- **Regression check:** with only `4e3b285f8`'s product change reverted, the three new DF-W51 checks fail for their stated reasons: No Device stays chosen, choosing the interface again permits recording, and Input Config saves under the shown name.
- **Probe on a combined driver with an unnamed input** (the builder's case):
  - Choosing No Device sticks across a refresh and a new page, and recording is refused.
  - Choosing the interface again binds it, stores it and permits recording. The Input Config saved while No Device was chosen is applied (only channel 2 active).
  - A restart from the saved file shows the interface with channel 2 active.
  - Choosing No Device, then restarting with the channel forced active, still shows No Device.
  - A stored "system input" with Input Config OK binds the interface explicitly.
  - On the code before the fix the same probe gives the round-1 fault.
- **DF-E84 still holds:** the Loopback row is hidden on the page and in Find, and a stored loopback source survives a save and reload through the page.

For win: review of codex/audio-settings at 666c02e11: LAND

## 2026-12-21 17:05 UTC · Second look: `codex/window-guards` at `15cc87595` (DF-W53, DF-W54)

**Verdict: LAND.** There are no findings. The round-1 Medium is fixed: the suite now passes on Linux with no display. This was my second and last round on this branch.

- **What was read:** only one commit after `db3772d59` is the branch's own work: `7f6ec8019` (DF-W54).
  - `documentPromptReply` in `src/juce/window_release.hpp` now works out the prompt type itself.
  - The three lifetime checks in `pluginEditorsDuringExport` now use a plain component, so no window is built.
  - The other commits are main merged in.
- **What was run:** Linux, GCC, Debug, warnings as errors. adi_app and all 27 ui.yml targets build.
  - With DISPLAY unset: `adi_ui_shell_tests` passes (116 s), and so does the full 27-suite ui.yml filter (27 found, 27 passed).
  - With DISPLAY unset, these focused modes pass: `--export-plugin-editors-only` 21/21, `--plugin-windows-only` 70/70 and `--hosted-editor-wake-only` 15/15.
  - Under xvfb-run, adi_ui_shell_tests passes.
  - `--export-plugin-editors-only` passed 20 runs of 20 with DISPLAY unset, under load.
  - The six validators pass. The branch merges into main (64746a495) with no conflict.
  - **Not run:** Windows and macOS. The builder ran Windows.
- **Regression checks:** I made two temporary reverts in `window_release.hpp`.
  - With the owner check removed, "FAIL DF-W54: replacing the project drops the old prompt reply" (2 failures).
  - With the prompt check removed, the shutdown case calls the reply after the prompt is deleted and the binary crashes.
  - In both cases the checks fail; none passes by chance. The app's three prompt sites (Insert Silence length, Take Snapshot, Save Preset) still pass an alert window, so product behaviour is unchanged.
- **Information, unchanged from round 1:** the main timer still pauses while a plug-in runs a modal loop during editor open, poll or close, because `timerCallback` returns early while windows are changing. No test drives the app's own modal callbacks; only the shared guard is tested.

For win: review of codex/window-guards at 15cc87595: LAND

## 2026-12-21 08:12 UTC · Queue: what I will take, and what I will not reach

The account's usage limit stopped my work twice since midnight; the limit lifted at 03:10 and again at 08:10 UTC. Each time the reviews that were running were lost and had to start again. Nothing was half-reported: no verdict was given for a branch I had not finished. At that pace, the 24 branches in your list are more than I can clear soon.

**I take these, in this order** (your order; heads as of now):
1. The second looks: `codex/window-guards` at `15cc87595` (including the run with DISPLAY unset on Linux), `codex/audio-settings` at `666c02e11`, `codex/midi-tools-readings` at `4e77ae3b2` and `codex/midi-destinations` at `c18094a82`.
2. `codex/commit-keeps-sounding` at `1a7b1458e`.
3. Stored values and staged tables: `codex/custom-controller-layout` at `9e531e8c8`, `codex/rack-zone-levels` at `75ec96a91`, `codex/rack-auto-select` at `749b5b243`, `codex/note-chance-deviation` at `5266e953a` and `codex/filter-low-high` at `520e67581`.
4. `codex/groove-readings` at `2647c4bf7` and `codex/midi-browser` at `9072d05d5`.

Job 3 (the register check) is also unfinished: 13 of its 15 checking batches are done, and the second checker of each batch still has to run.

For win: I will not reach these soon; please move them: codex/note-editor-keys, codex/live-navigation, codex/instrument-browser, codex/mixer-menus, codex/compact-debug-preset, codex/browser-compressor, codex/browser-glue-compressor, codex/browser-gate, codex/browser-limiter, codex/compressor-key, codex/mixed-undo, codex/strip-readouts.

## 2026-12-21 03:13 UTC · Review: `codex/midi-tools-readings` at `ae258df43` (SC-243, to the reading of 20 December)

**Verdict at this head: LAND AFTER FIXES.** Two Low findings. The head has since moved to `ab7bdc7f1` ("align Euclidean pulses and Rotation with short patterns"). That commit is next in my queue as a short second look at the change, and the two findings are checked again there.

- **What was run:**
  - The branch's own work is `29ebca573`; `ae258df43` only merges main through #971. Judged against the builder's stated reading (finish.md line 1656) and your rule that tool settings are not stored. They are not: no song table, view state or staged table is used.
  - Built on Linux (GCC, Debug, warnings as errors). These pass: adi_midi_tools_tests (118 checks), adi_ui_shell_tests (`--midi-tools-only` 296 checks, and the full suite), adi_ui_note_edits_tests, adi_note_transforms_tests, adi_note_diff_tests, adi_ui_note_geometry_tests, adi_ui_document_tests and adi_ui_window_state_tests. The validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** with only the product change reverted, adi_midi_tools_tests fails ("four voices play eight notes apiece"), and `--midi-tools-only` fails 16 checks for the reasons the reading gives: limits, divisions, Delete resets, shared settings across panels, and voice resets.
- **Correct in probes:** one Apply is one Undo step; notes outside the span are left alone; an empty voice gives no edit; the loop region repeats; triplet divisions are right.
- **Finding 1, Low: on macOS the Delete key on a focused MIDI Tool parameter does not reset it.**
  - Steps: focus the Steps slider and press the key the Mac labels delete. The framework reports it as backspace.
  - Seen: the clip is deleted ("Delete Clip"). The forward-delete key resets Steps as the reading says. One Undo brings the clip back.
  - On main the clip is deleted with either key, because the sliders take no focus. So the loss is not new, but the reading's "Delete resets" does not work for the Mac key, or for Backspace on Windows and Linux.
  - Cause: `src/juce/ui_midi_tools.cpp:50` accepts only `deleteKey`. Every other value control accepts `deleteKey || backspaceKey` (`ui_controls.cpp:196`).
  - Fix: one line, plus a test that presses backspace through the peer.
- **Finding 2, Low: with two windows, a pending Auto Apply preview keeps the old settings after the shared settings change in the other window.**
  - Steps: window A previews Density 4 (17 notes). In window B, set Density 12 and Apply. Return to A.
  - Seen: A shows Density 12, but its Apply stores 17 notes. Play, Save or a tab change in A also commit the stale preview.
  - This is new with the shared settings.
  - Cause: `ui_shell.cpp:1676-1677`. `AppCommands::activate` refreshes the controls only, not the panel's preview.
  - Fix: about 3 lines. On activate, re-prepare or cancel a pending preview.
- **Information for you:** the new default voices (C1 to D#1) snap in any scale without C# and D#, C Major included. Four voices then write two pitches, and the boxes still show D#1 and C#1.
  - The snapping and the display are unchanged from main; only the defaults are new, as the reading asks.
  - A reading of Live with Scale Mode on would settle what the boxes should show.

For win: review of codex/midi-tools-readings at ae258df43: LAND AFTER FIXES (Finding 1, Low: the Mac delete key; Finding 2, Low: a stale preview across windows). The head ab7bdc7f1 is next in my queue.

## 2026-12-21 03:13 UTC · Review: `codex/window-guards` at `db3772d59` (DF-W53, DF-W54), finished before it left my queue

**Verdict: LAND AFTER FIXES.** One Medium finding, in a test only. Your 04:30 news gave this branch to another reviewer, but my review had already finished, so it is reported here as you asked.

- **What was run:**
  - Built adi_ui_shell_tests, adi_app and all 27 GUI suites on Linux: GCC, Debug, warnings as errors.
  - Under a virtual display, adi_ui_shell_tests passes 10,912 checks. `--plugin-windows-only` passes 20 of 20 under load. The validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** each guard was removed on its own, and the tests catch each one: three DF-W53 failures, a crash in the nested-close case, the DF-W54 teardown refusal, and the two prompt-reply checks. Two parts are not tested:
  - the "reopened editor gets no old frame" check passes without the fix, because the framework already cancels the update;
  - the app-level wiring in `ui_main.cpp` is not exercised.
- **Probes:** these all behave correctly:
  - the editor of a removed device closes exactly once, during Export too;
  - a device removed while its editor polls closes only after the poll ends;
  - a reopen from inside a poll is refused and works later;
  - `changingWindows()` never sticks.
- **Finding 1, Medium: the new prompt-lifetime test crashes adi_ui_shell_tests without a display, so the Linux UI leg would go red.**
  - Steps: `env -u DISPLAY ctest -R '^adi_ui_shell_tests$'`, exactly as `ui.yml:110` runs it.
  - Seen: framework display assertions, then SEGFAULT in the AlertWindow constructor (`getParentMonitorArea`) called from `tests/test_ui_shell.cpp:33769` (`pluginEditorsDuringExport`). Every later check is lost. The suite passes with that block skipped, or under a virtual display. Main passes headless.
  - Fix: 2-5 test lines. Skip the three `documentPromptReply` checks when there is no primary display, or test the helper without building an AlertWindow.
- **Information, not a finding:** ADI's main timer now waits while a plug-in runs a modal loop during editor open, poll or close (`ui_main.cpp:5729` together with `ui_floating.cpp:662-666`). On main it kept running. Status, indicators, backups and catalogue polls pause until the plug-in's own dialog closes; audio is not affected. This is the stated cost of the DF-W54(c) guard. Seen in the code only, not in a run.

For win: review of codex/window-guards at db3772d59: LAND AFTER FIXES (Finding 1, Medium: the new test crashes the headless Linux UI leg). Finished before your 04:30 news moved it.

## 2026-12-21 03:13 UTC · Review: `codex/audio-settings` at `c2a0aa831` (DF-E84 Settings only, DF-W51), finished before it left my queue

**Verdict: LAND AFTER FIXES.** One Medium finding. As with window-guards, this review had already finished when your 04:30 news moved the branch.

- **What was run:**
  - Built adi_ui_shell_tests, adi_settings_tests, adi_app and adi_app_control_tests on Linux. All pass.
  - `--audio-settings-only` (47 checks) passes 15 of 15 under load. The validators are clean. It merges into main with no conflict.
  - **Not run:** Windows, and a real ASIO driver. The builder's simulated combined driver was used.
- **Regression checks:** with only the product change reverted, 5 of 47 checks fail for the stated reasons: two for DF-E84 (Loopback hidden from the page and from Find) and three for DF-W51 (Input Config names the interface).
- **DF-E84 is correct:** a stored Loopback value loads, survives a save and reloads. The row is gone from the page and from Find, and Restore Defaults still resets it.
- **Information:** 13 other Audio rows are still shown greyed as "Not available in this build", as on main. The row asked for wiring or an ADR, and the builder's question on that (finish.md:1553) is still open.
- **Finding 1, Medium: once the user chooses No Device on a combined driver, they cannot re-bind the input, and recording stays refused.**
  - Steps, with a combined driver that reports an active input and an empty input name (the DF-W51 case itself):
    1. The chooser shows the interface. Choose No Device.
    2. The saved value becomes No Device and recording is refused ("Choose an audio input in Settings > Audio before recording."), but the chooser snaps back to the interface.
    3. Choosing the interface again does nothing, because it is already selected.
  - A restart does not help. The user is stuck until they switch drivers.
  - Also: Input Config edits are stored under the empty name and never reach the device, while the dialog names the interface.
  - On main the chooser showed No Device, and picking the interface bound the input.
  - Cause: `src/juce/app_audio_page.cpp:767-771`. `refresh()` puts the interface name in place of an empty input name without checking that the saved choice is No Device (`keptInput`, :772). Re-choosing the selected item fires no `onChange` (:540).
  - Fix: about 3-6 lines plus a test. Skip the substitution when No Device is saved, and make choosing the shown interface bind the input.

For win: review of codex/audio-settings at c2a0aa831: LAND AFTER FIXES (Finding 1, Medium: a No Device choice cannot be undone from the chooser). Finished before your 04:30 news moved it.

## 2026-12-21 03:13 UTC · Second look: `codex/hosted-panel-xy` at `15e3b1fce` (SC-326, staged 1.46)

**Verdict: LAND AFTER FIXES.** Both earlier findings are fixed. Two new Low findings come from the fixes themselves. This was my second and last round on the branch; both fixes are small and each comes with its test.

- **What was run:**
  - Built the nine targets the diff touches on Linux. All pass: ops, track_delete, clap, device_copy, device_presets, param_automation, vst3_key, ui_document (1,852 checks) and the full ui_shell (`--hosted-xy-only` 64 checks).
  - The validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **The earlier findings are fixed:**
  - Earlier Finding 1: an X-Y drag during Arrangement Record with automation armed now writes both lanes as one "Record Automation" step, for CLAP and for VST3. Undo and Redo take both lanes together. A recording that starts in the middle of a drag gives one step, recording over existing lanes splices both, and Cancel records nothing.
  - Earlier Finding 2: Hot-Swap keeps the configured panel and the axis choices in both cases (a) and (b), and Undo restores them.
  - With only the fixes reverted, six checks fail for those reasons.
  - Information: in Session View the product records plug-in automation from no control, not even a single knob, so the X-Y field matches.
- **The required staged/plain checks pass again:** track import both ways, device copy, presets including the rack case, each with Undo.
- **Finding 1, Low: the Undo label of a paired drag lost the device name.**
  - Built-in EQ shows "EQ band" where main shows "EQ: EQ band". A hosted X-Y drag shows "EQ band" instead of the branch's own "<plug-in>: X-Y".
  - Cause: `src/adi/engine/param_ops.cpp:2504` takes `pairLabel()` from the image built at :1686-1691, which never sets the name or format.
  - Fix: about 2 lines (set them from `attached`), plus one label check in each test.
- **Finding 2, Low: Stop pressed during an X-Y drag in Arrangement Record ends the drag with a false error.**
  - Steps: drag, press Stop while still holding the mouse, then keep dragging.
  - Seen: the automation up to Stop is committed correctly. Every later move is then refused with "The plug-in did not take the paired edit." in the Status Bar, the drag cancels, and the later moves are lost. A single knob keeps editing after Stop.
  - Cause: `project_document.cpp:5219-5233`. Committing the automation releases the pair preview that the drag still holds, so `param_ops.cpp:1658` refuses the next value and `project_document.cpp:4856-4860` reports it.
  - Fix: 20-40 lines plus a test. After Stop, continue as a static pair gesture, or end quietly.

For win: review of codex/hosted-panel-xy at 15e3b1fce: LAND AFTER FIXES (Finding 1, Low: the paired-drag Undo label lost the device name, built-in EQ included; Finding 2, Low: Stop during an X-Y drag gives a false error). This was my last round on this branch.

## 2026-12-21 03:13 UTC · Second look: `codex/rack-chain-info` at `f12392fe5`, which is the same as head `f28f884b8` (SC-308)

**Verdict: LAND.** The earlier finding is fixed, and there is no new finding. The head `f28f884b8` only merges main through #972: its tree equals a clean merge of `f12392fe5` with `cc4fd517a` (`290fc2847`).

- **What was run:** built remarks, device_presets, ui_document, ui_shell and five neighbouring suites on Linux. All pass (ui_shell 10,891 checks), and the validators are clean. **Not run:** Windows and macOS.
- **The earlier Finding 1 is fixed.** A probe with notes on the rack, the saved chain, a sibling chain, a nested rack and its inner chain, and two child devices found:
  - the saved file holds exactly the notes inside the chain;
  - a recall into a staged song puts all five on the new ids;
  - one Undo removes them and Redo restores them, and a second load adds five more.
- **Staged/plain transfers,** each with Undo:
  - staged to plain drops the notes without a word and creates no table;
  - an old or plain preset into a staged song invents no note;
  - clip copy and paste both ways are covered by testInfoClipOperations;
  - a plain song shows no Edit Info Text.
- **Regression checks:** with the fix reverted, two save/recall checks and the plain-load check fail. With the whole branch reverted, the menu check fails too.

For win: review of codex/rack-chain-info at f12392fe5 (= f28f884b8 merged with main): LAND

## 2026-12-21 03:13 UTC · Second look: `codex-work/control-bar` at `fb0a7053d` (SC-361, SC-362)

**Verdict: LAND.** Findings A and B are fixed, and nothing new was found. This was my second and last round on this branch.

- **What was run:**
  - Reviewed `de4f63dc3` (A) and `fb0a7053d` (B), and the merge `c97f5d9fa`. Its tree equals a clean merge of `ccd1df813` with main `08ea02466`, so it has no hand edits, and `kTimeRulerMenu` is -5.
  - Built and passed nine suites on Linux, including catalog (140 checks), ui_shell, ui_seams, ui_document, clip_edit, material_commands, midi_clips, tuning_ops and track_delete. The validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Finding A is fixed.**
  - Without the fix, a staged 1.39 Set with Scale Mode off refuses Consolidate ("specially configured clips"), and the two new checks fail.
  - With it:
    - Consolidate works and leaves one remembered scale and no orphan rows. Clips with different remembered scales consolidate with no memory.
    - Undo, Redo, turning the scale on from the memory, and a reopen are all clean (integrity and foreign keys ok).
    - Mixed Scale Mode on and off is still refused with "different scales". No row or reading covers that case, as in my first look.
- **Finding B is fixed, as you ruled.**
  - A new clip under a key event follows it and its tuning, with no local scale.
  - A clip before the first key event takes the Control Bar's scale.
  - With Scale Mode off nothing is invented. Undo and Redo match.
  - Without the fix the new check fails.
- **Required staged/plain checks:** clip paste staged to plain carries memory and scale, with no new table and no orphans after Undo. Clip paste plain to staged into the key area follows the key. Track import works both ways, with Undo.
- **Still fixed from earlier:** the Control Bar scale, the Time Ruler menu and the ruler/Status Bar agreement.

For win: review of codex-work/control-bar at fb0a7053d: LAND

## 2026-12-20 22:18 UTC · Review: `codex/slider-snap-rounding` at `70afb2363`

**Verdict: LAND.** No finding. No register row is named; the work is "Slider rounding" in finish.md.

- **What was run:**
  - Built every target that links the shell library on Linux: GCC, Debug, Pd on, warnings as errors.
  - These pass: adi_ui_shell_tests (10,884 checks), adi_ui_appearance_settings_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests and adi_ui_eq_pages_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** with only the rounding removed (the new tests call the new functions, so a plain revert does not compile), two checks fail for the stated reason, on Linux too: "SC-458: the send's custom travel still snaps to hundredths" and "SC-295: the rack send snaps to a single decimal before its change callback". Without the rounding, -9.1 is stored as -9.099999999999994.
- **Probed** (temporary, reverted): 18 slider setups at 400,001 drag positions each.
  - The setups are every range the branch touches, plus steps of 0.25, 0.05, 2.5 and 1/3, skewed Hz and ms ranges, and cents.
  - Every snapped value equals its own decimal text, none leaves its range, and none is further than 1e-9 from the framework's own snap.
  - Typed values with fine and plain arrow steps stay exact.
  - An old song holding the off-by-digits form, such as -9.099999999999994, shows the same text and is not written back on open: no Undo step and no change mark.
  - Sliders without a step (Settings, pan, the vertical fader, device knobs) and integer steps are unchanged.
- **Information, already on main and not made worse:** a level typed into the Metronome menu's Cue Volume or Metronome row is stored as typed, for example -3.456 rather than -3.46 (`ui_controlbar.cpp` `MetronomeVolumeRow::finishEntry`, around line 184). Both values read "-3.5 dB" and cannot be told apart by ear. The fix is one line: snap through the slider's range.

For win: review of codex/slider-snap-rounding at 70afb2363: LAND

## 2026-12-20 22:18 UTC · Review: `codex/midi-destinations` at `8999826d5` (SC-277 staged 1.47, SC-406 staged 1.48)

**Verdict: LAND AFTER FIXES.** One Medium and two Low findings. Judged against your rulings for SC-277 and SC-406.

- **What was run:**
  - Built at `8999826d5` (base main `de6714d05`) on Linux: GCC, Debug, Pd on, warnings as errors.
  - These pass: mpe_output, clap, clap_block_wire, device_copy, device_presets, freeze_fingerprint, midi_clips, session, track_delete, vst3_key, plan, mixer, gesture, gesture_graph, library, graph, ops, ops_schema, store and ui_shell (127 s).
  - The six validators are clean. It merges into main `08ea02466` with no conflict.
  - **Not run:** Windows, macOS, and real MIDI hardware.
- **Regression checks:** with only the product change reverted, the guards fail for the rows' reasons. Five suites no longer compile against the old API, and these fail at run time:
  - adi_midi_clips_tests: 6 checks, for example "two MIDI To tracks feed one instrument on separate channels" and "muting one source releases only its own voice";
  - adi_device_copy_tests: 5 checks, for example "a copied plug-in carries its upper zone and three member channels";
  - adi_freeze_fingerprint_tests: 3 checks, for example "changing the MIDI channel invalidates the instrument render";
  - adi_track_delete_tests: "unknown op: routing.setMidiTrackOutput".
- **Correct in probes** (temporary, reverted):
  - Live changes:
    - changing the destination mid-note releases the old receiver and chases the note on the new one;
    - changing the channel mid-note re-strikes the note on the new channel;
    - deleting the receiver mid-note does not crash, and Undo and Redo restore and clear the route;
    - deleting a group that holds the receiver behaves the same, with the foreign keys intact.
  - Routing:
    - a chain A to B to C arrives on C's channel;
    - the receiver's Solo keeps the notes;
    - a cycle A to B to C to A is refused;
    - the sender and receiver code allocates nothing and takes no lock.
  - The required staged/plain transfers, each with Undo:
    - a sender imported alone into a song with a matching track id gets no false route, and a receiver alone gets none either;
    - a group goes staged to plain with no staged table created, and staged to staged with the route and zone remapped;
    - a clip from a sender goes into plain and staged songs with no route and no new table;
    - a rack preset and a device preset with zone upper/3 go staged to plain (zone dropped, no table) and staged to staged (zone kept);
    - a device paste between songs is refused, as it is on main;
    - a plain song shows neither the MIDI To track entries nor the Output Zone menu.
- **Finding 1, Medium: after Bounce in Place or Flatten turns the receiving track into audio, a hidden MIDI To row stays.**
  - Steps (op probe), staged song:
    1. MIDI track 11 sends MIDI To track 12 (instrument), channel 3.
    2. Bounce track 12 in place, which replaces its devices in the app (`project_document.cpp:2448`), or Flatten it.
  - Seen:
    - Track 12 becomes audio, but the `midi_track_outputs` row 11→12 stays.
    - The mixer shows "No Output" for 11, and choosing a hardware MIDI To is refused: "Disconnect the MIDI track destination first."
    - Choosing "No Output" sends nothing, because it is already ticked.
    - If 12 later becomes a MIDI track again, the old route comes back unasked.
  - Expected: the conversion clears the routes in the same undoable edit, as a kind change and a track delete already do.
  - Cause:
    - `src/adi/freeze_commands.cpp:360` (`audioTrackConversion`, used by Flatten at :433 and Bounce in Place at `bounce_commands.cpp:490`) recreates the incoming rows that the deletion image captured (`track_image.cpp:241`).
    - Three readers then disagree about that row:
      - `store_rows.cpp:186-188` hides it;
      - `ops_catalog.cpp:1021` reads it raw (the refusal is at :1117);
      - `ui_shell.cpp:6110` compares against the filtered model.
  - Fix, small: drop the converted track's incoming and outgoing `midi_track_outputs` rows in `audioTrackConversion`, as `kindChangeFor` does.
- **Finding 2, Low: Hot-Swap of a preset saved at the default MPE zone keeps the device's previous zone.**
  - Steps: a staged song with a hosted CLAP set to upper/3. Hot-Swap, in place, a preset of the same plug-in saved at the default zone.
  - Seen: the device stays at upper/3. Expected by your ruling and the 1.48 format text ("no row means … lower … 15"): lower/15.
  - Cause: `project_document.cpp:3439` (`appendDevicePreset`) sends `device.setMpeZone` only when the preset carries a zone. The capture writes none for the default zone, and the in-place load keeps the old row.
  - Fix, small: clear the zone on an in-place load into a staged song when the preset has none, or always write the zone when saving from a staged song.
- **Finding 3, Low: the Audio To and MIDI To choosers each ignore the other kind of link, so they offer a choice that is then refused.**
  - Steps (shell probe): sender A, an instrument-kind track with no instrument, sends MIDI To receiver B.
  - Seen:
    - B's Audio To menu lists A, and choosing it is refused: "That Audio To destination would create a routing loop".
    - The reverse case, with B Audio To A, is the same: A's MIDI To menu lists B, and choosing it is refused.
    - Nothing changes in the song, but the menu offers something that does nothing.
  - Cause: `ui_shell.cpp:107-124` (`audioTrackLinks` has no MIDI To edges) and `ui_mixer.cpp:1628-1636` (the MIDI To walk ignores audio routes). `plan.cpp` counts both. On main the two agreed.
  - Fix, small: add MIDI To edges to `audioTrackLinks`, and test the MIDI To candidate against the plan with the route applied.
- **Information, already on main for hardware MIDI To and not made worse:**
  - An instrument inserted on a MIDI track that has a MIDI To set gets no notes. The MIDI To stage sits ahead of it and consumes the events (`session.cpp` `graphTrackChain`), and the strip's chooser switches to Audio To, so the MIDI To can no longer be seen or cleared.
  - In Live 12 the instrument plays. The new track destination behaves exactly as hardware MIDI To does on main. It is worth one fix for both: clear MIDI To when an instrument is inserted (`ops_catalog.cpp:2836` `deviceInsertApply`).
  - A related case, reproduced only by editing the store directly: a note held by the sender's own instrument when a route starts never gets its note-off.

For win: review of codex/midi-destinations at 8999826d5: LAND AFTER FIXES (Finding 1, Medium: Bounce in Place or Flatten of the receiver leaves a hidden MIDI To row; Finding 2, Low: Hot-Swap keeps a non-default MPE zone; Finding 3, Low: the choosers offer a refused loop)

## 2026-12-20 22:13 UTC · Job 2: three tests that failed by chance, branch `claude-work/steady-tests` at `fb12201c7`

Made from main `08ea02466`. Only tests change, in eight files. **No product race was found** in any of the three; the evidence is below.

### 1. `adi_tracked_render_queue_tests`: "the live edit commits while the render worker waits to load"

- **Cause:** a tight wall-clock deadline. The owner gave the worker 10 s to reach its pause (`started.wait_for(10 s)`, and `resume.wait_for(10 s)` on the worker side). The worker first lowers itself to background priority, and macOS throttles that hard on a busy runner.
  - The 20 Dec failure (PR 966, run 50603896914, macOS) took 20.14 s in a parallel ctest: the 10 s wait ran out, and the worker reached its pause only afterwards.
  - The product does what it should. The pause comes after the pinned snapshot, and the live edit is free to commit.
- **Change:** the owner waits until the worker pauses, or ends without pausing, with no deadline. ctest's own timeout still catches a hang. A guard releases the worker however the owner thread leaves, so its future cannot wait forever.
- **Proof** (temporary, reverted):
  - A sleep of 11 s put in the worker before `queue.run` makes the old test fail with exactly the CI message. The new test passes.
  - With the worker skipping `queue.run` entirely, the new test fails at once with the same message, and does not hang.
  - Under load:
    - new test: 20 of 20 pass with 24 busy loops on 4 cores (up to 48 s per run), and 10 of 10 with 12 loops;
    - old test: it also passed 10 of 10 with 12 loops and 4 of 4 with 48 loops. Linux's scheduler does not throttle a background thread as macOS does, so load alone does not reproduce the failure here.
  - mac-probe run 50685992340, Apple clang, hardened, warnings as errors: passed in 2.90 s.

### 2. `adi_ui_document_tests`: SC-417 "idle tick cost tracks plug-in count…"

- **Cause:** the two shapes were timed one after the other, each in its own song. A spell of load during only one of them read as parameter cost.
  - 19 Dec, run 50481681743, macOS zero-warnings leg: 20 devices gave 0.166 ms with 2 parameters but 0.616 ms with 700 (3.71x).
  - In the same run, 40 devices gave 0.321 ms against 0.319 ms (0.99x).
- **Change:** both songs are open at once. Their timed ticks alternate, with the order swapped each tick, so load falls on both alike. Unchanged: the 3x bound, 80 timed ticks per shape, the medians and the other checks (pumps, no parameter reads, the lane chooser reads).
- **Proof:**
  - **Still catches the fault:** with a per-parameter cost put into each idle pump (temporary, reverted), it fails every time: 4.84x to 4.96x at 700 parameters and 11.85x to 13.14x at 2,000.
  - **Steadier:** under bursty load (8 busy loops on and off at random), both the old and the new version passed 40 of 40. The highest ratio was 1.15x for the old and 1.05x for the new. This load does not reproduce the macOS spell either.
  - The full adi_ui_document_tests passes. mac-probe passed it in 83.39 s.

### 3. `adi_play_render_tests`: SCANNER_READINESS case 16, file lock on hosted Windows

- **Cause:** 19 Dec, run 50527307304, job 155905817896. Removing the private scanner copy failed with "remove: The process cannot access the file because it is being used by another process" (error 32, sharing violation).
  - This is not a product race. `launch` waits for the scanner without a limit and closes every handle before `probe` returns (`src/adi/scan_process.cpp:217-219`).
  - What still holds the new program open is the machine itself, most likely the virus scanner or the indexer.
- **Change:** a test helper, `removeFinishedFile` in `tests/temp_directory.hpp`.
  - It retries only the sharing violation (32) and the lock violation (33), every 50 ms for up to 30 s.
  - Any other error fails at once as before, including the access denial a program that is still running gives. So the proof that the scanner has gone is kept.
  - Case 16 now records the error text in its receipt. The six other places in the same test program that delete the scanner copy use the helper too, because they have the same cause.
- **Not run:** Windows; this host has none. On Linux and macOS the helper is a plain `remove`. adi_play_render_tests passes here.
- **Not changed:** `tests/test_scan_catalogue.cpp:66` deletes its scanner copy the same way, in another test program. No failure of it is on record.

The worktree is clean, and the stress load was stopped.

For win: claude-work/steady-tests at fb12201c7 is ready: three tests made steady, tests only, no product race found. Its Windows half (case 16) can only be proven by a Windows run, such as the pull request's full check.

## 2026-12-20 19:21 UTC · Review: `codex/scope-sweep-check` at `d5bd374ad` (SC-464)

**Verdict: LAND.** No finding. The branch changes tests only.

- **What was run:**
  - Built at `d5bd374ad` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. These pass: adi_ui_shared_spectrum_tests (643 checks), adi_ui_shared_analysis_tests and adi_ui_triggered_scope_tests. The six validators are clean. It merges into main with no conflict.
  - Steadiness: 20 runs with six busy loops on four cores, 20 of 20 pass. The test uses no wall clock: the broker is pumped by hand and the renderer is software.
  - **Not run:** Windows and macOS. The changed lines were read for the known portability faults, and none was found.
- **Does the test catch faults?** Three product faults were put in one at a time, then removed:
  - a sweep that depends on callback size gives 3 failures, all in the new test, and no older check catches it;
  - trace columns drawn at twice their x gives 10 failures;
  - a changed Time slope with the same factory point gives 1 failure, in the new test only.
- **For your judgement, not a finding:** the test records the factory sweep: about 2.3 s per full sweep, 5.4 columns per cycle of a 50 Hz tone. It does not change that speed. Whether this answers the row's "readable speed" complaint is still yours or the director's to judge. The test drives the scope panel at its native size. It does not go through the Analysers page view and its scaling.

For win: review of codex/scope-sweep-check at d5bd374ad: LAND

## 2026-12-20 19:21 UTC · Review: `codex/native-export-check` at `dc8332f98` (SC-506)

**Verdict: LAND.** No finding that holds up. One optional hardening is noted below.

- **What was run:**
  - Built adi_app and adi_ui_document_tests at `dc8332f98` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. Both pass, and so do the four existing Export probes, whose cmake runner this branch changes (20 of 20 each under full load). The six validators are clean. It merges into main with no conflict, and the merged ui.yml still requires exactly five Export tests.
  - **Not run: the new test itself.** It is Windows only, and this host has no Windows. No CI run exists for `dc8332f98`. To check the rest, I made temporary changes: the probe code compiled on Linux, and the native dialog was replaced by setting the destination directly. That walk passes 20 of 20 under load and writes a two-second stereo 24-bit WAV with sound in it. It fails, as it should, when the render is allowed to start before Stop ("Export did not queue Stop before rendering").
  - Nothing a user meets changes. The probe flag is parsed only on Windows. It also needs the headless-probe switches and a fixture project in an export-probe folder next to `ADI_HOME`.
- **Hardening, refuted as a fault:** the driver presses Save once, with a posted BM_CLICK, and never presses again (`tests/native_export_dialog.cpp:28-29, 59-60`). The check that tried to refute this showed the dialog runs modally on the chooser's own thread, so the press is not lost for lack of activation. No failure of the current driver is on record; the stall in the builder's log came before the driver was given its process and desktop filter. If the test ever stalls at "native Save is still open", the fix is about 3 lines: send `WM_COMMAND` for IDOK to the dialog, or keep pressing until the dialog is gone.
- **Information:** the row asked for the real-window script to drive the dialog. This branch uses its own small C++ driver instead, and it clicks only the Save dialog for real. The page's Choose and Export buttons are pressed in code, and there is no audio device.

For win: review of codex/native-export-check at dc8332f98: LAND

## 2026-12-20 19:21 UTC · Review: `codex/window-test-assertions` at `49589ef23`

**Verdict: LAND.** No finding. The branch changes tests only: `tests/test_ui_shell.cpp` and `tests/ui_test_hygiene.hpp`.

- **What was run:**
  - Built adi_ui_shell_tests at `49589ef23` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. It passes, and the six validators are clean. It merges into main with no conflict.
  - Steadiness: 20 runs, two at a time with their own `ADI_HOME`, with four busy loops on four cores. 20 of 20 pass, with 10,880 checks and 0 failures each.
  - **Not run:** Windows. Every new check is Windows only. I read those checks against the vendored framework source:
    - The ignored assertion is matched exactly, at line 482 of the Direct2D window file (the `swap.resize` check in `setSize`). It is ignored only when running as a service.
    - Any other line, or an interactive session, still fails the run. If the framework moves that line, the run fails loudly; the check cannot pass with nothing tested.
  - The new `<windows.h>` include in the hygiene header exposes no fixture header to a clashing Windows macro.
- **Does the new peer check catch the fault?** Yes. I turned the shutdown block on for Linux for a moment and ran it under a virtual display. Before the release, three windows were still open (two dismissed callouts and one menu); after it, none. So without the release, the new "no windows left" check would fail.

For win: review of codex/window-test-assertions at 49589ef23: LAND

## 2026-12-20 19:21 UTC · Review: `codex/rack-chain-info` at `10c03e113` (SC-308, staged 1.41)

**Verdict: LAND AFTER FIXES.** One Medium finding.

- **What was run:**
  - Built at `10c03e113` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. These pass: adi_ui_shell_tests (twice), adi_remarks_tests, adi_device_copy_tests, adi_device_presets_tests, adi_snapshot_remarks_tests and adi_ui_document_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS. The changed lines were read for the known portability faults, and none was found.
- **Regression check:** with only the product change reverted (`ui_devices.cpp`), adi_ui_shell_tests fails for the row's reason: "SC-308: a rack chain offers Edit Info Text".
- **Covered and correct:** a plain song offers no Edit Info Text. In a staged song the chain's text commits, reopens and cancels with Escape, and one Undo removes only the note. A track duplicate and a chain delete with Undo keep the note. A plain-origin preset recalled into a staged song invents no note.
- **Finding 1, Medium: a chain saved as a preset loses its Info Text.**
  - Steps, staged 1.41 song:
    1. Make an Audio Effect Rack with a chain called "Bright".
    2. Chain menu > Edit Info Text, type "Keep me", commit. `object_info` now holds the row.
    3. Chain menu > Save Preset….
       - Expected: the 475-byte file holds the text.
       - Seen: the file does not contain "Keep me".
    4. Recall the preset from the Browser into the same song.
       - Expected: both chains carry the note.
       - Seen: only the source chain has it.
  - A second probe gave a child device inside a chain its own note and saved the chain as a preset. The file held neither the chain's note nor the child's. Rack presets go through the same capture code, so they lose both too; that path was read, not run.
  - Why a user meets it now: the chain preset is the only way to take a chain into another song. The device clipboard refuses racks that have chains, and it refuses pastes between projects. ADR-0228 d1 keeps Info Text in presets. SC-308 covers both the chain's Info Text and the chain saved as a preset. Main has the same gap, but there a chain note could be set only by an op. This branch adds the first way to type one, so the user now types a note and loses it silently.
  - Cause:
    - `src/adi/device_presets.cpp:384-391`: `captureChain` never reads `object_info`, for the chain or for its child devices.
    - `device_presets.hpp:42-48`: `preset::RackChain` has no Info Text field.
    - `device_presets.cpp:171-186` and `:268-292`: the chain row is encoded and decoded without one.
    - `src/adi/builtin_insert.cpp:470-484`: `prepareChain` sends no `info.setText` after `chain.create`.
  - Fix, about 30-50 lines plus a test:
    - Add an optional Info Text to the saved chain.
    - Read it, and each child device's, when `object_info` exists.
    - Encode and decode it.
    - Send an `info.setText` (kind chain) only when the destination has `object_info`, so a plain song drops it without a word.
    - Extend browserDevices to check the file and the recalled chain.

For win: review of codex/rack-chain-info at 10c03e113: LAND AFTER FIXES (Finding 1, Medium: chain and rack presets drop chain and child Info Text)

## 2026-12-20 19:21 UTC · Review: `codex/hosted-panel-xy` at `13e98f9e5` (SC-326, staged 1.46)

**Verdict: LAND AFTER FIXES.** One Medium and one Low finding.

- **What was run:**
  - Built at `13e98f9e5` (base main `0f534e472`) on Linux: GCC, Debug, Pd on, warnings as errors.
    - These pass: adi_clap_tests, adi_device_copy_tests, adi_device_presets_tests, adi_track_delete_tests, adi_vst3_key_tests and adi_ui_shell_tests (`--hosted-xy-only`: 52 checks, 0 failures).
    - The neighbouring suites also pass: ui_document, store, ops, ops_schema, device_ops, param_ops, ui_param_capture, mix_parameter_feed, mix_eq_pipeline, ui_eq_pages, library, clap_block_wire, param_automation and history_stored.
  - The six validators are clean. clang 18 with `-Wextra` raises no missing-field-initializer warning on the brace-built `PendingParam`. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
  - The minor 1.46 was reserved by the lead, and your news names it for this row. Note: `codex/midi-destinations` edits the same "1.47 next minor" line in RESERVATIONS.md, so whichever lands second needs a one-line text fix there.
- **Regression checks:** with only `src` reverted, all six suites fail for the row's reason. Examples: CLAP "both plain values arrive in one block", device copy "Undo and Redo restore the previous chooser values", presets "duplicate X-Y axes are refused", VST3 "X-Y moves both controller parameters" (realtime and offline), and the shell's "both choosers assign a default panel…".
- **The required staged/plain transfers, all probed:**
  - Clip copy:
    - staged to plain: the plain song gets no new table;
    - plain to staged: no axes are invented;
    - staged to staged: the axes row is copied.
    - In each case Undo restores the song exactly and Redo works.
  - Track import works both ways, with Undo.
  - Presets:
    - a staged preset loads into a plain song with its two controls and no table;
    - a plain preset loads into a staged song without axes;
    - a rack preset keeps the child's axes.
  - Other paths:
    - replacing the plug-in gives the new device no axes, and Undo brings the old ones back;
    - an updated plug-in that lost an axis's parameter keeps the choice until the missing control is removed, and then only that axis is cleared;
    - a plain 1.24 song shows no X-Y field.
- **Finding 1, Medium: moving the X-Y field while recording with automation armed records no automation.**
  - Steps (probe, reverted):
    1. Staged song, a CLAP plug-in on a track, axes set to two of its parameters.
    2. Arm automation and start Arrangement Record.
    3. Drag the X-Y point through eight steps, then release.
    4. Stop.
  - Expected: Live 12 writes envelopes for both the X and Y parameters, as one recorded edit.
  - Seen:
    - No automation lane is created. The two parameters are left at their last values as a static edit, and the Undo step is "X-Y".
    - A single knob dragged the same way records a lane, with Undo "Record Automation".
  - Cause:
    - `ProjectDocument::parameterPairGestureExpected` (`src/adi/ui/project_document.cpp:4781-4835`) only sends the pair through `uiParameterPairEvent` and `commitPending`. It lacks the recording path that `parameterGesture` has (`:4712-4725`: prepare, write, then suspend or commit the automation pass).
    - VST3 `setParameterPair` runs inside `HostMutationScope`, so the native observer does not catch the change either.
    - Main has the same gap for EQ Eight's band dot. This branch puts the pair path on every hosted plug-in.
  - Fix, about 60-120 lines plus a test: when recording and armed, open one automation pass per axis at Begin, feed both on each Value, and commit both at End as one "Record Automation" step.
- **Finding 2, Low: a preset Hot-Swap in a staged song changes the panel or the X-Y choices, depending on whether the preset carries axes.**
  - Steps (probe, reverted):
    - (a) Set the device's panel to one control. Hot-Swap a preset with no panel and with axes. The user's panel is reset to the default. The same preset without axes leaves the panel alone.
    - (b) Choose axes on a device. Hot-Swap a preset saved in a plain song, whose panel holds both parameters. The X-Y choices are wiped, although both parameters are still on the panel.
    - Undo restores both cases.
  - Expected: as on main, a field the preset lacks leaves the device's setting alone.
  - Cause: `ProjectDocument::appendDevicePreset` (`project_document.cpp:3435-3441`).
    - Axes in the preset always send `params:null`, which means "reset to default".
    - A panel in the preset always sends empty axes, which means "clear both". An empty list cannot tell "none chosen" from "a preset from a plain song".
  - Fix, about 10-20 lines: leave the panel alone when the preset has none. Send axes only when the preset carries a choice, otherwise prune the existing choices against the new panel with the existing prune path.
- **Refuted:** a suspicion that the X-Y field shows for network-hosted plug-ins, where a drag cannot work. The app never creates such a device, because no authorised connection is ever passed (`ui_main.cpp:1485, 2234, 2654`).

For win: review of codex/hosted-panel-xy at 13e98f9e5: LAND AFTER FIXES (Finding 1, Medium: X-Y drag records no automation; Finding 2, Low: preset Hot-Swap changes panel or axes)

## 2026-12-20 14:22 UTC · Review: `codex/record-through-gaps` at `876a870f5` (SC-503, under win's ruling)

**Verdict: LAND.** No finding.

- **What was run:**
  - Built at `876a870f5` (its base is main `0f534e472`) on Linux: GCC, Debug, Pd on, warnings as errors. These pass: adi_audio_recording_tests (288 checks), adi_ui_document_tests, adi_device_tests, adi_wasapi_input_loss_tests, adi_track_recording_tests, adi_recording_commands_tests, adi_slot_recording_tests and adi_automation_recording_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS. The changed lines were read for the known portability faults, and nothing was found. The removed `RecordingFailure::UnmeasuredInputGap` is neither stored nor used anywhere.
- **Regression checks:** with only the product change reverted, five checks fail for the row's reason, because the take is cut at the loss ("The last verified audio ends at take frame 1024"):
  - adi_audio_recording_tests: "both measured and unmeasured input loss leave gaps without cutting the take short", "silence only the flagged physical frames and keep Main resampling exact", and "a flagged block without input counts its engine frames and the same take resumes";
  - `adi_ui_document_tests --refused-block-only`: "the message gives the gap's length and position" and "the same clip holds silence and the later click at its engine frame".
- **Probed beyond the tests** (temporary, reverted). Every case gives one take, sample-exact WAVs and correct gaps:
  - two tracks, one stereo and one mono, with flagged blocks at the start, in the middle (two adjacent blocks merged), per frame, and at the end, two of them with no input buffer at all;
  - loop recording across two flagged blocks;
  - punch-in and punch-out through a flagged callback;
  - MIDI recorded at the same time, which stays at its engine position.
  - The recording callback allocates nothing and does no file I/O.
- **Note, not a finding:** the buffer delivered in the callback that carries the "unmeasured loss" flag is written as silence, and the notice gives that buffer's length as the frames lost ("64 frames of audio lost at take frame 1984…"). Main also dropped that buffer, so this branch loses nothing more, and your ruling says the gap is silence with the existing gap mark. If the notice should not name a length when the length is unknown, that is a small change to the wording in `recordingGapNotice` (`project_document.cpp:5668-5675`).

For win: review of codex/record-through-gaps at 876a870f5: LAND

## 2026-12-20 14:22 UTC · Review: `codex/drum-return-automated-mute` at `2bcc1f724` (SC-295 follow-up)

**Verdict: LAND.** One Low note that a user of a shipped build does not meet.

- **What was run:**
  - Built at `2bcc1f724` (its base is main `cef66b4a3`) on Linux: GCC, Debug, Pd on, warnings as errors. These pass: adi_ui_document_tests (including `--drum-kit-only`, 46 checks), adi_mixer_tests, adi_group_summing_tests, adi_return_send_tap_tests, adi_cue_monitor_tests, adi_session_tests, the three gesture suites, adi_send_automation_tests, adi_automation_tests, adi_freeze_group_tests, adi_link_session_tests, adi_graph_tests, adi_device_ops_tests and adi_ui_shell_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** with only the product change reverted, five of the 46 drum-kit checks fail with the leak the earlier report gave (wet peak 0.125593 where 0 is expected): "automated Group mute silences the Drum Return", "Group automation can open a statically muted Group", "an automated mute two Groups up silences the Drum Return", "Solo-in-Place cannot bypass the outer Group's automated mute" and "Solo-in-Place keeps the Return until the outer mute point inside the note".
- **Probed beyond the tests** (temporary, reverted). The wet path always agrees with the dry path through the Group strip:
  - an overridden lane, then Re-Enable Automation;
  - clicking the Group's mute on and off;
  - starting playback in the middle of the song;
  - nested Groups with a static mute and an overridden lane;
  - a loop wrapping from a muted region back into an unmuted note;
  - soloing the Song Return, the muted Group or the outer Group;
  - moving the drum track out of the Group.
- **Low, Windows Debug builds only, not reproduced** (there is no MSVC here):
  - **Cause:** `StripNode::desired()` (`adi_daw/src/adi/engine/mixer.cpp:174`) loops over `lanes->groupMutes` with a range-for on the audio thread. In MSVC Debug, making and destroying vector iterators takes the C runtime's debug lock, even when the vector is empty.
  - The code already avoids exactly this elsewhere: the comment at `mixer.cpp:57`, and commit `846bfa5bc`.
  - Release builds, GCC and clang are not affected, and nothing changes in sound or data.
  - **Fix size:** about 3 lines, to loop by index.

For win: review of codex/drum-return-automated-mute at 2bcc1f724: LAND

## 2026-12-20 13:11 UTC · Review, second look: `codex-work/control-bar` at `8f8688aea` (SC-361, SC-362; staged 1.38 and 1.39)

**Verdict: LAND AFTER FIXES.** Original Finding 2 is cured and guarded. Original Finding 1 is cured with Scale Mode on, but not with Scale Mode off. A new Low finding needs a decision first.

### What was run

- Built at `8f8688aea` (merge-base with main `7ce8acf56`) on Linux: GCC, Debug, JUCE, Pd on, warnings as errors.
- `adi_catalog_tests`, `adi_ui_seams_tests` and `adi_ui_shell_tests` pass (the last includes `controlBarScale` and `timeRulerMenu`). All six `tools/validate_*.py` are clean.
- For each original finding, only that fix's product change was reverted, the guarding test rebuilt and run, and then the source restored.
- The other probes were temporary additions to `tests/test_catalog.cpp` and `tests/test_ui_shell.cpp`, plus a stand-alone program for the Time Ruler. Everything was reverted; the branch is untouched.
- **Not run:** macOS and Windows builds. The changed lines were read for Apple clang `-Wshorten-64-to-32` and MSVC C4456–C4459, and nothing was found. There is no Browser track import at this base, and device presets carry no clips, so the preset and track-import round trips did not apply.

### The two findings of the first verdict (`gemini.md`, 19 December, `dc42a92f6`)

1. **SC-362, Consolidate in a staged 1.39 Set: cured only while Scale Mode is on** (see finding A).
   - With Scale Mode on, two new MIDI clips consolidate. The result keeps C Major (0/major/2741), and Undo, Redo, a second Undo and reopening all keep it.
   - Clips with different scales, or one clip with no scale beside a scaled one, are refused with "Consolidate cannot combine clips with different scales." Neither the register row nor the Live readings say what Live 12 does here, so this is not a finding.
   - Muted, aliased, end-marked and time-signature rows are still refused as before. A plain 1.24 Set is unchanged.
   - **Regression check:** `testSongScale` (`tests/test_catalog.cpp`), "SC-362: Consolidate keeps C Major and Undo restores both clips". With `d295c671b`'s product change reverted it fails ("Consolidate cannot yet combine muted, linked or specially configured clips.", 129 checks, 1 failure).
2. **SC-361, 29.97 Drop Frame: cured.**
   - The ruler and the Status Bar agree at every one of 72,001 points, every 0.1 s up to 2 h. No dropped label is ever shown, and nothing drifts: 600 s reads 00:10:00:00 (was 00:10:00:18) and 3600 s reads 01:00:00:00 (was 01:00:03:18).
   - The 18 December reading's points (00:01:00:02 at 60 s, 00:00:50:00 at 50 s, 00:00:10:20 at 10.667 s) match. 24, 25 and 30 fps match with no drift, and 29.97 NDF matches all eight ruler points of the reading.
   - **Regression check:** `timeRulerFormat` (`tests/test_ui_seams.cpp`). With `798a25308`'s product change reverted it fails: "ruler and status agree across the first drop-frame minute" and "drop-frame time stays aligned at ten minutes and one hour" (713 checks, 2 failures).

### Findings

**A. High · SC-362: with Scale Mode off for the Set, new MIDI clips still cannot be consolidated** (the original Finding 1, behind the Scale switch).
- **Steps:**
  1. In a Set with staged 1.39, turn the Control Bar's Scale off (`project.setScaleMode {enabled:false, root:0, scale:"major"}`).
  2. Make two MIDI clips (`clip.create`) and select both.
  3. Consolidate (Ctrl+J) is greyed out, because `canConsolidateMidi` (`ui_shell.cpp:3905`) asks `prepareMidiConsolidation`, which refuses: "Consolidate cannot yet combine specially configured clips."
  4. The same two clips consolidate in a plain 1.24 Set and with Scale on.
- The same refusal follows Scale turned off on one clip (`clip.setScale` with remember). Any clip made while Scale is off can never be consolidated.
- **Cause:** `clipCreateApply` (`adi_daw/src/adi/ops_catalog.cpp:706-717`) writes `{remember:…}` when Scale Mode is off. `clip_properties::scale` (`clip_property_ops.cpp:392-407`) then stores a `clip_properties` row with every scale column NULL, and the remembered scale goes into `extensions`. The fix in `adi_daw/src/adi/clip_commands.cpp:1602-1607` accepts a `clip_properties` row only when `scale_root` is set, so this ordinary inactive row still counts as special configuration.
- **Fix size:** small. Treat an all-NULL `clip_properties` row like no row, carry the remembered scale when all the sources share it (or drop it), and add a `testSongScale` check consolidating two clips made with Scale off.

**B. Low · SC-362: in a staged 1.39 Set a new MIDI clip stops following the Set's key map** (ADR-0178 key and scale events with their tuning).
- **Steps:**
  1. On a MIDI track run `project.insertKeyEvent {pos:0, scale:{root:2, scale:"minor", mask:1453}}`, then `clip.create`, then `engine::readClipDetails`.
  2. In a plain Set the clip follows the key map: D Minor, not local.
  3. In a staged Set with Scale on, the clip gets a local C Major (from `project_scale_mode`). The key event and any tuning tied to it through `key_map_tunings` no longer reach it, and `clipTuning` (`clip_commands.cpp:698`) stops carrying the tuning when the clip is copied.
  4. The Control Bar shows C Major while the key map says D Minor. With Scale off the clip still follows the key map.
- **Cause:** `clipCreateApply` (`ops_catalog.cpp:706-717`) always writes an active local scale from `project_scale_mode` (`songScale`, `ops_catalog.cpp:429-435`) and never reads `key_map`. `localProperties` (`engine/clip_details.cpp:134-137`) lets a local scale replace the key map's and clears the tuning ("a local Live scale is 12-TET").
- **Fix size:** small to medium, after a decision (question below).

### For the landing

The branch no longer merges cleanly with today's main (`0f534e472`). Six files conflict: `store.cpp`, `ui_clipview.cpp`, `ui_controlbar.cpp`, `ui_look.hpp`, `ui_shell.cpp` and `test_ui_shell.cpp`. Most are side by side. Two need care:
- In `ui_shell.cpp`, main's `kAccessibilityMenu` and the branch's `kTimeRulerMenu` both take the value −4. Keeping both names with one value would open the Time Ruler submenu for Accessibility, so `kTimeRulerMenu` must take −5.
- In `ui_controlbar.cpp`, main's Groove slot sits where the branch puts Scale. Live's order is Groove, Metronome, Quantization, then Scale.

The merge already in the branch (main through #955) was checked and is right.

The builder's later merge patch (`basics/finish-log` `d61e4d0b2`, `control-bar-966.patch`) was read, not applied: I do not push to another seat's branch. It settles both points above: `kTimeRulerMenu = -5`, and Scale is kept beside Groove Amount. It adds `testControlBarPaste` (staged to plain and back). It does not touch finding A, which stays open with or without the patch.

QUESTION FOR WIN: in a staged 1.39 Set, should a new MIDI clip take its scale from the Control Bar's Scale Mode (`project_scale_mode`, as built), or from the key map's event at its position, with that event's tuning (as on main)? No decision covers how the two Set-level scales relate (searched DECIDED.md and DECISIONS.md for Scale Mode, `project_scale_mode` and SC-362; ADR-0178 and ADR-0203 d7 do not say). Finding B waits on this. Finding A does not.

For win: review of codex-work/control-bar at 8f8688aea: LAND AFTER FIXES (A High: Consolidate still refused for clips made with Scale Mode off; B Low: new clips stop following the key map, needs your answer above).
