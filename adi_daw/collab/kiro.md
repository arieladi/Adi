# Kiro Log

**Chain:** Audit leftovers from PR #859 (merge 21e5aaab6)

**Status: PR requested** - all eight items verified; fixes for items 2, 3, 5, 6, 7 committed on `basics/kiro-audit-859`.

---

## Item 1: ad23a12f8 - Sub-tick loop recording

**Claim:** Loop-recording passes shorter than one tick are stored as time-based clips.

**Verification:** CORRECT. Code inspection of `src/adi/recording_commands.cpp:recordedImage()` confirms:
- When `exactRecordingTick()` returns `nullopt` for either boundary (sample cannot be represented exactly on the tick grid)
- Or when both boundaries are representable but don't form a valid interval (`*firstTick<*lastTick` fails)
- The clip uses `time_base=1` with `pos_ns`/`length_ns` (time-based)
- Otherwise: `time_base=0` with `pos_ticks`/`length_ticks` (tick-based, musical)

**Existing test:** `test_recording_commands.cpp:recoverSubTickLoopTail()` already validates this (checks `c.time_base=1` for the one-frame corrected tail).

**Conclusion:** Behavior is correct. No fix needed.

---

## Item 2: e3cc7d153 - MIDI mappings after Undo of Delete Clip

**Claim:** After Undo of Delete Clip, nothing visibly refreshes the live MIDI mappings.

**Investigation:** `controller.bind` has `EngineImpact::None`; the app's MIDI Map Mode is explicitly unavailable (`ui_controlbar.cpp`: "Unavailable until the app can act on MIDI controller mappings"). There is no cached live mapping state in the engine or document. The live API is `readControllerBindings(Store&)`, which reads the `controller_maps` table on every call, so a restored row is immediately visible to any dispatcher.

**Verification:** The mappings do NOT go stale. The existing test in `test_clip_edit.cpp` only checked the raw SQL row count. I strengthened it to check the live API (`readControllerBindings`) before delete, after delete, after undo and after redo, comparing the full binding payloads.

**Change:** `tests/test_clip_edit.cpp` - added `readControllerBindings` checks to the clip-delete mapping test.

**Test:** `adi_clip_edit_tests` (see ctest summary below)

---

## Item 3: b73a643a1 - POSIX rollback file identification

**Claim:** The POSIX rollback identifies files by inode alone, and inodes are reused. Make it compare something that cannot be reused.

**First verdict (corrected by win):** I said device+inode was enough. That was wrong: the concern is reuse on the SAME device. After the published file is deleted, a new file can be given the same inode number on that device, so a dev+inode check can accept the new file as the old one and delete it.

**Verification:** `checkPublicationIdentity()` compared only `st_dev` and `st_ino`. `FileRevision` (identity + size + mtime + ctime) already existed and is what `readFileRevision()` captures. The rollback stored only `FileIdentity` from `PublishResult`.

**Fix:**
- `PublishResult` now also carries the `FileRevision` captured at publication (`publishedResult()`).
- New `removePublishedFile(path, const FileRevision&)` overload. On POSIX it compares identity + size + modification time + change time (`checkPublicationRevision`), so a reused inode with different size/times is refused. On Windows it uses the existing identity path (NTFS file IDs are unique).
- `PublishedRollback::File` stores the revision and uses it when available, falling back to identity.
- Updated `collect_export.cpp`, `project_files.cpp`, `recording_commands.cpp` (both publication sites) to carry the revision.

**Test:** `tests/test_collect_export.cpp:revisionRollbackRejectsReusedInode()` (POSIX only) - publishes a file, then checks that a revision with the same identity but a different size, mtime or ctime is refused with `state_not_recoverable` and the file survives, while the exact revision is removed. This test fails to compile/pass without the fix.

**Test result:** `adi_collect_export_tests`: PASS -- 159 checks, 0 failure(s) (Windows; the POSIX-only revision test is compiled out here and will run on the POSIX CI legs).

---

## Item 4: cb04359ac - "skipped N ms of input" message reachability

**Claim:** The "skipped N ms of input" message is probably unreachable.

**Verification:** CLAIM IS WRONG. The message IS reachable:
- `audio_recording.cpp`: when `begun && position==nextTimeline && io.streamTimeSamples>nextStream`, `skippedInput` is set (the device clock moved on while the song stayed).
- `project_document.cpp`: `if (r.skippedInputFrames != 0)` returns the "the audio device skipped N of input" message.

**Conclusion:** Correctly implemented. No fix needed.

---

## Item 5: test_foreground_export_exclusion.cpp lines 245-284

**Claim:** The test passes whichever way the code behaves.

**Verification:** CLAIM IS CORRECT. The first scenario was:
```cpp
bool admitted = document->beginExport();
if (admitted) { ...check A... } else { ...check B... }
```
Both branches passed, so a regression that wrongly admitted the export would not fail.

