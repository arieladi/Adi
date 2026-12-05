# Kiro Log

**Chain:** Audit leftovers from PR #859 (merge 21e5aaab6)

**Status: PR requested** - all eight items verified; fixes for items 2, 3, 4, 5, 6, 7 committed on `basics/kiro-audit-859`. POSIX verified by CI run 47360019661 (all jobs success, including gcc/clang strict and both JUCE legs).

**New chain: DF-E121** on `basics/kiro-df-e121` (from `origin/main`). Status: **PR requested** - implementation and tests committed; CI run 47460325791 all jobs success (Linux gcc/clang strict, macOS, Windows, both JUCE legs).

---

## DF-E121: POSIX rollback can remove a file whose inode was reused

**Design (from the row and Gemini's two reviews):**
- No open descriptors are held. At publication the identity is taken from the private source before the rename, and `publishedResult` verifies the published name still has that identity before recording it. The BLAKE3 of the source (caller-provided where it already exists, otherwise computed with an O_NONBLOCK open) is carried in `PublishResult.digest`.
- Before removing, the file is moved into the private `.adi-rollback-*` folder; its device+inode is checked there, and its BLAKE3 is computed there (O_NONBLOCK open, `fstat` S_ISREG) and compared with the digest recorded at publication. Only then is it unlinked; a mismatch restores it.
- The same rule is applied to the Untitled project's `originalMedia` cleanup (`project_files.cpp` ~1703): `CopyState::OriginalMedia` carries `{identity, digest}`, and cleanup uses the new identity+digest overload instead of `readFileIdentity` + `fs::remove`.
- `replaceFile`'s `RetryOwnCopy` path carries the previous publication's digest in `CopyState`/`StoreFileSave::Data` and removes the old target with identity+digest.
- All new opens use O_NONBLOCK; no descriptors are held across publication/rollback, so a large Collect and Save cannot hit EMFILE.

**Tests added:**
- `digestRollbackRemovesPublishedFile` (POSIX): identity+digest match removes the file.
- `inodeReuseIsRefused` (POSIX): delete/recreate until the inode is reused, then rollback must refuse and preserve the replacement.
- `swapAfterRenameIsRefused` (all platforms): a `PublishHooks::rename` hook swaps the target after the rename; publication must fail and leave the replacement.
- `swappedPublicationIsRetained` (all platforms): a file swapped after publication is not removed.
- `fifoIsRefused` (POSIX): a FIFO at the published path is refused without blocking.
- `collectUnderLowFdLimit` (POSIX): 80 files collected under RLIMIT_NOFILE=64, all present.
- `untitledCleanupUsesDigest` (POSIX, test_project_replace.cpp): a source file replaced after Save Untitled As survives cleanup.

**Windows results (ADI_WERROR=ON):** `adi_collect_export_tests` PASS 165 checks; `adi_recording_commands_tests` 416 checks, 0 failures; `adi_project_files_tests` PASS 232 checks; `adi_project_replace_tests` PASS 86 checks; `adi_render_queue_tests` PASS 556 checks; `adi_audio_recording_tests` 244 checks; `adi_device_tests` PASS 60 checks; `adi_export_destination_tests` 79 checks; `adi_plugin_admission_tests` 27 checks; `adi_warp_tests` 166 checks.

**POSIX CI:** Run 47460325791 on the final fix: all jobs success. `ubuntu x86_64 · gcc · libstdc++` `100% tests passed out of 388`; `zero warnings + hardened libstdc++ (gcc)` (ADI_WERROR=ON) `100% tests passed out of 384`; `ubuntu x86_64 · clang · libstdc++`, `zero warnings + hardened libstdc++ (clang)`, `zero warnings + hardened libc++ (apple clang)`, `Pd tier`, `ubuntu arm64 · gcc`, `windows x86_64 · msvc`, `JUCE on · windows`, `JUCE on · macos`, `macos arm64+x86_64` all success.

**First CI finding (fixed):** run 47448962566 failed only `first-save retry: publish when the volume does not support replacing rename`. The retry's old target is a project file that `adoptFileSave` opens as a Store, which changes its bytes after publication, so the publication-time digest no longer matched. Fix (commit 9268e7891): `prepareFileSave` captures the retry's removal digest at preflight with `blake3FileNoBlock`, alongside `expectedTarget`; the old target is bound to its content at the moment the retry is authorized.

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

**First fix (rejected by gemini):** I added size + mtime + ctime (`FileRevision`) to the comparison. Gemini found two problems: (a) `PublishedRollback::File::revision` had no default member initializer, so `-Wmissing-field-initializers` fires at the aggregate-init sites under gcc/clang `-Werror`; (b) renaming the file into `.adi-rollback-*` updates `st_ctime` on Linux and macOS, so the second check always fails and the file is moved back. ctime is also unusable in general (rename, chmod, xattrs, hard links, FAT/exFAT), and size+mtime can collide within a clock tick.

**Final fix (gemini's design):** Hold an open descriptor to the published file from publication until rollback is decided; an open file's inode cannot be reused, so comparing the path's `st_dev`/`st_ino` with `fstat` of the held descriptor is exact and needs no timestamps.
- New move-only `PublishedFile` (POSIX fd; empty on Windows, where NTFS file IDs are already unique). `PublishResult` carries it; the extra `readFileRevision` on every publish is gone.
- `PublishedRollback::File` holds `{path, identity, file}` with default member initializers (fixes `-Wmissing-field-initializers`); POSIX rollback uses the held descriptor and retains the file if no descriptor is available.
- `removePublishedFile(path, const PublishedFile&)` compares `fstatat` of the path with `fstat` of the held descriptor, both before and after the rename into the private rollback directory.
- `replaceFile`'s `RetryOwnCopy` path (publish_file.cpp ~921) now opens and holds the previous copy, compares its `fstat` identity to `expectedTarget`, and removes it through the same descriptor rule.
- `UntitledMedia` (project_files.cpp) carries the descriptor for its published media too.
- The old `FileRevision` overload and the ctime/size/mtime comparison are removed.

**Test:** `tests/test_collect_export.cpp:heldDescriptorRollback()` (POSIX only): publishes two files, checks that a descriptor for one file cannot remove the other (the reused-inode case), and that each file's own descriptor removes it. This test fails without the fix (the old code had no descriptor to compare).

**Test result:** Windows: `adi_collect_export_tests` PASS -- 159 checks, 0 failure(s) (the POSIX-only test compiles out). POSIX CI (run 47360019661, ubuntu x86_64 gcc): `adi_collect_export_tests` Passed (3.51 s), `adi_recording_commands_tests` Passed (9.59 s); strict gcc (ADI_WERROR=ON, hardened libstdc++): `adi_collect_export_tests` Passed (2.79 s), `adi_recording_commands_tests` Passed (9.32 s). Full run: 100% tests passed out of 388 (gcc) and 384 (strict gcc).

---

## Item 4: cb04359ac - "skipped N ms of input" message reachability

**Claim:** The "skipped N ms of input" message is probably unreachable.

**First verdict (corrected by gemini):** I said it was reachable from the `prepareCapture` discontinuity check. That is true only for synthetic direct callers. In the real app, later commits d80b7beb and 8465b3b1 route every stream-clock skip in `DeviceCore::process` (skippedFrames, measured xruns, oversized blocks) through `dropFrames` -> `Session::processDropout` -> `RenderBlock::processDropout`, which calls `captureDropout` and `transport.advance` together. The transport and the stream clock therefore stay consistent, `prepareCapture` sees no discontinuity, and the skip is preserved as a gap in the take (ADR-0271's intent) rather than stopping the take. The `skippedInputFrames` message was dead in the app.

**Fix:** Removed the dead machinery: `Job::skippedInput`, the `skippedInput` assignment in `prepareCapture`, `AudioRecordingResult::skippedInputFrames`, the `poll()` copy, the "the audio device skipped N of input, so the take was stopped there" branch in `recordingFailure`, and the `skippedInputFrames` term in `landTake`'s `reportedLoss`. The generic `Discontinuity` message remains for a real clock/transport mismatch.

**Test:** No test asserted the message. `test_audio_recording.cpp:loopDiscontinuities` case 2 (`++io.streamTimeSamples`) is the synthetic direct caller; it still passes because a stream-clock jump without the matching transport advance is still refused as `Discontinuity` (a valid contract for direct callers). It is not a test of the removed message, so it stays.

**Test result:** `adi_audio_recording_tests` 244 checks, 0 failures; `adi_device_tests` PASS -- 60 checks, 0 failure(s). POSIX CI (run 47360019661): `adi_audio_recording_tests` Passed (1.18 s gcc, 0.98 s strict gcc), `adi_device_tests` Passed (0.01 s gcc, 0.02 s strict gcc); both JUCE legs (windows MSVC, macOS arm64) success, so `project_document.cpp` compiles.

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
- Item 8: No Freeze retry exists or is decided (note only)

**Fixed:**
- Item 2: test now checks the live binding API, not only the row (no product fix needed; mappings do not go stale)
- Item 3: POSIX rollback holds the published file open and compares the path against that descriptor, so a reused inode cannot be deleted
- Item 4: removed the dead "skipped N ms of input" message and its fields; real device skips are recorded as gaps by the DeviceCore dropout path
- Item 5: test now asserts the exclusion deterministically
- Item 6: test excuses only the Arm cleanup statement, not whole phases
- Item 7: plain-copy premise passes only on the missing-table failure

**ctest summary (Windows, MSVC Debug, ADI_WERROR=ON):**
```
100% tests passed, 0 tests failed out of 5
Total Test time (real) = 139.34 sec
```
- `adi_project_files_tests` (item 7): Passed, 232 checks, 0 failures
- `adi_collect_export_tests` (item 3): Passed, 159 checks, 0 failures
- `adi_clip_edit_tests` (item 2): Passed, 599 checks, 0 failures
- `adi_foreground_export_exclusion_tests` (item 5): Passed, 28 checks, 0 failures
- `adi_undo_sequence_tests` (item 6): Passed, 6617 checks, 0 failures

Additional Windows runs for this revision:
- `adi_audio_recording_tests` (item 4): 244 checks, 0 failures
- `adi_recording_commands_tests` (item 3): 416 checks, 0 failures
- `adi_device_tests` (item 4): PASS -- 60 checks, 0 failure(s)
- `adi_project_replace_tests`, `adi_plugin_admission_tests`, `adi_export_destination_tests`, `adi_warp_tests`, `adi_render_queue_tests`: all pass

**POSIX CI (run 47360019661, all jobs success):**
- `ubuntu x86_64 · gcc · libstdc++`: `100% tests passed out of 388`
- `zero warnings + hardened libstdc++ (gcc)` (ADI_WERROR=ON): `100% tests passed out of 384`
- `ubuntu x86_64 · clang · libstdc++`: success
- `zero warnings + hardened libstdc++ (clang)`: success
- `zero warnings + hardened libc++ (apple clang)`: success
- `JUCE on · windows x86_64 · msvc`: success
- `JUCE on · macos arm64 · apple clang`: success
- `macos arm64+x86_64 · apple clang · libc++`: success

Note: item 3's descriptor test is POSIX-only (`#if !defined(_WIN32)`); it compiles out on Windows and runs on the POSIX CI legs.

## For win

- DF-E121: the job asked for Linux under WSL. WSL's optional components were installed (`wsl --install --no-distribution` succeeded), but Windows says a reboot is required before WSL works, and I did not reboot the machine. I verified on Linux through CI instead (run 47460325791, all jobs success, including gcc/clang with ADI_WERROR=ON). If you want a local WSL run after the next reboot, the branch is ready.
- Item 8: commit cd27b97ed's message says "Freeze retries" but no retry exists or is decided (ADR-0270 d4: one heavy job at a time; the test re-invokes Freeze manually after the export). No code change made.
- Item 2: the app's MIDI Map Mode is not wired yet (`ui_controlbar.cpp` says so), so there is no live mapping cache to go stale; the test now uses `readControllerBindings`, the API a future dispatcher will use.
- Item 3 (superseded by DF-E121): the held-descriptor design was replaced. DF-E121 covers media rollback and the Untitled `originalMedia` cleanup with identity + BLAKE3 and no held descriptors; `basics/kiro-audit-859` is not landing.
- Item 4: the synthetic stream-gap case in `test_audio_recording.cpp:loopDiscontinuities` remains, because it still proves a stream-clock jump without the matching transport advance is refused as `Discontinuity`; only the dead message was removed.

### DF-E117, 5 December

`basics/kiro-df-e117` starts at `cc3129848` and follows the event waits in #869. Warp `7a57c6022` observes the Beats onset worker and verifies that rename and reopen reuse the analysis, after the requested PCM is ready and matches. Link `240c28221` fixes the owner path in product code. It keeps the source page request alive until readiness, an obsolete request, a terminal refusal, or a 30-second guard. An admitted Link packet can finish if the peer still wants it. The fixture checks that the owner publishes the tempo and the first callback applies it.

Strict local Linux proof at `240c28221` passed Warp 181/181 and Link 162/162 alone. One concurrent round with both suites running at once passed Warp 8/8 and Link 8/8. PR requested at `240c28221` on `basics/kiro-df-e117`. Win runs the MSVC build with `ADI_WERROR=ON`, both suites alone, and three rounds with eight copies of each suite running together on the build PC.
