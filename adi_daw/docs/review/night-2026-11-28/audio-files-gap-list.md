# A song's audio files: ADR-0271 against the code

Written 28 November 2026 from the local repository only (GitHub closed, nothing built or run).
ADR-0271 read on `origin/win/adr-0269`; all code, tests and the plan read on `origin/main`;
the saving review read on `origin/basics/review-saving-log`.

## Summary (for the director)

1. ADI never deletes a song's audio today. Undo of a recording or an import removes the clip, not the
   file; no Undo step, compaction or command deletes one. What ADR-0271 adds is the other half: a trash
   inside the song, so the disk is not filled for ever. That needs one new piece: a list of the files
   still in use.
2. Much is already so: files known by their hash; a moved file found only by that hash; recordings
   in Samples/Recorded at the audio device's rate; exports and freezes written under a temporary name;
   backups that include the newest edits; a single-file mode in synced folders; the Undo cap not
   counting audio.
3. Missing: the trash and its Empty command; "hash pending" (import waits for the hash today);
   a free-space check before recording; keeping a take's audio when the disk fills; writing a slow-disk
   gap into the take; marking clipped samples; the package (today's Collect and Export ZIP is half of it).
4. Three things to decide. Copying imports by default is not what Live does (ADI's own setting says
   "never, as Live"). A package that carries Undo's files clashes with ADR-0258 d8 ("a copy sent to
   someone leaves the history out"). ADR-0258 d13 (a sample changed outside ADI plays its new content)
   clashes with "found again only by verified hash".
5. A fault found by reading: Collect All and Save copies every file again into `audio/`, even
   recordings already in the song's Samples/Recorded. So the song holds two copies (ADR-0271 d3 says one).
6. Nine pieces of work, in order, below. The first two (the list of files in use, then the trash) come
   before everything else.

---

## 1. What I read, and what I did not

Read in the code (origin/main unless named):

- media core: `adi_daw/src/adi/media/media_ops.{hpp,cpp}`, `blake3.*`, `collect_export.*`,
  `publish_file.hpp`; the media ops' registration `src/adi/ops_catalog.cpp:2378-2383`;
  the table `docs/format/schema.sql:808-843`.
- saving and folders: `src/adi/project_files.cpp` (first save, Save As, backups, Collect All),
  `src/adi/store.cpp` (synced folders), `src/adi/project_backup.hpp`.
- import: `src/adi/material_commands.cpp`, the setting in `src/adi/settings/registry.cpp:416-423`.
- recording: `src/adi/engine/audio_recording.{hpp,cpp}`, `src/adi/recording_commands.{hpp,cpp}`,
  `src/adi/ui/project_document.cpp` (start and finish of a take).
- freeze and bounce: `src/adi/freeze_commands.cpp`, `src/adi/material_commands.cpp:385-400`.
- export: `src/adi/render/queue.cpp:415-457`.
- history: `src/adi/history_archive.cpp` (compaction), `history_compaction.hpp`, `history_content.cpp`.
- playback rate conversion: `src/adi/engine/clip_playback.cpp:372-408`.
- tests listed under each decision; the review log `adi_daw/collab/basics/review-saving.md` on
  `origin/basics/review-saving-log`.

Not read: the window code that shows any of this (ui_main.cpp beyond the backup lines), the stem
importers in full, `publish_file.cpp` beyond its header, recording recovery's plan code beyond the
entry points. Nothing was built or run, so every "the test passes" below means "a test of that name
exists", not that I saw it pass.

---

## 2. The fourteen decisions against the code

Each row: what the code does today, the gap, the change, its size (S small, M medium, L large) and its
test. Line numbers are on `origin/main`.

### d1. Trashed files are removed only when the user empties the trash; purge by age a setting, off

- **Today (read in the code).** There is no song trash. No code deletes a media file that a song refers
  to: the op that drops a media row is described as "Unlink unreferenced media without deleting files"
  (`ops_catalog.cpp:2380`), and a search of `src/adi` for `fs::remove`, `remove_all` and
  `removePublishedFile` finds removals only of private stages, caches, failed publications and the
  Untitled folder after a first save (`project_files.cpp:1333-1347`). The only "trash" is the system's
  Recycle Bin, used for old timed backups (`src/juce/ui_backup_trash.cpp:72-105`, ADR-0213).
- **Gap.** The trash folder, the Empty Trash command, the age setting.
- **Change.** A folder inside the song (its name is a word to settle, see Open questions), a command that
  lists its size and empties it, and a setting `files.trashPurgeDays` (0 = off, the default). Emptying
  is the one place that deletes, and it deletes only files that are still unreferenced at that moment
  (re-check against the list of d8, since a Redo may have brought one back).
- **Size.** S once d8's list exists.
- **Test.** Headless, core: files moved to the trash stay until Empty; Empty refuses a file that became
  referenced again; with the age setting off nothing is removed after a simulated month; with it on,
  only files older than the age are removed.

### d2. Imports copied into the song's folder by default; "use in place" for large libraries

- **Today (read in the code).** An import is used in place. `capturedPaths` stores a path relative to
  the song, or an absolute hint for a file outside it (`media_ops.cpp:52-62`). A copy is made only when
  the setting `files.copyImportedMedia` is "always"; its default is "never", and its text says
  "Default: never, as Live (ADR-0203)" (`settings/registry.cpp:420-423`). The copy goes to
  `audio/import-<id>-<16 hash characters>.<ext>` (`material_commands.cpp:184-198`), not under the
  sample's own name. Bounces always copy in (`material_commands.cpp:394`). Recordings always land in
  `Samples/Recorded` (`recording_commands.cpp:51-53`). Freezes land in the song folder
  (`freeze_commands.cpp:159`). So "recordings and renders always go into the song's folder" is
  already so.
- **Gap.** The default; the name of the copy; the folder (`audio/` versus Live's layout of
  ADR-0258 d2); "use in place" named in every check before a move (no such check exists yet; it is
  part of d6).
- **Change.** Flip the default to "always" only if the director confirms it over Live (see
  "For the director", A). Copy under the sample's own name with the same clash suffix that Collect
  uses (`publishCollectedMedia`, `project_files.cpp:440-483`). Folder per choice B.
- **Size.** S for the default and the name; the "named in every check" part is in d6.
- **Test.** Headless: an import from outside the song lands as a copy with its own name; a second import
  of the same content makes no second copy (d3); with "use in place" the file is not copied and the
  package check (d6) lists it.

### d3. One copy for each song; a file used many times is stored once, by its hash

- **Today (read in the code).** Inside the project's table a hash appears once: a unique index on
  `hash_blake3` (`schema.sql:841-842`), and an import of content already present reuses that row
  (`media_ops.cpp:334-344`). On disk it is not always one copy:
  - **Collect All and Save copies every referenced file into `audio/`**, with no test of whether the file
    is already inside the song (`project_files.cpp:1418-1446`). A recording in `Samples/Recorded` is
    copied to `audio/` and its row rewritten to point there; the original stays. Result: two copies.
    *Read in the code; no test asserts it either way. My inference of the result.*
  - A copied import takes an id-and-hash name (above), so a later Collect cannot recognise it by name
    and keys only by hash; that part is fine.
- **Gap.** Collect must keep a file that is already inside the song where it is.
- **Change.** In `collectAllAndSave`, a source whose resolved path is inside the project folder (after
  `weakly_canonical`, as `UntitledMedia::relocate` does at `project_files.cpp:133-134`) keeps its
  location; only outside files are copied.
- **Size.** S.
- **Test.** Headless, core, in `tests/test_collect_export.cpp`: a project with one recording in
  `Samples/Recorded` and one outside file; after Collect All the song folder holds exactly two audio
  files, and every row resolves.

### d4. Frozen and bounced audio are kept files, never evicted; a frozen track plays without its plug-in

- **Today (read in the code).** Freeze results are ordinary media rows, files named
  `freeze-<hash>.wav` in the song's root (`freeze_commands.cpp:159`), published atomically
  (`freeze_commands.cpp:243-288`). Nothing evicts them. The only evicting code is the decode cache
  (`audio/decode.cpp:604-622`) and the analysis cache (`media/analysis_cache.cpp:211`): what can be made
  again, as d4 says. A frozen group opens and plays with its plug-ins missing: test "cached group opens
  without original files/plugins" in `tests/test_freeze_group.cpp` (around line 157).
- **Gap.** None in behaviour. TM-FC-03 still wants renders out of the song's root (Live keeps them under
  Samples/Processed/Freeze; *my reading of Live, not checked against Live 12 here*). The recipe key of
  TM-FC-03 is not built; today a freeze reuses by content hash only (`mediaByHash`,
  `freeze_commands.cpp:150-158`), which deletes nothing.
