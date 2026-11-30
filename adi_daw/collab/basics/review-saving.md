# Review of saving: log

A review, with proof, of saving: creating, saving, opening and closing a project, the folder per song,
backups on a timer, snapshots, session copies, quitting without saving, and opening a project written by
an older version. A finding counts only when a headless test reproduces it.

- Code: branch `basics/review-saving-chain` (one chain, no pull request).
- This log: branch `basics/review-saving-log`, file `adi_daw/collab/basics/review-saving.md`.
- Checks run on the build PC (MSVC Debug, warnings as errors). Linux and macOS run later in CI.
- The findings carry no register id: none was taken. They are numbered here only (finding 1, 2, 3).

## Round 1 (28 November 2026)

Started from `origin/land/basics-1128c`; `origin/main` took that stack in during the round and was merged
into the chain (`8e68fa122`).

| Finding | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| 1. A project file the system protects from writing cannot be opened: "Cannot open project: sql error" | `basics/review-saving-chain`: test `6b4ec213c`, fix `da8dfc619` | `src/adi/store.cpp` (engine seat's file): SQLite opens such a file for reading even when asked to write, and entering WAL mode then failed the whole open. The store now opens it read-only, as it does a project of an unsupported major; an exclusive open for writing still refuses. `src/adi/ui/project_document.cpp` (window seat's file): the open notice says "This project's file is write-protected, so it opened read-only. Use Save As to keep your changes." Save As from it gives an editable project. | Tests `writeProtectedSource` in `tests/test_project_files.cpp` (core) and `writeProtectedProject` in `tests/test_ui_document.cpp` (window suites). **Slot check: see "State of the proof" below.** | see below |
| 2. Save As and the first save fail when anything is written to the project while the worker copies it: a click that moves the selection, Play or Stop, an edit. The message was "Save As failed: copy saved but the original project changed before switching", a stale copy stayed at the destination, and trying again met "already exists". The window stays in use during a save (the progress window is not modal), so on a large project this is easy to do. | `basics/review-saving-chain`: test `6b4ec213c`, fix `e0fb0f7d6` | `src/adi/ui/project_document.cpp`: when the adoption is refused for that one reason, the document makes the copy again over exactly the stale copy (by its file identity), at most twice more (`SaveJob::repeatsAllowed`), so the save carries what was done while it ran. Past the bound it fails as before. `src/adi/project_files.cpp`, `src/adi/store.hpp` (engine seat's files): `StoreFileSave::takeStaleCopy()` says whether the refusal was that reason, hands over the copy's identity, and takes back the media a first save published, so the song's folder holds each file once. The store's own refusal is unchanged (`stagedFileSaves` still proves it). | Test `saveWhileTheWindowIsUsed` in `tests/test_ui_document.cpp`: a first save with a selection change, then a Save As with Play and a rename, each before the owner can adopt. Also changed: the last part of `largeProjectSaveResponse` (it expected the failure); that function runs only by hand (`--large-project-save-only`), no check runs it. **Slot check: see below.** | see below |

## Round 2 (28 November 2026, a second session from about 17:30)

The chain is checked out under a local name in this session's own worktree (the first session's
worktree still holds `basics/review-saving-chain`); pushes go to `origin/basics/review-saving-chain`.

| Finding | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| 3. A clock set back sends the newest backup to the Recycle Bin. The ten kept are chosen by the UTC time stored in each copy (ADR-0213 d4), so a backup written after the clock went back carries the earliest time, is the eleventh, and was offered for the bin the moment it was written. A dual-boot PC whose two systems disagree about the hardware clock does this at every boot. | `basics/review-saving-chain`: test `0cbf0d5ae`, fix `ff10e56e1` | `src/adi/project_files.cpp`, `src/adi/project_backup.hpp` (engine seat's files): `backup::expiredBackups(project, writtenUtc)` takes the stamp just written; that backup counts as one of the ten and is never offered. `backup::write` passes it; `src/juce/ui_main.cpp` (window seat's file) passes it on the synced-project path. The order (d4) is unchanged. Limit: while the clock stays behind, the backup written one turn before is the one binned next; the real cure is under "For the director" 3. | Test `backupsAfterTheClockGoesBack` in `tests/test_project_files.cpp` (core): ten backups an hour apart, then one an hour before the first; then one more through `Store::writeProjectBackup`. **Slot check: owed, see "State of the proof".** | not proved yet |

### State of the proof

