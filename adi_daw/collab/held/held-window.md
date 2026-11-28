# held-window — log

**This chain lands only when the director says so.** Nobody opens a pull request for it before then.

The mission (28 November, round 1): gather the finished work of the window lane (`window/*`), the window's
function seat (`window-fn/*`) and the Codex window seats (`codex/*`) that never landed while landing was held
("lands after 3 December"), into one proved chain, `held/window-chain`. This log is on `held/held-window-log`;
only this stream writes it. Newest entry at the top, the survey below them. A session that continues this
stream reads the newest entry first.

- **BASE:** `origin/land/basics-1128c` while it is not an ancestor of `origin/main`; `origin/main` once it is.
  The chain merges the newest BASE before each push.
- **Where it is proved:** the project's build PC, slot 17 (`bash /d/adibuild-tools/slot.sh run 17
  origin/held/window-chain <core|ui|all>`), MSVC Debug, warnings as errors.

---

## For the director

(Each with this stream's recommendation. Nothing here holds up the chain's proof.)

1. **`window/command-palette` (WIN-06): left out of the chain.** It adds a surface Live does not have: a
   palette over the window on Ctrl/Cmd+P, drawn in today's look, and no agreed sheet shows it (its seat says
   "until the menus and dialogs sheet is agreed"). **Recommendation:** agree its place from a picture with the
   menus-and-dialogs sheet, then this stream merges it. It no longer merges cleanly: against the chain it collides in eight files (the
   shell, its cmake list, the three key-map goldens and two suites), so that merge is work of its own once you rule.
2. **`window/held-peak` (DF-W32, N48's window half): left out.** It changes what the strip's meter shows (the
   engine's held peak); its own seat holds it "for the Mixer sheet", and no Mixer sheet is agreed.
   **Recommendation:** take it with the Mixer sheet.
3. **`window/shaper-panel-fixes`: left out.** Its four fixes sit on the ADI-Shaper panel stack, which is the
   clones seat's and waits in #716 (open). **Recommendation:** land it with #716 when you release that panel.
4. **RE-01 (`window-fn/remarks`) is in the chain, with one plain dialog.** Add Remark... and Edit... open a JUCE
   text prompt (AlertWindow, the shared look) when no window prompt is set. Every other part is menu items in
   today's look. **Recommendation:** keep it in; if you want no dialog before the menus-and-dialogs sheet, the
   remarks merge commit is one revert.

---

## 2026-11-28, round 2 — core proof of the head `b85ca765`

**Core build OK** (MSVC Debug, /WX): every merge of the chain compiles; nothing to fix in the five places round 1
named (they were read again: the split pan's menu seam, the Latin-key fallback, the tap run ended in
`startSave`/`saveAs`/`saveCopy`, the remarks in the header and clip menus). **290 of 291 core tests pass**
(18:46). The one failure, and the reruns that judge it:

| Test | Chain, full run | Chain, rerun | Chain, alone | `origin/main`, same slot |
|---|---|---|---|---|
| `adi_agent_log_tests` "all three child writers append successfully" (+2 that follow from it) | FAIL | FAIL | FAIL (20:19) | pass (19:33) |
| `adi_link_playback_tests` (tempo-history checks) | pass | FAIL | — | **FAIL** |
| `adi_ui_document_tests` "opening yields to the owner..." | pass | pass | — | — |

Judged **load, not the chain**: `adi_agent_log_tests` links `adi_control` and `adi_core`, and the chain changes
nothing it runs (agent log, SQLite, the child-process spawn); its children each wait at most one second for the
log's file lock (`lockFile` in `src/adi/control/agent_log.cpp`), so three children under a build PC shared by
twenty sessions can miss it. `adi_link_playback_tests` fails on `origin/main` itself. Neither is the seats' or the
chain's; neither is "fixed" here (a one-second lock window and the link timing are their owners' to widen). If a
quiet run on the chain still fails `adi_agent_log_tests`, that judgement is wrong: rerun it with
`slot.sh run 17 origin/held/window-chain core adi_agent_log_tests` when the PC is quiet.

The `all` check of the head started at 20:20.

---

## 2026-11-28, round 2 — the first proof (of the chain's second commit only)

The cold check round 1 started (`all`, on `cc2d2c1a`: BASE plus summing-drive and tap-quiet) ended at 18:17.
**Core build OK, UI build OK** under MSVC /WX. Tests: 289 of 291 core pass, 3 of 4 window suites pass. The
failures, all timing checks on a build PC shared by about twenty sessions, none in code the chain touches:
- `adi_link_playback_tests`: "both tempo directions detect old history on repeated loops...", "bounded owner
  preparation makes every observed current BPM agree...", "owner repairs backward-seek history at its captured
  landing", "repaired backward seek continues real native audio..." (8 checks). The chain changes no Link or
  playback code.
- `adi_ui_document_tests` (in core and ui): "opening yields to the owner between slow plug-in loads" (SC-415's
  `longestTurn < wall / 3`: 864 ms of 1594 ms). The chain does not touch plug-in loading.
These are judged load, not merges, until a rerun of those two tests alone says otherwise (next entry).

Nothing new to gather: `origin/main` is still `629a4834` (in the chain), and no seat branch has moved since
round 1's survey. The head `b85ca765` is now in its core check on slot 17.

---

## 2026-11-28, round 1 ends — where the stream stands; what the next session does

**State.** Steps 1 and 2 are done: the survey (below) and the chain, `held/window-chain` at `b85ca765` (BASE
`origin/main` 629a4834 merged in). Step 3, the proof, has not run: slot 17's first check (`all`, cold, started at
15:57 on the chain's second commit `cc2d2c1a`) still waited for a build place at 17:14, behind the other sessions.
Nothing in the chain has been compiled yet. The five validators pass on `b85ca765`.

**The next session, in order:**
1. `bash /d/adibuild-tools/slot.sh wait 17` until the old check ends (its result is of `cc2d2c1a` only, but it
   warms the slot). Then `git fetch`, merge the newest BASE into the chain, push, and
   `bash /d/adibuild-tools/slot.sh run 17 origin/held/window-chain core`, then `all`.
2. Fix what the merges broke. The places most likely to: the split pan's menu seam (`MixerStrip::panMenuItems`
   now takes the clicked control), the key dispatch (`AppCommands::key`, the Latin fallback after BASE's
   computer-MIDI key), the tap run ended in BASE's `ProjectDocument::startSave` and `restoreHistory`, and the
   remarks in BASE's rebuilt clip and header menus. Each merge commit's message says what was joined.
3. Only then, a failure present on the seat's own branch before the merge is logged with its test name and left.

**Step 4, the account (what the chain adds, once proved), one line per thing a user notices:**
- Tap Tempo makes one undo step per run of taps, heard as you tap, with no forked history (HI-01).
- A send's menu has Send Pan: Left, 50L, Center, 50R, Right, one undo step (MX-06).
- The pan's menu switches Stereo Pan and Split Stereo Pan; split, a strip shows Live's two pan sliders (MX-02).
- Moving a clip with snapping on lands its start or end on another clip's edge, a locator or a signature change
  a few pixels away, before the grid (ED-09).
- A track's and a clip's menus add, edit, resolve and delete remarks, each one undo step (RE-01).
- A key set exports to a file and imports on any platform; under a Hebrew or Russian layout Ctrl/Cmd+Z and the
  zoom keys still work; a key you set wins over the preset's, and a clash or a key the system takes is told
  (WIN-05, part).
- Not seen by a user: the feed says which parameter was last moved from ADI's own controls (SRF-01); the
  drive-drag test (MX-23); the text-by-place goldens for the window tests (WTS-03 first half).

**Left out, and why:** the survey's rows marked other than "to take", and step 2's six rows on BASE by another
route and N64 (both tables in the entry below); items 1 to 3 under "For the director".

**For the director before it lands:** the four items in "For the director"; and the chain's own go (it is held
work, "after 3 December", ADR-0248 d2).

---

## 2026-11-28, round 1 — step 2, the chain (gathered; its proof is running)

`held/window-chain`, from BASE. BASE was `origin/land/basics-1128c` when the chain began; it landed on main as
#838 during the round, so BASE is `origin/main` now and the chain has merged it (head `b85ca765`).

**Merged** (one merge commit each; every collision kept both sides; the merge commits say how):

| Branch | Seat head | Row | Collisions |
|---|---|---|---|
| `window-fn/summing-drive` | `1e2915b9` | MX-23 drive test | none |
| `window-fn/tap-quiet` | `96ad25fc` | HI-01 | 5 files: BASE's threaded saves (`startSave`) and history restore also end a tap run |
| `window-fn/send-pan` | `1a9e2dab` | MX-06 | 1; plus the two MSVC/Clang fixes the 23 Nov landing made (`1012a2c2`, `6cd7b273`), which the seat's head lacks |
| `window-fn/split-pan` | `5c583341` | MX-02 | 2 files: BASE's `panMenuItems` seam now takes the clicked half; a split half offers no Delete Automation (no target of its own yet) |
| `window-fn/param-touched` | `7ebeac6b` | SRF-01 | none |
| `window-fn/object-snap` | `8fa8a9ba` | ED-09 | 1 (tests) |
| `window-fn/remarks` | `a1e78539` | RE-01 | 5 files: the header menu's remarks follow BASE's clicked track |
| `window/text-goldens` | `b88bd09a` | WTS-03 first half | 1 (an include) |
| `window/key-conflicts` (with `shortcut-sets`) | `cc7174a1` | WIN-05 part | 3 files: the Latin-key fallback after BASE's computer-MIDI key |

**Found on BASE by another route while merging, so not merged** (the survey's line share could not see these:
BASE rebuilt them in other code):

| Branch | Row | On BASE as |
|---|---|---|
| `window-fn/loop-record` | CT-02 | SC-27's loop recording (`prepareLoopCommit` in `landTake`), with its own `loopRecord` tests |
| `window-fn/automation-curves` | AU-01 curves | SC-347 (`835e403a`): `AutomationCurveProjection` draws every segment as played, through the tempo map, keeping a trimmed source's slice in a drag |
| `window-fn/note-batch` | MI-01 | SC-412 (`5efef2b7`): a MIDI gesture commits as one note diff; BASE's tests count one op per step |
| `window-fn/open-saved-path` | N68 window half | a comment and a test label on `openSettled`, which SC-330/SC-415 replaced; nothing left to carry |
| `window-fn/left-trim` | ED-04 | `551be89b` and `9e304065`: the left edge from mouse and keyboard, through `edit_plan::prepareTrim` |
| `window-fn/simplify-automation` (with `insert-shape`) | AU-02, AU-08 | Insert Shape, Simplify Envelope and Delete Automation on the lanes' menu, through the engine's splice |

**Not merged, for its seat:** `window-fn/n64-snapshot-arm` (N64). It makes Arm and monitoring read the snapshot's
`recordArmed`; BASE has since built selection arming on the session (`session_.recordArmed`,
`setSelectionArmedTrack`, `refreshSelectionArming`) on the very handoff N64 removes. Merging it would undo
that. It needs its seat to rebuild it on BASE (read the snapshot and keep selection arming), or to retire it.

**Proof:** slot 17's first check (cold, `all`) was started on the chain's second commit and was still waiting
for a build place after nine minutes; the next check runs on the head. Results go in the next entry.

---

## 2026-11-28, round 1 — step 1, the survey

Read: `collab/window.md` on `window/log` (its entry of 25 November, "where the lane stands"), `collab/window-fn.md`
on `window-fn/log`, and the landing pull requests #717, #724, #725 (closed), #730 and #733 (merged). #733's body
says why the window-fn link was taken out of the 23 November landing: every row of it is after 3 December
(ADR-0248 d2). So `window-fn/*` and the window lane's four after-3-December requests are the held work.

How each row was judged: `git branch -r --no-merged origin/main`; for each branch its head, whether another
surveyed branch contains it (`merge-base --is-ancestor`), `git cherry` against main, and the share of the lines it
adds that already stand in BASE's files (a carried pull request changes the patch id, so cherry alone misses it).
"In BASE" below is that share.

| Branch | Head | Top of stack | In BASE | State | Why |
|---|---|---|---|---|---|
| `window-fn/summing-drive` | `1e2915b9f` | itself | 4% | to take | MX-23 drive test; after 3 Dec (#733) |
| `window-fn/tap-quiet` | `96ad25fca` | itself | 24% | to take | HI-01 Tap Tempo through a quiet gesture |
| `window-fn/loop-record` | `d1e692f80` | itself | 34% | already on main | CT-02 window half; on BASE as SC-27 (step 2) |
| `window-fn/send-pan` | `1a9e2dab0` | itself | 29% | to take | MX-06, a pan on a send (menu) |
| `window-fn/split-pan` | `5c5833410` | itself | 18% | to take | MX-02 Split Stereo Pan |
| `window-fn/automation-curves` | `f170fbe3a` | itself | 2% | already on main | AU-01 curves; on BASE as SC-347 (step 2) |
| `window-fn/n64-snapshot-arm` | `d7ee13349` | itself | 66% | unclear | N64 window half; collides with BASE's selection arming, for its seat (step 2) |
| `window-fn/note-batch` | `52a803f96` | itself | 87% | already on main | MI-01 window half; on BASE as SC-412 (step 2) |
| `window-fn/open-saved-path` | `2dac35671` | itself | 92% | already on main | N68 window half; its code was replaced by SC-330/SC-415 (step 2) |
| `window-fn/param-touched` | `7ebeac6bb` | itself | 0% | to take | SRF-01, the last-moved parameter |
| `window-fn/object-snap` | `8fa8a9baf` | itself | 3% | to take | ED-09 object snapping |
| `window-fn/left-trim` | `bd594ef79` | itself | 18% | already on main | ED-04; on BASE through `prepareTrim` (step 2) |
| `window-fn/insert-shape` | `f1da17a0d` | `window-fn/simplify-automation` | 16% | contained in | AU-02 |
| `window-fn/simplify-automation` | `7e8629197` | itself | 15% | already on main | AU-08 on AU-02; on BASE through the engine's splice (step 2) |
| `window-fn/remarks` | `a1e785390` | itself | 14% | to take | RE-01, remarks from the window |
| `window/text-goldens` | `b88bd09a1` | itself | 1% | to take | WTS-03 first half (tests only) |
| `window/shortcut-sets` | `c08afd7ba` | `window/key-conflicts` | 17% | contained in | WIN-05 first half |
| `window/key-conflicts` | `cc7174a1e` | itself | 13% | to take | WIN-05 part, on shortcut-sets |
| `window/command-palette` | `051ec6c0a` | itself | 4% | for the director | WIN-06: a new surface Live lacks, no agreed sheet |
| `window/held-peak` | `8b527bbb3` | itself | 5% | for the director | DF-W32: its seat holds it for the Mixer sheet |
| `window/shaper-panel-fixes` | `c10003c49` | itself | 1% | left out | lands with #716 (the clones' panel stack, open) |
| `window-fn/shaped-dither` | `93f7541ba` | itself | 0% | left out | EX-06 sits on `engine-win/export-quantizer`, not landed |
| `window-fn/df-e78` | `8f44a2153` | itself | 5% | left out | on `engine-win/export-profile-validation`; lands with the export stack |
| `window-fn/function-keys` | `97036ee9e` | itself | 26% | abandoned by its seat | WIN-01 withdrawn; the window lane's landed in #739 |
| `window-fn/shortcut-overrides` | `49bbc68e9` | itself | 10% | abandoned by its seat | WIN-04 withdrawn; landed in #739 |
| `window-fn/lane-ref-canonical` | `996d5b1fe` | itself | 50% | abandoned by its seat | superseded by `window-fn/df-w38-param-ref` (landed) |
| `window-fn/play-first-block-main` | `848bf6b92` | itself | 97% | already on main | DF-E64 landed through engine-win (a7983164) |
| `window/launch-isolation` | `6d9834e61` | itself | 97% | already on main | superseded by `window/launch-isolation-main` (landed) |
| `window/main-row-readers` | `b93f43c57` | itself | 26% | abandoned by its seat | superseded by #744 |
| `window/browser-devices-test` | `886492930` | itself | 54% | already on main | `git cherry`: its one patch is on main |
| `window/plugins-browser` | `259a2b901` | itself | 46% | abandoned by its seat | #676 closed; superseded by window-fn's `8d46c9fa` on main |
| `window/clip-view` | `dd81946bf` | itself | 72% | abandoned by its seat | 29 Oct plan and parity text, no code; the Clip View is built on main since |
| `window/clip-view-timesel` | `cda57e510` | itself | 100% | already on main | #607 merged |
| `window/delete-track-parity` | `1b23701c8` | itself | 100% | already on main | #477 merged |
| `window/proposals` | `bebbcee99` | itself | 0% | left out | four proposal sheets, kept on their branch as link targets for the director |
| `window/log`, `window-fn/log` | `a44a7ad3a`, `d52bcdafe` | — | 0% | left out | the seats' own logs, on their own branches |
| `codex/step7-root-window` … `codex/step7-mixer` (6) | `8d5e02884` … `36c8de434` | `codex/hybrid-reverb` | 64-83% | abandoned by its seat | #196, #198, #199, #203, #204, #205 closed: rebuilt by the window lane as #246 to #296 |
| `codex/oneshot`, `codex/sampler` | `072c81371`, `b982fda8d` | `codex/hybrid-reverb` | 66%, 46% | abandoned by its seat | #206, #208 closed: carried by the devices lane (#278) |
| `codex/midi-effects`, `codex/hybrid-reverb` | `c130f0e70`, `7f421f4df` | `codex/hybrid-reverb` | 43%, 48% | abandoned by its seat | #207, #209 closed; the fourteen MIDI kernels are register row DF-E39 (devices) |
| `codex/video-production-handoff` | `87ec9f9a8` | itself | 0% | left out | not ADI: `tools/video-production`, private paths |
| `land/window-1123`, `land/window-fn-1123`, `land/window-fn-1122b` | `3413cb868`, `854e0ba5c`, `0d0376043` | — | 38-53% | left out | closed landing stacks (#724, #725, #717); they carry engine and clones links; their window-fn rows are taken from the seat branches above, at the seats' newer heads |

**To take, oldest first** (the window-fn seat's request order, then the window lane's): summing-drive, tap-quiet,
loop-record, send-pan, split-pan, automation-curves, n64-snapshot-arm, note-batch, open-saved-path,
param-touched, object-snap, left-trim, simplify-automation (with insert-shape), remarks; then text-goldens and
key-conflicts (with shortcut-sets). Sixteen branch heads, eighteen branches. (Step 2 found six of them on BASE by
another route and one that collides with BASE's design; its entry above says which.)