- **Change.** When d8's list is built, freeze and bounce files count as referenced like any other media
  row (they are rows, so this is automatic). A single-track frozen test without plug-ins, beside the group
  one. Moving freeze files to a folder is TM-FC-03's, with choice B.
- **Size.** S.
- **Test.** Headless: a frozen single track opens with a loader that returns no plug-in and plays its
  frozen audio; d8's list contains its freeze file.

### d5. Takes at the device's rate, without loss, converted for playback and in renders; renders at the project's rate; clipped input samples marked

- **Today (read in the code).** The take's rate is the engine's rate, which is the device's:
  `spec.sampleRate = lround(engineRate_)` (`project_document.cpp:3589`), and `engineRate_` is the rate
  the device was prepared with (`project_document.cpp:3088-3090`). The file is written at that rate,
  in the bit depth chosen (Float32 by default, `audio_recording.hpp:56-57`). Playback converts a source
  at another rate with libsamplerate's best sinc, or a dedicated 44.1-to-48 kernel
  (`clip_playback.cpp:372-408`). The export's default rate is the project's stored rate
  (`ui_shell.cpp:4816-4817` takes `current->sampleRate`, which is `project.sample_rate`,
  `engine/snapshot.cpp:277`); the user can change it in the export dialog, as Live's.
  Nothing marks clipped samples (no detection found in the recorder or the take commands).