The build place (slot 12) was held by a warm-up of the base for an hour (it ended with one failure that
is not this chain's: `adi_decode_space_tests`, "cold progressive worker fully decodes the valid compact
constant stream"; the same suite passed in the next run, so it looks like a timing fault under load).

**Done at 16:47:** head `8e68fa122`, mode core: MSVC Debug build with warnings as errors, then
291 of 291 tests passed (`adi_project_files_tests` with `writeProtectedSource` among them).
**Done at 16:57:** the window build of the same head compiled. Its suites were still running when this
line was written. What is owed, in this order:

1. `bash /d/adibuild-tools/slot.sh run 12 origin/basics/review-saving-chain all` and wait: both fixes are
   in, everything must pass. The new tests are the four named above.
2. The proof that the tests fail without the fixes: the test commit alone is `6b4ec213c`. Run the same
   check on it (at head `8e68fa122` it is `origin/basics/review-saving-chain~3`; if the script refuses
   that form, push `6b4ec213c` under a throwaway branch name) and expect exactly these failures:
   `adi_project_files_tests`: "a write-protected project opens read-only instead of failing";
   `adi_ui_document_tests`: "save in use: a click that moves the selection while the first save copies
   does not fail it" and "write-protected: the project opens".

Until step 1 passes the two rows are **not proved**; they were written from a careful reading only.

**Round 2.** At 17:03 the first session started step 2 on `origin/basics/review-saving-proof` (=
`6b4ec213c`); at 17:47 it was still "waiting for a build place". Finding 3's test commit alone is pushed
as `origin/basics/review-saving-proof3` (= `0cbf0d5ae`): a core check filtered to `adi_project_files`
must fail exactly "clock set back: the backup just written is not offered to the Recycle Bin" and "clock
set back: the oldest of the other backups is offered instead". Step 1 now covers finding 3 too.

**Step 2 done at 20:10** (it waited 2 h 43 min for a build place): `6b4ec213c`, mode all, core filter
`adi_project_files_tests`. Both builds passed with warnings as errors. Failures, as expected:
`adi_project_files_tests` "a write-protected project opens read-only instead of failing";
`adi_ui_document_tests` "save in use: a click that moves the selection while the first save copies does
not fail it" and "write-protected: the project opens". One more failed in the same suite, "opening yields
to the owner between slow plug-in loads": not this chain's; the same line failed in slot 6 on another
branch the same evening (a timing test under a loaded PC). So the tests of findings 1 and 2 fail without
their fixes. **Step 1 started at 20:11** on `origin/basics/review-saving-chain` at `ff10e56e1`, mode all.

## Suspected, not proved

- (Round 2: this one now has a test and a fix, finding 3.) **A clock set back sends the newest backup to the Recycle Bin.** `backup::expiredBackups` keeps the ten
  with the latest stored UTC time (ADR-0213 d4: "ordered by a UTC time stored in each copy, so a clock
  that goes back an hour overwrites nothing"). Nothing is overwritten, but a backup written after the
  clock went back carries the earliest time, so it is the eleventh and is binned at once, and so is each
  one after it until the clock passes the old times. Read in `src/adi/project_files.cpp`
  (`projectBackups`, `expiredBackups`); no test written. A dual-boot PC whose two systems disagree about
  the hardware clock does this every boot.
- **A writable project file in a folder that refuses new files** (POSIX: a directory without write
  permission) still fails to open as "sql error": SQLite cannot create its journal. Finding 1 covers only
  the file SQLite itself reports as read-only. Not reproduced: needs a non-root POSIX run.
- **The first Ctrl+S cannot keep the name "Untitled".** `requestSaveAs` in `src/juce/ui_main.cpp` maps
  the chosen `Untitled.adi` in the projects folder to `Untitled/Untitled.adi`, which is the open project,
  and answers "The current project is already at this location"; the project stays unnamed. In the
  application's own file, which no headless test reaches.
- **When a save made again cannot start or is cancelled (finding 2's fix)**, the stale copy stays at the
  destination; for a first save its media were already taken back, so that leftover file would open with
  its samples missing. The open project is untouched. Not reproduced.

Added in round 2:

- **A song whose own folder is named "Backup" never gets a timed backup, and nothing says so.**
  `requestProjectBackup` in `src/juce/ui_main.cpp` turns the schedule off when
  `store().path().parent_path().filename() == "Backup"` (meant for a backup opened from its song's
  Backup folder). `backup::prepare` already refuses a real backup by its stamp (`backup::isBackup`), so
  the name test only catches songs kept in a folder of that name (an external drive's "Backup" folder,
  say). Suggested fix: test `backup::isBackup(store)` instead. In the application's own file, which no
  headless test reaches; a test needs the predicate moved into `src/adi/ui/project_backup_schedule.hpp`.
- **Timed backups follow any write, not only an edit.** The schedule's revision is
  `sqlite3_total_changes64` plus `PRAGMA data_version` (`queueProjectBackup`), and a selection change,
  Play or Stop also write to the project (finding 2 depends on that). So a session spent only listening
  and clicking writes a backup every ten minutes, and after 100 minutes the ten kept are copies of the
  same state, the earlier distinct ones gone to the Recycle Bin. Not reproduced: the revision is read in
  the application's file. If it holds, the revision should be the undo head and op count (as
  `DailyHistorySnapshots` uses), not the raw change counter.
- **macOS: a project path spelled in another Unicode normalization than its stamp.** `readOwnedBackup`
  compares the stored `backup_origin` byte for byte with `project.filename()`. A name with an accent,
  opened once by an NFC path and once by an NFD one (Recent list, Finder, command line), may stop
  matching its own backups. Needs a Mac to try.

## For the director

1. **Finding 1 adds one sentence a user sees**, in today's Status Bar notice at open: "This project's
   file is write-protected, so it opened read-only. Use Save As to keep your changes." Live opens a locked
   Set and asks for another name when saving. Recommendation: keep it; change the words if you wish.
2. **Finding 2: what a save does when you keep working while it copies.** Before: the save failed and
   said so. Now: the copy is made again (up to twice more) and the save succeeds with what you did.
   Choices: **(a)** as built; **(b)** as Live: the window takes no input while a save runs, so nothing can
   change under it; **(c)** as before: refuse and say so. Recommendation: (a). It loses nothing, and (b)
   would also stop Play during a long save.
3. **Backups and a clock set back** (first line under "Suspected"): ADR-0213 d4 rules the order by stored
   time. Choices: **(a)** leave it; **(b)** never bin the backup just written; **(c)** order backups by
   the project's own edit count stored in each copy, time second. Recommendation: (c), after a test
   proves the fault; it needs a ruling because d4 names the order.
   **Round 2:** (b) is built as finding 3, because it keeps d4's order and only stops the newest backup
   being binned. It leaves this: while the clock stays behind, each new backup is kept and the one written
   just before it is binned next, so the ten kept are the nine from the "future" plus the newest. (c)
   would fix that and still needs the ruling. Reply: "3c" to build it, "3b" to keep only what is built.

## For the next session

- First: the two slot checks under "State of the proof". If the full check fails to compile, the new
  code is in `store.cpp` (one block in `openWithLease`), `project_files.cpp` (`takeStaleCopy`, two fields
  on `CopyState`, the constant `kSourceChangedBeforeSwitch`), `project_document.cpp` (`startCopy` in
  `advanceSave`) and the two test files.
- Then write the test for the clock set back (core: `tests/test_project_files.cpp`, beside
  `automaticProjectBackups`: ten backups at T+1..T+10, one at T-5, expect it not in `expired`).
- Read and not faulted this round: `project_files.cpp` whole (copies, Save As, first save and its media,
  backups, restore), `store.cpp` open and migration, `project_document.cpp` open and save, the backup
  schedule, the untitled life cycle in `ui_main.cpp`.
- Not read yet: `history*.cpp` (snapshots, daily versions, compaction), `media/collect_export.cpp`,
  `media/publish_file.cpp` beyond `replaceFile`, recording recovery, `ui_backup_trash.cpp`.

## Round 4 · 30 November 2026

**Owner.** The basics-project session owns `basics/review-saving-chain` from `e45483620`. The older round-three record is in `adi_daw/collab/local/review-saving.md` at that head. It reports 291/291 core and 4/4 window suites on the Windows build PC at `69c310c69`. This round follows Gemini’s 28 November Review 2, Saving F1–F3 and claims 1a–1c. [Round 3](https://github.com/arieladi/Adi/blob/e454836209181b99868ce6797213ef24fec14e87/adi_daw/collab/local/review-saving.md) · [Outside review](https://github.com/arieladi/Adi/blob/dd80908a20c8fab123225a64ae11775b7f99f13b/adi_daw/collab/gemini.md#2026-11-28--review-2-read-only-audit-of-basicsreview-undo-basicsreview-recording-and-basicsreview-saving)

| Review finding | Test on the published behavior and result | Change and ownership |
|---|---|---|
| F1 · A write-protected WAL file without its shared index | `adi_store_tests`, run as an ordinary Linux user. The file already opened read-only and exposed its committed WAL rows when its directory accepted the shared index. The review’s blanket claim was wrong for that case. Denying journal creation reproduced the misleading errors on a protected WAL and on a writable project in a protected folder. | `55990e37f`, engine `store.cpp` and `store.hpp`. The user gets a direct folder diagnosis and one action that keeps the database and WAL together. If a VFS rejects the write-open request outright, the ordinary opener tries SQLite’s read-only connection. SQLite continues to read its own WAL. |
| F1 · Ctrl+S on a read-only project | A real ADI window opens the generated protected project. `run_read_only_save_probe.py` under Xvfb sends Ctrl+S and identifies the dialog by title. The baseline opened `Take Snapshot`. On `729bb220` the same probe opened `Save ADI project as`. | `d5fbc01de`, window `ui_main.cpp`. Save uses the existing Save As chooser for a read-only project. The write-protection notice stays as built. |
| F2 and 1a · Failed first save leaves audio | `failedFirstSaveRollsBackPublishedMedia` forces another writer to take the final database name after the audio publishes. The prior Linux branch left the take behind. The test also checks the competing file and the source take. | `b73a643a1`, engine-win `media/publish_file.*`. POSIX rollback captures the named file in a private directory, verifies the captured identity and removes only the owned object. |
| F2 and 1a · Failed Collect All and Save leaves audio | `adi_collect_export_tests` forces a database failure after collection publishes audio. Existing audio survives, the copy must disappear, and the next Collect uses the available name. The prior branch left files behind. Direct rollback tests cover missing paths, different identities, hard links and symlinks. | Same POSIX rollback fix, through the existing `PublishedRollback` caller. A foreign replacement is preserved. |
| F2 · The retry removes audio before it can start | `firstSaveRetryKeepsPublishedAudio` takes the first copy's exact identity and fails retry preflight with a prepared SQLite statement. The bare POSIX stub hid the symptom. Linux proof `e452daa8` replays only `b73a643a1` on the `f554d713` test baseline. Both early-deletion checks then fail, and the old destination no longer resolves its audio. The existing N9 cancellation check also stays. | `636fefe34`, engine file saves and window `project_document.cpp`. The old copy keeps its audio while a retry is prepared, cancelled or refused. A retry reuses only verified same-content media it owns. |
| F2 · FAT, exFAT or network destination refuses replacing rename | `firstSaveRetryKeepsPublishedAudio` injects `operation_not_supported` from the replacing rename. The original test failed to publish. The success checks require the new edit, a playable database and one copy of the unchanged audio. | `751804288`, engine and engine-win. Once the retry is fully staged and synced it can clear its exact stale image and publish with no replacement. A new occupant wins. The open source and its audio survive a later publication failure. The exception is restricted to the save's own stale copy. |
| F3 · Two backups have the same UTC | `rotationProtectsOnlyThePublishedBackup` forces repeated UTC, including the synchronized write path. Both assertions failed on the old timestamp exemption. | `eb11e134c`, engine backup files and window backup dispatch. Retention reserves the single path actually written. |
| F3 · 3c edit order after a backwards clock | `rotationFollowsProjectEditsAcrossClockChanges` writes three distinct edits under a backwards clock, checks a legacy stamped backup, Undo, same-progress UTC ordering and a later edit after compaction. The original order dropped newer edit states. | `6deecc8fa`, engine backup metadata. Order uses saved project-edit progress, the highest committed non-ephemeral edit sequence, then stored UTC and the existing deterministic file order. Older copies derive the same value from their saved journal. Ten copies are retained. |
| 1b · Format major zero and newer exclusive writes | `adi_store_tests` gave projects a valid application id and version 0, 999 or a negative version. Eight refusal assertions failed, including exclusive opens on newer formats. | `cea229f9b`, engine Store. Unsupported older majors are refused. Newer major files retain their ordinary read-only path, and a newer minor retains its ordinary writable path. The exclusive headless writer refuses both newer cases. |
| 1c · Unicode paths in backup recycling and closing Untitled | `unicodeProjectRetention` takes the window’s dispatch path for a genuine Unicode backup and a modified Untitled song, then reloads Open Recent. It passed on the baseline Linux shell suite. The peerless test contradicts the Unicode decoding claim. It performs the actual conversion on both paths and substitutes only the system recycler. | `681e97d39` exposes the existing window dispatch for the tests. It preserves JUCE’s UTF-8 path conversion. |
| 1c · Lease through the Recycle Bin move | The peerless test verifies the exclusive lease stays through dispatch, refuses a competing open and is released afterwards. `adi_ui_shell_tests --native-backup-trash` compares real Windows recycling with and without the lease on generated copies. The native control and the held-backup test both confirmed actual recycling on Windows Server 2025 for `e6bed047`. The review was wrong about the lease on this host. [Native proof](https://github.com/arieladi/Adi/actions/runs/46420113479/job/141852785286) | The test covers the existing dispatch with the exclusive lease held through the recycle call. |

**Integration.** `0a9dea960` merges `origin/main` at `787c4ebe3`. The merge retains main’s open-editor snapshot projection, default-template recovery, export guards, and backup identity checks. The backup and recovery paths also validate their rebased media links. The closed database gets one cancellable SQLite check. Main’s 4 MiB budget applies to timed backups, and recoveries get the full index check. The first integrated Linux run exposed a wrong file count in the new collection fixture. `729bb220` counts its intentionally unrelated fourth file and checks its contents.

The first complete Linux pass at `729bb220` was 383/386. `adi_migrate_tests` required the existing safety-copy failure for older projects in protected folders. `e22a81e31` preserves that diagnostic before mutation. `adi_slot_recording_commit_tests` and `adi_recording_commands_tests` expected the POSIX stub to retain the named WAV. `e6bed0470` checks that rollback removes the verified public file, preserves the private take byte for byte and retains the competing edit or slot occupant. The first macOS run reproduced the same three failures, with 383 passing and the ffmpeg suite skipped. [First macOS job](https://github.com/arieladi/Adi/actions/runs/46414632811/job/141834052599)

The first Windows build stopped in the Windows-only retry path with MSVC C2660. `8dd50b59` passes the validation callback through the required lease API and rechecks the destination with the deletion handle pinned. [First Windows job](https://github.com/arieladi/Adi/actions/runs/46414632811/job/141834052964) The next Windows job passed all three targeted saving suites and the actual native recycle probe. Its all-target build hit LNK1140 and LNK1180 on symbol databases and runner disk space. The first exact-head Windows job also ran out of disk while growing incremental linker files. The follow-up disables symbol generation and incremental linking while retaining Debug and MSVC warnings as errors. [Windows retry and recycle proof](https://github.com/arieladi/Adi/actions/runs/46416772256/job/141841363880)

**Test baselines.** Linux Clang 20/libc++, Debug, JUCE, Pd and warnings as errors, as uid 1000. The test-first head `f554d713` built. Its three selected core suites reproduced 10 Store, 7 project-files and 9 Collect/export failed checks. The two selected window suites ran. `adi_ui_shell_tests` passed, and `adi_ui_document_tests` failed one check for the duplicate sample after retry. The separate native Linux Ctrl+S probe failed at the expected dialog choice. The POSIX-rollback-only proof `e452daa8` ran 199 project-file checks with nine expected failures, including the early deletion and incomplete copy.

**Full checks after the fixes.**

- Linux, exact `e6bed047`. Clang 20/libc++, Debug, JUCE and Pd, acceptance enabled, warnings as errors. All 8 targeted suites and the native Xvfb Ctrl+S check passed. The full `ctest -LE performance` run passed **386/386** in 827.79 seconds.
- Windows Server 2025 x64, exact `e6bed047`. MSVC 19.52, Debug, JUCE and Pd, acceptance enabled and warnings as errors. All three targeted suites passed, and the native probe confirmed that both generated files reached the Recycle Bin. Full headless CTest selected **391**. **390 passed**, `adi_loudness_ffmpeg_tests` skipped, zero failed in 1376.35 seconds. [Native Windows job](https://github.com/arieladi/Adi/actions/runs/46424606055/job/141868227272)
- macOS 26.7.2 arm64, exact `e6bed047`. Apple Clang 21, Debug, JUCE and Pd, acceptance enabled, hardened libc++ and warnings as errors. Full headless CTest selected **387**. **386 passed**, `adi_loudness_ffmpeg_tests` skipped, zero failed. [Native macOS job](https://github.com/arieladi/Adi/actions/runs/46420113479/job/141852785832)

### For win

- The save-while-working retry and the write-protection sentence follow your readings. The remaining wording and interaction choices still belong to the director.
- The 3c implementation follows your instruction. ADR-0213 d4 still records the older UTC-first ruling pending the director’s decision.
- The unsupported replacement test injects the filesystem response. A physical FAT/exFAT or SMB check remains available on the Windows build PC if you want a storage-specific confirmation.

**PR requested** `e6bed047047aafef080509be57498edd03541da0`
