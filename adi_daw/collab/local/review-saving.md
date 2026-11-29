# Review of saving, night of 28 November: local log

The saving review's chain, continued with GitHub closed. Everything is local: branch `local/review-saving` in
this repository, never pushed. The review's own log stays on `origin/basics/review-saving-log`
(`adi_daw/collab/basics/review-saving.md`); this file is what this night added.

- Started from `origin/basics/review-saving-chain` at `ff10e56e1` (findings 1 to 3 of the review).
- Checks: the build tools' `slot.sh local 3 <mode>` on the build PC, slot 3 (MSVC Debug, warnings as
  errors). GCC, Clang and macOS run later in CI.
- No schema minor, ADR number, register id or op name was taken.

## Round 1

### What was done

| Commit | What |
|---|---|
| `d0ec0adef` | Merged `origin/main` (`411b3a5ca`) into the chain. Three files, docs only (RESERVATIONS, win.md, DEFERRED). |
| `08c3775c6` | **The chain's head did not build** (N1 of `ADI-local/review-of-the-three-reviews.md`, confirmed by the first check below: C2248 at `project_files.cpp:1110`). `backup::write` read `StoreFileSave`'s private `data_` and is no friend of it. `backup::prepare`, which is a friend, now also keeps the stamp in a public field `backup::Job::writtenUtc`, and `write` reads that. Logic of finding 3 unchanged. |
| `849773bed` | **The timed backup reaches every audio file it refers to, and is proved restorable while edits are written.** See below. |
| `960802e07` | The backup's check runs on the file as it will be published (after the checkpoint and the change of journal mode), with `PRAGMA integrity_check(1)` instead of `quick_check`. |
| `1cf654653` | **A timed backup follows edits, Undo and Redo, not a click or Play** (N3; the review's suspected "timed backups follow any write"). The schedule's revision was `sqlite3_total_changes64` plus `data_version`, which a selection, Play or Stop also move. New `backup::revisionOf` in `src/adi/ui/project_backup_schedule.hpp`: the journal's last entry that is not ephemeral, the current branch's head, and `data_version` (a write by another connection still counts). `src/juce/ui_main.cpp` (window seat's file) uses it. Test `projectBackupRevision` in `tests/test_ui_document.cpp` (a core-labelled suite): selection, Play and Stop leave the revision; an edit and an Undo change it; Redo returns to the edited one. By reading, the selection check fails on the old revision (the review's finding 2 test shows a selection writes on that connection). **Decided:** ephemeral transport settings (loop, metronome, punch) no longer start a backup by themselves; they are still in the next one. |
| `73f55ebbc` | **A song kept in a folder named "Backup" gets its timed backups** (the review's suspected item). `requestProjectBackup` (`ui_main.cpp`) judged a backup by its folder's name; now by its stamp, `backup::isBackup`. In the application's file only; no headless test reaches it (the review's note: a test needs the predicate moved next to `backup::Schedule`). |

### The timed backup is a true copy (the mission's step 2)

Read in the code, and now tested: neither backup path copies the open file as bytes.
- Local songs: `backup::prepare` pins a snapshot on the owner (a private read-only connection,
  `BEGIN DEFERRED` and a read of the schema, `Store::prepareFileSave`); the worker copies that snapshot with
  SQLite's backup interface (`StoreFileSave::write`). Edits after the pin are not in it; edits before it are,
  write-ahead part included.
- Synced or network songs: `Store::writeProjectBackup` copies through `backUpDatabase`, step by step; SQLite
  restarts the copy when the song is written between steps, so the copy is always one committed state.

What was missing, now built in `Store::writeFileCopy` (`src/adi/project_files.cpp`, engine seat's file) for
any preserved image stamped as a backup (`backup::prepare`'s or `writeProjectBackup`'s), before it takes its
name:
1. `verifyBackupCopy`: every audio file the project reached at the snapshot (relative path, the implicit
   `audio/` fallback, or the absolute hint: the places `rebasePaths` accepts; existence only, no hashing)
   must be reached from the backup's folder after the rebase. Otherwise the backup fails: "the backup cannot
   reach the audio file NAME". **Decided:** a file the project itself has already lost is not the backup's
   fault; the copy stays true to the project and nothing is said (a warning would also stop the retention
   of old backups, `backup::write` skips it on any warning, so a song with one missing sample would collect
   backups for ever).
2. The integrity check moved after the rebase, the checkpoint and the journal change, so it reads what is
   published (on the synced path it used to run before the rebase), and is now the full
   `integrity_check(1)`. **Decided:** the full check, because a backup is written once in ten minutes on a
   worker and is what a damaged song is restored from; `quick_check` does not compare indexes with their
   tables. The recovery copy (`restoreProjectBackup`, `backup::recover`) keeps `quick_check`.

Test `backupWhileEditsAreWritten` in `tests/test_project_files.cpp` (core, `adi_project_files_tests`):
- the premise: a plain byte copy of the open song's file misses the newest edit (it is still in the WAL);
- the local path: prepare, three edits after the pin, then the worker writes while the owner keeps
  committing edits (up to 200); the backup is restored with `Store::restoreProjectBackup` and must pass
  `integrity_check`, `checkProject(..., true)` (every audio file hashed), reach its audio, and hold exactly
  the pinned state (name "Before the backup" and the journal count at that edit);
- the synced path: `writeProjectBackup` on a worker while the owner commits up to 20 edits 2 ms apart;
  restored, it must pass the same checks and be a state the song really had (its name and its journal count
  agree with what was recorded at that edit).
About 400 pages of ballast in `session_state` make the copy take several backup steps so edits land between
them; that stays under SQLite's 1000-page automatic checkpoint, so the premise holds.

Not built: a test that the media check *refuses* a backup. I found no real path by which the rebase loses a
link (it handles relative, fallback and hint), so the check is a guard with no failing case to reproduce;
a negative test would need a test-only seam in `writeFileCopy`. Left as it is.

### The export under a temporary name (ADR-0271 d12, the mission's step 3)

**Already so; no change.** Read in the code: the render exports (WAV, AIFF, the AAC/NI Stems container) are
written in a stage folder and published with `media::publishFile(..., AtomicOnly)` or an atomic
`replaceFile` (`render/queue.cpp:423-457`, `:685-687`; `ni_stems.cpp:218`); Collect and Export's ZIP is
built in a stage and published atomically (`media/collect_export.cpp:169-182`); freezes and recordings use
staged publication (`freeze_commands.cpp:267`, `recording_commands.cpp`); Export MIDI Clip uses JUCE's
`File::replaceWithData`, which writes a temporary file and renames it over the target
(`src/juce/ui_main.cpp:3185`). Existing tests already prove it for the render queue: "cancellation before,
during and before publication leaves no file or stage" and "callback failure produces no partial published
output" (`tests/test_render_queue.cpp:334-361`), and "hash mismatch leaves no partial zip"
(`tests/test_collect_export.cpp`). The audio-files gap list reached the same verdict (its d12).

### Checks

| When | Head | Mode | Result |
|---|---|---|---|
| 23:10 | `d0ec0adef` (merge only) | all | **both builds failed**: C2248 `StoreFileSave::data_` at `project_files.cpp:1110-1111` (N1). No tests ran. |
| 00:49 | `08c3775c6` (N1 fixed) | all | Both builds passed (warnings as errors). Window: 4 of 4 suites passed. Core: 286 of 291 passed (one skipped, `adi_loudness_ffmpeg_tests`), 5 failed, none in this chain's code: `adi_link_playback_tests` (tempo/seek repair lines), `adi_scan_cache_tests` ("reliable changed stamp still retires only the typed automatic block during refresh"), `adi_recording_commands_tests` ("recording did not finish"), `adi_ui_document_tests` ("the document timer lands the take after device loss without another audio callback", "a new Freeze publishes its cache and configured tail in one step"), `adi_library_tests` (timeout at 121 s). `adi_project_files_tests` passed (findings 1 and 3). The build PC was shared by eight sessions; the run waited 34 min for a build place and `adi_ui_document_tests` took 613 s. Rerun alone below. |
| 01:42 | `107ee9219` | all, core filtered to the six suites above | Both builds passed. Window: 4 of 4. Core: `adi_ui_document_tests` (with the new `projectBackupRevision`) and `adi_recording_commands_tests` passed. Failed: **`adi_project_files_tests`, my test's fault**: the premise read `SELECT name FROM project` on the plain copy with `execAndGet`, and the copy had no project row at all (the whole fixture was still in the WAL), "No row to get a column from". Fixed in `8b5709e15`. Also failed again: `adi_link_playback_tests` (same lines), `adi_scan_cache_tests` (other lines: "four cold children are concurrently alive at the gate"), `adi_library_tests` (timeout; CMakeLists notes this suite's worker runs at background priority and took 137 s beside busy suites). |
| 01:58 | `8b5709e15` | core, filter `adi_project_files_tests\|adi_link_playback_tests` | **2 of 2 passed**: `backupWhileEditsAreWritten` passes; `adi_link_playback_tests` passes alone, so its failures above were load. |
| 02:56 | `8b5709e15` | all | Both builds passed. Core: **288 of 291 passed** (one skipped), 3 failed: `adi_ui_document_tests` "opening yields to the owner between slow plug-in loads" (the line the review's log already saw fail under load in another slot), `adi_scan_cache_tests` "four cold children are concurrently alive at the gate..." and "four warm probes reuse...", `adi_agent_log_tests` "all three child writers append successfully" and two more (child processes). Window: 3 of 4; `adi_ui_document_tests` failed "Freeze reports the stale capture once", "start the new Freeze: A track is already rendering." and the same opening line. The window suites passed 4 of 4 at `08c3775c6` and `107ee9219`, and nothing since touched code they run (`8b5709e15` changed only `tests/test_project_files.cpp`). `adi_project_files_tests` passed. Rerun alone below. |
| 03:30 | `417f028f1` | all, core filter `adi_scan_cache_tests\|adi_agent_log_tests\|adi_ui_document_tests` | Core: `adi_scan_cache_tests` and `adi_ui_document_tests` **passed alone**. `adi_agent_log_tests` failed again ("all three child writers append successfully": three child processes appending to one SQLite log; this chain touches no code of it, and it passed in the first full run at `08c3775c6`). Window: 3 of 4; `adi_ui_document_tests` failed one line only, "first save names the active project", with an empty error: the test's 5-second deadline ran out while the save was still running (no failure was reported), and the same line passed in both earlier window runs. Load, as far as I can tell. |
| 03:41 | `90c608b92` | ui | Window: 3 of 4; `adi_ui_document_tests` failed one line, "opening yields to the owner between slow plug-in loads". The review's own log saw this same line fail on the test-only commit `6b4ec213c` and in another slot on another branch the same evening: a timing test on a loaded PC, not this chain's. |

**State of the proof.** Every suite has passed at least once on this chain tonight; no failure repeated on
a line this chain's code runs. The failures that remain are timing lines under the shared PC's load:
"opening yields to the owner between slow plug-in loads" (window suite, 3 of 5 window runs),
`adi_agent_log_tests`'s three child processes (twice running, passed once), and earlier
`adi_scan_cache_tests`, `adi_link_playback_tests`, `adi_library_tests` (each passed alone or in an
earlier run). Owed: one `all` run on a quiet PC to see everything green together.

## Round 2

**Branch.** Round 2 works on `local/review-saving-r2`, made from `local/review-saving` at `8845aaf79`:
`local/review-saving` itself is still checked out in round 1's worktree, which this session may not touch,
so git refuses to switch to it here. `local/review-saving-r2` holds all of round 1 and continues it; take it
as the chain's local head.

`origin/main` is still `411b3a5ca`, already merged in round 1; nothing to merge.

### What was done

| Commit | What |
|---|---|
| `5171034b6` | **N6: the first save onto the unnamed song's own file keeps it.** The unnamed song lives at `<Projects>/Untitled/Untitled.adi`; the first save's chooser suggests `<Projects>/Untitled.adi`, which `songProjectFile` resolves into that same file, and `requestSaveAs` refused it ("already at this location"): the suggested name could not be accepted. The decision is now a pure function, `ui::saveAsTarget` (new `src/adi/ui/save_as_target.hpp`): needs a name, a new file, keep in place, refused (a named song onto its own file), or ask before replacing. Test `saveAsTargets` in `tests/test_ui_window_state.cpp` (core, `adi_ui_window_state_tests`), on real files, the review's smallest test included. In `ui_main.cpp` (window seat's file) the new case `keepUnnamedProjectInPlace`: plug-in states captured into the file, the unnamed state and its private-folder cleanup dropped (so closing no longer discards the song or removes its folder), Recent Projects, the window's name, and the timed backup armed. Nothing is copied: the song keeps its file, folder and media. **Decided:** `songProjectFile` stays in the window (JUCE's file comparison is case-insensitive on Windows and macOS; a `std::filesystem` copy would not be), so the test starts from the resolved file. |
| `773f1c73c` | **A recovered project is checked whole and for its audio.** Both recovery paths (`Store::restoreProjectBackup`, `backup::recover`) now go through a prepared copy marked as a recovery (`restoreProjectBackup` uses `prepareFileSave` as `recover` already did, instead of its own snapshot); `writeFileCopy` runs `verifyBackupCopy` on it after the rebase, the checkpoint and the journal change: the full `integrity_check(1)` and every audio file the backup reaches, reached from the recovered project's folder (also when it goes into another Projects folder). The error names "the recovered project". **Decided:** the recovery's `quick_check` is replaced by the full check (recovery is rare and is the song coming back); `verifyBackupImage` is gone. A file the backup itself has lost does not stop a recovery. Test `recoveriesAreChecked` in `tests/test_project_files.cpp`. |
| `5a6dfad16` | Test `songInAFolderNamedBackup` (`tests/test_project_files.cpp`): a song kept in a folder named "Backup" is not taken for a backup and gets its timed backup; the window's predicate (`backup::isBackup`, round 1's `73f55ebbc`) is what it tests. |
| `769f3566f` | **N9: a cancelled repeat of a first save leaves no copy without its audio.** When the first save is made again (the song was written while it copied) and the repeat is cancelled or fails, the copy it was replacing had its media taken back (`takeStaleCopy`), and the Status Bar said "A copy was saved". That copy is now removed by compare-and-remove on its identity (`project_document.cpp`, `advanceSave`), and the sentence is said only when a copy stays: after Save As (no media move), or where the host cannot compare-and-remove (POSIX keeps the media then too). Test `cancelledRepeatOfAFirstSave` in `tests/test_ui_document.cpp`: whatever is at the destination reaches its audio, the sentence matches what is there, and the unnamed song stays active with its sample. It holds on every timing (the repeat cancelled, or finished first); by reading, the old code fails its first check on Windows when the repeat is cancelled. |
| `79061fb5f` | **Test fix:** "first save names the active project" (`tests/test_ui_document.cpp`) waited 5 s for a background save and failed twice tonight with no failure reported, the save still running under the shared PC's load. Now 30 s, as its sibling `saveWhileTheWindowIsUsed`, with a comment: a hang guard, not a speed claim. |
| `3958e684e` | N9: a local renamed (`statusError`). |
| `ca2397304` | The N9 test now cancels the repeat once it has started: it waits until the first copy's stage folder is gone (its worker has returned), and gives the copy about 400 pages so the cancellation lands between backup steps. In the run at `79061fb5f` its fixed 50 ms wait was too short under load and it took its other path (a copy, with its audio, and the sentence: still checked, still passing). **Test fix:** "SC-430: staged Save As publishes with the warning saved alongside its result" had the same 5 s loop around a background Save As and failed under load the same way; 30 s, with a comment. |