- **Gap.** The clip marks. Whether a render converts once only (d14's eighth test) is not shown by any
  test I found. The rate a freeze renders at comes from `spec.session.sampleRate`
  (`render/freeze_capture.cpp:216`); where the caller takes it from I did not settle.
- **Change.** In the recorder's writer thread (not the callback), count samples at or above full scale
  per channel and keep their ranges; store them with the take (a small table keyed by media id, or a
  sidecar; an engineering choice) so the Clip View can show them. What the mark looks like is for a
  picture.
- **Size.** M (the counting is S; the storage and the Undo behaviour of the marks make it M).
- **Test.** Headless: a take fed a known signal with three clipped runs reports exactly those three
  ranges; a take with none reports none. The one-conversion test is in section 3.

### d6. A song is moved by a package: a consistent copy, every file, hashes and facts, the plug-ins, verified; Undo's files included by default with the size shown

- **Today (read in the code).** `media::collectExport` (`media/collect_export.cpp:138-187`) is half of
  this: it opens the source read-only, takes a consistent copy with or without Undo history
  (`keepUndoHistory`, default off, as ADR-0258 d8), extracts and collects every file the copy refers to
  (pool and every history branch, `project_files.cpp:228-289` and `1403-1408`), runs `checkProject` on
  the copy, folds its side file, writes a ZIP (database plus `audio/`) and publishes it atomically. Each
  collected file is hash-checked (`project_files.cpp:442-466`). With the history left out
  (`prepareSharedCopy`, `project_files.cpp:301-344`) only files the present state refers to are
  carried.
- **Gap.** No list of hashes and facts in the package; no list of the plug-ins it uses; the ZIP is not
  re-read and verified after writing; no size shown before; no "present state only" choice beside the
  default; no check that names files used in place (d2). The default for history is the opposite of
  d6's (choice C).
- **Change.** Extend `collectExport` rather than write a second one: add a manifest file (each file's
  path in the package, hash, size, rate, channels, frames; the plug-ins by id, name, format and version,
  as ADI already records them for a device); a dry run that returns the total size of the present-only
  and with-history packages; a verify pass that reopens the finished ZIP, hashes each entry against the
  manifest and opens the database with `checkProject`. Leave out what can be rebuilt (peaks, decode and
  analysis caches; the peaks column could be cleared in the copy).
- **Size.** L.
- **Test.** Headless: package a project with one recording, one outside file, one frozen track and one
  plug-in; unpack into an empty folder on a "clean machine" (a temp folder, no plug-in loader, no
  caches); it opens, `checkProject` is clean, every manifest hash matches, the frozen track plays, the
  missing plug-in is named. A package with one entry altered fails verification and names the entry.

### d7. A project may sit in a synced folder or on a network drive; warn only on a real fault

- **Today (read in the code).** ADI refuses nothing there. It detects OneDrive, iCloud, `CloudStorage`,
  an `ADI_SYNC_PROJECTS` folder and network volumes (`store.cpp:73-120`) and then keeps every commit in
  the one `.adi` file (rollback journal, `synchronous=EXTRA`, `store.cpp:122-127`, `420-432`). The timed
  backup takes another path there (`ui_main.cpp:1146-1160`). But it **warns every time** such a project
  opens: "This project is in a synced or network folder ... Close it before copying it or opening it
  elsewhere" (`project_document.cpp:344-351`). One refusal exists: if the single-file journal cannot be
  set up the open fails with "could not prepare single-file journaling" (`store.cpp:353`); that is a
  real fault, so it fits d7.
- **Gap.** The always-on warning is a warning without a fault. Missing: warnings on a write that fails
  or is slow, a file changed under ADI, a lock that cannot be taken. Dropbox and Google Drive are not
  detected (only matters for the journal mode, which works either way).
- **Change.** Drop the open-time sentence; add three fault notices: a commit or publication slower than a
  threshold (measure first), the project file's identity changing under an open Store (the code already
  reads file identities, `media::readFileIdentity`), a lock refused.
