# A second reading of the three reviews of 28 November: recording, Undo, saving

## Summary (for the director)

1. Of the ten things the three reviews changed, seven are right, two are right with a flaw that matters, and one is wrong as committed.
2. **The wrong one:** the saving review's last fix (backups after the clock goes back) does not build. It reads a private part of the save code, and every compiler refuses that. Its logic is right. The fix is one line. Until then, the saving chain's head cannot be checked.
3. **Not one of the recording review's four fixes has a recorded passing run.** Their tests were never run with the fixes in. The last commit came after the last check started. All four read as right, but none is proved yet.
4. **Two of your open questions are already answered.** The recording review asks about takes from the song's start. You ruled that on 25 November (ADR-0255 d6(a)). The Undo review asks about the loop and about Arm. You ruled both on 28 November (ADR-0269 d9, d10, d13).
5. **The recording review's merge advice is wrong.** It says to keep the other chain's fix for a refused device block and drop its own. That would break the review's own test, and a MIDI take would carry on across the gap. Keep both. They fit together.
6. **New faults, proved by reading:** a timed backup is made after a mere click or Play, so after 100 minutes the ten kept copies can all be the same song. The first save cannot keep the name "Untitled". A recording's recovery note that fails to write loses the whole take. Freeze checks the Arm button, which will block Redo once Arm leaves Undo.
7. Your choices are at the end: five letters, each with my recommendation.

---

## How I worked, and what I could not do

- Branches I read: `origin/basics/review-recording-log` and `-chain`; `origin/basics/review-undo-log` and `-chain`; `origin/basics/review-saving-log` and `-chain`; `origin/basics/test-chain-2` (for the second fix of the refused block); `origin/main` (ADR-0001 to ADR-0266); `origin/win/adr-0269` (ADR-0267 to ADR-0271). Unless a line says otherwise, its file path and line number belong to the chain under discussion.
- All three chains branch from `629a48341`. `git log origin/main..<chain> --no-merges` gives 9 commits for recording, 10 for Undo and 5 for saving. I read every diff.
- Nothing was built or run, since this machine has no compiler. "Fails without the fix" below is a slot run when the log records one. Otherwise it is my reasoning from the code, and I label it.
- `git merge-tree` (the legacy form, which writes nothing) shows that the three chains merge with each other and with today's `origin/main` (`411b3a5ca`) with no textual conflict. The recording chain conflicts with `origin/basics/test-chain-2` in two places, in `src/juce/device_core.cpp` and `.hpp`, as its log said it would.
- Labels: **read** means I read it in the code. **inference** means I reasoned it and did not see it.

---

## 1. Table of findings and verdicts

