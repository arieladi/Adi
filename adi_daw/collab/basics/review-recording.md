# Review, with proof: recording

The stream reviews recording: audio and MIDI takes, the recorder's ring and its writer, take files,
punch and loop recording, the waveform drawn while recording, and what Undo does to a take. A finding
counts only when a headless test reproduces it.

- Code: `basics/review-recording-chain` (one chain, every finding a failing test and then its fix).
- Base: origin/main (the stack `land/basics-1128c` merged into main on 28 November; main is merged
  into the chain at `58126c791`).
- Checks: the build PC's slot 10 (MSVC Debug, warnings as errors). Linux and macOS have not run this chain.

## Findings

| SC | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| SC-22 (new fault in a landed row) | `basics/review-recording-chain`: test `71ff4941b`, fix `968db0bb3` | **A take recorded from the song's start was late by the latency correction.** The correction moves a take earlier by the device's round trip. A take that began closer to the start than the correction (Record from 1.1.1) could not move that far; the whole file was put at the start, so everything in it sounded late by the part that did not fit. Now the clip starts at the song's start and hides those first frames (`engine::recordingPlacementRange`), as a punched take already did. The waveform drawn while recording shows the same range (`AudioRecordingPreview::latestPass`; the preview now carries the take's correction). A take that ended before its corrected start is refused with "the take ended before its latency-corrected start" and its recording kept. Files: `src/adi/engine/audio_recording.cpp`, `.hpp`, `src/adi/recording_commands.cpp`, `.hpp` (engine seat's and the recording commands). | `adi_ui_document_tests` (`recordWithDeviceLatency` now also runs from sample 0: the click lines up, the clip hides 192 frames, the live waveform matches the clip) and `adi_recording_commands_tests` (`latencyCompensatedPlacement`: heard audio, the placement function, the refused short take, the preview). Slot check: see "Checks" below. | see Checks |
| none (found by this review) | same chain: test `402caf8ce`, fix `379ed46fc` | **A block the device core refuses was cut out of a running take with nothing said.** `DeviceCore::process` refuses a callback with more frames than the driver granted: silence out, a counter up. Its stream clock stood still, so the recorder saw no gap and the take went on without that input. The clock now counts the refused frames; the recorder, which checks the clock, ends the take there, keeps what came before, and the Status Bar says the stream jumped. Files: `src/juce/device_core.cpp`, `.hpp`, `tests/test_device.cpp` (the pinned line "a refused callback does not advance the clock" is reversed, on purpose). | `adi_ui_document_tests` (`refusedDeviceBlockEndsTheTake`: a document behind a real `DeviceCore`, four blocks, one oversized block, four more; the take holds the first 1024 frames exactly and says it was interrupted) and `adi_device_tests`. | see Checks |
| SC-22 (loop half; SC-27's loop recording, on main since #808) | same chain: test `8af6a051d`, fix `51e58600f` | **A loop recording was never corrected for the device's round trip: every pass sounded late by it.** `ProjectDocument::startRecording` set the offset to zero with the loop on and `prepareLoopCommit` placed each pass at its captured samples. Now each pass keeps the timeline it was heard at and reads the shared file the round trip later (`engine::loopPassPlacement`): into the next pass, and the last pass ends that much earlier; a last pass shorter than the round trip lands no take (and is not counted in "N passes"). The live waveform's loop range (`AudioRecordingPreview::latestPass`) shows the same part. Keep Monitoring Latency now applies to a loop take as to a linear one (parity-recording row 15 said "open for loop recording"). A loop take recovered from a plan written before this keeps that plan's zero offset. Files: `src/adi/engine/audio_recording.cpp`, `.hpp`, `src/adi/recording_commands.cpp`, `src/adi/ui/project_document.cpp` (engine seat's, the recording commands, the document). | `adi_ui_document_tests` (`loopRecordWithDeviceLatency`: three passes with 192 samples of round trip; each take's source starts 192 later, the last is 448 of 640 frames, the first and last sample of each take are the pass that was heard; the main-lane copy and the live waveform match) and `adi_recording_commands_tests` (`loopPassPlacement` cases incl. a negative correction and a last pass shorter than it; the loop preview's ranges). Slot check: see Checks. | see Checks |
| none (found by this review; was "Suspected" 3) | same chain: test `69ca699b9`, fix `e13ce0aa8` | **A MIDI take ended when the window stalled for a few seconds.** Only the owner's timer drains `MidiInputCapture`, whose ring holds 4096 packets, and every callback slice took one span packet. At 64-frame blocks a stall of about 5.5 s (11 s at 128, 22 s at 256) filled it and the take stopped ("the MIDI recording buffer filled"), shorter than what was played. Now, while the owner is more than a quarter of the ring behind, complete slices are held back from it and the next slices grow the last held span in place; a stall costs one packet per note and per loop pass, not per block. Held slices are published as soon as the owner catches up and before any terminal state; a failure in an open slice still publishes none of it and restores a span it grew. With the owner keeping up nothing changes (the pinned packet layout of `driverMidiCapture` and its overflow case are unchanged). Files: `src/adi/engine/midi_input_capture.cpp`, `.hpp` (engine seat's). | `adi_midi_clips_tests` (`midiCaptureOutlastsAStalledOwner`: 6000 blocks of 64 frames with no drain and a note on and off; still Recording, Complete on stop, the spans cover all 384000 frames in order, both notes at their samples; `driverMidiCapture` unchanged). Slot check: see Checks. | see Checks |
| SC-447 (guard, not a finding) | same chain: `71ff4941b` | **One bounded attempt to reproduce the cut take, headless.** `takeIsWholeWhileTheOwnerWorks` runs the device callback on a thread of its own, as the program does, for 20 seconds of audio in uneven blocks, while the owner thread ticks the timer, reads the live waveform and edits other tracks (volume, mute, pan, rename, a new track, a new clip, Undo). It then compares the landed take with the input sample for sample and takes it through Undo and Redo. | Slot check: see Checks. | see Checks |

## Checks

Pending: the slot was busy with other sessions' cold builds when this was written. The next lines are
filled in as the checks finish.

- Round 2 (28 November, from 17:30 JST): slot 10 still held round 1's check of `71ff4941b` (the test
  commit), "waiting for a build place" since 15:53, and refused a new check ("BUSY").
- Test commit `71ff4941b` alone, core, filtered to the recording suites (built 18:09, done 18:19): the
  new SC-22 checks fail as they should, without the fix: in `adi_recording_commands_tests` "corrected
  song position shifts the take…", "a take that ended before its corrected start is refused…", "an
  unpunched take keeps its sample mapping…"; in `adi_ui_document_tests` "SC-22: the saved impulse…" and
  "SC-22: a take from the song's start hides…". SC-447's `takeIsWholeWhileTheOwnerWorks` passed there.
  One more failure, not this stream's: "opening yields to the owner between slow plug-in loads"
  (`adi_ui_document_tests`); slot 6 showed the same line for another branch the same afternoon, so it
  belongs to the base or the loaded build PC.
- Head `e13ce0aa8`, all (core and ui): started 18:20. Result below when it finishes.
- Base alone (`land/basics-1128c` at `16064c0a6`), core: 290 of 291 passed. `adi_link_playback_tests`
  failed there ("both tempo directions detect old history on repeated loops…"), before any change of
  this stream.

## Suspected, not proved

These were read in the code. No test reproduces them yet, so they are not findings.

1. (Was: the loop take's latency. Reproduced and fixed in round 2: see Findings.)
2. **SC-447's likely cause is outside what ADI can see today.** The recorder writes on its own thread
   and nothing in the window can stall it; the stream clock (`DeviceCore::streamTime_`) is a count of
   the frames ADI was handed, not of time. When the system skips an audio cycle (an overload), the
   driver drops that input and calls again; ADI sees an unbroken stream and the take goes on with a
   piece missing. That matches what the director saw (parts cut, the take went on). It cannot be
   reproduced headless. See "For the director".
3. (Was: a long owner stall ends a MIDI take. Reproduced and fixed in round 2: see Findings.)
4. **A recovery marker that cannot be written fails the whole take.** In the writer's loop,
   `recording_recovery::writeStart` throws on a refused folder check, and the throw is counted as a
   writer failure ("the take could not be written to disk") although the audio itself was writable.

## For the director

1. **Takes from the song's start (changed behaviour, please confirm).** With the fix a take recorded
   from 1.1.1 starts at 1.1.1 with its first frames hidden (the device's round trip, a few
   milliseconds), so it plays in time. Before, the hidden part was shown and the whole take was late
   by it. This follows from timing, and it is what a punched take already did; I could not open
   Live 12 from here to read its clip's start marker after such a take. Recommendation: keep the fix.
2. **Telling the user when the device dropped input (SC-447).** Recommendation: let ADI compare the
   driver's own time between callbacks (JUCE hands it over on macOS) and, when a cycle was skipped
   during a take, say so when the take lands: "The audio device dropped input N times during this
   take." Live keeps recording through a dropout and shows an overload light; this would be ADI's
   plain-words equivalent. It adds one Status Bar sentence, so it waits for your yes.

## For win, when merging the chains

- **The refused device block was fixed twice, differently.** This chain's `379ed46fc` makes
  `DeviceCore::process` count a refused block on the stream clock, so the recorder's own continuity
  check ends the take there. The director's-test chain's `9c9947fbf` (`basics/test-chain-2`, SC-447)
  makes `process` return `CallbackResult::Oversized` and calls a new
  `AudioInputRecorder::reportOversizedCallback`, which fails the take with `BlockSize`. Both touch
  `src/juce/device_core.cpp`, `.hpp` and `tests/test_device.cpp`, and they will collide. Both keep the
  prefix and end the take. Recommendation: keep `9c9947fbf` (its message names the cause, "a block
  larger than the size prepared") and drop `379ed46fc`; the document-level test of `402caf8ce`
  (`refusedDeviceBlockEndsTheTake`) is worth keeping on top of it, with its expected sentence changed to
  the BlockSize one (not run that way yet).

## For the next session

Round 1, 28 November 2026.

- Done and pushed: the three rows above. If "Checks" still says pending, run
  `slot.sh run 10 origin/basics/review-recording-chain all` and fill it in.
- Next, in this order: (1) "Suspected" 1, the loop take's latency: write the failing test first;
  (2) "Suspected" 3, the MIDI capture's ring under a stalled owner: a test that runs 5000 callbacks
  with no tick reproduces it, the fix is to publish one span per pass instead of one per slice;
  (3) read `recording_recovery_wave.cpp` (`inspectWave`, `copyRepaired`) and `stageTake` /
  `publishStagedTake` for a file left half written: not read this round;
  (4) punch and count-in with a linear take (parity-recording row 29 says no check that a linear take
  starts after the Count-In).
- Not read this round: `take_lane_ops.cpp`, `track_recording.cpp`, `automation_recording.cpp`,
  `recording_recovery_wave.cpp`, the MIDI loop commit.

Round 2, 28 November 2026 (a restart of the stream; worked from a local branch `rr-chain` pushed to
`basics/review-recording-chain`, because round 1's worktree still holds that branch name).

- Done and pushed: the loop take's latency (Findings, SC-22 loop half), test `8af6a051d`, fix
  `51e58600f`. Its slot check waits behind round 1's.
- Done and pushed: the MIDI capture under a stalled owner (Findings), test `69ca699b9`, fix `e13ce0aa8`.

## 30 November 2026 — Outside Review 2

Resumed from `305d23b87`. Ran the named regressions headlessly with the fixes withheld at test-only
head `eaed954e7`. The recording-command suite failed 8 of 356 checks, held-span MIDI failed 2 of 37,
the refused-block fixture failed 2 of 18, and the focused document latency fixture failed 2 of 21.
The revised clip fixture at `8341ebb96` checked the original clip's exact source extent and failed
9 of 356 recording-command checks, including that added extent assertion.
[Outside Review 2](https://github.com/arieladi/Adi/blob/gemini/log/adi_daw/collab/gemini.md)

- **F1 (SC-22), reproduced.** A fully latency-excluded track could reject a whole linear take,
  including valid sibling audio and MIDI. A zero-frame take could also get the latency error.
  The fix skips valid exclusions, lands the surviving material in the same recording step, and
  keeps the raw audio with its location reported. If all audio is excluded, valid MIDI still lands.
  A genuinely empty take gets the no-attachable-audio result. Fix `6cdc62176`.
- **F2 (SC-447), reproduced.** With another callback, the baseline reported the skipped block.
  Stop immediately after the oversized callback produced “Recorded one take.” The original
  fix notified the recorder immediately. During the merge, main's exact-gap policy already
  provided that notification, so the final regression uses it. It checks both continued
  capture and immediate Stop, 512 silent frames at take frame 1024, exact sample values
  outside that range, and a Status Bar notice that names the gap's length and position.
  Fix `8465b3b15`, final adaptation `9195a58d5`.
- **F3 (SC-22 loop half), all four reproduced.** Negative correction showed the next pass before
  the wrap and drew beyond the playhead. An empty track could shorten its existing main-lane
  clip and publish unused media. A recovered one-frame corrected tail could reject the
  preceding full pass. The extra document check proved that one audible pass was reported as
  two when an empty pass preceded it. The fixes cap preview at the playhead, limit replacement
  and media publication to audible tracks, preserve sub-tick audio in a linear take lane with
  exact source frames, and count the passes that landed. Fixes `6abe06a55`,
  `6c10d4532`, `ad23a12f8`, and `e51a233e9`.
- **F4, reproduced.** Held MIDI spans grew across callbacks while the owner was stalled.
  Notes and controller events then used the callback slice's frame origin.
  The fix derives the relative frame and timeline sample from the same span. Fix `5348932cf`.

For Part B claim 3a, the strict preview check now compares with the independently expected
source start and length. A standalone run on the old code drew the full 512 frames from zero
and passed the saved-range comparison. The strict check failed because 192 frames should be
hidden and 320 shown. The alleged signed overflow did not reproduce with Clang's signed-integer
overflow trap. The probe passed both the reported `INT64_MAX` correction with Punch-In at
sample 10 and a nearby case retaining 54 frames. The empty range returns before subtracting
source positions, and any nonempty range has a source distance bounded by the capture length.
The inherited recovery-marker fix `69c5c573d` turns a refused marker into a warning while WAV
writing continues. The merge retains that handling.

The merge brings in main `787c4ebe3` and keeps its exact device gaps, disk backlog and recovery
notes, authored fades, additive MIDI, and per-pass Undo. Final merge `9195a58d5`.
Windows MSVC Debug with warnings as errors, two build jobs, and headless tests.
Focused verification passed all 827 checks across recording commands (410), held-span MIDI (37), oversized Stop (18), document latency (23), audio recording (244), device core (60), document gaps (7), and MIDI loop recording (28). Schema, op, parity, and CI validators passed.
The full local CTest run took 2662.78 seconds for the 390 general suites. It recorded 388 passes,
one timeout (`adi_history_retention_fuzz_tests` at 1500.03 seconds), and one skip
(`adi_loudness_ffmpeg_tests`, FFmpeg absent). All 21 window suites passed, including the document
(175.08 seconds) and shell (374.82 seconds). All three acceptance suites passed serially in
482.58 seconds, including the realtime benchmark, WTS-01, and WTS-01 VST3.
The loudness suite passed all six checks in 33.13 seconds with a checksum-verified portable
FFmpeg 9.1 on its test PATH. [FFmpeg Windows build](https://www.gyan.dev/ffmpeg/builds/)
The isolated history retention fuzz executable completed all 17,114 checks with zero failures in 1637.35 seconds. The 1500-second CTest budget was exceeded in isolation too. All 393 registered suites passed across the full run and the two isolated checks. The original CTest timeout and skip stand as recorded above.

### For win

- The separate Windows checker was unavailable from this seat. The checks above use the local MSVC build.
- The claim that live block-size changes leave the take running did not hold on source review.
  `DeviceCore::changeBlockSize` re-prepares the document and `Session::prepareFormat` stops
  audio and MIDI capture when the granted size or rate changes.
- Outside the review, source reading found a disk reserve edge. The stop threshold reserves
  a full PCM ring plus a margin. Outstanding logical silence can exceed that ring, so the
  writer can owe more bytes than the reserve covers. I recommend an independent proof with
  a stalled writer and injected free-space readings before changing the reserve rule.

**PR requested** at `9195a58d5379b2584cb4ab0bbcd411398087dda1`.