- **Size.** S for the sentence; M for the three notices.
- **Test.** Headless: open a project in a folder named by `ADI_SYNC_PROJECTS`: no warning; replace the
  file under the open Store: a notice; a publish hook that sleeps past the threshold: a notice.

### d8. One rule for Undo and for removing files; unreferenced files go to the song's trash

- **Today (read in the code).** No list of the files in use exists. The parts exist: `visitPaths`
  (`project_files.cpp:228-289`) already walks every media reference in the pool, in stored history
  states and in every captured import, unlink and relink op, on every branch, active or not. Compaction
  (`history_archive.cpp:67-200`) removes old ops and names cut-off tips as branches
  ("before compaction at ..."), and touches no file. Undo of a recording or an import runs `media.unlink`,
  which drops the row only (`media_ops.cpp:269-278`); the file stays in `Samples/Recorded` or wherever
  it was. So today a take that was undone stays in reach for ever, and the disk only grows.
- **Gap.** The list; the move to the trash when compaction or a dropped branch leaves a file unreferenced;
  the size shown.
- **Change.** A function `media::referencedFiles(Store&)` built on `visitPaths` in read mode, plus: the
  files the song's own timed backups refer to (open each backup read-only; see choice D), plus the
  files held by running jobs (d10). After compaction (`compactStoredUndo`) and after a branch is dropped,
  take the set of files inside the song folder, subtract the list, and move the rest to the trash.
  Files outside the song (used in place) are never moved: only their reference goes.
  Note on the rule: `visitPaths` visits inactive branches too; d8 says "reachable branch". Since
  ADR-0269 d11 keeps Redo lines and compaction names cut-off tips as branches, every branch still in the
  journal counts as reachable, so the two agree. *My inference.*
- **Size.** M (the list S, the move and its safety M).
- **Test.** The third test of section 3 (the fuzz). Plus: undo a take, compact past it: its file moves to
  the trash, not deleted; redo before compaction: the file is still in place.

### d9. Audio does not count toward the Undo cap

- **Today (read in the code).** Already so. The cap measures the ops' own bytes
  (`history_archive.cpp:82-86`, compared at `112-114`), and audio is never inside an op. One small
  exception: an import op carries the file's overview (`peaks` is a captured column,
  `media_ops.cpp:19-22`), a few kilobytes. And the legacy embedded media of schema 1.0 stop compaction
  altogether (`history_archive.cpp:119-124`), which ADR-0127 d2 meant to remove.
- **Gap.** None that matters.
- **Change.** Optional: leave `peaks` out of the captured row (it is "regenerable; never authoritative",
  `schema.sql:829`).
- **Size.** S.
- **Test.** Existing `tests/test_history_compaction.cpp`; add: a project with a 1 GB recording stays under
  the cap and compacts normally.

### d10. A background job holds the files it reads while it runs

- **Today (read in the code).** Nothing removes files, so nothing can pull one from under a job. A bounce
  renders from a pinned copy of the project (`snapshot(store, .../"capture.adi")`,
  `material_commands.cpp:387-389`). An export checks every input file's hash at its start and again
  before publishing (`render/queue.cpp:394-421`, PLAN EX-01).
- **Gap.** Once the trash exists, its move must skip files a running job reads.
- **Change.** A small registry of running jobs and their input file paths, consulted by d8's move and by
  Empty Trash.
- **Size.** S (after d8).
- **Test.** Headless: start a bounce with a blocked render hook, compact so its source becomes
  unreferenced, check the file is not moved until the job ends.

### d11. A hash is pending or verified; play at once, hash in the background; relink by verified hash only; a name-and-size match offered, never applied; Redo checks the hash

