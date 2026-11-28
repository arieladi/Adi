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

## Unfinished

- The gaps are said in the Status Bar only. "Shown" in d13 also suggests a mark on the clip at the gap;
  that needs a place in the project to keep it (a column or table) and a look: Reserve: a schema minor
  for recorded gaps on an audio clip (or its media), and the director's picture before a mark is drawn.
- A take recovered after a crash does not know its gaps (they are silence in the file, but not in
  `take.json`). Reserve nothing: it can go into the recovery plan's start note later, without a schema
  change of the project.
- A real write failure (a disk that fails before the free-space check sees it) is still `Io` and the take
  is not attachable (`keepPrefixAfterPartialDiskFailure` keeps the WAV for manual recovery). Not changed.
- Not read this round: `recording_recovery_wave.cpp` (`inspectWave`, `copyRepaired`), `stageTake` /
  `publishStagedTake` for a half-written file; punch and Count-In with a linear take (parity row 29).

## For win, when merging the chains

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