| # | Review | Finding (commits) | Fault real? | Fix right, or hides the symptom? | Test fails without the fix? | Breaks something? | GCC / Clang / MSVC with warnings as errors | Verdict |
|---|---|---|---|---|---|---|---|---|
| R1 | recording | SC-22: a take from the song's start landed late (`71ff4941b`, `968db0bb3`) | yes (read) | right. It is what ADR-0255 d6(a) already rules: "every recorded sample is kept, the placed start is clamped to zero, and the earlier part is a left handle" | yes, slot run (log, "Checks") | nothing seen | no problem seen | **right** (never run with the fix) |
| R2 | recording | a refused device block cut out of a take with nothing said (`402caf8ce`, `379ed46fc`) | yes (read) | right, and it reaches further than `9c9947fbf`: MIDI capture and the input history see the gap too | yes (inference, reasoned in 2.2) | the message names the wrong cause; the review's merge advice breaks its own test | no problem seen | **right with a flaw** |
| R3 | recording | SC-22, loop half: every loop pass was late by the round trip (`8af6a051d`, `51e58600f`, `5580a3665`) | yes (read) | right | yes (inference) | Keep Monitoring Latency now also applies to loop takes, a change nobody asked for | one GCC risk (inference) | **right with a flaw** |
| R4 | recording | a MIDI take ended when the window stalled (`69ca699b9`, `e13ce0aa8`) | yes (read) | right where it reaches, but it helps only blocks that carry no MIDI event; a stream of controllers still fills the ring | yes (inference) | nothing seen | no problem seen | **right with a flaw** |
| R5 | recording | SC-447 guard, `takeIsWholeWhileTheOwnerWorks` (`71ff4941b`) | not a finding | proves less than its name says (3.1) | it passes either way, as a guard does | no | no problem seen | **right** as a guard |
| U1 | Undo | F1: Undo refused for good after the Loop switch (`d04dc807f`, `c590fab36`, `c6129be8e`) | yes (read; slot run) | right for today. ADR-0269 d9 and d10 rule a different structure, so it is a stopgap | yes, slot run | nothing seen | no problem seen | **right** (a stopgap; see 2.5) |
| U2 | Undo | proofs only: SC-11, SC-186, SC-252 (two), SC-158, SC-178, SC-35, Reverse, the Warp stretch, Capture MIDI (`5b142700a` to `6245622ae`) | no fault was claimed | n/a | n/a | no | `6245622ae` fixed a compile error that every compiler gives, not only MSVC, as its log says | **right** |
| S1 | saving | a write-protected project could not be opened, "sql error" (`6b4ec213c`, `da8dfc619`) | yes (read; slot run) | right | yes, slot run | nothing seen | no problem seen | **right** (the window half was never recorded passing) |
| S2 | saving | Save As and the first save failed if the window was used while the copy ran (`6b4ec213c`, `e0fb0f7d6`) | yes (read; slot run) | eases the symptom. The cause is that a click or Play counts as a change, and that cause is left as it was | yes, slot run | a cancelled repeat says "A copy was saved" when that copy may lack its media | no problem seen | **right with a flaw** |
| S3 | saving | a clock set back sent the newest backup to the Recycle Bin (`0cbf0d5ae`, `ff10e56e1`) | yes (read) | the logic is right | yes (inference) | n/a | **does not compile on any of the three** | **wrong as committed** |

---

## 2. Each finding in detail

### 2.1 R1: a take from the song's start (SC-22). Right.

- **The fault (read).** Before the fix, `recordingPlacementRange` (`src/adi/engine/audio_recording.cpp`) kept the original sample mapping only for a punched take. An unpunched take whose correction reached before zero got `start = *placed = 0`, so the whole file sat at zero and every sample in it was late by `offset - startSample`.
- **The fix (read, `audio_recording.cpp:53`).** `start = offsetSamples > startSample ? startSample - offsetSamples : *placed` now holds for every take. `keptStart = max(start, 0, punch.in)` hides the frames before zero. The live waveform (`latestPass`, `audio_recording.cpp:89-97`) uses the same function and the preview's new `placementOffsetSamples`, so the waveform drawn while recording is the clip that will land. `recording_commands.cpp:1023-1035` refuses a take whose frames all fall before zero, with "the take ended before its latency-corrected start", and keeps its recording.
- **It matches a ruling.** ADR-0255 d6(a) (origin/main, DECISIONS.md line 20162) already rules this behaviour (MX-09). The recording log's "For the director" 1 asks for a ruling that exists.
- **The test fails without the fix.** The slot run of the test commit `71ff4941b` alone failed the five SC-22 lines named in the log. Reasoned as well: with `startSample` 0 the old code gives `src_start_frames` 0, and the test expects 192.
- **Side effects (read).** Recovered linear takes go through `prepareLinear` too, so they now hide the same frames. That is correct. Mixed audio and MIDI takes are not touched.
- **Compilers.** No problem seen.
- **Flaw.** No run of the chain with this fix in it is recorded.

### 2.2 R2: a refused device block. Right, with two flaws.