- **Today (read in the code).**
  - The import hashes the whole file before it commits, twice (before and after reading the header,
    `media_ops.cpp:326-333`), and the material import hashes it again (`material_commands.cpp:172`, and
    `190` when copying). So a long file waits for its hash; there is no "pending" state. The table
    already allows a row with no hash yet (the partial index excludes `''`, `schema.sql:832-842`), but
    the code refuses any row whose hash is not 64 hex characters (`media_ops.cpp:48`).
  - Finding a moved file uses the hash only: `resolveMedia` tries the stored relative path, then
    `audio/<original name>`, then the absolute hint, and accepts a candidate only if its hash matches
    (`media_ops.cpp:196-220`). Relink refuses a file whose hash differs (`media_ops.cpp:385-388`). A
    name-and-size match is never applied. It is not offered either.
  - Redo does not check the hash: the op callbacks are forbidden to touch the disk ("captured payloads
    only, no filesystem access", `media_ops.hpp:70`), so Redo restores the row as it was; a changed file
    shows up later as missing when playback resolves it.
- **Gap.** The pending state; the offer; Redo's check.
- **Change.**
  - Pending: allow `hash_blake3 = ''` with a new state (a column `hash_state`, or the empty hash as
    "pending"), commit the import at once with the file's identity (`media::readFileIdentity`) and size,
    hash on a worker, then commit a `media.verify` op that fills the hash, or reports that the file
    changed. While pending, the row is never deduplicated (d3), never used to find a moved file, and a
    package (d6) refuses or hashes first. This is the costliest piece; see "hard" below.
  - The offer: when every hashed candidate fails, list files of the same name and size in the folders
    searched, for the user to pick; picking one still goes through `relinkMediaBatch`, which hashes.
    Accepting a different file is then a replacement, which is not built (see choice E).
  - Redo: check in the caller before Redo is sent (hash each file the redo would restore a reference to);
    on a mismatch, Redo still happens and the media row is marked missing, with a notice. This keeps
    ADR-0269 d10 (no undoable op reads outside the journal).
- **Size.** Pending L; offer M; Redo check S.
- **Test.** Headless: a large import appears before its hash is done and plays; the hash arrives; an
  impostor of the same name and size is refused (section 3, test 7); a file edited between Undo and
  Redo is reported missing after Redo, not played.

### d12. An export is written under a temporary name and takes its real name only when whole

- **Today (read in the code).** Already so. Exports are written in a stage and published with
  `PublishPolicy::AtomicOnly` or an atomic replace (`render/queue.cpp:423-457`); freezes as
  `publication-N.tmp` then atomic (`freeze_commands.cpp:257-268`); recordings via a staging folder
  (`recording_commands.cpp:656-704`); the Collect ZIP atomically (`collect_export.cpp:181`).
  Test: "hash mismatch leaves no partial zip" (`tests/test_collect_export.cpp:220`); stage tests in
  `tests/test_render_queue.cpp` (not read line by line).
- **Gap.** None found.
- **Change.** None. Add a kill test (section 3, test 1).
- **Size.** —
- **Test.** Section 3, test 1.

### d13. Free space checked before recording; when space runs out, stop cleanly and say what was saved; a slow-disk gap written into the take and shown

- **Today (read in the code).**
  - No free-space check before a take: the only `fs::space` call in `src` is the decode cache's
    (`audio/decode.cpp:483`).
  - When the disk fails, the writer records an I/O failure (`audio_recording.cpp:205-208`). A take that
    ends that way is **not placed**: `hasAttachableAudio` accepts a kept prefix after an overflow, a lost
    input, a block-size or clock fault, but not after an I/O fault (`audio_recording.cpp:101-112`). The
    WAV with the audio written before the fault stays on disk (test
    `keepPrefixAfterPartialDiskFailure`, `tests/test_audio_recording.cpp:339-381`), and the message
    names its folder: "Audio recording ended: ... Look for the recorded WAV files in ..."
    (`project_document.cpp:3783-3797`). Nothing is silently lost, but the user must fetch it by hand.
  - **The review's question "is an overflow written into the take or lost?" Answer: lost, and the take
    ends there.** When the writer falls two seconds behind (`ringFrames`,
    `project_document.cpp:3593`), the recorder marks an overflow (`audio_recording.cpp:419`), and from
    then on every callback is refused (`audio_recording.cpp:366`). The take keeps what came before and is
    placed ("Kept the audio recorded before the interruption"); everything after is not recorded. Test
    `boundedOverflow` (`tests/test_audio_recording.cpp:663-686`) proves exactly that.
- **Gap.** The free-space check; placing the prefix after a disk fault; the gap written as silence with
  the recording going on, and shown.
- **Change.**
  - Before start: estimate bytes per minute (rate x channels x bytes per sample x armed tracks) and refuse
    or warn below a threshold (how many minutes: Open questions).
  - Disk fault: close what was written as a valid WAV (the interrupted-take recovery,
    `AudioRecordingResult::fromInterrupted`, already rebuilds "from the verified common PCM prefix"), and
    treat it as an attachable prefix with the message "Kept N seconds; the disk is full".
  - Gap: on a full ring, instead of failing, count the dropped frames, write that many frames of silence
    when the writer catches up, and log the gap's position and length with the take. This changes the
    recorder's contract and its tests (`boundedOverflow` expects the take to stop). How the gap is shown
    is for a picture.
- **Size.** Check S; disk-fault prefix M; gap M.
- **Test.** Section 3, tests 2 and 9.

### d14. The promise, worded as it can be kept, and its nine tests

- **Today.** The promise is close to true by accident: nothing deletes. "Says what it could not
  recover" holds for a take (the folder is named) and for a missing file (`missing media: <name>`,
  `media_ops.cpp:193`). "The longest loss after a crash, as a number" is not stated anywhere I read.
  *My inference:* for a take it is bounded by the ring (two seconds, `project_document.cpp:3593`) plus
  whatever the WAV writer had not flushed; for edits, by the journal's durability (PD-12 measures it).
