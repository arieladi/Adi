# local/engine-win: making the gathered engine-win chain build and pass

**This chain lands only on the director's word.** Nobody opens a pull request for it.

- Branch: `local/engine-win` (local only; GitHub is closed tonight), started from `origin/held/engine-win-chain`
  at `2aad4f4f` (all 18 taken stacks of the engine-win seat merged, plus two fixes: the Git Bash sparse-pattern
  fix `064570a4` and a lost closing brace in `test_project_files.cpp` `2aad4f4f`).
- The gathering's own log (survey, merge table, earlier account): `git show
  origin/held/held-engine-win-log:adi_daw/collab/held/held-engine-win.md`. This file continues it.
- Build and test: the build PC's slot 8, `bash /d/adibuild-tools/slot.sh local 8 <core|ui|all>` from the worktree.

## Round 1 (2026-11-28, night)

### What was done (newest last)

- `dd2db9d5` merged origin/main (`411b3a5c`, two doc-only commits: RESERVATIONS, win.md, DEFERRED). No conflicts.
- Validators (schema, ops, pd, ci, parity) pass at `dd2db9d5`.
- First core check of the whole chain (`dd2db9d5`): **the build is clean** (MSVC Debug, /WX), no build error
  from the merges. 291 of 301 tests passed, 10 failed (table below). Read one by one:
  - `adi_render_queue_tests` "AIFF ranges beyond its container limit fail before writing anything": a merge
    fault. Main checked `validateAiffSize` before `prepareOutput`; merge 13 left the check below the seat's
    delivery preparation, so the failed job had an output path. Fixed in `68ab6bb5` (check first, counting the
    seat's tail and mono fold).
  - `adi_render_job_json_tests` "unsupported export WAV": a merge fault. The seat renamed main's refusal text
    "unsupported export WAV encoding" to "... sample encoding"; main's job-JSON test names the old text. The
    text is main's again (with "(sample format)") in `423fe54c`. No test was changed.
  - `adi_salvage_tests` "rest of actual project schema/data recovered": the seat's test compared with a literal
    7 tracks; SC-437 on main (New has four source tracks and Main) changed the fixture under it. The test now
    compares with the fixture's own count (`423fe54c`, comment in the test). The test was wrong after SC-437,
    so this is the allowed kind of change; nothing is loosened.
  - Timing or process tests, likely the load of eight sessions: `adi_link_playback_tests` (11 checks; it also
    failed on slot 8's previous, unrelated check of another branch tonight), `adi_ui_document_tests` "opening
    yields to the owner between slow plug-in loads" (a wall-time ratio), `adi_clip_playback_tests` (timeout),
    `adi_project_files_tests` "a busy external writer refuses promptly" (under one second; the chain does not
    touch `adoptFileSave`), `adi_scan_process_tests` (child-process containment), `adi_agent_log_tests`
    (competing processes), `adi_library_tests` (timeout). Rerun alone with a filter: see Checks.
- Filtered rerun of the ten (`423fe54c`): seven pass now (render_queue, render_job_json, salvage, ui_document,
  clip_playback, project_files, library). Three still fail, read again:
  - `adi_scan_process_tests` (two checks: "refusal and standard/nonstandard consumer exceptions ..." and
    "stream normal exit drains output ..."): a merge fault. Main's `tree`/`exit-tree` fixtures now take a
    (marker, release) pair and exit 91 with fewer arguments; the seat's two streamed tests (merge 9) passed only
    the marker, so the child never started. They now pass a release file and write it after the run returns,
    as main's buffered tests do (`39d7234a`). The checks themselves are unchanged.
  - `adi_agent_log_tests` "separate processes share one ordered timeline" (three checks): **not the chain's**.
    The same three checks fail on the GitHub Windows leg of #846 (28 Nov, 15:26, a branch without this chain),
    and another session was checking origin/main with this test in its filter tonight. The chain changes
    `scan_process.cpp` only by adding the stream path (`stream == nullptr` keeps the buffered path as main's,
    the child guard does what main's two closing lines did). Left.
  - `adi_link_playback_tests` (two to eleven checks, varying): **not the chain's**. The chain touches no engine
    or Link source and not the test; the test failed on slot 8's earlier check of another branch tonight.
    Left. (It passed in the mode-all run below.)
- Mode all on `39d7234a`: core and ui both **build OK**. Core: 297 of 301 passed, scan_process and link_playback
  now pass. Failed: agent_log (not the chain's, above), `adi_warp_playback_tests` "prime warped project" (a 5 s
  prime deadline; it passed in the first full run, the chain touches no engine source), `adi_ui_document_tests`
  "opening yields ..." (wall-time ratio; passed alone in the filtered run; the chain's `project_document.cpp`
  changes touch the waveform worker and Collect and Export, not the opening phases), `adi_library_tests`
  (timeout at 120 s; passed alone). `adi_loudness_ffmpeg_tests` is skipped (no FFmpeg on the build PC), as on
  main.
  UI: 2 of 4 passed. `adi_ui_shell_tests` "the AI controls persist the tier and request cap read by adi-mcp" is
  a merge fault: main's MCP-slice test read the settings file at once; the settings stack (PD-11, merge 1) saves
  Settings rows on its half-second timer. The test now ticks the timer first, as the seat's own adapted Settings
  tests do, and checks the save (`47b49a52`). `adi_ui_document_tests` (ui leg): "opening yields ..." again.
- Mode ui on `d43d03ce` (with `47b49a52`): build OK, **4 of 4 passed** (ui_shell and ui_document included).
- Core filter rerun on `69f8be74` (agent_log, warp_playback, ui_document, library): warp_playback and
  ui_document pass. agent_log fails as before (not the chain's). `adi_library_tests` timed out at its 120 s
  limit again (103 s when it passed alone at 01:08; about 3 s on GitHub's Windows runner on 28 Nov). The chain
  changes no library source or test; the session checking origin/main on slot 16 tonight has this test in its
  filter too. Left as the build PC's, to be confirmed on a quiet machine.

### Checks

| Head | Mode | Result |
|---|---|---|
| `dd2db9d5` | core | build OK; 291/301 passed, 10 failed: link_playback, ui_document, clip_playback (timeout), render_queue, project_files, scan_process, agent_log, render_job_json, salvage, library (timeout) |
| `423fe54c` | core, filter: the ten | build OK; 7/10 passed; agent_log, scan_process, link_playback failed |
| `39d7234a` | all | core build OK, 297/301 (agent_log, warp_playback, ui_document, library timeout; loudness_ffmpeg skipped); ui build OK, 2/4 (ui_document, ui_shell) |
| `d43d03ce` | ui | build OK, 4/4 passed |
| `69f8be74` | core, filter: agent_log, warp_playback, ui_document, library | 2/4 passed; agent_log failed (main's), library timed out (120 s) |
| `c2cbf510` | all | core build OK, 296/301 (agent_log, app_control, link_playback, library timeout; loudness_ffmpeg skipped); ui build OK, 3/4 (ui_document timing) |
| `2dcbd2fb` | all (round 2) | core build OK, 295/301 (agent_log, app_control, link_playback, ui_document, clip_playback timeout, library timeout; loudness_ffmpeg skipped); ui build OK, **4/4** |
| `411b3a5c` (origin/main) | core, filter: the six | build OK; 3/6; agent_log, app_control, link_playback failed (main's) |
| `9e6e6953` | core, filter: the six | build OK; 2/6; agent_log, app_control, link_playback failed (as main), library timeout (127.6 s); ui_document, clip_playback passed |
| `9e6e6953` | core, filter: library | build OK; 1/1 passed (9.8 s) |
| `5ba58fe6` | all | core build OK, **299/301** (agent_log main's, warp_playback prime deadline; loudness_ffmpeg skipped); ui build OK, **4/4** |
| `5ba58fe6` | core, filter: warp_playback | build OK; 1/1 passed |

Taken together, every core test except agent_log and library has passed on this chain at or after `39d7234a`
(the four fixes after it touch tests and one refusal text only): the full core run on `39d7234a` (297 passed)
plus the filtered reruns of warp_playback and ui_document. A single clean full run on a quiet build PC is still
owed.

### Unfinished (as round 1 left it; round 2 below settles the library and ui_document questions)

- Closing mode-all run on `c2cbf510` (reported 04:3x): core and ui **build OK**. Core: 296 passed, failed
  agent_log (main's), `adi_app_control_tests` "receive its WebSocket reply" (first failure in four full runs;
  the chain touches no control source or that test), link_playback (11 checks, as in the first run; passed in
  the run between), library (timeout); loudness_ffmpeg skipped. UI: 3 of 4, ui_document "opening yields to the
  owner between slow plug-in loads" (it has failed in four of six runs, always in a full run, and passed in
  both runs where it ran with few others; the chain does not touch the opening phases; **watch it on the quiet
  run**: if it fails there, compare with origin/main on the same slot before suspecting the chain).
- One clean mode-all run with the PC quiet (tonight's load made five timing tests fail at least once each).
- `adi_agent_log_tests` "separate processes share one ordered timeline": fails on main's Windows CI too; whose
  it is and its fix belong to whoever owns the agent log (not this chain).
- `adi_library_tests` timeout on the build PC: confirm on a quiet run; if it still times out, compare with
  origin/main on the same slot.
- GCC, Clang and macOS have not built this chain (they run on push). The four fixes of this round use only
  plain C++ (static_cast on every narrowing).

## Round 2 (2026-11-29, early morning)

Started from `2dcbd2fb` (round 1's last commit). The branch `local/engine-win` is still checked out in round 1's
worktree, and this session may not take a branch another worktree holds, so round 2 continues on
**`local/engine-win-r2`**, made from `local/engine-win` at `2dcbd2fb`. Read the two as one branch: r2 is
local/engine-win plus round 2's commits. origin/main had not moved (`411b3a5c`, already merged).

- Validators (schema, ops, pd, ci, parity) pass at `2dcbd2fb`.
- Mode all on `2dcbd2fb` (04:35 to 05:45; the PC was not quiet: the core tests took 45 minutes and
  ui_document alone 695 s): core and ui **build OK**. UI **4 of 4 passed**. Core 295 of 301; failed agent_log
  (main's, the same three checks), app_control "receive its WebSocket reply", link_playback (eight checks),
  ui_document "opening yields to the owner between slow plug-in loads", clip_playback (timeout at 605 s),
  library (timeout at 120 s, it ran last); loudness_ffmpeg skipped.
- As round 1 asked, origin/main (`411b3a5c`) was checked on the same slot with the same six tests
  (05:47 to 06:21): **main fails agent_log (the same three checks), app_control "receive its WebSocket reply"
  and link_playback (ten checks)**; ui_document, clip_playback and library passed there. So those three
  failures are main's, on this PC, not the chain's.
- The chain (`9e6e6953`) with the same six tests right after (06:21 to 06:50): agent_log, app_control,
  link_playback fail as on main; **ui_document and clip_playback pass**; library timed out (127.6 s, it ran
  last, RUN_SERIAL, beside the other slots' builds).
- The chain with library alone (06:52 to 07:00): **library passes in 9.8 s**. The chain changes no library
  source or test; its store.cpp change (defensive connection, the PD-12 removable-volume check, the WAL size
  report) adds one volume lookup per open. The library index worker runs at background priority on Windows
  (the comment by its CMake entry), which is why it starves when the PC is loaded.

Conclusion of round 2: every failure in the chain's full runs is either main's (agent_log, app_control,
link_playback: they fail on origin/main on the same slot tonight) or the load (library, ui_document,
clip_playback, warp_playback, project_files: each passes on the chain when run with few others). No fix was
needed this round.

- Mode all on `5ba58fe63` (07:02 to 07:48, the PC quieter): core and ui **build OK**. Core **299 of 301**:
  failed only agent_log (main's) and warp_playback "prime warped project" (its 5 s prime deadline; 103 s for
  the suite under load); loudness_ffmpeg skipped. UI **4 of 4**. app_control, link_playback, library,
  ui_document and clip_playback all passed in this full run.
- warp_playback alone on `5ba58fe63` (07:49 to 07:59): **passes**.

So on the chain's latest head every test has passed in a full run or alone, except `adi_agent_log_tests`,
which fails the same way on origin/main. That is the closest to a clean mode-all run this PC gave tonight.

### For the director

- **Landing is his word.** Recommendation (round 2): land it. The last mode all (`5ba58fe6`) passed 299 of
  301 core and 4 of 4 ui; of the two failures agent_log fails on origin/main too and warp_playback passed
  alone. Earlier full-run failures were main's (app_control, link_playback fail on origin/main on the same
  slot) or the load (each passes on the chain run with few others). The
  work is on `local/engine-win-r2` (= `local/engine-win` plus round 2's log commits; round 2 made no code
  change).
- New in round 2, not the chain's: on the build PC origin/main itself fails `adi_app_control_tests` "receive
  its WebSocket reply" and `adi_link_playback_tests` (ten checks) beside `adi_agent_log_tests`; whoever owns
  control and Link should look (load or real is not settled).
  The GCC, Clang and macOS legs have never seen this chain: they run when it is pushed.
- The gathering's open points stand, with its recommendations (held log, "For the director"): Create Analysis
  Files is Live's row (accept); two backup paths (SC-157's Backup folder and the seat's dated ZIP: keep the ZIP
  only as the engine half of a later command, his ruling, Live has no such command); two AIFF writers (one,
  main's; the seat folds its delivery onto it); job JSON version 2 cannot hold the new export options (refused,
  not dropped; a version 3 later, which needs a register id); new open-source libraries with the export stack
  (SoXR, libFLAC, Ogg/Vorbis/Opus, libopusenc, LAME); two sync-folder detectors (one root list, no ruling);
  the Clean scan goes on Alt+Rescan, Live's gesture.
- New tonight: none. Each fix of this round restores what main's or the seat's test meant; no behaviour was
  chosen.

## Account

What this chain adds to ADI that a user would notice, one line each (engine side unless a control is named):

- Preferences save half a second after the last change, retry when the file is locked and flush on quit; a
  damaged settings file is kept aside, not overwritten (PD-11).
- A project on a removable drive syncs every edit to disk (PD-12).
- `adi_tool info` says when a write-ahead log was left beside a project at open (PD-05).
- A project can be checked page by page without opening it for writing; `adi_tool salvage` recovers the
  readable rows of a damaged, closed project into a new file (PD-13).
- WAV export can carry Broadcast Wave v2 metadata (EX-08; no control yet).
- Settings > File & Folder gets Live's "Create Analysis Files" switch (TM-MD-04).
- Settings > File & Folder > Cache Folder works: decoded audio and waveform analysis go under the chosen folder
  from the next launch (TM-MD-05).
- Audio that only FFmpeg reads is bounded by FFprobe first and decoded as a stream (TM-MD-05).
- The plug-in search follows Windows shortcuts to plug-in folders and files (DEV-25); a Clean scan re-probes
  everything except plug-ins the user blocked (no control yet).
- Export names can use `{format}`, `{rate}` and `{index}` (EX-07); presets apply by field group, user export
  presets are kept, saved export jobs travel with the project (EX-07, EX-09).
- Collect and Export can be cancelled inside a large file, shows copy progress and warns about a pending
  checkpoint or media durability in the status bar (PD-02, PD-04).
- Export, engine side (no dialog controls yet): several files from one render in WAV, FLAC, AIFF, MP3 (320 CBR),
  Ogg Vorbis and Opus; taps before/after effects, after fader, after mixer; render at the project rate then
  downsample; tails (fixed or until silent) and Render as Loop; gapless files cut at adjacent cycle markers;
  three noise-shaped dithers; WAV speaker layout; stereo folded to mono; normalize to integrated, RMS, momentary
  or short-term loudness, conditionally, with a brickwall at the ceiling; Analyze Only; a file converter; After
  Export imports the file; a track/tap/marker render matrix and direct-stem batches (EX-02..EX-12).
- Comp Take: a range of a take lane copied to the main lane as one Undo step (CT-04).
- A dated ZIP backup of the project to a chosen folder, and which sync folder (OneDrive, iCloud) holds a project
  (PD-08; no File command or status yet).
- Not seen by a user: VST3 class IDs in the scanner packet (DF-E25 c), research probes self-tested in CI (#663),
  media hashed once per session (TM-MD-03).

Left out, and why: project-snapshot-backup and project-copy-lock-neutral (SC-157 on main already does backups
and lock-neutral copies, a second path would duplicate it); the 15 branches the survey found already on main;
the three the seat withdrew (midi-capture-clock, mpe-held-notes, project-check-journal-targets: the engine fixed
DF-E45, DF-E51, DF-E54 on main). The survey is in the held log.
