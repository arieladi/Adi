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
    Left.

### Checks

| Head | Mode | Result |
|---|---|---|
| `dd2db9d5` | core | build OK; 291/301 passed, 10 failed: link_playback, ui_document, clip_playback (timeout), render_queue, project_files, scan_process, agent_log, render_job_json, salvage, library (timeout) |
| `423fe54c` | core, filter: the ten | build OK; 7/10 passed; agent_log, scan_process, link_playback failed |

### Unfinished

### For the director

## Account