- **The fault (read, `src/juce/device_core.cpp:126-135`).** A callback with more frames than were granted was answered with silence and a counter, and the stream clock did not move. The recorder checks continuity by stream clock (`audio_recording.cpp:434-435`), so it saw no gap.
- **The fix (read).** `streamTime_ += frames` before the early return. That is truthful: those frames did pass in real time. Three things now see the gap: the audio recorder (Discontinuity), MIDI capture (`midi_input_capture.cpp:118`) and the input history (`live_midi_input.cpp:262`). The pinned line in `tests/test_device.cpp` is reversed on purpose.
- **The test fails without the fix (inference).** The test checks `driver.streamTime() == kept + 2 * granted`. Without the fix the clock stays at 1024, the take lands 2048 frames with no word of an interruption, and three checks fail.
- **Flaw 1: the merge advice is wrong (read).** The log says: keep `9c9947fbf` (on `basics/test-chain-2`, not in main), drop `379ed46fc`, and keep the test `402caf8ce` with the expected sentence changed. But `9c9947fbf` reports the refusal only through `DeviceBridge::audioDeviceIOCallbackWithContext`, which calls a hook that `ui_main.cpp` installs (`9c9947fbf`, `device_bridge.hpp`). The test drives `DeviceCore::process` directly, so nothing would report and the clock would not move. The take would go on, and the test would fail at the clock check and at the frame count, not only at the sentence. Under `9c9947fbf` alone, a MIDI take would also carry on across the gap. **Keep both:** the conflict resolves as `streamTime_ += frames; return CallbackResult::Oversized;`. The app path then fails the audio take with `BlockSize` and its plain message, and everything else still sees the gap. `9c9947fbf`'s own test (`oversizedDeviceBlockEndsTake`, `tests/test_audio_recording.cpp`) still passes: the recorder fails with BlockSize before the clock matters.
- **Flaw 2: the message (read).** Through the document path, the user reads the Discontinuity sentence: "the audio stream jumped while recording (a locate, a loop or a device change)" (`project_document.cpp:3765`). It names none of the real causes. Combining with `9c9947fbf` fixes this in the app.
- **Compilers.** No problem seen. `streamTime()` returns `std::int64_t` (`device_core.hpp:122`), so there is no sign mismatch in the test.

### 2.3 R3: the loop half of SC-22. Right, with flaws.

- **The fault (read).** `ProjectDocument::startRecording` set `spec.placementOffsetSamples = spec.loop ? 0 : deviceLatencySamples` (before the fix). `prepareLoopCommit` placed each pass at its captured samples.
- **The fix (read).** `loopPassPlacement` (`audio_recording.cpp:66-87`) keeps the pass's timeline and reads the shared file `offset` frames later, cut to what the file holds. I checked the arithmetic of the four unit cases in `tests/test_recording_commands.cpp` by hand, including the negative correction and the last pass shorter than the correction, and they hold. `prepareLoopCommit` (`recording_commands.cpp:1236`, the new loop at 1302-1350) skips a pass that no track heard, and throws at 1365 when none was heard. `landTake` (`project_document.cpp:3996`, `4065`) counts only the heard passes. The preview (`latestPass`, `audio_recording.cpp:98-127`) computes the heard frames as `frames - offset`; I walked the test's numbers (230 frames, offset 20, loop 40-140) to `{40, 220, 10}`. `5580a3665` guards an overflow of `frames - offset` for a negative offset.
- **The test fails without the fix (inference).** With offset 0 each lane clip starts at `pass * loopFrames`, and the test expects `+ 192`.
- **Flaw 1: a behaviour change nobody asked for (read, `project_document.cpp:3612`).** `keep = track->recording.keepMonitoringLatency && monitor != Off` no longer excludes loops. The log says parity row 15 had it "open for loop recording". It is probably Live's behaviour, but nobody read it in Live. That is an open question, not a director's choice.
- **Flaw 2: never run.** The head check began at 18:20 on `e13ce0aa8`. `5580a3665` (18:31) was never in any check, and the result of the 18:20 run is not in the log.
- **Compilers (inference).** `std::optional<std::int64_t> earliest, latest` are dereferenced in a loop (`recording_commands.cpp`, around 1311-1313). GCC at `-O2 -Werror` sometimes reports `-Wmaybe-uninitialized` on this shape. The code is correct. If GCC complains, the cure is two plain `int64` values and a `bool`.

### 2.4 R4: MIDI under a stalled owner. Right where it reaches.

