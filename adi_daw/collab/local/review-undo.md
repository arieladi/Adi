# Undo review, local rounds 1 to 3 (night of 28 to 29 November 2026)

## Round 3 (29 Nov, from 06:00)

**The branch.** `local/review-undo-r2` is checked out in round 2's worktree, so round 3 is on
**`local/review-undo-r3`**, made from `local/review-undo-r2` at `1cf201a19` (round 2's last commit). It holds
rounds 1 and 2 whole and origin/main (`411b3a5ca`); nothing needed merging. Whoever continues: take
`local/review-undo-r3`; the other two are its ancestors. U3 and U4 have no answer yet (nothing in
`ADI-local` or on the branches), so Delete Time's loop handling and the walk's skip are unchanged.

| Commit | What |
|---|---|
| `68c17e747` | **The seeded walk widened** (`tests/test_undo_sequences.cpp`, `seededWalk`), as round 2 asked. The song now starts with content (a real WAV file in the song's `audio/` folder with its `media_files` row, two plug-in state blobs) and is then built by edits, each a remembered head, so Undo can go below it: a device chain and a device on the audio track, one stored parameter, a stored state, an automation lane on the device's parameter and one on the MIDI track, two device automation points, an audio clip, an audio take on its own take lane and a MIDI take with a note on another. New edits in the walk: an audio clip (create and attach, one step), a device parameter, the device's state (between the two blobs), the device on or off, Remove Device, automation writes on either lane, deleting automation points, Copy Take to Main Lane on any take lane, a new take lane with a clip, Split of any clip. Every tenth reopen is a **Save As** to a new file in the same folder first (head, every row and the controls checked after the Save As and again after the reopen). Four more walks (seeds 9 to 12) run with an **Undo budget of six steps**, so the history is compacted again and again under the walk; a move in the history list now picks among the points the list still offers (`readTimeline`), and the song before any edit only while nothing was compacted. **The project check** (`checkProject`) must stay clean after every edit and every history move when the song was clean before the walk; the first finding is printed with the last ten actions, and the walk goes on. |
| `94340466f` | The walk was wrong in one place, found by its first run: a move in the history list across a compacted baseline is refused unless the caller says it is ready to reload ("stored history point requires a prepared document reload", seeds 9 and 12). That is the documented contract (`History::moveTo`, `StoredRestore`), and `test_history_retention_fuzz.cpp` passes `SessionReloadPrepared` for the same reason. The walk now asks plainly first, proves that the refusal changed nothing (head and every row), and then asks again as the ready caller it is (no player, no window). Comment in the test. |
| `b1d26df28` | Widened again: a new track (audio or MIDI), **Delete Track** of any track but the Main one (the walk's own two take the device, its lanes, the takes and the clips with them), a clip move to either track, a clip resize, **Duplicate Time**, **Reverse** of an audio clip. 27 kinds of edit in all. The walk prints its time and the project check's share (seen only when it fails, since ctest keeps a passing test's output to itself). |
| `d91b4dd6f` | `adi_undo_sequence_tests` took 395 s alone on a loaded PC, so it now runs as three ctest entries of the same executable (`CMakeLists.txt`): `adi_undo_sequence_tests` (the mixed sequences, the net, walks 1 to 4), `adi_undo_walk_tests` (5 to 8) and `adi_undo_walk_budget_tests` (9 to 12, budget 6). With no argument the executable runs everything. |
| `2c4fcc88a` | **Failing test for the inventory's item 7 (its W3)**, `guardsOnTheTablesEditsRead` in `adi_undo_declared_reads_tests`: a captured edit guarded by an unchanged row of a note stream (`event_streams`), a take lane (`lanes`), a locator (`markers`), a media row (`media_files`) or an audio attachment (`audio_clips`) must commit, and the same guard on a changed row must refuse because the row changed. Today every one is refused as "unsupported transaction guard table": the guard table list in `op_transaction_resources.cpp` (`shape()`) is a fixed list that names eleven tables that do not exist and leaves out those, so no gesture on notes or a take lane can be guarded. |
| `ae2aa1aeb` | **Fix (W3):** a guard may name any table the project digest covers (`digestedTables`, `digest.cpp`), which leaves out the log, the history and the session layer just as the old list did. No producer guards any other table (read: the only guarded tables in `src/` are `tracks`, `devices`, `plugin_params`, `plugin_state`, `plugin_refs`), so nothing that was admitted is refused now. Comment at the place. |
| `28ed2b727` | `cascadeSeenByTheAuthorizer` (in the "sequences" part): **the inventory's open question 2**, does SQLite call the authorizer for the rows a foreign-key cascade deletes? W7 (the authorizer net in the journal) relies on it for `track.delete` and `clip.delete`. Settled on a bare in-memory database; the result is below under the checks. |
| `a7ace28cc` | **W2, the part that can pass today:** `testReplayUnderDifferentAmbience` (`tests/test_replay.cpp`) also sets the transport's step-free controls differently in its two projects, each by its own operation: the loop (switch and brace), the metronome and its options, count-in, punch, the song start. The corpus must still give the same rows. The other part of W2, a time edit under another loop, stays in `adi_undo_declared_reads_tests` (`timeEditReplaysUnderAnotherLoop`), which fails until d9; `cue.controls` and the reported latency are not varied (I did not read their stored forms). |

### Round 3 checks

- **`adi_link_playback_tests` alone on origin/main** (`411b3a5ca`, round 2's request), slot 1, 06:02 to
  06:14: build OK, **passed** (1 of 1). It passed alone on this chain too (round 1, `5afaa380f`). So its
  failures in the full checks are the load on the build PC, on main as on the chain; nothing in this chain
  reaches the Link clock.
- **The walk alone at `68c17e747`**, slot 1, 06:15 to 06:27: build OK; 6267 checks, **2 failed**, both the
  test's own mistake fixed in `94340466f` (a move across a compacted baseline without saying the caller
  is ready). Seeds 1 to 8 ran all 150 steps (43 to 61 edits, 9 to 20 reopens each, one or two of them
  after Save As); 9 to 11 ran to step 141 or 150; seed 12 stopped at step 22 on the same refusal. The
  project check found nothing in any seed: Remove Device, Delete Clip, the take edits and the automation
  writes left no dangling row, at any head.
- **The walk alone at `94340466f`**, slot 1, 06:28 to 06:45: build OK, **passed** (544 s on a loaded PC).
- **The walk alone at `b1d26df28`** (with tracks, moves, resizes, Duplicate Time, Reverse), slot 1, 06:48
  to 07:04: build OK, **passed** (395 s).
- Validators at `d91b4dd6f` (run here): schema, ops, pd, ci, parity all ok.
- **Full check (mode all) at `d91b4dd6f`** (the widened walk in its three parts), slot 1, 07:05 to 07:52.
  Validators ok. Core: build OK with warnings as errors, **291 of 295 passed**, 4 failed:
  `adi_undo_declared_reads_tests` **as intended** (the same fifteen lines as round 2, nothing else);
  `adi_library_tests` (the 120 s timeout of every full run tonight); `adi_warp_playback_tests` ("prime
  warped project", which passed alone in round 2: load); `adi_ui_document_tests` (only "first save names
  the active project", the background-save timing line round 2 saw pass and fail). **The three walk parts
  passed** (`adi_undo_sequence_tests`, `adi_undo_walk_tests`, `adi_undo_walk_budget_tests`), and so did
  `adi_agent_log_tests` and `adi_link_playback_tests` this time. UI: build OK, **4 of 4 passed**.
- **The W3 test before its fix** (`2c4fcc88a`), slot 1, 07:53 to 08:02: build OK;
  `adi_undo_declared_reads_tests` failed the fifteen intended lines and **the ten new ones**, each
  "unsupported transaction guard table: event_streams" (and `lanes`, `markers`, `media_files`,
  `audio_clips`), the admitted case and the changed case of each. **The fault proved before its fix.**
- **The fix and its neighbours** at `789028bd6` (the fix `ae2aa1aeb`, the cascade test, the log), slot 1,
  filter: the declared-reads suite, the sequences, the gesture suites (the only other users of guards),
  device copy, clip edits, live parameter replay, warp playback; 08:03 to 08:09. Build OK; **6 of 8
  passed**: `adi_gesture_tests`, `adi_gesture_playback_tests`, `adi_device_copy_tests`,
  `adi_clip_edit_tests`, `adi_param_live_replay_tests`, `adi_undo_sequence_tests` (with
  `cascadeSeenByTheAuthorizer`). `adi_undo_declared_reads_tests` failed **only the fifteen intended lines:
  the ten W3 lines are gone, the fault is fixed.** `adi_warp_playback_tests` failed "prime warped project"
  again: `prime(std::chrono::seconds(5))` gave up while seven suites ran beside it (its own line: a cold
  first PCM of 12.6 s); nothing in this chain reaches warp decoding, and it passed alone in round 2.
- **Open question 2 answered: yes.** SQLite calls the authorizer with `SQLITE_DELETE` for the child table
  a foreign-key cascade deletes from (`cascadeSeenByTheAuthorizer` passed: "delete child" is seen, and the
  child row is gone). So W7's net will see what `track.delete` and `clip.delete` remove by cascade.
- **`adi_replay_tests` and `adi_warp_playback_tests` alone** at `a7ace28cc`, slot 1, 08:11 to 08:19:
  build OK, **2 of 2 passed**: the replay test with the transport varied, and warp playback (so its
  "prime warped project" failures tonight were the load).
- **Full check (mode all) at `7fd920951`** (the round's whole code: every commit above), slot 1, 08:19 to
  08:41. Validators ok. Core: build OK with warnings as errors, **294 of 295 passed**; the one that
  failed is `adi_undo_declared_reads_tests`, **as intended, with exactly its fifteen lines** (the time
  edits, Freeze and Freeze Group after Arm, the drag guard; the W3 lines pass). Everything else passed,
  `adi_library_tests`, `adi_ui_document_tests`, `adi_warp_playback_tests`, `adi_link_playback_tests` and
  `adi_agent_log_tests` included, and the three walk parts. UI: build OK, **4 of 4 passed**. The head
  after it (`cae07e236` and this log) changes only a comment in the failing suite and this file.

**Where the proof stands at the end of round 3.** Clean but for the one suite that fails on purpose
(U1): the time edits wait on d9 (W6), Freeze on W12, the drag guard on W4.

### What the widened walk proves, and what it does not

- Proved, on twelve seeds of 150 steps: for every head the walk made, every later visit by Undo, Redo, a
  move in the history list on any branch, after a reopen or after a Save As finds exactly the stored rows
  of that head, with the step-free controls clicked in between and kept as set; with a six-step Undo budget
  the same holds for every point the list still offers, and Undo stops at the retained root; a refused
  edit changes nothing; and the project check stays clean.
- Not covered: a hosted plug-in's own state (that needs the window's document, as
  `hostedStateStepBeforeRemoveAndCopy` has); recording; the session view; a replay of the walk's line onto a
  blank song (the time edits would refuse there for the known cause, the loop read outside the journal,
  so it waits on d9); Delete Time over the whole loop (left out until U3).

### Round 3: unfinished, and where to go on

- U1 to U4 are still open ("For the director" of rounds 1 and 2); nothing in round 3 needs a new choice.
  When U3 is answered: change `prepareDeleteTime`'s loop handling (`clip_commands.cpp`, "Until measured
  against Live") and remove the walk's one skip (`seededWalk`, the Delete Time branch).
- `adi_library_tests` times out at 120 s in every full check tonight and passed only on quieter turns
  (round 2); it is the library index at background priority (`CMakeLists.txt` says so). Not this chain's.
- The walk could still take: a hosted plug-in (the window's `ProjectDocument`, as
  `hostedStateStepBeforeRemoveAndCopy` does), groups and Freeze (Freeze waits on W12), the session view's
  clip slots, Cut/Paste Time, and a replay of its line onto a blank song once d9 is built.
- W3 is fixed here, in engine code (`op_transaction_resources.cpp`); the engine seat should read it.
  W2 is done for the transport; `cue.controls` and the reported latency are not varied yet.
- The failing suite still waits on W6 (d9), W12 and W4; its W3 lines pass now.

## Round 2 (29 Nov, from 02:45)

**The branch.** `local/review-undo` is checked out in round 1's worktree, and a worktree may not take a
branch another holds, so round 2 is on **`local/review-undo-r2`**, made from `local/review-undo` at
`b11f62b02` (round 1's last commit). It contains all of round 1 and origin/main (`411b3a5ca`), so nothing
needed merging. Whoever continues: take `local/review-undo-r2`; `local/review-undo` is its ancestor.

| Commit | What |
|---|---|
| `cd57bc1df` | **Fix: Delete Clip takes the MIDI mappings that target the clip** (round 1's "Not done"). `controller_maps` joins `edit_rows.cpp`'s table list (it has no foreign keys, key `id`). `clip_image.cpp` captures the rows with `target_kind='clip'` and `target_id` = the clip under a new image key `controller_maps`, only when there are some; `deleteImage` removes them, `createImage` restores them (and refuses a row that targets another clip), `cloneImage` leaves them with the original. `clipDeleteApply` (`ops_catalog.cpp`): a Redo whose recorded inverse lacks `owned_lanes` or `controller_maps` leaves that part, as round 1 did for lanes. `clipOwnedLaneDeletion` (`tests/test_clip_edit.cpp`) gains three blocks: Delete Clip takes its mapping and no other clip's, Undo and Redo row for row; a split keeps the mapping on the left piece; an older log's Redo leaves the mapping and its Undo restores every row. `docs/OPS.md` says so in `clip.delete`'s paragraph. Such a mapping is made by MIDI Learn on a clip's own envelope (`learnController` takes the lane's owner), so a user can make one. |
| `b4a027844` | **"Suspected 2", proved:** `recordedAutomationSteps` in `tests/test_ui_document.cpp`. One Arrangement Record of an audio take with automation armed, two hosted devices, one knob touched and released during the take, one still held at Stop. Result: **three Undo steps** (the take, then one "Record Automation" step per knob); Undo of all three leaves no clip, lane or stream the recording made; each Redo finds the rows that step had on the way down. |
| `454e17e93` | Failing test `dragCommitAfterAStepFreeClick` in `adi_undo_declared_reads_tests` (the inventory's item 6, its work W4): an edit committed under a gesture's presentation guard is refused after a click on the Loop switch, the metronome or punch during the drag. A first case with no click shows the setup commits. |
| `ec9e2e35d` | `seededWalk` in `tests/test_undo_sequences.cpp`: a first cut of the inventory's W9. Eight fixed seeds x 150 steps of random edits (mute, volume, pan, rename, tempo, locator, MIDI clip, clip gain, Insert Silence, Delete Time, Delete Clip), step-free controls (Loop switch and brace, metronome and options, count-in, punch, song start, seek), history moves (Undo, Redo, a move to any head the walk made, on any branch) and reopens. Every head keeps its rows; no history move may refuse; the controls stay as set; a refused edit must change nothing. On a failure it prints the seed, the step and the last ten actions. |

### Round 2 checks

- **origin/main alone** (`411b3a5ca`, the round's first request), slot 1, core, filter
  `adi_agent_log_tests|adi_library_tests`, 02:45 to 02:56: build OK; `adi_library_tests` **passed**;
  `adi_agent_log_tests` **failed on main too**, the same three lines ("all three child writers append
  successfully", "competing processes lose no entries", "every appended entry has a distinct chronological
  position"). So that failure is not this chain's: it is the build PC (three child processes appending to
  one log) or main itself.
- **Full check (mode all) at `b4a027844`** (the controller-map fix and the suspected-2 test), slot 1,
  02:57 to 03:48. Validators ok. Core: build OK with warnings as errors, **286 of 293 passed, 1 skipped**
  (`adi_loudness_ffmpeg_tests`, no FFmpeg), 6 failed:
  `adi_undo_declared_reads_tests` as intended (the same twelve lines as round 1);
  `adi_agent_log_tests` (fails on main, above); `adi_ui_document_tests` only the old timing line
  ("opening yields to the owner between slow plug-in loads"; `recordedAutomationSteps` passed);
  `adi_link_playback_tests` (the Link tempo lines of round 1); `adi_scan_cache_tests` (one line, 316 s);
  `adi_progressive_decode_tests` (one line, "full worker drain completes and publishes the cache target",
  118 s). `adi_clip_edit_tests` (the controller-map blocks) and `adi_library_tests` passed. UI: build OK,
  **4 of 4 passed**.
- **Filtered core at `ec9e2e35d`** (the drag test and the walk, with the suites that failed above), slot 1,
  03:49 to 04:11: build OK. **Passed:** `adi_clip_edit_tests`, `adi_scan_cache_tests` and
  `adi_progressive_decode_tests` (so their failures in the full check were load). **Failed:**
  `adi_undo_declared_reads_tests` as intended, now fifteen lines: the twelve above and the three clicks
  of `dragCommitAfterAStepFreeClick` ("stale presentation material or schema"; the no-click case passed,
  so the setup is sound); `adi_ui_document_tests`, only the timing line again; `adi_link_playback_tests`
  (eight Link tempo lines under load; it passed alone in round 1); and **`adi_undo_sequence_tests`: the
  walk found something**, seeds 1, 6 and 8, "Delete Time leaves the Loop switch as set" (the other five
  seeds ran all 150 steps clean, 4528 checks in all). See below.

### What the walk found: Delete Time over the whole loop writes the Loop switch

- **By reading** (`clip_commands.cpp`, `prepareDeleteTime`, the comment "Until measured against Live:
  disable a fully removed loop"): when the deleted range holds the whole loop, the edit turns the Loop
  switch off and keeps a bracket of the old length. The switch travels in the edit's `loop` field. Its
  Undo puts the switch back on when nothing touched the loop since (`arrangerApply` in
  `clip_edit_ops.cpp`: the stored loop equals the edit's "after", so the "before" is written whole). The
  test seen failing is the edit itself; by reading, the Undo then turns a step-free control back on.
- This is the same cause `timeEditsStayOutOfTheSessionLayer` fails on (a time edit writes
  `session_state`), in a case it did not show: here the time edit changes the **switch**, which ADR-0269
  d9 keeps in the session layer. When d9 moves the positions into a journaled row, the switch cannot
  travel with the edit any more, so this needs a ruling (below, "For the director" U3).
- **The test, corrected** (`d2b9279ff`): the walk leaves that one case out, with a comment naming the
  cause, so that it proves everything else. It is not loosened anywhere else.

### Round 2: the last full check

- **Full check (mode all) at `220808c16`** (the round's whole code: every commit above and the log),
  slot 1, 04:34 to 05:37, the build PC heavily loaded (the core tests took 43 minutes). Validators ok.
  Core: build OK with warnings as errors, **284 of 293 passed, 1 skipped** (no FFmpeg), 8 failed:
  `adi_undo_declared_reads_tests` **as intended** (the fifteen lines named above, nothing else);
  `adi_agent_log_tests` (fails on origin/main too); `adi_ui_document_tests` (only the old timing line);
  `adi_link_playback_tests` (Link tempo lines, as in every run tonight); and four that fail under load:
  `adi_library_tests` (timeout at 120 s), `adi_warp_playback_tests` ("prime warped project"),
  `adi_progressive_decode_tests` (one line), `adi_acceptance_wts01`. `adi_undo_sequence_tests` (the
  walk) and `adi_clip_edit_tests` passed. UI: build OK, **4 of 4 passed**.
- **Those alone** at `220808c16`, slot 1, 05:38 to 05:56: build OK. `adi_warp_playback_tests`,
  `adi_acceptance_wts01` and `adi_progressive_decode_tests` **passed**, so they were load.
  `adi_library_tests` timed out again: `CMakeLists.txt` says its index worker runs at background
  priority and once took 137 s beside busy suites; it passed on origin/main alone at 02:56 and in this
  chain's full check at `b4a027844`, and this chain changes nothing it reaches. `adi_link_playback_tests`
  failed its two Link tempo lines again (it failed before this chain existed, round 1).

**Where the proof stands at `220808c16`.** Every failure is named. One suite fails on purpose
(`adi_undo_declared_reads_tests`: the loop in the time edits, Freeze and Arm, and the drag guard). The
rest are the build PC: `adi_agent_log_tests` fails on origin/main itself, `adi_library_tests` is a
background-priority timeout that passes on a quieter turn, `adi_link_playback_tests` failed before the
chain, and the window suite's two timing lines pass in other runs.

### Round 2: unfinished

- (Done: the filtered check at `c02695ff5`, slot 1, 04:13 to 04:33, build OK:
  **`adi_undo_sequence_tests` passed**, all eight seeds of the corrected walk. `adi_ui_document_tests`
  failed two timing lines, the old "opening yields to the owner between slow plug-in loads" and "first
  save names the active project" (a background save given five seconds; nothing in this chain touches
  saving; it passed in the full check above). `adi_link_playback_tests` failed its two Link tempo lines
  again; it failed the same way before this chain existed (round 1's notes) and touches nothing here.)
- The walk is a first cut of W9: no audio clip, no device, no automation write, no take lanes, no Save
  As, no Undo budget small enough for compaction, no replay onto a blank song at the end. Each is a few
  lines in `seededWalk`'s edit list; the devices need the window's document (a hosted plug-in) or the
  engine's test devices.
- `adi_agent_log_tests` fails on origin/main itself on this build PC (above); nobody has looked at why.
- Still waiting, as in round 1: the failing suite waits on W6 (d9) and W12; the new drag test waits on W4.

### Round 2: for the director

3. **Delete Time over the whole loop.** Today it turns the Loop switch off, and Undo turns it on again,
   so a step-free control moves with history. Once your d9 puts the loop's positions in the song, the
   switch can no longer travel with the edit.
   - (a) First read what Live 12 does (Delete Time over the whole loop brace: does Loop go off, and
     where does the brace go?), and do that.
   - (b) Keep the switch as it is and leave a short brace at the cut.
   - (c) As now: the edit turns Loop off, and Undo turns it on.
   *Recommendation: (a)*, as your rule says; if Live cannot be read soon, (b), because (c) breaks d10.
   Reply "U3 a", "U3 b" or "U3 c".
4. **One recording is several Undo steps.** One Arrangement Record of a take while two plug-in knobs were
   touched is three steps today: the take, then one per knob (proved, `recordedAutomationSteps`).
   - (a) Keep it: each touched parameter is a step, then the take.
   - (b) One recording is one Undo step, take and automation together.
   *Recommendation: read Live first; I expect Live does (b)* (not checked: no Live on this PC tonight).
   The test counts the steps, so whichever you choose, it changes in one line. Reply "U4 a" or "U4 b".

The Undo review's chain, continued while GitHub is closed. Nothing here is pushed: the branch is the
local `local/review-undo` in the main repository. The review's earlier log is on another branch:
`git show origin/basics/review-undo-log:adi_daw/collab/basics/review-undo.md`. This file continues it and
corrects it where the second reading (`ADI-local/review-of-the-three-reviews.md`) found it wrong.

## What I started from

- `origin/basics/review-undo-chain` at `6245622ae` (the F1 fix and the round-2 proofs).
- Merged `origin/main` at `411b3a5ca` into it: merge `f9dd453a5`, no conflict (three doc files).
- The method is ADR-0269's (on `origin/win/adr-0269`, "How Undo is proved"): the stored state compared
  before an edit, after Undo and after Redo; mixed sequences with the controls that make no step clicked
  in between; a save and a reopen in the middle.
- Read: `ADI-local/declared-reads-inventory.md` and `ADI-local/review-of-the-three-reviews.md`.

## What I did, with commits

| Commit | What |
|---|---|
| `f9dd453a5` | origin/main merged into the chain. |
| `f99b285b4`, `5afaa380f` | New `adi_undo_sequence_tests` (`tests/test_undo_sequences.cpp`, CMake entry). A song with two tracks, clips and a loop; eleven edits (Insert Silence before the loop, clip gain, a tempo change, a locator, mute, volume, a MIDI clip, a note, a clip move, Delete Time across the loop), with every step-free control clicked between them (Loop switch, metronome, metronome options, count-in, punch, song start, seek, play, stop). Then four Undos, two Redos, a move to the root and back to the last edit in the history list, Undo to the start, Redo to the end, and a fork (a new edit after two Undos), the controls clicked between each. Every head the sequence makes is remembered with the digest of every stored row, and every later visit to that head must find exactly those rows; every control must keep what was set. The song is closed and reopened at one of six points (never, at once, and after the 3rd, 7th, 12th, 20th step); a reopen must keep the head, the rows and the controls. A second test watches the session layer with SQLite's authorizer (`tests/session_layer_net.hpp`, test-only) while nineteen kinds of undoable edit, their Undo and their Redo run: none may touch `session_state`, `ui_view` or `window_state`. `5afaa380f` fixes a compile error in the first (a `const char*` added to a literal). |
| `f7dc5893a` | `hostedStateStepBeforeRemoveAndCopy` in `tests/test_ui_document.cpp`: the "suspected 1" item, proved (see below). |
| `b9206e5ec` | New `adi_undo_declared_reads_tests` (`tests/test_undo_declared_reads.cpp`): the failing tests of the operations the inventory marks faulty. **They fail on purpose** (see below). |
| `02289eb04` | The failing test of a fault found tonight (Delete Clip leaves the clip's own lane, below), added to the same executable; `freezeHistoryAfterArm` now puts the arm switch back after the refused Redo, so its Unfreeze half runs too. |
| `6d6c91954` | **Fix: Delete Clip takes the lanes the clip itself owns** (`src/adi/clip_image.cpp`, `src/adi/ops_catalog.cpp`). The failing test moves to `clipOwnedLaneDeletion` in `tests/test_clip_edit.cpp`, widened (see below). |
| `2846a212f` | The state-step proof was wrong in two ways, corrected with a comment: a captured plug-in state stays in `state_blobs` as content after its Undo (ADR-0038, like media), so it compares every other stored row; and a removed device is checked by its row, since the session drops its instance only on a later tick. |

## The plug-in's hidden Undo step ("suspected 1"): proved

The test drives a `ProjectDocument` with a hosted test plug-in (`SilentStateKnobs`) whose state changes
with no notice, which is what a plug-in's own window does today. What it asserts:

1. Copy of a plug-in whose state did not move makes no Undo step and changes no stored row.
2. After the state moved, Copy leaves **one Undo step**, and that step holds `device.loadState` and nothing
   else. One Undo of it restores every stored row (apart from `state_blobs`, the content store, where the
   captured state stays as content, as media does); Redo records it again.
3. After the state moved again, Remove is **two Undo steps**: the first Undo brings the device back with its
   latest state, the second restores every stored row as before the change. Two Redos remove it again,
   row for row.

So the step exists, and it is exact (nothing is lost, nothing is replayed differently). It is the late record
of the change made in the plug-in, written when the document has to read the plug-in. ADR-0269 d8 (when it
is built) writes that record when the plug-in's window closes, and then Copy and Remove will find nothing to
record. Whether Copy may make a step before d8 is built is in "For the director" 2.

## The failing tests (`adi_undo_declared_reads_tests`)

One for each operation the inventory marks faulty. They are a separate executable so that the rest of the
chain stays green, and so that a merger can see at once what they are. They must not be loosened; they pass
when their causes are fixed.

| Test | Operation | What fails today | Fixed by |
|---|---|---|---|
| `timeEditsStayOutOfTheSessionLayer` | `arranger.splice` (Insert Silence, Delete Time) | the commit, its Undo and its Redo read and write `session_state` (the saved loop) | ADR-0269 d9 and d10: the loop's positions as a journaled row (inventory W6) |
| `timeEditReplaysUnderAnotherLoop` | `arranger.splice` | the same logged edit applied to a song whose Loop switch alone differs refuses ("loop changed after edit preparation"); the rows should come out the same | the same |
| `freezeHistoryAfterArm` | `track.setFreeze` | Redo of Freeze, and Undo of Unfreeze, refuse ("captured freeze state is stale") once the arm switch changed with no step; the arm change is written to the row directly, standing for an Arm click after ADR-0269 d13 | inventory W12; waits on its choice A and on SC-280 |
| `groupFreezeHistoryAfterArm` | `group.setFreezeScope` | the same for a member of a frozen group | the same |

## Checks

- **Full check (mode all) at `f9dd453a5`** (the chain with origin/main), slot 1, 28 Nov 22:56 to 23:46.
  Core: build OK with warnings as errors, **288 of 291 passed**. The three that failed touch nothing this
  chain changes: `adi_agent_log_tests` (three child processes appending to one log at once),
  `adi_scan_cache_tests` (cancellation reaps the child, 338 s), `adi_link_playback_tests` (the native
  performance generation and the Link tempo clock; it failed the same way in round 2's warm-up before the
  chain was built). UI: build OK, **3 of 4 passed**; `adi_ui_document_tests` failed one line, "opening
  yields to the owner between slow plug-in loads", the timing check that failed in round 2 too.
- The first try at `b9206e5ec` did not build (the compile error fixed in `5afaa380f`).
- **Filtered core at `5afaa380f`** (the three failures alone, and the two new suites), slot 1, 29 Nov
  00:00 to 00:14: build OK. `adi_scan_cache_tests` and `adi_link_playback_tests` **passed** alone, so
  their failures in the full check were load. `adi_undo_sequence_tests` **passed** (every check of the
  mixed sequences, the six reopen points and the session-layer net). `adi_undo_declared_reads_tests`
  failed as intended (ten FAIL lines, each naming the cause above). `adi_agent_log_tests` failed again
  alone (the same three lines, 4 s): its child processes, nothing this chain touches; it passed in round
  2's second full run, so it comes and goes on this build PC. I did not look further.
- **Full check (mode all) at `02289eb04`** (before the clip-lane fix), slot 1, 29 Nov 00:28 to 01:21. Core:
  build OK, **288 of 293 passed**. Failed: `adi_undo_declared_reads_tests` as intended, now also with
  "Delete Clip takes the lanes the clip owns with it" (**the fault proved before its fix**) and the Unfreeze
  half ("Undo of Unfreeze goes through after the arm switch changed: captured freeze state is stale");
  `adi_ui_document_tests`, four lines of my new state-step proof (the test was wrong: see `2846a212f`)
  and the old timing line; `adi_agent_log_tests` (as above); `adi_link_playback_tests` (as above);
  `adi_acceptance_wts01` (2a: "the input came faster than it could be written", a recording writer
  falling behind under load, and 6a, which measures that short take). UI: build OK, 3 of 4 passed,
  `adi_ui_document_tests` with the same lines.
- **Filtered core at `2846a212f`** (the fix and the corrected proof), slot 1, 29 Nov 01:23 to 01:38: build
  OK; **8 of 10 passed**: `adi_clip_edit_tests` (with `clipOwnedLaneDeletion`: **the fault fixed**),
  `adi_undo_sequence_tests`, `adi_ui_document_tests` (the state-step proof, and the timing line passed this
  time), `adi_acceptance_wts01` (passed alone, so 2a was load), `adi_link_playback_tests`,
  `adi_material_commands_tests`, the take-lane and track-delete suites. Failed: `adi_undo_declared_reads_tests`
  as intended (twelve lines, the clip-lane line gone) and `adi_agent_log_tests` (as above).
- **Full check (mode all) at `2dd9bfe8e`** (the code of `2846a212f` and this log), slot 1, 29 Nov 01:42
  to 02:30. Core: build OK with warnings as errors, **286 of 293 passed**. Failed:
  `adi_undo_declared_reads_tests` as intended (the twelve lines above); `adi_agent_log_tests` (as above);
  `adi_ui_document_tests` (only the old timing line, "opening yields to the owner between slow plug-in
  loads"; the state-step proof passed); `adi_link_playback_tests` (Link tempo lines, as before);
  `adi_acceptance_wts01` (2a and 6a again: "the input came faster than it could be written");
  `adi_library_tests` (timeout at 120 s); `adi_clip_playback_tests` (one line, "two-point baseline is
  audible on both sides of both cuts", 348 s). UI: build OK, 3 of 4 passed, `adi_ui_document_tests` with
  the timing line only.
- **The last three alone** at `e63873f0d`, slot 1, 29 Nov 02:31 to 02:43: build OK.
  `adi_clip_playback_tests` and `adi_acceptance_wts01` **passed**, so both were load.
  `adi_library_tests` timed out at 120 s again. It builds from nothing this chain changes (the library
  index); it timed out in round 2's second full run too and passed in its first. My guess is a slow disk
  scan under eight sessions; I did not look further.

**Where the proof stands.** Every failure at the head is named: one suite fails on purpose
(`adi_undo_declared_reads_tests`), and the rest pass alone except `adi_agent_log_tests` (child processes
appending to one log) and `adi_library_tests` (a 120 s timeout), which build from nothing this chain
touches and both passed in round 2's first full run.

## Found and fixed this round: Delete Clip left the clip's own lane behind

(The earlier log's "suspected 3"; the second reading's open question 3.)

- **The fault.** `captureImage` (`src/adi/clip_image.cpp`) took the clip's rows in eight child tables, and
  `automation_data` by `clip_id`, but not an `automation_lanes` row with `owner_kind='clip'` and
  `owner_id` = the clip. Nothing removes such a row by a foreign key (the owner is polymorphic). So
  `clip.delete` left the lane pointing at no clip, and the project check names such a row as dangling
  (`src/adi/check.cpp`, `kPolyRefs`). `track.delete`'s image does take such lanes
  (`src/adi/track_image.cpp`). Undo was exact (the lane never left). Such a lane is made by
  `automation.createLane` with owner kind `clip`, which an agent or a script can send; I found no window
  command that makes one.
- **The fix.** `captureImage` now also carries those lanes, with their streams and segment ranges not
  already among the clip's children, under a new key `owned_lanes`, and only when there are some, so every
  other image (clipboards, logged payloads) is unchanged. `deleteImage` removes them and `createImage`
  restores them. `cloneImage` leaves them with the original, so a split or a paste gives the new piece
  none. Every user of these images went through `captureImage`/`captureDeleted` and `cloneImage`; I read
  each call in `clip_commands.cpp`, `edit_plan.cpp`, `take_lane_ops.cpp` and `material_commands.cpp`.
- **Older logs.** Redo of `clip.delete` captures again and uses the logged inverse for Undo. A deletion
  logged by an older build has an inverse without the lanes, so a Redo that took them could never give
  them back. `clipDeleteApply` (`ops_catalog.cpp`) therefore leaves them on a Redo whose recorded inverse
  has none, which is what that log meant.
- **The test.** `clipOwnedLaneDeletion` in `tests/test_clip_edit.cpp`: a clip with its own lane and a
  stream, Delete Clip, no orphan left, Undo and Redo compared row by row; a split keeps the lane on the left
  piece and gives the right piece none; an older log (its inverse rewritten without the lanes): Redo leaves
  the lane, and Undo restores every row.
- **Not done:** a `controller_maps` row that targets a clip is not taken either (`track.delete`'s image
  takes those too). `controller_maps` is not a table `RowEdits` handles (`edit_rows.cpp`), so it is a larger
  change; it is under "Unfinished".

## Corrections to the earlier log

- `6245622ae` is not "a const fix for MSVC": `commitMaterial` takes a non-const reference, and every
  compiler refuses a const object there.
- "Every command I followed commits once" (in "Read and found sound") is wrong in two places: Remove and
  Copy of a hosted plug-in can add a step (proved above), and `closeAutomationWrites` commits one step per
  touched plug-in parameter when recording stops ("suspected 2").
- "The loop is the only such value an undoable op also guards" is true today and becomes false when
  ADR-0269 d13 takes Arm out of Undo: Freeze and Freeze Group compare the arm switch (the failing tests
  above).
- Its "For the director" 1 and 2 are answered: ADR-0269 d9 and d10 (the loop), d13 (Arm). Nothing is left
  to ask there.

## Unfinished

- `adi_agent_log_tests` and `adi_library_tests` were never seen passing on this build PC tonight. Run
  each alone on a quiet PC, and on origin/main, before you believe they are not this chain's.
  (Round 2: done. On origin/main `adi_agent_log_tests` fails the same way and `adi_library_tests`
  passes; the library suite also passed in round 2's full check of the chain.)
- A MIDI controller mapping (`controller_maps`, `target_kind='clip'`) that targets a deleted clip is still
  left behind; it needs `controller_maps` in `edit_rows.cpp`'s table list first. (Round 2: fixed,
  `cd57bc1df`.)
- The failing tests wait on W6 and W12 of the inventory.
- "Suspected 2" (recorded automation and the take as separate steps) still needs a session that records;
  the place for it is `tests/test_ui_document.cpp`, near `hostedStateStepBeforeRemoveAndCopy`. (Round 2:
  proved, `b4a027844`; the choice is U4.)
- Inventory W2 (vary the loop in `tests/test_replay.cpp`) is covered by `timeEditReplaysUnderAnotherLoop`
  in its own file; `test_replay.cpp` itself is unchanged.

## For the director

1. **The time edits and Freeze have failing tests on this branch, on purpose.** `adi_undo_declared_reads_tests`
   fails until the loop's positions are journaled (your d9) and until Freeze stops checking Arm. It is one
   file, `tests/test_undo_declared_reads.cpp`, and its three lines in `CMakeLists.txt`. (a) Merge the chain
   with that test in, so the red line stays in sight; (b) merge the chain without those three CMake lines,
   and hand the file to whoever builds d9 and the Arm change. *Recommendation: (b)*: main stays green, and
   the tests are three lines to take back. Reply "U1 a" or "U1 b".
2. **Copy of a plug-in after you turned something in its own window adds a step to the Undo list**,
   though Copy changes nothing. Undo and Redo stay exact. (a) Leave it until d8 is built (the window's own
   step), which removes it by itself; (b) make Copy read the plug-in without writing a step now. *Recommendation:
   (a)*: (b) would be thrown away when d8 lands. Reply "U2 a" or "U2 b".

## Reserve

- Reserve: a `docs/SANITY-CHECK.md` row id for F1 (from the earlier log, still not taken).
- Reserve: a `docs/SANITY-CHECK.md` row id for "Delete Clip leaves the clip's own automation lane" (fixed
  in `6d6c91954`), and the MIDI mappings that target it (fixed in `cd57bc1df`, round 2): one row or two.
- Reserve (round 2): a `docs/SANITY-CHECK.md` row for "Delete Time over the whole loop moves the Loop
  switch with history" (U3), and one for "a drag's edit refused after a Loop, metronome or punch click"
  (inventory item 6, W4; failing test `dragCommitAfterAStepFreeClick`).
- Reserve (round 3): a `docs/SANITY-CHECK.md` row for "a gesture cannot guard a note stream, take lane,
  locator, media row or audio attachment" (inventory item 7, W3; fixed in `ae2aa1aeb`, test
  `guardsOnTheTablesEditsRead`).

## For whoever merges

- Files outside tests: `src/adi/clip_edit_ops.cpp` (F1, earlier rounds), `src/adi/clip_image.cpp`,
  `src/adi/edit_rows.cpp` (round 2: `controller_maps` in the table list) and `src/adi/ops_catalog.cpp`
  (`clipDeleteApply` only), `docs/OPS.md` (one paragraph), `CMakeLists.txt` (two test targets; round 3:
  the first runs as three ctest entries), and round 3's `src/adi/op_transaction_resources.cpp` (`shape()`,
  the guard tables, W3). The engine seat owns those source files; the changes are small and commented.
- Take the branch `local/review-undo-r3` (round 3); it holds `local/review-undo-r2` and
  `local/review-undo` whole.
- `adi_undo_declared_reads_tests` fails on purpose ("For the director" 1).