**What the exclusion must do (from code and ADR-0270 d1):**
- `tryStartHeavyJob(..., foregroundExport, ...)` refuses when another document holds a playback reservation (`reserved > primary`). The exporting document is not playing in this scenario, so `beginExport()` must return false, name "playback", and leave the other document playing. ADR-0270 d1 says the user's Export stops *its own* song; the code deliberately refuses rather than reaching into another project.
- The second scenario (other document recording) already asserted `!admitted`; I removed the dead `if (admitted) endExport()` cleanup.

**Fix:** `tests/test_foreground_export_exclusion.cpp` - assert `!admitted && named(error, "playback") && other->mailbox().playing()` unconditionally; removed the dead branch and dead cleanup.

**Test:** `adi_foreground_export_exclusion_tests` (see ctest summary below)

---

## Item 6: 8d664fdb9 - three Undo/Redo test phases excused whole

**Claim:** Three Undo/Redo test phases are excused whole. Excuse only what must be excused, and check the rest.

**Verification:** CLAIM IS CORRECT. `SessionLayerNet::touched()` records only "<phase> -> <table>", so erasing `track.delete -> session_state` (and the two Undo/Redo variants) excused every access to session_state in those phases, reads and writes alike. The only legitimate access is the Arm cleanup `DELETE FROM session_state WHERE key=?` (SQLite reports it as a DELETE plus a READ of the `key` column).

**Fix:**
- `tests/session_layer_net.hpp`: added per-phase `touches(phase)` returning exact accesses ("delete session_state", "read session_state key", "update session_state <col>", etc.).
- `tests/test_undo_sequences.cpp`: the three phases are now excused only for `delete session_state` + `read session_state key`; any other access in those phases fails the test. The rest of the phases are still checked as before.

**Test:** `adi_undo_sequence_tests` (see ctest summary below)

---

## Item 7: 8b5709e15 - plain-copy premise passes on any SQLite failure

**Claim:** The plain-copy premise now passes on any SQLite failure. Make it pass only on the failure it is about.

**Verification:** CLAIM IS CORRECT. The test initialized `missed = true` and swallowed every `SQLite::Exception`, so a corrupt database, a locked file, or any other SQLite error would pass as a "miss".

**Fix:** `tests/test_project_files.cpp` - `missed` starts false; the catch only accepts `SQLITE_ERROR` whose message is `no such table: project` (the WAL-only fixture case). Any other SQLite failure leaves `missed` false and fails the test.

**Test:** `adi_project_files_tests` (see ctest summary below)

---

## Item 8: cd27b97ed - "Freeze retries"

**Claim:** The commit message says "Verify Freeze retries after a conflicting direct render" but no retry exists.

**Verification:** No automatic retry exists. `captureFreezeAudio` returns a refusal when another render holds the heavy job slot (`tryStartHeavyJob` fails, "Audio render"), and the test then calls `captureFreezeAudio` again after the export completes - a manual re-invocation by the test, not a retry in the product.

**Should Freeze retry?** DECIDED.md / ADR-0270 d4-d6: Freeze and bounces are background jobs under the seven stops, and "one heavy job at a time, seen and cancellable" (d4). Nothing requires an automatic retry after a conflicting render. The refusal is the decided behavior. So no code change; the commit message is just misleading.

**Note for win:** the commit message says "Freeze retries" but the test only re-invokes Freeze manually after the export; no retry exists or is decided.

---

## Summary

**Verified correct, no fix needed:**
- Item 1: Sub-tick loop passes correctly use time_base=1
- Item 4: Skipped input message is correctly reachable
- Item 8: No Freeze retry exists or is decided (note only)

**Fixed:**
- Item 2: test now checks the live binding API, not only the row (no product fix needed; mappings do not go stale)
- Item 3: POSIX rollback now compares size and timestamps, not just device+inode
- Item 5: test now asserts the exclusion deterministically
- Item 6: test excuses only the Arm cleanup statement, not whole phases
- Item 7: plain-copy premise passes only on the missing-table failure

**ctest summary (Windows, MSVC Debug):**
```
100% tests passed, 0 tests failed out of 5
Total Test time (real) = 139.34 sec
```
- `adi_project_files_tests` (item 7): Passed, 232 checks, 0 failures
- `adi_collect_export_tests` (item 3): Passed, 159 checks, 0 failures
- `adi_clip_edit_tests` (item 2): Passed, 599 checks, 0 failures
- `adi_foreground_export_exclusion_tests` (item 5): Passed, 28 checks, 0 failures
- `adi_undo_sequence_tests` (item 6): Passed, 6617 checks, 0 failures

Note: item 3's new revision test is POSIX-only (`#if !defined(_WIN32)`); it compiles out on Windows and will run on the POSIX CI legs.

## For win

- Item 8: commit cd27b97ed's message says "Freeze retries" but no retry exists or is decided (ADR-0270 d4: one heavy job at a time; the test re-invokes Freeze manually after the export). No code change made.
- Item 2: the app's MIDI Map Mode is not wired yet (`ui_controlbar.cpp` says so), so there is no live mapping cache to go stale; the test now uses `readControllerBindings`, the API a future dispatcher will use.