- **The fault (read).** The ring holds 4096 packets (`midi_input_capture.hpp`). Each callback slice took at least one span packet, and only the owner's timer drains the ring.
- **The fix (read, `midi_input_capture.cpp`).** Slices stay unpublished while `published - limitRead_ >= holdThreshold` (1024, `midi_input_capture.hpp:68`, used at `.cpp:204-206`). A held span grows in place (`.cpp:164-176`) only when the last packet is a held span of the same epoch and pass, and contiguous in stream and timeline. `finish` (`.cpp:56-67`) publishes the complete held slices and restores a span grown by the open slice.
  - I checked the memory safety: the audio thread only touches indices at or above `written_`, which the owner never reads.
  - With the owner keeping up, every slice is published at its end, so the merge can only join spans inside one slice, which are contiguous anyway.
  - The pinned overflow case (`tests/test_midi_clips.cpp:885-891`) still overflows: a loop of 1 frame changes `pass_` every frame, so nothing merges, and the count stays 4095.
- **The test fails without the fix (inference).** 6000 slices with no drain need more than 4096 packets, so the state is Overflow, not Recording.
- **Flaw (read, then reasoned).** A span grows only if the last packet is a span. When any MIDI event arrives in a block (a mod wheel, aftertouch, pitch bend), that block appends an event and a new span: two packets, with nothing merged. With one controller message per 64-frame block and the owner stalled, the ring fills after about 1024/2 + 3072/2 ≈ 2048 blocks, about 2.7 s at 48 kHz. That is about half the stall the fix was written for. Notes alone are fine.
- **Compilers.** No problem seen.

### 2.5 U1: F1, the Loop switch after a time edit. Right for today, and a stopgap.

- **The fault (read).** `arrangerApply` refused when the stored `transport.loop` was not the captured "before". `transport.setLoop` writes that row with no Undo step (`ops_catalog.cpp`, `transportSetting`).
- **The fix (read, `clip_edit_ops.cpp:271-307`).**
  - A replay (Undo, Redo, a move in the history list) no longer refuses.
  - `replayedLoop` takes the edit's brace and keeps the present switch when the brace still stands where the edit left it, and otherwise leaves the loop alone.
  - `arrangerInverse` swaps before and after, so "where the edit left it" is right in both directions.
  - A new edit is still refused.
- **The test fails without the fix.** Slot run: eight FAIL lines. The loop is checked by `loopIs`, apart from the digest. That matters, because `digestProject` leaves `session_state` out (`digest.cpp:26`).
- **The stopgap.** ADR-0269 d9 (`origin/win/adr-0269`, DECISIONS.md, the entry that starts at line 21243) makes the loop's positions undoable and keeps its switch outside Undo. d10 says no undoable operation may read a value outside the journal, "and a test fails when an operation reads something it did not state". When d9 is built:
  - the "a brace placed since stays" branch has nothing left to protect, since a brace drag becomes its own step;
  - the switch must be stored apart from the positions;
  - the guard that refuses a new edit when only the switch moved (the last check in `loopSetAfterTimeEdit`) reads a value outside the journal and must go.

  The Undo log's "For the director" 1 ("F1 keep" or "F1 loop is an Undo step") is answered by ADR-0269 d9 and d10.
- **Compilers.** `replayedLoop` sits in the file's anonymous namespace, so `-Wmissing-declarations` cannot fire. `c6129be8e` added the headers. No problem seen.

### 2.6 U2: the proofs. Right.

- I read every new test.
- Each one compares the digest before, after one Undo and after one Redo, and most of them check that the history head is back where it was.
- They prove project rows only. Files on disk and `session_state` / `ui_view` / `window_state` are outside the digest by design (`digest.cpp:26`).
- "Delete Fragmentary Bar Time" is proved through `prepareDeleteTime(4q, 6q)`. That is exactly what the window calls (`src/juce/ui_arrangement.cpp:687-690`), so the proof stands.
- `6245622ae` is called "a const fix for MSVC". `commitMaterial` takes a non-const reference, so binding a `const` object fails on all three compilers. That is harmless; the log simply misnames it.

### 2.7 S1: a write-protected project. Right.

- **The fault (read).** `Store::openWithLease` opened the file read-write. SQLite falls back to read-only, and the WAL step then failed the open.
- **The fix (read, `src/adi/store.cpp:670-676`).** `sqlite3_db_readonly(..., "main") == 1` makes the open read-only, and an exclusive open refuses. `project_document.cpp:737-742` adds the sentence the user sees.
  - The other `Store::open(path, err, false)` callers I found (`project_document.cpp:1674`, `2756`, `2849`) either check `readOnly()` or only read.
  - `<sqlite3.h>` is already used across `src/adi`.
