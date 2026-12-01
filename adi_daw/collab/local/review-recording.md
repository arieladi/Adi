# Recording review, local round (28 November, night)

A continuation of the recording review (`origin/basics/review-recording-log`,
`collab/basics/review-recording.md`) on a local branch, because GitHub is closed tonight.

- Branch: `local/review-recording`, made from `origin/basics/review-recording-chain` (`5580a3665`).
- `origin/main` (`411b3a5ca`) merged in at `8681358a3` with no conflict (three files of win's).
- Checks: the build PC's slot 2 (MSVC Debug, warnings as errors), through `slot.sh`. GCC, Clang and
  macOS have not run any of this.
- Read for the mission: ADR-0271 (on `origin/win/adr-0269`), `ADI-local/review-of-the-three-reviews.md`
  (findings N5, N7, N8 are in this area), `ADI-local/background-jobs-and-two-checks.md` (check (b):
  "a gap caused by a slow disk is written into the take" was not built).

## What happens to the samples when the ring overflows (proved by reading, then by tests)

Before this round: the callback refused the slice that did not fit (`prepareCapture`,
`head-tail+frames > ringFrames`) and failed the take with `Overflow`. Every later callback returned at
once; the writer drained what was already in the ring and closed the files. So the take *ended*: what
came before was kept and attachable, nothing after the overflow was recorded, and the Status Bar said
"the input came faster than it could be written, and the take was stopped". Nothing was cut out of the
middle of a take silently by this path. (The cut-out-with-nothing-said cases were the refused device
block, fixed in the chain at `379ed46fc`, and a cycle the driver skips, which ADI cannot see: see
"For the director" 2.)

## Done

| Commit | What | Proof |
|---|---|---|
| `341607fa6` | **ADR-0271 d13, a slow disk leaves a counted gap.** A slice the ring has no room for no longer ends the take: the callback logs it as a gap (file frame, length, song position; the last gap grows while the overflow lasts) and advances the take; the writer writes those frames as silence, so all later input keeps its time. A full gap log (1024; `AudioRecordingSpec::maxGaps`, 0 for the old behaviour) still stops the take with `Overflow`, keeping its prefix. `AudioRecordingResult::gaps()` lists them; when the take lands the Status Bar adds "The disk could not keep up once: 350 ms of input is silence in the take, at 0:12.4 in the song." (or "N times … in all … the first at …"). Loop takes: passes run through a gap. **Free space (d13):** `recordingSpaceNeed` = 64 MiB + a full ring (the stop reserve) and ten seconds of the take more to start. `AudioInputRecorder::start` refuses below it ("the recording drive has X MB free and a take needs at least Y MB", reaching the user as "Recording did not start: …"); the writer checks every 250 ms and below the stop reserve ends the take with the new `RecordingFailure::DiskFull`, attachable: "Kept the audio recorded before the interruption: the recording drive was nearly full, so recording stopped after 1:23.4." An unknown free space refuses nothing (d7). Files: `src/adi/engine/audio_recording.cpp`, `.hpp`, `src/adi/ui/project_document.cpp`. | `adi_audio_recording_tests`: `gapsKeepTheTakeInTime` (linear and loop; a gated real WAV writer; the file holds every sample that reached the ring at its own frame and silence for the gap; the gap's frame, length and song position; a second gap with a full log stops the take with the 80 frames before it), `freeSpaceBeforeAndDuring` (refused start leaves no folder; unknown space starts; a running take stops with DiskFull and its file holds every accepted frame). `boundedOverflow` keeps its old meaning with `maxGaps = 0` (comment in the test). |
| `847a29f04` test, `69c5c573d` fix | **N5: a recovery note that could not be written lost the whole take.** `recording_recovery::writeStart` threw inside the writer's `try`, counted as a write failure (`Io`, not attachable). Now the writer catches it and keeps it as the take's recovery warning ("This take could not be made recoverable after a crash (…)"); the audio is written in full. File: `src/adi/engine/audio_recording.cpp`. | `adi_recording_commands_tests`: `unwritableRecoveryNoteKeepsTheTake` (take.json damaged before the first block; the take lands with all 300 samples and a warning). |
| `690e265be` test, `cb04359ac` fix | **N8: a refused device block read as "a locate, a loop or a device change".** When the song stays put but the device's clock moved on, the recorder counts the skipped frames (`AudioRecordingResult::skippedInputFrames`, with Discontinuity). The Status Bar reads "the audio device skipped 11 ms of input, so the take was stopped there". Short lengths are said in milliseconds. Files: `audio_recording.cpp`, `.hpp`, `project_document.cpp`. | `adi_ui_document_tests`: `refusedDeviceBlockEndsTheTake` checks the sentence. |
| `cc56d92c9` test, `998c0ff37` fix | **N7: a stalled owner with a controller in every block still ended a MIDI take** (about 2560 blocks of 64 frames, 2.7 s). The held span now grows across the events held after it, not only when it is the last packet; the capture keeps the newest span's ring index, and a failed open slice restores the span it grew by that index. Published packets are never touched, so with the owner keeping up the packet layout is unchanged. Files: `src/adi/engine/midi_input_capture.cpp`, `.hpp`. | `adi_midi_clips_tests`: `midiControllerStreamOutlastsAStalledOwner` (3000 blocks, one CC each, no drain: still Recording; every CC at its sample, inside the span read before it; spans contiguous). With a CC in *every* block the limit is now the ring's 4096 events (about 4.4 s of 64-frame blocks). |
| `6568c9b5e` | **From the full check.** (1) The writer published the live waveform only when it wrote, at most every 50 ms, so the last input of a burst was not drawn until more came; it now also publishes, at the same interval, while idle. (2) WTS01's harness driver waits while more than a second of input is queued for the writer (new `AudioInputRecorder::queuedFrames`), as a device cannot run ahead of real time. Files: `audio_recording.cpp`, `.hpp`, `tests/acceptance/wts01_harness.hpp`. | `loopRecordWithDeviceLatency`'s SC-20 check and WTS01 2a, in the next full check. |
| `3baf5a30d` | `freeSpaceBeforeAndDuring` closes its WAV reader before discarding the take (Windows keeps an open file). | same check |

## Checks

- Merge `8681358a3` (the chain with main, none of this round's work), mode all, slot 2, 22:57 to 23:47:
  core 286 of 291 passed, 5 failed; ui 3 of 4 passed, 1 failed. The failures:
  - `adi_ui_document_tests` "SC-20: the live waveform of the loop take was published", in both runs:
    **real, in this area** (the writer did not publish its waveform while idle, so the last frames of a
    take were not shown until more input came). Fixed in `6568c9b5e`.
  - `adi_acceptance_wts01` step 2a: the take ended with "the input came faster than it could be
    written" (281344 of 384000 frames): the harness driver outran the writer on the loaded disk.
    **The test's driver was wrong** (about twenty times real time); it now waits for the writer
    (`6568c9b5e`). This is the overflow the mission names, seen live: with `341607fa6` such a take would
    now go on with a counted gap instead of ending.
  - `adi_ui_document_tests` "opening yields to the owner between slow plug-in loads": the same failure the
    earlier log saw on slots 6 and 10 for other branches; timing under load, not this stream's.
  - `adi_link_playback_tests` (four checks): failed on the base alone before this stream (earlier log).
  - `adi_scan_cache_tests` (crash/timeout strikes), `adi_agent_log_tests` (competing child writers):
    timing and process tests far from recording; to be run alone (see the next lines).
- Head `6568c9b5e` (all of this round's code), mode all, slot 2, 00:09 to 01:09 (MSVC, warnings as
  errors: both builds OK): core 285 of 291 passed, 6 failed; **ui 4 of 4 passed**. Every recording suite
  passed (`adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_midi_clips_tests`, WTS01, and
  in `adi_ui_document_tests` the SC-20 and refused-block checks). The six failures are none of this
  stream's files: `adi_agent_log_tests` (competing child writers), `adi_scan_cache_tests` (one strike
  check), `adi_link_playback_tests` (one drift check; failed on the base before this stream),
  `adi_warp_playback_tests` ("prime warped project"), `adi_library_tests` (timeout at 121 s), and
  `adi_ui_document_tests` "opening yields to the owner between slow plug-in loads" (the known one). The
  first five are being run alone (next line).
- The five alone, core with filter, slot 2, 01:10 to 01:23 (head `a48321e82`, the same code): 3 of 5
  passed (`adi_agent_log_tests`, `adi_scan_cache_tests`, `adi_warp_playback_tests`: load, as suspected).
  Still failing: `adi_link_playback_tests` (five tempo/drift checks; it failed on the base alone before
  this stream, earlier log) and `adi_library_tests`, a timeout at 122 s of its 120. `test_library.cpp`
  uses no recording code; its index worker runs at Windows background priority (CPU and I/O), which the
  CMake comment says starves beside busy suites; tonight eight sessions build on that disk. Neither is
  this stream's. Not settled: whether `adi_library_tests` passes on a quiet machine at this head (it
  passed under load at `8681358a3`).

**State:** every failure left at this head is outside recording and named above with its reason. The
recording suites and the window suites pass on MSVC. GCC, Clang and macOS have not built it.

## Round 2 (29 November, 01:25 on)

- Branch: **`local/review-recording-r2`**, made from `local/review-recording` (`f9f3524cf`). The round-1
  branch is still checked out in round 1's worktree, which this session may not touch, so round 2 commits on
  its own branch; it holds all of round 1. `origin/main` (`411b3a5ca`) is already merged in.

### Done

| Commit | What | Proof |
|---|---|---|
| `7f45375f0` | **Parity row 29 (Count-In with a linear take).** New test `linearTakeStartsAfterTheCountIn` (`tests/test_audio_recording.cpp`): a real Session, a 7-frame Count-In from the song's start, linear, Punch-Out at 33 and Punch-In at 19 or off; one 71-frame callback across all of it, and the same input in blocks 5, 5, 61 (the Count-In's end inside a callback). Nothing is accepted while the Count-In runs; the take starts at 0 (or at Punch-In), ends at Punch-Out with the transport playing on; the WAV is exactly the input from the Count-In's end (or Punch-In) to Punch-Out. Tagged `[P:recording#29]`. No code change: the engine already did this. | `adi_audio_recording_tests` in the next full check |
| `b387ebc9a` | **A recovered take still says its gaps (ADR-0271 d13, d14).** The writer notes the take's gaps in `gaps.json` beside the take (replaced as gaps appear or grow, at most every 250 ms, and once when the take ends; at most 2048 gaps). `fromInterrupted` reads it, keeps the gaps the recovered audio reaches, and the landing message names them as for a live take ("Recovered the interrupted audio recording. … The disk could not keep up once …"). The note is advisory (the silence is in the audio either way): a damaged note refuses only itself and the recovery adds "Where the disk could not keep up in this take is not known (…)". `openInactive`'s file check accepts `gaps.json`. Files: `recording_recovery_plan.cpp`, `.hpp`, `audio_recording.cpp`. | `adi_recording_commands_tests`: `recoveredTakeKeepsItsGaps` (the writer held by its free-space check while a 256-frame ring fills: one gap of 384 frames at 768; the take left on disk as a crash leaves it; recovery Ready with the same gap and the audio before, after and silence in it; a damaged note: still Ready, no gaps, the warning) |
| `74ebf1b8d` | **R3's GCC risk** (second reading of the reviews): the loop commit's heard extent as plain values instead of dereferenced optionals filled in a loop (`-Wmaybe-uninitialized` under `-Werror`). Same values. File: `recording_commands.cpp`. | the loop-take tests in `adi_recording_commands_tests` |
| `a1a8d2e37` | **SC-447, the cut take: a dropped driver cycle is said.** ADI cannot see a cycle the driver drops (its stream clock counts only frames handed over). The document now reads the device's dropout count when a take starts and when it lands (`ProjectDocument::deviceDropoutCount`); when it rose, the landed take adds "The audio device reported 2 dropouts while recording, so parts of the take may be missing." (singular for one). The app gives it `AudioDeviceManager::getXRunCount()` (the driver's under- and overruns plus callbacks that overran their time). A device that cannot count (-1), a MIDI-only take and a cancelled take add nothing. It reports; it does not move audio in time (see "For the director" 4). Files: `project_document.cpp`, `.hpp`, `src/juce/ui_main.cpp` (one line, the window lane's file). | `adi_ui_document_tests`: `dropoutsWhileRecordingAreSaid` (2, 1, none, uncounted) |

### Checks (round 2)

- `adi_library_tests` alone at `f9f3524cf` (01:26) and at the base `8681358a3` (01:38): timeout at 120 s
  both times (see below).
- Head `b387ebc9a` (the Count-In test and the gaps note; not yet `74ebf1b8d`, `a1a8d2e37`), mode all,
  slot 2, 01:47 to 02:44, both builds OK (MSVC, warnings as errors): **core 287 of 291 passed**, 4 failed:
  `adi_library_tests` (timeout, the base too), `adi_warp_playback_tests` ("prime warped project", passed
  alone in round 1), `adi_agent_log_tests` (competing child writers, passed alone in round 1),
  `adi_link_playback_tests` (fails on the base). **ui 4 of 4 passed.** Every recording suite passed,
  `linearTakeStartsAfterTheCountIn` and `recoveredTakeKeepsItsGaps` included, and this time
  `adi_ui_document_tests` passed whole.
- **Head `463bfae3a` (all of round 2's code), mode all, slot 2, 02:45 to 03:41, both builds OK** (so the
  app with `ui_main.cpp`'s line builds): **core 288 of 291 passed**, 3 failed; **ui 4 of 4 passed**. Every
  recording suite passed; `dropoutsWhileRecordingAreSaid` printed its four sentences as meant. The three:
  `adi_agent_log_tests` (competing child writers; it failed on the base `8681358a3` in round 1 too),
  `adi_library_tests` (timeout; the base too, above), `adi_ui_document_tests` "opening yields to the owner
  between slow plug-in loads" (the known load check, seen on other slots for other branches). Link and warp
  passed this time.
- The two alone, core with filter, 03:41 to 04:09 (same head): both failed again, under the same load
  (eight sessions): `adi_agent_log_tests` the same three process checks; `adi_ui_document_tests` this time
  a different check, "a new Freeze publishes its cache and configured tail in one step" (641 s against
  451 s in the full run), and not the plug-in one. A check that moves from run to run is load. Neither
  touches recording code. To settle on a quiet machine: both suites alone at this head.

### Read and found right (no change)

- **A half-written file.** `stageTake` takes only an attachable take (finalized: the whole write loop and
  every close succeeded) and checks the staged copy's hash and its frames against the take before
  attaching. A take whose writer failed (`Io`) is not attachable; its WAV stays in the take folder with a
  header that was never patched. That folder is what crash recovery reads: `inspectWave` takes the frames
  from the file's length (a partial last frame dropped, `trailingBytes`), refuses any header the recorder
  did not write, and `copyRepaired` writes a corrected RIFF/RF64 header onto a private copy, flushes it,
  re-reads it with the strict WAV reader and checks the original did not change meanwhile. The original is
  never written. `publishStagedTake` publishes with atomic renames only and rolls back what it published.
- **The adi_library_tests timeout** (round 1's open question): at the head (`f9f3524cf`) alone, 01:26,
  timeout at 120 s; at the base `8681358a3` (none of this stream's code) alone, 01:38, **timeout at 120 s
  too**. So it is the build PC's load tonight (its index worker runs at background priority), not this
  stream.

## Round 3 (29 November, 04:10 on)

- Branch: **`local/review-recording-r3`**, made from `local/review-recording-r2` (`e9cb5d05a`). Both earlier
  branches are still checked out in their rounds' worktrees, so round 3 commits on its own branch; it holds
  rounds 1 and 2. Nothing new on `origin/main` (still `411b3a5ca`, merged in round 1).
- The build PC was not quiet this round either (eight sessions); "alone" below means a filtered run.

### Done (round 3)

| Commit | What | Proof |
|---|---|---|
| `d953e51e5`, `dc9cddc3f` | **A recovered take's landing sentence with its gap, end to end** (round 2's "next" 2). New test `recoveredTakeSaysItsGaps` (`tests/test_ui_document.cpp`): a project made by the document, its track armed; the engine's recorder records on it with its free-space check holding the writer (a slow disk), so a 256-frame ring fills and three blocks become one gap of 384 frames; the take is left on disk unplaced, as a crash leaves it; the reopened document's `startTakeRecovery` lands it. The message starts "Recovered the interrupted audio recording." and says "The disk could not keep up once: 8 ms of input is silence in the take, at 0:12.0 in the song."; the placed file holds the input at its time and silence in the gap. No code change: the two halves proved in round 2 join as read. (`dc9cddc3f`: the first run refused the start because the track was not armed; the test now arms it.) | `adi_ui_document_tests` alone at `dc9cddc3f`: the new test passed and printed the sentence above |

### Checks (round 3)

- The three load suspects alone (core, filter), head `e9cb5d05a` (round 2's), 04:11 to 04:33:
  **`adi_library_tests` passed** (it timed out at this head and at the base in round 2: load, settled).
  `adi_agent_log_tests` failed again, the same three checks of its child writers ("all three child
  writers append successfully", "competing processes lose no entries", "every appended entry has a
  distinct chronological position"), in 5 s. It has failed on every run tonight, the base `8681358a3`
  included (round 1), so it is not load and not this stream: three child processes appending to one
  SQLite log (`tests/test_agent_log.cpp`, `testConcurrentProcesses`) on this build PC. Left to its own
  stream (see "For win"). `adi_ui_document_tests` failed only "opening yields to the owner between slow
  plug-in loads" (the known load check).
- `adi_ui_document_tests` alone at `d953e51e5`: the new test refused its own start ("Recording target must
  be an armed audio or MIDI track"): the test's fault, fixed in `dc9cddc3f`.
- `adi_ui_document_tests` alone at `dc9cddc3f`, 04:50 to 05:08: the new test passed. Two failures, both
  timing checks under load and far from recording: "opening yields to the owner between slow plug-in
  loads" (the known one) and "first save names the active project" (a 5 s deadline for a first save that
  copies media; the document's error is empty, so the deadline ran out, nothing refused; it passed in
  every earlier run of this suite tonight).
- **Head `629fb532d` (all of round 3), mode all, slot 2, 05:21 to 06:06, validators clean, both builds OK**
  (MSVC, warnings as errors): **core 287 of 291 passed**, 4 failed; **ui 4 of 4 passed**. Every recording
  suite passed, `recoveredTakeSaysItsGaps` included. The four, all known and none in recording code:
  `adi_agent_log_tests` (the child writers, as on every run tonight), `adi_library_tests` (timeout at
  120.7 s; passed alone at 04:33, so load), `adi_link_playback_tests` (two tempo-history fixture checks;
  failed on the base before this stream), `adi_ui_document_tests` "opening yields to the owner between
  slow plug-in loads" (the known load check; "first save" passed this time).

**State after round 3:** the same as after round 2, plus the end-to-end test. Every failure left is
outside recording and named above. GCC, Clang and macOS have not built any of this stream.

## Unfinished

- The gaps are said in the Status Bar only. "Shown" in d13 also suggests a mark on the clip at the gap;
  that needs a place in the project to keep it (a column or table) and a look: Reserve: a schema minor
  for recorded gaps on an audio clip (or its media), and the director's picture before a mark is drawn.
- ~~A take recovered after a crash does not know its gaps~~: done in round 2 (`b387ebc9a`), in a note of
  its own (`gaps.json`, its own "schema": 1), not in `start.json`, which is immutable once written. It is a
  private file of the take folder, not the project's schema, so nothing was reserved.
- A real write failure (a disk that fails before the free-space check sees it) is still `Io` and the take
  is not attachable (`keepPrefixAfterPartialDiskFailure` keeps the WAV for manual recovery). Not changed.
- ~~Not read: `recording_recovery_wave.cpp`, `stageTake` / `publishStagedTake`; parity row 29~~: read and
  tested in round 2 (above).
- Parity row 29's cell (the window lane's sheet, `collab/window/parity-recording.md`) still says "no check
  that a linear take starts after the Count-In". There is one now (`[P:recording#29]`). The row stays
  "partial" for DF-E6 (b); the window lane may drop that clause. Not edited here: not this stream's file.
- Background jobs (`ADI-local/background-jobs-and-two-checks.md`, points 1 and 3): Record can start during
  an export and an export during a take. That is the export/background-jobs stream's (its gate is one flag
  in the document); not built here.

## Next round starts with

1. ~~Quiet-PC runs of the three suites~~ and ~~the recovered take's sentence end to end~~: done in round 3
   (above). `adi_library_tests` is settled (load). `adi_agent_log_tests` fails everywhere tonight and
   is not this stream's.
2. The recording review's present steps are done. What is left waits on the director (points 3 and 4
   below) or on the window lane (parity row 29's cell, the mark on the clip). A new round has nothing to
   start with unless one of those moves; if it does, begin from the round-3 full check's result below.

## For win, when merging the chains

- Round 3's commits are on **`local/review-recording-r3`** (it contains `-r2` and `local/review-recording`).
  Merge that branch, not the earlier ones.
- `adi_agent_log_tests` (three child processes writing one log) failed on every run on the build PC
  tonight, this stream's base included: worth a look by whoever owns the agent log; not a recording matter.

- The earlier log advised keeping `9c9947fbf` (`basics/test-chain-2`) and dropping this chain's
  `379ed46fc`. The second reading (`ADI-local/review-of-the-three-reviews.md`, N2) shows that breaks
  `refusedDeviceBlockEndsTheTake` and lets a MIDI take run on across the gap. **Keep both.** With both,
  a refused block fails the audio take as `BlockSize` first (its sentence names the cause), the clock
  still moves, so MIDI capture and the input history see the gap; then `refusedDeviceBlockEndsTheTake`'s
  expected sentence must follow `BlockSize`'s, and `cb04359ac`'s skipped-input sentence is what a
  stream jump says when the device did not refuse the block itself.

## For the director

1. **A slow disk no longer ends a take (ADR-0271 d13, built as read).** The take goes on; the part the
   disk could not take is silence in it, and the Status Bar says how long and where. After 1024 separate
   gaps the take stops as before. Recommendation: keep.
2. **Free space.** A take does not start with less than 64 MB plus two seconds of input plus ten seconds
   of the take free on the recording drive (about 70 MB for a stereo take at 48 kHz), and stops cleanly,
   keeping everything, when the free space falls below 64 MB plus two seconds. Live has no such check
   that I know of; this is the d13 addition. Recommendation: keep these numbers; say if you want a
   larger start margin.
3. **A mark on the clip where a gap is** needs a picture from you first and a place in the project file
   (Reserve above). Recommendation: a thin hatched band on the clip's waveform at each gap, as a later
   row.
4. **A cycle the driver drops (your cut take, SC-447)** is now *said* when the take lands ("The audio
   device reported 2 dropouts while recording, so parts of the take may be missing."), from the driver's
   own count. ADI still cannot say *where* or *how long*, and the later audio is early by what was lost.
   The next step would be to read the driver's clock each callback and, at a jump, write the lost length as
   silence (as for a slow disk), so later audio keeps its time. Its risk: a jittery driver clock (WASAPI)
   would insert silence where nothing was lost. Recommendation: keep the sentence now; measure the driver
   clock on your devices before building the silence (a measurement round, not a ruling).
5. (Round 1's line "a cycle the driver skips, which ADI cannot see: see 'For the director' 2" meant this
   point, 4.)
