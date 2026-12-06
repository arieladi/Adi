# Reruns

A rerun hides a failure. The job goes green, the pull request lands, and nobody can say later which
test failed or how often. From 25 to 30 November eleven runs were rerun. One of them left a note
at the time. Seven failures of one window test went by before anyone counted them.

## The rule (the landing rules of 30 November)

1. **A rerun needs one line here first.** The line names the run, the leg and the failing test.
   Write it before the rerun, not after: the first attempt's log is the proof, and it is the one
   people stop reading once the job is green.
2. **A second failure of the same test opens a register row.** Look the test up in this file
   before the rerun. If it is here already, on any leg, any pull request or main, it is not bad
   luck any more. It gets a row in `docs/DEFERRED.md` (or `docs/SANITY-CHECK.md` when the fault is
   in what a user sees) with an owner, and the row's id goes in the last cell here.
3. **A failure with no test is still a line.** A runner that died, a job GitHub cancelled, a
   download that failed: write "none" and what the job said. Two of those on the same step are a
   second failure too.
4. **Main counts.** A red leg on main's own run gets its line even when nobody reruns it.

`tools/land_top.sh` prints the line. When it stops on a failed check it prints the row with its
last cell left as WHAT WAS DONE. When it reruns a job itself (a runner fault, a cancelled job, once
each) it prints the row filled in. Paste it here. `python -I tools/land_read.py why --repo
arieladi/Adi --label '#N' <job URL>` prints the same for any job.

## The table

Newest at the bottom. "Run" is the run's id: `gh run view <id> --repo arieladi/Adi --attempt 1`
shows the attempt that failed.

| Date | Pull request or main | Run | Leg | Failing test | What was done |
|---|---|---|---|---|---|
| 2026-11-25 | main, the merge of #745 | 45585557212 | macos arm64+x86_64 · apple clang · libc++ | adi_scan_process_tests: "timeout terminates child descendants as well as their inherited output writer" | Rerun, attempt 2 passed. Recorded at the time as DF-E80. |
| 2026-11-25 | #773 | 45704290609 | the whole adi_daw run | none: the run was cancelled by hand before a build leg started, rerun, and cancelled again | No line was written. |
| 2026-11-28 | main, the merge of #845 | 46150771099 | GUI shell / windows-latest | adi_ui_shell_tests: "JUCE's always-on-top makes a window topmost over every program" | Not rerun. Main's Step 7 UI stayed red on this commit. No line was written. |
| 2026-11-28 | #846 | 46161858597 | GUI shell / windows-latest | adi_ui_shell_tests: the same check | Rerun, attempt 2 passed, #846 merged. No line was written. Second failure of this test: no row was opened. |
| 2026-11-28 | #846 | 46176230332 | four adi_daw legs: zero warnings + hardened libstdc++ (clang); JUCE on · windows x86_64 · msvc; ubuntu x86_64 · clang · libstdc++; windows x86_64 · msvc · ms stl | none: GitHub cancelled the four jobs, and none left a log | Rerun the next day, attempt 2 passed. No line was written. |
| 2026-11-29 | main, the merge of #848 | 46242129740 | GUI shell / windows-latest | adi_ui_shell_tests: the same check | Not rerun. No line was written. |
| 2026-11-29 | #849 | 46245440923 | GUI shell / windows-latest | adi_ui_shell_tests: the same check | Rerun, attempt 2 passed, #849 merged. No line was written. |
| 2026-11-29 | #850 | 46260907598 | GUI shell / windows-latest | adi_ui_shell_tests: the same check | Rerun, attempt 2 passed, #850 merged. No line was written. |
| 2026-11-29 | main, the merge of #853 | 46283729967 | GUI shell / windows-latest | adi_ui_shell_tests: "SC-313: the hidden editor starts unowned and desktop-wide topmost" and "SC-313: a peerless owner leaves the native state intact for the fallback" | Not rerun. No line was written. |
| 2026-11-29 | #854 | 46285566292 | GUI shell / windows-latest | adi_ui_shell_tests: the same two SC-313 checks | Rerun, attempt 2 passed, #854 merged. No line was written. Two commits for SC-313 are on main since (edd5337e7, d6dfa7486). Seventh failure of this test: a register row is owed. |
| 2026-11-29 | #854 | 46285566293 | zero warnings + hardened libstdc++ (gcc) | adi_link_playback_tests: "peer change publishes already requested streaming source pages", "Link Warp playback advances without an extra locate or tempo preparation", "warped repeats follow the new peer tempo within method tolerance" | Rerun, attempt 2 passed, #854 merged. No line was written. |
| 2026-11-29 | a side branch with no pull request (verify/audio-files-ordered-retraction-msvc) | 46304902716 | full-headless (song-package, 2), workflow "Ordered song media verification" | adi_collect_export_tests, adi_media_reachability_fuzz_tests | Rerun, attempt 2 passed. Not a landing. No line was written. |
| 2026-11-30 | #857 | 46386253189 | operator new suites (gcc · ASan) | adi_warp_playback_tests: "a reopened project reuses the complete prepared warp" | Rerun, attempt 2 passed, #857 merged. No line was written. |
| 2026-11-30 | main, the merge of #857 | 46399176291 | zero warnings + hardened libc++ (apple clang) | adi_scan_process_tests: "timeout terminates child descendants as well as their inherited output writer" | Rerun the same day (attempt 2 started 11:36 UTC). Second failure of this test (the first is the top line): DF-E80 is its row, and its "sooner if it fails again" has come. Attempt 2 passed. Diagnosed the same day as a fault of ADI on macOS, not of the test: one kill of the scan's process group can pass over a process that is still being made. Fixed in `11ed4e14a`, with a check aimed at that moment (`6c2f02479`). |
| 2026-11-30 | main, the merge of #857 | 46399176291 | zero warnings + hardened libstdc++ (clang) | adi_param_live_replay_tests: "shared ring writer exclusion accounts for every accepted or explicitly refused concurrent publication" | Rerun the same day with the leg above. First failure on record. Attempt 2 passed. Diagnosed the same day as a fault of the test: it asked that each of two free-running writers be accepted at least once, which the ring does not promise. The test is rewritten in `92bb4f708`. |
| 2026-11-30 | #858 | 46435747602 | windows x86_64 · msvc · ms stl | adi_ui_document_tests: "opening yields to the owner between slow plug-in loads" | Not rerun. The test compared the longest owner turn with a third of the wall time; the longest turn is the project's opening, not a load. Its fix was already written on basics/review-saving-chain (69c310c69, 29 November) and is taken onto #858 as 822d7f6b6: no turn may make more than one loader call. |
| 2026-11-30 | #858 | 46435747602 | zero warnings + hardened libc++ (apple clang) | none: the job never started ("not acquired by a runner", GitHub's macOS capacity) | Not a test failure. Runs again with the push of 822d7f6b6. |