- **The test fails without the fix.** Slot run, step 2. The core test skips when the user may write a protected file (root), and it restores the write bit.
- **Small flaws.**
  - A read-only project in a synced folder shows two sentences, the synced-folder one (`project_document.cpp:353`) and the new one.
  - The window suites with the fix are not recorded as passing: at 16:57 they "were still running".

### 2.8 S2: saving while the window is used. Eases the symptom.

- **The fault (read; slot run).** `switchToCopy` refuses when the write stamp moved. The stamp is `sqlite3_total_changes64` plus `PRAGMA data_version` (`gesture_session.cpp:421-431`), so a selection click counts as a change.
- **The fix (read).**
  - On that one refusal, `takeStaleCopy` (`project_files.cpp:691-706`) removes the media a first save published.
  - `advanceSave` then copies again over exactly the stale file (`project_document.cpp:1024-1037`, `startCopy` at 937), at most twice more.
- **Why it only eases the symptom.** A user who keeps clicking through a long copy uses up the two repeats, and the save then fails as before. The cause is that ambient writes (selection, transport) count as project changes. That cause also produces the new fault N3 below. An engineering fix, needing no ruling, is to compare the journal head and op count, as `DailyHistorySnapshots` does, and not the raw change counter. A copy that differs only in selection can then be adopted.
- **Flaw (read, partly inference).** When a repeated copy is cancelled, the warning says "A copy was saved. The original project remains active." (`project_document.cpp:993`). For a first save, `takeStaleCopy` has already removed that copy's published media. If the cancelled repeat leaves the stale file in place, which I infer and did not trace through `writeFileCopy`, the user is told a copy exists that will open with its samples missing. The saving log lists this as suspected.
- **Note (read).** Each repeat calls `capturePluginState()` again, and that can commit `device.loadState` steps (`project_document.cpp:1314-1356`, `captured.journalOps`). A save can therefore add Undo steps. ADR-0269 d8 now places that step when a plug-in's window closes.
- **Compilers.** No problem seen. The `?:` between two string literals of different lengths decays to `const char*`.

### 2.9 S3: backups after the clock goes back. Wrong as committed.

- **The fault (read).** `expiredBackups` dropped the first ten by stored time, so a backup stamped before the others was binned the moment it was written.
- **The logic of the fix (read, `project_files.cpp:1090-1106`)** is right. The stamp just written counts as one of the ten and is never offered. It agrees with ADR-0266 d2 ("the newest ten are kept"). The limit the log names is real: while the clock stays behind, the backup written just before is binned next.
- **It does not compile (read).** `backup::write` reads `job.file.data_` (`project_files.cpp:1110-1111`). `data_` is a private member of `StoreFileSave` (`src/adi/store.hpp:125-127`), whose only friends are `Store`, `backup::prepare` and `backup::recover` (`store.hpp:128-130`). `backup::write` is a free function and not a friend. GCC, Clang and MSVC all refuse it ("is private within this context", "is a private member of", C2248). The log's step 1, started at 20:11 on `ff10e56e1`, will fail to build.
- **The smallest cure.** In `backup::prepare`, which is a friend, also store `utcMicros` in a new public field of `backup::Job`, say `std::optional<std::int64_t> writtenUtc`, and read that field in `write`.
- **The test fails without the fix (inference).** Without the fix, `expired` holds the backup just written, so both checks fail. This is the run the log owes on `origin/basics/review-saving-proof3`.

---

## 3. The three "sound" items I trust least, per review, and my attempt to break each

### 3.1 Recording

The recording log has no "found sound" list, so I took three claims it relies on.