- **Change.** Write the number down once PD-12's measurement exists; the nine tests below.

---

## 3. The nine tests behind "ADI never silently discards committed audio"

| # | Test | Exists today | Headless? How |
|---|---|---|---|
| 1 | A kill at every step of a take and of a freeze | **Partly.** Interrupted-take recovery: `tests/test_recording_commands.cpp` (`recoverInterruptedLoop`, around 1414; recovery at 64). Freeze commit refusal by an injected `beforeCommit` (`tests/test_freeze_commands.cpp:229-235`). No test kills at each step. | **Yes.** Number the publication steps (stage written, hashed, renamed, directory synced, op committed) through the existing `media::PublishHooks` (rename, syncDirectory). For a real kill, run the step in a child process (the tests already run `adi_tool` as a child, `tests/test_collect_export.cpp:218`) with an environment variable that aborts at step k; then reopen the song and check: the take or freeze is either whole and placed, or recoverable and named, never half. |
| 2 | Write and space faults at random points | **Partly.** Injected writer failures: `tests/test_audio_recording.cpp:250-381`; a corrupted publication copy: `tests/test_collect_export.cpp:120-121`. Not random, no "no space" error. | **Yes.** A seeded sink and publish hook that fail with ENOSPC at a random byte; 200 seeds; each must end with a placed prefix or a named folder, and the song must pass `checkProject`. |
| 3 | Files in use recomputed and compared with the disk after random edits, Undo, Redo, branches and compaction | **No.** `tests/test_history_retention_fuzz.cpp` has no media at all. | **Yes.** Extend that fuzz with imports, recordings (via `captureMemory`, no device needed) and freezes; after each step compute d8's list and compare: every listed file exists with its hash; every file in the song folder is listed or in the trash. Needs d8 first. |
| 4 | Every backup restored and checked | **Partly.** Backups written, listed, rotated and restored: `tests/test_project_files.cpp` (`automaticProjectBackups`; the trash offer at 258). Not "each one restored and its files resolved". | **Yes.** Make ten backups across edits, Undo and compaction; restore each with `Store::restoreProjectBackup`; `checkProject` clean and every media row resolves by hash. This is where choice D bites. |
| 5 | One bit flipped in a file | **Partly.** Tampered file content: `tests/test_collect_export.cpp:216-220` and `446`; relink mismatch `tests/test_media_ops.cpp:71`. Not a single bit. | **Yes.** Flip one bit in a recording; open: the file is reported, not played as the old one; Collect refuses and names it. (A check while idle is parked by ADR-0271.) |
| 6 | A package opened on a clean machine without the plug-ins | **Partly.** A frozen group opens without its files and plug-ins: `tests/test_freeze_group.cpp` (around 150-160). Collect and Export tests unpack and check (`tests/test_collect_export.cpp`). | **Yes.** As d6's test: unpack into an empty temp folder, a loader that returns no plug-ins, no caches. Needs d6. |
| 7 | A renamed folder found again; an impostor of the same name and size refused | **Partly.** Hash refusal exists (above); Save As path rebasing is tested in `tests/test_project_files.cpp` (not read line by line). No explicit renamed-folder or same-size impostor case found. | **Yes.** Rename the song's folder: every file resolves by its relative path. Move an outside sample and put another file of the same name and size at the old place: refused, named, and offered only as a choice (d11). |
| 8 | One conversion only, from device rate to render | **No** test found. | **Yes, with care.** Record a 44.1 kHz take (via `captureMemory`), export at 48 kHz with `render::renderWav`; compare with the take converted once by the same converter: the difference must be at the noise floor. A second, hidden conversion would show as a larger difference. A counting hook in the converter is the cleaner way, if engineers accept a test-only hook. |
| 9 | Recording, playback, a background bounce and analysis at once, every overflow counted in the take | **Partly.** `boundedOverflow` (`tests/test_audio_recording.cpp:663-686`) proves an overflow is reported; it does not count gaps, because the take stops. | **Partly headless.** The counting can be tested headless with a blocked writer and driven callbacks, once d13's gap writing exists. Real load (a playing project, a bounce, analysis) needs the real device and is a measurement on his PC, as ADR-0270 d5's is. |