Every line above was written on 30 November from GitHub's own record of each run's first attempt.
Only the last two were written the day the leg failed. The lines from here on are written before
the rerun.

| Date | Pull request or main | Run | Leg | Failing test | What was done |
|---|---|---|---|---|---|
| 2026-11-30 | main, the merge of #858 | 46477710008 | zero warnings + hardened libc++ (apple clang) | adi_agent_log_tests: "all three child writers append successfully", "competing processes lose no entries" (one test of 370) | Rerun twice. Attempt 2 (19:39 UTC) was cancelled on this leg; attempt 3 (21:50 UTC) passed at 22:07 UTC. This line was written after the reruns, against rule 1. The lock's fix of 29 November (#854) did not end it; its row is DF-C11. |
| 2026-12-01 | build PC, basics/metronome-silent 64aef1c36 | slot 22 | MSVC Debug, full check | adi_warp_playback_tests: "a reopened project reuses the complete prepared warp" | Run again alone with the metronome and document tests: 3 of 3 passed. Second failure of this check on record (DF-E117 holds it, with adi_link_playback_tests). |
| 2026-12-01 | #860 | 46726990394, 46726990536 | the three macOS jobs | none (runner fault: the jobs were not acquired by a runner, twice) | Rerun by land_top.sh, then by the lead 45 minutes later; passed. |
| 2026-12-02 | main, the merge of #860 | 46765287662 | zero warnings + hardened libc++ (apple clang) | attempt 1: none (runner fault: not acquired by a runner). Attempt 2: adi_agent_log_tests "all three child writers append successfully": a child's lock open failed with ENOENT | The cause was found on the director's Mac on 1 December: a non-exclusive create of the same lock file racing another process can fail as if the folder were missing (DF-C11). Not rerun again: the fix (e33f35cb6) lands as the pull request that repairs main. |
| 2026-12-02 | #862 | 46808602318 | windows x86_64 · msvc · ms stl | adi_metronome_clicks_tests: "song with a clip, (e) started between beats inside the loop": 15 of 16 beats within the bound; one beat read 0.8169 against a bound of 0.801 | First failure; the same tree passed on the build PC and the test passed on #860 and on main. The check subtracts one program sample taken at mid-beat, so a song with a clip can push a click's measured peak above the bound when the program around the click differs (for example after the loop wraps). Rerun by pushing this line; a second failure opens a row and the check is rewritten to compare against a render with the metronome off. |
| 2026-12-02 | main d8ddab594 (#862's merge) | 46824298365 | windows x86_64 · msvc · ms stl | adi_metronome_clicks_tests: seven "song with a clip" cases, one beat each over the bound (0.8456 where its neighbours read 0.7456) | Second failure, so no rerun. The over-bound beats read exactly the program's level (0.1) above their neighbours: the program was silent at the mid-beat sample, a clip page not yet read, because the test runs blocks faster than real time on a slow Debug runner. Fixed in land/basics-1202c: the test waits for the clip's pages before each block (`ClipPlayback::prime`, as the other clip tests do). Not a click fault. |
| 2026-12-02 | main ef38d6a41 (#863's merge) | 46844017268 | macos arm64+x86_64 · apple clang · libc++ | none: the job was cancelled, "not acquired by Runner" after multiple attempts | A runner fault, no test ran. Every other leg green, Windows MSVC green again after the metronome test's fix. Rerun of the failed jobs. |
| 2026-12-02 | main f42b99471 (#864's merge) | 46869694616 | macos arm64+x86_64 · apple clang · libc++ | none: cancelled, "not acquired by Runner" | The same runner fault as on ef38d6a41 the same morning, the third of the day on this leg; no test ran, every other leg green. Rerun of the failed jobs. If it repeats on the next landing, the leg's runner label is read (DF-C row then). |
| 2026-12-02 | main f42b99471, attempt 2 | 46869694616 | macos arm64+x86_64 · apple clang · libc++ | none: cancelled again after 15 minutes in the queue, no runner | GitHub's annotation: macOS arm64 runners are under capacity constraints. Not ADI's fault; the same leg passed on ef38d6a41 and #864 changed only documents. One more rerun after a 45-minute pause. |
| 2026-12-02 | main f42b99471, attempt 4 | 46869694616 | macos arm64+x86_64 · apple clang · libc++ | none: three cancellations for want of a runner (DF-C12) | Run again in the evening so #865 can land; main's code is unchanged since ef38d6a41, which was green on every leg. |
| 2026-12-03 | #865 | 46966335263, 46966335302 | every macOS job (GUI shell, validators, JUCE on macOS) | none: cancelled, "not acquired by Runner", GitHub's macOS capacity after its Actions incident of 2 December | Every Linux and Windows leg green (20 jobs). Rerun of the failed jobs past midnight UTC (DF-C12). |
| 2026-12-03 | main f42b99471 | 47009677500 (workflow_dispatch) | every leg, the macOS universal leg included | none: green | GitHub's push run 46869694616 stayed "queued" after its Actions incident of 2 December and could be neither cancelled nor rerun (HTTP 409). A run of ci.yml on main started by hand passed every leg, so #865 lands with --fixes-main on that evidence; the landing tool reads push runs only. |
| 2026-12-03 | main daecd3f2b (#866's merge) | 47153469342, 47153469582 | validators (py3.13 · macos-latest), JUCE on · macos arm64, GUI shell / macos-latest | none: cancelled, "not acquired by Runner" (DF-C12) | Both heavy macOS legs and every other leg green. Rerun of the failed jobs. |
| 2026-12-03 | main daecd3f2b, attempt 2 | 47153469342 | validators (py3.13 · macos-latest), JUCE on · macos arm64 | none: cancelled again for want of a runner (DF-C12) | Step 7 UI's macOS shell passed on its rerun; both jobs passed in #866's own run before the merge. One more try later by a hand-started run, as on f42b99471. |
| 2026-12-03 | main daecd3f2b, hand run | 47192483666 (workflow_dispatch) | every macOS leg | none: all four cancelled for want of a runner (DF-C12) | Linux and Windows green. macOS capacity on GitHub worse through the evening; the director's Mac build of daecd3f2b with its test suite stands in as the macOS check (asked of the Mac session). |
| 2026-12-04 | build PC, basics/review-fixes-engine 82e54b613 | slot 24 | MSVC Debug, full check | adi_scan_cache_tests: "cancellation reaps the child" | A 250 ms cancel thread racing the child under the parallel full run; the branch does not touch the scanner. Passed alone and in the next full run. First failure on record; a second opens a row and the check counts an event instead of a time. |
| 2026-12-04 | main daecd3f2b, attempt 3 | 47153469342 | validators (py3.13 · macos-latest), JUCE on · macos arm64 | none: cancelled twice for want of a runner (DF-C12) | Rerun in the morning (UTC) so #867 can land; Step 7 UI's macOS shell passed on attempt 2. |
| 2026-12-04 | build PC, land/basics-1204b 2ed0d944c | slot 23 | MSVC Debug, full check | adi_scan_cache_tests: "reliable changed stamp still retires only the typed automatic block during refresh" | Second scan-cache failure of the day under the parallel run, a different check; passed alone on the same commit. The row is DF-C13 (extended to this suite's waits). |
| 2026-12-04 | main c457ea84e (#869's merge) | 47366727384 | macos arm64+x86_64 · apple clang · libc++ | none: cancelled, "not acquired by Runner" (DF-C12) | Every other leg green; main green on 28fb7fba2 before it. Rerun of the failed job. |
| 2026-12-04 | build PC, basics/kiro-audit-859 1a249e107 | slot 25 | MSVC Debug, full check | adi_warp_playback_tests | Failed under the parallel full run; passed alone on the same commit (the branch touches file rollback and recording, not warp). Second build-PC failure of this suite (1 December was the first): DF-E117 is due now. |
| 2026-12-05 | PR #874 land/basics-1205c 8ece7e6dd | 47571143040 | JUCE on · macos arm64 · apple clang | none: the "Build an ADI Airwindows suite" step could not clone the public free-audio/clap-juce-extensions (git: "could not read Username", three tries) | The repository answers from here and is public; a runner-side GitHub clone fault, not the change. Rerun of the failed job. |