1. **"`takeIsWholeWhileTheOwnerWorks` passed", offered as evidence that the window cannot cut a take.** It holds, but it cannot fail in the way SC-447 failed. The device thread waits for the writer to keep up ("never past the writer"), so it runs with no deadline and the ring cannot overflow. It never uses `DeviceCore`, so a late callback, the only path to a silent gap, cannot occur. It proves that edits on the owner thread do not corrupt a take. It does not prove that the window cannot cause a dropout. The log's "Suspected" 2 says much the same.
2. **"With the owner keeping up nothing changes" (R4).** I could not break it. See 2.4.
3. **"Both [fixes of the refused block] keep the prefix and end the take."** True for audio. False for MIDI and the input history under `9c9947fbf` alone, where the clock does not move, so MIDI capture joins across the gap. I did not trace when a MIDI port's messages held during the refused block are stamped.

### 3.2 Undo

1. **"The loop is the only such value an undoable op also guards."** True today: every write of `record_armed` goes through an op (read: the only raw `SET record_armed` are inside `freeze_state.cpp:179` and `freeze_groups.cpp:191`). It becomes false when ADR-0269 d13 takes Arm out of Undo. Freeze's apply compares the whole state, including `armed` (`freeze_state.cpp:51`, refusal at `:171`), and Freeze Group checks each member's arm (`freeze_groups.cpp:189-190`). Then: Freeze an armed track, Undo (arm comes back), disarm (no step), Redo, and the result is "captured freeze state is stale", refused for good. That is F1 again (new fault N4).
2. **"The window: every command I followed commits once."** Broken by the review's own Suspected 2, and by reading: `closeAutomationWrites` (`project_document.cpp:3165-3184` on the Undo chain) commits one step per touched parameter. Saving and Remove can add a `device.loadState` step through `capturePluginState`.
3. **"A play/stop/seek batch does not divert Redo."** I could not break it. The F1 test relies on it, and it passed in the slot. It will change for the brace when ADR-0269 d9 is built.

### 3.3 Saving

1. **"The backup schedule" (read and not faulted).** Broken: see N3.
2. **"The untitled life cycle in `ui_main.cpp`."** Broken by reading: see N6. The log lists it as suspected.
3. **"`store.cpp` open and migration."** I could not break it. A write-protected project of an older minor is now opened read-only with TEMP stand-ins and is not migrated, which is right. A project whose folder refuses new files is a separate case (see 4.3).

---

## 4. "Suspected, not proved": what reading settles

### 4.1 Recording

| # | Suspicion | My verdict |
|---|---|---|
| 1, 3 | the loop latency; the MIDI stall | fixed (R3, R4) |
| 2 | SC-447 comes from an overload the driver hides | **plausible, cannot be settled by reading.** `streamTime_` counts the frames handed over (`device_core.cpp`, read), so a skipped cycle is invisible. ADR-0266 d6 already requires "a take never loses audio silently", which supports the detection the review proposes |
| 4 | a recovery note that cannot be written fails the whole take | **proved by reading.** `writeStart` (`recording_recovery_plan.cpp:634`) throws through `refuse(...)`. It is called inside the writer's `try` (`audio_recording.cpp:380`), and the `catch(...)` calls `noteWriterError()` (`:397`). `finalized` is then false, and an `Io` failure has no attachable audio, so the take is lost although the audio was writable (new fault N5) |

### 4.2 Undo