**N9 proved.** Branch `local/review-saving-n9-proof` (`8ea160983`, proof only, never to land) is
`ca2397304` with `project_document.cpp` as before the fix. There `adi_ui_document_tests` fails exactly one
line, "cancelled repeat: a copy left at the destination reaches its audio" (1069 checks, 1 failure; it
printed "a copy at the destination, said 'A copy was saved...'"). With the fix the suite passes.

### Checks

| When | Head | Mode | Result |
|---|---|---|---|
| 03:43 to 04:51 | `8845aaf79` (round 1's end) | all | Both builds passed (validators passed). Window: **4 of 4 passed**. Core: 284 of 291 passed (one skipped), 6 failed, all timing under load: `adi_agent_log_tests` (child processes), `adi_library_tests` (timeout 123 s), `adi_clip_playback_tests` (timeout 601 s), `adi_link_playback_tests` (tempo lines), `adi_acceptance_wts01` (2a: "the input came faster than it could be written", the recording overflowed under load; 6a follows from it), `adi_ui_document_tests` "first save names the active project" (fixed in `79061fb5f`). |
| 04:52 to 06:02 | `79061fb5f` | all | Both builds passed (`ui_main.cpp`'s N6 change compiles with warnings as errors). Window: **4 of 4 passed**. Core: 283 of 291 passed (one skipped), 7 failed. This round's suites passed: `adi_project_files_tests` (`recoveriesAreChecked`, `songInAFolderNamedBackup`), `adi_ui_window_state_tests` (`saveAsTargets`). `adi_ui_document_tests` failed one line, SC-430's 5 s loop (fixed in `ca2397304`); "first save names the active project" passed. The rest is load, as at `8845aaf79`: `adi_agent_log_tests`, `adi_scan_cache_tests` (crash/timeout strike lines), `adi_library_tests` (timeout), `adi_clip_playback_tests` ("recording writer did not finish"), `adi_link_playback_tests`, `adi_acceptance_wts01` (2a recording overflow, 6a). |
| 06:03 | `8ea160983` (proof branch) | core, filter `adi_ui_document_tests` | **Failed as expected**: one line, the N9 line (see "N9 proved"). |
| 06:21 | `ca2397304` | core, filter `adi_ui_document_tests\|adi_ui_window_state_tests\|adi_project_files_tests` | **3 of 3 passed.** |
| 06:29 to 07:14 | `ca2397304` | all | A quieter PC (no wait for a build place). Both builds passed. Core: **286 of 291 passed** (one skipped), 4 failed: `adi_scan_cache_tests` ("two deadline failures reap two children..."), `adi_warp_actions_tests` ("prime Warp action audio"), `adi_agent_log_tests` (the three child writers), `adi_ui_document_tests` ("a new Freeze publishes its cache and configured tail in one step", "opening yields to the owner between slow plug-in loads"). In that run the N9 test took the path it is for: "cancelled repeat: nothing at the destination, said ''". Window: 3 of 4; `adi_ui_document_tests` failed only "opening yields to the owner between slow plug-in loads". |
| 07:15 | `bf7a7c5a0` (log only since `ca2397304`) | core, filter the four failed suites | `adi_warp_actions_tests` and `adi_scan_cache_tests` **passed alone** (load). Still failing: `adi_agent_log_tests` (same three lines) and `adi_ui_document_tests` (only "opening yields to the owner between slow plug-in loads"; the Freeze line passed). |

**State of the proof at the end of round 2.** Every suite this chain touches passes, and every line this
chain's code runs passes: `adi_project_files_tests`, `adi_ui_window_state_tests`, and every line of
`adi_ui_document_tests` but one. Two lines are left failing, neither of them this chain's:
- `adi_agent_log_tests` (three child processes appending to one SQLite log): it links `adi_control`, uses
  no `Store` and no code this chain changed (`src/adi/control/agent_log.cpp`, `scan_process`). It has failed
  in 6 of 7 runs tonight, on this chain and alone, so it is likely a fault of its own or of this PC (child
  processes started while eight checks share it), not load alone. Not investigated: outside the mission.
- "opening yields to the owner between slow plug-in loads" (`adi_ui_document_tests`, core and window): a
  timing line about plug-in loads during opening, which this chain does not touch; the review's own log saw
  it fail on a test-only commit and in another slot on another branch.
Owed still: one `all` run where both pass, on an idle PC or in CI.

Validators (schema, ops, pd, ci, parity) passed at `769f3566f`.

## Round 3

**Branch.** Round 3 works on `local/review-saving-r3`, made from `local/review-saving-r2` at `6e24ab142`
(round 2's worktree still holds `local/review-saving-r2`, so git refuses to switch to it here; the same
reason as round 2's new name). `local/review-saving-r3` holds rounds 1 to 3: take it as the chain's local
head. `origin/main` is still `411b3a5ca`, merged in round 1. `local/review-saving-n9-proof` is not landed.

### What was done

| Commit | What |
|---|---|
| `deb9d0db5` | `adi_agent_log_tests`: a failing child writer now prints which append failed and how long it took, and the parent prints each failing child's status, exit code and OS error. Diagnostics only, so the next failure on the build PC says whether it is the lock wait (`lockFile` in `src/adi/control/agent_log.cpp` gives up after 1 s) or the write itself. |
| `cad72d79b` | On `local/review-saving-n3-proof` only (never to land): the old revision, to see `projectBackupRevision` fail. See "N3 proved". |
| `69c310c69` | **Test fix:** "opening yields to the owner between slow plug-in loads" (`tests/test_ui_document.cpp`, core and window suites) compared the longest owner turn with a third of the wall time. In the full check at `6e24ab142` it printed "1220.17 ms wall, 473.95 ms longest owner turn, 22 turns, 20 loader calls": 22 turns for 20 loads, so every load had its own turn, and the longest turn was the opening or the graph (the turns that are not loads), which under the PC's load ran over 407 ms. The test was wrong in what it measured: the claim is that the owner gets its turn back between two loads. It now counts that: no turn makes more than one loader call. The times are still printed; a comment says why. |

### Checks

| When | Head | Mode | Result |
|---|---|---|---|
| 07:33 to 08:11 | `6e24ab142` (round 2's end) | all | Validators passed; both builds passed. Core: **288 of 291 passed**, 3 failed: `adi_agent_log_tests` (the three child-writer lines, 2.76 s), `adi_ui_document_tests` (only "opening yields...", see `69c310c69`), `adi_warp_playback_tests` ("prime warped project"). Window: 3 of 4, `adi_ui_document_tests` failed only "opening yields...". |
| 08:11 to 08:22 | `69c310c69` | core, filter the three failed suites | **3 of 3 passed** (`adi_warp_playback_tests` alone: load; `adi_agent_log_tests` passed in 0.74 s, so no diagnostics yet). |
| 08:23 to 08:41 | `69c310c69` | all | **Clean.** A quiet PC (core tests in 9 min, against 24 min at 07:33). Validators passed; both builds passed (warnings as errors). Core: **291 of 291 passed** (the suite skipped in earlier rounds is counted by ctest as passed). Window: **4 of 4 passed**. `adi_agent_log_tests` and "opening yields..." passed together, as round 2 asked to see. |
| 08:43 to 08:47 | `cad72d79b` (proof branch) | core, filter `adi_ui_document_tests` | **Failed as expected**, exactly the three lines that the old revision should fail: "a selection change is not an edit", "Play and Stop are not edits", "Redo comes back to the revision already backed up". The edit and Undo lines pass there too (the old revision also moved on them). See "N3 proved". |

**N3 proved.** Branch `local/review-saving-n3-proof` (`cad72d79b`, proof only, never to land) is
`69c310c69` with `backup::revisionOf` computing the revision as the window did before round 1's
`1cf654653` (`sqlite3_total_changes64` and `PRAGMA data_version`). There `projectBackupRevision` fails the
three lines above; with the fix the suite passes (the clean check at 08:41).

**State of the proof at the end of round 3.** One full check (`all`) at `69c310c69` passed every suite:
core 291 of 291, window 4 of 4. Each of this chain's fixes has a test that passes with it (the window's
half of N6 and of the "Backup" name excepted, see below: the decisions they follow are tested), and N3 and N9
each have a proof branch where their test fails without the fix. The chain is ready to land:
`local/review-saving-r3` is a fast-forward of `origin/basics/review-saving-chain` (checked:
`git merge-base --is-ancestor` holds) and does not contain either proof branch. Landing needs GitHub
(push `local/review-saving-r3` onto `basics/review-saving-chain`, then its pull request), so it waits.

## Unfinished

- **Land the chain** when GitHub opens: `local/review-saving-r3` (head after this log commit) onto
  `basics/review-saving-chain`, fast-forward. Never land `local/review-saving-n9-proof` or
  `local/review-saving-n3-proof`.
- `adi_agent_log_tests`'s three child writers: failed in 7 of 9 full or filtered runs on this PC under load,
  passed alone sometimes and in the quiet full check at 08:41. Not this chain's code. The test now says,
  when it fails, which append failed and after how long (`deb9d0db5`). My reading, not yet proved: each
  append holds the log's lock across a SQLite transaction with `synchronous=FULL`, and `lockFile` waits at
  most 1 s, polling every 5 ms; with three processes taking turns on a loaded disk, one of them can lose
  the lock to the other two for over a second, and its append fails. If the next failure prints a time
  near 1000 ms, that is it; the fix would be in `src/adi/control/agent_log.cpp` (the control seat's file):
  a longer wait, or a blocking lock with a deadline, which is fair to waiters. Not changed tonight without
  that evidence.
- From the review's "Suspected" list, still open: macOS NFC/NFD path spellings (needs a Mac), and **a
  writable project in a folder that refuses new files**. Read tonight, not built: such a project opened for
  writing fails at its first read when the file is in WAL mode (SQLite cannot make the `-wal` file; the
  store reports it as `SchemaCorrupt`) or at the switch to WAL when it is not (`SqlError`). Opening it
  read-only does not help by itself: SQLite reads a WAL file read-only only if its `-shm` and `-wal` exist
  or can be made, or if it is opened as `immutable=1` (a URI the store does not use anywhere yet). A fix
  is either (a) on a failed open for writing, check whether the folder takes a new file and if not reopen
  read-only and immutable, with a notice like finding 1's, or (b) refuse with its own plain error ("the
  project's folder does not accept new files"). I would take (b) first, it is small and true, and (a)
  only if such folders turn out to be common. Can be tested on Windows too (a deny entry for adding files
  on the folder's ACL). Built: N3, the "Backup" folder name, N6, N9.
- `keepUnnamedProjectInPlace` (N6, the window's half) has no headless test: it is in `ui_main.cpp`'s
  application class. The decision it follows is tested.
- No test makes the media check *refuse* a backup or a recovery: no real path loses a link in the rebase
  (round 1's note). It stays a guard.

## For the director

Nothing new needs you tonight; what I decided is marked **Decided** above and is engineering (no warning for
an audio file the song itself has lost; the full integrity check for backups and now recoveries; loop,
metronome and punch settings alone no longer start a timed backup; the first save onto the unnamed song's
own file keeps it there; a cancelled repeat of a first save leaves nothing rather than a silent copy; in
round 3, the opening test counts that each plug-in load has its own turn instead of timing the turns).
Strike any of them. The review's own three questions stand (its log, "For the director": the
sentence for a write-protected song; what a save does when you keep working; backups and a clock set back,
"3b" or "3c").