---

## 4. The order to build, as pieces a seat can take

Each piece is one branch, with its tests, in this order. Sizes as above.

1. **The list of files in use** (d8 first half). `media::referencedFiles` on `visitPaths`, plus backups
   (after choice D) and running jobs (an empty registry for now). Test 3's fuzz, comparing only, deleting
   nothing. Engine. M.
2. **The song's trash** (d1, d8 second half, d10). Move unreferenced files inside the song to the trash
   after compaction and after a branch is dropped; Empty Trash; the age setting, off; skip files held by
   jobs. Needs piece 1 and the folder's name. Engine (the command's place in the window waits for a
   picture). M.
3. **Collect keeps what is already inside the song** (d3). S. Engine. Can go first; it is independent.
4. **Recording safety** (d13): free-space check (S), the prefix kept after a disk fault (M), then the gap
   written and logged (M, changes `boundedOverflow`). Engine; the gap's look is a picture. Tests 1, 2, 9
   for takes.
5. **Hash pending or verified** (d11): Redo's check in the caller first (S), then the name-and-size offer
   (M), then the pending state (L, a schema minor). Tests 5 and 7.
6. **Clip marks on takes** (d5). M. Engine; the look is a picture.
7. **The package** (d6), from today's Collect and Export: manifest, plug-in list, size before, verify
   after, "present only". L. Needs choice C. Tests 6 and the d6 test.
8. **Sync and network warnings on real faults only** (d7). S then M. Window and engine.
9. **Import copies and folders** (d2, TM-FC-03), only after choices A and B: the default, the copy's own
   name, Live's folders for imports and freezes. S.

Tests 4 (backups) and 8 (one conversion) can be written at any time by any seat; 8 needs no new code.

---

## 5. What the code makes hard, and what contradicts earlier decisions

- **"Pending" hashes against hash-as-identity (d11 versus ADR-0127, ADR-0005).** Today the hash *is* the
  media's identity: deduplication, relink, Collect and the freeze cache all key on it, and every op that
  carries a media row validates a 64-character hash (`media_ops.cpp:48`). A pending row is a second kind
  of identity for a while; every one of those users must refuse or wait on it. The schema half-expects it
  (`schema.sql:836-840`); the code does not. This is the biggest single piece in ADR-0271.
- **Redo checks the hash (d11) versus ops that never touch the disk (`media_ops.hpp:70`) and ADR-0269
  d10 (no undoable operation reads outside the journal).** The check cannot live inside Redo's op. It can
  live in the caller before Redo, with a mismatch turned into "missing", not a refusal. That is my
  proposal; it should be confirmed (choice E covers the related case).