| # | Suspicion | My verdict |
|---|---|---|
| 1 | a hidden step before Remove, Copy or Hot-Swap | **the step exists (read: `capturePluginStateImpl` commits `journalOps`).** The review reclassified it as by design. ADR-0269 d8 now rules when that step is made (when a plug-in's window closes, or before a project Undo while one is open), so Remove and Copy need not make it once d8 is built |
| 2 | recorded automation and the take are separate steps | **confirmed by reading:** one commit per touched parameter, then the take. Whether that is a fault waits on Live's reading |
| 3 | orphan clip envelope lanes | **plausible, not settled.** `automation_lanes` has a polymorphic owner (`owner_kind`, `owner_id`) and no foreign key (`docs/format/history/schema-1.22.sql:538-546`), so nothing removes such a lane by itself. I did not read `clip.delete`'s capture |

### 4.3 Saving

| # | Suspicion | My verdict |
|---|---|---|
| a | a writable file in a folder that refuses new files still fails as "sql error" | **plausible (inference from SQLite's WAL rules, not ADI code).** `sqlite3_db_readonly` returns 0 there, so S1 does not catch it |
| b | the first Ctrl+S cannot keep "Untitled" | **proved by reading** (new fault N6) |
| c | a repeated save that is cancelled or cannot start leaves a stale copy without its media | **mostly proved.** The media are removed before the repeat (read). That the old file stays on cancel is my inference |
| d | a song whose own folder is "Backup" gets no timed backup | **proved by reading,** `ui_main.cpp:1081` (`parent_path().filename() != "Backup"`). With a folder per song, that means a song named "Backup" |
| e | timed backups follow any write, not only an edit | **proved** (new fault N3) |
| f | macOS: NFC and NFD spellings of a path | **cannot be settled here.** It needs a Mac |

---

## 5. New faults, each with the smallest test that would prove it

| id | Fault | Where (branch) | Smallest test |
|---|---|---|---|
| N1 | The saving chain's head does not build: `backup::write` reads private `StoreFileSave::data_` | saving chain, `project_files.cpp:1110`; `store.hpp:125-130` | the build itself, in any slot. After the cure in 2.9, run `backupsAfterTheClockGoesBack` |
| N2 | The recording log's merge advice for the refused block would fail its own kept test, and MIDI takes would continue across the gap | `9c9947fbf` vs `379ed46fc` | merge `9c9947fbf` without `379ed46fc` and run `refusedDeviceBlockEndsTheTake`: it fails at the clock check and at "holds the input up to the gap" |
| N3 | A timed backup is made after a mere selection click or Play: the revision is `sqlite3_total_changes64` plus `data_version` (`ui_main.cpp:1094-1097`), which those writes change (finding S2's test shows they write on that connection). After about 100 minutes of listening and clicking, the ten kept copies can all be the same song, and the earlier ones go to the Recycle Bin | saving chain, `src/juce/ui_main.cpp:1087-1110`; `src/adi/ui/project_backup_schedule.hpp` | move the revision into a function next to `backup::Schedule`. Test: open a project, read the revision, change only the selection, read it again; expect equal (fails today). Fix: the journal head and op count |
| N4 | Freeze and Freeze Group refuse Redo when Arm changed with no step: an F1-class fault that arrives with ADR-0269 d13 | Undo chain, `freeze_state.cpp:51`, `:171`; `freeze_groups.cpp:189-190` | in `tests/test_freeze*`: arm track, Freeze, Undo, `UPDATE tracks SET record_armed=0` (standing in for an Arm with no step), Redo; expect ok. ADR-0269 d10's "states what it reads" test would also catch it |
| N5 | A recovery note that cannot be written fails the whole take, as "the take could not be written to disk" | recording chain, `audio_recording.cpp:378-383`, `:395-397` | in `tests/test_audio_recording.cpp`: start a take with recovery configured, overwrite `take.json` with junk before the first block, feed blocks, stop; today `failure == Io` and no audio; expect the audio kept and a warning. Fix: catch around `writeStart` and keep it as `recoveryWarning` |
| N6 | The first save cannot keep the name "Untitled": the untitled project lives at `<projects>/Untitled/Untitled.adi` (`ui_shell.cpp:7150-7164`); choosing `Untitled.adi` maps to that same file (`songProjectFile`, `:7165-7173`), and `requestSaveAs` answers "The current project is already at this location" (`ui_main.cpp:2889-2891`) | saving chain | move the decision into a pure function; test: an untitled document at `P/Untitled/Untitled.adi` and a chosen `P/Untitled.adi`; expect "save in place" |
| N7 | R4 does not help a block that carries a MIDI event, so a stalled owner plus a controller stream still ends the take after about 2.7 s at 64 frames | recording chain, `midi_input_capture.cpp:164-177` | copy `midiCaptureOutlastsAStalledOwner`, enqueue one CC per block for 3000 blocks; today Overflow. Fix idea: let an event-only block extend the last held span by allowing a span after the held events (needs design), or drain the capture from a thread other than the UI timer |
| N8 | A refused block reads to the user as "a locate, a loop or a device change" | recording chain, `project_document.cpp:3765` | in `refusedDeviceBlockEndsTheTake`, check the whole sentence. Cured by combining with `9c9947fbf` on the app path |
| N9 | A cancelled repeated first save says a copy was saved when that copy's media were removed | saving chain, `project_document.cpp:993`; `project_files.cpp:691-706` | `saveWhileTheWindowIsUsed` variant: first save, an edit during the copy, cancel the repeat, open the destination read-only, check its media resolve |

---

## 6. State of the proof, chain by chain (read in the logs)

- **Recording:**
  - The test commit `71ff4941b` alone was run, and its expected failures were seen.
  - The fixes have **no recorded passing run**: "Head `e13ce0aa8`, all: started 18:20. Result below when it finishes", and nothing follows.
  - `5580a3665` was never in a run.
  - Linux and macOS have not run this chain.
- **Undo:**
  - F1 was proved both ways.
  - The proof tests passed filtered (6 of 6) at `6245622ae`.
  - The full run at the head is "not waited for".
- **Saving:**
  - Findings 1 and 2 were proved failing without their fixes (step 2), and the core passed with them (291 of 291 at `8e68fa122`).
  - The window suites with the fixes are not recorded.
  - Finding 3 does not compile (N1).

---

## For the director

Already answered, no reply needed:
- Recording's question 1 is ruled by ADR-0255 d6(a).
- Undo's question 1 is ruled by ADR-0269 d9 and d10.
- Undo's question 2 is ruled by ADR-0269 d13, with Arm out of Undo pending a look at Live.

**A. The two fixes for a refused audio block.** The other chain stops the take and names the cause. This review's fix also stops MIDI takes and marks the gap.
- (a) Keep both.
- (b) Keep only the other chain's, as the recording review proposed.
- (c) Keep only this review's.

*Recommendation: (a).* Cost: one small merge by win. (b) breaks the review's own test and lets a MIDI take run on across the gap.

**B. Saving while you keep working (the saving review's choice 2).**
- (a) As built: the copy is made again, up to twice more, and the save carries what you did.
- (b) As Live: the window takes no input during a save.
- (c) Refuse, as before.

*Recommendation: (a).* Engineers should also stop clicks and Play from counting as changes, which needs no ruling from you. Cost: (a) is built; (b) would also stop Play during a long save.

**C. Backups after the PC clock goes back (the saving review's choice 3).**
- (b) As built once it compiles: the newest backup is never binned, but while the clock stays behind, the one written just before it is.
- (c) Order the ten by how far the song had been edited, with time second.

*Recommendation: (c).* It is what "the newest ten" (ADR-0266 d2) means to a musician. Cost: one stored number in each copy, a test, and an amendment to ADR-0213 d4.

**D. A timed backup when nothing was edited (new, N3).**
- (a) Make a ten-minute copy only when the music changed (an edit or an Undo).
- (b) As now: a click or Play also counts, so a long listening session can push every distinct copy out.

*Recommendation: (a).* Cost: a small change to the schedule and one test. It reads ADR-0266 d2's "every ten minutes" as "every ten minutes while you work".

**E. Saying so when the audio device dropped input during a take (the recording review's question 2, SC-447).** ADR-0266 d6 already says a take never loses audio silently. What is left is one Status Bar sentence when the take lands: "The audio device dropped input N times during this take."
- (a) Yes.
- (b) No.

*Recommendation: (a).* Cost: a check of the driver's own time between callbacks on macOS and on Windows, and the sentence.

## Open questions

1. Does Live 12 apply "Keep Monitoring Latency in Recorded Audio" to loop recordings? R3 now does, and the parity row had it open.
2. When a repeated save is cancelled, does `writeFileCopy` with `ReplaceConfirmed` leave the stale file in place? This decides N9.
3. Does `clip.delete` remove a clip's own envelope lanes (`owner_kind = 'clip'`)? I did not read its capture.
4. Will GCC's `-Wmaybe-uninitialized` fire on the two optionals in `prepareLoopCommit`? It needs a GCC release build.
5. Does `Store::writeProjectBackup` stamp the copy with exactly the `created` value it is given? The synced path of S3 depends on it, and the test assumes so.
6. When the MIDI messages of a refused block are stamped under `9c9947fbf` alone: not traced.
7. NFC and NFD project paths on macOS: needs a Mac.