- **Copy imports by default (d2) versus Live and ADR-0203.** ADI's own setting reads "Default: never, as
  Live (ADR-0203)" (`settings/registry.cpp:420-423`). Live references samples in place and copies only on
  Collect All and Save (*my reading of Live; ADI's setting text agrees*). d2 does differently what Live
  does, which the standing rule allows only by his explicit word. Choice A.
- **Undo's files in the package by default (d6) versus ADR-0258 d8 ("a copy sent to someone leaves the
  history out") and the code's default** (`keepUndoHistory=false`). Files that only Undo needs are useless
  in a package whose history is left out. Choice C.
- **ADR-0258 d13 ("a sample changed outside ADI plays its new content, with a notice") versus d3 and d11.**
  Today a file changed in place fails its hash and is reported missing (`media_ops.cpp:214-215`). To play
  the new content, ADI must accept a new hash for the same row: the old content is then gone, and every
  snapshot and backup that meant the old sound now plays the new one. Choice E.
- **Two trashes.** Old timed backups go to the system's Recycle Bin (ADR-0213; `ui_backup_trash.cpp`).
  d1 and d8 add a trash inside the song. They should not share the word without the director knowing.
  Open questions.
- **Backups refer to files too.** A timed backup is a copy of the database only
  (`project_files.cpp:892-925`), so it points at the song's audio. If d8's list ignores backups, emptying
  the trash can leave a backup that restores to silence. Choice D.
- **The review's first question, answered.** The timed backup does not miss what is in the database's
  side file: it opens the project as a reader and copies it with SQLite's backup interface, which reads
  the committed pages wherever they are (`project_files.cpp:839-860`, `892-916`; and
  `project_backup.hpp:23-26` "Pin a local WAL snapshot on the owning thread"). Read in the code, not run.
- **Live's folder layout versus `audio/`.** ADR-0258 d2 put recordings in Samples/Recorded "in Live's
  layout", but Collect, copy-in imports, bounces and stems still write `audio/`
  (`project_files.cpp:1409`, `material_commands.cpp:185`, `media/stem_import.cpp:178`,
  `media/separated_stems.cpp:169`), and freezes write the song's root. Choice B.

---

## For the director

**A. Should an imported sample be copied into the song by default?**
- (a) Yes, as ADR-0271 d2 says. Costs: it is not Live's way (Live uses the file where it is and copies at
  Collect All and Save); large sample libraries fill the song folder unless "use in place" is chosen.
- (b) No, as Live: keep "never" as the default; the setting stays for those who want copies; the package
  (d6) gathers everything when a song moves.
- Recommendation: **(b)**. It is Live's way, it is already built, and d6 covers moving a song safely.
  Cost: a song whose outside samples are deleted later loses them unless it was collected; the package
  check names them.

**B. Which folders inside a song?**
- (a) Live's: Samples/Recorded (built), Samples/Imported for copies and collected files,
  Samples/Processed/Freeze (and Consolidate, Bounce) for renders; `audio/` still read in old songs.
- (b) Keep `audio/` for everything except recordings.
- Recommendation: **(a)**, to be confirmed by a reading of Live 12 first. Cost: S per writer, plus a
  test that old `audio/` songs still open.

**C. When a song is packaged, is its Undo history carried by default?**
- (a) Two commands: "Collect and Export" to send to someone, history left out (ADR-0258 d8, built);
  "Package to Move" for your own move, history and its files in, size shown.
- (b) One command, history in by default (d6), overriding ADR-0258 d8.
- (c) One command, history out by default (ADR-0258 d8), with a box to keep it and the size shown.
- Recommendation: **(c)**. It keeps what you already ruled and adds only the size. Cost: a user moving
  their own song must tick the box to keep Undo.

**D. Do a song's timed backups keep its files alive?**
- (a) Yes: a file a backup refers to never goes to the trash while the backup exists.
- (b) No: a restored backup may find files in the trash and offer to bring them back.
- Recommendation: **(a)**. Cost: the trash fills more slowly, because ten backups keep ten states' files.

**E. A sample changed outside ADI (ADR-0258 d13): new content, or the old file?**
- (a) Play the new content, with a notice, and accept its new hash for that row; older snapshots and
  backups then play the new sound too, and ADI says so.
- (b) Keep the hash rule: the changed file is reported as changed, and the user chooses "use the new
  version" (one Undo step) or "find the original".
- Recommendation: **(b)**. It keeps d11's promise that nothing changes the sound without the user's word.
  Cost: one more question after every outside edit; it amends ADR-0258 d13.

## Open questions

- The name of the song's trash folder, and whether the user sees it in the Browser. A word for the
  director.
- How many free minutes before a recording should ADI warn, and should it refuse below some floor?
  (Live's behaviour when the disk fills was not read here.)
- The rate a freeze renders at: `render/freeze_capture.cpp:216` takes `spec.session.sampleRate`; I did not
  find where the freeze command sets it (device rate or project rate).
- Whether "reachable branch" in d8 means every branch still in the journal. I read it so (compaction keeps
  cut-off tips as named branches); the director's word in ADR-0269 d12 ("drop a branch") is then the only
  way a file leaves through history.
- How a slow-disk gap and clipped samples are shown in the Clip View: pictures first.
- Whether the "longest loss after a crash" number can be stated before PD-12's measurement.
- Not read: the window code that would show the trash, the package and the warnings; the stem importers
  in full; `publish_file.cpp` in full. Any of these may already hold a piece I marked missing.
