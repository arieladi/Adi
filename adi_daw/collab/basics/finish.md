# Finish queue

Code is on `basics/finish-chain`, based on `origin/main` at `21e5aaab6637ca905edcdedcf6abc94c8e0b62eb`. Win reviews and lands the chain. The cumulative proof head is `d44ac3de7d4b394af0199d66c248b14c8965a095`.

| Row | Source | Integrated change | Commit |
| --- | --- | --- | --- |
| SC-450 | `basics/test-chain-2` `d4ff06904`; Test and Integrate logs | Undo and Redo arrows, command state and Info text. Preserve main's plug-in editor Undo path and render polling. The fixture now checks editor-open and editor-closed arrow state. | `84070f8e0` |
| SC-236 | `basics/midi-chain` `9d0446547`, `88a7e95b7`, `31f65c04c`; MIDI log | Legato extends the final notes to the range end, loop end or unlooped End marker. Refresh the shell fixture after deleting the middle note and check the Undo step. The GUI test uses one Undo and one Redo to prove both lengths change as a single gesture. | `bf125005b` |
| SC-237 | `basics/midi-chain` `9d0446547` | Fold follows the editor into the next MIDI clip and uses that clip's pitches. | `afa18d294` |
| SC-232 | `basics/midi-chain` `0e0b34eb3`; Wincheck log | Persist default-on Chase MIDI Notes (ADR-0203 d21). Append command 29088, extend the stable-name and title tables, order check and three keymaps. Preserve Session playback and adjust Arrangement chase. Rename the shadowed test variable from the Wincheck report, and rely on main's existing `/bigobj` for ProjectDocument. | `d9e19e974` |
| SC-233 | `basics/midi-chain` `b193251fa` | Use note onsets in the edited clip's selected time. Copy preserves offsets from the start; Duplicate advances the range. | `6aa89a1d6` |
| SC-189 | `basics/sc-374-held-mode-keys` `61faeea59`; Edit log | Drop one clip in the existing below-track target to create a track and clone its device chain. Capture live plug-in state first. Preserve move identity, remap envelopes and retain audio aliases. The mouse fixture checks move, copy and Undo. | `9228be6e1` |
| SC-363 | `d3022a429` | Set or clear Song Start from a locator or loop brace. Exercise both menus while retaining main's locator, recording and playback behavior. | `e61deb374` |
| SC-365 | `c742cf668`, `e37f58321` | Give locator labels the saved colour and use main's existing multi-row palette. Check the selected swatch, persisted colour and Undo. | `7fae085d4` |
| SC-371 | `8f65cd9e8`, `5f51a7d20`; main `05b5fefa3` | Main already selects locators with mappable Previous and Next commands and tests Delete. The Live 12 reading in SC-371 specifies no default keys, so main's IDs and bindings stand. | Main |
| SC-372 | `6725df556`, `a823ea400`, `83c760568`, `d216c17a2` | Menu and Shift+F10 open the selection's menu. Escape cancels a drag before moving focus to a track title. Main's Left and Right folding stays in place. Clip Panels is command 29089. Keep existing field editors and the context-menu hook in the software peer regression. | `9267b7a91` |
| SC-373 | `26f2d2d06`, `cab383214` | Ctrl+Space on PC and Option+Space on Mac play the selection to its exact end. Preserve main's loop and punch handling, Session handover, async Warp priming and render admission. Keep the existing Count-In reset call unambiguous. The graph probe checks the boundary inside a buffer. | `0c94f3380` |
| SC-374 | `0b1ac69a3` | Holding A restores the prior Automation Mode after release. A short tap keeps the new state. Main's held B path already restores Draw and Trim. | `6b534d152` |
| SC-188 | `basics/sc-188-latest-clipboard` `cf5b9e1f8`, `61b85200f` | The latest successful clip, time, track, envelope, note or device copy owns Paste. A refused note Cut keeps the previous copy, and SC-233 still works on a time selection. The Device View fixture covers both directions of copy ownership. | `9364e1da5` |
| SC-169 | `basics/sc-169-pre-upgrade-copy` `39241218d`; ADR-0258 d9 and ADR-0278 d9/d16 | Compare the pre-upgrade reader and writer to the leased file at open, snapshot and publication. Preserve commit-only WAL reads and main's copy-before-DDL migration. The replaced-file probes use a real schema 1.23 song and exercise the 1.24 fade boundary. | `4c1e20a4c` |
| SC-252 | `basics/sc-252-empty-candidate` `501e5999f`; Routing log | Archive overwritten concrete audio aliases independently of the original. Check the main lane, archived audio, Undo and Redo. | `48c51ca3d` |
| SC-253 | `e6d1d5bef`, `4d2d33508`, `7b850adb0`, `377a0ab43`, `0614f17dd` | Header Delete targets only its take lane, including on repeat. Restore the count and Insert controls, match their painted hit areas, and register Show and Insert aliases at IDs 29091–29092. The empty-lane guard extends main's implementation and the mapped key explains the refusal. | `5c96a04d9` |
| SC-261 | `f26e1d35a`, `e01a309be`, `27a88fde7`, `98435aa65` | Revalidate Main and Cue menu selections against the current hardware. Route compatible selected Audio To tracks in one checked edit. Use pointer traversal in the published Cue control batch. Main already carries the physical-channel policy (`25c80ab59`) and pointer traversal in both Cue voice loops (`100e74e36`). | `cc6f34113` |
| SC-269 | `basics/sc-269-main-candidate` `92a071309` | Retain compensation history on routes excluded during Resampling. Check precision and exclusion transitions. | `a95ac982e` |
| SC-276 | `basics/sc-276-monitor-candidate` `30c8780f2`, `038ac1f4d` | Hold the MIDI input snapshot through enqueue so retirement cannot race the transfer. Main already implements the Auto-monitor raw-pointer search (`846bfa5bc`). | `74f7cd49a` |
| SC-404 | `basics/sc-404-main-epoch-candidate` `98b49cb04`, `0316a5812` | Retry failed note-off and pedal releases on the exact output before fresh packets. Pin the feed epoch for a whole block. Fake outputs cover reconnects and equal display names. | `d44ac3de7` |

Main already carries the SC-186 fragment repair (`fcae7a1bd`), SC-187 Insert Silence prompt (`c6c708645`), and SC-354 Add Locator behavior. SC-447 `9c9947fbf` stays outside the chain because ADR-0271 d13–d14 rules that a measured gap is written and the take continues. The SC-27 MIDI loop-recording commits stay outside this pass because main carries MIDI loop recording under ADR-0272 d4.

## PR requested

Head `basics/finish-chain` at `d44ac3de7d4b394af0199d66c248b14c8965a095` against `main` at `21e5aaab6637ca905edcdedcf6abc94c8e0b62eb`. This request covers each integrated row above. The requested Linux and Windows proof passed. Win reviews and lands after the separate macOS build failure is resolved. [Compare the chain](https://github.com/arieladi/Adi/compare/main...basics/finish-chain)

## Proof

- With Linux GCC Debug at `b732dfd3b`, 386/387 headless suites passed with Pd, WTS-01 and the agent helper enabled. The concurrent Link run failed three timing checks. The same binary passed all 157 checks when rerun alone. Eight focused suites passed, with 2,777 checks and zero failures. Migration 474, Cue 302, graph 291, recording 416, MIDI clips 763, transport 66, window state 207, note edits 258.
- In DAW CI at `b732dfd3b`, [Ubuntu x86_64 GCC headless](https://github.com/arieladi/Adi/actions/runs/46728044499/job/142932394988), [Windows x86_64 MSVC headless](https://github.com/arieladi/Adi/actions/runs/46728044499/job/142932394846) and [Windows MSVC JUCE](https://github.com/arieladi/Adi/actions/runs/46728044499/job/142932394741) passed. The aggregate gate failed after two Apple jobs were cancelled. [DAW CI](https://github.com/arieladi/Adi/actions/runs/46728044499)
- In Windows MSVC Step 7 at `b732dfd3b`, the root window and UI test targets built with `ADI_WERROR=ON`. The software-render test step failed, four Export checks passed, and the native window probe was skipped. [Windows job](https://github.com/arieladi/Adi/actions/runs/46728035892/job/142932107936)
- In local Linux Step 7 at `b732dfd3b`, 6,439/6,440 shell checks passed. Legato produced both expected durations. The test expected two journal operations, and main's scalar gesture path stores one batch per clip. The current head changes only the shell fixture and checks both durations across a single Undo and a single Redo. [Step 7 rerun](https://github.com/arieladi/Adi/actions/runs/46746714499)
- Local Linux Step 7 shell at `d44ac3de7` passed 6,444/6,444 checks in 95.70 seconds. The full Linux GCC Debug headless run on the same head passed 387/387 suites in 1,003.45 seconds, with zero failures, skips or disabled suites. Link passed within that run in 8.85 seconds.
- Windows Step 7 at `d44ac3de7` built with MSVC `ADI_WERROR=ON` (/WX) and passed 27/27 UI suites, 4/4 Export checks and the native window smoke. [Windows job](https://github.com/arieladi/Adi/actions/runs/46746714499/job/142998517054)
- The standalone `tools/test_all.sh` discovery run exercised 368 binaries. It returned 1 after three suites tried to write to Cloud's read-only default app-data location. The run passed all six validators and the spec layout check. All three suites passed when rerun with fresh writable `ADI_HOME` directories. Media operations passed 118 checks, NI stems passed 135, and the UI document passed 1,451. The full CTest run already supplies a writable per-suite `ADI_HOME`.
- Hosted Linux Step 7 at `d44ac3de7` built with warnings as errors and passed 27/27 UI suites. [Ubuntu job](https://github.com/arieladi/Adi/actions/runs/46746714499/job/142998517401)
- Clang 19 on Linux passed syntax-only checks for all 26 changed C++ translation units using the UI build flags. The exact macOS Step 7 job failed at build, with no suites run. GitHub reports exit 1 and Cloud returned HTTP 403 for the redirected compiler log. [macOS job](https://github.com/arieladi/Adi/actions/runs/46746714499/job/142998517112)
- The earlier SC-450 head `aede83de7` passed the 27 Linux Step 7 UI suites. [Linux job](https://github.com/arieladi/Adi/actions/runs/46722589631/job/142911877427)
- [First SC-450 Windows job](https://github.com/arieladi/Adi/actions/runs/46722589631/job/142911877198) failed at build, with zero suites run. The GitHub API reported exit 2. The redirected compiler log was blocked in Cloud. A shadowing name in the new code and the separately documented SC-232 test shadowing name were corrected in the current chain. The first run alone does not identify the Windows compiler diagnostic.
- Linux compiler preflights passed the integrated Session, transport, ProjectDocument, track image, store, project files, migration and recording test translation units. The earlier UI preflight caught a duplicate declaration in SC-372 and the migration fixture's deduced return type. Both were corrected. The integrated arrangement, clip editor, app and shell fixture then passed their individual preflights before the last routing changes.
- Cloud setup smoke created and opened a schema 1.24 project at both the original SC-450 head and `d44ac3de7`, with 28 integrity checks, zero errors and zero warnings. The Node helper ran 15/15. All six repository validators and the spec layout check pass at `d44ac3de7`.

### Proof by row

The shell checks are reported as one suite. The table identifies the regression coverage for each row.

| Rows | Evidence |
| --- | --- |
| SC-450 | Shell, Control Bar command enablement and editor-open Undo and Redo. |
| SC-236 and SC-237 | Shell, Legato undo/redo and Fold across clips. Note edits, 258 checks including selected range, loop and unlooped end. |
| SC-232 and SC-233 | Shell, persisted command and keymap plus the four time-selection commands. MIDI clip playback, 763 checks including Arrangement chase. |
| SC-189, SC-363, SC-365, SC-371, SC-372, SC-374 and SC-188 | Shell, clip drop and device chain, locator actions and colour, mapped selection, context menu and held keys, and the latest clipboard write. |
| SC-373 | Shell, key handling and playback boundary. Transport, 66 checks. |
| SC-169 | Migration, 474 checks including replacement at the 1.23 to 1.24 boundary. |
| SC-252 and SC-253 | Recording commands, 416 checks including overwritten audio. Shell, take lane keyboard commands and header Delete. |
| SC-261 | Shell, stale hardware menu and selected Audio To routing. Cue, 302 checks. |
| SC-269 | Graph, 291 checks including the excluded route's compensation history. |
| SC-276 and SC-404 | Shell, fake input retirement and distinct fake outputs for retry. |

## For win

- The macOS UI build needs its compiler diagnostic before landing. The Actions job linked above has the log. The Cloud draft includes the exact log host for review.

- SC-372. Verify the physical Menu key on hardware. The software-peer fixture exercises the key state and the Shift+F10 route.

- SC-232. The MIDI log places the command beside Delay Compensation provisionally. Check Live 12's Options menu order and chase-off behavior at a loop wrap when the reference installation is available.
- SC-253. This chain preserves main's combined Automation and take lane display. The Routing log asks whether Live's exit from Automation Mode on Show/Insert should supersede it.
- SC-269. The candidate restores compensation history across the excluded route. The Routing log separately identifies the placement of a Resampling take with nonzero Main-path latency, including punch and loop boundaries.
- SC-277. Reserve a format minor for `track_inputs` (destination, source track, and Pre FX, Post FX or Post Mixer tap) and `track_outputs` (Sends Only or No Output). Put the staged DDL in the canonical schema and migration. The Routing log also describes the separate nonexclusive MIDI routing and post-effects MIDI delivery gaps.
- SC-406. Reserve a format step for the existing MIDI output route's CBOR `channel_map` to persist the optional paired `mpeZone` (lower or upper) and `mpeMembers` (1–15) with the hardware destination. Specify how earlier readers handle the added fields. The Routing log also asks for project-owned per-device zone storage when compatible plug-ins need independent settings across reopen.

## Outside review WIP

Compared `b33d59e00` with main. Main already incorporates the outside review's runtime fixes:

- Recording discard releases its ownership lock before removing the folder (`b93390872`, with shared-preview cleanup in `96ba72860`). Recording recovery scans use UTF-8 and ignore unrelated Unicode entries, with tests at both directory levels. Startup matches a requested project's file identity when finding interrupted takes.
- Backup restore checks directory identity on case-insensitive volumes (`f4d18439d`). Main checks the migration copy's folder by filesystem identity. Old Linux filesystem magic constants and direct headers are supplied on platforms that need them.
- Missing Main Out stays off unrelated outputs (`25c80ab59`), and Main already uses pointer traversal for Cue voices (`100e74e36`) and MIDI Auto monitoring (`846bfa5bc`). First-open MIDI ports are published to the window and the first device processor is connected to the MIDI output feed.
- Main sorts Favorites during a plug-in scan (`a2b0648e2`), imports MIDI files activated in Browser Places, refreshes open Undo History after a snapshot, and refreshes Current Project after Collect All and Save (`0bf77b33d`, with tests including `bb6f022bd`).
- Main dims Show Take Lanes where there are none (`02816c4c5`), removes misleading sort flags on Project Files columns (`945d7e2c6`), and restores a hidden Browser when Settings enables Info View (`fcf37e6e6`). Portable test paths and header fixes are already included, including `d8c8467cf`.

No runtime finding from that WIP required applying the parked commit. The cumulative runs cover the inherited regression fixtures where registered.

## Resume

The requested Linux and Windows proof and the standalone test follow-up are complete on the published head. The remaining landing check is the macOS build. Read the linked runner log, correct any source regression in its owning commit, and repeat the affected proof on the resulting head. The current Cloud instance returned 403 for the job log on `productionresultssa4.blob.core.windows.net`. The reusable setup draft includes that exact host for review.

## Finish 2, 2 December

The previous chain at `d44ac3de7` is with Win. Win resolved its Arrangement conflicts on `land/basics-1202b` and marked the Menu-key state `[[maybe_unused]]` after macOS Clang reported `-Wunused-private-field`. The new chain starts from `origin/main` at `f42b99471` and is published at `7c4c359d6803d60812ecd8f246d5b03794b23fc4`.

| Row | Source and change | Commit | Current proof |
| --- | --- | --- | --- |
| SC-504 | Sheet 8 and main's SC-484 off-thread sample path. Store Gamma, Smoothing and Pitch inside the sample state, preserve the 0.5, 1/3 oct and 0 st defaults for older songs, and retain the settings across clearing or replacing the sample. Size is five buttons and retains the relative work hints. | `fcbdac3f6` | Pd-enabled Linux document suite passed 1,456/1,456 checks. It covers colour rebuild, Undo, Redo and replacement. The Pd-enabled shell then passed all 6,750 checks, including the knob gesture. |
| SC-505 | Sheet 4, the Pd Echo declarations and the note readout finding from SC-509. Keep the lower readouts inside their cells and reduce their display precision. The Pd host reads and displays exact unit-note divisions such as 1/60 while the free controls retain milliseconds. | `09a40bb9a` | The Pd-enabled built-in device suite passed 292/292 checks, including 1/60. The first shell run caught a fixture that edited Echo before opening Device View. The corrected shell passed 6,750/6,750 checks in 89.03 seconds, including the active Echo and both card heights. |
| SC-277 | `384b170aa`, `37110448b`, `4ed4f80e2` plus the input monitor pattern from `b0d16ae16`. Stage the input taps and output modes at 1.31. The earlier main route changes already allow an explicit Audio To destination. Keep main's gap behavior and use a tap checked against the pinned graph. The recording tap also feeds Monitor In and armed Auto. The gesture-preview rebuild carries the same monitor binding. | `b5147797e` | Schema and op validators passed. The staged fixture covers ownership, constraints, mixed sources and suppression. Exact-head focused Linux suites passed. Migration 474, track deletion 72, graph plan 81, Session 314, audio recording 253 checks. The staged checks cover receiver monitoring, the preserved source output and feedback refusal. |
| SC-406 | `d2cbdb3d3`, `dd669e9bd` and the MIDI 1 byte encoder from `33c183084`. Stage paired zone and member keys on SC-404's existing route at 1.28. Preserve per-run MIDI mute and release, exact output selection, and reconnect epochs. | `7c4c359d6` | Schema validator passed with no DDL for 1.28. Exact-head MIDI clip suite passed 775 checks. It covers the version gate and paired keys, the staged hardware range, reconnect and the independent plain route. |

Hosted proof at `0e0282e6c` passed 27/27 Linux UI suites, 28/28 macOS UI suites, and MSVC /WX with 27/27 UI suites, 4/4 Export checks and the native smoke. Windows at `cfd14506a` stopped in the /WX build with exit 2 and ran zero tests. A local Clang shadow scan found that the new Audio From handler's argument hid the window's input member. The current head changes only that argument name. The focused suite binaries and the full headless inputs are identical. [Device run](https://github.com/arieladi/Adi/actions/runs/46873296725) · [First combined run](https://github.com/arieladi/Adi/actions/runs/46877451863) · [Current run](https://github.com/arieladi/Adi/actions/runs/46882395861)

### Outside review WIP at the new base

The audit of `b33d59e00` above still holds at `f42b99471`. Main includes the recording cleanup and file-identity checks, hardware output policy, Cue and MIDI Auto iteration, startup port and output-feed publication, Browser and history refreshes, take-lane action state, Project Files presentation, Info View recovery, and portable test paths and headers. The inherited tests run with this chain. There was no remaining runtime change from the parked commit to apply.

### For win

The device-only macOS job succeeded. The Cloud download of its raw compiler log returned 403 on `productionresultssa17.blob.core.windows.net`. The combined macOS job will be checked after it finishes. The first combined Windows job also returned 403 for the raw log on `productionresultssa12.blob.core.windows.net`. The Windows rerun will test the shadowing repair. The original diagnostic is still unavailable in Cloud. [Windows job](https://github.com/arieladi/Adi/actions/runs/46877451863/job/143452297963) The staging checks leave production at 1.24. The two migration rows wait for their reserved order. The log will record a PR request per row once the required proof is available.

### Resume

The focused routing checks passed on the published head. The full headless and Pd-enabled window builds are running in `/workspace/Adi`. The first complete build exposed an omitted gesture-preview call site, which is fixed at this head. The earlier device-only Pd-enabled shell and document checks have passed. Finish the full Linux suites and check the hosted Linux and macOS jobs. Verify the current MSVC rerun. If the build still fails, retrieve the first compiler diagnostic before making another source change. Record the macOS compiler log or any access refusal here.

## Automation as Live 12, 3 December

### For win

Source is ADR-0281 d4, the SC-513 to SC-519 rows and Win's measurements from Live 12. The new chain starts at `daecd3f2b` on main, with #866. It is published as `basics/automation-live-chain` at `28c985979`. Proof runs on the cumulative head.

| Row | Commit | Change and proof to collect | Handoff |
| --- | --- | --- | --- |
| SC-513 | `d3df7de10` | Volume and send use the shared mixer meter scale. The send spans its own 0 dB ceiling to the foot. Existing songs retain their stored points, time, curves and format. At different fader heights the curve now interpolates in fader space, so from silence to 0 dB the midpoint plays about −25.71 dB, previously −35 dB. SPEC §6.3.3 is in the same commit. Tests cover engine samples, splice guards, exact marks and window pixels. | PR requested at `28c985979`, full proof passed |
| SC-514 | `6265323af` | Active envelope full colour, other envelope lines and point rings pale pink. Window pixels cover both states. | PR requested at `28c985979`, full proof passed |
| SC-515 | `2e1382713` | Drag readout has the light fill, dark text and border, offset shadow and two-decimal dB formatting. Window checks include 0.00 dB, −inf dB and box pixels. | PR requested at `28c985979`, full proof passed |
| SC-516 | `a3ac3dad1` | Light square handles with dark outlines, dark fill under drag, diagonal preview during skew. Window pixels and the existing stretch/skew Undo fixtures cover the gesture. | PR requested at `28c985979`, full proof passed |
| SC-517 | `1f633ed00` | Four-pixel ticks in the active envelope colour in the beat ruler, for its stored breakpoints. Window pixels check their height and active-lane ownership. | PR requested at `28c985979`, full proof passed |
| SC-518 | `85d0c23c1` | Plain click between existing breakpoints selects the segment in blue without writing history. The curved-segment fixture checks its midpoint pixel, stored points and Undo history. | PR requested at `28c985979`, full proof passed |
| SC-519 | `93b012d1b` | Light blue time selection, musical curve progression in beats, and the existing nanosecond lane clock. Curve guards in splice, clipboard and time edits follow the musical clock. Engine samples cover the tempo change and retained elapsed-time behavior. Window pixels cover the straight line and selection fill. | PR requested at `28c985979`, full proof passed |

The Linux GCC focused run passed time edits (413 checks), core splice (1,320), automation placement and playback (51), automation edits (76), and clip envelopes (52). The follow-up strict GCC curve executable passed 59 checks. The store splice fixture initially used the edit clock's 120 BPM lead-in without an authored tick-zero event, while the playback clock inherited its first event's BPM. With an authored 120 BPM root it passed all 260 checks against the beat clock, including outside the edited range at every sample. All six validators passed. The full GCC headless and Pd-enabled window builds are running with `ADI_WERROR=ON`.

The first offscreen shell diagnostic ran 6,851 checks. All new automation checks passed. Its three failures were inherited linear-dB assertions for a send midpoint and two actions on the same Volume breakpoint in an added lane. The final commit updates those positions. The relinked offscreen diagnostic then passed 6,852/6,852 checks. It used the local headless core archive while the standard window build was rebuilding its own archive. Clang 19 syntax checks passed for all 17 changed C++ translation units, including the corrected shell fixture.

The exact-head Linux GCC/Pd window build passed 27/27 Step 7 suites in 142.37 seconds with warnings as errors. The standard shell rerun passed all 6,852 checks. Five focused suites built normally at this head passed 2,103 checks. The separately registered native Save As probe passed 1/1 under Xvfb in 0.95 seconds.

Windows built the app and UI test targets with MSVC /W4 /WX and passed 27/27 window tests, 4/4 Export checks and the native window smoke. Hosted Ubuntu passed the 27 window tests and the native Save As probe. [Windows Step 7 job](https://github.com/arieladi/Adi/actions/runs/47204540306/job/144605151755) [DAW CI](https://github.com/arieladi/Adi/actions/runs/47204540875) · [Step 7 UI, MSVC and macOS](https://github.com/arieladi/Adi/actions/runs/47204540306)

Follow-ups after the seven row commits retain the fader scale during simplification, keep explicit point insertion on double-click, preserve a trimmed Hold and keep the existing floor rule for quiet points sharing the fader's bottom height. On a rise from silence to a point above the lowest mark, the open segment approaches −60 dB at the bottom. This is where the mixer scale ends. The point itself still plays its stored value.

GitHub cancelled macOS Step 7 before any steps ran. The raw-log download returned Forbidden from the redirected host `productionresultssa12.blob.core.windows.net`, and GitHub refused the job-only retry while the other Step 7 jobs were running. It accepted the macOS-only rerun after those jobs passed. The focused macOS probe also lost its runner before any steps ran. The Step 7 retry passed. Cloud returned Forbidden again when downloading the retry's raw log. [Successful macOS Step 7 retry](https://github.com/arieladi/Adi/actions/runs/47204540306/job/144625515469) [Cancelled macOS Step 7 job](https://github.com/arieladi/Adi/actions/runs/47204540306/job/144605152028) · [macOS probe](https://github.com/arieladi/Adi/actions/runs/47207533762)

Live's ruler behavior during transient breakpoint drags has no measurement in the supplied reference. Ticks follow stored points and refresh at commit. If Win measures moving ticks, the point draft positions already used to paint the envelope can supply the ruler as well. The transform handles keep their existing hover behavior. The supplied figures do not establish whether Live shows them with the pointer away from the range.

### Closeout

The full local Linux GCC headless suite passed 388/388 in 635.67 seconds. Hosted CI passed the strict GCC, Clang and Apple Clang jobs and the aggregate gate. Step 7 passed on Linux, Windows and macOS after the macOS-only retry. Exact head `28c985979` is with Win for landing. [Headless matrix](https://github.com/arieladi/Adi/actions/runs/47204540875) · [Step 7](https://github.com/arieladi/Adi/actions/runs/47204540306/attempts/2)

## Finish 2 review, 4 December

### For win

Reviewed Gemini section B at `45f1752e` against the original Finish 2 head `7c4c359d6`. The four review commits are published on `basics/finish2-chain` at `416eff8a3`. The automation handoff above still stands. [Review](https://github.com/arieladi/Adi/blob/45f1752e/adi_daw/collab/gemini.md) · [Finish 2 head](https://github.com/arieladi/Adi/commit/416eff8a3)

| Finding | Repair commit | Result and proof |
| --- | --- | --- |
| B1.1 and B1.2, SC-504 | `cafd8f9f8` | Color Cab uses the shared ValueSliders and lays out the same controls in the fallback. The regression exercises a 1 px slip, fine drag, reset and fallback bounds. The Pd window run is underway. |
| B4.1 and the validator docstring, SC-277 | `825e248c8` | The staged 1.31 schema requires a 1.31 reader. The migration seeds the same marker, and duplication copies an owner's rows without copying downstream listeners. All six validators passed at `416eff8a3`, including 9d and 9e. An independent historical binary probe passed 4/4 checks on the committed SQL. It refused document playback and headless Apply, duplicated the source and its output without duplicating its listener, and refused raw deletion of a referenced source while preserving the listener. The current Linux migration, track-delete and Undo runs are underway. |
| B2.1, SC-277 | `7b24b75b5` | Audio To choices walk ordinary routes and track-input taps when excluding cycles. The regression stages the real SQL and covers direct and mixed cycles and a safe choice. The Pd window run is underway. |
| B2.2, SC-505 | `416eff8a3` | Echo checks the duration before calculating a note division, preserves unit values such as 1/60 and formats multi-numerator values such as 3/16. Pd declarations clamp all three Sync controls to positive values. The fraction display was a reproducible defect. The Pd device run is underway. |

Production remains at 1.24. When 1.31 is activated in the reserved order, carry the staged marker seed into the canonical schema for new projects. The staged upgrade writes the marker inside the same transaction as the routing DDL.

SC-505 passed 14/14 strict GCC focused checks against the patched host with the native Pd backend. The probe covers all three Echo Sync readouts, the 1/60 endpoint and a 3/16 value. This is the focused proof for `416eff8a3`. [Exact-head DAW CI](https://github.com/arieladi/Adi/actions/runs/47331452967) · [Exact-head Step 7](https://github.com/arieladi/Adi/actions/runs/47331452961)

A dry-run landing of `416eff8a3` with main at `daecd3f2b` found one conflict, in the validator's docstring. The checked resolution keeps main's 9c text about the 1.24 fade marker and appends this chain's 9d and 9e descriptions. The merged validator passed all checks, including the unchanged 1.24 fade rule. [Main's 9c correction](https://github.com/arieladi/Adi/commit/1a413f2e0)

The same dry run against main after #867, at `7b4dbaaad`, has that same single docstring conflict.

## Audit leftovers, 4 December

### For win

The lead landed both earlier audit branches in #867. Main `7b4dbaaad` has the same tree as the tested PR head `69d98cf3c`. I checked the landed fixes before applying any of my separate candidates. The Part B candidate push was rejected as non-fast-forward and did not change the published branch. The Step 7 Linux, MSVC /WX and macOS jobs passed, as did strict GCC, Clang, Apple Clang and the aggregate headless gate. Cloud was refused the raw macOS log by `productionresultssa19.blob.core.windows.net`. [#867](https://github.com/arieladi/Adi/pull/867) · [DAW CI](https://github.com/arieladi/Adi/actions/runs/47307643996) · [Windows Step 7](https://github.com/arieladi/Adi/actions/runs/47307643974/job/144954689171) · [macOS Step 7](https://github.com/arieladi/Adi/actions/runs/47307643974/job/144954689123) · [Gemini audit](https://github.com/arieladi/Adi/blob/76ef6d82a/adi_daw/collab/gemini.md)

| Finding | Landed commit | Result |
| --- | --- | --- |
| A1.1 | `f78486bda` | Verified all five Arrangement slop guards. The landed off-center 1 px held-fade test checks that both the fade and Undo head stay unchanged. |
| A1.3 | `0119890eb` | Verified focused entry survives a move off the row and keyboard focus loss ends editing. The test delivers the focus callback. Actual keyboard focus inside the native macOS popup remains unverified. |
| B1.1 | `45ce77f8f` | Verified the fallback flush and test injection for unsupported full sync, fallback failure, and a real full-sync error. Physical USB or network media were not exercised. |
| B1.2 and B1.3 | `df09b9314` | Verified WAL probing and the immutable URI use the same path identity for the platform. The landed tests cover uncheckpointed WAL through a symlink and a relative filename. The separate baseline probe independently reproduced the symlink failure and confirmed the relative filename was already made absolute through the project lease. |
| B1.4 | `82e54b613`, `69d98cf3c` | Verified the refit retains falling Bezier and Exp slices with a silence endpoint. The landed tests check that endpoint and seven samples per curve. The later assertion fix allows rounding on Apple Clang. |

When landing the still-pending automation chain after #867, retain main's latched `pressMoved(e)` and the automation chain's segment click and readout cleanup in the overlapping `ArrangementCanvas::mouseUp` branch. The transform refit in `automation_clipboard.cpp` merges without a text conflict but needs to fit in mixer depth when the depths differ, so it matches the nonlinear fader playback. With the landed falling Exp fixture, a straight dB fit on the merged reader gives −13.6653 dB at the trimmed midpoint instead of −14.1324 dB. Keep the exact knot values, including stored silence, and verify the landed rising and falling fixtures against the new mapping. The completed automation branch remains at its proved head.

The remaining candidates start from `7b4dbaaad` on `basics/review-leftovers-chain`, published at `8d7f5ebac`. The three A1.2 gesture fixes from #867 were checked against the old audit first. These new commits address specific cases that remained. [Candidate head](https://github.com/arieladi/Adi/commit/8d7f5ebac)

| Finding | Commit | Result and proof |
| --- | --- | --- |
| A1.2 Info box and channel preview | `e24493816` | A drag that moves four pixels and returns to its start leaves Analysers closed. Strict GCC syntax passed for the changed window sources and shell tests with the controller follow-up. The runtime fixtures are queued for the combined window run. |
| A1.2 controller point | `b4c2d4b41` | Returning a drag to its off-centre press preserves the original CC point and Undo head. Strict GCC syntax passed with the Info follow-up. The runtime fixture is queued. |
| A1.2 sample trim | `e30ae7e96` | A stationary click or 1 px slip starts no parameter gesture and leaves the Status Bar alone. A four-pixel drag still sends a single Begin and End when returning inside the threshold. The runtime fixture is queued. |
| A1.5 and A1.6 | `135bc5b12` on main | The targeted 440/463.44 Hz blend at −12 dB is rejected at both pointers in all 16 phases. The separated 440/580.625 Hz −12 dB pair reads both pitches in all 16 phases, with under 0.034 cents error. Verified using the FFT probe. |
| A1.7 triad edge | `8d7f5ebac` | The landed detector could return 554.365 Hz at the 659.255 Hz pointer. The fix includes two neighbours on the same side of the selected peak when fitting the three tones. The strict GCC probe with the repository's actual Spectrum and PFFFT passed 28/28, including all three pitches in the reported triad within 0.465 cents. The new suite assertion checks each pointed pitch independently. |

The same probe still abstains on the tightly spaced bass saw partials up to 146.8 Hz. Recovering those needs more measured spectrum information. The 47 Hz recovery at the edge of the lowest measured bin, with a DC offset, is still under test. The POSIX restore fallback can overwrite a file created between the name check and plain rename on volumes missing exclusive rename. The existing rollback warning reports that limitation and failed restores retain the recovery copy. This requires a decision on what should happen on volumes without an atomic no-replace primitive.

The latest Fade Editor review concerns Win's separate `land/basics-1204b` stack. The reported missing FMA tolerance is already on main in `69d98cf3c`. Check the active stack against that commit. When resolving the Arrangement overlap, the numbered fade-sharing shortcut can populate a draft before the four-pixel threshold. Gate draft creation on actual movement while retaining the chosen relation for a subsequent drag. [Latest Fade Editor review](https://github.com/arieladi/Adi/blob/42a7e431a/adi_daw/collab/gemini.md)

## Exact-head proof, 4 December

### For win

The full hosted DAW matrix and Step 7 window jobs passed at Finish 2 head `416eff8a3`, including the strict GCC, Clang, Apple Clang, MSVC /W4 /WX, and Pd float-64 jobs. Step 7 passed its 27 Linux, 27 Windows and 30 macOS window suites, four Windows Export checks and native Windows smoke. The local strict GCC Pd-enabled run passed 14/14 focused headless suites, including 296 device checks, 81 plan checks, 775 MIDI clip checks and the staged routing duplicate/delete/Undo fixture. The local Pd-enabled shell passed 6,773/6,773 and the document passed 1,464/1,464. All 13 changed C++ translation units passed strict Clang syntax checks. GitHub refused the raw macOS log through `productionresultssa18.blob.core.windows.net`. [DAW CI](https://github.com/arieladi/Adi/actions/runs/47331452967) · [Linux Step 7](https://github.com/arieladi/Adi/actions/runs/47331452961/job/145035958708) · [MSVC Step 7](https://github.com/arieladi/Adi/actions/runs/47331452961/job/145035958701) · [macOS Step 7](https://github.com/arieladi/Adi/actions/runs/47331452961/job/145035958751)

| Row | Handoff |
| --- | --- |
| SC-504, Color Cab B1.1/B1.2 | PR requested at `416eff8a3`. The Pd shell passed the slipped click, fine drag, three reset paths and fallback layout checks. |
| SC-505, Echo B2.2 | PR requested at `416eff8a3`. The 296-check Pd device suite and the 14-check actual Pd readout probe passed. |
| SC-277, 1.31 routing B4.1/B2.1 | PR requested at `416eff8a3`. The schema guard, four legacy checks, staged duplicate/delete/Undo, and the shell's mixed routing cycle checks passed. |
| SC-406, 1.28 MIDI output MPE | PR requested at `416eff8a3`. The validator and all 775 MIDI clip checks passed. |

The latest dry-run merge into main `c457ea84e` still has only the validator docstring conflict described above. Keep main's 9c paragraph and append 9d/9e. The additional local full Linux builds are running.

The published audit leftovers at `8d7f5ebac` passed the hosted Step 7 window matrix on all three platforms with warnings as errors, including MSVC /W4 /WX. Its changes are confined to JUCE window sources and window tests, so the headless proof is the same as #867. GitHub refused the raw macOS log through `productionresultssa7.blob.core.windows.net`. The dry run against main `c457ea84e` merged cleanly. [Audit Step 7](https://github.com/arieladi/Adi/actions/runs/47333406944) · [Audit macOS job](https://github.com/arieladi/Adi/actions/runs/47333406944/job/145042645375)

| Finding | Handoff |
| --- | --- |
| A1.2 Info box and channel preview | PR requested at `8d7f5ebac` for `e24493816`. The return-to-press regressions passed in Step 7. |
| A1.2 controller point | PR requested at `8d7f5ebac` for `b4c2d4b41`. The off-centre return-to-press CC and Undo regression passed in Step 7. |
| A1.2 sample trim | The exact-head Step 7 build passed. The sample trim fixture is inside the Pd-only OneShot test, so the local Pd-enabled exact-head shell run will supply the gesture proof needed for the PR request. |
| A1.7 triad edge | PR requested at `8d7f5ebac` for the triad fit. The regression and 28/28 standalone checks passed. |

The exact audit head `8d7f5ebac` passed all 777 checks in the local strict GCC Pd-enabled shared-analysis suite. The separate Pd-enabled shell build for the OneShot sample trim fixture is running.

The full local Linux window suite at `416eff8a3` also passed 27/27 in 179.89 seconds with native Pd enabled and GCC warnings as errors. CTest reported zero failures, disabled tests or skips.

### For win

#868 landed the Fade Editor follow-ups before this continuation resumed. Main `c457ea84e` contains the separate sharing choices, no-op return drags, malformed preset refusal, curve-box slop and existing FMA tolerance. The remaining Arrangement overlap was reproducible in the code on main. Pressing a numbered sharing choice while a fade handle was held could prepare an edit before a drag, and mouse-up could write it. The follow-up at `f72394906` on `basics/fade-sharing-slop` keeps the chosen relation and waits for a real drag before planning. Its fixture checks key 5 after a held 1 px slip leaves the status, all fades and Undo unchanged, then checks key 5 still applies after a real drag. Exact-head Step 7 has been requested. [#868](https://github.com/arieladi/Adi/pull/868) · [Fade sharing follow-up](https://github.com/arieladi/Adi/commit/f72394906)

A1.4 and A1.8 are published at `a6dffbe02` on `basics/review-leftovers-chain`. The estimator now fits the low tone and bounded DC offset from the same bins and replaces the nested phase and offset search. Its final production and test files passed strict GCC and Clang syntax checks. The native PFFFT probe passed 30/30 checks with each compiler. It recovered pure 47 Hz and 48 Hz on 256/256 phases each, recovered 208/256 47 Hz readings with +0.1 DC where main recovered 0/256, and matched all 1,684 band-pointer checks. The 6,720-frame cutoff sweep produced zero errors over five cents, down from 93 on main, and no subfloor or DC-only detections in 120 frames. Within 0.001 bin below the cutoff an ambiguous reading can still occur, with worst error 3.46 cents. The independent review caught a wider DC acceptance at bins 3 and 4 in an intermediate patch. The committed guard preserves the baseline acceptance counts there, including rejecting all 32 unbounded-offset phases in the new fixture. Full window proof is underway. [Low pitch follow-up](https://github.com/arieladi/Adi/commit/a6dffbe02) · [Fade sharing Step 7](https://github.com/arieladi/Adi/actions/runs/47387800678)

For A1.8 the final PFFFT benchmark measured per-thread CPU time over 256 calls per fixture with precomputed frames. At 55 Hz and +0.1 DC, median fell from 433 to 247 microseconds and p95 from 709 to 407 microseconds. For pure 47 Hz, median fell from 332 to 59 microseconds with 256/256 readings. The two audit follow-ups merge together cleanly against `c457ea84e`. The four fade syntax checks have passed, covering Arrangement and its shell fixture under strict GCC and Clang. [Pitch Step 7](https://github.com/arieladi/Adi/actions/runs/47388151119) · [Fade sharing Step 7](https://github.com/arieladi/Adi/actions/runs/47387800678)

A1.2 SampleTile `e30ae7e96` is ready. PR requested at `8d7f5ebac`. The local strict GCC Pd-enabled shell passed all 6,866 checks in 90.54 seconds, including the Pd-only OneShot fixture for zero parameter events on a click and a one-pixel slip, and exactly one Begin and End on a real drag.

The strict GCC Pd-enabled window spectrum suite passed all 628 checks at `a6dffbe02`, including the low-frequency offset and three-tone pointer regressions. The Step 7 Windows and Linux jobs are building and macOS is queued.

The local Pd-enabled shell passed 7,139/7,139 in 101.18 seconds on combined tree `e2fa7830a` from `a6dffbe02` and `f72394906`, with strict GCC. The run includes the numbered fade choice, one-pixel slip and subsequent real drag in the multi-clip fixture. Both macOS jobs have obtained runners. The separate Windows, macOS and Linux Step 7 jobs still need to report their final results.

### For win

I checked the active Mac-test landing stack #870 at `a292e3fed`. If it lands first, `a6dffbe02` has one header conflict in `ui_shell.hpp`. Keep #870's Info box single-click reset and double-click Analysis behavior, plus the audit's `mouseDrag` declaration and latch. The implementations already merge cleanly. In the combined shell fixture, the excursion back to the press must check `infoView.frozen()` as well as the closed Mix View. Under the new click behavior a spurious reset would otherwise pass the existing assertion. `f72394906` merges cleanly with #870. Finish 2 still has only the same schema docstring conflict. [Mac-test landing stack](https://github.com/arieladi/Adi/pull/870)

The hosted Ubuntu job passed all 27 Step 7 suites and the native Save As probe at `a6dffbe02`. The hosted macOS job passed all 30 Step 7 suites at `f72394906`. GitHub refused the raw log for that macOS job through `productionresultssa14.blob.core.windows.net`. The Windows builds and the remaining window jobs are still running. The supplemental local strict GCC headless build at `416eff8a3` finished and is running all 388 registered suites. [Pitch Ubuntu job](https://github.com/arieladi/Adi/actions/runs/47388151119/job/145234122887) · [Fade sharing macOS job](https://github.com/arieladi/Adi/actions/runs/47387800678/job/145232836629)

The supplemental local Finish 2 headless run reproduced the three recorded `adi_link_playback_tests` failures in DF-E117. Warp's Complex path failed to publish the requested streaming pages, then lost continuity and missed the tolerance. The owner reported 868.23 ms. These are the same three checks recorded on #854. This is the second observed failure to report to the engine seat. The hosted strict matrix at `416eff8a3` passed. I will rerun the failed local suite alone after the full run releases its resources. [DF-E117](https://github.com/arieladi/Adi/blob/c457ea84e/adi_daw/docs/DEFERRED.md) · [Prior failure](https://github.com/arieladi/Adi/blob/c457ea84e/adi_daw/collab/win/RERUNS.md)

## Verification on 5 December

### For win

Both published audit heads passed Step 7. Each run passed 27/27 Ubuntu window suites and the native Save As probe, 27/27 Windows suites with MSVC /W4 /WX plus four Export checks and native smoke, and 30/30 macOS suites. GitHub refused the raw pitch macOS log through `productionresultssa14.blob.core.windows.net`, the same host that refused the fade sharing log. [Pitch Step 7](https://github.com/arieladi/Adi/actions/runs/47388151119) · [Pitch macOS job](https://github.com/arieladi/Adi/actions/runs/47388151119/job/145234123127) · [Fade sharing Step 7](https://github.com/arieladi/Adi/actions/runs/47387800678)

| Finding | Handoff |
| --- | --- |
| A1.4 and A1.8, bounded low-pitch fit and reduced CPU cost | PR requested at `a6dffbe02`. Both compiler probes, 628 Linux Pd spectrum checks and the three hosted window jobs passed. |
| A1.1, numbered fade sharing after slop | PR requested at `f72394906`. Strict GCC and Clang syntax, the local 7,139-check Pd shell integration run and the three hosted window jobs passed. |

The supplemental local headless run at `416eff8a3` passed 387/388 in 781.57 seconds. The sole failure was the repeated DF-E117 Link playback suite. The isolated rerun passed all 157 checks in 8.61 seconds. Complex Warp's error on that rerun was 37 samples against a 160-sample tolerance. The hosted full headless and window matrices at that head remain green. This adds the Link playback recurrence to DF-E117 alongside the Warp playback recurrence already recorded by Win in `300c92696`. [Finish 2 hosted headless](https://github.com/arieladi/Adi/actions/runs/47331452967) · [DF-E117 on main](https://github.com/arieladi/Adi/blob/e5a3223f8/adi_daw/docs/DEFERRED.md)

I prepared the merges against main at `e5a3223f8` after #870 and #871. The Finish 2 merge `6619217fc` keeps main's schema check 9c and its staged 9d/9e checks. All six validators passed on that merged tree, with one docstring conflict resolved. The audit merge `1a9dc4a34` includes both proved audit heads, keeps the director's click and double-click actions, and checks that the picture stays frozen after the pointer returns to the press. It has passed the diff check. Its local Pd window build is running. These are disposable local merges. The PR requests above name the published heads that passed hosted CI.

The audit merge `1a9dc4a34` passed all six validators and the strict GCC Pd window checks on current main `e5a3223f8`. The shell passed 7,228/7,228 and the spectrum suite passed 628/628 in 101.67 seconds together. The shell run covers the director's click reset, double-click Analysis and the audit's return-to-press drag preserving the freeze. It also covers the numbered fade choice and all prior gesture regressions.

The landing requests are at `416eff8a3` on `basics/finish2-chain`, `a6dffbe02` on `basics/review-leftovers-chain`, and `f72394906` on `basics/fade-sharing-slop`. The two current-main merge rehearsals are available in the shared workspace at `/tmp/adi-finish2-e5a-review.4pRwVF` and `/tmp/adi-dec4-audit-resume`. Win has the landing step. DF-E117 and the remaining audit questions are recorded above.

## Small audit, 5 December

### For win

`basics/audit-small` starts at main `cc3129848`. The local build used GCC 14 with Pd, JUCE and `ADI_WERROR=ON`.

- `14a2801a1` clips Arrangement waveform and clip-volume zoom coordinates to the visible viewport before converting them to integer pixels. Geometry tests cover coordinates beyond the integer range. [Commit](https://github.com/arieladi/Adi/commit/14a2801a1)
- `c732b583a` keeps selected or armed hosted instruments awake and lets built-in instruments use their usual activity-based sleep policy. The device-model tests cover built-in, CLAP and VST3 instruments. [Commit](https://github.com/arieladi/Adi/commit/c732b583a)
- `773366f3c` records the Windows agent-log lock error at the failing call, before cleanup can overwrite it. Tests check a missing lock on both platforms, including the native Windows error for both acquisition paths. The native Windows assertions still need a run on the build PC. [Commit](https://github.com/arieladi/Adi/commit/773366f3c)
- `fd96a349d` removes the Clip View container from Tab traversal. Explicit Navigate shortcuts can still focus the empty Clip View and the panels, and Tab reaches the Note Editor. The window suite covers these paths. [Commit](https://github.com/arieladi/Adi/commit/fd96a349d)

Strict Linux proof at published head `fd96a349d` passed all four focused suites in 80.40 seconds. UI seams passed 632/632 checks, device model 77/77, agent log 33/33 and the window shell 7,267/7,267. The window fixture puts focus on the Arrangement canvas before dispatching Alt+3, as the keyboard path requires. The next verification is the native Windows agent-log regression with MSVC warnings as errors. [Branch](https://github.com/arieladi/Adi/tree/basics/audit-small)

### For win

- SC-555 · `be5484a3b` · `automationArm` and `mixerAutomationMenus` · +95/−19 (product +74/−17, tests +21/−2). The automated device and mixer menus share Live’s command order. Edit MIDI Map and Edit Key Map remain disabled like the control bar.
- SC-618 · `1e6a866c3` · `mixerAutomationMenus` · +46/−10 (product +29/−10, tests +17/−0). Pan and Send open in separate lanes. One Undo also removes a newly prepared silent send.
- SC-652 · `8e714c09e` · `pluginConfigureTouches` · +122/−36 (product +80/−25, tests +42/−11). OK removes the control, arrangement and clip envelopes, macro mappings and controller bindings. A second read-only connection verifies deletion. Undo and Redo restore and remove the same data.

For win: `codex/sc-auto-menus` is ready at `8e714c09e`, based on `codex/device-cards` merge `7c85e4db9`. Each row failed first. GCC 14 with warnings as errors passed 9,682 UI shell checks and 2,313 checks in seven related suites. The merge alone passed 15 device and UI suites with 11,574 checks. Both [cards](https://github.com/arieladi/Adi/actions/runs/49493766992) and [menus](https://github.com/arieladi/Adi/actions/runs/49496178149) passed the UI workflow on Windows (MSVC /W4 /WX), macOS and Linux.

### For win

- SC-596 · `aadf45a37` · `clipControllerEnvelope`, `clipInterchange`, `wire` · +112/−47 (product +59/−41, tests +53/−6). Channel Pressure uses the existing aftertouch stream. The tests draw and move a breakpoint, check host mapping and round-trip a one-byte pressure event through a MIDI file.
- SC-598 · `ce4442fe7` · `cropMidiEnvelopes` · +130/−5 (product +72/−5, tests +58/−0). Crop Clip keeps the pitch ramp and held CC values at the cuts, sets the source start and undoes the note, markers and streams together.

For win: `codex/sc-midi-envelopes` is ready at `ce4442fe7`, based on main `eb316151f`. Both rows failed first. Local Linux with warnings as errors passed 21/21 suites, including 7,844 UI shell checks, with synthetic MIDI and no ALSA device. [UI](https://github.com/arieladi/Adi/actions/runs/49547280294) passed 4/4 jobs and [CI](https://github.com/arieladi/Adi/actions/runs/49547287979) passed 25/25, including Windows MSVC /W4 /WX.

## Codex Pro builder · 15 December 2026

Counts include tests. Each line is counted once in the batch, with the shared pixel painter and mask under SC-557.

| Row | Test | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| SC-554 (dot only) | `automationArm` | 20 | +13/−8 | The plug-in knob carries its mark below the label. |
| SC-557 | `automationMarkAt`, `automationArm`, `automationDeviceActivator` | 40 | +34/−0 | The twelve red pixels disappear on override and the control shows through a grey rim. |
| SC-558 | `deviceAutomationMarks` | 20 | +31/−8 | Shared and built-in knobs touch the mark at 10:30. |
| SC-656 | `deviceAutomationMarks`, `automationDeviceActivator`, `mixerShowsAutomation` | 46 | +49/−0 | Switches, choosers, fields, choice buttons, Device Activator and sends share the mark. |
| SC-663 | `mixerShowsAutomation` | 55 | +43/−15 | Track Activator, pan and volume in both layouts. The Session mark follows the triangle through override and re-enable. |

For win: `codex/sc-auto-mark` is ready at `cd66cba7b` from `codex/device-cards` `7c85e4db9` · 181 additions planned, +170/−31 final. Each row failed first. GCC 14 with warnings as errors passed 9,706 shell checks, 1,573 checks across 15 related suites and six validators. The first Windows run caught SC-558 reading the image while Direct2D was drawing. The test now closes the graphics context before checking the same pixels. [UI rerun](https://github.com/arieladi/Adi/actions/runs/49568246265) passed on Windows (MSVC /W4 /WX), macOS and Linux.

| SC-607 · ADR-0287 | Test | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| d1 · DSP and Pd | `channelSweep`, `routing`, `test_utility_pd.cpp::run` | 28 | +33/−8 | Left, Stereo, Right, Swap with Stereo at startup. The steps stay at 1/6, 1/2 and 5/6. |
| d2 · Card | `foldedBuiltinCardLook` | 22 | +24/−4 | Left and Right grey Width, Mid/Side, Mono, Bass Mono and the unused phase button in both orders. Readouts stay visible and the frequency stays available. |
| d3 · Playback and preset state | `utilityVersions`, `utilityReopen` | 115 | +93/−11 | New refs use v2. Blank and v1 refs keep the old order through playback. All four modes convert both ways. |
| d3 · Preset loading | `songFolderDevicePresets`, `deviceDefaultPresets` | 80 | +56/−0 | Song and library defaults, explicit parameters, reopen and Hot-Swap recall the same channel. |
| d4 and d6 · Essential marker | `insertionAndHistory`, `testReplayUnderDifferentAmbience`, `testOpenSafetyHardening` | 90 | +67/−3 | Registration writes one Utility marker. Undo removes it, Redo and replay restore it, deleting the last device keeps it. Unknown sibling keys still block playback. |
| d5 · Existing songs and templates | `songFolderDevicePresets`, `testOpenSafetyHardening`, `checkReopenedBuiltin` | 55 | +40/−1 | Later Utilities reuse the ref. A v1 song with a Channel lane and macro stays byte-identical on read-only and writable opens in rollback-journal mode. |

For win: `codex/sc-607` is ready at `2d23c9447` from main `1080c9d3c` · 390 additions planned, +313/−27 final. The new behaviour failed first. Legacy playback and unchanged-file tests guard existing behaviour. GCC 14 with warnings as errors, JUCE and Pd passed 16,387 checks across 31 suites, including 9,683 shell checks, plus six validators. [UI](https://github.com/arieladi/Adi/actions/runs/49563083101) passed on Windows (MSVC /W4 /WX), macOS and Linux with Pd off. Decision 7 stays with DF-E130.

### MIDI envelope review fixes · 15 December 2026

Counts include tests and exclude the merge of main. Each fault failed first.

| Fault and commit | Test | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| SC-598 · `eed7b8219` | `timelines` | 24 | +21/−1 | Pedal and pressure release at the unlooped End marker, with the same marker validation as notes. |
| SC-598 · `30eb94715` | `cropMidiEnvelopes` | 45 | +41/−3 | The last dot draws and selects without creating another point. Delete and both drag directions work. |
| SC-598 · `53a3f0672` | `cropMidiEnvelopes` | 22 | +27/−1 | A selection starting before bar two crops the unlooped clip from its own left edge. |
| SC-596 · `13ca36426` | `channelPressureCapture` | 55 | +53/−10 | Pressure alone goes through the held-controller check. Pressure and CC on one channel replay in order. A late pressure edit blocks commit. |

For win: `codex/sc-midi-envelopes` is ready for another review at `13ca36426`. Merged main `4b2b82a37` into `ce4442fe7` at `cafe7c2ff`, then pushed each fix separately. GCC 14 with warnings as errors passed 11/11 suites including 9,707 shell checks, plus six validators. Windows passed with MSVC /W4 /WX. [UI results for all three platforms](https://github.com/arieladi/Adi/actions/runs/49636813847).

### DF-E130 · ADR-0287 decision 7

| Piece and commit | Test | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| Existing v2 songs · `5b5fbbfd8` | `preMarkerPlayback` | 35 | +22/−2 | Passed before product edits. Unmarked songs reopen writable without gaining a marker. Auto Filter Morph still plays the 12 dB slope and Reverb Reflect still plays the 0 dB impulse. |
| Blank versions · `337905442` | `paramsAndState` | 45 | +14/−6 | Failed first. Blank Auto Filter and Reverb refs now play and save presets as v1, matching Utility. The song’s ref stays untouched. |
| Markers · `d41d0561f` | `parameterMarkers`, `reopenLanes`, `testOpenSafetyHardening` | 75 | +71/−13 | Failed first. Registration and its inverse maintain one essential marker per versioned built-in. Deleting the last device retains it. The reader recognises only declared names. |

For win: `codex/df-e130` is ready at `d41d0561f` from `codex/sc-607` `2d23c9447`. GCC 14 with warnings as errors and Pd enabled passed 14,328 checks in 20 suites including 9,683 shell checks, plus six validators. The Windows build passed with MSVC /W4 /WX. [UI results with Pd off](https://github.com/arieladi/Adi/actions/runs/49638519193).

### Basics register · 16 December 2026

[Register check](https://github.com/arieladi/Adi/blob/522c685bdf3b6607541296891843049b312683f6/adi_daw/docs/review/sc-register-check-2026-12-16.md) against main `a4ad5c28e` covered 454 rows. **285 on main**, **55 partly on main**, **95 not on main** (20 with work on an unmerged branch, 75 with no branch found), **19 cannot tell without running the program**. The separate register commit changes 340 State cells. Reversing those cells reproduces the original file byte for byte.

For win: `codex/sc-register-check` is ready at `522c685bd`.

### Arrangement editing · 16 December 2026

| Item | Test that failed first | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| SC-185, SC-176 · `9e0b2f6e4`, `03a114340` | `clipViewClipTime`, `timeCommands` | 95 | +90/−7 | Five checks failed first. Ctrl+Shift+J, Edit and the popup crop notes on one MIDI clip by its markers, loop or an intersecting time selection. DF-E38(b) still needs a Live reading for Arrangement geometry. No audio crop, span change, rebasing or selection across loop passes. The MSVC C4456 fix renames a test local. |
| SC-566, SC-570, SC-580 · `dbcd1376e` | `audioDrop`, `footRows` | 90 | +90/−29 | Four checks failed first. Select All spans every track and rounds the clip and automation bounds out to the grid. With no content or one breakpoint it extends the marker and preserves the status message. |
| SC-178 · `e703035af` | `audioDrop` (temporary audio join checks) | 50 (note) | +50/−0 (note) | Both joins failed. [Stopped at Bounce](https://github.com/arieladi/Adi/blob/e703035af77bdaa87a35e063c7a15b6e1d59294d/adi_daw/docs/review/sc-178-audio-consolidate.md). Its pre-fader tap includes effects. Missing are a PreFx job source, gain compensation, Warp inheritance and a single Consolidate edit across the selected range and tracks. No renderer or product change for this item. |

For win: `codex/edit-leftovers` is ready for review at `e703035af` from `ec8d76e83`. SC-178 is blocked as detailed above. GCC 14 with warnings as errors and Pd enabled passed 8/8 suites including 9,741 shell checks. [Windows MSVC /W4 /WX, macOS and Linux UI checks](https://github.com/arieladi/Adi/actions/runs/49764016646) passed at `03a114340`. The head adds only the SC-178 note.

### Consolidate and Bounce · 16 December 2026

Counts include tests and compare each item with its starting point. The dry render count includes the follow-up for projects without Main.

| Item | Tests | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| ADR-0223 d1–3 · `20f6725b7`, `d9b075711` | `dryConsolidation`, `dryTracks` | 350 | +410/−9 | Nine checks failed against the wet path. The dry render preserves gaps, fades, gain, pitch and Warp inside the selection. Clip gain compensates for peak normalization. Undo can reuse a verified WAV. A changed source blocks commit. The shell fixture exposed a routing dependency, so the dry fingerprint skips the mixer graph. |
| SC-178 · `e05989837` | `audioDrop`, `trackRenderLifecycle` | 170 | +122/−17 | Both joins from the earlier reproduction failed first. Ctrl+J and Edit > Consolidate join picked audio or a time selection in one Undo. The document runs the job on its render worker. |
| SC-532, SC-579 · `ada64d116`, `e1d8f02a6` | `selectionBounce`, `trackRenderMenu`, `trackRenderLifecycle`, shell Edit menu and key checks | 440 | +369/−26 | Four checks failed first. The shortcut follow-up adds the two bindings to each PC reference. Ctrl+B creates a track below each source. Separate clips share one wet file per track and gaps stay empty. Only the covered source pieces switch off. A MIDI track without an instrument stops the batch. Edit has Bounce and Freeze/Unfreeze (Ctrl+Alt+Shift+F). Paste Bounced Audio stays open because ADR-0223 requires retaining source references on the clipboard and rendering at paste time. |

For win: `codex/consolidate-audio` is ready for review at `e1d8f02a6` from `codex/edit-leftovers` `e703035af`. GCC 14 with warnings as errors and Pd enabled passed 11,880 checks in eight suites, including 9,749 UI shell checks. [Windows MSVC /W4 /WX, macOS and Linux UI jobs](https://github.com/arieladi/Adi/actions/runs/49791027730) passed on the final head.

### Export formats and starting songs · 16 December 2026

| Item | Tests | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| SC-398 · `baddb4e0b` | `flacExports`, `cbrMp3Delivery`, `encodedExportCancellation`, `exportPage`, `exportAdvanced` | 1050 | +744/−40 | Both choices initially refused export. Adapted `d54c75a8d` and `46d8c7128` to the current queue. FLAC decodes to the exact 16- and 24-bit PCM codes. MP3 verifies length, channels and rate at 320 kbps CBR. The page offers 44.1 and 48 kHz for MP3 because playback rejected 32 kHz. Both use the existing stop, progress, cancellation and publication path. |
| SC-161 · `9002cd0f3`, `20193709f` | `projectTemplates`, `defaultProjectTemplate`, `browserProjectAndMidiFiles`, `settingsAvailabilityAndTestTone`, shell File menu and arrow keys | 600 | +227/−43 | The Windows follow-up compares startup files by identity after a path comparison failed. The copy lacked the template flag. Adapted `ca5cd3570` to the current save worker and #856. File saves named templates and Default Set.adi in User Library/Templates. Default sets files.startTemplate after publication. Browser opens a fresh Untitled with its own identity, media paths and Undo origin. Startup respects explicit opens and recovery first, then the configured template, last project or blank Untitled. [Live 12 manual §5.4.5](https://www.ableton.com/en/live-manual/12/managing-files-and-sets/#template-sets). |

For win: `codex/export-formats` is ready for review at `20193709f` from `a778a8a9b`. GCC 14 with warnings as errors and Pd enabled passed all 12 local suites including 9,750 UI shell checks. The [export commit](https://github.com/arieladi/Adi/actions/runs/49807761256) and [branch head](https://github.com/arieladi/Adi/actions/runs/49821159734) passed Windows MSVC /W4 /WX, macOS and Linux UI builds and tests, including the four Windows Export probes.

### SC-628 · 16 December 2026 · ADR-0288

I ran `testLegacyTrackOutputs` on unmodified `a778a8a9b` before changing the product. A 1.24 song with default, explicit bus and legacy hardware routes reopened both read-only and writable. Its two routing rows stayed intact and Main played the exact original 0.375 sample in both runs. The same test passes on this branch.

| Decision | Tests | Planned additions | Final +/− | Result |
|---|---|---:|---:|---|
| 1 · Missing and split pairs | `trackExternalOutput`, `routingChooserMenus`, `deviceOutputGrantPublication` | 175 | +130/−8 | A split or missing pair stays silent, grey and ticked with a blue meter. Restoring it needs no song edit. Output Config warns only for a previously active route it disables. |
| 2 · Sends | `testTrackOutputModes`, `testTrackAudioOutputModes` | 25 | +13/−15 | Suppress the direct destination and keep sends at full level, sidechains and MIDI intact. |
| 3 · Export | `externalOutputExport` | 50 | +25/−1 | The old plan lost the return. Main now renders only the return, the stem renders the dry source in the fixture, and legacy enabled audio to hw_out still blocks offline rendering. |
| 4 · Configure... | `routingChooserMenus`, `externalAudioInputMenus`, `sendKnobs` | 35 | +16/−13 | Audio To and Audio From share `openAudioSettings`. No routing edit. |
| 5 · Grouping | `routingChooserMenus` | 45 | +14/−0 | Group and Undo preserve Ext. Out and Sends Only. Default Main follows the new group. The existing parent edit already does this. The mono sum belongs to SC-615. |
| 6 · First pair and channel chooser | `routingChooserMenus` (`audioToAsLive`) | 95 | +129/−24 | First enabled stereo pair per d6, including 4/5. Both mixer layouts let the user change it. A stale menu cannot select a pair that disappeared. |
| 7 · Pending 1.31 | `testLegacyTrackOutputs`, `outputModeFollowsTrackLifecycle`, `validate_schema.py` | 155 | +121/−33 | Optional track_outputs owns output_ref exactly for ext_out. Duplicate, delete, reopen and Undo preserve it. Audio No Output leaves. MIDI No Output stays. |
| 8 · Essential marker | `testOpenSafetyHardening`, `audioInputFollowsReceiverLifecycle` | 55 | +29/−6 | The staged reader accepts audio_io and opens the retired audio_routes key read-only. The older playback check names the required 1.31 reader. |
| 9 · Mono grammar | `outputModeFollowsTrackLifecycle`, `validate_schema.py` | 55 | +35/−11 | The file admits positive mono and stereo channel numbers. New mono edits are refused until SC-615. |
| 10 · Physical playback | `trackExternalOutput` | 185 | +126/−9 | Float and double checks cover both directions of delay compensation, a shared Main pair, sparse packing, mute, solo, independent Cue and zero callback allocations. |

Counts include tests and documentation. Shared lines count once under the decision that uses them, totalling +638/−120. Commits in order are `b34ee2a3f`, `2cb064305`, `7baebb36f`, `3f10c9f28`, `bcc31bc4f` and `8f3cd2617`.

**Switch.** Live schema stays 1.24. Without `track_outputs`, Audio To hides Ext. Out, its channel chooser and Sends Only, and the op cannot write those routes. Their warning, unavailable meter colour and hardware feed have no route to act on. Configure... works now. The one switch is the normal 1.31 schema promotion after the preceding minors land. Promote `docs/format/pending/track-routing-1.31.sql` into the live schema and advance `kSchemaMinor` to 31 in that step. The migration and marker insertion are already gated by `kTrackRoutingSchemaUserVersion`. No separate UI or engine flag is needed. Mono output remains deferred to SC-615.

For win: `codex/sc-628` is ready for review at `8f3cd2617` from `a778a8a9b`. Schema validation and all 26 local suites passed with GCC 14, Pd enabled and warnings as errors, including 9,820 UI shell checks. The [Linux and macOS jobs](https://github.com/arieladi/Adi/actions/runs/49851554500) passed. The [Windows retry](https://github.com/arieladi/Adi/actions/runs/49851554500/job/153636944044) on the project's own Windows runner stopped before compilation at Fetch pinned sources with `bash: command not found`. MSVC remains unverified. The extra GCC shadow check found no new warnings. Playback tests use synthetic device buffers.

### Second look · 16 December 2026

All four findings failed first. Local runs used GCC 14 with Pd, JUCE, warnings as errors and sign conversion checks.

- DF-E132 · `finalizingProgress`, `frozenDuringGesture` · Freeze now reports progress and checks Stop every 64 KiB while hashing. It reuses the private WAV digest during import. The 30 s stall guard and 300 s cap stayed in place. All 74 metronome checks passed in 114.4 s sharing one CPU with three busy workers.
- SC-566 / SC-570 · `selectAllVisibleTracks` · Hidden Reference and out-of-view tracks no longer extend the selection through their clips or automation. Their material survives Delete in both the project and Group views.
- SC-178 · `dryTempoRegions` · `4d0836b33` keys dry renders by start tick when the tempo map changes. At 240 BPM the last half of the 2 s render is silent after a 120 BPM render of the same warped clip.
- SC-532 · `frozenWetCopy`, `groupSelectionBounce`, `trackRenderMenu` · A frozen selection mutes the whole source track even for a partial cut, leaving frozen clips intact. A Group lane time selection produces one post-mixer clip and mutes the covered child material. The Group title alone stays greyed per the SC-532 reading and [Live 12 §21.2](https://www.ableton.com/en/live-manual/12/bounce-to-audio/#bouncing-group-tracks).

For win: `codex/chance-failures` is ready for a second look at `9b0404d0c`. Eight local suites passed, including 9,730 UI shell checks. [UI workflow](https://github.com/arieladi/Adi/actions/runs/49877621897) · [macOS Freeze and metronome](https://github.com/arieladi/Adi/actions/runs/49881782735)

For win: `codex/edit-leftovers` is ready for a second look at `f7ec4bc12`. Six local suites passed, including 9,752 UI shell checks. [UI workflow](https://github.com/arieladi/Adi/actions/runs/49879925029)

For win: `codex/consolidate-audio` is ready for a second look at `a3fd405a3` after bringing in `f7ec4bc12` at `79980bf63`. Four local suites passed, including 9,762 UI shell checks. [UI workflow](https://github.com/arieladi/Adi/actions/runs/49881941211)

## Arrangement automation lanes · Codex Pro builder 2 · 15 December 2026

| Fault | Test that failed first | Product additions planned | Product final | Tests final | Result |
|---|---|---:|---:|---:|---|
| SC-550 · `11cbb8db2` | `automationFreehandCurve` | 45 | +53/−37 | +27/−4 | A sweep keeps one bend. An arch keeps its peak. A wave plays within 4% of lane height at every drawn point. |
| SC-552 · `bea51f1cd` | `automationShiftStretch`, `rangeTransforms` | 4 | +5/−1 | +17/−2 | Shift-stretch leaves one editable endpoint. Two pushes keep both sides of a real step. |
| SC-547 · `b906dd14a` | `returnInGroup` | 10 | +12/−15 | +10/−0 | A-Reverb and B-Delay keep their mixer names and order everywhere. DA-Return follows them inside Drums. |

For win: `codex/sc-auto-lanes-fixes` is ready for a second look at `b906dd14a` on `claude/sc-auto-lanes` `5d1477efb` with main `1080c9d3c` merged in. Windows MSVC /W4 /WX, JUCE on and Pd off, passed 2,435 checks in all 12 automation suites, 9,561 UI shell checks and 15 automation-demand checks. Explicit MSVC shadowing checks and all six validators passed.

### For win

- Fault 1 · SC-555 · `59e5b4bdf` · `nativeActivatorReset` · +57/−1 (product +1/−1, tests +56/−0). Reset enables the same automated native function. Only switching it off removes it.
- Fault 3 · SC-555 and SC-618 · `b260007dc` · `returnInGroup` · +32/−8 (product +9/−8, tests +23/−0). The parameter name shared with Copy Parameter Name, the chooser and a new send lane all use the knob’s Group Return letter, including Send DA.
- Fault 2 · SC-555 · `d079fb835` and `9ac635344` · `mixerAutomationReset` · +136/−24 (product +63/−24, tests +73/−0). Reset overrides Volume, Pan, Send and Track Activator without a history entry at the saved default. A changed saved fader resets in one undoable edit.

For win: `codex/sc-auto-menus` is ready for a second look at `9ac635344`. The main merge `ee9b16289` kept the exact tree of `8e714c09e`. Each fault failed first. Linux with warnings as errors passed 9,697 UI shell checks and 2,005 checks in six related suites. [Step 7 UI](https://github.com/arieladi/Adi/actions/runs/49585801445) passed all four jobs including Windows MSVC /W4 /WX. The last commit allows fused rounding in two JUCE dB display comparisons on macOS. Ubuntu’s separate save check passed on the third run of that head, with no code change.

## SC-674 · Startup recovery · Codex Pro builder 2 · 15 December 2026

| Step | Test that failed first | Product additions planned | Product final | Tests final | Result |
|---|---|---:|---:|---:|---|
| Settings and shared marker | `interruptedStartup` (settings) | 55 | +98/−8 | +37/−0 | SC-320’s marker starts before the settings read. The log records that start once the opt-in is known. Started and clean cancellation clear the warning. |
| Audio driver and device | `interruptedStartup` (audio) | 15 | +27/−4 | +6/−1 | The marker follows the requested driver and devices through fallback attempts. `firstRunAudioInput` checks the fallback output. |
| MIDI ports | `interruptedStartup` (midi) | 25 | +21/−7 | +6/−1 | The port is named before connection. `routingChooserMenus` checks the timing. |
| Plug-in scan | `interruptedStartup` (scan) | 25 | +24/−0 | +4/−0 | The initial scan keeps one begin and end across MIDI setup and records the latest reported candidate. |
| Song | `interruptedStartup` (song) | 20 | +10/−0 | +4/−0 | An interrupted song open names the file and suggests a backup without holding off plug-ins. |
| Plug-in in the song | `interruptedStartup` (plugin) | 25 | +25/−15 | +16/−0 | A plug-in interruption keeps SC-320’s held-off open, including after a different song opens first. |

For win: `codex/sc-674` is ready at `58b445a6c` from main `4b2b82a37`. All six cases failed first. Windows MSVC /W4 /WX with explicit shadowing checks, JUCE on and Pd off. Passed 9,534 UI shell checks, 1,429 document checks, four export probes and six validators. `commitKeepsClipSounding` reported a gap during a fader drag on two document runs. The final rerun passed unchanged. The same failure reproduced once in 25 isolated runs of that test from `4b2b82a37`. Isolated ADI launches verified a failed open, a forced stop during song loading, one warning on restart, a clean restart and diagnostic opt-out.

## Chance failures · Codex Pro builder 2 · 16 December 2026

| Check | Test | At fault | Additions planned | Final | Cause and verification |
|---|---|---|---:|---:|---|
| DF-E134 · `6e3ea0442` | `commitKeepsClipSounding` | Test | 4 | +4/−0 | The bursts consumed 19,680 frames against 16,384 buffered. Pausing the reader gave the same 3,296 missing samples with and without a drag. Priming only the playing reader before the edit cleared all eight repeated drags. Every post-edit block still runs immediately. |
| DF-E135 · `28dd57d53` | `test_block_sized_round_trips_without_a_shared_clock` | Test | 5 | +5/−3 | A 320 ms echo pause reproduced 29/32 three times at the tool’s 100 ms cutoff. A one-second receive timeout in the fixture kept all 32 replies and all 32 deadline misses through a 450 ms pause. Silent-peer timeout stays 10 ms. |
| DF-E133 · `d45273c38` | `adi_ui_save_copy_tests` | Test | 10 | +13/−3 | A blank first frame let the project redraw count as the chooser. With the project painted, the open chooser changed only 233 pixels against a 240-pixel cutoff. Sampling the painted chooser area within the original deadline passed five cold and three delayed captures and failed as expected without the shortcut. |
| DF-E132 · `7f0ebbbb1` | `adi_metronome_clicks_tests` · `frozenDuringGesture` | Test | 6 | +8/−5 | Under CPU contention, hashing both freeze taps and preparing the media import showed no progress for 41.1 s. The worker completed after the 30 s stall check fired. Freezing only the four bars played without the unused tail cut that phase to 19.7–20.6 s. All 74 Linux checks passed under the same load with the same timeouts and click assertions. |

For win: `codex/chance-failures` is ready at `7f0ebbbb1` from `a4ad5c28e`. All four changes are tests only. Windows MSVC /W4 /WX with explicit shadowing checks passed 1,450 document checks, 9,573 UI shell checks, four latency tests and 74 metronome checks. Linux Clang Debug with warnings as errors passed both save probes ten times each under Xvfb and the metronome suite under load. Six validators passed. The macOS failure signature reproduced on Linux. Neither #910 nor #912 changed the freeze finalization path. No Mac was available.

## Names and colours · Codex Pro builder 2 · 16 December 2026

| Item and commit | Tests | Planned product lines | Final product +/− | Tests +/− | Result |
|---|---|---:|---:|---:|---|
| SC-523 and SC-528 · `79c5975f1` | `mixerDragLive`, `automationMode`, `automationBreakpointDrags`, `cutKnots`, `groupTracks`, `adi_acceptance_wts01` | 13 | +14/−13 | +30/−26 | The old labels failed first. Volume, drawing, adding and moving breakpoints, tempo and numerator now match Live. The remaining measured labels already matched. |
| SC-612 · `d2b7ba877` | `returnNamesOnOpen`, `insertReturnTrackStandsBeforeMain` | 45 | +53/−38 | +37/−0 | Reopening A Reverb and B Delay preserved both names before any changes. Delete, move and rename then failed separately. The snapshot, mixer and insertion now share the lettering rule. |
| SC-662 · `4d7a58f8a` | `newSongColours`, `trackColoursStay` | 80 | +94/−26 | +107/−16 | The fixed opening colours failed first. All 136 draws match the reading. Sources advance together, returns go backwards, groups copy the first member and Undo rewinds creation. Older songs keep their colours and start new insertions at their existing counts in sequence 0. The reference images are unchanged. |

For win: `codex/names-and-colours` is ready at `4d7a58f8a` from `ec8d76e83`. Windows MSVC /W4 /WX with explicit shadow checks passed. All 11 CTest suites passed, including 9,577 UI shell checks and 665 seam checks. The seam suite passed four more times. WTS01 passed with Pure Data enabled and all six validators passed.

## Plug-in MIDI output and MIDI meters · Codex Pro builder 2 · 16 December 2026

| Item and commit | Tests | Planned product lines | Final product +/− | Tests +/− | Result |
|---|---|---:|---:|---:|---|
| SC-316 · `f7135d849` | `hostedNoteOutput` (VST3 and CLAP), `monitoredNoteEffect` | 200 | +179/−28 | +181/−2 | Both fixtures first failed to deliver the generated note at sample 39 and its releases. Main-port note output now replaces input in blocks with generated notes. Silent blocks pass input through. Checked delayed onsets, bypass in both directions, removal and stop. |
| SC-645 · `58c4f4e05` | `armedMidiMeter`, `midiNoteMeter` | 100 | +83/−28 | +90/−16 | The armed track first missed the note. Live input and playback now share the velocity meter. Checked both layouts, all nine heights, 125 ms fall and 450 ms yellow dot. Stop cleanup no longer flashes yellow. The reading did not distinguish a fixed second from note duration. Kept ADI’s held-note rule with a short flash for brief notes. |

For win: `codex/plugin-midi-out` is ready at `58c4f4e05` from `ec8d76e83`. Windows MSVC /W4 /WX with explicit shadow checks passed. All 13 CTest suites passed, including 9,605 UI shell checks. All six validators passed.

## Crossfade joins and Session automation · Codex Pro builder 2 · 16 December 2026

| Item and commit | Tests | Planned product lines | Final product +/− | Tests +/− | Result |
|---|---|---:|---:|---:|---|
| SC-196 · `28713adab` | `existingFadeJoin`, `steadyToneJoin`, `clipFades` | 160 | +175/−37 | +98/−1 | Reopening two old edge fades first matched every sample. A split 440 Hz tone then failed at Create Crossfade. Explicit joins now uncover source audio in one Undo step. Equal Gain kept the 480-sample join within 0.22% of peak. Both drag directions and a source-limited Equal Power edit passed. Without a time selection, a new touching join uses 4 ms. |
| SC-543 · `3169b8041` | `performanceEnvelopes` | 100 | +92/−21 | +78/−0 | The engine first refused the performed clip envelope. Capture now splices the performed passes into track automation, keeping the original slot intact. Checked source phase, a curved loop in nanoseconds, repeated audio launches, outside automation and one Undo and Redo after reopening. No window changes for capture. |

For win: `codex/crossfade-join` is ready at `3169b8041` from `ef7333c86`. I merged `origin/codex/sc-midi-envelopes` at `13ca36426` in `5bf170fcd` before SC-543. Land this branch after that one. Windows MSVC /W4 /WX and explicit shadow checks passed, along with all 27 CTest suites including 9,603 UI shell checks and all six validators.

## Track load and late buffers · Codex Pro builder 2 · 16 December 2026

| Item and commit | Tests | Planned product lines | Final product +/− | Tests +/− | Result |
|---|---|---:|---:|---:|---|
| DEV-24 · `cb00f56ac` | `trackProcessingTiming`, `--timing-cost` | 240 | +203/−17 | +159/−1 | Ported the timing work and tests from `a16019c01` onto the current latency plan. Checked slices, workers, device IDs and callback allocation, frees and file I/O. Release on Windows, 64 stereo frames at 48 kHz, 16 tracks, 32 devices and Main. Median of three runs of 51 alternating pairs of 256 blocks each, timing on minus off, was 3.557 µs under load (0.267% of 1,333 µs) and 2.191 µs with less contention (0.164%). |
| SC-266 · `cea5eb2bc` | `sendKnobs`, `adi_ui_window_state_tests` | 100 | +93/−10 | +42/−8 | Performance Impact starts off in View → Mixer Controls. Checked the six rectangles by pixel, including nine busy callbacks followed by a quiet one. MX-28 leaves Live's thresholds open. ADI rounds each track's share of total measured work to sixths, smoothing deadline use at UI rate with the CPU meter's 0.2 weight. The three generated key maps include the usual space after an unbound command. |
| SC-676 · `575a2bc44` | `lateBlockCauses`, `trackProcessingTiming`, `seeksAndStalls`, `controlBarFeedback` | 200 | +170/−12 | +106/−1 | Kept eight late callbacks, newest first. Checked a real disk stall, driver loss, a graph swap, independent track and device peaks, concurrent reads, wrap and reset. A graph change is named only when its measured handover outweighs the busiest track and covers the overrun. Only the existing CPU overload tooltip changes. |

For win: `codex/track-load` is ready at `575a2bc44` from `a778a8a9b`. Windows MSVC /W4 /WX with explicit shadow checks, 13 CTest suites including 9,582 UI shell checks and six validators passed. One earlier graph worker stress run logged `requests=0` under contention. The render finished before the owner issued a single retap. It passed unchanged before that run, on three repeats and in the final suite.
## SC-294 · Native MIDI effects · Codex Pro builder 2 · 16 December 2026

Ported c130f0e70 onto the SC-316 event path. Line counts are planned product additions and final Git additions/deletions, with tests separate. Pitch includes the shared factory, note ownership and build wiring. Each device failed to load in its test before registration. Each also runs `lifetime` and `reopen` for in-block timing, bypass, removal, stop, wrap, state and parameter Undo/Redo through a saved project.

| Device or path | Test | Planned | Product | Tests |
| --- | --- | ---: | ---: | ---: |
| Pitch | `pitch` | 360 | +364/−11 | +203/−4 |
| Scale | `scaleMap` | 30 | +27/−1 | +15 |
| Random | `randomReplay` | 55 | +53/−2 | +31 |
| Velocity | `velocityRange` | 35 | +31/−2 | +18 |
| Chord and shared scheduler | `chordVoices` | 100 | +83/−7 | +61 |
| Note Length | `noteLength` | 80 | +78/−1 | +36 |
| Note Echo | `echoRepeats` | 80 | +72/−6 | +36 |
| Arpeggiator | `arpClock` | 175 | +164/−4 | +72 |
| CC Control | `ccControl` | 60 | +55/−1 | +24 |
| MIDI Monitor | `monitorFreeze` | 45 | +45/−3 | +17 |
| MPE Control | `mpeControl` | 100 | +96/−1 | +26 |
| Full downstream input | `fullInstrument` | 15 | +11/−2 | +18/−3 |
| Bypassed second effect | `chainBypass` | 10 | +4/−6 | +34 |
| Browser, drop and plain controls | `browserRoster`, `browserDevices`, `dropDeviceOnNewTrack`, `adi_browser_catalogue_tests`, `pitch` | 50 | +29/−8 | +49/−4 |

For ruling — SC-294 points to DEV-19. DEV-18 covers event ownership. DEV-19 parks the old branch’s Microtuner. The old branch lacks Envelope MIDI and includes Expression Control and Shaper. All three modulators wait for DEV-07 in PLAN. I left them out along with the old private mapping route. Groove stays with the groove pool.

Uses the standard parameter panel. The Pd-only Auto Filter lane check now runs only when Pd is built. MIDI Monitor publishes the latest values with Freeze. Arpeggiator follows LIVE-REFERENCE’s 18 styles, grid and Hold reading. No side-by-side Live or hardware run. MSVC /W4 /WX, explicit /we4456–4459, ADI application and 19 suites passed with Pd off, including 9,609 UI shell checks. Pd on passed the Browser catalogue, MIDI effects (473), built-ins (448) and document (1,608) suites. All six validators passed.

For win: `codex/sc-294` at `0181cf851` is ready for review from `a778a8a9b`. I merged `origin/codex/plugin-midi-out` at `58c4f4e05` in `af8cb867` before the first device. Land this after it.


## Pre-landing fixes · Codex Pro builder 2 · 16 December 2026

- SC-316 (a) — `testDelayedNoteEffect` and `hostedNoteOutput` caught a raw C left sounding and a filtered key reaching the instrument. An active note port now owns the notes even during a silent block.
- SC-316 (b) — `hostedNoteOutput` and `testDelayedNoteEffect` reproduced dropped pedal, wheel, pitch and pressure data and an early acknowledgement. Only the instrument or output acknowledges delivery, after latency compensation.
- SC-645 (c) — `midiNoteMeter` in `test_ui_shell.cpp` failed GCC sign conversion. The column index now uses the vector’s size type.

For win: `codex/plugin-midi-out` is ready at `3d97e4ffd`. Six suites passed, including 9,605 UI shell checks.

- SC-294 (a) — `nativeRouting` found no raw release leak on any of the eleven native effects. No extra silent-block fix.
- SC-294 (b) — `nativeRouting` caught duplicate messages on all eleven after the merge. Native processors already emit controllers and expression, so only hosted processors need the input messages forwarded.

For win: `codex/sc-294` is ready at `9c3b98acc`. Merged `codex/plugin-midi-out` at `3d97e4ffd` in `443885704`. Land after it. Seven suites passed, including 506 native checks and 9,609 UI shell checks.

- SC-196 (1) — `fadeAcrossEdge` checks clamping with and without a neighbour and prevents zero handles opening joins.
- SC-196 (2) — `threeClipJoin` checks the full 480-frame second overlap and rendered level with and without head audio on clip C. The existing 0.22% bound allows a single ramp step.
- SC-543 (3) — `tempoEnvelope` checks nanosecond lane points through both a doubling and a halving of the performed tempo.
- SC-196 (4) — `existingFadeJoin` and `steadyToneJoin` failed GCC sign conversion. Both use unsigned sample indexes.

For win: `codex/crossfade-join` is ready at `60c13c4db`. Land after `codex/sc-midi-envelopes`, which is unchanged. Six suites passed, including 9,603 UI shell checks.

Windows builds and suites used MSVC /W4 /WX with explicit /we4456–4459 checks on the edits. Ubuntu GCC 15 compiled the changed translation units with -Wsign-conversion -Werror. No side-by-side Live session. No PR or main merge.

## SC-676 placement question · Codex Pro builder 2 · 16 December 2026

SC-676 at both `575a2bc44` and `ae9ea0821` names the causes and the short history. It describes the existing CPU meter and warning without assigning a display location to the explanation or history. The review suggests the CPU meter’s Info View text. SC-669 keeps the warning light off by default.

Where should ADI show the latest cause and the recent late blocks? Should the CPU meter’s Info View show the latest cause even with the warning off, and should it also show the other seven entries?

Proposed test `lateBlockInfo` in `adi_ui_shell_tests`. Stopped before writing a test or changing code pending placement.

For win: `codex/track-load` remains at `575a2bc44`. SC-676 is open pending the display location.
## SC-676 CPU meter Info View · Codex Pro builder 2 · 16 December 2026

- `lateBlockInfo` in `adi_ui_shell_tests` reproduced four failures at `575a2bc44`. The CPU meter now refreshes Info View under a stationary pointer with warnings off or on. The latest cause survives normal ticks until the history resets, then the original description returns. SC-669 controls only the light.

Windows MSVC /W4 /WX and explicit shadowing checks passed. The focused run passed 807 checks. The full UI shell (9,591), clip playback (733), transport generation (66) and UI window state (223) suites passed. GCC 15 compiled the affected translation units with `-Werror -Wsign-conversion`.

Deferred for win: ADR-0125 R-24’s future performance panel should show the seven older late blocks. All eight remain readable newest first through `LiveMidiProcessor::lateBlocks()`.

For win: `codex/track-load` is ready for a second look at `75f69569a`.

## SC-662 · Replay the new song’s track colours · 16 December 2026

New drew a random cycle and start for Main and the four source tracks before the first op, so replay drew different colours and changed the project digest.

`testNewProjectColourReplay` in `adi_store_tests` failed before the fix, as did the unchanged separated-stems check. New still draws once and creates no undo step. The first logged op carries `_rootTrackColourSeed`. Replay restores the draw and all five colours before building the first inverse. Older logs without a draw cannot recover it.

All five requested suites passed. Both changed files passed MSVC /W4 /WX with explicit /we4456 through /we4459 and GCC 15 -Wsign-conversion -Werror. The full Windows run passed 404 tests and skipped the FFmpeg comparison, which then passed with ADI_REQUIRE_ORACLES=1. For /WX, three unrelated test files needed build-only local variable renames for existing C4456 warnings (EQ Eight, Hybrid Reverb and Shifter). Those files are unchanged on the branch.

For win: `codex/names-and-colours` is at `8998bbc9426cb1a1bd99d98d66396004491af8a3` (test `b0b01479`, then fix `8998bbc94`). PR #920 uses `land/names-and-colours-16-December-2026` and still needs the two commits.

## SC-532 · Frozen selection and nested Group bounces · 17 December 2026

- `frozenSelectionCoverage` — Bounce now refuses before rendering if muting a frozen track would silence any active clip or part of a clip outside the selection.
- `nestedFrozenGroupBounce` — Bounce of the outer Group now mutes the inner Group that owns the freeze, leaves its members intact and preserves playback through one Undo.

For win: `codex/consolidate-audio` is at `731d505818bf9c31915cc4644f314687e8075ec5` with `5f2137b54` merged. Both regressions failed before their fixes. All five suites passed with MSVC /W4 /WX, including UI shell. Group Return sends are unchanged.

## SC-161 · Harden Browser template scan · Gemini builder · 17 December 2026

Merged `origin/main` (`5f2137b54`) into `codex/export-formats` (`becea1b4`), then fixed the bare `SQLite::Database` template scan in `adi_daw/src/adi/ui/library_query.cpp`.

- Test: `templateScanValidation` in `adi_library_query_tests` (`adi_daw/tests/test_library_query.cpp`) — failed before the fix on view-backed `adi_meta`, untrusted views/triggers, and non-ADI SQLite files, and passes after the fix while still listing well-formed templates.
- Fix (`5da90bc7b`): moved `hasUntrustedViewsOrTriggers` into `adi::detail` (`schema_trigger.hpp`, `store.cpp`) and validated candidate template files in `library_query.cpp` with `detail::hardenProjectDatabase`, `PRAGMA query_only = ON`, `PRAGMA application_id == kApplicationId`, `PRAGMA user_version / 1000 > 0`, `!detail::hasUntrustedViewsOrTriggers`, and `PRAGMA main.table_list('adi_meta')` (`type == "table"`) before querying `main.adi_meta`. Nothing visible changed.
- Checks (GCC 13.3.0, `-DADI_WERROR=ON`, plus `-Wshadow -Werror` on all three edited `.cpp` files): `6/6` `validate_*.py` PASS; `adi_library_query_tests` PASS (`1.01 s`); `adi_browser_sample_query_tests` PASS; `adi_store_tests` PASS (`4.42 s`); `adi_project_files_tests` PASS (`17.39 s`); `adi_ui_document_tests` PASS (`87.58 s`); `adi_ui_shell_tests` PASS (`9,849 checks, 0 failures`, offscreen).

For win: `codex/export-formats` is ready for a second look at `5da90bc7b` (after merging `origin/main` `5f2137b54`).

## Automation merge and SC-294 review · Codex Pro builder 2 · 17 December 2026

- SC-547 / SC-618 / SC-555 — `returnInGroup` failed both Group Return title checks. The chooser keeps mixer order and DA-Return until the lane is created, then uses the knob’s current Send DA title. `automationFreehandCurve` also needed main’s Draw Envelope undo label after the merge.
- SC-294 — `midBlockWrap` caught the false off at 96,256 and missed wrap at frame 256. Native effects now retire crossing voices at the wrap and sustain the next pass until its actual release.
- SC-294 — `hostedNoteOutput` reproduced the stuck Pitch +5 note in CLAP and VST3. The bypassed host now owns the dry route and releases key 65 on re-enable.
- SC-294 — `liveScaleChange` failed on a C to D major edit. The refreshed playback clock supplies the scale to Pitch, Chord, Random and Arpeggiator without replacing the device.

MSVC /W4 /WX and explicit shadowing checks passed. Automation passed 15 suites including 9,715 UI shell checks. SC-417’s idle timing ratio was 3.28× on the first document run and 1.13× on an unchanged isolated rerun. SC-294 passed all eight suites including 516 native MIDI and 9,676 UI shell checks.

For win: `codex/sc-auto-lanes-fixes` is ready at `957a6af17` with `5f2137b54` merged.

For win: `codex/sc-294` is ready for a second look at `36c6d5d36` with `5f2137b54` merged before the three fixes.

## Consolidate audio · Command order · 17 December 2026

Merged `origin/main` (`a2654d758`) then `origin/codex/track-load` (`75f69569a`) into `codex/consolidate-audio`. Final order is `TogglePerformanceImpact` (29093), `FreezeTrack` (29094), `BounceToNewTrack` (29095), with `LastId = BounceToNewTrack`.

For win: `codex/consolidate-audio` is at `613897a9d9d21295fd3ff5e7aa02467df1935615`. All five suites passed, including UI shell.

## Intermittent checks · Codex Pro builder 2 · 17 December 2026

- `adi_ui_document_tests` · **Product** · During `saveAsKeepsTheTake` I paused the waveform worker after its empty-queue check. Close notified before it slept and hung in join. The stop-aware wait closed that gap (42/42 joins under the probe). Windows passed 10 consecutive full runs and Linux x86_64 passed once. The ARM64 log has no stack to confirm the exact stop.
- `adi_clip_candidate_ready_tests` · **Test** · A worker that had already read a null probe could fill the first Locate page before the hold. `stoppedDriverWaitsForDisk` now waits for an empty-request acknowledgement first. All four failures reproduced 5/5 before and passed 20/20 under the forced ordering. Windows passed 30 consecutive full runs, Linux 10 plus 10 with the test built with hardened libstdc++.
- `adi_app_control_tests` · **Test** · `testAppControl` started reading request 9’s reply while deliberately holding the owner turn that produces it. Reading after that turn passed the delayed Stop Agent case on Windows and Linux with the same 3 s limit. Windows passed 50 consecutive runs, Linux 10 plus 10 with the test built by GCC. The CI log does not identify which request timed out.

MSVC /W4 /WX and explicit shadowing checks passed. Linux Clang used warnings as errors. `adi_ui_shell_tests` passed once on Windows (9,725 checks). No timeouts increased or checks disabled.

For win: `codex/chance-failures-2` is ready at `021026ca6` from `a2654d758`. The waveform worker shutdown fix is the product change.

## SC-294 active hosted MIDI effects · Codex Pro builder 2 · 17 December 2026

- `hostedNoteOutput` / `activeHostRelease` — All note producers now retain incoming note identities so active CLAP and VST3 effects release key 77 on Locate, a block-aligned wrap, Pitch bypass or Pitch removal. All 12 cases failed before the fix and passed after it.

For win: `codex/sc-294` is ready for the full check at `f4d9a339c` with `96eae44d1` merged. MSVC /W4 /WX, explicit shadowing checks and all eight suites passed, including Session, UI shell and the three earlier regressions.

## Export formats · Command order · Gemini builder · 17 December 2026

Merged `origin/main` (`96eae44d1`) then `origin/codex/consolidate-audio` (`613897a9d`) into `codex/export-formats`; final command order is `TogglePerformanceImpact` (`29093`), `FreezeTrack` (`29094`), `BounceToNewTrack` (`29095`), `SaveDefaultSet` (`29096`), `SaveTemplate` (`29097`), with `LastId = SaveTemplate`.

For win: `codex/export-formats` is ready at `562507fb2edbe23e2bba176fdb50d63170470daf` (`562507fb2`). Built cleanly with `-DADI_WERROR=ON` (including `adi_app`); `6/6` validators and `10/10` suites passed (`adi_library_query_tests`, `adi_browser_sample_query_tests`, `adi_store_tests`, `adi_project_files_tests`, `adi_render_queue_tests`, `adi_track_bounce_tests`, `adi_material_commands_tests`, `adi_ui_window_state_tests`, `adi_ui_document_tests`, and `adi_ui_shell_tests` with `10,039` checks, `0` failures).

## Mixer basics · Codex Pro builder 2 · 17 December 2026

| Row | Test | Planned product additions (estimate) | Product final | Tests final | Result |
|---|---|---:|---:|---:|---|
| SC-621 | `sendKnobs` | 0 | 0 | 0 | Already on main. Solo with Solo in Place off greys the return without muting it. Explicit solo and clearing solo restore the light. |
| SC-635 | `returnFollowsDevice` | ~55 | +57/-2 | +27 | An automatic return title follows the first device on removal, insertion, move and Undo/Redo. A different user title stays. Saved songs have no flag distinguishing an identical typed name. |
| SC-623 | `sendKnobs` | ~20 | +23/-5 | +15 | Main has disabled Edit Info Text with its reason, three existing insert commands and colours. No new command IDs. |
| SC-648 | `mixerMeterNumbers` | ~25 | +22/-6 | +42 and mixer-view.png | Checked the painted numbers at the measured volume heights from 61 to 650 px. Between readings the last measured set stays. |
| SC-624 / SC-629 / SC-615 | `hardwareMainOut` | ~25 for the independent fix | +24/-0 | +14/-1 | The sole open channel of Main's pair gets (L + R) × 0.5 at both precisions. An unrelated output stays silent. Stopped before saved routing changes. |

The mono choices need a ruling. `docs/format/SPEC.md` defines `cue.controls.first` as an even stereo pair. `src/adi/cue_settings.cpp` enforces that for both `first` and `main_first`. To remember 1/2, 1 and 2 separately, the saved controls and the `cue.setOutput` and `mixer.setMainOutput` operations need a channel and a mono/stereo distinction, with existing values remaining stereo. No chooser or Ext. Out changes.

For win: `codex/mixer-basics` is ready at `1a0421081` with `origin/main` at `288290196` merged, excluding the pending mono routing decision. MSVC /W4 /WX and explicit /we4456 through /we4459 passed. All nine suites passed, including 9,843 UI shell checks.

## Small basics · Codex Work builder · 17 December 2026

| Row | Test | Planned additions (product / tests) | Final product | Final tests | Result |
|---|---|---:|---:|---:|---|
| SC-472 | `projectOpenStageLabels` (temporary offscreen probe) | 0 / 0 | 0 | 0 | Already on main at `288290196`. All three project-open labels rendered with three plain dots. No commit. |
| SC-164 | `projectFileDrop` in `audioDrop` and `colorCabTile` | ~20 / ~25 | +24/−6 | +27/−0 | 11 failures before `b7096ff8e`. Six drop locations now hand one .adi file to the existing Open callback. The separate JUCE peer probe passed 3/3. |
| SC-364 | `locators` | ~20 / ~15 | +24/−21 | +11/−2 and 9 PNGs | 15 failures before `46148b75d`. All 111 locator checks passed. Only the 28 pixels of the Next arrow changed in each reference. |

Linux GCC Debug with ADI_WERROR passed the app build, 9,858 offscreen shell checks and 33 appearance checks. All six validators and Clang syntax checks with CI flags passed. Extra -Wshadow checks flagged only unchanged lines on main (four GCC test locals and two Clang lambda captures). MSVC was unavailable here.

For win: `codex-work/small-basics` is ready at `46148b75d` from `288290196` for the MSVC /W4 /WX and shadowing check.

## Mixer basics, mono outputs · Codex Pro builder 2 · 17 December 2026

- SC-624 / SC-629 / SC-615 — `monitorDestinations`, `routingChooserMenus`, `hardwareMainOut`, `allocation`. Planned about 200 product additions. Final product +266/-142, tests +142/-3, reservation and specification +10/-1. Main and Cue share Output Config choices, retain disabled destinations in grey and send half the stereo sum only to the selected mono channel. The 1.31 reservation covers `cue.controls` and both operations under ADR-0291. Songs without the staged routing tables still read and write the original stereo indices.
- ADR-0288 d9 — `outputModeFollowsTrackLifecycle` and `trackExternalOutput`. Planned 0, final 0. The refusal stays. `RealizedGraph::mixExternalOutputs` runs after monitoring and still calls `Graph::addOutputPair`. A track needs its own mono destination mapping and additive half-sum from its rendered node to one packed hardware channel.

For win: `codex/mixer-basics` is ready for review at `9053cc884`. The final merge found `origin/main` at `288290196` already included. Schema validation, MSVC /W4 /WX with explicit shadowing checks and nine suites passed, including 9,894 UI shell checks. WSL timed out at startup, so GCC and Clang remain for CI.

## Small basics 2 · Codex Work builder · 17 December 2026

| Row | Test | Planned additions (product / tests) | Final product | Final tests | Result |
|---|---|---:|---:|---:|---|
| SC-670 | `testMidiClockSyncDelay` | ~20 / ~20 | +24/−0 | +22/−0 | 3 failures before `a0801fbd2`. Port settings clamp to ±300 ms on entry, reload and save. Main has no delay editor, so the test enters values through settings. |
| SC-602 | `browserFavorites` | ~10 / ~20 | +7/−5 | +20/−4 | 3 failures before `6800ff6ab`. All 23 checks passed. Only the first three marks in collection order take space, counting Favorite and Red separately. |
| SC-360 | `mixViewDetailSelectors` | ~23 / ~35 | +29/−13 | +35/−0 | 25 failures before `81f177955`. All 69 checks passed. The menu and corner buttons leave docked Mix View and reveal the requested pane. |

GCC Debug with ADI_WERROR built the app. All 373 settings, 9,872 offscreen UI shell and 33 appearance checks passed, along with all six validators and Clang 19 syntax checks using CI flags. The extra -Wshadow check flagged an unchanged capture in registry.cpp. MSVC was unavailable here.

For win: `codex-work/small-basics-2` is ready at `81f177955` from `288290196` for the full Windows and Clang check.

## Track Ext. Out and disk overload · Codex Pro builder 2 · 17 December 2026

- SC-628 / ADR-0288 decisions 5, 9 and 10 — `trackExternalOutput`, `outputModeFollowsTrackLifecycle`. Planned ~28 product additions, final product +32/-22, tests +36/-16. Mono routes now add half the stereo sum to one enabled output after delay compensation, retaining mute, solo and Cue. The reading does not give the track Audio To list, so its chooser is unchanged.
- SC-386 — `lateBlockInfo`. Planned ~26 product additions, final product +28/-4, tests +30/-1. A missed playback read flashes Disk beside CPU even with CPU warnings off. The [Live 12 manual §39.3](https://www.ableton.com/en/live-manual/12/computer-audio-resources-and-strategies/#the-overload-indicator) gives no duration, so each miss renews ADI’s 150 ms activity interval. MIDI In occupies the measured gap between Key and MIDI.

For win: `codex/ext-out-mono` is ready for review at `f603de798` after `codex/mixer-basics` (`9053cc884`). Both regressions failed first. MSVC /W4 /WX, explicit shadowing checks and nine suites passed, including 9,900 UI shell checks. GCC and Clang remain for CI.

## Mixer review and Control Bar titles · Codex Pro builder 2 · 17 December 2026

- SC-624 / SC-629 — `routingChooserMenus`, `sendKnobs` (`612b1394f`). Cue now accepts two disjoint configured destinations that the song can store and keeps its saved mode across a frame. Nine checks failed first.
- SC-615 — `hardwareMainOut` (`05aa41694`). A right-only Reference now reaches the one open output at 0.5 with default Main 1/2. Both precisions failed first.
- SC-635 — `returnFollowsDevice` (`b83631969`). An automatic return name follows its first device through rename, removal and Undo. A user name stays put. Three checks failed first.
- SC-592 — `controlBarAdjustments`, `armAndRecord`, `lateBlockInfo` and the shell’s transport glyph and SC-433 tooltip checks (`3eaa72ffd`). Ported the twelve titles and checks from `d2b3c8f90`. Both phase nudges remain unavailable and the late-block causes are unchanged. Sixteen checks failed first.

MSVC /W4 /WX builds and explicit /we4456 through /we4459 checks passed. GCC and Clang remain for CI.

For win: `codex/mixer-basics` is ready at `b83631969`. All seven suites passed, including 9,910 shell checks.
For win: `codex/ext-out-mono` includes the fixed mixer branch at merge `b6c2a4dd2`. All 14 suites passed, including 9,916 shell checks.
For win: `codex/control-bar-titles` is ready at `3eaa72ffd` from `dfc55048a`. All 9,903 shell checks passed. No SC-358 changes.

## Small basics 3 · Codex Work builder · 17 December 2026

| Row | Test | Planned additions (product / tests) | Final product | Final tests | Result |
|---|---|---:|---:|---:|---|
| SC-296 | `deviceDropInstructions` | ~30 / ~25 | +25/−10 | +30/−2 and 2 PNGs | The colour and rename checks failed before `9f0d6a042`. All 12 focused checks passed. The approved Arrangement sheet's 22 pt tab stays at the left while the chain scrolls. |
| SC-214 | `clipWaveforms` | ~25 / ~16 | +29/−16 | +16/−0 | Two failures before `d028e1416`. All 20 focused checks passed. The selector uses the Arrangement painter and the same worker cache, showing the bursts and leaving the empty tail clear. |

GCC Debug with ADI_WERROR built the app. All 9,863 offscreen UI shell checks, 33 appearance checks and six validators passed. Clang 19 syntax checks passed with CI flags. Extra -Wshadow checks found two existing captures in ui_shell.cpp and ui_devices.cpp, unchanged from main. MSVC was unavailable here.

18 December 2026 · Merged `origin/main` at `674b26a83` into `d028e1416` as `15c376695`. Kept the project-file drop check and the insertion marker at x=30 in `audioDrop`. Regenerated `devices.png` and `live-parity.png` from the merged shell. GCC Debug with ADI_WERROR passed, along with 10,041 offscreen UI shell checks and 33 appearance checks.

For win: `codex-work/small-basics-3` is ready at `15c376695` with both landing groups (#937 and #938) included.

## SC-331 · Separate plug-in outputs · Codex Pro · 17 December 2026

- 1 · Engine stopped at the saved-route check. No VST3/CLAP delivery, export, Freeze or route-removal tests were added or run.
- 2 · In-memory SQLite probes against the repository DDL. `test_current_track_inputs` failed on absent storage in 1.24, `test_staged_existing_taps` passed and `test_staged_separate_plugin_outputs` failed on the 1.31 tap constraint. Audio From needs a source device instance and output identifier (VST3 audio output bus index or CLAP output port ID) alongside the source track, exclusive with the three ordinary taps. Preserve the choice in routing edits and Undo, and clear it on device or receiver deletion.
- 3 · Choosers unchanged. `adi_ui_shell_tests` passed on the unchanged base with MSVC Release and ADI_WERROR on an isolated desktop.

For win: `codex/plugin-outputs` is blocked on the saved routing format at `dfc55048a` (unchanged origin/main base). No feature commit is ready.

## Project safety and Phase Nudge · Codex Pro builder 2 · 17 December 2026

- SC-171 — `storedStatesHoldOnlyTheirOwnPluginStates` (`41b427e66`). Three failures first. The estimate skips unreferenced checkpoint copies, and an interactive edit checks actual usage before pruning. The sixteenth step survives with both three 55 kB states and a fork after fifteen 10 kB states.
- SC-170 — `storedStatesHoldOnlyTheirOwnPluginStates` and `undoHistoryBudgetChoices` (`d117604c7`). Four failures first. Protected-only byte excess warns on immediate and deferred edits and in History, without pruning or scheduling pruning.

For win: `codex/project-safety` is ready at `d117604c7` above `2baba6ae8`. MSVC /W4 /WX and /we4456–4459 passed. All eleven suites passed, including 17,114 retention fuzz, 1,495 document and 9,838 shell checks. GCC and Clang remain for CI.

SC-358 scope check on `5f7d1ce2e`. I read `9b8311e45` and ran `phaseOffsetProbe` outside the checkout using the real Session fixture in test_external_tempo.cpp. The probe projects positions without a locate, revision change, tempo edit or graph rebuild. Remaining test names below are proposed, unimplemented cases.

- Recording — proposed `phaseNudgePlacement`. Audio checks position + frames (audio_recording.cpp 615–717), MIDI spans require the same increment (midi_input_capture.cpp 149–162), and punch cuts take the sample difference as a frame count (session.cpp 4789). Map input, automation write and punch edges through the same clock, including latency and loop passes.
- Transport actions — proposed `phaseNudgeTransport`. [Live 12 §9.1.3](https://www.ableton.com/en/live-manual/12/audio-clips-tempo-and-warping/) and [Arrangement playback](https://www.ableton.com/en/live-manual/12/arrangement-view/) imply a temporary rate with the phase in the running position. Keep it on marker clicks and Continue after one Stop. Follow ADI’s second Stop to zero, start selection and stopped Record at their targets, wrap without replaying a rate change and leave loop recording and Freeze on the song tempo.
- Press and release — `phaseOffsetProbe`. With a 20-sample note at 30,000, 48 kHz and 120 BPM, one 200-frame block advanced by 248 from 29,780 skipped it, and 150 from 29,830 played it twice. Both normal-speed controls played it once. Projecting each frame from 29,900 gave five and seven starts. MIDI schedules due minus start as device frames and treats the next non-unit step as a jump (midi_clips.cpp 691, 753–810).
- Repeated holds — proposed `phaseNudgeRelease`. A playing-only, lock-free held direction must be clearable even when the transport queue is full or export holds it (window_state.hpp 187–198). Stop and lost capture must cancel it.
- Clock consumers — proposed `phaseNudgeClock`. Use a fractional song position, per-block mapping in both directions, real wrap boundaries and delayed clock history. Schedule MIDI, warped reads including Complex, automation and metronome crossings against those spans. The click currently expects adjacent samples (session.cpp 5415).

For win: `codex/phase-nudge` stopped locally at its base `5f7d1ce2e` before widening the transport contract. No feature commit or push. The unmodified external tempo, transport and shell suites passed (102, 66 and 9,998 checks). The probe patch and output accompany the handoff. A ruling is needed on the wider engine work above.

## SC-331 · Separate plug-in outputs · Codex Pro · 18 December 2026

The ADR-0292 ruling resolves the 17 December block. The new tap is staged with schema 1.31. Current songs keep their existing routing.

- Saved routing — `audioInputFollowsReceiverLifecycle` (`063b5f1a`) checks device ownership, port identity, route Undo and removal of the device, source or receiver.
- Playback and rendering — `pluginOutputs` (`267ac1bb`) checks VST3 and CLAP output isolation, unchanged main, receiver mute and solo, export and Freeze audio.
- Audio From — `selectedAudioOutputs` and `pluginOutputs` (`de5167dd5`) check tap and port order, declared names and IDs, seven samples of compensation, Freeze commit and Undo.

For win: `codex/plugin-outputs` is ready at `de5167dd5`. All 17 MSVC /W4 /WX suites passed, including 10,056 shell checks. GCC and Clang passed syntax checks with warnings as errors on the changed C++ files.

## Mixer landing and clip basics · Codex Pro builder 2 · 18 December 2026

For win: `codex/mixer-basics` at `6b6cc7e5f` includes main through `674b26a83`. Kept both sets of shell checks and combined the locator and meter numbers in the mixer reference. All 18 suites passed, including 10,131 shell checks.

For win: `codex/ext-out-mono` at `93e152eec` includes that mixer merge. All 18 suites passed, including 10,137 shell checks.

For win: SC-190 · `codex/clip-basics` · `afda708c4` · `clipClipboard`, `pasteBetweenProjects`, `pasteDeviceEnvelope` — a single clip crosses projects with its notes or imported audio and matching envelopes. One Undo covers the import and clip. Missing controls and a different source tuning get one status line. Range and time copies stay within their project.

For win: SC-215 · `codex/clip-basics` ready for review at `aec86b38a` · `clipViewTime` — with the brace or a marker selected, Ctrl/Cmd-click sets Start and adding Shift sets End in the MIDI Note Editor. Main already covers warped edge stretching and Shift+Alt time selection in `trimClipStart`, audio marker clicks in `sampleEditorMouse` and splitting in `clipViewClipTime`. All 10 suites passed, including 10,065 shell checks. MSVC /W4 /WX and the explicit shadowing checks passed. GCC 15 and Clang 21 passed syntax checks with warnings as errors on all seven changed clip translation units.

## Arrangement grid · Codex work seat · 18 December 2026

CLAIMED SC-577, Codex work seat, 18 December 2026

CLAIMED SC-578, Codex work seat, 18 December 2026

SC-577: `adaptiveArrangementGrid`, `adaptiveSubQuarterGrid`. Planned 35 product / 50 test lines, final +32/-17 product, +52/-13 tests.

SC-578: `adaptiveTriplets`, `adaptiveSubQuarterGrid`. Planned 15 product / 45 test lines, final +14/-5 product, +45/-0 tests.

Merged main. GCC warnings as errors, all 27 GUI suites plus appearance and UI seams passed. Clang syntax checks passed with one existing shadow warning. Native MSVC awaits CI. The separate Xvfb save-dialog probes could not start in this sandbox.

For win: codex-work/arrangement-grid at d9708deb6 is ready

## Clips, warping and grooves · Codex Pro recorder · 18 December 2026

CLAIMED SC-183, recorder, 2026-12-18
NEEDS A LIVE READING: SC-183: Copy one Arrangement clip, click empty time and press Ctrl+V twice without moving the marker. Are there two adjacent copies or one replaced copy, and what is selected after the first paste?
SC-598: already on main, test `cropMidiEnvelopes` and `timelines`.
CLAIMED SC-461, recorder, 2026-12-18
NEEDS A LIVE READING: SC-461: With Lock Envelopes off, drag a clip left and right across a ramp with interior breakpoints. Which times and values remain at each old edge, for overlapping and disjoint moves?
CLAIMED SC-219, recorder, 2026-12-18
SC-219 correction · `aa1934621` · staging uses 1.34. SC-211 keeps 1.30, SC-217 takes 1.35, SC-228 and SC-240 share 1.36.
QUESTION FOR WIN: SC-219: ADR-0144 d3 and validate_schema.py check 9 forbid changing an existing table without an ADR and a separate migration mechanism. Keep the assigned audio_clips.ram_mode with a new ADR, or use a new clip_ram table keyed to audio_clips in 1.34? I recommend the side table.
SC-219 · `arrangementRamMode`, `clipRamSettings`, `sampleEditorMouse` · about 200 lines planned, +223/−8 · `effe0f8c2`. Staged for 1.31. All 40 suites passed.
CLAIMED SC-211, recorder, 2026-12-18
SC-211 · `clipWarpSettings`, `warpModeControls` · 430 lines planned.
SC-219 · `arrangementRamMode`, `clipRamSettings`, `sampleEditorMouse` · 200 planned, final +277/−16. Minor 1.34 adds `clip_ram` as ruled, replacing the early 1.31 draft.
SC-211 · `clipWarpSettings`, `warpModeControls` · 430 planned, final +458/−14. Minor 1.30. Complex Pro Envelope stored only (ADR-0188 d2).
Main #941 merged, WERROR build and 16 MSVC shadow checks clean, schema and op validators pass. 58 of 59 suites passed on the first run including all 27 GUI targets. The coincident user launch in `adi_session_warp_integration_tests` missed once under load. The unchanged suite passed twice in a row after the other build finished.
For win: codex/clip-playback-controls at 6e847c096 is ready
SC-183 and SC-461 · Live 12.4 readings received 18 December. `pasteAudioTwice` planned 45 lines, `moveAutomationEdges` planned 155 lines. SC-217 keeps, hides and bypasses its clip envelopes with Warp off.
SC-183: as Live, test `pasteAudioTwice` · 45 lines planned, +48/−0 · `3fe283b8f`. The second paste replaces the first. One Undo brings the first copy back.
SC-461 · `moveAutomationEdges` · 155 lines planned, +126/−13 · `8ad51302a`. All four moves with dB interpolation and coincident steps, Undo and Redo. Main #941 included. WERROR and five MSVC shadow checks clean. All 53 suites passed including 27 GUI targets and 10,162 shell checks.
For win: codex/clip-paste-and-moves at 8ad51302a is ready
CLAIMED SC-217, recorder, 2026-12-18
SC-217 · `audioClipModulation`, `clipEnvelopeControls` · 740 lines planned. Minor 1.35. The Warp-off reading covers storage, visibility and bypass.
QUESTION FOR WIN: SC-228 and SC-240: ADR-0277 d4 leaves the source of ADI's own grooves open. May I generate a swing pattern from the existing Quantize swing rule for the Browser, or should it list only grooves extracted or imported by the user?
READING RECEIVED: SC-240: item 4 on 20 December, MI-05 A6M-078. Save an original two-bar MIDI groove in Live 12 with a known late offbeat and velocity, Base, Quantize, Timing, Random and Velocity values. Which .agr fields and units carry the pattern, length and settings on reimport?
SC-217 · `audioClipModulation`, `audioClipEnvelopeHistory`, `clipEnvelopeControls` · 740 lines planned, +884/−47 at `c226c8557`. 22 focused checks pass, shell run in progress.
CLAIMED SC-228, recorder, 2026-12-19
SC-228 · `groovePlayback`, `groovePicker` · 740 lines planned. Pool, assignment, live MIDI timing and velocity, Browser and Clip View. Minor 1.36 shared with SC-240.
SC-217 · full shell passed 10,163 checks.
SC-228 · `groovePlayback`, `grooveHistory`, `groovePicker` · 740 lines planned, +699/−14 at `376f68577`. 17 MIDI and 59 focused UI checks pass. Ten generated swings per win. The Live reader owns .agr import.
For SC-547: the pool is on `codex/clip-envelopes-grooves` at `376f68577`. `groove_global.amount` (id 1, absent 100%, range 0–130) and `groove.setAmount` are available for Global Groove Amount.
CLAIMED SC-240, recorder, 2026-12-19
SC-240 · `grooveCommit`, `grooveAudio`, `groovePoolControls` · 960 lines planned. Live warped playback, Commit, extraction, edit as notes, swap, pool and global controls.
SC-240 · `grooveCommit`, `grooveAudio`, `grooveExtract`, `groovePoolControls` · 960 lines planned, +779/−19 at `c4e67c82d`. Focused MIDI 25/25, audio 14/14, shell 67/67. Full branch checks running.
READING RECEIVED: SC-240: at Base 1/16 with only Random at 100%, how far can a note move and does that offset change on loop repeats? Answered by item 5 on 20 December. See Groove readings and import below.
SC-211 review · `0578f9158` (+93/−14). `clipWarpSettings` covers Complex Pro at +48 st and 0% Formants. `beatsPreserveBarFadeRender` and `beatsPreserveBarPaged` cover inherited 3/4. Both findings reproduced before the fixes.
Main #943 merged. WERROR and 20 shadow checks clean. 60/61 suites passed first time, including all 27 GUI targets. In `adi_changeset_tests`, preview took 60.638 s against 60 s. Both unchanged repeats passed all 110 checks (48.666 and 37.442 s).
For win: codex/clip-playback-controls at 3243a0d09 is ready
SC-240 · `keymapGolden` · six shortcut snapshot lines in `29a78800d`, final +785/−19. Main #942 merged. Schema and ops validators, WERROR and 26 shadow checks passed. All 84 suites passed in one run, including the Session warp test, all 27 GUI targets and 10,201 shell checks.
For win: codex/clip-envelopes-grooves at 148b9e06d is ready
SC-461 review · `touchingAutomationEdges` reproduced both missing steps and the lost Hold. `d635dfe27` (+53/−3) preserves a neighbour’s value and outgoing curve on a shared destination edge. Both directions, both ID orders and exact Undo/Redo passed. Main #942 merged with `pasteAudioTwice` and `clipboardFirstSave` both running. WERROR, five shadow checks and all 53 suites passed together, including all 27 GUI targets. 789 edit-plan checks and 10,185 shell checks passed.
For win: codex/clip-paste-and-moves at be47028f8 is ready
SC-361 and SC-362 · already built on `codex-work/control-bar` at `bf6b32b9e` and `1bc9855af`. No duplicate implementation.
CLAIMED SC-393, recorder, 2026-12-19
SC-393 · `linuxAudioBackend` · 145 lines planned. ADR-0145 d4, ALSA or PipeWire/JACK. The separate hardware walk stays with DF-E125.
SC-62 · skipped as ruled out (ADR-0169). A MIDI track needs an instrument.
SC-109 · skipped for the second-display and scaling walk.
SC-163 · skipped as ruled out by ADR-0273 d11.
SC-381 · `firstRunAudioInput` is on main. The remaining Bluetooth listening test needs a headset.
SC-426 · skipped for the cold project reopen walk on macOS.
SC-456 · DF-E124 assigns the device inventory to win and the item decisions to the director.
SC-463 · the director’s choice of themes is pending.
SC-472: already on main, test `projectOpenStageLabels` (the earlier probe). Zero lines added.
SC-478 · the comparison with the live menus belongs to win.
SC-488 · skipped for the Mac folder permissions walk.
SC-489 · the instrument playback check is with the Mac seat.
SC-492 · the lane highlight awaits its picture (DF-W74).
SC-502 · skipped for the calibrated loopback walk.
SC-503 · skipped for the recording dropout walk without a reliable frame count.
SC-506 · skipped for the native Save dialog walk.
NEEDS A LIVE READING: SC-507: with playback running, does opening the Export dialog stop transport before Render is pressed? Already requested in the Windows checks.
SC-660 · awaiting the author’s description of the edit.
SC-661 · awaiting the author’s description of the edit.
SC-393 · `linuxAudioBackend`, `linuxBackendChooser` · 145 planned, +148/−24 at `1c1c0cda9`. Main #944. All 34 suites passed, including the 27 GUI targets, 10,197 shell checks and four Export probes. Native Linux compile and no-server probes passed with and without the JACK runtime. No hardware walk.
CLAIMED SC-08, recorder, 2026-12-19
SC-08 · `releaseBackgroundAudio` · 100 lines planned for the remaining Audio setting `audio.releaseDeviceInBackground` only. ADR-0203 keeps Never as the default. Other Settings rows remain separate.
SC-08 · `releaseBackgroundAudio` · 100 planned, +84/−0 at `03b5b7436`. The background release choice is active. Never remains the default. Reopening a missing device reports the error once.
Main #945 merged. WERROR, all six MSVC shadow checks and the changed native Linux units passed. 34/34 Windows suites passed together, including the 27 GUI targets, 10,222 shell checks and four Export probes.
For win: codex/linux-audio-backend at 03b5b7436 is ready
SC-473 · located in PLAN PD-15, ADR-0068 d1–5 and ADR-0111. The project tabs and cross-project paste milestone follows the basics.
SC-477 · the Note Editor inventory is assigned to win in the 28 November second-test queue, before implementation.
QUESTION FOR WIN: SC-609: ADR-0283 d14 and DECIDED say a long sample loads into OneShot with Loop on and Warp off. The revised register says Loop off always and Warp on above 24 bars or 64 s, whichever comes first. Which rule governs a new assignment? I recommend following the director’s unwarped-load decision unless amended.
CLAIMED SC-609, recorder, 2026-12-19
SC-609 · `oneShotLoadDefaults` · 180 lines planned. ADR-0283 d14 governs, confirmed by win. Short samples play once, long samples loop, neither warps on load.
SC-219 and SC-211 · main #946 merged. The clip image, row edits, preview and staged migrations retain MIDI clip programs alongside RAM and Warp settings. Schema, ops, WERROR and 20 shadow checks passed. All 68 suites passed, including MIDI clips, controllers, MPE, the 27 GUI targets (10,230 shell checks) and four export tests.
For win: codex/clip-playback-controls at c29fb51ca is ready (merge only).
SC-609 · `oneShotLoadDefaults` and `dropSampleInstrument` · 180 planned, +155/−1. A hit plays once on Trigger. Beyond 24 bars or 64 seconds, whichever comes first, Classic loops. Both keep the source clock. Sample and controls share one Undo step.
Main #946 merged. WERROR, four shadow checks, 27 GUI targets (10,406 shell checks), four export tests and WTS-01 included. 45/46 passed first run. The document suite missed the Freeze handoff, passed once, then missed Freeze and one block of audio after Play. Without concurrent compilation both unchanged repeats passed all 1,702 checks.
For win: codex/oneshot-load-defaults at 3243200e3 is ready. ADR-0283 d14 supersedes the later wording in the register.
SC-228 / SC-190 review · `pasteGrooveAndModulation` · +130/−9. Single, range, insert and time Paste omit deleted or foreign grooves and unsupported lanes with notice. Same-number foreign grooves cannot bind. Supported modulation survives.
SC-217 review · `audioClipModulation`, `clipWarpSwitch`, `sessionClipVolumeEnvelope` · +222/−24. Octave steps now sound on reversed Tones, Complex and Complex Pro, at +14 st and at triple stretch. Re-Pitch locks the pitch lane. Session checks cover Gain, Transposition and Sample Offset on disk and in RAM at steady tempo and with a scene tempo.
Schema review · `clip_migration_order` · +16. The merge puts 1.35 before 1.36. The validator rejects the reviewed order. Main through #947 merged, keeping Tap Tempo at 29098 and moving Groove Pool and Extract Groove to 29099 and 29100. Schema and operation validators, WERROR, 30 shadow checks, 88/88 suites including all GUI targets (10,269 shell checks) and four exports passed.
For win: codex/clip-envelopes-grooves at 4cdc749dc is ready for re-review of all three fixes.
SC-88 · stock dynamics devices are deferred to DEV-22.
SC-293 · the sidechain display awaits the stock compressor and MX-24.
SC-302 · the gain, mix, filter and listen controls await the sidechain device work in DEV-05.
SC-230 · skipped pending the director’s decision in DF-E142.
SC-358 · skipped pending the phase-nudge ruling on transport, recording and clock consumers.
CLAIMED SC-326, recorder, 2026-12-19
SC-326 · `hostedPanelXY`, `hostedPairGesture` · 950 lines planned for the remaining X-Y field, choosers, temporary promotion and one Undo step per paired drag. Reorder and the warning before removal are already on main.
QUESTION FOR WIN: reserve a schema minor for SC-326: the two selected parameter IDs per hosted device for the X-Y field. ADR-0150 d2 and ADR-0154 put the configured panel in the project. I propose a separate optional device_panel_axes row so the default panel stays distinct from an authored list.
SC-183 / SC-461 · main through #947 merged, zero new feature lines. WERROR, five shadow checks and 57/57 suites passed on the first run, including all GUI targets (10,249 shell checks) and four exports.
For win: codex/clip-paste-and-moves at 5d187737c is ready (merge only).
SC-393 · main through #947 merged, zero new feature lines. WERROR, six shadow checks and 34/34 suites passed on the first run, including all GUI targets (10,256 shell checks) and four exports. Linux ALSA and JACK factories passed with and without the JACK runtime, no server or hardware required. The real-device walk stays with DF-E125.
For win: codex/linux-audio-backend at a8a9477cd is ready (merge only).
SC-183, SC-461 · codex/clip-paste-and-moves has only two leftover merges of main (d860c6c16 and 5d187737c). All feature commits landed in #948. No work remains on the branch.
SC-326 · `hostedPanelXY`, `hostedPairGesture`, `hostedAxes`, `transferPanelAxes` · 950 lines planned, +886/−28 final. Hosted X-Y choices staged at 1.46. One Undo per drag. Rack presets and track import in both format directions checked. Main through #967, warnings as errors, 20 shadow checks, schema and ops validators, 66/66 suites including the GUI list and exports, 10,911 shell checks. An earlier build without the pinned encoders failed six export checks. All passed with both enabled.
For win: codex/hosted-panel-xy at 13e98f9e5 is ready
SC-107 · skipped for the real-machine installer check in DF-R12.
SC-157 · backup-only media retention and expiry are already covered by `backupProtectsMediaAfterBranchDrop` on seats/audio-files-chain.
SC-165 · `testDamagedProjectIsRefused` is on main. Repair is already on engine-win/project-salvage.
SC-271 · skipped pending the measured colour palette.
SC-280 · skipped pending the Solo ruling in AWAITING 36 and the quantize reading.
SC-361 · Time Ruler Format already built on codex-work/control-bar.
SC-362 · Scale Mode already built on codex-work/control-bar.
SC-434 · skipped pending the measured colour palette in AWAITING 51.
SC-455 · skipped pending the expanded device and Slice sheets.
SC-465 · skipped for the director’s reference panel and calibrated display comparison.
SC-481 · the parity list is on main. DF-R8 assigns the outstanding plan choices to win.
SC-482 · skipped pending the Slice sheet and the DF-R8 decisions on OneShot.
SC-483 · the Sampler parity list is on main. DF-R8 awaits the plan decisions.
SC-509 · skipped for the Mac comparison of Echo’s filter response.
NEEDS A LIVE READING: SC-52: Is Track enabled by default for a new MIDI input without a control surface?
NEEDS A LIVE READING: SC-176: What does Crop do to a partially selected Arrangement audio clip and its source file?
NEEDS A LIVE READING: SC-185: What start, length, source offset and loop survive Crop across repeated passes?
NEEDS A LIVE READING: SC-245: Does Monitor Off play the old take inside a punched recording (R45)?
NEEDS A LIVE READING: SC-287: Does double-clicking an instrument with an audio track selected create a new MIDI track, and where?
NEEDS A LIVE READING: SC-460: What entries, order and enabled states do Volume, Pan and Send menus show with and without automation?
QUESTION FOR WIN: reserve a schema minor for SC-219: audio_clips.ram_mode, a per-clip boolean shared with Session's existing launch flag. The initial push used 1.31 under the old instruction and will be corrected.
QUESTION FOR WIN: reserve a schema minor for SC-217: relative audio clip Gain, Transpose and Sample Offset envelopes with their clip timing. Which timing and warp-marker rules should be stored for these streams (AU-06, DF-E98)?
QUESTION FOR WIN: reserve a schema minor for SC-228 and SC-240: the song's groove pool, editable groove notes and groove parameters, per-clip assignment and global amount. Can the two rows use the same minor for this feature?

## Devices and racks · Codex Pro DAW builder · 18 December 2026

CLAIMED SC-298, daw-builder, 2026-12-18

QUESTION FOR WIN: SC-298: AWAITING 45 is still open. Should the inactive bank and selected A/B state survive reopening a song, and should Undo of a switch restore the previous selection? I recommend document-local banks with one Undo step for a changed switch.

CLAIMED SC-306, daw-builder, 2026-12-18

SC-306 · `deviceSelectorList` · `536ea071e` · planned for review +216, final +216 / −28. Live 12 ch. 24. The selector lists the track's devices and rack chains even with the view closed. Selection reveals the path and scrolls to the device.

SC-298 · `compareDeviceSettings` and `deviceCompareCommands` · `5b2ecf783` · planned for review +374, final +374 / −10. Live 12 §23.2.2 and §41.4. The lead resolved AWAITING 45. Both banks live in the open document. Undo restores the previous selection and sound. A reopened song starts on A with the saved sound in both banks.

For win: `codex/device-navigation` at `5b2ecf783` is ready on `d65416101`. MSVC /W4 /WX. All 42 tests passed including all 27 GUI suites, four Export checks, 10,347 shell checks and 1,679 document checks. Native window smoke passed.

## Plug-in outputs and clip basics · Codex Pro DAW builder · 18 December 2026

SC-331 · `audioInputFollowsReceiverLifecycle`, `pluginOutputs`, `selectedAudioOutputs` · merge only, planned 0 new feature lines, final 0. The branch remains +498 / −45 against main. Kept mono and instrument output providers and both schema reservations.

For win: `codex/plugin-outputs` at `cf0ad11ea` is ready on main through #939 (`d65416101`). MSVC /W4 /WX, all 16 affected suites, all 27 GUI suites, four Export checks and the native window smoke passed.

SC-190 · `clipClipboard`, `pasteBetweenProjects`, `pasteDeviceEnvelope` · merge only, planned 0 new feature lines, final 0. Original change +290 / −17.

SC-215 · `clipViewTime` · merge only, planned 0 new feature lines, final 0. Original change +24 / −0.

For win: `codex/clip-basics` at `48c339af5` is ready on main through #939 (`d65416101`). MSVC /W4 /WX, all 15 affected suites, all 27 GUI suites, four Export checks and the native window smoke passed.

## Browser, files and projects · Codex Pro windows · 18 December 2026

SC-472: already on main, test `projectOpenStageLabels` (earlier off-screen probe). Confirmed three plain dots at all three project-open stages. Planned 0, final 0.
SC-602: already on main, test `browserFavorites`. Planned 0, final 0.
SC-164: already on main, test `projectFileDrop`. Planned 0, final 0.

CLAIMED SC-166, windows, 2026-12-18

SC-166 · `outsideProjectEdits` · planned about 75 source and 70 test lines, final +71/−5 source and +70 tests. `e0c3777c0` on `codex/project-refresh`. All 1,514 document checks passed.

CLAIMED SC-140, windows, 2026-12-18

NEEDS A LIVE READING: SC-140: With files tagged A only, B only, A+B and neither, select A then Ctrl/Cmd-click B in one Filter View group. Which files remain? With B in a different group, which remain? Save the filtered search with Add Label, then tag a new matching file. Does that label include it, and is the original Library or Place scope retained? Manual 4.2.1 and 4.4.1 give the gestures but omit the matching rule.

CLAIMED SC-141, windows, 2026-12-18
SC-141 · planned `browserLabelEditing`, about 200 source and 75 test lines.

SC-141 · `browserLabelEditing` · planned about 200 source and 75 test lines, final +215/−18 source and +125 tests. `900d04a0e` on `codex/project-refresh`. Focused test passed after eight failures. Full checks running.

CLAIMED SC-143, windows, 2026-12-18

QUESTION FOR WIN: reserve a schema minor for SC-143: a reusable library clip, with its clip settings, envelopes, track devices and media. The prior review calls for a minor or a format ADR. Can this use a one-clip native project named <name>.clip.adi, requiring no new project field, or do you want a distinct format or marker? Working on the common transfer path meanwhile.

SC-143 · `libraryClipTransfer`, `browserClipDrop` · planned about 700 source and 200 test lines including the shared cross-project copy path. Ruling received, use an ordinary one-clip `.clip.adi` with collected media.

SC-140 · reading received, resuming after SC-143. `browserTagLabels` · planned about 550 source and 150 test lines. Save the result set, combine tags by intersection, retain label-specific filters. Later matching additions remain an open point.

SC-143 · `libraryClipTransfer`, `browserClipDrop` · planned about 700 source and 200 test lines, final +631/−11 source and build, +242/−1 tests. `37de441b8` on `codex/library-transfer`. 93 track checks and eight focused Browser checks passed. The same two small runtime allocations were reported before and after the UI change.

SC-140 · `browserTagLabels`, `annotations` · planned about 550 source and 150 test lines, final +554/−11 source and build, +171 tests. `4db05deaa` on `codex/project-refresh`. All 18 focused checks and both library suites passed. The focused debug run reports the same allocation count as before implementation. Full checks running.

CLAIMED SC-144, windows, 2026-12-18

SC-144 · `browserTrackSave`, `libraryTrackSave` · planned about 95 source and 140 test lines. Save a dragged track with its clips, devices and media as a standalone project in a Browser folder.

SC-144 · `browserTrackSave`, `libraryTrackSave` · planned about 95 source and 140 test lines, final +26/−13 source and +91 tests. `e059e8547` on `codex/library-transfer`, merged main at `043377366`. The header drop failed first. All 97 track checks and 14 focused Browser checks passed, including cancellation, media, positions and device envelopes.

CLAIMED SC-403, windows, 2026-12-18

SC-403 · `browserProjectTrackDrop`, `libraryTrackImport` · planned about 240 source and 150 test lines. Import a track from another project with its clips, devices and media in one undoable edit.

SC-140 · refreshed nine window references after checking that the only differences were the 38 × 15 filter strip. No masks or timing limits changed. The 27 GUI suites, four export probes and 24 additional suites passed across runs. The document timer and analysis worker each missed a five-second deadline on the first pass and passed on rerun. The separate history stress test passed all 17,114 checks without the harness timeout.

For win: codex/project-refresh at 8a9ae5002 is ready. SC-166, SC-141, SC-140. Open SC-140: saved labels hold the matching results. Whether later matching additions join them was not observed.

SC-403 · `browserProjectTrackDrop`, `libraryTrackImport` · planned about 240 source and 150 test lines, final +280/−83 source and +103 tests. `5b797f8a3` on `codex/library-transfer`. Both missing Browser gestures failed first. All 100 track checks and 22 focused Browser checks passed. Drag one track or the project, excluding Main and returns. One Undo removes the import. The separate desktop Open gesture remains. Full checks running.

For win: codex/library-transfer at 5b797f8a3 is ready. SC-143, SC-144 and SC-403. Main through #941 included. Warning-as-error build passed, 27/27 GUI suites, 4/4 export probes and 16/16 related suites passed. Browser drops merge tracks. A project dropped from the desktop still opens through SC-164.

For win: codex/project-refresh at 3657a0657 is ready after review. SC-140, de2abc0ca, renamed the tag callback parameter to tagTarget (3 lines), merged main through #942. The old parameter shadow was reproduced by a syntax scan and is gone on this head. No further instances of this pattern in changed callbacks on the other open branches. Windows warnings as errors, application built, 27 GUI, 4 export and 8 additional suites passed. Please rerun gcc on review. The open point remains whether later matches join a saved label.

For win: codex/library-transfer at 4b61e30de is ready after review. SC-143, SC-144, SC-403, six fixes in 2cd9878c0 (+314/−28 including 171 new test lines), merged main through #942. Shared or colliding audio, referenced automation lanes and Pan binding, overlap trimming and splitting with Undo, cleared and portable samples, Browser double-click and Enter, and immediate Return and Main refusal are covered. Focused checks went from 8 data and 4 Browser failures to 116/116 and 32/32 passing. Windows warnings as errors, application built, all 27 GUI, 4 export and 14 related suites passed.

For win: codex/project-refresh at e25164f98 is ready. Merge only — main through #946 into reviewed 3657a0657. Retained both document observers, the scanning flag alongside label fields and both focused document test commands. Compared both parents’ changes line by line, with no additions or omissions in the merge. Windows application built with warnings as errors, all 27 GUI, four export and eight related suites passed. Later additions to a saved label remain unmeasured.

For win: codex/library-transfer at 4bd37dec1 is ready. Merge only since the reviewed 4b61e30de. Merged codex/project-refresh e25164f98 and main through #947. Retained the transfer and tag declarations, both complete sets of Browser tests and their command switches. Windows warnings as errors, app built. All 27 GUI, 4 export and 17 related suites passed on the first run.

## Window basics · Codex work seat · 18 December 2026

CLAIMED SC-664, Codex work seat, 18 December 2026

SC-670: already on main, test `testMidiClockSyncDelay`. Planned 0, final 0.

SC-652: already on main, test `pluginConfigureTouches`. Planned 0, final 0.

SC-544: already on main, test `overriddenEnvelopeDashed`. Planned 0, final 0.

CLAIMED SC-547, Codex work seat, 18 December 2026

QUESTION FOR WIN: SC-547: `returnInGroup`, `automationChooserControls` and `mixerShowsAutomation` cover the mixer names. Should Song Tempo edit the existing tempo map directly, and where should Global Groove Amount and its envelope be saved before MI-05 supplies a Groove Pool? Planned 0 pending storage decision, final 0.

CLAIMED SC-367, Codex work seat, 18 December 2026

Reserve: schema minor for SC-367, RE-03 object Info Text (kind, id, text) and `info.setText`. The reservations list has 1.31 for routing and 1.32 for record quantization. Please reserve the next free minor for staging. Planned 0 pending reservation, final 0.

SC-386: already on main, test `lateBlockInfo`. Planned 0, final 0.

CLAIMED SC-359, Codex work seat, 18 December 2026

SC-360: already on main, test `mixViewDetailSelectors`. Planned 0, final 0.

## Automation checks · Codex work seat · 18 December 2026

SC-550: already on main, test automationFreehandCurve. Planned 0, final 0.

SC-551: already on main, test automationBreakpointModifiers. Planned 0, final 0.

SC-552: already on main, test automationShiftStretch, rangeTransforms. Planned 0, final 0.

SC-553: already on main, test automationChooserControls. Planned 0, final 0.

SC-554: already on main, test automationArm, reenableArrangementEnvelope. Planned 0, final 0.

SC-555: already on main, test automationArm, mixerAutomationMenus. Planned 0, final 0.

CLAIMED SC-556, Codex work seat, 18 December 2026

SC-557: already on main, test automationArm, automationDeviceActivator. Planned 0, final 0.

SC-558: already on main, test deviceAutomationMarks. Planned 0, final 0.

SC-618: already on main, test mixerAutomationMenus, returnInGroup. Planned 0, final 0.

SC-656: already on main, test deviceAutomationMarks, mixerShowsAutomation. Planned 0, final 0.

SC-663: already on main, test mixerShowsAutomation. Planned 0, final 0.

CLAIMED SC-545, Codex work seat, 18 December 2026

## Notes, MIDI and plug-in hosting · Codex Pro inspector · 18 December 2026

CLAIMED SC-323, inspector, 2026-12-18

CLAIMED SC-56, inspector, 2026-12-18

Reserve: schema minor for SC-56, optional Bank, Sub-Bank and Program per MIDI clip, each unset or 1–128 (Live 12 §8.3.2). One staged row per clip, absent when all three are unset. No change to the current format.

NEEDS A LIVE READING: SC-323: R67, with a track selected, does Delete or Backspace in the plug-in frame outside a text field delete anything in Live? ADR-0261 d24 cites that reading. Both local test editors changed project history on frame Delete. Delete in the preset field edited the name. The text fix leaves frame Delete unchanged.

SC-323: `pluginWindows`, planned 40 lines, final +38. `codex/editor-keys-midi` at `079205b03`. Red on uncommitted Space in a focused preset field, then 962/962 focused checks passed. Separate JUCE and Win32 CLAP fixtures passed 13 checks for frame Space, Undo and preset typing. R67 still needed for frame Delete. Full GUI run pending.

CLAIMED SC-235, inspector, 2026-12-18

NEEDS A LIVE READING: SC-235: R60. In the MIDI Note Editor with a note selected, what exactly do Alt+Left/Right and Ctrl+Shift+Up/Down change? With the clip region selected, what do Alt+arrows and Shift+arrows move or resize? What do + and − do on a selected group? Ctrl+Shift+F was settled by SC-587, tested in adi_ui_shell_tests. Planned 0 lines before the reading, final 0 so far.

CLAIMED SC-242, inspector, 2026-12-18

QUESTION FOR WIN: reserve a schema minor for SC-242: per MIDI track, the chosen controller layout and its custom mapping (Live 12 §15.3.2, ADR-0178 d5). What fields should a Custom Controller Layout retain? The manual names the dialog and says it is saved with the Set but does not give the controls or ranges.

SC-56: `clipPrograms`, `testClipProgram`, `clipViewTools`. Planned 450 lines, final +428/−34. `codex/editor-keys-midi` at `0b8a58ab2`. Six failures before the change, 17 focused checks green, 27 GUI suites passed. Bank, Sub-Bank and Program are staged at 1.33. Branch checks continue with the R67 follow-up.

SC-323: R67 resolved by the 18 December reading. `pluginWindows`, planned +15 for the follow-up, final +15 (+53 total). `0571e5696` passed 964 focused checks and 17 in both local editors combined. Frame Delete and Backspace leave project history alone. Frame Space still plays and stops.

CLAIMED SC-243, inspector, 2026-12-18

QUESTION FOR WIN: reserve a schema minor for SC-243: MIDI Tool parameters saved with the song, including Velocity Shaper breakpoints and range, Euclidean voices and pattern settings, seed and chosen chord bank (MI-07). Should these be per project or per clip, and what should be retained for user tools and a missing bank? Live 12 ch. 11 installs user tools as AMXD files and loads .stacks JSON from Places. ADR-0203 d8 gives ADI an embedded Pd tier and a translator, but I found no contract for an installable MIDI Tool. Which format should ADI accept for a user tool?

NEEDS A LIVE READING: SC-243: when checking tool persistence, please also read the minimum, maximum and reset values of Velocity Shaper Loop, Rotate and Division and Euclidean Steps, Density, Division, voice pitch, velocity and Rotation. With 16 steps, Density 8 and zero rotations, which steps fire on each of the four voices? Live 12 pp. 315 and 323 show examples but omit the endpoints and the precise allocation of hits. Proceeding with the documented controls and open-document settings as directed.

SC-56: `clipPrograms`, `testClipProgram`, `clipViewTools`. Planned 450 lines, final +478/−44 including the correction at `d3adfea42`. Program Change now has its own playback event. The engine still rejects controller address 130. All 27 GUI suites, 25 related suites, four Windows export checks, native smoke and the Pure Data suite passed with warnings treated as errors. A temporary program-aware VST3 fixture passed 256 checks and the original fixture was restored.

For win: codex/editor-keys-midi at d3adfea42 is ready. SC-323 includes the frame and text-field checks from R67. SC-56 is staged at 1.33. Main through c758af516 is included.

SC-242: `liveTuning`, `controllerLayouts`, `routingChooserMenus`. Planned 400 lines, final +338/−21. `codex/midi-tuning-tools` at `4b67e5721`. Three red pitch checks first, then 29/29 focused, five suites and 424/424 routing checks passed. Four fixed layouts staged at 1.37. Custom Controller Layout awaits the dialog reading. GUI run in progress.

SC-56 review: `consolidatePrograms` in `clipPrograms`, planned 60 lines, final +60. Six checks failed before `18c72803a`. All 24 program checks now pass. Consolidate keeps the common Bank, Sub-Bank and Program or leaves all three unset. Differences stop the edit before it writes. Undo and redo are covered.

For win: codex/editor-keys-midi at 212bc7f1a is ready. The SC-56 Consolidate review finding is fixed. Main through 4a5f96f63 is included. All 27 GUI suites, 26 related suites, four Windows export checks and native smoke passed on the merged branch.

SC-243: `adi_midi_tools_tests`, `clipViewTools`, `clipViewClipTime`. Planned 980 lines, final +910/−20 and the updated MIDI Clip View reference. Three panel checks failed before the change. Then 15 engine and 269 focused checks passed. The first GUI run flagged the tab layout. All 2,402 changed pixels were confined to the tools area. The exact comparison passed after updating that reference.

For win: codex/midi-tuning-tools at 3b91c7a9d is ready. Main through 4a5f96f63 is included. All 27 GUI suites, 22 related suites, four Windows export checks and native smoke passed. SC-242 covers the four fixed layouts staged at 1.37. Custom Controller Layout awaits the dialog reading. SC-243 covers Velocity Shaper and Euclidean. Settings stay with the open document pending the reading, with 1.40 reserved and no table. Limits absent from the manual and the four-ring hit distribution are provisional pending the same reading. User tools and custom chord banks are postponed by the lead. SC-235 remains separate pending R60.

SC-243 review, 19 December 2026 · 81b0bd6d9 · clipViewTools in adi_ui_shell_tests. Four checks failed before the fixes. One-step Density is fixed and finite. Undo takes back only the pending tool edit and Play and Save receive it first. All 275 focused checks passed. 58 lines added, 4 removed.

SC-242 review, 19 December 2026 · 7e85f77d8 · recordedControllerLayouts in adi_ui_document_tests. Four checks failed before the fix. Record and Capture MIDI now store the heard pitch and tuning cents per track and omit silenced keys. All 34 focused checks passed with White Keys Only and All Keys on the same input. 169 lines added, 44 removed.

For win: codex/midi-tuning-tools at f6fbb6ab9 is ready. All three review findings addressed. Main through 4ac27ef77 merged. Warnings as errors, all 27 GUI suites including 10,242 shell checks, 29 related suites, four export checks and native smoke passed. The previously noted Live readings remain pending.

## Clip review fixes · Codex Pro DAW builder · 18 December 2026

SC-190 · `clipboardFirstSave` · `6f65928de` · planned about 10 implementation lines plus a regression, final +86 / −5 including 66 test lines. The held audio follows first Save even when a collision renames it. The test closes the source and pastes into another project after the original file is gone.

SC-215 · `clipViewTime` · `61e861709` · planned one implementation line plus a regression, final +24 / −0 including 23 test lines. Changing clips clears the Note Editor ruler selection before the next Ctrl/Cmd-click.

For win: `codex/clip-basics` at `61e861709` is ready on main through #940 (`888e214cc`). Both regressions failed before the fixes and passed after. MSVC /W4 /WX, 15 affected suites, 27 GUI suites, four Export checks and the native smoke passed. The separately rebuilt full shell suite ran 10,347 checks with zero failures.

## Plug-in routing reservation · Codex Pro DAW builder · 18 December 2026

SC-331 · `audioInputFollowsReceiverLifecycle`, `pluginOutputs`, `selectedAudioOutputs` · planned one reservation line, final +1 / −0 in the reservation file against main. Kept main's decision numbering and cited ADR-0292 for the routing saved under 1.31. No new implementation lines.

For win: `codex/plugin-outputs` at `60dc689cc` is ready on main through #940 (`888e214cc`). MSVC /W4 /WX, 16 affected suites, 27 GUI suites (10,331 shell checks), four Export checks and native smoke passed.

## Track and sample defaults · Codex Pro DAW builder · 18 December 2026

CLAIMED SC-281, daw-builder, 2026-12-18

SC-281 · `trackDefaults`, `dropSampleInstrument`, `defaultPreset`, `deviceClipboard` · `89a7c6256` · planned for review +662, final +662 / -138. Live 12 ch. 23. Save as Default Audio/MIDI Track retains the ordered device presets, without sends. Sample drop defaults are independent. Song defaults override the User Library. One Undo restores the previous state. Of 51 suites, 50 passed together. A silent block in `playRightAfterAStoppedCommit` did not recur on the unchanged document suite rerun (1,676 checks). The six validators, landing-tools test and native smoke passed. Rack work follows before the ready line.

## Plug-in output review fixes · Codex Pro DAW builder · 18 December 2026

SC-331 · `validate_schema.py` §9e, `audioInputFollowsReceiverLifecycle`, `pluginOutputs` · `243747838` · planned about 23 lines plus regressions, final +77 / −5 including 42 C++ test lines. Named the original routing columns and exercised the plug-in constraints. Paste omits a missing instrument route. Freeze and Bounce follow plug-in sources when finding the end. Both formats completed a full source beat through `ProjectDocument::freezeTrack` with no clips on the receiver.

For win: `codex/plugin-outputs` at `74237d055` is ready on main through #941 (`c758af516`). All three findings reproduced before the fixes. The six validators and landing-tools tests passed. MSVC /W4 /WX, all 47 suites (including 88 track deletion checks, 279 plug-in checks and 10,331 shell checks) and native smoke passed.

## Empty racks and chain presets · Codex Pro DAW builder · 18 December 2026

CLAIMED SC-307, daw-builder, 2026-12-18

CLAIMED SC-308, daw-builder, 2026-12-18

QUESTION FOR WIN: reserve a schema minor for SC-308: a rack chain's own colour and Info Text, keyed by device_chains.id. SC-367 also asks for RE-03 object Info Text. Should chains share its info.setText table and op with a chain kind, with only chain colour in the SC-308 minor?

## Device review fixes · Codex Pro DAW builder · 19 December 2026

SC-298 · `colorDeviceUndo` and `compareDeviceSettings` · `bcc477549` · planned for review +116, final +116 / −13. Each bank keeps the loaded streams. Switching restores the live sample and its design together with parameters. One Undo and Redo cover both. Copying equal settings adds no history.

SC-306 · `deviceSelectorList` · `832f01f72` · planned for review +89, final +89 / −33. Duplicate before the next displayed sibling or at the end of the same chain. Covered single devices, a selected range and Undo inside a nested rack.

For win: codex/device-navigation at 832f01f72 is ready after both review fixes, main through #941. MSVC warnings as errors, 46/46 suites including the whole GUI set (1,687 document and 10,353 shell checks), native smoke, six validators and the landing tools test passed.

## Empty Browser racks · Codex Pro DAW builder · 19 December 2026

SC-307 · `browserDevices` and `browserStarterDrums` · `add75ba1f` on codex/track-defaults · planned for review +130, final +130 / −35 and six window references. Live 12 ch. 4 and §24.2. The Browser offers four empty rack kinds. Undo and Redo cover the drop. An empty-space drop creates the right track too. Only the two added instrument icons changed the reference pixels.

## Keyboard controls · Codex Pro windows · 19 December 2026

CLAIMED SC-630, windows, 2026-12-19

SC-630 · `sendArrowKeys` · planned 1 source line and about 30 test lines. Verify the 1 dB and Shift 0.1 dB steps from the bottom to unity against the December reading.

CLAIMED SC-368, windows, 2026-12-19

SC-368 · `tapTempoPlayback` · planned 7 source lines, 25 test lines and 3 key map lines. An assignable Tap Tempo command with no default chord (manual 9.1.2), on the same tap clock and start preference as the button.

SC-630 · `sendArrowKeys` · final 1 source line, 45 test lines (5ddc1704e). The seven level checks failed first. All 8 checks pass with the step corrected.

SC-610 · `mixerMonitorControls` · display fix approved. Plan 1 source line, 8 test lines keeping the two display checks.

SC-610 · `mixerMonitorControls` · final 1 source line, 8 test lines (11385f7ab). The disabled and relit states now pass all 13 checks. Defaults and storage unchanged.

SC-368 · `tapTempoPlayback` · final 16 source, 33 test and 3 key map lines (6ea9ccc2e). The missing command was the sole failure before. 873 arrangement checks pass, including a shortcut reload, a held key and playback on the beat after the fourth tap. Shortcuts only, WIN-07 remains separate.

For win: codex/mixer-keyboard at 6ea9ccc2e is ready. SC-630, SC-610, SC-368. Merged main 4a5f96f63. Debug with warnings as errors, all 27 GUI suites, 4 export suites and settings, gesture and UI seams passed. Tap Tempo uses the user's Shortcuts binding. The two display checks for Keep Latency are in mixerMonitorControls.

For win: codex/mixer-keyboard at 7369d5cb1 is ready. Merge only — #945 into the reviewed 6ea9ccc2e. Preserved the Compare commands, shortcuts and checks, with Tap Tempo at 29098, unassigned by default. Regenerated all three PC keymaps from the merged code and checked that only Tap Tempo was added to #945. Warnings as errors. 26 of 27 GUI, all four export and all three related suites passed first try. The document test missed a device-loss landing check once. Both unchanged reruns passed, 1,687 checks directly and again under CTest.

For win: codex/mixer-keyboard at 009434bed is ready. Merge only — #946 on top of the #945 merge (7369d5cb1) and reviewed 6ea9ccc2e. Retained the Send arrow and newer project tests. The command list and all three PC keymaps are unchanged from the #945 merge. Windows application built with warnings as errors, all 27 GUI, four export and three related suites passed on the first run.

## Register checks · Codex Pro windows · 19 December 2026

SC-109 · skipped, needs the high-DPI and second-display walk.
SC-271 · skipped, awaiting the measured palette (also SC-434).
SC-280 · skipped, Solo awaits a ruling (AWAITING 36).
SC-381 · skipped, requires the headset listening check.
SC-434 · skipped, the measured palette is awaited (AWAITING 51).
SC-455 · skipped, Slice and the expanded device sheets are still owed.
SC-463 · skipped, the theme names are the director’s choice.
SC-478 · skipped, the live menu walk and comparison are with win.
SC-482 · skipped, Slice controls await their sheet.
SC-488 · skipped, the scan check needs the Mac walk.
SC-489 · skipped, the instrument check is with the Mac session.
SC-492 · skipped, picture owed (DF-W74).
SC-502 · skipped, needs a measured recording loop.
SC-503 · skipped, needs the driver dropout reproduced in a walk.
SC-506 · skipped, needs the native Save dialog walk.
SC-509 · skipped, requires the Mac comparison.
SC-660 · skipped, author’s description awaited.
SC-661 · skipped, author’s description awaited.

NEEDS A LIVE READING: SC-287: with an audio track selected, double-click an instrument in the Browser. Is a new MIDI track made, where, and what is selected? The no-selection case is on main.
NEEDS A LIVE READING: SC-507: during playback, does opening Export Audio/Video stop playback immediately, or only starting the render? What happens on Cancel?

CLAIMED SC-610, windows, 2026-12-19

SC-610 · `mixerMonitorControls` · check only per 14 December ruling, planned 12 probe lines and no change to monitoring or Keep Latency defaults. Compare button state and drawing with Monitor Off and In.

SC-610 · `mixerMonitorControls` · final 14 temporary probe lines, zero retained per check-only ruling. Keep Latency stays on and is enabled and drawn identically (FFFFAD3B) for Monitor Off and In. Both display checks failed. Defaults unchanged.
QUESTION FOR WIN: SC-610: may I now grey Keep Latency on Monitor Off using its disabled state, preserving the stored choice and defaults?

NEEDS A LIVE READING: SC-52: In clean Live 12 settings, when a previously unseen MIDI input appears without a control surface, is its Track switch on or off by default (R17)? Keep saved choices unchanged.

NEEDS A LIVE READING: SC-245: With Monitor Off on an armed audio track, record across an existing Arrangement clip. Is the old clip audible before, within and after the punched range (R45)? Auto is covered on main.

SC-165 · `testDamagedProjectIsRefused` is on main. The remaining repair command is on `engine-win/project-salvage` (267d716a6), already in the held engine chain pending the PD-13 landing.

20 December 2026 · Remaining unclaimed rows checked through #968.

SC-266 · already on main, tests `sendKnobs` and `trackRenderMenu`.
SC-398 · already on main, tests `encodedExportCancellation`, `exportPage` and `exportAdvanced`.
SC-426 · skipped pending the cold reopen walk on macOS.
SC-484 · already on main, tests `colorCabTile`, `chordCombInfo` and `colorDeviceUndo`.
SC-615 · already on main, tests `hardwareMainOut` and `trackExternalOutput`.
SC-624 · already on main, tests `monitorDestinations` and `routingChooserMenus`, staged at 1.31.
SC-628 · already on main, tests `trackExternalOutput` and `outputModeFollowsTrackLifecycle`, staged at 1.31.
SC-629 · already on main with SC-624, test `monitorDestinations`.
SC-88 · skipped pending the stock devices in DEV-22.
SC-161 · already on main, tests `projectTemplates`, `defaultProjectTemplate` and `browserProjectAndMidiFiles`.
SC-163 · skipped per ADR-0273 d11.
SC-190 · already on main, tests `clipboardFirstSave` and `pasteStagedTablesIntoPlainProject`.
SC-215 · already on main, test `clipViewTime`.
SC-293 · skipped pending the stock compressor and MX-24.
SC-302 · skipped pending the DEV-05 sidechain work.
SC-331 · already on main, tests `audioInputFollowsReceiverLifecycle`, `pluginOutputs` and `selectedAudioOutputs`.
SC-456 · skipped per DF-E124, inventory with win and decisions with the director.
SC-473 · skipped, project tabs scheduled in PD-15 after basics.
SC-62 · skipped per ADR-0169 d4 and d5.

## Rack playback and chains · Codex Pro DAW builder · 19 December 2026

CLAIMED SC-305, daw-builder, 2026-12-19

CLAIMED SC-303, daw-builder, 2026-12-19

CLAIMED SC-304, daw-builder, 2026-12-19

QUESTION FOR WIN: SC-305 and SC-303: should the Auto Select switch on each rack and the fold state for chain strips follow the open view? I suggest view state, with no song field or Undo for either switch. I plan to port the existing engine/dev01-rack-playback and engine/dev02-chain-zone-admission work onto current main where needed to provide real sounding-chain activity under ADR-0253. Please flag if another seat owns that port.

QUESTION FOR WIN: reserve a schema minor for SC-303: optional chain volume and pan keyed to device_chains.id (ADR-0253 d8, DF-E73). Existing muted and soloed stay on device_chains.

QUESTION FOR WIN: reserve a schema minor for SC-295 and SC-309: Drum Rack Receive, Play, choke group, return chain identity and post-fader sends to a rack or Set return under DEV-04.

SC-305: item 8 confirms dry bypass with no chains (DF-E75).

SC-303: item 11 confirms the existing chain pan law (DF-E73).

## Project and library status · Codex Pro windows · 19 December 2026

SC-152: already on main, tests `deferredUntitledCleanupRunsOffUiThread` and `closingAfterDeferredUntitledCleanupRemovesUnnamedCopy` (including exhausted retries).

CLAIMED SC-168, windows, 2026-12-19

SC-168 · `newerProjectNotice` · plan about 15 source and 40 test lines for the opening notice and version checks.

QUESTION FOR WIN: SC-168: SPEC §11 requires newer minors to stay writable, preserving unknown fields, while the register asks for equivalent protection. Shall I keep that access rule and warn on both newer majors and minors, or should a newer minor open read-only too?

CLAIMED SC-142, windows, 2026-12-19

SC-142 · `browserPlaceScan` · plan about 50 source lines and 40 test lines for a spinning wheel beside a Place still being indexed (manual chapter 4). Keep the existing missing-folder and Locate Folder behaviour.

SC-168 · `newerProjectNotice`, `newerProjectCommands` · final 42 source, 113 test lines (dcef51d8c). Per ruling, warn upon open, later major read-only with editing commands disabled, later minor writable per SPEC §11. Unknown table and column bytes survive a track rename and Save As in both files. 13 failures before, 23 focused checks pass now.

SC-142 · `browserPlaceScan` · final 59 source and 56 test lines (26e4f0802). The wheel comparison failed first. 31 Places checks pass, including first listing, cancellation, an unchanged snapshot, rescan and Locate Folder. Each requested Place waits until the index publishes its results together.

For win: codex/project-status at 26e4f0802 is ready for SC-168 and SC-142. Includes main through #943. Warnings as errors, all 27 GUI, 4 export and 6 additional suites passed (project files, store, library queries, library, Browser samples and UI seams). The newer minor stays writable and preserves unknown values. A newer major opens read-only. Pending Places show a wheel until the single index update.

## Rack chain presets and colours · Codex Pro DAW builder · 19 December 2026

SC-308 · `testRackChainColor`, `rackChainPreset`, `rackChainPresets`, `browserDevices` · `ebd330f06` · planned for review +855, final +855 / −47. Live 12 §24.4. Save a chain under its rack in the Browser. Recall into a matching rack or a new rack. Nested devices, states, zones, switches and panel settings travel with it. One Undo reverses the load. Chain colour is staged at 1.42.

For win: codex/track-defaults at ebd330f06 is ready for SC-281, SC-307 and the colour and preset parts of SC-308, on main through #943. Chain Info Text waits for SC-367 on main as ruled. MSVC warnings as errors, 59/59 suites including the whole GUI set, native smoke, six validators and the landing tools test passed. One earlier run failed the recording settlement check after device loss. The unchanged document suite passed alone and in the final complete run with two suites at a time (1,681 document and 10,359 shell checks).

SC-305: item 9 confirms per-rack storage on a changed Set. Reserved 1.50.

## Rack zone fades · Codex Pro DAW builder · 19 December 2026

SC-305 (DEV-02): item 10 confirms inclusive linear key and velocity fades and a quarter sine for the selector.

## Audio samples · Codex Pro windows · 19 December 2026

SC-212: already on main, tests `clipWaveforms` and `importWithChoices`. Save Default Clip in the title menu and the ordinary file drop use the Library defaults by content.

CLAIMED SC-391, windows, 2026-12-19

SC-391 · `refusals` · planned 25 test lines for an MP3 cut off after playable frames. Check the decoded prefix, duration and cache path.

CLAIMED SC-210, windows, 2026-12-19

SC-210 · `warpBeatOrigin`, `sampleEditorMouse` · planned 250 source and 110 test lines for Set 1.1.1 Here. Minor 1.30 already names this origin alongside SC-211. Stage the origin separately under the same reservation, with no change to the marker stream or arrangement placement.

SC-391 · `refusals` · final 22 test lines (44de70c97). The decoder already passed on the first run. An interrupted MP3 plays the full recording’s first 3,503 decoded frames exactly, with no padded tail. Replay uses the cache. A partial first audio frame alone is refused. 71 decode checks passed.

SC-210 · `warpBeatOrigin` in `clipWarpSwitch`, `clipWarpSwitchWithOnsets` · final +111/−28 source, schema and build, +104 tests (daa14ce7d). A missing menu check failed first. All 74 focused checks passed, including a two-bar pickup in 2/8, the stored map, placement, quantization, undo and redo. The 1.30 migration needs `clip_beat_origins` alongside `clip_warp_settings` when joining SC-211. Main through #942 merged at cb3d16a64. Full checks running.

For win: codex/sample-beats at ff72e752f is ready. SC-391 and SC-210, merged through #944. Keep both `clip_beat_origins` and SC-211’s `clip_warp_settings` in the single staged 1.30 migration when joining the branches. Warnings as errors. All 27 GUI, four export and 19 of 20 related suites passed first try. The 10,000-clip changeset preview took 60.74 s against 60 s, then passed unchanged in 26.33 s (110/110). The paged ramp case that needed a rerun on cb3d16a64 passed first try on this head.

## Drum chain extraction · Codex Pro DAW builder · 19 December 2026

READ 20 December 2026: SC-304: in Live 12 §24.8.1, drag one of two chains sharing a Receive note from the mixer to a new track. Does that note stay in the source clip as well? Repeat with an All Notes chain. When Receive differs from Play, does the new track keep the original pitch with a rack mapping, or write the translated pitch? Check both Arrangement and Session clips.

## Drum Rack claims · Codex Pro DAW builder · 19 December 2026

CLAIMED SC-295, daw-builder, 2026-12-19

CLAIMED SC-309, daw-builder, 2026-12-19

## Drum Rack choke behavior · Codex Pro DAW builder · 19 December 2026

READ 20 December 2026: SC-295: A8D-004. With two drum chains in the same choke group, measure the release of a one-shot and a long-release instrument, whether a reverb inside the choked chain dies with the hit, and which hits sound at exactly the same position in both input orders. Repeat with the chains swapped in the list.

## Project data recovery · Codex Pro windows · 19 December 2026

SC-157 · The song trash and its backup reference reader are absent on main. Already covered on seats/audio-files-chain at 4b425f5fa by `backupProtectsMediaAfterBranchDrop`, including expiry. Leave this with that branch.

CLAIMED SC-09, windows, 2026-12-19

SC-09 · `unannouncedDeviceEdits` · planned 100 test and up to 85 source lines. Check live state without a change notification through Duplicate, Copy and Paste, and deletion followed by Undo, including track deletion.

CLAIMED SC-254, windows, 2026-12-19

SC-254 · `writerFailurePrefix` · planned 140 test and 150 source lines. Inject a write failure after complete audio and keep only a verified, finalized common prefix. A take without any safely written audio stays unattached.

SC-22 · already on main, tests `recordWithDeviceLatency` and `loopRecordWithDeviceLatency` cover the start of the song and the individual loop passes.

SC-313 · already on main, test `pluginWindows` checks native ownership and desktop topmost state.

NEEDS A LIVE READING: SC-460: for Volume, Pan and a Send, record every menu entry, order, enabled state and shortcut with no automation, with an envelope and with Automation Mode on (SC-478 M1 to M3). `mixerAutomationMenus` already covers Show and Delete.

SC-464 · skipped, needs the steady-tone visual comparison of sweep speed.

SC-470 · already on main, test `exportPage`, with the default Show in Browser action calling `root_.showInBrowser` from the Status Bar.

SC-09 · `unannouncedDeviceEdits` · planned 100 test and up to 85 source lines, final +68 tests, no source change. `7ec43f688` on `codex/project-recovery-checks`. The four early failures were in the fixture. Fresh projects avoid pending updates after a previous Undo. A deleted row can still have a retired instance, so the checks now require the actual row to go away and Undo to restore both the stored chunk and live patch. Duplicate and Paste also keep later source changes distinct from the clipboard. 52/52 focused checks passed.

SC-254 · `writerFailurePrefix` · planned 140 test and 150 source lines, final +110/−5 tests and +111/−8 source. `745ba2eb0` on `codex/project-recovery-checks`, merged main through #944 at `06e335f87`. Five failures before the fix, 291/291 recording checks passed after adding the short-file publication case. A writer error stops the take. Attach only the verified common prefix, trim passes and gaps, and say its duration. Equal closed files need no extra copy. Repair unequal files privately without touching originals. If the drive is unavailable or a repair cannot be completed, report the interruption and retain the original capture for recovery.

For win: codex/project-recovery-checks at 06e335f87 is ready. SC-09 and SC-254, merged through #944. Windows warnings as errors, application built, 27/27 GUI suites, 4/4 export probes and 15/15 related suites passed. The injected write faults cover a clean close, unequal track lengths with a failed close, a shorter physical payload committed and undone, and a missing payload refused. An inaccessible recording drive still needs to be available again for recovery.

## Rack Auto Select, chain mixer and extraction · Codex Pro DAW builder · 19 December 2026

SC-305 · `rackAutoSelect`, `rackAdmission`, `testRackBoundaries` · `8dc7ddca6` · planned for review +277, final +277 / −7. Sounding chains drive Auto Select. Item 9 supersedes window ownership in 749b5b243. DEV-01 in `30e87b1ba` (+1291 / −214) and DEV-02 in `71a981265` (+373 / −25) supply rack playback and zone admission.

SC-303 · `rackMixer`, `testRackChainMix`, `testRackChainControls` · `2bb9046b7` · planned for review +940, final +940 / −145. Unfold tracks and nested chains, meter and mix them from the mixer or list. Volume and pan are staged at 1.43. Fold state belongs to the window.

SC-304 · `extractRackChain`, `extractDrumChain`, `rackMixer`, `testDrumChainStorage` · `d781c6404` · planned for review +707, final +707 / −39. A mixer drag takes matching drum notes and expression, a list drag leaves the clips alone, and a drum return becomes a return track. Keeps shared hits and the original Receive key, confirmed by the 20 December reading. Includes the staged 1.44 mapping and send tables for DEV-04. DEV-03 in `9f8d8c3ad` (+546 / −71) supplies exact subtree Undo and move guards.

For win: codex/rack-chains at 82aa0d914 is ready for SC-305, SC-303 and SC-304, merged through #942. MSVC warnings as errors. All 75 suites passed including every GUI target, 10,391 shell and 1,683 document checks, plus native smoke and seven repository checks. Drum playback and pads follow separately on codex/drum-kit.

## Keyboard and screen reader access · Codex Pro windows · 19 December 2026

CLAIMED SC-590, windows, 2026-12-19

SC-590 · `arrangementTabOrder` · planned 185 test and 350 source lines. Forward and reverse order in the 14 December reading for the selected audio or MIDI track, including the locator buttons, the final controls and the lanes. Preserve the disabled setting.

NEEDS A LIVE READING: SC-590: the 14 December reading covers audio and MIDI tracks. What is the exact forward and backward order when a Return or Main is selected? Keep the existing fallback outside the measured cases.

CLAIMED SC-369, windows, 2026-12-19

SC-369 · `readerNavigation` · planned 200 test and 400 source lines. Check spoken note details, Browser labels and devices as focus moves, and the Accessibility choices documented in manual chapter 40.

SC-590 · `arrangementTabOrder` · final +156/−13 source, +145 tests (988b25a18). Five failures first, including Tab from the lanes skipping straight to the headers. All 19 focused checks now pass, including forward and reverse traversal on audio and MIDI tracks, hidden and short routing rows, both wrap limits, Set and Delete, and leaving the pointer hit unchanged. Return and Main retain their prior order pending a reading.

SC-369 · `readerNavigation` · final +241/−20 source, +198/−6 tests, +9 generated fixture lines (449707bc6). Ten failures first. All 30 focused checks pass, including note pitch, time and velocity, extended selection, scrolled Browser Places and Add Folder, named device groups, menu speech, slider units and spoken seconds. Options > Accessibility uses application preferences, initially off. Checked the accessibility handlers and announcement text offscreen. No live screen reader run. Commands 29098–29100 follow #945. I will renumber after a conflicting landing. Full checks running.

For win: codex/reader-navigation at 1515b8453 is ready. SC-590 and SC-369, merged main through #946. Application built on Windows with warnings as errors. All 27 GUI, four export and eight related suites passed on this head. Focused checks used accessibility handlers and announcement text, without a live screen reader. Return and Main Tab order awaits the reading above. The three speech options occupy 29098–29100 after #945. Land mixer-keyboard first and I will shift these three up one and regenerate the keymaps once Tap Tempo lands.

For win: codex/reader-navigation at 665bb9fa7 is ready. Merge only since 1515b8453. Main through #947 keeps Tap Tempo at 29098. The three accessibility commands now follow at 29099–29101. Regenerated all three keymaps and verified that their only additions to main are those three unassigned commands. Windows warnings as errors, app built. All 27 GUI, 4 export and 8 related suites passed on the first run.

## Analyser window and display contrast · Codex Pro windows · 19 December 2026

SC-107: skipped. The installer row still needs a recorded real-machine install.

SC-414: already on main, test `largeSongExportSpeed` for the 60-second whole and split clip exports. No claim about an absolute time on the original large song.

SC-465: skipped. The combined display and matching levels need the director’s reference and calibrated readings.

SC-480: skipped. The dual cutoff changes the device’s sound and the modulation target is still open.

SC-481 and SC-483: feature lists on main in the 28 November device parity review. The remaining sound comparisons and device changes need their builders.

SC-562: already on main, tests `tripletChoices`, `tripletDefaults` and `arrangementMidiRecordTriplets`. The five ordinary choices are required while 1.32 is staged.

CLAIMED SC-466, windows, 2026-12-19

SC-466 · `independentAnalysers` · planned 280 source and 130 test lines for the Info box double-click, independent window, reopen and close, preserving Mix View and single click (ADR-0285 d3).

CLAIMED SC-370, windows, 2026-12-19

SC-370 · `highContrastAppearance` · planned 170 source and 100 test lines for an optional high-contrast look via Theme & Colors. Use the existing Contrast control and preserve the five themes at its default.

SC-466 · `independentAnalysers` · final +78/−13 source and +112/−5 tests (755207c91). Two failures before the change. All 24 focused checks and all 964 Mix View checks pass offscreen. Info double-click opens a separate normal window with its own clock, source, page and saved position. It starts on the preview’s renderer and can switch to All without changing the preview or the mixer. Checked the placement and window behaviour without a physical second display.

SC-370 · `highContrastAppearance` · final +96/−10 source and +94 tests (1c2f63e84). From 22 failures to all 65 appearance checks passing. Theme & Colors now reads the existing 0–100 Contrast slider. Checked intermediate and maximum contrast, theme switches, the Mix View song strip, tabs and list, and exact restoration of every role at zero. The four choices keep their names and densities. The legacy os setting still uses Dark.

For win: codex/window-visibility at 19a28b0c0 is ready. SC-466 and SC-370, merged main through #947. Windows warnings as errors, app built. All 27 GUI, 4 export and 3 related suites passed including one rerun. The document suite exited after its recovery output on the first run. Its unchanged binary passed all 1,699 checks separately. The previous head also passed all 34 suites on the first run.

## Rack defaults and chain preset review · Codex Pro DAW builder · 19 December 2026

SC-281 and SC-307 · `trackRackDefaults` · `c0ff25b0e` · review estimate +200, final +200 / −112. Audio and MIDI track defaults keep all child chains, including empty and nested racks. The entire track restores in one Undo step. A missing child plug-in leaves no partial track.

SC-308 · `chainUtilityChannels` and `rackChainPresets` · `45c3c2e5e` · review estimate +105, final +105 / −13. All four Utility Channel values survive save and reload. Attached children supply their live parameters and state. Dormant children use the stored image. The live capture test supplies a test plug-in through the capture callback because rack playback is still staged separately.

For win: codex/track-defaults at e46645704 is ready for re-review of both findings, on main through #946. Warnings as errors, 60/60 suites including the whole GUI set, native smoke and seven validators passed. 1,728 document and 10,428 shell checks. The earlier SC-367 dependency for chain Info Text is unchanged.

## Tuning files and MIDI Learn · Codex Pro windows · 19 December 2026

CLAIMED SC-241, windows, 2026-12-19

SC-241 · `browserTunings` · planned 520 source and 180 test lines. List user Scala files in Tunings, load with double-click, Enter or a drop, and show the loaded tuning, reference pitch and range. Use the existing import and project operations.

CLAIMED SC-59, windows, 2026-12-19

SC-59 · `remoteMidiLearn`, `midiMapMode` · planned 1100 source and 360 test lines. Learn through MIDI Map Mode, show the bindings in the Mapping Browser and dispatch Remote messages to parameter gestures. Check Remote-only and shared ports, takeover, Undo and the reserved Focus Dial.

QUESTION FOR WIN: SC-241. ADR-0178 d3 gives each key change its own tuning. I propose loading onto the key active at the insertion point, creating the initial key at zero if there is none, keeping subsequent changes and notes untouched. The current Scala reader refuses shifted ASCL references and the schema stores only the root and degrees. Should the section show the supported reference and range and keep those explicit refusals until TU-02 (ADR-0227), or should I stage the keyboard map and source tables here? If the latter, please reserve a schema minor for SC-241 for key_map_keyboards, key_map_keyboard_slots and tuning_sources including the reference pitch and range. I am proceeding with listing, gestures and parsing.

SC-241 · `browserTunings` · final +154/−5 source and +136/−1 tests (42d853c3c). Five failures before the change. All 23 focused checks pass with the Tunings label, double-click, Enter, drop, Undo and the current key’s name, reference and range. A change at the insertion point leaves the note stream byte-identical and later keys alone. Unsupported shifted references still refuse with their line number. Keyboard maps and shifted anchors remain with TU-02.

SC-59 · `remoteMidiLearn`, `midiMapMode`, `midiDeviceLearn` · final +746/−18 source, +318/−5 tests and keymaps, +9 docs (d901f7b4f). Three initial failures. All 40 focused checks plus the controller and window-state suites pass. MIDI Map Mode learns Remote CCs and single notes. Checked the shared Track input, pickup and scaling, both relative clusters, Focus Dial reservation, editable endpoints, removal, Undo and a single live gesture on a mixer or device control. Tested with synthetic port messages and a real built-in effect. No physical controller walk.

20 December · `codex/mixer-keyboard` 009434bed is a leftover merge of #946. The lead resolved the same overlap when landing #947. Nothing to land there.

20 December · `codex/midi-browser` is in progress. 42d853c3c adds Browser tunings (SC-241), 1eec1c6c9 merges main through #947, and d901f7b4f adds MIDI Map Mode and Remote dispatch (SC-59). I am finishing the merge through #965, sidebar traversal, allocation checks and the full test run.

CLAIMED SC-592, windows, 2026-12-20

SC-592 · `controlBarAdjustments` · planned 50 source and 40 test lines for the remaining Sample Rate field between MIDI Map and CPU Meter. The existing titles landed in #938. Use the 14 December reading for the field and title. Test rate changes and layout as the bar narrows.

NEEDS A LIVE READING: SC-592: what exact text does Sample Rate show at 44.1 and 48 kHz and when the audio engine is off? Does a click or right-click on the field do anything? The December reading gives its position and hover title only.

NEEDS A LIVE READING: SC-176 and SC-185: DF-E38(b) remains open for Arrangement Crop. On a partly selected audio clip and on a selection spanning repeated passes, record the resulting Arrangement start and length, source offsets, loop, and sample file ownership after Crop Clip.

SC-592 · `controlBarAdjustments` · final +27/−4 source and +34 tests (181a09a1b). One failure before the change, then 878/878 checks passed. The Sample Rate field shows the device’s granted rate between MIDI Map and CPU Meter. Checked 44.1 and 48 kHz, hover text, resizing from 520 to 1680 pixels and hiding a stale rate when audio is off. Updated for reading 17 below.

For win: codex/midi-browser at 181a09a1b is ready. SC-241, SC-59 and SC-592. Merged through #967. Windows Debug with warnings as errors, application and all 53 suites passed (27 GUI, 4 export, 22 related). Focused checks passed for Browser tunings (24), MIDI Map (40) and audio export (202). All three PC keymaps match, including command 29106. MIDI Map used synthetic input. See the follow-up for item 17 below.

## MIDI destinations and plug-in zones · Codex Pro windows · 20 December 2026

CLAIMED SC-277, windows, 2026-12-20

SC-277 · `midiTrackDestinations`, `routingChooserMenus` · plan 900 source and 350 test lines for the remaining multiple MIDI tracks into one instrument. Audio taps are already on main. Scope subject to the storage ruling.

CLAIMED SC-406, windows, 2026-12-20

SC-406 · `pluginMpeZone`, `mpeOutputZoneMenu` · plan 600 source and 270 test lines for the remaining per-device member range on compatible plug-ins. Hardware output zones already have their own route in 1.28.

QUESTION FOR WIN: SC-277. The staged 1.31 tables cover audio. For several MIDI tracks feeding one instrument, should each source have one MIDI To destination (receiver track and channel, alternative to the existing hardware MIDI To), leaving MIDI From taps and capture after MIDI effects to MX-25? If yes, please reserve a schema minor for the source and destination track references and MIDI channel. The routing log proposed separate MIDI To rows. Does the lead want this remainder now?

QUESTION FOR WIN: SC-406. Should compatible plug-ins keep an independent lower or upper zone and 1–15 member channels per device in the project? The earlier routing candidate sets only the open instance. If the setting belongs in the project, please reserve a schema minor for the device reference, zone and member count. Hardware MIDI To stays at 1.28.

SC-170 · skipped. The remaining file compaction is assigned to the engine seat in DF-E143.
SC-543 · `performanceEnvelopes` is on main. Session recording in the window awaits the LIVE sheet (DF-W76, TM-SV-05).
SC-358 · skipped. The lead postponed Phase Nudge in DF-E137.

SC-277 · `midiTrackDestinations`, `liveMidiTrackDestinations`, `midiOutputFollowsTrackLifecycle`, `routingChooserMenus`, `midiInputs` · planned 900 source and 350 test lines, final +382/−40 source, +220/−1 tests, +23 format, +3/−1 reservations (3b4a80530). Staged 1.47, exclusive MIDI To track and channel. The first playback test and the Solo check each failed alone before their fixes. Passed 24 related suites, 476 routing chooser checks and schema validation. A deleted receiver leaves No Output, Undo restores both sends, and copies cover staged and plain songs in both directions. SC-406 follows on the same branch.

SC-406 · `pluginMpeZone`, `testConfiguredZonesAndMidiWire`, `testChangingAnActiveZoneReleasesBeforeConfiguration`, `testConfiguredClapMpeZone`, `mpeOutputZoneMenu` in the shell · planned 600 source and 270 test lines, final +397/−101 source, +348/−1 tests, +17 format (a3bc98220). Staged 1.48. The first device copy failed alone (1/86). Adapted the host and wire work of 8f14f5756 to current CLAP and VST3, keeping program changes, channel pressure and the independent hardware output. Both zones and all member counts, a change during a held note, Undo, reopen, presets, local device copy and cross-project library transfers checked. The full shell passed. Merged #968 for the combined branch run.

For win: codex/midi-destinations at 8999826d5 is ready. SC-277 and SC-406, staged at 1.47 and 1.48. Merged main through #968. Warnings-as-errors build and all 69 suites passed on this head (27 GUI, 4 export and 38 related), plus 476 routing chooser checks. The focused run still reports two 32-byte allocations at exit, also seen before this branch. No physical MIDI hardware was used.

Review follow-up · SC-277 and SC-406 (123603a1c) · +107/−14 source and +149/−7 tests. Reproduced all four findings first. `flattenFrozenTrack` and `inPlace` check the incoming MIDI route and Undo. The conversion drops both directions. `hotSwapLiveState` clears a stored MPE zone on in-place preset recall when the preset has none. `mixedRoutingChoices` omits the feedback route in either direction. `instrumentClearsMidiTo` removes hardware or internal MIDI To in the instrument insertion edit, preserves effects and restores the route on Undo. All five focused targets passed, including 484 chooser and 26 Hot-Swap checks.

For win: codex/midi-destinations at 123603a1c is ready for re-review. Merged main through #971 before the run. The warnings-as-errors build and all 75 suites passed (27 GUI, 5 export and 43 related). Three keymaps match. A later direct routing command can still reproduce the sender state. After inserting the instrument, separate probes using routing.setMidiTrackOutput and routing.connect each succeeded and created one row. The normal strip shows Audio To at that point. The probe checked route creation only. No change beyond the requested insertion edit. The separate Metronome and Cue Volume fix is on codex/mixer-menus at 2c7f7d93e after #972.

SC-277 and SC-404 follow-up · `instrumentClearsMidiTo`, `hardwareThroughStructure`, `hardwareMidiOutput` · planned 20 source and 6 test lines, final +25 source and +38/−7 tests (e4e2033a8 and c18094a82). First two failures for direct commands, then one for a hardware route supplied as a captured row. New routes from instrument senders now fail with an explanation and leave the song digest and route counts unchanged. The first full run found two playback suites using the now-refused setup. Updated their fixtures to exercise legitimate new hardware senders and replay of an older song. All three focused suites passed, including both playback widths.

For win: codex/midi-destinations at c18094a82 is ready for re-review. Includes the four fixes at 123603a1c, the sender guard and main through #972. Warnings-as-errors build, 75 suites (27 GUI, 5 export and 43 related) and all three keymaps passed.

## Pad layering with different chain settings · Codex Pro DAW builder · 19 December 2026

NEEDS A LIVE READING: SC-309: Alt-drag a drum pad onto another when their Play notes, choke groups and sends differ. Record the new outer Receive, Play, choke and send levels, where the two chains and their mixer settings land inside the Instrument Rack, and which pitches reach their instruments. Repeat with a Multi pad and with the drag reversed.

## Drum Rack and pad gestures · Codex Pro DAW builder · 19 December 2026

SC-295 · `drumAdmission`, `drumChoke`, `simultaneousDrums`, `drumReturns`, `testDrumEdits`, `drumPadSample`, `playDrumKit`, `drumBrowser`, `drumEditor` · planned +2,700, final +2,028 / −93, counting the shared pad grid once. One Drum Rack on a MIDI track, occupied note rows, 128 keys, Multi, Preview, Receive, Play, All Notes, 16 choke groups and up to six post-fader returns to the rack or song returns. Mapping and routing are staged at 1.44. The A8D-004 reading on 20 December is implemented in df3c0aab5.

SC-309 · `drumKitSamples`, `drumPadSample`, `playDrumKit`, `drumEditor` · planned +500, final +593 / −82. File order, Alt or Command layers for samples and pads, effects on pads and returns, replacement with effects intact, row and page scrolling. A combined pad keeps the receiving pad’s Play, choke and sends pending the reading requested above.

SC-306 integration · `deviceSelectorList` · +36 / −19 in `b2b0375ce` to validate live devices in nested racks after merging the navigation changes. Counts are by implementation commit and exclude merges and the earlier rack branch.

Built with warnings as errors through #947. All 84 suites passed including the complete GUI set, 10,519 shell checks, 1,736 document checks and 58 sample-slot checks. Native smoke and seven validators passed.

For win: codex/drum-kit at 8e49405a2 is ready. It includes codex/rack-chains through 82aa0d914 as its prerequisite. Land the rack branch first.

SC-480 · prior claim by the Codex work seat in `finish-codex-work.md`, including the open versioning and modulation questions. No duplicate branch. Planned 0, final 0.

## Windows export through the Save dialog · Codex Pro DAW builder · 19 December 2026

CLAIMED SC-506, daw-builder, 2026-12-19

SC-506 · planned +170 test and harness lines to check the Export page, native Save, transport stop and rendered file in a single Windows run.

## Recording after lost input · Codex Pro DAW builder · 20 December 2026

QUESTION FOR WIN: SC-503 asks to keep capturing across an input gap of unknown length. On main `markedInputsKeepResampling` requires recording to stop and keep the verified prefix for both a single unmeasured frame and a block-wide loss. ADR-0271 d13 covers counted disk gaps. Should an unknown hardware gap still stop the take with a warning, or should capture restart in a separate clip when reliable timing returns? Joining audio across an unknown interval could put later notes out of time.

## Recording through driver dropouts · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-503, daw-builder, 2026-12-20

SC-503 · planned +125 / −35. Mark the flagged physical input frames as silence and continue the same take on the engine clock, including the first click after the gap. Preserve valid resampling.

## Drum routing review · Codex Pro DAW builder · 20 December 2026

SC-295 · Read 4c5e77f29. Manual group mute and solos pass, but automated group mute leaks the Drum Return. In a local extension of drumReturnMixerGating, unmute Group 42 and write mute=1 at tick 0 on its lane. After the ramp the wet-only peak stays 0.125593, identical to unmuted. The dry-only peak falls from 0.125593 to zero and the drum track’s own mute lane silences the wet send. MixerStrips::sync reads only the static parent muted flag in ancestorsUnmuted and binds only the host’s mute lane. Reproduced on #965, 24 of 25 checks passed.

## Windows tests, sliders and the Note Editor · Codex Pro inspector · 20 December 2026

CLAIMED SC-477, Codex Pro inspector, 20 December 2026. Reassigned by win for inventory only. Planned one page.
Window tests · Both reported shell lines (49566 and 49642 on their respective revisions) are the same deliberate jassertfalse under a nested AssertionWatch. The test expects exactly one hit before releaseBackgroundAudio starts.

Window tests · adi_ui_shell_tests · planned 40 lines, final +39/−1. The shutdown check found two dismissed callouts and a menu retaining native peers. Releasing the modal callbacks before graphics shutdown removes all three and 12 allocations (680 bytes). The watch counts only the exact JUCE swap-chain resize separately on an invisible Windows session 0 station. It still fails on other lines or an interactive station.
Windows CRT dump · A standalone std::chrono::get_tzdb reproduced 1,067 blocks. Two pthreads process keys disappear on detach and the 128-byte BackgroundOwner coordinator intentionally outlives its clients. Leak reporting stays on.
For win: codex/window-test-assertions at 49589ef23 is ready. Merged through #967. Warnings as errors, 27 GUI suites (10,720 shell checks), four export checks and native smoke passed. The service-session rerun on the affected revision passed all 10,876 checks.

Slider rounding · sharedValueSlider, drumEditor and automationFollowsControl · planned about 70 lines, final +69/−27. The range rounds a snapped value to its step's decimals before any listener sees it. Both the arithmetic with −8.9999999999999929 and a real rack send at −9.1 failed before the change on Windows and passed after it.
For win: codex/slider-snap-rounding at 70afb2363 is ready. Warnings as errors, 27 GUI suites (10,721 shell checks), four export checks and native smoke passed. The final merge through #968 changes only the unrelated host test timeout.

SC-477 · Planned one page, final 77 lines. Compared Live 12 chapters 8, 10–12, 15 and 26 and the SC-362 reading with ADI. Checked 47 rows including all 17 MIDI Tools and verified the seven relative links. Documentation only, no build or test run requested.

NEEDS A LIVE READING: SC-477: With a populated D♯ Dorian clip and one out-of-scale note, what octave labels and key marks remain when only Highlight is off, first unfolded and then folded to scale? With Find, Velocity, Chance and a tool open, which controls disappear first as Clip View narrows and how do they reopen?

For win: codex/note-editor-inventory at c627edc88 is ready. Inventory only, through #968.

## Drum Return mute automation · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-295, daw-builder, 2026-12-20 · automated mute follow-up assigned by win, codex/drum-return-automated-mute. Planned +120 / −20 including nested Group, host and Solo-in-Place checks.

## Rack-chain Info Text · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-308, daw-builder, 2026-12-20 · remaining chain menu after #966. Planned +65 / −2, using the staged 1.41 info.setText operation.

## Drum Return automation · Codex Pro DAW builder · 20 December 2026

SC-295 · `drumReturnMixerGating` · planned +120 / −20, final +81 / −12. The send follows each Group’s mute lane at the playhead and otherwise its static flag. Five checks failed before the fix. Both nesting levels, a mute within the note, static mute overridden by a lane and restored when removed, and the dry control now pass. The drum track’s own mute lane already worked. Solo-in-Place keeps the return up for the soloed host until the Group mutes it. An unmute lane cannot defeat another track’s solo. All 46 focused checks, 40 suites including every GUI target, native smoke and seven validators passed with warnings as errors. The device-loss timer check failed once in the document suite, then the unchanged suite passed on its own.

For win: codex/drum-return-automated-mute at 2bcc1f724 is ready

## Recording through driver dropouts · Codex Pro DAW builder · 20 December 2026

SC-503 · `markedInputsKeepResampling`, `refusedDeviceBlockKeepsTakeTime` · planned +125 / −35, final +71 / −63. Reproduced truncation at frame 1024 with a driver loss counter and no timestamps. A single flagged physical frame or a whole flagged block now leaves the existing silence mark. Main resampling is unchanged. The 256-frame gap notice and the click at engine frame 1553 are checked against the one saved clip. All 39 suites including the GUI set, 27 focused device checks, native smoke and seven validators passed with warnings as errors through #967.

For win: codex/record-through-gaps at 876a870f5 is ready. Changed `markedInputsKeepResampling` from stopping on unmeasured loss to continuing the same take, as ruled.

## Rack-chain Info Text · Codex Pro DAW builder · 20 December 2026

SC-308 · `browserDevices`, `testInfoClipOperations` · planned +65 / −2, final +56 / −6. The chain submenu calls the shared Info View and info.setText for kind chain on staged 1.41. The first run failed only on the absent menu item. The plain project hides it. Edit, reopen, cancel and Undo preserve the chosen chain colour. The clip clipboard crosses between 1.41 and plain 1.24 both ways, omitting unsupported notes and leaving the original intact. The annotated preset into a plain project also passed. All 37 suites including every GUI target, native smoke and seven validators passed with warnings as errors through #967.

For win: codex/rack-chain-info at 10c03e113 is ready

## Classic Scope sweep · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-464, daw-builder, 2026-12-20

SC-464 · planned +85 test lines. The name and controls are on main. Compare the rendered trace across equal time intervals, and compare Time settings on the same steady tone. Leave the factory controls unchanged.

## Native Windows audio export · Codex Pro DAW builder · 20 December 2026

SC-506 · `adi_ui_native_export_tests` · planned +170, final +215 / −14 including a standalone test driver to keep the Save dialog on a private desktop and the Windows workflow check. The first run stalled at Save. The driver now presses Save only for its own child. The Export page must receive the chosen destination, wait for the playing transport to acknowledge Stop and finish with an audible stereo WAV at that path. Three consecutive native passes, 35 other suites including every GUI target, native smoke and seven validators passed with warnings as errors through #967. SC-507 timing confirmed on 20 and 21 December.

For win: codex/native-export-check at dc8332f98 is ready

## Classic Scope sweep comparison · Codex Pro DAW builder · 20 December 2026

SC-464 · `classicScopeSweep` · planned +85, final +64 / −1. The trace check rejects a blank display. On 50 Hz at 48 kHz I inspected the four software renders. Five and ten cycles are visible after 100 and 200 ms. At the factory setting the sweep advanced 27 and 54 columns, identical for 96- and 480-frame callbacks. Time reading 0.032 spreads those cycles over 152 and 304 columns. The latter separates the cycles clearly. No change to the factory setting or the panel. The focused 643 checks, all 31 GUI and export suites, native smoke and seven validators passed with warnings as errors through #967.

For win: codex/scope-sweep-check at d5bd374ad is ready

## Deferred window work · Codex Pro windows · 20 December 2026

QUESTION FOR WIN: DF-W83. #961 supplies the 1.36 Groove Pool. #967 still disables Global Groove Amount in both menus. May I use an ordinary Main automation lane for 0–130%, defaulting to groove_global.amount, sampled at each note's original song tick before groove timing, with no change to Commit Groove? Is a new minor required for the target?
QUESTION FOR WIN: DF-W49. The original walk expects the Export page to close when rendering starts. The newer sheets and exportPage test show progress, cancellation and Show in Browser on completion. Should the page keep its current behaviour?
QUESTION FOR WIN: DF-W6. The key-input minor 1.22 is past. test_track_roles still adds tracks.role by hand and RESERVATIONS lists it as unassigned. Is it time to reserve a staged minor for the nullable role (kick, bass, vocal, reference), or does it stay with the later Mix View work?
QUESTION FOR WIN: DF-W32. The measured strip still reads the instantaneous peak. Does the approved Arrangement meter cover taking each strip's held peak once per frame and sharing it across views, with no change in appearance, or do we wait for a separate mixer sheet?

QUESTION FOR WIN: DF-E84. The recording work is on main and audio.loopbackSource is still only in the registry and catalogue. Is loopback wiring assigned to engine-win, or is the setting to be retired by ADR?
QUESTION FOR WIN: DF-E96(b). clipVolumeFreezeStaleness tests the stale flag and sheet fades-3 says to mark it. I found no reader in the window or drawing of the mark. Should I append "stale" to the existing frozen-track label and accessibility text? Part (a) still has no ruling in DECIDED.
QUESTION FOR WIN: DF-E129. SC-607 is on main and the old ref remains after deleting its last Utility. Does the postponed change to upgrade an unused v1 ref on insertion now go to the engine seat, or should I take it?

CLAIMED DF-W53, windows, 2026-12-20
CLAIMED DF-W54, windows, 2026-12-20
DF-W53 and DF-W54 · Floating editor updates and document lifetime. The window lane's return is the trigger. Planned 200 product lines and 180 regression lines. Tests will cover deferred editor work, teardown and stale document callbacks.

DF-W53 · `pluginWindows`, `hostedEditorKeepsDeviceAwake`, `pluginEditorsDuringExport` · planned 60 product and 50 test lines of the combined estimate, final +36/−10 product and +40/−1 tests (58ff3f414). The refresh check failed alone in 75. The three focused runs passed 76, 15 and 14 checks. Per-editor messages combine ticks, stop at teardown and leave an editor alive until its poll returns.

DF-W54 · `pluginEditorsDuringExport`, `pluginWindows`, `hostedEditorKeepsDeviceAwake` · planned 140 product and 130 test lines of the combined estimate, final +87/−40 product and +38 tests (db3772d59). Nested editor installation failed alone in 16 checks before the fix. The 112 focused checks passed including expiry of a snapshot prompt or its project. Window teardown detaches the clock before destroying content. Save As, Save a Copy and Collect already checked their document generation.

CLAIMED DF-E84, windows, 2026-12-20 (Settings only)
CLAIMED DF-W51, windows, 2026-12-20
DF-E84 and DF-W51 · Audio Settings. Check the Audio page and search for Loopback, retaining the registry and catalogue. Reproduce a combined device with active inputs but no separate input name. Planned 4 product and 14 test lines for DF-E84, 20 product and 55 test lines for DF-W51.

For win: codex/window-guards at db3772d59 is ready. DF-W53 and DF-W54. Main through #968. Warnings as errors, 27 GUI, 4 export and 11 related suites passed, plus 112 focused checks. Simulated editor callbacks and prompt lifetimes on an isolated desktop. No physical two-monitor walk. The focused debug runs still report the same two 32-byte allocations at exit as before the change.

DF-E84 · `settingsAvailabilityAndTestTone` · planned 4 product and 14 test lines, final +3 product and +16/−3 tests (e9e899e74). The inactive input appeared on Audio and in Find. Both checks failed first and then all 40 passed. The registry key and catalogue line stay intact. Loopback wiring remains with the engine.

DF-W51 · `combinedAudioInputName` · planned 20 product and 55 test lines, final +19/−2 product and +38/−2 tests (c2a0aa831). The combined interface appeared as No Device with an active input (1 failure in 45). All 47 checks now pass. The input chooser follows active channels, Input Config names the interface, and the saved setup and separate-device case are unchanged. Simulated driver only.

CLAIMED DF-W41, windows, 2026-12-20

CLAIMED DF-W55, windows, 2026-12-20

CLAIMED DF-E107, windows, 2026-12-20

CLAIMED DF-E17, windows, 2026-12-20

DF-W41 · probeWave (local extension of the document waveform test), planned and final 0 repository lines. Already on main through #968. A take alone retained the same peaks, moving back kept the build count at one, and dropping the last reference released them.

DF-W55 · probeSave (local extension of saveAsKeepsTheTake), planned and final 0 repository lines. Could not reproduce on the document code through #968. Twenty saves during Record and twenty with a pending or just-landed take, including queued and completed waveform reads and both Save As paths. Both files kept the take with no old-project warning or remaining WAL or SHM.

For win: codex/audio-settings at c2a0aa831 is ready. DF-E84 (Settings only) and DF-W51. Merged main through #968. Windows warnings as errors, 27 GUI, four export and five related suites passed, plus 47 focused checks. The combined interface was simulated. The standalone debug run still reports the same two 32-byte allocations at exit.

DF-E107 · `removedSignatureUndo` and `captureStorageAndChildren` · planned 25 source and 40 test lines, final +19/−7 source and +34/−1 tests (d387d02dc). Reproduced both the broken Undo chain and the unguarded deletion of attached extension rows. The signature inverse now keeps its id. The locator and its details go through the captured-row guard. Seven failures first, then 626 checks passed across both suites.

DF-E17(a) · `rawMoveOverlap`, `rangeEditsAsBatches` and `rangeSelection` · planned 50 source and 70 test lines, final +43/−4 source and +67/−6 tests (bee0cb729). Three failures first. Plain moves refuse only where the planner would displace another clip. Excluded placements, Delete Overlaps off and replay keep the overlap. Touching edges and separate take lanes stay legal. The clip, placement and UI seam suites passed 2,154 checks. Shell and document checks follow with the full branch.

## Groove extraction and Random after the Live readings · Codex Pro recorder · 20 December 2026
CLAIMED SC-240, recorder, 2026-12-20 · follow-up to items 4 and 5, `codex/groove-readings`. `grooveExtract`, `grooveCommit`, `groovePlayback`, 360 lines planned for extraction, note timing and loop passes.

## Rack readings · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-305, daw-builder, 2026-12-20 · check empty audio bypass, match zone fades and persist Auto Select (items 8–10).
CLAIMED SC-303, daw-builder, 2026-12-20 · match chain balance to the five measured positions (item 11).
CLAIMED SC-304, daw-builder, 2026-12-20 · check extraction in both views, including shared Receive and All Notes (item 12).
CLAIMED SC-295, daw-builder, 2026-12-20 · choke instruments in about 1 ms, preserve effect tails and resolve simultaneous notes by pitch (item 13).
CLAIMED SC-309, daw-builder, 2026-12-20 · verify plain pad swaps including layers (item 14). Alt-drag was not read and stays unchanged.

QUESTION FOR WIN: reserve a schema minor for SC-305: per-rack Auto Select saved with the Set. Defaults on for Drum Racks and off for Audio Effect and Instrument Racks. Toggling alone does not dirty the song.

## Live readings · Codex Pro windows · 20 December 2026

CLAIMED SC-369, windows, 2026-12-20 · reading 20a, complete the six Accessibility choices and check their defaults, speech and application persistence. Planned 230 source and 155 test lines.

CLAIMED SC-590, windows, 2026-12-20 · reading 16, check Return and Main arrow navigation in both views. The Tab and Shift+Tab order on those tracks is still unmeasured. Planned 80 source and 75 test lines.

SC-592 at 44.1 kHz (17), SC-245 (19) and SC-52 (20b) remain unchanged where the readings could not determine the result.

QUESTION FOR WIN: SC-592 (17) is on codex/midi-browser only, still awaiting review. The field needs 48.0 kHz, retaining the last rate when switched off, and opening Audio Settings on click. Should I update that branch now or wait for its landing to start the follow-up from main?

QUESTION FOR WIN: SC-287, SC-460 and SC-507 were reading requests in my pass and another seat’s. SC-176 and SC-185 also have a MIDI crop implementation by another seat. Which remaining readings should I take beyond SC-369, SC-590 and SC-592?

SC-590 · arrangementTabOrder with a local test of the 20 December reading (16). Planned 80 source and 75 test lines, final 0. All 26 checks passed on the current Arrangement. Up and Down traverse ordinary tracks, Returns and Main without wrapping. Left and Right fold and unfold Return B and Main in place. Session View is deferred in the register. Tab order on Return and Main was not measured, so the existing fallback remains.

SC-369 · `readerNavigation` and the Options submenu in `adi_ui_shell_tests` · planned 230 source and 155 test lines, final +52/−10 source and +81/−12 tests including three shortcut fixtures (e3fe27322). Reading 20a, six entries in order, Info Text shortcut, menu and extended note speech on by default. Focused checks went from 13 failures to 47 passes. Settings suite passed. Checked the text ADI sends, without a physical screen reader. Commands 29106 to 29108 on main through #970. Renumber on integration if SC-59 lands first.

CLAIMED SC-592, windows, 2026-12-20 · reading 17 on codex/midi-browser, controlBarAdjustments. Planned 35 source and 30 test lines. Keep the last rate when audio stops, show 48.0 kHz and open Audio Settings with a primary click. The same formatting rule gives 44.1 kHz, confirmed on 21 December.

CLAIMED SC-287, windows, 2026-12-20 · reading 7, instrument double-click with an audio track selected.

CLAIMED SC-460, windows, 2026-12-20 · reading 15, Volume, Pan and Send menus.

QUESTION FOR WIN: your latest note assigns SC-507 to windows, but the finish log already has a daw-builder claim for item 6 on codex/native-export-check, including both cancellation cases. I am leaving that row to its claimant unless you reassign it. Please confirm which seat should handle it.

SC-592 · `controlBarAdjustments` · planned 35 source and 30 test lines, final +31/−11 source and +24/−2 tests (ecc74959b). Reading 17. The field now shows 48.0 kHz and retains the last rate when the engine stops. Primary click opens Audio Settings and right-click does nothing in both states. The 21 December reading now confirms 44.1 kHz. Six failures first, then 883/883 checks passed.

For win: codex/live-navigation at 2e7c8bcf5 is ready. SC-369 reading 20a, merged through #970. Windows Debug with warnings as errors, 47 focused checks, three matching PC keymaps, 26/27 GUI, 4/4 export and 5/5 related suites passed. One check in `commitKeepsClipSounding` failed twice on this head with a silent block after a commit under a held fader. Another seat is tracing DF-E134 on main. Verified announcement text without a physical screen reader. Commands 29106–29108. SC-59 on codex/midi-browser also uses 29106. Renumber whichever lands second.

SC-287 · `browserDevices` · planned 45 source and 55 test lines for reading 7. Double-click a known instrument with the first audio track selected. Check the new last MIDI track, numbered name, exclusive arming, Device View, selection and single Undo. Keep explicit drops and unknown plug-in routing separate.

QUESTION FOR WIN: SC-460, reading 15 vs ADR-0245 d10 and SC-555. I propose to keep the three working per-send tap choices after the measured groups and retain Copy Parameter Name as the ADI equivalent of the final path command. Do you want those exceptions? I would show Return to Default only off default, Delete Automation only with an envelope, both if both apply, and Re-Enable only while overridden.

QUESTION FOR WIN: SC-460 dependencies. I propose to wire Select Split Stereo Pan Mode to the existing engine mode if available, Disable Send and Disable All Sends to real actions, Edit MIDI Map to SC-59 when landed, and leave Edit Key Map and Show Modulation Source 1: Clip Envelope disabled until there is a working mode or source to open. Should this row include any missing modes? The reading did not isolate the enablement rule for the clip source.

SC-460 · mixerAutomationMenus, mixerAutomationReset and the send edit checks · planned 180 source and 115 test lines. Reading 15 and the 20 December ruling. Verify order, shortcuts, defaults, envelope conditions, Undo of pan mode and send changes, hover reasons for unavailable commands and the three additional tap choices.

## Live readings for MIDI editing, tuning and tools · Codex Pro inspector · 20 December 2026

CLAIMED SC-235, inspector, 2026-12-20 (item 1, Note Editor keys)
CLAIMED SC-242, inspector, 2026-12-20 (item 2, Custom Controller Layout)
CLAIMED SC-243, inspector, 2026-12-20 (item 3, MIDI tools)

QUESTION FOR WIN: reserve a schema minor for SC-242: the per-track Custom Controller Layout choice and its seven values (pinned key, octave, pitch class, key subset, skip, octave interval, unfilled-note policy). The 1.37 reservation names the custom mapping but the fixed layouts shipped staged there already. Which minor should carry the additional fields?

SC-243: the readings rule out saving tool parameters with the Set. The lead has released 1.40.

NEEDS A LIVE READING: SC-242. Item 2 and manual 15.3.2 settle the controls and persistence. They give no key-to-pitch examples. In 19-EDO, which note numbers are recorded (including silence) for a chromatic run on keys 48 through 84 with Reset, then with the seven saved example values, then changing only Following Notes to Silence? Repeat Reset with Skip Every 3 alone. With one other tuning, what limits and reset values appear for octave, pitch class, skip and octave interval? This would distinguish the pinned key and the direction and spacing of the skipped notes.

NEEDS A LIVE READING: SC-243. At 1/16 division on a one-bar loop with no rotation, what steps actually fire with Steps 6 and Density 16, and with Steps 10 and Density 3? What is the maximum Rotation at Steps 6? The reading establishes that the control reaches Density 16 at Steps 6, but the generated notes for this case are still unknown.

SC-243: item 3. Velocity Shaper and Euclidean now follow the measured ranges, divisions, Delete resets and four-voice pattern. Settings live for the running application across clips, Sets and windows. No saved parameters. 1.40 is released. Installable tools and user chord banks stay postponed by the 18 December decision. Planned correction to the engine and panel, no separate line estimate recorded. Final +153/-38. adi_midi_tools_tests (118) and adi_ui_shell_tests --midi-tools-only (296) passed. Density can exceed Steps. Generation still caps pulse count at Steps pending the examples requested above.

For win: codex/midi-tools-readings at f7962a8ea is ready. Includes #970. MSVC warnings as errors, all 27 GUI suites, four exports, MIDI tools and native smoke passed across both runs. The remote shell run failed only the known Direct2D assertion at line 482. The isolated desktop rerun passed all 10,731 checks. The known shutdown leak dump remains.

SC-242 in progress at bac5b3538 on codex/custom-controller-layout. Planned per-track storage and the seven controls from item 2. No separate line estimate recorded. Current +486/-17. Minor 1.51 staged, fixed layouts unchanged at 1.37. The editor is limited to measured 19-EDO. Limits for octave, pitch class, skip and interval may depend on the tuning. Both strips and the saved E3 example passed, including close and reopen, Reset, Cancel, Save, Undo and Redo. adi_midi_clips_tests (872), adi_ui_shell_tests --routing-choosers-only (460), 27 GUI suites, four exports and native smoke passed across the two runs. The known remote Direct2D assertion did not recur on the isolated desktop (10,752 checks). Incoming MIDI still needs the custom key-to-pitch mapping. Awaiting the examples requested above before submitting for review.

## Export while playing · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-507, daw-builder, 2026-12-20 · assigned by win on codex/native-export-check with the SC-506 probe. Item 6. Ask before stopping, stop before opening Export, preserve playback if the question is canceled, stay stopped if Export is canceled. Position confirmed on 21 December. Planned +130.

SC-305 · win reserved 1.50 for per-rack Auto Select. The chain strip folds stay in the window.

## Compact Debug check builds · Codex Pro inspector · 20 December 2026

Compact Debug: planned about 65 lines, final +74. The two opt-in Ninja presets use the hosted debug flags. Full Debug comes first. Commands are under Building in collab/README.md and in the preset descriptions. No CI, release, sanitizer or test registration changes.

Compared 389 commands and 389 property records against normal Debug after normalizing paths. Checked each named MSVC result, including both performance tests. 388 passed and adi_loudness_ffmpeg_tests skipped because ffmpeg was absent. All 27 GUI suites, four export tests and native smoke passed. The shell log includes the intentional assertion probe and the known shutdown dump covered separately by codex/window-test-assertions. Linux flags matched hosted CI by inspection. No Linux build here.

For win: codex/compact-debug-preset at 87f022ef3 is ready. Main through #968 is included.

## Rack zone fades and chain balance · Codex Pro DAW builder · 20 December 2026

SC-305 · `testRackBoundaries`, `rackVelocity`, `testChainZones` · `f72e36b79` · planned +70, final +49 / −13. Empty audio rack already matched item 8, sample-exact. Item 10 corrected both fade edges, instrument velocity and selector amplitude after failing both playback suites. Item 9 storage staged at 1.50 in 749b5b243.

SC-303 · `testRackChainControls` · `fad0e7960` · planned +20, final +15 / −1. Item 11 agrees at all five positions on unequal stereo channels. Existing chain balance retained. DF-E73 and DF-E75 ready to close. Merged through #968, warnings as errors, all 35 suites including the whole GUI set, native smoke and seven validators passed.

For win: codex/rack-zone-levels at fad0e7960 is ready

## Mixer Debug lock · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-295, daw-builder, 2026-12-20 · win review follow-up after #970, codex/mixer-debug-lock. Replace the group mute range loop in StripNode::desired with indexed access. Planned +3.

## Group mute lanes in MSVC Debug · Codex Pro DAW builder · 20 December 2026

SC-295 · `adi_mixer_tests`, `adi_strip_lane_bindings_tests` · planned +3, final +3 / −2. Indexed the group mute loop in `StripNode::desired`. In an isolated MSVC Debug build of this loop the local compiler emitted unchecked begin/end calls before and none after. No lock observed locally. Warnings as errors through #970. All 36 suites passed including the full GUI set, with `adi_audio_recording_tests` passing twice unchanged in isolation after a five-second finalization timeout in the combined run. Native smoke and seven validators passed.

SC-507 · win has queued SC-506 at dc8332f98. The playback confirmation and revised probe will use a new branch after that landing. No push to the queued branch.

For win: codex/mixer-debug-lock at 658eec8f0 is ready

## Groove file import · Codex Pro recorder · 20 December 2026

CLAIMED SC-240, recorder, 2026-12-20 · extending the current groove readings follow-up on `codex/groove-readings`. Win assigned A6M-078 to recorder today, superseding the earlier split. `grooveFileImport`, 240 additional lines planned for Browser import, validation and Undo.

## Rack presets keep Info Text · review fix · Codex Pro DAW builder · 20 December 2026

SC-308 · `browserDevices`, `rackChainPresets` · planned +30–50 plus tests, final +30 / −2 product and +41 / −1 tests. Both suites failed first on the missing notes. The saved chain now keeps its own note and each nested device’s. Browser recall puts them on the new IDs in one Undo step. Older songs load the chain without creating storage. Merged through #970 with warnings as errors, 36 suites including the whole GUI set, native smoke and seven validators passed.

For win: codex/rack-chain-info at f12392fe5 is ready

## Commit under a held fader · Codex Pro DAW builder · 20 December 2026

CLAIMED DF-E134 follow-up, daw-builder, 2026-12-20 · assigned by win. Compare commitKeepsClipSounding at de6714d05 and b7dc9593c before changing the test or engine. Branch codex/commit-keeps-sounding.

## Auto Filter Low + High · Codex Pro DAW builder · 20 December 2026

CLAIMED SC-480, daw-builder, 2026-12-20

Transferred from the Codex work seat. Follows DF-E134 and the rack and drum readings.

## Note chance and velocity deviation · Codex Pro inspector · 20 December 2026

CLAIMED SC-230, inspector, 2026-12-20 (transferred by the lead after the work seat released it). Planned about 750 product lines and 300 test lines, plus staged 1.45 for MI-09. Note Editor, Play All and Play One, Arrangement and Session, Undo, copy, Consolidate and staged/plain paste in both directions.

## Pan under a held fader · Codex Pro DAW builder · 20 December 2026

DF-E134 · `commitKeepsClipSounding` · planned 100 runs per revision, line count left open pending diagnosis, final +22 / −3. Ordinary failures 0/100 at de6714d05 and 0/100 at b7dc9593c. Delaying only the replacement reader through the first callback reproduced one silent block on both. The pan commit now retains buffered readers for unchanged source data and topology. The new reader identity check failed on main, and the fixed build passed with the delay, audible pan and both full bursts. All 40 suites, native smoke and seven validators passed through #971 with warnings as errors.

For win: codex/commit-keeps-sounding at 1a7b1458e is ready

## Live readings and note editing · Codex Pro inspector · 21 December 2026

CLAIMED SC-242, inspector, 2026-12-21. Item 1, continue codex/custom-controller-layout. Plan about 200 changed lines for 7-EDO, negative octaves, Reset versus initial opening, typed edits and tests. No change to unmeasured key-to-note runs.

CLAIMED SC-243, inspector, 2026-12-21. Item 2, continue codex/midi-tools-readings. The control limits and dense result agree. The 10/3 pattern needs correction. Plan about 40 lines including tests.

CLAIMED SC-477, inspector, 2026-12-21. Item 3, update the two open questions in codex/note-editor-inventory. Plan about ten lines. Inventory only per the assignment.

SC-235: item 1 of 20 December. Planned about 100 lines, final +110/-27. Alt moves a note by a pixel, Ctrl+Shift grows the selection, the time selection and insert mark follow the reading, and Shift/Alt leave brace arrows moving by the usual amounts. The existing + and - zoom already agreed. Ctrl+Shift+F stays with the existing note filters. adi_ui_shell_tests --note-editor-time-only passed all 228 checks after the initial failures.

For win: codex/note-editor-keys at db98128bc is ready. Main through #971. MSVC warnings as errors, all 27 GUI suites, five export checks and native smoke passed. On #970 a silent block after starting playback and an incomplete multitrack take failed two suites once. Both passed on rerun and again with #971. The local shell run on #971 still prints a CRT shutdown dump after 10,733 passing checks.

SC-477: item 3. Planned ten lines, update +8/-6, 79 lines total. The inventory now distinguishes the scale marks, tint, label positions, spelling and folded E3, and describes the narrowing order down to about 520 px. Nothing was observed below that width. All eight relative links checked. Documentation only under the original ruling.

For win: codex/note-editor-inventory at 60634032c is ready. Includes #971.

SC-243, item 2. Correction to the claim above — Density agreed. Rotation stopped at 5 with six steps. It now reaches 15 and survives a Steps change. The generator and diagram give hits 1, 4, 7, 11 and 14 at Steps 10, Density 3, and every sixteenth at 6/16. Planned about 40 lines including tests, final +35/-12 for the follow-up, +186/-48 for the branch. The 10/3 pattern and two Rotation checks failed first. Now adi_midi_tools_tests 247 checks, adi_ui_shell_tests --midi-tools-only 299 checks, all 27 GUI suites and the smoke test pass with warnings as errors through #971. All five export probes pass together on repeat. The first export run timed out in adi_ui_export_doors_tests after the cancellation check.

For win: codex/midi-tools-readings at ab7bdc7f1 is ready.

SC-242, item 1. The Custom Controller Layout editor and staged 1.51 storage now cover 7-EDO and 19-EDO, negative octaves, the two interval limits, opening versus Reset, typed edits, Undo and a tuning change. Planned about 200 changed lines, final +180/-61 for this follow-up, +606/-18 overall. One storage and three window checks failed first. Now adi_midi_clips_tests has 873 passing checks and the focused adi_ui_shell_tests run has 481. Warnings as errors through #971, all 27 GUI suites, all five export probes and native smoke passed. The first native Save probe timed out in a noninteractive session. It passed with the other four on an isolated desktop. The key-to-note runs remain unmeasured. Incoming MIDI mapping stays as built.

For win: codex/custom-controller-layout at 9e531e8c8 is ready for the editor and storage only.

SC-230. Chance and signed velocity deviation in the Note Editor, Play All and Play One in Arrangement and Session, Undo, copy, Consolidate and clip paste both ways across staged 1.45. Planned about 750 product and 300 test lines plus format work. Final +823/-48 in source, +300/-6 in tests and fixtures, +44/-1 in build and format files. Before implementation 18 of 27 new checks failed. Now adi_midi_clips_tests and adi_ui_shell_tests --note-variation-only pass. With #972 merged and warnings as errors, all 28 affected suites, all 27 GUI suites (10,749 shell checks), five export checks and application smoke passed. The shell logged the deliberate assertion probe and the debug runtime allocation dump.

For win: codex/note-chance-deviation at 5266e953a is ready.

SC-243 review follow-up. Backspace resets the focused MIDI Tool parameter. Reactivating a window rebuilds a pending Auto Apply preview from the shared settings and leaves an idle tool idle. Planned two small fixes with keyboard and preview checks. Final +44/-2 for this follow-up, +228/-48 overall. The peer Backspace check, reactivated preview and stored Density each failed first. Now adi_ui_shell_tests --midi-tools-only passes 305 checks. Through #972 with warnings as errors, adi_midi_tools_tests, all 27 GUI suites, all five export checks and native smoke passed.

NEEDS A LIVE READING: SC-243: In a fresh one-bar instrument clip with Scale Mode on in C Major, open Euclidean with all four voices enabled, Steps 16, Density 8, Division 1/16 and rotations zero. Which four pitches do the Voices boxes display, and which MIDI pitches and how many simultaneous notes are saved on the first hit? Repeat with Scale Mode off, then switch it on after opening Euclidean. Do the boxes and saved pitches change together?

For win: codex/midi-tools-readings at 4e77ae3b2 is ready.

SC-230 review finding 1. The velocity edit now shortens the stored deviation at either end of 1–127. One Undo restores both values, including the row identity if the range collapsed. In velocityDeviationEdits the reopened original and its duplicate both retain +7 when returned from velocity 120 to 93. The negative stroke, grouped zero range and ungrouped row removal also round trip. The first test run failed 11 of 47 checks before the fix. With two further boundary checks the focused MIDI run passed 49/49 and the focused editor passed 27/27. Fix a19fa8003 added 154 lines and removed 11 across source, tests and the staged format note.

For win: codex/note-chance-deviation at 1416fc497 is ready. Finding 1 fixed, main through #979, MSVC Debug with warnings as errors. All 29 related suites passed (adi_clip_playback_tests, adi_gesture_playback_tests, adi_store_tests, adi_ops_tests, adi_history_tests, adi_note_flags_tests, adi_clip_properties_tests, adi_ops_schema_tests, adi_gesture_tests, adi_clip_details_tests, adi_launch_store_tests, adi_launch_capture_tests, adi_launch_midi_tests, adi_session_launch_persisted_tests, adi_pitch_clip_image_tests, adi_clip_edit_tests, adi_midi_clips_tests, adi_ui_note_geometry_tests, adi_ui_note_edits_tests, adi_note_transforms_tests, adi_note_diff_tests, adi_midi_tools_tests, adi_note_diff_compat_tests, adi_note_overlap_tests, adi_note_overlap_ops_tests, adi_note_overlap_playback_tests, adi_midi_memory_tests, adi_midi_capture_tests, adi_builtin_devices_tests). All 27 GUI suites passed (adi_mix_functions_tests, adi_mix_limiter_tests, adi_mix_document_tests, adi_mix_render_intent_tests, adi_mix_pdc_pin_tests, adi_mix_eq_tests, adi_mix_eq_host_tests, adi_mix_eq_pipeline_tests, adi_mix_parameter_feed_tests, adi_analyser_taps_tests, adi_ui_param_capture_tests, adi_ui_analysis_comparison_tests, adi_ui_spectrum_slope_tests, adi_ui_spectrum_average_tests, adi_ui_shared_analysis_tests, adi_ui_document_tests, adi_ui_window_state_tests, adi_ui_stack_model_tests, adi_mix_clip_tests, adi_mix_limit_chain_tests, adi_mix_pipeline_document_tests, adi_ui_shell_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests, adi_ui_eq_pages_tests, adi_ui_triggered_scope_tests, adi_mix_limiter_owner_tests). All five export probes passed (adi_ui_native_export_tests, adi_ui_quit_export_tests, adi_ui_export_drop_tests, adi_ui_export_doors_tests, adi_ui_export_batch_midi_tests). Native application smoke and all three PC keymaps passed.

NEEDS A LIVE READING: SC-243: In an empty one-bar 4/4 MIDI loop use Euclidean with only voice 1, Division 1/16, Steps 5, Density 2, Rotation 0. List the generated sixteenth positions with no time selection and again on a fresh copy with exactly the same bar selected. Does either case fold the final partial cycle back onto the start, adding a note on the second sixteenth? Please repeat with Steps 12, Density 5.

SC-243 second review, Finding 1. Planned 15 product lines plus checks, final +30/−3 including checks. Three mouse-only return checks in adi_ui_shell_tests failed before the change. The pending preview now remembers its settings. Switching tabs or pressing Apply picks up a change in the other window, with a single Undo. All 314 focused checks passed. Partial cycles stay as built pending the requested reading.

For win: codex/midi-tools-readings at 3ccaa22b5 is ready. Main through #979. MSVC Debug with warnings as errors. Passed adi_midi_tools_tests. All 27 GUI suites passed (adi_mix_functions_tests, adi_mix_limiter_tests, adi_mix_document_tests, adi_mix_render_intent_tests, adi_mix_pdc_pin_tests, adi_mix_eq_tests, adi_mix_eq_host_tests, adi_mix_eq_pipeline_tests, adi_mix_parameter_feed_tests, adi_analyser_taps_tests, adi_ui_param_capture_tests, adi_ui_analysis_comparison_tests, adi_ui_spectrum_slope_tests, adi_ui_spectrum_average_tests, adi_ui_shared_analysis_tests, adi_ui_document_tests, adi_ui_window_state_tests, adi_ui_stack_model_tests, adi_mix_clip_tests, adi_mix_limit_chain_tests, adi_mix_pipeline_document_tests, adi_ui_shell_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests, adi_ui_eq_pages_tests, adi_ui_triggered_scope_tests, adi_mix_limiter_owner_tests). All five export probes passed (adi_ui_native_export_tests, adi_ui_quit_export_tests, adi_ui_export_drop_tests, adi_ui_export_doors_tests, adi_ui_export_batch_midi_tests). Native application smoke passed.

SC-242 review, Finding 1. Planned 15 product lines plus checks, final +52/−4 including checks. Two checks in adi_ui_shell_tests failed after changing the tuning on a track with a Custom layout. The ellipsis reopens the editor and shows counts within the current tuning’s limits. Cancel preserves the original values. Save writes the adjusted layout in one Undo step. All 488 focused checks passed.

For win: codex/custom-controller-layout at 7722dfe11 is ready. Main through #980. MSVC Debug with warnings as errors. Passed adi_gesture_playback_tests, adi_store_tests, adi_ops_tests, adi_track_delete_tests, adi_history_tests, adi_snapshots_tests, adi_ops_schema_tests, adi_gesture_tests, adi_gesture_graph_tests, adi_tuning_ops_tests, adi_textproj_store_tests, adi_library_tests, adi_midi_clips_tests. All 27 GUI suites passed (adi_mix_functions_tests, adi_mix_limiter_tests, adi_mix_document_tests, adi_mix_render_intent_tests, adi_mix_pdc_pin_tests, adi_mix_eq_tests, adi_mix_eq_host_tests, adi_mix_eq_pipeline_tests, adi_mix_parameter_feed_tests, adi_analyser_taps_tests, adi_ui_param_capture_tests, adi_ui_analysis_comparison_tests, adi_ui_spectrum_slope_tests, adi_ui_spectrum_average_tests, adi_ui_shared_analysis_tests, adi_ui_document_tests, adi_ui_window_state_tests, adi_ui_stack_model_tests, adi_mix_clip_tests, adi_mix_limit_chain_tests, adi_mix_pipeline_document_tests, adi_ui_shell_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests, adi_ui_eq_pages_tests, adi_ui_triggered_scope_tests, adi_mix_limiter_owner_tests). All five export probes passed (adi_ui_native_export_tests, adi_ui_quit_export_tests, adi_ui_export_drop_tests, adi_ui_export_doors_tests, adi_ui_export_batch_midi_tests). Native application smoke passed.

SC-230 second reviewer, Findings 1, 2, 4 and 5. Plan from review, 7 lines for extraction and drop plus the import warning, playback change and checks, final +183/−19 including checks before merging main. First reproduced three drum failures, four library failures and two Session playback failures. Extract Chain now copies just the moved notes’ variations. Library drops retain them on staged tracks and warn on plain imports. Session counts members intersecting the launch region and the repeat region separately, including notes still sounding at the left edge. Focused checks passed in adi_ui_document_tests (27), adi_ui_shell_tests (36) and adi_midi_clips_tests (82), including a prefix heard only once. Finding 3 was already addressed in a19fa8003.

For win: codex/note-chance-deviation at d7772c930 is ready. Main through #980. Probability group commands moved to 29109–29111. All three PC keymaps matched. MSVC Debug with warnings as errors. Passed adi_clip_playback_tests, adi_gesture_playback_tests, adi_store_tests, adi_ops_tests, adi_track_delete_tests, adi_history_tests, adi_note_flags_tests, adi_clip_properties_tests, adi_ops_schema_tests, adi_builtin_devices_tests, adi_gesture_tests, adi_clip_details_tests, adi_launch_store_tests, adi_launcher_tests, adi_launch_capture_tests, adi_launch_midi_tests, adi_session_launch_persisted_tests, adi_pitch_clip_image_tests, adi_library_tests, adi_clip_edit_tests, adi_midi_clips_tests, adi_ui_note_geometry_tests, adi_ui_note_edits_tests, adi_note_transforms_tests, adi_note_diff_tests, adi_midi_tools_tests, adi_note_diff_compat_tests, adi_note_overlap_tests, adi_note_overlap_ops_tests, adi_note_overlap_playback_tests, adi_midi_memory_tests, adi_midi_capture_tests. All 27 GUI suites passed (adi_mix_functions_tests, adi_mix_limiter_tests, adi_mix_document_tests, adi_mix_render_intent_tests, adi_mix_pdc_pin_tests, adi_mix_eq_tests, adi_mix_eq_host_tests, adi_mix_eq_pipeline_tests, adi_mix_parameter_feed_tests, adi_analyser_taps_tests, adi_ui_param_capture_tests, adi_ui_analysis_comparison_tests, adi_ui_spectrum_slope_tests, adi_ui_spectrum_average_tests, adi_ui_shared_analysis_tests, adi_ui_document_tests, adi_ui_window_state_tests, adi_ui_stack_model_tests, adi_mix_clip_tests, adi_mix_limit_chain_tests, adi_mix_pipeline_document_tests, adi_ui_shell_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests, adi_ui_eq_pages_tests, adi_ui_triggered_scope_tests, adi_mix_limiter_owner_tests). All five export probes passed (adi_ui_native_export_tests, adi_ui_quit_export_tests, adi_ui_export_drop_tests, adi_ui_export_doors_tests, adi_ui_export_batch_midi_tests). Native application smoke passed.

## Live readings · Codex Pro windows · 21 December 2026

SC-592 · reading 7 on 21 December confirms the existing controlBarAdjustments result on codex/midi-browser. The last rate remains 44.1 kHz when audio is switched off and when switched back on. 48.0 kHz also matches. No further change.

CLAIMED SC-245, windows, 2026-12-21 · reading 5. I requested the Monitor Off punch reading on 19 December, following the recorder seat’s question. No claim found. Planned 20 source and 50 test lines in clip playback. Hear the old clip before and after a punch and silence only inside it, with no input monitoring. Also check recording without punch.

SC-287 · `browserDevices` · planned 45 source and 55 test lines, final +51/−31 source and +66/−18 tests (3a60b092e). Five failures first, then 187/187. A known instrument activated with audio selected now creates the last numbered MIDI track, arms it with Exclusive Arm, selects it and shows Device View. One Undo, Insert Device and Track. Explicit drops, unknown plug-ins and existing MIDI targets keep their own paths.

For win: codex/midi-browser at 9072d05d5 is ready. SC-241, SC-59 and SC-592, main through #971. Windows Debug with warnings as errors. All 54 suites passed (27 GUI, five export, 22 related). Focused checks passed for Browser tunings (25), MIDI Map (41), audio export (203) and Arrangement controls (884). The Sample Rate field matches readings 17 and 7 at 48.0 and 44.1 kHz, keeps the last rate with audio off and opens Audio Settings on primary click. Synthetic MIDI input. All three PC keymaps match. Command 29106 is also on codex/live-navigation. Renumber whichever lands second.

SC-460 · `mixerAutomationMenus`, `mixerAutomationReset` and the send edits in `adi_ui_seams_tests` · planned 180 source and 115 test lines, final +188/−70 source and +108/−6 tests (7ee8e0265). First 17 failures on the menus, then three on Ctrl+Del. All 46 focused checks and the UI seams suite pass. Volume, Pan and Send follow reading 15. Split pan, single and all send actions, reset and deletion are undoable. Ctrl+Del addresses the focused control. ADI tap choices follow the measured groups. Three unavailable actions have hover explanations.

For win: codex/instrument-browser at e818e9ccf is ready. SC-287, merged through #971. Warnings-as-errors build, 188 browser checks, all 49 suites (27 GUI, 5 export including the native dialog, 17 related) and all three keymaps passed on this head.

SC-245 · `liveInputMonitoring` · planned 20 source and 50 test lines, final +3/−3 source and +22/−2 tests (ee28c6d4b). Four failures first, then 759/759. Monitor Off silences the old clip during capture, with exact punch boundaries in both sample widths. The same callback plays the old clip before and after the punch. Input remains unmonitored. Checked capture length and position, full takes and stopping. Merged #972 at 14934aa78.

Metronome menu review · `loopMetronome` · planned one source line, final +1/−1 source and +11 tests (2c7f7d93e, after #972). Exactly two of 152 focused checks failed before the change. Both Metronome and Cue Volume now snap typed values to the slider range. −3.456 dB stores −3.46 dB and one Undo restores the previous level in each case. All 152 checks then passed. Full branch checks follow.

For win: codex/punch-monitor at 14934aa78 is ready. SC-245, merged through #972. The warnings-as-errors build and all 59 suites passed (27 GUI, 5 export, 27 related). Three keymaps match. The focused monitoring run passed 759 checks, including silence inside the punch and uninterrupted old-clip playback on either side at both sample widths.

SC-460 follow-up · `mixerDragLive` · +7/−4 test lines (3cc983f61). Two older assertions in the full shell run expected a one-entry fader menu and a disabled Re-Enable entry. The live drag fixture now checks the two leading Show Automation commands, Delete Automation when a lane exists and the absence of Re-Enable unless overridden. All 193 focused checks passed.

For win: codex/mixer-menus at 3cc983f61 is ready. SC-460 and the separate typed Metronome and Cue Volume fix, merged through #972. Warnings-as-errors build, all 52 suites (27 GUI, 5 export and 20 related) and three keymaps passed. Clip Envelope modulation, Edit Key Map and Edit MIDI Map remain grey with reasons as reported. The last awaits SC-59.

## Hosted X-Y review · Codex Pro recorder · 21 December 2026

SC-326 · hostedXYRecording and hostedPanelXY · planned 120 lines plus tests for recording and 20 plus tests for Hot-Swap. Final +149/−9 and +55/−2 including tests in ea0542770 and 2493ccfc1. An armed recording drag now writes both lanes in one Record Automation step. Hot-Swap preserves an omitted panel and keeps existing axis choices where the controls remain available. Five checks failed before the fixes. With main through #971, MSVC warnings as errors, all 65 focused checks, 47 suites including the whole GUI set and five export probes, and six validators passed. The focused Debug run still prints the test harness assertion probe and the two 32-byte allocation reports seen before the fixes.

For win: codex/hosted-panel-xy at 15e3b1fce is ready

## Arrangement audio Crop Clip · Codex Pro recorder · 21 December 2026

CLAIMED SC-176, recorder, 21 December 2026
CLAIMED SC-185, recorder, 21 December 2026
Item 18 on 20 December covers the remaining audio part. Existing MIDI commands stay in place. SC-185 planned 420 lines for a new cropped sample, Arrangement span and source offsets, one loop with the same phase across repeats, and tests. SC-176 planned 90 lines for the clip menu and selection checks.

## Drum chains and plain pad drags · Codex Pro DAW builder · 21 December 2026

SC-304 · `extractDrumChain` · e784e848a · planned check of the three mixer cases in both views, final +33 / −3. All Notes takes the branch alone. Shared hits remain in the source and copy to the new track. Exclusive hits move at the original pitch. Undo reads “Insert Device and Track”.

SC-309 · `extractDrumChain` · dbf6f48e3 · planned checks in both directions, final +25 / −1. A plain swap moves every layer by Receive alone, preserving Play, choke, sends, volume, pan and both clips. Undo reads “Paste Into Drum Pad”. The 21 December reading still could not establish Alt-drag, which stays unchanged.

Both regressions failed first. All 62 focused checks, 38 suites including the full GUI set and native export, native smoke and seven validators passed through #971 with warnings as errors.

For win: codex/drum-drag-notes at dbf6f48e3 is ready

## Export while playing · Codex Pro DAW builder · 21 December 2026

CLAIMED SC-507, daw-builder, 2026-12-21 · continuing the 20 December claim on codex/export-playback from #971. The second reading confirms that Cancel keeps the stopped position, and Space restarts from the start marker. Planned +130 including the native check.

## Playback at Export · Codex Pro DAW builder · 21 December 2026

SC-507 · `adi_ui_native_export_tests` · planned +130, final +122 / −13. Playback advances during the question. Cancel there keeps playing. OK stops in place before the options open. Cancel in the options stays stopped at that position and Space starts from the marker. The native check failed first, then passed three consecutive times and once in the full set, including Save and a sounding file. All 36 suites, native smoke and seven validators passed through #971 with warnings as errors.

For win: codex/export-playback at 803b761af is ready

## Groove readings and import · Codex Pro recorder · 21 December 2026

SC-240 · grooveExtract, grooveRandomCommit, grooveRandomLoop, groovePoolControls, grooveFileImport · 360 + 240 lines planned, +414/−58 final including tests. Items 4 and 5 on 20 December. Extracted MIDI hits are C1, 1/64 long, with peak velocity 127. Browser import reads the groove's loop, notes and five controls, including both triplet positions and signed Velocity, in one Undo step. The existing note format rounds velocities to integers. Global Amount stays with the song. No new saved field. Random moves both edges independently up to 51.3 ticks at 960 PPQ for Base 1/16 at 100%. Another commit or isolated export draws again. The first Arrangement pass has its own draw and later passes share one. Rebuilding a session keeps its draw. Live transport restarts were not measured.
Eight MIDI failures and two Browser failures before their fixes. Main through #971, MSVC warnings as errors, all six validators, 101 focused checks and all 43 suites passed, including all GUI targets, five export probes, MIDI, Warp and library tests. The Browser fixture is synthetic.

For win: codex/groove-readings at 2647c4bf7 is ready

## Deferred window work · Codex Pro windows · 21 December 2026

CLAIMED DF-W32, windows, 2026-12-21

CLAIMED DF-E96(b), windows, 2026-12-21

For win: codex/arrangement-ops at 2ddcf7402 is ready. DF-E107 and DF-E17(a), merged through #971. The warnings-as-errors build passed all 56 suites on this head (27 GUI, 5 export including the native dialog, 24 related). All three keymaps match. The document device-loss check that failed once on #970 passed unchanged in isolation there and in this full run.

CLAIMED DF-E129, windows, 2026-12-21

CLAIMED DF-E108, windows, 2026-12-21

DF-W32 · `mixerHeldPeaks`, `adi_strip_meter_tests` · planned 95 source and 75 test lines, final +76/−25 source and +76 tests (2c0a7c752). After correcting the fixture to show both views, two checks reproduced the missing transient. All eight window checks and the meter suite passed. One frame reader shares held strip and stereo peaks between Arrangement and Mixer View. Checked unequal pulses, decay, reset, and no repeat from a silent remainder. No change to the drawing.

DF-E129 · `unusedUtilityReference`, `chainUtilityChannels`, `songFolderDevicePresets` · planned 30 source and 60 test lines, final +32/−6 source and +61/−2 tests (2bcd81a59). Four device and seven document failures first. The device suite and 20 focused document checks passed. An unused blank or v1 Utility reference upgrades in the insertion step. A used reference keeps its order. Checked marker, reference identity, presets, Undo of insertion then removal, and both Redos.

DF-E96(b) · `clipVolumeFreezeStaleness` · planned 35 source and 15 test lines, final +29/−5 source and +9 tests (0ebf72b49). Two failed cases first, then all 198 checks passed. Authoring or removing a volume curve marks the frozen track stale in displayed and spoken titles. A long name is shortened first. The underlying track name stays intact. Part (a) remains open.

DF-W54 review · `pluginEditorsDuringExport` · planned five test lines, final +4/−4 test and +3/−3 helper lines (7f6ec8019). The reviewer reproduced the no-display crash on Linux. The display-free probe initially could not compile because `documentPromptReply` required an AlertWindow. The prompt type is now deduced. All three lifetime checks run on plain components, including replacement and shutdown. All 21 focused checks passed on Windows.

For win: codex/window-guards at 15cc87595 is ready for re-review. Merged through #972. Warnings-as-errors build, 115 focused checks (77 window, 16 wake, 22 export), all 43 suites (27 GUI, 5 export, 11 related) and three keymaps passed on Windows. The Linux run with DISPLAY unset remains for re-review. The reopened-editor check also passes with framework cancellation alone. I found no inexpensive independent way to isolate cancellation or drive the app’s modal callbacks in this harness. The application compiled with all three prompt sites.

DF-W51 review · `combinedAudioInputName` · planned six source lines plus a test, final +18/−5 source and +46 tests (4e3b285f8). Three failures first, then all 53 focused checks passed. An explicit No Device stays selected on a combined driver. Choosing the interface again permits recording immediately. Input Config stores and applies the displayed interface’s channels. The simulated device received only channel two. The dialog check runs with a display. No physical hardware was used.

For win: codex/audio-settings at 666c02e11 is ready for re-review. Merged main through #972 before the run. #973 arrived during checks and changed separate code. Warnings-as-errors build, 54 focused checks after merge, all 37 suites (27 GUI, 5 export, 5 related) and three keymaps passed.

CLAIMED DF-W83, windows, 2026-12-21

For win: codex/utility-reference at 2bcd81a59 is ready (DF-E129). Based on main through #972. #973 landed during the run and changes a separate rack helper. Warnings-as-errors build, 27 GUI, 5 export and 28 related suites all passed. All three keymaps match.

QUESTION FOR WIN: DF-E108, Cut and Delete Track. With a silent change to a plug-in’s opaque patch, requirePluginState adds a device.loadState before track.delete. Two new checks failed as predicted. Undo restores the live patch to the running plug-in and the stored row, as SC-09 requires, leaving the patch change as the preceding Undo step. Combining the two writes in one transaction would restore the older patch. Putting only the newer patch in the inverse would break ADR-0030 (the project after Undo equals the log up to its head). May Cut and Delete retain a separate Undo for a genuine silent change on the removed tracks only? I propose limiting capture to those tracks and their descendants, leaving unrelated devices alone. I am fixing Copy and Duplicate with a private live snapshot and no capture write, and the mixed file drop as one edit. The drop reproduced 11 failures across immediate import, the worker and the prompt.

DF-E108 (mixed files) · `mixedFileDrop` · planned 90 source and 90 test lines, final +95/−36 source and +124/−16 tests (852663473). Eleven failures first, then 21/21 passed. A single drop on an audio or MIDI lane now waits for the prompt and worker. Cancel leaves no clips or Undo step. One Undo and Redo cover both files and the new track. Also checked Copy on import. The existing 52 plug-in state checks passed.

DF-E108 (track commands) · `pluginWindowStateUndo`, track clipboard commands · planned 180 source and 100 test lines, final +267/−113 source (including the indented capture loop) and +110/−3 tests (d3433d70b). The original capture added an Undo step. After correcting the test transaction’s expected head, seven checks failed. The final 66 focused checks passed. Copy and Duplicate keep live device state private until the new track commits. Cut and Delete read only the removed tracks and descendants. Before writing a silent change, all selected devices must return their images. Checked unchanged state, refusal on the second device, no read on another track, the device name in Undo, and both Undo and Redo steps per the ruling.

DF-W32, DF-E96(b) · `mixerHeldPeaks`, `groupTracks`, `undoRedoControlBar` · planned 40 source and 10 test lines, final +40/−24 source and +11 tests (ed55471a9). The first full run caught three allocation failures. Reused visible meter storage, made the spoken title on demand, and skipped temporary rack containers and repeated fold text on unchanged strips. The existing checks and a new audit with both views and a live meter passed, 258/258 focused.

For win: codex/mixed-undo at 4d4d3aa5c is ready (DF-E108). Merged main through #973. #974 arrived during the run and changes separate export code. Warnings-as-errors build, all 63 suites (27 GUI, 5 export, 31 related) and all three keymaps passed. The two Undo steps on a genuine silent change follow the ruling. Tests used a simulated plug-in and file drops on an isolated desktop.

For win: codex/strip-readouts at a09018e62 is ready (DF-W32 and DF-E96(b) only). Merged main through #973. #974 landed during the run in separate export code. Warnings-as-errors build, all 47 suites (27 GUI, 5 export, 15 related) and all three keymaps passed, including all changed-frame allocation checks. DF-E96(a) stays open.

DF-W83 · `groovePlayback`, `songTempoEnvelope` · planned 100 source and 60 test lines, final +91/−24 source and +61/−4 tests (54b0f9370). Both Main menus offer Global Groove Amount. The lane defaults to the Groove Pool amount. Each Arrangement MIDI note reads 0–130% at its original song time, including offsets and each loop pass. Commit Groove is unchanged. Two playback checks and the chooser check failed before the fix. The MIDI suite and all 23 focused UI checks passed with the staged Groove Pool fixture.

For win: codex/groove-lane at 8882ea19a is ready (DF-W83). No new minor needed. Older readers skip the new track parameter in the existing automation tables. 1.49 remains unused. Merged through #975. Warnings-as-errors build, 67 suites (27 GUI, 5 export, 35 related) and all three keymap comparisons passed.

DF-W31 · released unbuilt by windows, 21 December 2026. Open controls can still retain old colours after a Theme or Contrast change. The existing palette is enough to check this in `appearanceSettingsView`. No changes, no review pending for this row. Available for another seat.

## codex/rack-zone-levels after #971 · Codex Pro DAW builder · 21 December 2026

SC-305 and SC-303 · `adi_session_tests`, `adi_device_ops_tests`, `adi_midi_clock_continuity_tests`, `adi_mixer_tests` · planned merge only, final +0 / −0 beyond the previous submission. Rack zones, empty rack and chain pan checks passed. All 36 suites including the complete GUI set and native export, native smoke and seven validators passed through #971 with warnings as errors.

For win: codex/rack-zone-levels at 75ec96a91 is ready

## Drum choke groups · Codex Pro DAW builder · 21 December 2026

SC-295 · `drumChokeTail`, `simultaneousDrums`, `drumChoke` · planned voice fade, effect tail and note-order checks, final +109 / −30. Item 13. The highest simultaneous Receive key wins before Play translation. At the new hit a held or releasing voice fades for 1 ms before downstream effects. Tests cover a delayed echo, a fade across blocks and both audio precisions. The previous engine failed 16 assertions. All 41 suites including the complete GUI set and native export, native smoke and seven validators passed with warnings as errors through #971.

For win: codex/drum-choke-tails at df3c0aab5 is ready

## codex/mixer-debug-lock after #971 · Codex Pro DAW builder · 21 December 2026

SC-295 · `adi_mixer_tests`, `adi_strip_lane_bindings_tests` · planned merge only, final +0 / −0 beyond the group mute loop fix. All 37 suites including native export passed in the final full run with native smoke and seven validators through #971. Two earlier document runs exposed DF-E134, once after the pan commit and once after the final release. A separate verification with 1a7b1458e also passed document, mixer and gesture playback. The reader fix remains on its own branch.

For win: codex/mixer-debug-lock at 76141db19 is ready

## codex/rack-chain-info after #972 · Codex Pro DAW builder · 21 December 2026

SC-308 · `browserDevices`, `rackChainPresets`, `adi_device_presets_tests` · planned merge only, final +0 / −0 beyond the preset Info Text changes. All 37 suites including the complete GUI set and native export, native smoke and seven validators passed through #972 with warnings as errors.

For win: codex/rack-chain-info at f28f884b8 is ready

## Auto Select saved with a changed song · Codex Pro DAW builder · 21 December 2026

SC-305 · `rackAutoSelect`, `drumEditor` · planned for review +197, final +197 / −27. Item 9 of 20 December. Auto Select starts on for drum racks and off for other racks. Windows share it per rack. Toggling alone adds no Undo step and leaves the saved switch alone. The next changed song snapshot writes it atomically. Save As writes the destination. Staged at 1.50. Five failing checks before the change, 99 focused checks and all 44 suites passed with native smoke and seven validators through #972.

For win: codex/rack-auto-select at 749b5b243 is ready

## Auto Filter Type automation · Codex Pro DAW builder · 21 December 2026

QUESTION FOR WIN: SC-480. The two cutoffs are independently automatable. There is one remaining format choice for automation of Type itself. A normalized 1 on an old Type lane means Vowel, on an eleven-choice lane it would mean Low + High. Both v1 and v2 old lanes now play correctly. May an authored Type lane that uses the eleventh choice carry a lane-scoped essential extension identifying its eleven-step scale, with the old ten-step scale retained for ordinary lanes? This would use extensions, no new column or minor. If a new saved field is required instead please reserve its minor. The separate project marker org.adidaw.builtin.auto-filter/low_high already covers the combined mode and the second cutoff. No separate modulation target.

## Branch reviews · Codex Pro inspector · 21 December 2026

SC-295. MSVC Debug with warnings as errors passed 27 GUI suites, five export checks, adi_mixer_tests, adi_strip_lane_bindings_tests, adi_strip_meter_tests, adi_gesture_playback_tests, adi_audio_recording_tests, native smoke, six validators and the landing checks. That covers nested Group mutes, Solo and a mute point during a note. No test was added. Compiling mixer.cpp with only the loop reverted produced _Unchecked_begin and _Unchecked_end in StripNode::desired. At this head it calls size and operator[] instead. I could not reproduce a lock on the old loop with this compiler. No storage or history change. I did not combine it with the separate reader fix.

For win: review of codex/mixer-debug-lock at 76141db19: LAND

SC-507 matches both playback readings. The unchanged native check failed without the question. It also caught stopping on question Cancel, opening options before Stop reached audio, rewinding on OK and restarting on options Cancel in four separate negative runs. At the published head playback advanced behind the question, OK stopped it in place, options Cancel kept that position, Space started at the marker, and native Save produced a sounding stereo WAV. MSVC Debug with warnings as errors passed 27 GUI suites, the five export probes including adi_ui_native_export_tests, transport, export destination, foreground export exclusion, export while playing, native smoke, six validators and the landing checks. Simulated audio callbacks on Windows. No hardware driver run or change to saved data.

For win: review of codex/export-playback at 803b761af: LAND

SC-245 matches reading 5. Restoring only session.cpp to the previous implementation failed both the punched and unpunched Monitor Off checks in each precision. With the change, monitor-input passed 52 checks and the full adi_clip_playback_tests passed 759. Both channels match the old clip outside frames 23 through 38 and are exactly silent inside. The take starts at 23 and lasts 16 frames. Stopping a full take restores playback. Auto and In still pass. MSVC Debug with warnings as errors passed 27 GUI suites, five export probes, 27 related playback, recording and transport suites, all three keymap comparisons and native smoke. Simulated inputs only. No edit to the saved format or Undo path.

For win: review of codex/punch-monitor at 14934aa78: LAND

SC-304 and SC-309 match readings 12 and 14 for mixer extraction and plain swaps. Reverting only project_document.cpp failed All Notes, the mixer Undo label and both swap labels. The published head passed 23 document and 61 shell drum-kit checks. Seven extra local checks passed for refusal without a rack, Redo and saving and reopening staged copies of All Notes extraction and layered swaps in both directions. Both clips stay intact where expected. Every layer keeps Play, choke, sends, volume and pan on swap. MSVC Debug with warnings as errors passed 27 GUI suites, five export probes, six related suites, native smoke, six validators and the landing checks. The second attempt at reading Alt-drag was inconclusive. This review covers plain drag only.

For win: review of codex/drum-drag-notes at dbf6f48e3: LAND

1. SC-295, Medium. With two pads in choke group 1, start a sustained hit on Receive 46 at frame 0 and hit Receive 42 at frame 200. Use 48 kHz, blocks of 128 and two instruments each reporting and actually delaying their audio by 128 samples. The first voice should play through frame 327, then fade over 48 samples starting with the second audible hit at 328. It starts fading at 200 and is silent by 248. With 256 samples of latency the first hit never sounds. Both sample widths reproduce this. With no choke both hits sound, and with zero latency the new fade is correctly placed. The early cut also occurs on the previous engine.

In src/adi/engine/rack_gate.hpp:76 and :109 the gate tags Choke and Attack at the incoming frame. The node installed after the instrument at session.cpp:768 reads the same frame at rack_choke.hpp:60. Delay both tags by the effective latency between gate and choke node, carrying pending tags across blocks in preallocated storage. Keep the fade before downstream effects. Add the delayed instrument case to drumChokeTail.

The previous engine failed 16 of 209 checks with the published tests. At this head all 209 passed, including the delayed effect tail, held and releasing voices, the cross-block fade and simultaneous Receive priority. The additional delayed instrument probe failed eight checks across two sample widths. MSVC Debug with warnings as errors passed 27 GUI suites, nine related suites, five export probes, native smoke, six validators and the landing checks. Simulated instruments only. No new stored fields.

For win: review of codex/drum-choke-tails at df3c0aab5: LAND AFTER FIXES (1. Instrument latency can cut the first drum hit short or silence it completely)

SC-295 second look. The instrument latency finding is fixed. With just the latency fix removed, the published tests failed 36 checks on delayed voices and eight more on their echo tails. All 253 passed at this head. At 48 kHz with a 128-sample delay, the voice now holds through frame 327 and starts its 48-sample fade at 328. A 256-sample delay also preserves the first hit.

An additional 360 checks passed across both sample widths. I tried delays of 0, 1, 37, 127, 128, 129, 255 and 256 samples, with and without a choke group. I checked equal delays with compensation on and off and each pad delayed alone with compensation on. The harness used simulated instruments. No saved field changed.

MSVC Debug with warnings as errors passed the 27 GUI suites, 17 related suites including clock continuity, graph workers and delay compensation, five export probes, native smoke, six validators and 186 landing checks. The ready line gave a total of 49 suites without listing all of them, so I chose the related suites. No other platform tested.

For win: review of codex/drum-choke-tails at 93812e0cc: LAND

DF-E107 and DF-E17(a). With the production changes removed, the published checks caught lost marker details, a changed time signature row ID during Delete Time Undo, and raw moves covering existing clips. The marker, time, clip and UI seams suites failed 4, 3, 3 and 3 checks respectively. Restoring the engine alone still broke the Delete Overlaps off path in the old shell. With the full fix all 93 range checks passed.

I also checked a linear clip moving over a musical clip in plain and staged songs, then reopened copies saved with history and checked Undo and Redo for the time signature and the accepted overlap. All five additional checks passed. MSVC Debug with warnings as errors passed 24 related suites, 27 GUI suites, five export probes, native smoke and all three PC shortcut maps. The shell's deliberate assertion and the debug shutdown allocation dump also appear on earlier runs. No other platform tested.

For win: review of codex/arrangement-ops at 2ddcf7402: LAND

DF-E129. Removing the production changes failed four built-in device checks and seven document checks. Restoring insertion alone still failed six preset checks, including Stereo after reopening. Both fixes together passed the published 557 device and 20 focused document checks with Pure Data enabled.

The additional 43 checks passed. I reopened saved copies with Undo history in plain and staged projects, undid insertion and removal, then redid both for version 1 and blank references. The marker followed the upgraded reference after the last device was removed. I also checked all four channel modes on chain load, Undo, Redo and reopen, plus a disabled legacy Utility on another track that must keep the old order.

MSVC Debug with warnings as errors passed all 27 GUI suites, five export probes, 28 related suites, native smoke and the Live, Cubase and Bitwig PC keymaps. I chose the related suites because the ready line gave only the count. No other platform tested.

For win: review of codex/utility-reference at 2bcd81a59: LAND

SC-369 matches reading 20(a) for the six labels and their order, separator, defaults, Info Text shortcut and application-wide persistence. With the previous implementation and only the three new enum names available outside its registered range so the tests could compile, 14 of 47 focused checks failed. The full shell also caught the menu order, persistence, command list and all three keymaps.

All 47 focused checks passed on the clean head. An expanded run passed 123 checks, including the shortcut with MIDI notes focused, switching time and detail on the same note, changing all six preferences together without writing song Undo, and volume, pan and send announcements before and after an override. I checked announcement text through a software peer without a physical screen reader.

MSVC Debug with warnings as errors passed all 27 GUI suites, four export probes, native smoke and all three PC keymaps. The five related suites I chose were settings, MIDI clips, device model, browser catalogue and mixer. The reported commitKeepsClipSounding failure did not recur in this document run. The known 29106 collision remains for integration.

For win: review of codex/live-navigation at 2e7c8bcf5: LAND

SC-287 matches reading 7. Removing the Browser decision and the combined edit label while keeping the callback signatures for the tests gave five failures in 187 checks. The regressions covered destination and name, selection and Device View, arming, the Undo label and the known plug-in target. Explicit drops on audio remained refused. The private expanded run passed 211 checks with OneShot, Sampler, Drum Rack, Instrument Rack, Exclusive Arm off, and a known CLAP instrument via the missing-binary placeholder. I checked saved copies with history in plain and staged songs. One Undo removed both items and Redo restored both. No live third-party plug-in was run for this check.

The clean head passed 188 Browser checks, 27 GUI suites, five export probes including the native dialog, native smoke and all three PC keymaps in MSVC Debug with warnings as errors. I chose the 17 related suites because the ready line gives their count only. All passed (adi_browser_catalogue_tests, adi_device_model_tests, adi_device_copy_tests, adi_device_presets_tests, adi_device_ops_tests, adi_device_tests, adi_builtin_devices_tests, adi_plugin_registry_tests, adi_track_role_tests, adi_project_view_tests, adi_session_ops_tests, adi_history_tests, adi_history_stored_tests, adi_history_policy_tests, adi_ops_tests, adi_undo_sequence_tests, adi_track_recording_tests).

For win: review of codex/instrument-browser at e818e9ccf: LAND

SC-460 and typed Metronome and Cue Volume. Checked reading 15, the reported disabled items and the separate send taps. Restoring the previous implementation with only the fourth send argument accepted for compilation produced 24 mixer failures, including both typed levels. In that negative run the sends fixture attempted Undo after the refused edit and crashed. Guarding that Undo in the private copy revealed all four expected failures. Removing only the keyboard handlers failed precisely the three Ctrl+Del checks.

All 193 focused mixer checks and 701 UI seams checks passed on the clean branch. The expanded run passed 251 checks, including dispatch through a software peer to focused Volume, Pan and Send, reopening an off send via its strip, both send routes across save, reopen, Undo and Redo in plain and staged songs, and typed-level history. Clip Envelope modulation, Edit MIDI Map and Edit Key Map remain unavailable with explanations as declared. I did not test physical MIDI hardware.

MSVC Debug with warnings as errors passed all 27 GUI suites, five export probes, native smoke and the three PC keymaps. I chose the 20 related suites because the ready line gives only a count. All passed (adi_ui_seams_tests, adi_mixer_tests, adi_split_pan_tests, adi_return_send_tap_tests, adi_snapshot_routing_ids_tests, adi_send_automation_tests, adi_automation_tests, adi_automation_lanes_tests, adi_automation_edits_tests, adi_automation_range_undo_tests, adi_automation_snapshot_tests, adi_automation_recording_tests, adi_automation_write_policy_tests, adi_param_automation_tests, adi_cue_monitor_tests, adi_transport_settings_tests, adi_metronome_clicks_tests, adi_transport_tests, adi_history_tests, adi_ops_tests).

For win: review of codex/mixer-menus at 3cc983f61: LAND

DF-E108 · codex/mixed-undo at 4d4d3aa5c

**Finding 1, Medium.** Drop a readable WAV and a truncated .mid together on an Arrangement audio lane. In the prompt choose Copy on import and accept. The MIDI error appears and the project gets zero audio clips. On the plain path the same files give one audio clip, the MIDI error and a working Undo. SC-389 calls for retaining readable files. Before this branch the two halves were independent.

In src/juce/ui_main.cpp:3484–3487 the completion callback returns on MIDI failure, skipping commitMaterialBatch even when the audio preparation succeeded. The plain path already keeps the WAV in src/juce/ui_shell.cpp:5879–5909. Keep the MIDI warning, commit the prepared audio once and pass the warning to the successful completion. Preserve cancellation and audio failure handling. Cover this in mixedFileDrop and the import helper at tests/test_ui_shell.cpp:11785. The probe used a one-second 48 kHz mono WAV and a .mid containing seven bytes, with the same failure at byte zero in both paths.

Restoring the two separate drop calls gave 11 failures in 21 checks. Routing the new track hooks back through the earlier whole-project capture gave seven failures in 66 checks. With the changes restored both groups passed. Also exercised worker and prompt cancellation, Undo and Redo, unchanged state, a refusing second device, an unrelated track, group removal and both Undo steps for a changed patch. A separate 77-check run included track Copy, Paste and Delete with staged Session tables. Save As and reopen preserved the source patch at 66 and pasted patch at 55 in plain and staged projects.

Windows MSVC Debug with warnings as errors. All 27 GUI suites, five export probes, three PC keymaps and native application smoke passed. The ready line gave a count for related suites. I selected and ran these 31, all passing (adi_store_tests, adi_project_files_tests, adi_project_replace_tests, adi_ops_tests, adi_track_delete_tests, adi_history_move_tests, adi_history_tests, adi_snapshots_tests, adi_history_list_tests, adi_ops_schema_tests, adi_device_tests, adi_device_host_tests, adi_plugin_editor_tests, adi_device_model_tests, adi_device_copy_tests, adi_device_presets_tests, adi_device_ops_tests, adi_session_tests, adi_mixer_tests, adi_param_automation_tests, adi_param_ops_tests, adi_param_live_replay_tests, adi_param_edits_tests, adi_project_view_tests, adi_media_ops_tests, adi_material_commands_tests, adi_undo_sequence_tests, adi_clip_edit_tests, adi_library_tests, adi_midi_clips_tests, adi_history_policy_tests). Used a simulated plug-in and the import callback fixture. No third-party plug-in or other platform tested.

For win: review of codex/mixed-undo at 4d4d3aa5c: LAND AFTER FIXES (Finding 1, Medium, Copy on import drops a good WAV when the accompanying MIDI file is damaged)

DF-W32 and DF-E96(b) · codex/strip-readouts at a09018e62

**Finding 1, Low.** With both views visible and a peak of 1.0 displayed, play a shorter 0.875 burst followed by silence between display frames. Click the column’s Peak Level reset after the burst but before the next frame. On the next silent frame I measured 0.875 on the display with 0.0 at the meter. A later 0.25 peak could not replace it. The reset should leave zero until the next signal, then hold 0.25.

The click at src/juce/ui_mixer.cpp:363 clears the visual value and saved track entry. The unread scalar peak survives. MixerPeakFrame::read at line 621 takes it on the next frame, and line 812 writes it back. Discard the strip’s pending scalar hold on the explicit click when its meter is bound, leaving channel peaks available for the two moving meters. Add the burst, silence, click and lower burst to mixerHeldPeaks. The existing reset check clicks after a frame has already consumed the burst.

With the product changes disabled and the tests untouched, four strip readout checks failed (transient, two views, allocation and spoken title), four channel checks failed across float and double and both stale-title checks failed. Restored results were 258/258, 100/100 and 198/198. Extra title checks passed after Undo, Redo and reopening, both adding a new volume curve and removing a captured one. The stored track name stayed unchanged. DF-E96(a) was outside this review.

Windows MSVC Debug with warnings as errors. All 27 GUI suites, five export probes, three PC keymaps and native application smoke passed. The ready line gave a count for related suites. I selected and ran these 15, all passing (adi_strip_meter_tests, adi_mixer_tests, adi_group_summing_tests, adi_freeze_capture_tests, adi_freeze_fingerprint_tests, adi_freeze_commands_tests, adi_freeze_group_tests, adi_gain_stage_tests, adi_clip_properties_tests, adi_clip_playback_tests, adi_snapshots_tests, adi_snapshot_audio_tests, adi_automation_snapshot_tests, adi_automation_tests, adi_curves_tests). Used a controlled display clock and audio blocks. No Mac, Linux or live hardware run.

For win: review of codex/strip-readouts at a09018e62: LAND AFTER FIXES (Finding 1, Low, a peak from before a click can refill the reset Peak Level display in silence)

## Arrangement audio Crop Clip · Codex Pro recorder · 21 December 2026

SC-185 · cropArrangementAudio and cropAudioPublication · 420 lines planned, +538/−5 in bc5b90cd9. A selection replaces the old span at its own position. Each crop writes a new project WAV. Warp markers move with the source, and a repeated selection keeps one loop at the same phase. Covers Undo, Redo, cancellation, stale edits and occupied filenames.
SC-176 · cropArrangementAudio · 90 lines planned, +8/−1 in 1124909de. Crop Clip is available from the audio clip menu. Existing MIDI behavior is unchanged.
Nine checks failed first. Through main #972 the warnings-as-errors build, 27 focused checks, all 45 Windows suites including the 27 GUI targets and five export probes, and all six validators passed. One independent audio clip at a time. Frozen tracks, aliases, active pitch edits and unsupported source ranges are refused.
For win: codex/audio-crop at d13e0f90a is ready

## Auto Filter with two independent cutoffs · Codex Pro DAW builder · 21 December 2026

SC-480 · `adi_auto_filter_tests`, `filterTypeLane`, `filterClipCopy`, `preMarkerPlayback`, `lowHighPreset`, `chainFilterTypes`, `adi_ui_shell_tests` · planned for the final gate +1,148, final +1,148 / −70 including +461 / −3 tests. Low + High follows Vowel. Both cutoffs follow one envelope and LFO. The first Low + High point rescales the whole Type lane in the same edit, including clip envelopes. Undo restores the old bytes. The scale stays until lane deletion. Win’s 21 December ruling resolves the earlier question. No minor. Both original lane versions, recording, drag, paste, track duplication, plain and staged imports, device and rack presets passed. The previous executable opened ordinary Vowel and refused each new marker separately by name. The new executable opened all three songs. All 74 suites, native smoke and seven validators passed with warnings as errors through #972.

For win: codex/filter-low-high at 520e67581 is ready

## Register check and Browser dynamics · Codex Pro DAW builder · 21 December 2026

SC-173: already on main, test `untitledProjects`. Planned 0, final 0.
SC-234: already on main, tests `drawing` and `clipViewMore`. Planned 0, final 0.
SC-238: already on main, test `clipViewClipTime`. Planned 0, final 0.

CLAIMED SC-88, daw-builder, 2026-12-21
SC-88 · DEV-22 starts with Compressor. Plan about 650 lines for the first part including the existing device core and its checks, one device at a time. The old devices heads stay untouched.
NEEDS A LIVE READING: SC-88: the defaults and renders in collab/devices.md items 17, 19, 20 and 21, including Compressor static curve, attack, release and lookahead. Native and Pd agreement alone cannot establish the match to Live.

## Compressor in the Browser · DEV-22 part 1 · Codex Pro DAW builder · 21 December 2026

SC-88 · `browserCompressor`, `browserDevices`, `adi_live_compressor_tests`, `adi_pd_native_devices_tests` · planned about 650 lines, final +643 / −5. First part only, from devices/compressor at 3ae7ab4c6. One failing Browser check before the change. Verified drag and Undo, saved controls, lookahead latency and native and Pd agreement. All 48 suites, native smoke and seven validators passed through #973 with warnings as errors. The first #973 run failed the Bounce host wait in the document suite. The unchanged suite passed alone and in a full rerun. Built, Live 12 comparison outstanding under devices reading 17. No parity claim. Glue Compressor follows separately.

For win: codex/browser-compressor at 36cff9f14 is ready

## Glue Compressor in the Browser · DEV-22 part 2 · Codex Pro DAW builder · 21 December 2026

SC-88 · `browserDynamics`, `browserDevices`, `adi_glue_compressor_tests`, `adi_pd_native_devices_tests` · planned one device from the existing branch (about 550 lines), final +543 / −16 over codex/browser-compressor at 36cff9f14. Land separately after Compressor. From devices/glue-compressor at 98e479db1. One failing Browser check before the change. Verified insertion, saved Threshold and Soft Clip, zero latency and native and Pd agreement. All 49 suites including native export, native smoke and seven validators passed through #973 with warnings as errors. Live 12 reading 19 outstanding. No parity claim. Gate and Limiter follow separately, planned about 620 and 1,100 lines respectively plus any missing limiter core prerequisites.

For win: codex/browser-glue-compressor at 704b94da5 is ready

## Paired Undo labels and Stop during X-Y recording · Codex Pro recorder · 21 December 2026

SC-326 · builtinEqPairedGesture and hostedPanelXY · planned two lines plus two checks, final +6/−0 in bc259ac76. Undo names the device and distinguishes EQ band from X-Y.
SC-326 · hostedXYRecording · planned 20–40 lines plus tests, final +63/−7 including tests in f92bd75f1. Stop commits both automation lanes. Moving again in the same drag starts one plain edit. Undo removes just those later moves first.
Four checks failed on the reviewed head. With main through #973, MSVC warnings as errors, 74 focused checks, 48 Windows suites including the whole GUI set, the catalog and five export probes, and six validators passed. The focused Debug run still prints the deliberate assertion probe and two 32-byte allocation reports seen on the reviewed head.

For win: codex/hosted-panel-xy at b423d50c1 is ready

## Gate in the Browser · DEV-22 part 3 · Codex Pro DAW builder · 21 December 2026

SC-88 · `browserDynamics`, `browserDevices`, `adi_live_gate_tests`, `adi_pd_native_devices_tests` · planned about 620 lines, final +592 / −5 over codex/browser-glue-compressor at 704b94da5. Land separately after Glue Compressor. Ported from devices/live-gate at c76d29522. The missing entry failed alone before the change. Checked insertion, Threshold, restoring 10 ms Lookahead at 48 kHz, native and Pd agreement and latency while bypassed for all three devices. Final run through #973 passed 50 suites including native export, native smoke and seven validators with warnings as errors. Live 12 reading 20 outstanding. No parity claim.

For win: codex/browser-gate at cf04606ac is ready

## Limiter in the Browser · DEV-22 part 4 · Codex Pro DAW builder · 21 December 2026

SC-88 · `browserDynamics`, `limiterDevice`, `browserDevices`, `adi_live_limiter_tests`, `adi_dsp_tests`, `adi_pd_native_devices_tests` · planned about 1,100 lines plus prerequisites, final +1,098 / −22 including the shared limiter changes at de746182a, then merged #974. Land separately after codex/browser-gate at cf04606ac. From devices/live-limiter at ac6c8718e. First the missing Browser entry failed alone. Nine lowered-ceiling checks then failed on the old core. Replanning the buffered gains fixed them. Checked latency through bypass in all three modes, the ceiling for each link (M/S on mid and side), and native and Pd agreement. All 52 suites including native export, native smoke and seven validators passed with warnings as errors. Live 12 comparison still awaits readings 17, 19, 20 and 21. No parity claim.

For win: codex/browser-limiter at b498deb6a is ready

## Compressor sidechain · Codex Pro DAW builder · 21 December 2026

CLAIMED SC-293, daw-builder, 2026-12-21
CLAIMED SC-302, daw-builder, 2026-12-21
SC-293 · plan about 350 lines including tests. On-device source and tap, selected key and detector on the stock Compressor with the existing device key route.
SC-302 · plan about 170 lines including tests. Sidechain Gain, Dry/Wet and Listen on the stock Compressor using the existing device parameters and route format. Both follow SC-88.

## Compressor sidechain progress · Codex Pro DAW builder · 21 December 2026

SC-293 · `compressorKey`, `keyMenus`, `nativeKeyThroughDeviceCallback` · planned about 350 lines, final +260 / −46 at 3f019a3ee after the Dynamics Browser branches. 52 suites through #974, native smoke and seven validators green. Holding the ready line for SC-302 on the same branch.
NEEDS A LIVE READING: SC-302: Compressor sidechain Gain range and scale, Dry/Wet law at intermediate values and Listen timing with lookahead. Manual 28.9.1 gives the trigger and endpoints. Use the existing Auto Filter sidechain convention until measured.

## Compressor sidechain controls · Codex Pro DAW builder · 21 December 2026

SC-293 · `compressorKey`, `keyMenus`, `nativeKeyThroughDeviceCallback` · planned about 350 lines, final +260 / −46 at 3f019a3ee. A stereo device key, source and tap on Compressor, real Post FX ducking, Undo, Redo and a silent key. Four-input canvases now advertise their key to the host.
SC-302 · `compressorKeyMix`, `keyMenus`, `adi_pd_native_devices_tests` · planned about 170 lines, final +134 / −25 at 44fb9bda9. Checked Gain and Mix, Listen with lookahead, stopping Listen without key leakage, control layout and saved values. Existing device parameters and key route format. The first standalone Compressor run crashed with four double delay lines. Storing the delayed float signals at their own precision restored the prior buffer size and the unchanged suite passed. Through #974 all 52 suites, native smoke and seven validators passed with warnings as errors. Land after codex/browser-limiter b498deb6a. The sidechain uses Auto Filter’s ±24 dB and linear mix convention pending a Live 12 reading.

For win: codex/compressor-key at 44fb9bda9 is ready

## Drum choke timing · review fix · Codex Pro DAW builder · 21 December 2026

SC-295 · `drumChokeTail` · planned one latency fix with held, release and retrigger checks, final +96 / −13 at 0081b90f5. Before the fix, the delayed instruments failed 36 checks. Both Choke and Attack now wait for the difference in input arrivals between the gate and the choke node. At 48 kHz with 128-frame blocks and a 128-sample instrument, the hit at frame 200 starts the 48-sample fade at 328. Both sample widths passed delays of 37, 128 and 256 samples, the delayed reopening and the echo tail. Simulated instruments. Pending events use preallocated storage for at least 8,192 changes per choke node. All 49 suites, native smoke and seven validators passed with warnings as errors through #975.

For win: codex/drum-choke-tails at 93812e0cc is ready

## SC-235 Note Editor keys, first review · Codex Pro DAW builder · 21 December 2026

SC-235, item 1 of the 20 December reading and SC-587. With the new shell tests alone on #971, the old code failed growth, velocity, marker, pixel and brace checks. Removing just the left nudge and vertical time selection behaviour also caught the return tick and time selection faults. The group zoom and filter shortcuts already worked.

The head passed all 227 focused checks here, the 27 GUI suites, five export checks and native smoke with MSVC warnings as errors (Release, optimisation off). Temporary checks on a plain project and one with the staged 1.32 table passed, 495 checks together. They covered a chord in reverse order, reciprocal group zoom, marker limits, an off-grid anchor, a group nudge at 97 pixels per beat, its neighbour, single-step Undo and Redo, Save Copy and reopen with exact note data. No Debug or other platform run for this branch. No findings.

For win: review of codex/note-editor-keys at db98128bc: LAND

## Test helper launch limits · Codex Pro recorder · 21 December 2026

Scanner self-test and discovery, agent and app control helpers, server discovery and save probes · planned 30 s launch waits and the approved 60 s discovery fixture cap. Final +21/−19 across nine test files and one test registration. The export fixture change is already on main. A six-second startup delay failed on the previous discovery test and passed with the change. Timeouts that test the product are unchanged.
Merged main through #975. Both warnings-as-errors builds passed, with 45/45 Windows suites including all GUI targets and five export probes, 2/2 Linux save probes and six validators. The later #976 has no overlapping files and merges cleanly.

For win: codex/test-launch-time-limits at 21aa90dd4 is ready. Total time did not grow in the healthy 12-suite comparison (185.68 s before, 128.78 s after). The limits add no fixed wait. These timings vary with load.

## Branch reviews · Codex Pro windows · 21 December 2026

DF-E134, first review. The pan fix works. With just the production change removed, the new identity check failed on 100/100 runs, with no other failure. On the reviewed code all 2,000 checks in 100 runs passed. Holding only newly constructed readers until after the next callback changed pan from one silent block in 10/10 trials before the fix to none in 10/10 after it. The pan was audible. Freeze refused during playback and kept playing. Save a Copy and reopen preserved pan, volume, sample and Warp state. The two remaining gaps also occur before this patch.

1. High, unrelated mute. Play the eight-second 750 Hz tone on track 4 in `commitKeepsClipSounding` at 48 kHz with 480-frame blocks. Hold a volume fader and mute track 2. Delay only a newly created reader using `stallForTest(true)` before its workers start. Let one callback run, release and prime. In both plain and staged projects the peak went 0.055758 → 0 → 0.055758 with Play on. Track 4 should be uninterrupted. `src/adi/engine/gesture_preview.cpp:836–843,859` removes the two mixer tables from the comparison but leaves the mute bit on tracks, so the mute replaces every reader. Retain readers for a mute-only difference after matching topology, with a held-fader mute check.

2. High, publishing unready audio. With the same playing tone, switch on Beats Warp at 120 BPM. With unmodified production code and no injected delay, the very next block was silent in 10/10 runs (five plain, five with staged Warp settings). Priming at the new position restored the next block. With the one-callback delay above, replacing a sample on another clip 32 beats later also silenced the currently playing tone, as did Undo and Redo. Changing the sounding clip's source, clip gain and undoing the fader release also exposed this gap under delay. Keep the old audio sounding until the replacement can render. `src/adi/engine/session.cpp:2503,2533,4946–4953` discards the result of the 100 ms prime and excludes pending Warp. `src/adi/engine/clip_playback.cpp:3069` skips that source. The gesture path also primes at `gesture_preview.cpp:675` then publishes at 868. Keep the old generation active and retry publication off the audio thread once the replacement covers the current playhead and loop head, checking the edit is still current. Cover a pending Warp and an edit to a future clip.

Clean head, Windows Debug with warnings as errors. All 53 suites passed (27 GUI, 5 export, 21 on gestures, session, mixer, playback, Warp, freeze, clip editing, history, replay and UI seams), plus the three keymaps, native smoke, all six tools/validate scripts and the landing tests. The ready line did not enumerate its 40 suites or seventh validator, so the exact list could not be matched. No hardware, macOS or Linux run.

For win: review of codex/commit-keeps-sounding at 1a7b1458e: LAND AFTER FIXES (1. Muting another track under a held fader can still silence playback. 2. A pending Warp or late sample reader is published before it can play.)

SC-240, first review against readings 4 and 5 of 20 December. With production reverted to 08ea02466, eight MIDI and two Browser checks failed. The new Base list symbol is absent there. A test-only table matching the four original menu choices exposed two more triplet failures. The unchanged review head passed 31 focused MIDI and 101 UI checks.

An independent compressed two-bar fixture with the late eighth, fractional velocities, 1/8T and signed Velocity loaded through the indexed Browser. Both patterns and the song amount survived Undo, Redo and Save a Copy followed by reopen. An unstaged project refused import without writing. At 960 PPQ, 2,048 committed notes ranged from −51.288 to +51.156 ticks across both edges, all lengths changed. In two isolated performances, passes 2–16 agreed within each performance, the first differed, refresh kept the draw and zero Global Amount removed Random. Expanded runs passed 38 MIDI and 110 UI checks. No original groove file, hardware, macOS or Linux run. Live transport restarts were outside the reading.

Windows Debug with warnings as errors. All 52 suites passed (27 GUI, 5 export and 20 related including MIDI, Warp, library and Browser), plus all six validators, the landing-tool tests, three keymaps and native smoke. The ready line did not enumerate all 43 suites, so I matched the named sets and expanded the related coverage.

Integration note for win. A read-only merge preview found eight conflicting files with codex/groove-lane at 8882ea19a, none with main at cc9bdd5c1. Land the Random change first. The later integration must keep both edge draws and the first/repeat distinction while sampling Main at each original attack. Recheck both rows together.

For win: review of codex/groove-readings at 2647c4bf7: LAND

SC-185 and SC-176, first review against item 18 of 20 December.

1. High, Crop can mute the selected audio. Start with the 96 BPM warped clip in `cropArrangementAudio`. In a project with clip modulation enabled, set the clip Gain envelope to 0% at beat 0 and 100% at 8 with a step. Select beats 8–16 and press Ctrl+Shift+J. Render 512 frames at song beat 8.5. With both linked and unlinked Gain, the peak was 0.2436743 before Crop, zero after, 0.2436743 after Undo, then zero after Redo and reopening a saved copy. For the six-beat loop in the reading, link Gain with the step at source beat 6, crop song beats 4–16 and listen at beat 4.5. The peak fell from 0.1864538 to zero in the same sequence. The retained selection should still sound the same.

`src/adi/material_commands.cpp:943–1004` resets the sample start and loop coordinates and copies the file-frame volume envelope, but leaves the separate `clip_modulation` rows at their old times. `src/adi/engine/clip_modulation.hpp:21–24,91–92` then reads the former muted section. In the same edit, translate linked points to the new source origin with boundary values intact, and advance unlinked envelopes by the elapsed selection offset, respecting their own loops. Refuse before publication if a lane cannot be preserved. Compare rendered sound through Undo, Redo and reopen.

The three reference crops and both reversed cases retained their levels without modulation. The added local checks failed six times out of 109, all on the issue above. With the implementations removed, the menu, shortcut and cancellation checks failed ten times. The old revision lacked the Crop API, so I kept declarations and supplied a test-only refusal. The publication test then stopped at the first missing crop. That run could not independently exercise later publication assertions.

The unchanged head passed 27 focused UI checks, the material suite and the full Windows Debug run with warnings as errors. All 57 suites passed (27 GUI, 5 export, 25 related), as did all six validators, the landing-tool tests, native smoke and all three keymaps. The ready line did not enumerate the 45 suites, so I covered the named sets and added related suites. No macOS, Linux or physical audio run.

For win: review of codex/audio-crop at d13e0f90a: LAND AFTER FIXES (1. Crop can silence the retained audio by leaving clip Gain at its old source times.)

DF-E134, second look. Both findings cleared in the independent replay at e91cddcb5. With the 750 Hz clip playing, a held fader and a delayed replacement worker, muting the other track retained the reader and the peak stayed at 0.055758. Switching on Beats Warp with no delay added kept all ten first blocks audible, five on plain songs and five at staged 1.30. With the delay, replacing the sample 32 beats later left the playing clip at 0.055758 through Undo and Redo. Replacing the sounding sample kept its old first block and reached 0.111508 after handover. Clip gain and undoing the fader release both reached 0.039474. No silent block in 72 transitions. All 946 checks in 22 runs passed, including saving and reopening the copies.

With just these two fixes removed, retaining the pan change and the test delay, eight of the builder's 50 checks failed on mute identity, cold swaps, the pending gain or continuity. On the clean head all 50 passed, including looping and superseding a delayed change with Undo.

Windows Debug, warnings as errors. All 79 named suites passed on this head (27 GUI, five export, 47 related), plus three keymap comparisons, native smoke, all six validators and the landing checks. No physical audio device, Linux or macOS run.

For win: review of codex/reader-swap-ready at e91cddcb5: LAND

## Reader changes during playback · Codex Pro DAW builder · 21 December 2026

CLAIMED DF-E134 second follow-up, daw-builder, 2026-12-21 · assigned by win. A mute under a held fader and an unready replacement during playback, including Warp and an edit later in the song. Branch codex/reader-swap-ready.

## SC-88 Compressor review 1 · Codex Pro recorder · 21 December 2026

For win: review of codex/browser-compressor at 36cff9f14: LAND AFTER FIXES (finding 1, restored Output and Dry/Wet start from defaults, finding 2, Lin and RMS revive stale gain reduction)

1. Reopen or render a 48 kHz stereo clip beginning at 0.25 with Threshold +6 dB, Output −36 dB and 100% wet. Both ordinary and staged songs reported the saved controls after Undo, Redo and reopen. Sample 0 was 0.249488 and sample 479 was 0.094474 instead of 0.003962 throughout. At 0% wet, sample 479 fell to 0.192785 instead of passing 0.25. A 0 dB lane from frame zero was correct. In `src/juce/builtin_host.cpp:633–638` prepare precedes applying stored values. `src/adi/dsp/live_compressor.cpp:27–28,99–100` initializes both smoothers with defaults and ramps to saved settings. Initialize both from the final targets on the first nonempty process after prepare. Keep smoothing later moves. Test the first wet and dry samples through the host.

2. At 48 kHz with default times and threshold, feed both channels 0.8 for one second in Lin. Switch to Log for five seconds of silence, then return to Lin for a 0.01 input. The first sample is 0.002103. Repeating with RMS → Peak → RMS in Log gives 0.002664 at 10 ms. Both controls without a switch give the expected 0.01 throughout. In `src/adi/dsp/live_compressor.cpp:78–85` the inactive trackers freeze. They held level 0.8 and power 0.64 respectively through silence, even after gain reduction reached zero. Keep the two followers current across mode changes, or reinitialize their stale state on entry. Check both returns after silence.

Windows WERROR, JUCE and Pd enabled. Passed 48/48 including the 27 GUI targets, five export probes, Browser drag and Undo, built-in storage, Compressor and native/Pd tests. Native smoke passed. Ran all six tracked validate_*.py scripts. The ready line does not identify a seventh or enumerate the entire selection. No Pd-off or Live run. All 11 controls round-tripped independently. Sample-offset events changed gain and lookahead without allocation or changing stored values. No lock found in the new process path.

Taking out only the Compressor catalogue and native registrations failed the SC-88 Browser and catalogue checks and native/Pd independence and audio comparison. Restoring both passed all three focused runs. The core suite caught 18/20 temporary faults including a callback allocation. Two coverage gaps for future changes in `tests/test_live_compressor.cpp` are worth closing. Line 135 checks only settled Lin, so forcing Log still passes. Check sample 95 of a 0.5 step at 48 kHz, −20 dB, 4:1, hard knee and 10 ms attack. Lin gives 0.5 and Log 0.401739. Line 203 checks recovery only. Removing input sanitizing left all 64 bad-block frames nonfinite and passed. Also check that block against silence.

Reading 17 remains open for fresh defaults and Auto Release, the stepped curve, burst attack and release, impulse delay and the provisional Makeup, RMS and mix laws. No Live match inferred.

## SC-88 Glue Compressor review 1 · Codex Pro recorder · 21 December 2026

For win: review of codex/browser-glue-compressor at 704b94da5: LAND AFTER FIXES (finding 1, lowering Range leaves gain reduction above the new limit)

1. At 48 kHz play 0.5 on both channels for ten seconds at defaults. Move Range from 70 to 0 dB while the tone continues. Output is still 0.29593 a second later, 4.56 dB down. At Range 3 dB the result is 0.24343, 6.25 dB down. Fixed 1.2 s Release reproduces both. The Range limit should apply to the audible reduction. Expect 0.5 at zero and at least 0.35397 at 3 dB (Live manual p. 587 and the core’s Range contract). In `src/adi/dsp/glue_compressor.cpp:59,81–90,105` the cap applies to the target alone. Clamp both stored reductions to the new limit when Range falls so the Auto follower cannot reintroduce the excess. Extend `tests/test_glue_compressor.cpp:81` with a move during compression.

Windows WERROR with JUCE and Pd. Passed 49/49 including the 27 GUI targets, five export probes, browserDynamics, browserDevices, Glue Compressor and native/Pd. Native smoke and all six tracked validate_*.py scripts passed. The ready line does not identify a seventh validator or list every suite. No Pd-off or Live run. The additional host checks reproduced finding 1 at the automation frame and one second later. All eight controls round-tripped independently. Plain and staged insert, Undo, Redo, save, reopen and render passed. Makeup, Soft Clip and Dry/Wet changed at the requested frames with zero latency and no allocation. No lock found on the new audio path.

Removing only the catalogue and native registrations failed the Glue Compressor Browser, catalogue and native/Pd checks. Restoring them passed all three, with zero native/Pd error.

The unchanged core suite caught 15 of 16 single faults including a callback allocation and the 3.14 dB Auto switch regression. One coverage gap in `tests/test_glue_compressor.cpp:166–170` remains. Checking only a loud left lets a left-only detector pass. Swap the channels too. With 0.01 left and 0.5 right at defaults the isolated fault gives unity gain on both channels, while this head correctly gives 0.29907 on both.

Reading 19 still needs the fresh defaults, stepped curve and knee, Auto recovery after short and sustained bursts, and Soft Clip peak and harmonics. Detector, mix law and Live agreement remain provisional.

## SC-88 Gate review 1 · Codex Pro recorder · 21 December 2026

For win: review of codex/browser-gate at cf04606ac: LAND

This verdict covers the Gate changes over 704b94da5. Keep the DEV-22 order and the earlier Compressor and Glue Compressor findings in force.

Windows WERROR, JUCE and Pd enabled. Passed 50/50 including the 27 GUI targets, five export probes, browserDynamics, browserDevices, Gate and native/Pd. Native smoke and all six tracked validate_*.py scripts passed. The ready line does not name the seventh or enumerate every suite. No Pd-off or Live run.

All eight defaults and separate control round trips passed. In plain and staged songs after insert, Undo, Redo, save and reopen at 48 kHz, audio began at frame 480 with 10 ms Lookahead, frame 0 with it off, both active and bypassed. Floor −20 dB returned 0.025 for 0.25 below Threshold. Automating Floor to 0 dB and bypassing separately each returned 0.25. Floor and Flip moved at the requested frames with no allocation. No lock found on the new audio path.

Dropping bypass latency failed exactly the two delayed devices’ bypass checks. Removing Gate catalogue and native registration failed Browser, catalogue and native/Pd checks. Restored runs passed with zero native/Pd error. The core suite caught 19 of 20 temporary faults including an allocation. A nonblocking coverage gap in `tests/test_live_gate.cpp:159` lets a detector listening only to the left pass. Swap the channels too. At defaults with 0.001 left and 0.5 right the faulty version silenced both while this head passed both at unity.

Reading 20 remains open for ranges and defaults, the detector, hysteresis and attack and release shapes, Hold timing and restart, Flip at −20 dB Floor, and reported lookahead. No Live agreement claimed.

## Reader changes during playback, both review findings · Codex Pro DAW builder · 21 December 2026

DF-E134 follow-up · commitKeepsClipSounding in adi_ui_document_tests. Planned two fixes with failing checks, size open. Final +193/−15 beyond the pan fix in #979. Main through #978, includes 1a7b1458e. The mute check first failed the reader identity test. Delaying just the replacement then failed eight checks across four edits. The mute now keeps the reader. At a cold handoff the old graph plays until the new pages cover playback. Owner ticks retry only the latest edit. Drivers that prime directly can complete the handoff too. The driver checks the actual block without waiting.

MSVC warnings as errors. The first wider run exposed pitch and Warp drivers that prime without owner ticks. Both passed after the direct prime change. All 79 suites below and native smoke passed at 38e4bd688. A temporary replay over plain and staged 1.30 songs passed 606 checks in 12 runs, including ten with normal worker timing on the later clip and Beats Warp. A document tick could supersede a reader sooner than the probe expected. Final test-only change follows the current reader. All 27 GUI suites, five export checks and native smoke passed again on the final tree.

Passed adi_analyser_taps_tests, adi_audio_recording_tests, adi_automation_recording_tests, adi_clip_edit_tests, adi_clip_envelopes_tests, adi_clip_pitch_render_tests, adi_clip_pitch_tests, adi_clip_playback_tests, adi_device_host_tests, adi_edit_plan_playback_tests, adi_external_tempo_tests, adi_freeze_capture_tests, adi_freeze_commands_tests, adi_freeze_group_tests, adi_gesture_graph_tests, adi_gesture_playback_tests, adi_gesture_tests, adi_graph_tests, adi_graph_workers_tests, adi_heavy_job_playback_tests, adi_launch_data_tests, adi_midi_clips_tests, adi_mix_clip_tests, adi_mix_document_tests, adi_mix_eq_host_tests, adi_mix_eq_pipeline_tests, adi_mix_eq_tests, adi_mix_functions_tests, adi_mix_limit_chain_tests, adi_mix_limiter_owner_tests, adi_mix_limiter_tests, adi_mix_parameter_feed_tests, adi_mix_pdc_pin_tests, adi_mix_pipeline_document_tests, adi_mix_render_intent_tests, adi_mixer_tests, adi_note_overlap_playback_tests, adi_offline_capture_tests, adi_pitch_playback_tests, adi_quiet_gesture_tests, adi_recording_commands_tests, adi_render_queue_tests, adi_session_arrangement_isolation_tests, adi_session_launch_persisted_tests, adi_session_ops_tests, adi_session_performance_capture_tests, adi_session_performance_graph_tests, adi_session_r3_worker_tests, adi_session_scene_clock_tests, adi_session_tests, adi_session_warp_integration_tests, adi_session_warp_overlay_delay_tests, adi_track_delete_tests, adi_track_recording_tests, adi_transport_generation_tests, adi_transport_info_tests, adi_transport_settings_tests, adi_transport_tests, adi_ui_analysis_comparison_tests, adi_ui_document_tests, adi_ui_eq_pages_tests, adi_ui_export_batch_midi_tests, adi_ui_export_doors_tests, adi_ui_export_drop_tests, adi_ui_mix_functions_tests, adi_ui_native_export_tests, adi_ui_param_capture_tests, adi_ui_quit_export_tests, adi_ui_shared_analysis_tests, adi_ui_shared_spectrum_tests, adi_ui_shell_tests, adi_ui_spectrum_average_tests, adi_ui_spectrum_slope_tests, adi_ui_stack_model_tests, adi_ui_triggered_scope_tests, adi_ui_window_state_tests, adi_warp_actions_tests, adi_warp_playback_tests, adi_warp_tests.

Validators passed validate_ci.py, validate_ops.py, validate_parity.py, validate_pd.py, validate_schema.py, validate_starter_drums.py and test_land_checks.py.

For win: codex/reader-swap-ready at e91cddcb5 is ready

## SC-88 Limiter review 1 · Codex Pro recorder · 21 December 2026

For win: review of codex/browser-limiter at b498deb6a: LAND AFTER FIXES (finding 1, saved L/R and M/S start in Stereo)

1. Render a reopened 48 kHz song starting with constant left 0.5, right 0.03. Use Standard, 3 ms Lookahead, Ceiling −18 dB, default Gain. With L/R saved, right should pass at 0.03. It starts at 0.007709 on frame 144 and reaches 0.03 at frame 287. With M/S saved the first output pair is 0.126767 and 0.007501 instead of 0.251785 and zero. Plain and staged songs agree after Undo, Redo and reopen. The core with Link set before prepare gives the expected pair immediately. In `src/juce/builtin_host.cpp:633–638` preparation precedes saved controls. `src/adi/dsp/live_limiter.cpp:32,84–93,166–174` starts in Stereo and treats the restored Link as a live switch, filling and fading in the saved path. Start with full weight on the selected link before the first nonempty block after prepare. Preserve the fade for later changes. Add the unequal-channel restore test at the first audible frame.

Windows warnings as errors, JUCE and Pd enabled. Passed 52/52 on the unchanged head, including all 27 GUI targets, five export probes, browserDynamics, limiterDevice, browserDevices, adi_live_limiter_tests, adi_dsp_tests and adi_pd_native_devices_tests. Native smoke, all six tracked validate_*.py scripts and test_land_checks.py (186 checks) passed. The ready line does not enumerate all suites or identify the seventh validator. No Pd-off or Live run. Separate host probes failed 4 of 848 checks, all four in finding 1. Keep the DEV-22 landing order after Gate.

All six controls round-tripped independently. A 0 dB lane and bypass separately passed the original channels after the reported delay. Ceiling automation on 0.5 at frames 16 and 48 produced 0.125893 and 0.015849 immediately, with no allocation. No lock found in the new process path.

The previous shared limiter core failed all nine lowered-ceiling checks. The current core passed 58/58. Forcing 3 ms and unity ceiling failed twelve host checks across active and bypass latency, restoration and all three links. Removing the catalogue and native registrations failed Browser, catalogue and native/Pd. All three restored runs passed with zero native/Pd error.

Two coverage gaps survived the separate core faults. `tests/test_live_limiter.cpp:175–179` uses mono for M/S, so substituting L/R passed. Use the unequal signal in finding 1. At lines 485–499 Release changes only under the allocation check, so forcing 300 ms passed. After 10 ms at 0.5 then 100 ms at 0.03, Ceiling −18 dB, the 1 and 3000 ms settings gave 0.030000 and 0.008257. The fault gave 0.013673 at both. Check that difference.

Reading 21 still needs defaults and ranges, Auto Release, lookahead delays, sample and true peaks in each mode, Soft Clip curve and harmonics, and hard-left M/S levels. Earlier device readings 17, 19 and 20 remain open. No Live agreement claimed.

## Crop Clip · Codex Pro recorder · 21 December 2026

SC-185 · cropAudioModulation · review fix +180/−3 in 42ef291e1, following the original 420-line plan for the row. Crop now keeps linked envelope values at both cut edges and advances independent envelopes by the elapsed beats, including their own loops. An unreadable lane stops the edit before any sample is published. No schema change.

Before the fix, 18 comparisons failed across six Gain cases. The 512-frame renders now agree before and after Crop, Undo, Redo and reopening a copy. The step at beat 8 keeps its peak of 0.243674 for both clocks. The repeated six-beat loop keeps 0.186454. The ramp retains 0.4375 and 0.8125 at the edges. All 167 material checks and 27 focused GUI checks passed.

For win: codex/audio-crop at 8a29df383 is ready through main #979. Passed on Windows with warnings as errors, JUCE on and Pd off. All 45 suites passed (adi_clip_playback_tests, adi_mix_functions_tests, adi_mix_limiter_tests, adi_mix_document_tests, adi_mix_render_intent_tests, adi_mix_pdc_pin_tests, adi_mix_eq_tests, adi_mix_eq_host_tests, adi_mix_eq_pipeline_tests, adi_mix_parameter_feed_tests, adi_clip_properties_tests, adi_analyser_taps_tests, adi_ui_param_capture_tests, adi_clip_details_tests, adi_media_ops_tests, adi_warp_actions_tests, adi_warp_playback_tests, adi_clip_edit_tests, adi_edit_plan_tests, adi_edit_plan_playback_tests, adi_material_commands_tests, adi_midi_clips_tests, adi_automation_splice_tests, adi_ui_analysis_comparison_tests, adi_ui_spectrum_slope_tests, adi_ui_spectrum_average_tests, adi_ui_shared_analysis_tests, adi_ui_document_tests, adi_ui_window_state_tests, adi_ui_stack_model_tests, adi_mix_clip_tests, adi_mix_limit_chain_tests, adi_mix_pipeline_document_tests, adi_ui_shell_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests, adi_ui_eq_pages_tests, adi_ui_native_export_tests, adi_ui_quit_export_tests, adi_ui_export_drop_tests, adi_ui_export_doors_tests, adi_ui_export_batch_midi_tests, adi_ui_triggered_scope_tests, adi_history_stored_tests, adi_mix_limiter_owner_tests). Native smoke, validate_ci.py, validate_ops.py, validate_parity.py, validate_pd.py, validate_schema.py, validate_starter_drums.py and test_land_checks.py passed.

## Branch reviews · Codex Pro inspector · 22 December 2026

SC-295 and SC-307 · codex-work/drum-browser at a92ac809f

Instruments, All and Drums each showed one Drum Rack with the same catalog identity. Reverting only ui_browser.cpp failed the new Instruments and All checks. Drums already had one entry. In a separate run, deliberately adding a second Drums entry failed only that check. Restored branch passed all 65 focused checks.

With 16 extra local checks I verified loading a previous favorite, marking the catalog entry, the neighboring Instrument Rack, an unrelated search and instrument hot-swap. The staged kit survived Undo, Redo and reopening a saved copy. A plain project listed the rack once and accepted insertion, Undo and Redo. Removed the probes and verified a clean tree.

MSVC Debug with warnings as errors and the device tier enabled. All 27 GUI suites, five export probes and native application smoke passed. The deliberate assertion probe and same two 32-byte shutdown allocations appeared with and without the product change. I exercised the browser and document in the test application. No separate manual window walk or Mac or Linux run.

For win: review of codex-work/drum-browser at a92ac809f: LAND

SC-308 · codex-work/drum-chain-info at 45a72eed0

No findings within the ruling. The staged Drum Rack title offers each child chain its own Info Text and colour commands. Generic chain preset saving stays unavailable for drums. No storage change.

With the product change removed and the submitted tests unchanged, the missing chain menu was the only failure in 67 checks. Removing just the Save Preset guard gave one failure in 69 on the unsafe command. Restored head passed 69/69.

My temporary drumEditor checks passed 84/84. With drum storage alone the chain submenu stayed hidden. I enabled the two annotation tables and refreshed the project view before checking the menus on Kick, Hat, the empty chain and the Room return. I selected the last swatch for Hat and the first for Room. A stale chooser could not replace a newer selection. Clearing, Undo and Redo preserved the other chain. A saved copy reopened with Hat’s text, colour and Receive note on the same chain. I removed the temporary checks before running the submitted suites.

Windows MSVC Debug with warnings as errors. All 27 GUI suites, five export tests and native application smoke passed. The shell assertion is the deliberate assertion check. The same two 32-byte allocations appeared at shutdown with and without the change. I exercised menu actions in the test application. No separate manual walk, Mac or Linux run.

For win: review of codex-work/drum-chain-info at 45a72eed0: LAND

SC-362 · codex-work/octave-label at 410b14153

No findings on the contrast change. One label crosses the key edge, with each part painted against its own background. Scale behaviour, spelling and storage are unchanged.

With only the product change removed, the D sharp 3 contrast check was the sole failure in 11,182 shell checks. The clean head passed all 11,182. My temporary controlBarScale run passed 333 checks including all four themes, five spelling options, folded and unfolded rows, idle and sounding D sharp, and heights of 9, 12 and 24 pixels. I inspected the offscreen renders of folded keys at double resolution. The combined sharp and flat spelling still uses an ellipsis in the existing width, so that option’s pixel count measures visible ink and cannot establish that an octave digit is present. I removed the temporary checks before the suite run.

Windows MSVC Debug with warnings as errors. All 27 GUI suites, five export tests and native smoke passed. The shell assertion is deliberate. The full shell printed 1,068 debug allocation records at shutdown both with and without the change. No separate desktop walk, Mac or Linux run.

For win: review of codex-work/octave-label at 410b14153: LAND

## Groove review fixes · Codex Pro recorder · 22 December 2026

SC-240 · Both findings from the second review of #981. Planned two small fixes with playback, Commit and Browser checks. Final +76/−13 in four files. `grooveRandomShortNotes` checks 64 short notes in playback, stored durations on Commit and playback afterward. Random keeps the two edges at least 1/480 beat apart. `grooveFileImport` checks that a plain song hides .agr files in a Place and search while keeping a same-name MIDI file. Import and Undo remain covered in songs with grooves.

Both checks failed first. Focused MIDI 34/34 and UI 103/103 passed. Merged main through #982. Windows Debug with warnings as errors passed 46/46 suites including every GUI target and five export probes. Six validators passed.

For win: codex/groove-random-floor at 8dc96009a is ready

## Live readings and note editing · Codex Pro inspector · 22 December 2026

For win: codex/note-chance-deviation at d1a95456d is ready, merge of main only (a9252a3ab through #990). Resolved conflicts by hand in adi_daw/CMakeLists.txt, adi_daw/collab/RESERVATIONS.md, adi_daw/src/adi/engine/midi_clips.cpp, adi_daw/src/juce/ui_shell.cmake, adi_daw/tests/test_ui_shell.cpp. Kept both staged schema definitions, the 1.45 and 1.51 reservations with 1.52 free, groove selection and Play One membership, and both shell checks. No other edits. MSVC Debug with warnings as errors passed all 32 related suites and all 27 GUI suites named at d7772c930, the five export probes, native smoke and all three PC keymaps. The shell passed 11,024 checks, including the deliberate assertion probe. The debug runtime still printed its shutdown leak report as before the merge.

## Drag a groove file into a MIDI track · Codex Pro recorder · 27 December 2026

CLAIMED SC-240, recorder, 2026-12-27. Follow-up to grooveFileImport. Live 12 chapter 14.2, drag a groove file from a Browser Place to empty MIDI track space, edit the notes and extract a new groove. Test grooveFileImport, about 110 lines planned.

## MIDI input discovery · Codex Pro inspector · 2026-12-27

CLAIMED SC-52, inspector, 2026-12-27 · Apply the chosen Track preference to a second input of the same name when the saved keyboard is still connected. Leave the factory choice pending its Live reading. Plan 6 source lines and 36 checks and setup lines in the MIDI ports test.

## Clip View and ordinary editing · checker · 27 December 2026

SC-107 and SC-109 need an install and a screen walk. SC-157 backup retention belongs to the song trash work. SC-165 already has testDamagedProjectIsRefused and the truncated file warning is claimed separately.
CLAIMED SC-211, checker, 2026-12-27 · remaining Tones Grain Size and Complex Pro Formants edits in Clip View, warpModeControls, planned 45 test and 15 source lines. The original controls landed in #948. No format or playback change.

## MIDI input discovery · Codex Pro inspector · 2026-12-27

SC-52 · adi_ui_shell_tests, MIDI ports in main. Planned 6 source and 36 test lines, final +8/−3 source and +35 tests. The second keyboard now gets the selected Track preference when its namesake remains connected. The first keeps its own Track and MPE switches. Changing the preference later leaves both choices intact. Both new assertions failed at 749ab4a41 and passed with the fix. No change to the provisional factory setting.
For win: codex/sc52-new-midi-input at d5915a11e is ready. Merged #1014. Warnings as errors, all six validators, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. Both full runs flagged the library suite at its time limit. The unchanged merged binary passed three isolated runs in 3.13, 2.29 and 3.00 seconds. Of 395 core suites, 393 passed on the full merged run, one passed on repeat and one optional external loudness comparison skipped because its executable was absent.

## Clip View fine adjustments · checker · 27 December 2026

SC-211 · clipWarpSwitch · planned 45 test and 15 source lines, final tests +72/−1 and source +16/−7. Shift+Down and Shift drag both lost fractional edits in Tones Grain Size and Complex Pro Formants. All four failures reproduced before the fix. One Undo restores the previous value. Beats still takes ten fine steps to change the integer envelope. No format or sound change. First full run timed out in adi_library_tests. After merging #1014 that test passed in 3.12 s with the same limit. All six validators, core (395 listed, one self-skip in adi_loudness_ffmpeg_tests), four window, four export and four plug-in suites finished without failures. The 24 additional window suites passed separately, covering all 27 workflow targets.
For win: codex/sc211-clip-warp-edits at 6afcbeb5e is ready

## Arrangement groove drops · Codex Pro inspector · 2026-12-27

CLAIMED SC-228, inspector, 2026-12-27 · follow-up to the landed groove picker. Drop a built-in swing on an Arrangement clip after editing a same-name pool entry. Keep the edited pattern and its other users intact. Plan 45 test lines in groovePicker and 8 source lines. No file import or format changes.

## Clip envelope drawing · checker · 27 December 2026

SC-217 Transposition drawing is already on main in envelopeBreakpointStaysChosen (#1014).
CLAIMED SC-217, checker, 2026-12-27 · remaining Sample Offset lane drawing, stored values and Undo in Clip View, clipWarpSwitch, planned 45 test and 12 source lines. No format or playback change.

## Groove file drag · Codex Pro recorder · 27 December 2026

SC-240 · grooveFileImport · 110 lines planned, +95/−10. In a song with Groove storage, dragging a groove file from a Place to a free MIDI lane inserts and selects playable notes in one edit. The test failed first at the drag and then caught the stale selection. It checks the note content, a velocity edit, Extract Groove and Undo. No file format change. The 112 focused checks passed. Through #1014 with warnings as errors, all six validators, 394 core tests, four window suites, four Export and four plug-in suites passed, with the optional FFmpeg comparison skipped. All 27 Windows GUI targets passed. The additional native Export check timed out with the Save dialog open on both this branch and unmodified main at efdcd1d56.
For win: codex/daw-rows-recorder at f58715e82 is ready for review, with the same native Export timeout as main.

## Rack extraction in an ordinary song · Codex Pro recorder · 27 December 2026

CLAIMED SC-304, recorder, 2026-12-27. Remaining plain-song drag coverage in rackMixer, no staged rack tables. Plan about 55 lines for a chain dropped into the mixer, its devices and Undo.

## Sample Offset selection · checker · 27 December 2026

SC-217 · clipWarpSwitch · planned 45 test and 12 source lines, final tests +50 and source +11/−3. A click near a breakpoint with a one pixel slip moved it and added an Undo step. Reproduced before the change. Audio clip envelope points now use the shared drag threshold. The test reads the stored Sample Offset at both signs, selects near the edge, drags away and back, moves the same point and undoes the drag and insertion separately while keeping Gain. All six validators, the core run (395 listed, one self-skip in adi_loudness_ffmpeg_tests), four window, four export and four plug-in suites finished without failures. All 24 additional window suites passed separately. This covers point editing in the staged format.
For win: codex/sc217-offset-drawing at bea65d532 is ready

## Track mono output chooser · checker · 27 December 2026

CLAIMED SC-615, checker, 2026-12-27 · remaining track Ext. Out channel menu only. The separate Main fold and track sum are already on main. Plan about 45 test and 45 product lines for routingChooserMenus, including unavailable destinations and Undo. Keep the existing storage gate.

## Rack chain drag in an ordinary song · Codex Pro recorder · 27 December 2026
SC-304 · rackMixer in adi_ui_shell_tests · planned +55, final +57 / -4. Both the Chain List and mixer paths move Keys with its nested rack, leave Bass in place and restore the original branch in one Undo without staging the chain mix table. The application already supported this. Drum extraction still depends on the staged format.
Warnings as errors, 69 focused checks and all 27 GUI targets passed. The full run had one library timeout, which passed on the same commit in 5.75 seconds in isolation. The optional FFmpeg check was skipped. The separate native export probe still cannot press Save on the private test desktop, also reproduced on main at efdcd1d56.
For win: codex/plain-rack-drag at 9aacfd497 is ready

## Native export on the private test desktop · Codex Pro recorder · 27 December 2026
SC-506: original walk already on main, test adi_ui_native_export_tests.
CLAIMED SC-506 follow-up, recorder, 2026-12-27. The current private desktop run reaches the native chooser on main and times out before the driver posts a click. Plan about 35 test lines to isolate the failed step and correct the driver if possible. Keep the private desktop and child identity checks and the rendered audio checks.

## Arrangement groove drops · Codex Pro inspector · 2026-12-27

SC-228 · Dropping a factory swing on a warped Arrangement clip used an edited namesake even when its timing had been turned off. The clip stayed straight. The picker now compares the groove settings and notes before reusing an entry. An edited groove remains available for its other clips. The test covers reuse, the audible offbeat and Undo. Planned 8 source and 45 test lines, final +6/−2 source and +55 tests including a guarded lane hit and fixture cleanup.
For win: codex/sc228-arrangement-swing at b08b01ff1 is ready against #1014. Two of 116 focused checks failed at df8ae6479 and all passed with the fix. Both focused runs printed a debug allocation dump on exit. Warnings as errors, six validators, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. Of 395 core suites, 394 passed and the optional external loudness comparison skipped.

## Chance keyboard editing · Codex Pro inspector · 2026-12-27

CLAIMED SC-230, inspector, 2026-12-27 · follow-up to the landed Chance lane. Check Up, Shift+Down and Enter after typing an unconfirmed percentage. Live 12 §10.5.13 distinguishes arrow edits from typing a value and confirming it. Plan 16 test and 4 source lines in clipViewTime and NoteEditor. No format change.

## Chance keyboard editing · Codex Pro inspector · 2026-12-27

SC-230 · clipViewTime in adi_ui_shell_tests. Up and Shift+Down now clear unconfirmed Chance digits. An arrow shows the edited probability and typing again starts a fresh number, including at the upper limit. Planned 4 source and 16 test lines, final +1 source and +12 tests. The isolated regression failed three of 40 checks at 42de9a5fc and passed all 40 after the fix. Both focused runs printed a debug allocation dump on exit.
For win: codex/sc230-chance-keyboard at 1b7efda92 is ready against #1014. Warnings as errors, six validators, 27 GUI workflow suites, seams, four export and four plug-in suites passed. The full core run reported two failures in 395 suites and skipped the optional external loudness comparison. UDP discovery missed its local result and the library suite timed out. Both unchanged binaries passed three isolated repeats each (discovery 0.69, 0.66 and 0.48 seconds, library 6.18, 2.63 and 4.67 seconds).

## Controller layout counts · Codex Pro inspector · 2026-12-27

CLAIMED SC-242, inspector, 2026-12-27 · follow-up to staged Custom layouts. In routingChooserMenus check that a pasted negative or decimal count cannot become a different whole number and enter history. See the invalid input rule in the 20 December reading. Plan 12 test and 3 source lines. No format, mapping or tuning changes.

## Track mono output chooser · checker · 27 December 2026

SC-615 · `routingChooserMenus` · planned about 45 test and 45 product lines, final tests +53/−3 and product +50/−36. Seven failures first. The track menu offers configured singles after pairs and rechecks a choice before applying it. Mono-only devices start on their first enabled single. Output Config warns on disabling an active mono route. Undo, retained routes and meter colour passed. Existing 1.31 gate unchanged. All 27 window targets passed. The full run had a Session Warp transition failure and library timeout, both passed on the same commit when retried. Loudness self-skipped.

For win: codex/sc615-track-mono-menu at b93a431de is ready

## RAM mode on selected audio clips · checker · 27 December 2026

CLAIMED SC-219, checker, 2026-12-27 · follow-up on the multi-clip selection in Clip View only, after the original single-clip work landed. Live 12 sections 8.4.5 and 8.13. Plan about 35 test and 25 product lines in clipViewMulti and Clip View. Check mixed settings, one Undo and existing format gate.

## Controller layout counts · Codex Pro inspector · 2026-12-27

SC-242 · routingChooserMenus in adi_ui_shell_tests. The staged editor now validates a complete pasted count. Return after −3 and focus loss after 1.1 keep the previous counts without a save. A pasted 03 commits 3 once. No change to keyboard mapping or file format. Planned 3 source and 12 test lines, final +1/−1 source and +17 tests. Three checks failed at 629c3a62f. All 553 passed after the fix. Both focused runs printed a debug allocation dump on exit.
For win: codex/sc242-layout-counts at 8deddfdf8 is ready against #1014. Warnings as errors, six validators, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. Of 395 core suites, 394 passed and the optional external loudness comparison skipped.

## Rack chain colours · Codex Pro inspector · 2026-12-27

CLAIMED SC-308, inspector, 2026-12-27 · follow-up on the staged chain palette in browserDevices. A second click on the current colour should leave Undo on the original colour edit. Plan 12 test and 2 source lines. No palette or format change.

## RAM mode on selected audio clips · checker · 27 December 2026

SC-219 · `clipViewMulti` · planned about 35 test and 25 product lines, final tests +39/−0 and product +25/−4. Adding a second audio clip hid RAM before the change. The primary clip sets the direction as for Loop. Mixed selections are half lit and only changed clips enter the Undo step. Verified the storage gate, both Warp states, mixed values and Undo. No format change. The full run and all 27 window targets passed with one loudness self-skip.

For win: codex/sc219-selected-clips-ram at 6f5bf6cfa is ready

## Remove the selected tuning · checker · 27 December 2026

CLAIMED SC-241, checker, 2026-12-27 · follow-up after #1004 for the loaded Tuning section only. Live 12 chapter 15 allows Delete on the selected tuning. Plan about 35 test and 55 product lines for browserTunings, preserving other keys and notes, Undo and the Browser Delete guard elsewhere. No change to tuning file support or the format.

## Rack chain colours · Codex Pro inspector · 2026-12-27

SC-308 · browserDevices in adi_ui_shell_tests. Clicking the current rack chain colour a second time now keeps Undo on the original colour edit. No change to the staged format or palette. Planned 2 source and 12 test lines, final +1/−1 source and +17 tests. One check failed at 9bbed6f16, then all 206 passed. Both focused runs printed a debug allocation dump on exit.
For win: codex/sc308-chain-colour at 5f3b444e4 is ready against #1014. Warnings as errors, six validators, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. Of 395 core suites, 394 passed and the optional external loudness comparison skipped.

## Hosted X-Y release · Codex Pro inspector · 2026-12-27

CLAIMED SC-326, inspector, 2026-12-27 · follow-up to hostedPanelXY. Test a mouse release beyond the last drag event on a staged hosted panel. Check both final values and one Undo, without sending an extra move at an unchanged position. Plan 15 test and 9 source lines. No panel or format change.

## Remove the selected tuning · checker · 27 December 2026

SC-241 · `browserTunings` · planned about 35 test and 55 product lines, final tests +45/−0 and product +47/−6. Click and Delete failed first. The selected assignment can now be cleared in one edit. Undo restores the degrees. The source file, original notes and surrounding key changes stay intact. A key change clears selection. Delete in results remains harmless. After #1015 all 27 window targets passed. The scanner deadline case failed during the full run, then all four plug-in checks passed on the same commit. One loudness self-skip.

For win: codex/sc241-remove-loaded-tuning at d4ae2977b is ready

## MIDI tool Division reset · checker · 27 December 2026

CLAIMED SC-243, checker, 2026-12-27 · follow-up after #986 for Delete on the focused Division chooser. The 20 December reading gives 1/16 for Euclidean. Plan about 25 test and 15 product lines for clipViewTools. Check keyboard focus, preview and unchanged song history.

## Hosted X-Y release · Codex Pro inspector · 2026-12-27

SC-326 · hostedPanelXY in adi_ui_shell_tests. A quick release past the last drag updates both axes and leaves one Undo step. A stationary release sends no duplicate movement. Planned 9 source and 15 test lines, final +9/−1 source and +17 tests. One failure at 475fda03c, then all 77 passed. The focused runs also printed a debug allocation dump on exit.
For win: codex/sc326-xy-release at e76879a56 is ready against #1015. Warnings as errors, six validators, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. Of 395 core suites, 393 passed in the full run and the optional external loudness test skipped. adi_session_warp_integration_tests failed on the successor grid during the tempo ramp, then passed three consecutive isolated repeats. No engine changes.

## Waveform selection · Codex Pro inspector · 2026-12-28

CLAIMED SC-210, inspector, 2026-12-28 · follow-up to clipWarpSwitch. Warp Selection should use the portion dragged out in the Sample Editor, including a release beyond the last drag event. Live 12 chapter 9. Check the resulting stretch, cancellation on return to the start and Undo. Plan 12 test lines and 4 source lines. No menu or format change.

## Selected audio clip properties · q-builder · 2026-12-28

CLAIMED SC-208, q-builder, 2026-12-28 · follow-up to clipViewMulti. Apply Clip View Gain, Pitch, Detune and Time Signature edits (typing, dragging/stepping and Delete reset) across all selected audio clips in one Undo step, disabling Pitch/Detune when any selected clip uses Re-Pitch, per Live 12 §8.13. Plan about 55 test lines in clipViewMulti and 45 source lines in ui_clipview. No format change.

## Edit menu Delete with Browser or Undo History focused · l-builder-b · 28 December 2026

CLAIMED SC-681, l-builder-b, 2026-12-28 · follow-up to `browserDeleteKeepsSong` for the still-open menu Delete case. While the Browser or the Undo History has keyboard focus, `Edit > Delete` in the menu is disabled and leaves the song's selected track, clip and Undo history untouched, while returning focus to the Arrangement still deletes normally. Plan about 12 source lines in `ui_shell.cpp` and 50 test lines in `browserDeleteKeepsSong`. No format change.

## Selected audio clip properties · q-builder · 2026-12-28

SC-208 · `clipViewMulti` in `adi_ui_shell_tests`. Planned about 45 source and 55 test lines, final +83/−45 source (`ui_clipview.cpp`, `ui_clipview.hpp`) and +113 tests (`test_ui_shell.cpp`, including `--clip-multi-only`). Typed, dragged and Delete-reset Clip Gain, Pitch, Detune and Time Signature now act across every selected audio clip in one Undo step, keeping each clip's own detune when setting Pitch, shifting Gain and Detune relatively on drag, showing `*` and a range bar for mixed values, skipping unchanged clips so no-op resets add no Undo step, and disabling Pitch/Detune whenever any selected clip uses Re-Pitch (Live 12 §8.13). No format change. Before the fix, 15 of 124 checks failed in `--clip-multi-only`; after the fix all 126 focused checks passed. Warnings as errors (`ADI_WERROR=ON`), all 6 validators (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`), all 27 GUI workflow targets in `.github/workflows/ui.yml` (full `adi_ui_shell_tests` passing with pinned LAME 3.100 enabled), all 5 Windows Export checks and Windows native window smoke passed.
For win: gemini/sc208-audio-multi at 60a94ca8f is ready against #1016 (`e0ef47cb4`).

## Waveform selection · Codex Pro inspector · 2026-12-28

SC-210 · clipWarpSwitch in adi_ui_shell_tests. Warp Selection uses the final point of the drag, including a quick release beyond the last move. Returning to the starting beat clears the selection. Planned 4 source and 12 test lines, final +4/−1 source and +11/−1 tests. Two failures at 33016ddb9, then 168/168 checks passed on the merged head. Focused runs printed the deliberate assertion probe and a debug dump of two 32-byte allocations before and after the fix.
For win: codex/sc210-waveform-release at e3b2b8b17 is ready against landing 33. Warnings as errors, six validators, 394 core suites, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. The optional external loudness test skipped. No format or engine changes.

## Note variation markers · Codex Pro inspector · 2026-12-28

CLAIMED SC-230, inspector, 2026-12-28 · follow-up to the landed note lanes. Check Chance and velocity deviation when the release moves past the last drag event, a click without movement and Undo. Live 12 sections 10.5.12 and 10.5.13. Plan 12 test lines and 4 source lines. No format change.

## MIDI clip envelope Delete and Escape · q-builder · 2026-12-28

CLAIMED SC-226, q-builder, 2026-12-28 · follow-up to `clipControllerEnvelopes`. While the MIDI Clip Controller Editor (`ClipControllerEditor`) has keyboard focus, route `Edit > Delete` and any remapped Delete key to the selected controller breakpoint (disabled and leaving the clip/track untouched when none is selected, matching `AudioEnvelopeEditor`), and clear breakpoint selection on `Escape`. Plan about 25 source lines (`ui_clip_controller`, `ui_shell`) and 45 test lines. No format change.

## MIDI tool reset keys · checker · 28 December 2026

SC-243 · `clipViewTools` · planned about 25 test and 15 product lines, final tests +46/−0 and product +15/−7 including both Velocity Shaper limits. Delete with Division focused recorded Delete Clip before the fix. Delete and Backspace now restore 1/16, preserve the clip and history and update an active preview. Minimum and Maximum Velocity reset independently. After #1016 all 27 window targets passed. The library timeout in the full run passed on retry at the same commit. One loudness self-skip.

For win: codex/sc243-division-reset at 9f9e0b39a is ready

## Note variation markers · Codex Pro inspector · 2026-12-28

SC-230 · clipViewTime in adi_ui_shell_tests. Chance and velocity deviation follow the release height even when the last preview stops elsewhere. A plain click leaves the value alone. One Undo restores the original Chance. Planned 4 source and 12 test lines, final +4 source and +11/−2 tests. Two failures at 74755ba19, then all 44 passed. The focused runs printed the intentional assertion probe and a debug dump of two 32-byte allocations before and after.
For win: codex/sc230-marker-release at 88a3cedbe is ready against landing 33. Warnings as errors, six validators, 394 core suites, all 27 GUI workflow suites, seams, four export and four plug-in suites passed. The optional external loudness test skipped. No format or engine changes.

## Applying a groove file · Codex Pro inspector · 2026-12-28

CLAIMED SC-240, inspector, 2026-12-28 · follow-up to grooveFileImport. A file dragged from a Browser Place onto an existing clip should apply its groove. Live 12 chapter 14. Check import and assignment as one Undo step, rejected drops, and the existing behavior on empty MIDI space. About 28 source and 35 test lines. No new storage or format step.

## MIDI To while the mixer changes · checker · 28 December 2026

CLAIMED SC-277, checker, 2026-12-28 · follow-up on MIDI To after #1004. A channel or No Output picked from a menu opened on one track must never change another track when a strip is reused. Plan about 35 test and 12 product lines for routingChooserMenus including an internal route and hardware choices.

## MIDI clip envelope Delete and Escape · q-builder · 2026-12-28

SC-226 · `clipControllerEnvelope` in `adi_ui_shell_tests`. Planned about 25 source and 45 test lines, final +51/−18 source (`ui_clip_controller.hpp`, `ui_clip_controller.cpp`, `ui_shell.cpp`) and +86 tests (`test_ui_shell.cpp`, including `--clip-controller-only`). While the MIDI Clip Controller Editor (`ClipControllerEditor`) has keyboard focus, `Edit > Delete` and any custom key remapped to Delete now act only on the selected controller breakpoint (disabled and leaving the clip, track and Undo history untouched when none is selected, matching `AudioEnvelopeEditor`), `Escape` clears breakpoint selection and disables `Edit > Delete`, and `rebuildPoints()` clears stale selection IDs. No format change. Before the fix, 8 of 41 checks failed in `--clip-controller-only` and `Edit > Delete` deleted the open MIDI clip; after the fix all 41 focused checks and all 95 `--delete-focus-only` checks passed (`0` steady-frame allocations). Warnings as errors (`ADI_WERROR=ON`), all 6 validators (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`), all 27 GUI workflow suites in `.github/workflows/ui.yml` (27/27 passed), all 5 Windows Export checks (5/5 passed) and Windows native window smoke passed.
For win: gemini/sc226-midi-envelopes at e4373f96a is ready against #1016 (`e0ef47cb4`).

## Built-in device and EQ graph handle release · q-builder · 2026-12-28

CLAIMED SC-455, q-builder, 2026-12-28 · follow-up to `builtinPanelWithoutConfigure`. Apply the final pointer position on mouse release when dragging a built-in device graph handle (paired or single-axis) or an EQ preview handle beyond the last drag event, without sending a duplicate move on a stationary release. Plan about 25 source lines (`ui_builtin_cards.cpp`, `ui_devices.hpp`, `ui_devices.cpp`) and 45 test lines in `builtinPanelWithoutConfigure`. No format change.

## Edit menu Delete with Browser or Undo History focused · l-builder-b · 28 December 2026

SC-681 · `browserDeleteKeepsSong` in `adi_ui_shell_tests`. Planned about 12 source and 50 test lines, final +14/−0 source (`ui_shell.cpp`) and +65/−0 tests (`test_ui_shell.cpp`). Before the fix, 9 of 107 checks failed in `--delete-focus-only` because `Edit > Delete` stayed enabled and deleted the selected track or clip while the Browser (left list, results list, search box) or Undo History (Snapshots tab, Steps tab, list) held keyboard focus. Now `AppCommands::getCommandInfo` disables `Edit > Delete` and `AdiRootComponent::command` refuses it whenever the visible Browser or Undo History holds keyboard focus, including after clicking a menu bar; Undo stays active and returning focus to the Arrangement restores `Edit > Delete`. No format change. All 107 focused `--delete-focus-only` checks passed (the focused run printed the intentional assertion probe and shutdown debug allocation dump both before and after). Warnings as errors (`ADI_WERROR=ON`), all 6 validators (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`), all 27 GUI workflow suites in `.github/workflows/ui.yml` (27/27 passed), all 5 Windows Export checks (5/5 passed) and Windows native window smoke passed.
For win: gemini/sc681-menu-delete at dbc81efa6 is ready against #1016 (`e0ef47cb4`).

## Plugin-output track arm in render admission · l-builder-b · 28 December 2026

CLAIMED SC-691, l-builder-b, 2026-12-28 · follow-up to `shownArmRenders` for the still-open `offlineTracks` note in `src/adi/render/queue.cpp:107`. When a track takes its audio input from another track's plugin output on Monitor Auto, `offlineTracks` reads the stored `track.recordArmed` column instead of the visible button arm (`ShownArm` / `Session::buttonArmed`), causing `offlineAdmissionError`, `unavailableForExport` and `unplayableForExport` to include or omit the source track opposite to what the renderer hears. Plan about 20 source lines in `src/adi/render/queue.cpp` and 65 test lines in `tests/test_ui_document.cpp` (`shownArmRenders`). No format change.

## MIDI To while the mixer changes · checker · 28 December 2026

SC-277 · `routingChooserMenus` · planned about 35 test and 12 product lines, final tests +33 and product +9/−9. No Output, a hardware channel and an MPE zone from a reused strip all failed at e2d8e2ac7. Each now leaves both tracks and Undo untouched. Warnings as errors, 6 validators, 394 core suites, all 27 GUI workflow suites, seams, 4 export and 4 plug-in suites passed. The optional external loudness test skipped.

For win: codex/sc277-midi-route-menu at cac1cd8d0 is ready

## Instrument and rack checks · checker · 28 December 2026

SC-287: already on main, test `browserDevices` for a known instrument.
NEEDS A LIVE READING: SC-287: double-click a saved instrument preset with no track selected, then with an audio track selected. Does each create a MIDI track? Compare dragging the same preset to empty space and onto the audio lane.
SC-295: already on main, test `drumEditor` for occupied pads and the note ruler. Ordinary use awaits the staged format.
SC-303: already on main, test `rackMixer` for chain strips, folds and controls. Ordinary chain levels await the staged format.

CLAIMED SC-309, checker, 2026-12-28 · follow-up on changing the overview during a pad drag. Keep the original source note when moving a bank or a row. Check the platform modifier in Live 12 chapter 24. Plan about 30 test lines in `drumEditor` and 12 product lines. No change to the mapping rules or format.

## Applying a groove file · Codex Pro inspector · 2026-12-28

SC-240 · grooveFileImport in adi_ui_shell_tests. In songs with Groove storage, a Browser file dropped on an existing clip in Arrangement or Clip View uses the same assignment and Warp checks as a pool groove. One Undo removes the assignment and any new pool entry. Empty MIDI space still gets notes. Planned 28 source and 35 test lines, final +19/−10 source and +36/−1 tests. Two failures at a068133f3, then 176/176 passed. Focused runs printed the deliberate assertion probe and debug allocations with identical counts and sizes.
For win: codex/sc240-groove-file-on-clip at e14e6d3e3 is ready for review against landing 33. The full run was red. The shell failed SC-20 live recording peaks once and then passed three full isolated runs. All 27 GUI workflow suites passed including those repeats. Six validators, seams, four export and four plug-in suites passed with warnings as errors. Core had 393 passes, one optional loudness skip and adi_library_tests over its 120-second limit. Four isolated CTest attempts also timed out. The same core-only executable passed 77/77 directly three times with the same test home in 170, 158 and 122 seconds. No core or timeout changes.

## Built-in device and EQ graph handle release · q-builder · 2026-12-28

SC-455 · `builtinPanelWithoutConfigure` in `adi_ui_shell_tests` and `plottedGestures` in `adi_ui_eq_pages_tests`. Planned about 25 source and 45 test lines, final +23/−4 source (`ui_builtin_cards.cpp`, `ui_devices.hpp`, `ui_devices.cpp`) and +117/−0 tests (`test_ui_shell.cpp`, `test_ui_eq_pages.cpp`). Built-in device graph handle drags (paired and single-axis) and Mix EQ preview handle drags now track the last pointer coordinate and apply a release past the last drag event before ending the gesture in one Undo step, while a stationary release sends no duplicate move. No format change. Before the fix (`1540a2b57`), both `SC-455` release checks failed in `adi_ui_shell_tests`; after the fix (`2e0e4a1bb`), `ADI_WERROR=ON`, all 6 validators, 394 core suites (393 passed in the full run with the optional external loudness test self-skipping; `adi_library_analysis_worker_tests` and `adi_library_tests` timed out under parallel load and both passed in isolated reruns on the same commit), all 27 GUI workflow suites in `.github/workflows/ui.yml` (`adi_ui_document_tests`, `adi_ui_window_state_tests`, `seams`, all 24 additional GUI targets including `adi_ui_eq_pages_tests`, plus `adi_ui_shell_tests` in an isolated rerun after a parallel timeout), 4 export suites and 4 plug-in suites passed.
For win: gemini/sc455-graph-release at 2e0e4a1bb is ready against #1016 (`e0ef47cb4`).

## Fade editor and clip fade handle release · q-builder · 2026-12-28

CLAIMED SC-203, q-builder, 2026-12-28 · follow-up to `clipVolumeCurveVisibility` (with SC-196 crossfade slide). Apply the final mouse release position when dragging a Fade Editor curve point, Alt-bending a curve segment, sliding a crossfade cut, or dragging an Arrangement clip fade handle (peak or curve) beyond the last drag event, while preserving drag-threshold clicks, return-to-origin cancellation, stationary release modifiers, and Escape cancel. Plan about 18 source lines in `ui_arrangement.cpp` and 65 test lines in `test_ui_shell.cpp`. No format change.

## Fine slider drags · Codex Pro inspector · 2026-12-28

CLAIMED SC-82, inspector, 2026-12-28 · follow-up on Shift at its fixed finer step. A release can carry movement beyond the last drag event. Check a quick release, a final fine adjustment, a return to the start and a small slip on the shared slider, with one edit boundary. Plan 24 test and 8 source lines.

## Drum pad drags across banks · checker · 28 December 2026

SC-309 · `drumEditor` · planned about 30 test and 12 product lines, final tests +44/−15 and product +11/−8. Two failures at 2beafe65a. The pressed note now moves to the visible target after scrolling, one Undo restores it, and a press on an empty pad cannot pick up another drum. Arrow and overview scrolling use Alt on Windows and Command on Mac for single rows. Tested on Windows only. No change to format or layering rules. Warnings as errors, 6 validators, all 27 GUI workflow suites, seams, 4 export and 4 plug-in suites passed. Of 395 core suites, 392 passed first time and the optional external loudness test skipped. `adi_library_tests` timed out and `adi_library_analysis_worker_tests` missed callback starts. Both passed together on retry at the same commit.

For win: codex/sc309-drum-pad-scroll at b0af3fbc0 is ready

## Save while editing Info Text · checker · 28 December 2026

SC-323: already on main, test `pluginWindows` for editor focus and shortcut handling. The remaining two real window checks are outside off-screen work.
SC-361: already on main, test `timeRulerMenu`. The six choices await the staged format.

CLAIMED SC-367, checker, 2026-12-28 · follow-up on saving a Set before Info Text loses focus. Check the visible draft reaches the file command, a failed write blocks that command without losing the draft and retry adds one Undo step. Plan about 30 test lines in `objectInfoText` and 16 product lines. Existing staged format only.

## Plugin-output track arm in render admission · l-builder-b · 28 December 2026

SC-691 · `shownArmRenders` in `adi_ui_document_tests`. Planned about 20 source and 65 test lines, final +8/−5 source (`src/adi/render/queue.cpp`) and +94/−0 tests (`tests/test_ui_document.cpp`). Before the fix (`048e4dbaf`), 8 checks failed because `offlineTracks` read the stored `track.recordArmed` column for `PluginOutput` receivers on Monitor Auto instead of the visible Arm button (`ShownArm` / `Session::buttonArmed`), causing `offlineAdmissionError`, `unplayableForExport`, `unavailableForExport` and export to follow the stored arm rather than the button. Now `offlineTracks` accepts `ShownArm` and `offlineAdmissionError`, `forEachUnavailable` and `unplayableForExport` pass the visible button arm, while selection-only arming (SC-700) stays excluded. No format change. Warnings as errors (`ADI_WERROR=ON`), all 6 validators, all 27 GUI workflow suites in `.github/workflows/ui.yml` (4/4 slot UI targets including `seams` plus `adi_ui_shared_spectrum_tests`, `adi_ui_mix_functions_tests`, `adi_ui_eq_pages_tests` and all core/mix/analyser targets), 4 export suites and 4 plug-in suites passed. Of 395 core suites, 393 passed in the full run, the optional external loudness test skipped, and `adi_library_tests` exceeded the 120 s CTest limit under load; running `adi_library_tests` directly at the same commit passed 77/77 checks.
For win: gemini/sc691-offline-tracks-arm at 0c48da799 is ready against #1016 (`e0ef47cb4`).

## Save groove from Groove Pool to Browser folder · l-builder-b · 28 December 2026

CLAIMED SC-240, l-builder-b, 2026-12-28 · follow-up to `grooveFileImport` for the missing "Saving a groove to a file" gap settled by `docs/LIVE-READINGS-20-December-2026.md` (section SC-240: a saved groove). Dragging a groove from the Groove Pool onto a writable Browser folder (a Place in the sidebar, Current Project, or a folder/results pane under a Place) writes `<name>.agr` (gzipped Live `<Ableton><Groove>...</Groove></Ableton>` XML with name, length, Base `Grid`, Quantize, Timing, Random, Velocity, notes, and no Global Amount) via `writeGrooveFile`, handles filename collisions cleanly without overwriting existing files, refreshes the library, and round-trips into a new Set through `readGrooveFile` / Browser double-click with every value intact. Plan about 75 source lines (`ui_groove_file.hpp`, `ui_browser.cpp`, `ui_grooves.hpp`, `ui_grooves.cpp`) and 80 test lines in `grooveFileImport`. No format change.

## Fade editor and clip fade handle release · q-builder · 2026-12-28

SC-203 (with SC-196 crossfade slide) · `clipFades`, `clipVolumeCurveVisibility` and `fadeEditorCrossfades` in `adi_ui_shell_tests` (focused flag `--fade-release-only`). Planned about 18 source and 65 test lines, final +30/−21 source (`ui_arrangement.hpp`, `ui_arrangement.cpp`) and +88/−0 tests (`test_ui_shell.cpp`). `FadeEditorPanel::mouseUp` now applies the final release coordinate for interior curve point drags, Alt-drag curve bending, and crossfade cut sliding (while preserving drag-threshold clicks, return-to-origin restoration, and Escape cancel), and `ArrangementCanvas::mouseUp` applies the final release coordinate for clip fade handle drags (peak and curve) when moved beyond the last drag event (preserving stationary release modifiers and Escape cancel). No format change. Before the fix (`fa8a22c48`), all new release checks failed in `--fade-release-only`; after the fix (`8212270b9`), all 344 checks in `--fade-release-only` passed, and `ADI_WERROR=ON`, all 6 validators, 394 core suites (393 passed in the full run with the optional external loudness test self-skipping; `adi_clip_pitch_render_tests` and `adi_library_tests` passed in 9.33 s and 2.61 s in isolated reruns on the same commit), all 27 GUI workflow suites in `.github/workflows/ui.yml` (`ui=4/0` including full `adi_ui_shell_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `seams`, plus all 24 additional GUI targets), 4 export suites and 4 plug-in suites passed.
For win: gemini/sc203-fade-release at 8212270b9 is ready against #1016 (`e0ef47cb4`).

## Fine slider drags · Codex Pro inspector · 2026-12-28

SC-82 · sharedValueSlider and mixerDragLive in adi_ui_shell_tests. The final motion on release counts at the current Shift rate. A quick drag moves selected faders together and one Undo restores both. A one-pixel slip stays a click. Planned 8 source and 24 test lines, final +21/−13 source and +48/−3 tests. Four failures at 354c4b822 and a fifth on selected faders at abaefd844. Then 895/895 and 217/217 passed. Focused runs printed the intentional assertion probe and two 32-byte debug allocations before and after.
For win: codex/sc82-slider-release at 01b992e97 is ready for review against landing 33. Warnings as errors. All 27 GUI suites, seams, six validators, four export and four plug-in suites passed. The full run was red in core with 392 passes, one optional loudness skip, adi_library_tests over 120 seconds and adi_audio_recording_tests reporting “recording did not finalize”. Each passed three isolated CTest runs on the same commit with unchanged deadlines.

## Rack Auto Select · l-builder-d · 28 December 2026

CLAIMED SC-305, l-builder-d, 2026-12-28 · DF-W89 copy before edit, taking over the existing test from l-builder-c. Planned +242 test lines and about +100 implementation lines.

SC-305 · DF-W89 · `rackAutoSelectCopiedBeforeEdit`. Planned +242 test and about +100 source lines. Final +247 test and +81/−24 source. The test-only commit d67995669 failed 12 checks before a later shell timeout. Copy keeps the current switch without an edit, even if the source changes before Paste. Track and device copies, Cut, clip drops, Undo, Redo and reopening a plain song are covered. The interrupted check reported paged Beats and document failures and a history timeout. The complete restarted run on 0c3b3b225 passed with warnings as errors, 6 validators, 394 core suites (optional external loudness skipped), 4 window, 4 export and 4 plug-in suites. All 27 GUI workflow targets passed including six checked separately, plus native export. Rack navigation passed 93 checks. The same two 32-byte debug allocations at exit also appeared in the separate status-only run without the rack checks.

For win: codex/sc305-auto-select-copy at 0c3b3b225 is ready

## Trimming a clip through release · Codex Pro inspector · 2026-12-28

SC-02 is on main, lane presses preserve playback and recording. SC-30 already has trimClipStart for matching drag and release positions.
CLAIMED SC-30, inspector, 2026-12-28 · follow-up on a left-edge trim released beyond the last preview or before the first drag event. Check the saved source offset, fixed end, selection and Undo. Plan 16 source and 28 test lines.

## Native Save on a private desktop · Codex Pro recorder · 28 December 2026
SC-506 follow-up · adi_ui_native_export_tests · planned +35, final +15 / -2 in the driver only. A noninteractive window station hid both controls from IsWindowVisible despite both having WS_VISIBLE. The driver checks the fixture, parent and enabled state and keeps the original deadline. Five passes verified Save, stopped playback and audio in the stereo WAV.
At b0efc63b6 with warnings as errors, all 27 GUI targets passed. The full run had a library timeout and a recording completion failure. Both passed alone on the same commit in 3.44 s and 75.51 s respectively. The optional FFmpeg comparison was skipped.
For win: codex/native-save-private-desktop at b0efc63b6 is ready and already on main in landing 33 (#1016). No second landing needed.

## MIDI output timing behind a slow device · Codex Pro recorder · 28 December 2026
CLAIMED SC-702, recorder, 2026-12-28 · MIDI port follow-up. The audio and meter checks already landed. Test the open MIDI output case with ProjectDocument, the window's MIDI output feed and a held note crossing an automated Track Activator step. Compare the exact release with and without a slow device at two block sizes. Plan about 85 lines in adi_slow_device_tests. No physical ports or format changes.

## Saving a groove to a file · repairs · 2026-12-28

SC-240 · Took over the save portion of l-builder-b’s claim. In grooveFileImport, a Groove Pool drop on a writable Browser folder writes a compressed .agr file. The checks cover collision numbering, nested folders, names, notes and settings in a fresh song. Planned 75 source and 80 test lines, final +174/−36 source and +102/−0 tests. The handover recorded five failures at 46d726898. At b78aea707 warnings were errors, six validators passed and all 27 GUI workflow suites plus seams, four export suites and four plug-in suites passed. No format change.
For win: codex/sc240-save-groove at b78aea707 is ready against #1016 (e0ef47cb4).

## Groove Pool controls through release · repairs · 2026-12-28

SC-682 and SC-698 already on main, tests clipViewDeleteKeepsClip and envelopeBreakpointStaysChosen. SC-678 already on main, test changedSampleStillSaves.
CLAIMED SC-240, repairs, 2026-12-28 · Separate follow-up to groovePoolControls. Editing Quantize, Timing, Random and Velocity currently stores the last drag event instead of the final pointer position. Cover release after a shorter drag, a quick move, returning to the start, Shift and one-step Undo. About 10 source and 65 test lines. No storage or file change.

## Saving from Info Text · checker · 28 December 2026

SC-367 · `objectInfoText` · planned about 30 test and 16 product lines, final tests +32 and product +15/−8. Three failures at 90ac7401f. Save and snapshot now see the visible draft. A rejected edit keeps the draft open and blocks saving. After retry one Undo restores the old text. No format change. Warnings as errors, 6 validators, 394 core suites, all 27 GUI workflow suites, seams, 4 export and 4 plug-in suites passed. `adi_library_tests` timed out at 123.61 s in the full run and passed alone at the same commit. The optional external loudness test skipped.

For win: codex/sc367-save-info-text at 383db72b3 is ready

## Arrangement automation bend release · checker · 28 December 2026

SC-543: already on main, tests `performanceEnvelopes` and `tempoEnvelope` for captured clip automation. The Session window is separate work.
SC-547: already on main, test `songTempoEnvelope` for the tempo map. DF-W83 has a separate ready branch.
SC-629: already on main, test `routingChooserMenus` for Main and Cue pairs and mono outputs in the staged format.

CLAIMED SC-347, checker, 2026-12-28 · follow-up to `automationCurveGestures`. An Alt or Option drag should commit the bend at release even when the last preview was elsewhere, and returning to the starting height should leave the curve and Undo alone. Plan about 20 test lines and 9 product lines. No new controls or storage.

## Velocity Shaper release · repairs · 2026-12-28

CLAIMED SC-243, repairs, 2026-12-28 · Follow-up to clipViewTools, separate from the Division chooser. A Velocity Shaper point currently stops at the last drag event even if released farther on. Check a quick endpoint movement, an interior point, returning to the start and Auto Apply. Plan 6 source and 45 test lines. No format change.

## Status Bar and deferred saves · l-builder-d · 28 December 2026

SC-304 already on main, test `rackMixer` covers chain extraction in an ordinary song.
CLAIMED SC-699, l-builder-d, 2026-12-28 · Follow-up to `statusSaysThroughViewSave`. A pending window save from scrolling can clear a newer octave message. Keep that message through the delayed save, and clear it on the next gesture that saves the view. Plan about 20 test lines and 10 source lines.

## Time edits during a take · Codex Pro recorder · 28 December 2026
CLAIMED SC-692, recorder, 2026-12-28 · remaining cases in takeKeepsBraceThroughTimeEdits. Check Cut Time, Paste Time, Duplicate Time and both fragmentary bar commands while recording with a brace that would move. Include the clipboard after a refused cut, one logged refusal and recording continuing. Plan about 50 test lines and a minimal correction only if needed.

## Moving a Song Tempo breakpoint · checker · 28 December 2026

CLAIMED SC-547, checker, 2026-12-28 · follow-up to `songTempoEnvelope` on Main only. A single breakpoint currently ignores a move if the first event past the drag threshold is the release. Compare a fast drag to a normal move, cancellation and one Undo. Plan about 25 test and 5 product lines. No storage or Groove Pool change. SC-347 is pushed and waiting for the full run to resume.

## Browser width on release · Codex Pro inspector · 2026-12-28

CLAIMED SC-108, inspector, 2026-12-28 · follow-up to browserEdgeResize. A quick drag on the Browser edge should keep the released width on either side, including a drag back to its original width. Check that the saved width waits for release and does not enter song Undo. Plan 4 source and 25 test lines.

## Info Text before leaving a song and using history · checker · 28 December 2026

CLAIMED SC-367, checker, 2026-12-28 · follow-up requested by win on 383db72b3. Confirmed that teardown disconnects the focus handler, Open Recent and Close bypass file commands, and the history path settles MIDI and knobs only. Check window close, Quit, New, Open, Open Recent, Open Backup and menu Undo and Redo, including rejected writes. Plan about 65 test lines in `objectInfoText` and 25 product lines. Separate branch from codex/sc367-save-info-text. SC-347 is held and SC-547 has tests pushed.

## Arrangement ruler release · l-builder-d · 29 December 2026

CLAIMED SC-491, l-builder-d, 2026-12-29 · Follow-up to `arrangementRulerNavigation` on the deferred view save branch. The beat-time ruler ignores movement between the last drag event and release. Exercise quick zoom, return to the start, the drag threshold, and the setting for horizontal panning only. Plan +25 test lines and about 4 source lines.

CLAIMED SC-366, l-builder-d, 2026-12-29 · Follow-up to `arrangementRulerNavigation` for the time ruler below the lanes. Account for the last horizontal movement when saving on release, including fast pans, a return to the start and Follow. Plan about +20 test lines and 3 source lines.

## MIDI output timing behind a slow device · Codex Pro recorder · 29 December 2026
SC-702 · midiPortBehindSlowDevice in adi_slow_device_tests · planned +85, final +98 / -18. A held note releases once at the Track Activator step and the note on that boundary stays silent, direct to a port and through the staged MIDI To track route. The existing document and output feed gave samples 96000 and 104880 without and with 8880 samples of delay for both 512 and 129 frame blocks. Reinstating the old mute clock locally released the direct note 8880 samples early at both sizes. No physical MIDI port or format change.
Full run passed on 10bb64d59 with warnings as errors, all six validators, all 27 GUI targets, native export and 16 focused T6 checks passed. The optional FFmpeg comparison was skipped.
For win: codex/slow-midi-output at 10bb64d59 is ready

## Arrangement automation bend release · checker · 29 December 2026

SC-347 · `automationCurveGestures` · planned about 20 test and 9 product lines, final tests +21 and product +13/−6. Two assertions failed before the focused run timed out at 9cc164551. A bend now follows the release even across the line. One Undo restores the segment. Returning to the original height writes nothing. The interrupted full check had one `adi_scan_cache_tests` diagnostic mismatch and `adi_history_retention_fuzz_tests` timed out at 1500 s. The complete restart at 08f951c9e passed, and each suite also passed three consecutive isolated runs on that commit. Warnings as errors, 6 validators, 394 core suites, all 27 GUI workflow suites, seams, 4 export and 4 plug-in suites passed. Optional external loudness skipped.

For win: codex/sc347-automation-bend-release at 08f951c9e is ready

## Arrangement Overview release · l-builder-d · 29 December 2026

CLAIMED SC-501, l-builder-d, 2026-12-29 · Follow-up to `arrangementScrollZoomPersistBudget`. The Overview saves the last drag preview and loses any remaining pan or zoom at release. Cover quick movement, the final delta and saved position with no extra drag writes. Plan about 20 test lines and 3 source lines.

## Trimming a clip through release · Codex Pro inspector · 2026-12-29

SC-30 · trimClipStart in adi_ui_shell_tests (--trim-start-only). The released edge uses the preview grid without an extra scroll. A quick trim or a release beyond the preview now sets the offset and selection, leaves the other edge anchored and takes one Undo. A small slip leaves the clip alone. Planned 16 source and 28 test lines, final +14/−6 source and +31 tests. Four failures at ef8746d9c, then 41/41 passed. Both focused runs printed the deliberate assertion probe and two 32-byte debug allocations.
For win: codex/sc30-trim-release at 4c3d211b6 is ready against landing 33. Warnings as errors, six validators, core 394 passed and one optional loudness skip, all 27 GUI suites, seams, four export and four plug-in suites passed. An earlier interrupted run timed out on history retention fuzz, clip playback and library, and failed app control (WebSocket reply) and progressive decode (two completion checks). All five passed in the completed run and three more times each in isolation on the same commit.

## Sample Editor ruler release · l-builder-d · 29 December 2026

CLAIMED SC-197, l-builder-d, 2026-12-29 · Follow-up to `sampleEditorMouse`. A release beyond the drag preview should finish the ruler pan and zoom. Cover a quick gesture, a return to the press, Follow and the drag threshold. Plan about 24 test lines and 3 source lines. Only the ruler case in `SampleEditor::mouseUp`, beside the separate source-range fix for SC-210.

## Waveform and drag release audit · l-builder-d · 29 December 2026

CLAIMED SC-192, l-builder-d, 2026-12-29 · Start, End, loop edges and loop brace in `sampleEditorMouse` on codex/clip-ruler-release. Plan about 40 test lines and 4 source lines. Also checking the DAW mouseUp handlers for lost final movement, keeping other seats’ claims separate.

## MIDI release heard after the first wrap · Codex Pro recorder · 29 December 2026
CLAIMED SC-563, recorder, 2026-12-29 · follow-up with SC-565, test arrangementMidiLateReleaseAcrossWrap. A key released before Record is heard after the first wrap. Drop that key from its original pass and keep the next pass and its expression intact. Planned +100 / -10.

## Warp Marker release · l-builder-d · 29 December 2026

CLAIMED SC-202, l-builder-d, 2026-12-29 · Follow-up to `clipWarpSwitch` on the waveform branch. Keep the source frame and both anchors when a marker moves past its last preview, returns to its press, or moves only at release. Plan about +22 test lines and 2 source lines.

## A release after removing a pre-take key in recovery · Codex Pro recorder · 29 December 2026
CLAIMED SC-680, recorder, 2026-12-29 · follow-up to SC-563 on the same branch. Test midiCrashRecovery with a late release that removes an earlier note. The next key still needs its recorded duration and release velocity on recovery. Planned +35 / -3.

## Mouse release audit · l-builder-d · 29 December 2026

Mouse release audit · landing 34 · 41 definitions under the DAW source tree, including inline and nested controls. This is the initial pass. Follow-ups below will record tests and results.
- Click, hold or preview release with no final drag value (9) — ColourChooser, ActivatorButton, BarItem, SampleRateField, drum PreviewButton, MixChannelBrowser, MixOutputMeter, AdiRootComponent info and the scope state button.
- Already reads the release point or delegates it to the control (11) — BrowserPanel divider, AudioEnvelopeEditor, ClipControllerEditor, ValueSlider, PrimaryMouseControl, HostedXY, ParameterControl reorder, DevicePanelView, FadeEditorPanel, MixSongStrip and StackTab.
- Separate claims (3) — BrowserResizer SC-108, GroovePoolView table SC-240, MidiToolPanel SC-243. In the canvas, also respect the existing trim, tempo and automation bend claims.
- Arrangement branch (3) — TimelineRuler, ArrangementView elapsed-time ruler and ArrangementOverview.
- Checking the remaining gestures (15) — SampleEditor, ScrubArea, TrackHeaderList, ArrangementCanvas, NoteEditor, ClipViewPanel, ClipViewResizer, DockResizer, MixerStrip, MixerViewResizer, SampleTile, drum Pad, export TimeField, StatusBar selector and the scope cursor.

## Track height through release · l-builder-d · 29 December 2026

CLAIMED SC-436, l-builder-d, 2026-12-29 · Follow-up to `groupTracks` and `footRows` on the waveform and drag audit branch. Both the track name and mixer edges should apply the released height, including a pinned return. Plan about 18 test lines and 4 source lines.

## Locator and loop drag release · l-builder-d · 29 December 2026

CLAIMED SC-225, l-builder-d, 2026-12-29 · Follow-up to `arrangementScrubEdgeScroll` in the drag audit. Keep the grab offset through release without an extra edge scroll. Check the time signature move in the same handler and the Note Editor edge drags. Plan about 40 test lines and 10 source lines.

## Bottom panel heights on release · l-builder-d · 29 December 2026

CLAIMED SC-643, l-builder-d, 2026-12-29 · Mixer View steps, plus the matching drag audit for Clip and Device View top edges in `clipView`. Plan about 25 test lines and 10 source lines. Check quick movement, the last height and a return to the start.

## Sample tile trim release · l-builder-d · 29 December 2026

CLAIMED SC-291, l-builder-d, 2026-12-29 · Drag audit follow-up to `oneShotTile`. Keep the trim handle’s released position through the last parameter event, with one gesture and no duplicate value at a stationary release. Plan about 16 test lines and 6 source lines.

## Export time field release · l-builder-d · 29 December 2026

CLAIMED SC-536, l-builder-d, 2026-12-29 · Drag audit follow-up to `exportTimeParts`. Keep Render Start and Render Length through the final movement, including a return and a release without a preview. Plan about 14 test lines and 1 source line.

## Clip View Selector release · l-builder-d · 29 December 2026

CLAIMED SC-214, l-builder-d, 2026-12-29 · Drag audit follow-up to `clipViewClipTime`. Keep the selector pan and zoom through the final movement, without toggling Clip View during a drag. Plan about 12 test lines and 6 source lines.

## Arrangement time selection release · l-builder-d · 29 December 2026

CLAIMED SC-175, l-builder-d, 2026-12-29 · Drag audit follow-up to `splitAndRangeEdits`. Keep the final endpoint for clip bodies and empty time, and include the hand pan in the same handler. Avoid another edge scroll. Plan about 20 test lines and 12 source lines.

## Time range drop release · l-builder-d · 29 December 2026

CLAIMED SC-181, l-builder-d, 2026-12-29 · Follow-up to `dragTimeSelection`. Check the destination beyond the preview and a return to the press without an extra edit. Plan about 12 test lines and 4 source lines.

## Clip drop release · l-builder-d · 29 December 2026

CLAIMED SC-189, l-builder-d, 2026-12-29 · Follow-up to `clipToNewTrack` on the same drag audit branch. Keep the last pointer movement over a track or the new track gap, including a quick drop. Plan about 18 test lines and 5 source lines.

## Track title release · l-builder-d · 29 December 2026

CLAIMED SC-263, l-builder-d, 2026-12-29 · Follow-up to `sendKnobs` and `groupTracks`. Header and mixer title drags already use the release target after a preview. A quick drop before the first preview should reorder the same tracks in one edit. Plan about 20 test lines and 2 source lines.

## Quick pad drops and scope cursor · l-builder-d · 29 December 2026

CLAIMED SC-309, l-builder-d, 2026-12-29 · Follow-up approved by win after the earlier pad changes landed. Check a drop before the first preview in `drumEditor`, with Undo and an empty source. Plan about 18 test lines and 3 source lines.

CLAIMED SC-464, l-builder-d, 2026-12-29 · Follow-up approved by win after the sweep test landed. The Classic Scope crosshair should follow the released pointer. Check both axes in the rendered scope and keep secondary clicks distinct. Plan about 30 test lines and 10 source lines.

## Time edits while audio and MIDI record · Codex Pro recorder · 29 December 2026
SC-692 · takeKeepsBraceThroughTimeEdits in adi_ui_shell_tests · planned +50, final +38 / -1. Added Cut Time, Paste Time, Duplicate Time and both fragmentary bar repairs where the edit would move the loop brace. The take advances, the brace, clips and Undo stay put, and a refused Cut Time keeps the earlier copy. These paths already work on main. A local control that replaced the clipboard before refusing the edit failed the new check. Tests only.
Full run passed on adf34a6ce after merging 0c6da7b7b, warnings as errors on. All six validators, 56 focused checks, 27 GUI targets and native export passed. The optional FFmpeg comparison was skipped.
For win: codex/take-time-clipboard at adf34a6ce is ready

## Browser width on release · Codex Pro inspector · 2026-12-29

SC-108 · browserEdgeResize in adi_ui_shell_tests (--browser-edge-only). A quick drag saves the released width, even before a preview. On the right the Browser follows the final movement and a return to the press restores the original width. Song Undo stays empty. Planned 4 source and 25 test lines, final +7/−2 source and +30/−7 tests. Three failures at 7c20a3195, then 14/14 passed. Both focused runs printed the deliberate assertion probe and two 32-byte debug allocations.
For win: codex/sc108-browser-edge-release at 3b69a8a79 is ready against landing 34. Warnings as errors. All 27 GUI suites, seams, six validators, 394 core, four export and four plug-in suites passed. One optional loudness skip.

## Drum pad Mute and Solo · Codex Pro inspector · 2026-12-29

CLAIMED SC-309, inspector, 2026-12-29 · Assigned follow-up for M and S only in drumEditor. Preserve the pressed pad when the overview moves while the button is held. Check both controls, Undo and a cancelled click. Plan about 25 source and 45 test lines. The separate claim for dropping a pad before the first preview is untouched.
SC-326 and SC-455 · No Escape change. Live 12 §23.3.1 describes X-Y assignment and §41.6 lists Esc for cancelling value entry. Neither the manual nor the register asks for Escape to cancel a mouse drag on a device graph or the X-Y field.

## Arrangement release and deferred saves · l-builder-d · 29 December 2026

SC-699 · `statusSaysThroughViewSave` · planned +20 test and +10 source, final tests +28 and source +15/−4. Two checks failed at cb9698842. A delayed view save preserves a newer status message through the save, then the next view gesture clears it.

SC-491 · `arrangementRulerNavigation` · planned +25 test and +4 source, final tests +24 and source +4/−1. Three checks failed at 759940112. The beat-time ruler includes the release in pan and zoom, including a return to the press and horizontal-only navigation.

SC-366 · `arrangementRulerNavigation` · planned +20 test and +3 source, final tests +16 and source +3/−1. Two checks failed at 5f47a704f. The elapsed-time ruler keeps a quick pan or the final movement back and pauses Follow.

SC-501 · `arrangementScrollZoomPersistBudget`, `arrangementRulerNavigation` · planned +20 test and +3 source, final tests +18/−1 and source +3/−1. Two checks failed at 842abe143. The Overview saves the released pan and zoom without adding writes during the drag.

For win: codex/deferred-view-status at a866ae869 is ready

Includes landing 34. Full run on this head passed with warnings as errors, six validators, 394 core suites passed and one optional external loudness suite skipped, four window suites, four export and four plug-in suites passed. The 27 GUI workflow suites all passed on the same head, 18 in core, three in the window set, six in the supplemental run. Native export also passed.

## Info Text before leaving a song and using history · checker · 29 December 2026

SC-367 · `objectInfoText` · planned about 65 test and 25 product lines, final tests +81/−2 and product +26/−7 against landing 34. Close, Quit, New, Open, Open Recent and Open Backup finish the note first. Refusal stops the action with the draft open. Undo takes back the draft alone. Redo works after an unchanged note, and a new note supersedes the old Redo. Offscreen file and window callbacks. Fourteen checks failed before the fix. After merging main, two assertions used menu Undo to remove the clip under an open draft. The test now checks both menu Undo preserving the clip and document history removing it while the editor is open. Focused and full runs passed on 315d564a5 with warnings as errors, six validators, 394 core suites, all 27 GUI workflow suites including the 24 run separately, seams, four export and four plug-in suites. Optional external loudness skipped.

For win: codex/sc367-info-before-leaving at 315d564a5 is ready

## Groove Pool controls through release · repairs · 2026-12-29

SC-240 · groovePoolRelease in groovePoolControls covers the four percentage fields, quick moves, Shift, signed clamping, returning to the start and single-step Undo. Planned 10 source and 65 test lines, final +3/−1 source and +45/−0 tests. Six focused failures at 3a53f6dfb, then 188/188 at 6b9e25436 and 211/211 on landing 34 at a1cb516e6. The full run on a1cb516e6 passed with warnings as errors, all six validators, 394 core suites and one optional loudness skip, 27 GUI workflow suites plus seams, four export and four plug-in suites. No retries on that final run.
Earlier checks on the previous base were interrupted. The resumed full run passed at 6b9e25436. Three isolated repeats per affected suite passed 1/3 library, 3/3 scan cache, 3/3 render queue, 2/3 clip playback, 1/3 document and 2/3 history retention. All four affected suites passed on main 0c6da7b7b, then passed 3/3 library, 2/3 clip playback, 3/3 document and 2/3 history retention in isolation. Only the history timeout matched exactly. Different playback checks failed and the old library and document problems did not repeat on the new base. All four passed in the final run.
For win: codex/sc240-groove-release at a1cb516e6 is ready against #1017 (0c6da7b7b).

## Clipboard commands and keyboard focus · repairs · 2026-12-29

CLAIMED SC-681, repairs, 2026-12-29 · Follow-up assigned by win after the Delete fixes in SC-681 and SC-226. Check Cut, Copy, Paste and Duplicate from the menu and both original and reassigned keys while the Browser, Undo History or MIDI envelope editor has focus. Preserve local editing, and prevent the commands from acting on the song selection behind the focused panel. Plan about 24 source and 110 test lines in browserDeleteKeepsSong and clipControllerEnvelope. No storage change.

## Velocity Shaper release · repairs · 2026-12-29

SC-243 · `clipViewTools` · planned 6 source and 45 test lines, final source +4/−1, tests +35/−0. Three failures on b0084f6fd reproduced a lost release position. Quick endpoint and interior moves, returning to the start, Auto Apply preview and cancelling without a history entry passed on 8fadba651 (330/330 focused checks). Both focused runs printed the assertion probe and two 32-byte debug allocation notices. Warnings as errors enabled. All 27 GUI targets, seams, six validators, 394 core, four export and four plug-in suites passed. Optional loudness suite skipped itself.
For win: codex/sc243-shaper-release at 8fadba651 is ready against #1017 (0c6da7b7b).

## Releasing a Song Tempo breakpoint · checker · 29 December 2026

SC-547 · `songTempoEnvelope` · planned 25 test and 5 product lines, final tests +31 and product +15/−3. Reproduced a missed move when the first movement came on release, a value readout left on screen and a click deletion after Escape with a one-pixel slip. The release now uses the existing drag and Undo path and clears the readout. Escape cancels the pending press before keyboard selection can consume it. Focused and full runs passed on 7188a6173 with warnings as errors, six validators, 394 core suites, all 27 GUI workflow suites including the 24 run separately, seams, four export and four plug-in suites. Optional external loudness skipped.

For win: codex/sc547-tempo-point-release at 7188a6173 is ready

## MIDI tool focus and small marker movements · checker · 29 December 2026

CLAIMED SC-243, checker, 2026-12-29 · requested follow-up on landing 34, `clipViewTools`. Keep Delete and Backspace from reaching notes or a clip when a MIDI tool button or menu has focus, preserving existing field resets. Plan 30 test and 6 source lines. Separate from the Shaper point release.

CLAIMED SC-230, checker, 2026-12-29 · requested follow-up to the landed marker release, `clipViewTime`. A one-pixel slip on Chance or Velocity Deviation should stay below the shared drag threshold, both during preview and at release. Plan 20 test and 5 source lines. No saved format changes.

## Return drop after the copy modifier lifts · l-builder-d · 29 December 2026

CLAIMED SC-575, l-builder-d, 2026-12-29 · Follow-up to `researchReturnClipMove` on codex/arrangement-drop-release after the stationary release review. A refused copy preview over a return must not move the original when the modifier lifts at the same position. Keep the existing refusal when the copy key is pressed only at release. Plan about 4 test lines and 1 source line.

## Stationary releases after the review · l-builder-d · 29 December 2026

The 41-handler audit continues on two branches per win. On codex/clip-ruler-release the first 33 failing checks in the shell at fdbe0aff1 passed at fabfc3766. The new stationary checks cover a waveform marker while the grid modifier and view change, Alt on the track and mixer split lines, a scrolled column, changed panel heights and shifted target rows and columns. Additional plan for SC-192, SC-436, SC-643 and SC-263 respectively, about 24, 19, 27 and 29 test lines, and 0, 12, 18 and 10 source lines. The full run has not started.

The canvas, pad and scope work continues on codex/arrangement-drop-release. The pad, canvas and range checks failed on the initial combined shell run at 3aa657740 before the selector fixture left Clip View closed and the shell crashed. The separate scope target at the same head failed the two new crosshair checks. Also checking SC-189 after the lanes and time move under a stationary drop, about 17 additional test lines and one source line.

## Late MIDI releases in loop recording and recovery · Codex Pro recorder · 29 December 2026
SC-563 · arrangementMidiLateReleaseAcrossWrap in adi_ui_document_tests · planned +100 / -10, final +98 / -10. A release played before Record can reach the recorder after the first wrap. Remove the key from the pass that owns it, keeping the next pass intact. The live take and landed clip keep the right keys, held lengths, releases and bends across the wrap (SC-565).
SC-680 · midiCrashRecovery in adi_ui_document_tests · planned +35 / -3, final +34 / -3. When recovery drops a pre-take key, update the affected pass's held-note lookup so the later release reaches the right note. Checked duration and release velocity after an interrupted take using the real recovery journal.
On 0c6da7b7b with just these tests, four loop checks and one recovery check failed. All 131 focused checks passed with the fixes. Full run passed on 35666db70 with warnings as errors, all six validators, all 27 GUI targets and native export passed. The optional FFmpeg comparison was skipped.
For win: codex/midi-held-release at 35666db70 is ready

## MIDI timing when a release arrives after the wrap · Codex Pro recorder · 29 December 2026
CLAIMED SC-50, recorder, 2026-12-29 · follow-up for a held key released during the take just before a loop wrap, delivered in the next pass. Check unmonitored played time against a prompt delivery, and monitored timing. Planned +90 / -4.
CLAIMED SC-239, recorder, 2026-12-29 · follow-up for the same held key's bend, slide and pressure. Keep the played offsets when the events arrive across the wrap. Planned +25 / -1.

## Waveform and drag releases · l-builder-d · 29 December 2026

SC-197 · `sampleEditorMouse` · planned +24 test and +3 source, final tests +24 and source +2/−2. A quick ruler release pans and zooms about the pointer. A return restores the view and a slip leaves Follow on.

SC-192 · `sampleEditorMouse` · planned +40 test and +4 source, final tests +34 and source +2/−2. Start, End, both loop edges and the brace use the released position. One Undo restores a move, and a return to the press leaves history alone.

SC-202 · `clipWarpSwitch` · planned +22 test and +2 source, final tests +23 and source +1/−1. The Warp Marker follows the release with both anchors and its source frame intact.

SC-436 · `groupTracks`, `footRows` · planned +18 test and +4 source, final tests +17/−1 and source +4. Track, mixer and pinned Return edges use the released height.

SC-225 · `arrangementScrubEdgeScroll`, `noteEditorEdgeScroll`, `groupTracks` · planned +40 test and +10 source, final tests +40/−4 and source +20/−6. Meter, locator, loop, note and selection drags keep the last movement without scrolling once more at release.

SC-643 · `clipView`, `clipViewClipTime` and the Mixer View height check · planned +25 test and +10 source, final tests +27 and source +14/−4. Mixer, Clip and Device View heights, the panel layout and scrollbar all include the last movement.

SC-291 · `oneShotTile` · planned +16 test and +6 source, final tests +16/−1 and source +8/−1. The sample trim sends the last change before End and avoids repeating a stationary value.

SC-536 · `exportTimeParts` · planned +14 test and +1 source, final tests +15/−4 and source +2. Render Start and Length use the released step, including a reversal.

SC-214 · `clipViewClipTime` · planned +12 test and +6 source, final tests +14 and source +7. The selector applies the final pan and zoom before the button handles the click.

SC-263 · `groupTracks`, `sendKnobs` · planned +20 test and +2 source, final tests +20 and source +2/−2. A quick track or mixer title drop reorders the selection in one edit.

All 33 new failing shell checks at fdbe0aff1 passed in the focused shell run at fabfc3766. The earlier combined draft hit protected button access at 2b5852964. The selector failure at 3aa657740 left Clip View closed and the shell later crashed. The corrected fixture restores the view and the rerun completed.

Stationary releases · additional tests after the review. At 3964b2ab5 the waveform marker kept the preview, and eight assertions failed across the other three rows.

SC-192 · `sampleEditorMouse` · planned and final +24 test lines, no source change. The unsnapped marker stays where previewed when the view shifts and the grid modifier lifts.

SC-436 · `groupTracks` · planned +19 test and +12 source, final tests +19 and source +14/−7. Changing Alt after the last movement does not change the scope of the resize.

SC-643 · `clipView`, `clipViewClipTime`, mixer height · planned +27 test and +18 source, final tests +27 and source +19/−12. Stationary releases keep the current panel height and column scroll.

SC-263 · `groupTracks`, `sendKnobs` · planned +29 test and +10 source, final tests +29 and source +12/−4. Stationary title drops keep the previewed destination through a change in scroll or visible columns.

For win: codex/clip-ruler-release at 7fa3bffb1 is ready

The focused shell suite passed, including all eight stationary failures. Full run against landing 34 on this exact head with warnings as errors passed six validators, 394 core suites with one optional external loudness skip, all four window suites, four export and four plug-in suites. All 27 GUI workflow targets passed, 18 in core, three in the window set and six supplemental. Native export also passed. The remaining canvas, pad and scope cases are on a separate branch.

## MIDI tool focus and marker movement · checker · 29 December 2026

SC-243 · `clipViewTools` · planned 30 test and 6 source lines, final tests +26/−1 and source +4/−2. Reproduced Delete changing the song with Reset focused. Delete and Backspace now stay inside the focused MIDI tool panel. Checked all tool buttons through the offscreen peer, including the voice controls, alongside existing field and Division resets.

SC-230 · `clipViewTime` · planned 20 test and 5 source lines, final tests +35 and source +4/−5. Reproduced both one-pixel marker changes. A held slip now leaves Chance, Velocity Deviation and history alone with or without an intermediate drag event. At the shared threshold a real drag starts. A still release after lifting Ctrl/Cmd and moving the lane keeps the displayed deviation.

Both reproduced on d78e4b7ac. Focused and full runs passed on b1aafe5cb with warnings as errors, six validators, 394 core suites, all 27 GUI workflow suites including 24 run separately, seams, four export and four plug-in suites. Optional external loudness skipped.

For win: codex/midi-tool-focus-and-marker-slips at b1aafe5cb is ready

## Edit menu with MIDI Tools focused · checker · 29 December 2026

CLAIMED SC-243, checker, 2026-12-29 · separate follow-up to the physical Delete and Backspace checks on b1aafe5cb. The application Delete command also has a menu entry and remappable shortcuts which bypass the panel key handler. Check command availability and execution with tool focus and after returning to the Arrangement. Plan 25 test and 10 source lines in `clipViewTools` and the shell, on main after landing 35.

## Drum pad overview release · l-builder-d · 29 December 2026

CLAIMED SC-309, l-builder-d, 2026-12-29 · Drum pad overview only, approved by win at 12:11 on codex/arrangement-drop-release. In `drumEditor` check a quick bank change, the last row at release, a return to the start and a stationary release after a modifier change. No work on the inspector’s M and S buttons. Plan about 20 test lines and 5 source lines.

## Still release after resizing the audio envelope plot · checker · 29 December 2026

CLAIMED SC-217, checker, 2026-12-29 · `clipWarpSwitch` follow-up on landing 35. AudioEnvelopeEditor maps an unchanged release through the new plot after a resize, instead of keeping the displayed breakpoint. Check a stationary release after a modifier and size change, an actual last movement and Undo. Plan about 20 test and 6 source lines.

## MIDI events heard after a loop wrap · Codex Pro recorder · 29 December 2026
SC-50 · arrangementMidiReleaseTiming in adi_ui_document_tests · planned +90 / -4, commit +103 / -8. Two tracks receive the same release, played 25 frames before the wrap and heard 50 after. Monitor Off now keeps the played duration and shows the earlier release. Monitor In keeps the heard duration.
SC-239 · arrangementMidiReleaseTiming · planned +25 / -1, commit +16 / -3. Use the held key's clock for bend, pressure and slide too. The two commits together are +115 / -7 after sharing the lookup.
On 16daa8194 with the tests alone the preview, unmonitored release and expression checks failed. All 42 focused loop checks passed on c95eaa01f. Full run passed with warnings as errors, all six validators, all 27 GUI targets and native export passed. The optional FFmpeg comparison was skipped.
For win: codex/midi-played-release at c95eaa01f is ready

## Global Groove Amount automation review fixes · Codex Pro recorder · 29 December 2026
CLAIMED DF-W83, recorder, 2026-12-29 · win assigned the follow-up to codex/groove-lane at 8882ea19a on a fresh branch. Bring the lane onto current main, gate both choosers on the Groove Pool tables, check audio and MIDI timing, per-pass Random and overflow protection. Planned +330 / -55 including the original change and tests.

## Clipboard commands with panel focus · repairs · 2026-12-29

SC-681 · `browserDeleteKeepsSong` and `clipControllerEnvelope` · planned 24 source and 110 test lines, final source +14/−4, tests +69/−2. On 24337fe46 a Browser Cut removed the selected clip. The two groups had 28 and 8 failures, including a History check after undoing that Cut. On 5e552edd4 all 317 and 90 checks passed. Edit greys out Cut, Copy, Paste and Duplicate while the Browser, Undo History or MIDI envelope editor has focus. Direct calls and default and reassigned keys leave the selection, history and song clipboard intact. The search field keeps its native text shortcuts. The same assertion probe and two 32-byte debug allocation notices appeared before and after.

Full run on 5e552edd4 with warnings as errors. Six validators, four UI suites, four export and four plug-in suites passed. Core had 393 passes, one optional loudness skip and one failure in `adi_app_control_tests` waiting for a WebSocket reply. That suite passed three consecutive isolated reruns on the same commit. All 27 GUI targets passed, including six run separately.
For win: codex/sc681-clipboard-focus at 5e552edd4 is ready against #1018 (16daa8194).

SC-223: already on main, test `clipViewNoteCursors`.
SC-224: already on main, test `clipViewScrubArea`.

## Drum pad Mute and Solo · Codex Pro inspector · 2026-12-29

SC-309 · drumEditor in adi_ui_shell_tests (--drum-kit-only). M and S keep the pressed note through bank changes. A new project snapshot invalidates the press so it cannot undo a newer mute. Dragging away cancels the click as before. Planned 25 source and 45 test lines, final +27/−5 source and +53 tests. Both bank checks failed at 8d0ddce6a, the newer mute also failed at 1427539ad. All 94 passed after the fix and after merging main. The deliberate assertion probe and two 32-byte debug allocations were present before and after.
For win: codex/sc309-pad-toggle at 6d83f2a53 is ready against landing 35. Warnings as errors. All 27 GUI suites, seams, six validators, 394 core, four export and four plug-in suites passed. One optional loudness skip. Before merging, adi_library_tests timed out in the full run and two of three isolated repeats. It also timed out in one of three repeats on origin/main at 16daa8194. The final full run passed it in 16.92 seconds. No change to test deadlines.

## Audio Clip View clipboard focus · repairs · 2026-12-29

SC-682: the Delete cases are already on main in `clipViewDeleteKeepsClip`.
CLAIMED SC-682, repairs, 2026-12-29 · Follow-up for Cut, Copy, Paste and Duplicate with the Sample Editor or Audio Envelope Editor focused. Check the open clip, clipboard and history with and without a chosen marker or breakpoint, including reassigned keys. Plan 5 source and 14 test lines in addition to the shared guards and checks from the ready SC-681 branch at 5e552edd4. No format change.

## Note Editor playback shortcut · Codex Pro inspector · 2026-12-29

SC-58 expression capture is on main, test expressionHistory. SC-54 already has clipViewPlayFromMarker for plain Space.
CLAIMED SC-54, inspector, 2026-12-29 · When Play/Stop moves to another key, check it still plays from the focused Note Editor marker. Check the old key is free, Stop and the Arrangement marker. Live 12 §§6.6 and 41, ADR-0180 d6. Plan 5 source and 35 test lines.

## Note Editor playback shortcut · Codex Pro inspector · 2026-12-29

SC-54 · clipViewPlayFromMarker in adi_ui_shell_tests (--editor-play-only). The editor uses the current Play/Stop shortcut to play from its marker and leaves the Arrangement marker alone. The old key is free. Planned 5 source and 35 test lines, final +4/−4 source and +42 tests. Three failures at f006e0d45. All 15 checks passed after the fix, including the stop position after advancing the transport. The deliberate assertion probe and two 32-byte debug allocations appeared before and after.
For win: codex/sc54-editor-play-key at f79cc6627 is ready against landing 35. Warnings as errors. All 27 GUI suites, seams, six validators, 394 core, four export and four plug-in suites passed. One optional loudness skip.

## MIDI Tools and the application Delete command · checker · 29 December 2026

SC-243 · `clipViewTools` · planned 25 test and 10 source lines, final tests +31 and source +11. Two failures on 70ce45cd7. Edit > Delete was enabled on Apply and a remapped Delete changed the clip. The menu and command now respect focus in MIDI Tools, including Division with a note selected. Delete becomes available again in the Arrangement. Separate from the plain key handling in landing 36. Focused test passed on 263705060. Full run with warnings as errors had two core failures. Clip playback reported the recording writer did not finish, then passed alone three times (166.65, 150.89, 154.58 s). History retention fuzz timed out at 1500 s, then passed alone three times (1075.52, 1176.64, 1318.20 s). All reruns on 263705060. Six validators, the other 392 core suites, all 27 GUI workflow suites including 24 checked separately, seams, four export and four plug-in suites passed. Optional external loudness skipped.

For win: codex/sc243-midi-tool-menu-delete at 263705060 is ready

## Arrangement marker visibility · Codex Pro inspector · 2026-12-29

SC-72 is on main for Home, Next Locator and typed positions, test insertMarkerRevealsPosition.
CLAIMED SC-72, inspector, 2026-12-29 · Check the same marker after keyboard jumps to a locator, clip edge, adjacent grid line or playhead outside the visible lanes with Follow off. Live 12 §§6.9, 40 and 41.16. Plan 7 source and 45 test lines.

## Arrangement, pad and scope releases · l-builder-d · 29 December 2026

SC-175 · `splitAndRangeEdits` · planned +20 test and +12 source, final tests +22 and source +22/−3. A time selection reaches the released position even after a reversal. The hand pan includes the last movement back to the start.

SC-181 · `dragTimeSelection` · planned +12 test and +4 source, final tests +12 and source +2/−2. Selected material and its linked loop land together. Returning to the press preserves the range and adds no edit.

SC-189 · `clipToNewTrack` · planned +18 test and +5 source plus +17 test and +1 source after the review, final tests +29 and source +3/−4. A quick drop works before the first preview, a changed position updates the destination, and the new-track preview survives a shift in both time and lane height.

SC-309 · `drumEditor` · planned +18 test and +3 source, final tests +15 and source +1/−1. A quick drop swaps two pads and undoes in one step. An empty pad cannot move another drum.

SC-464 · `classicScopeSurface` · planned +30 test and +10 source, final tests +23 and source +9/−4. The crosshair keeps both released coordinates and a secondary press clears it.

SC-575 · `researchReturnClipMove` · planned +4 test and +1 source, final tests +3 and source +1/−1. Lifting the copy key at a stationary return drop no longer turns a refused copy into a move. Pressing the key only at release still refuses the drop.

At 3aa657740 the initial combined shell fixture reported the selection, pan, range, drop and pad failures before a later selector fixture left Clip View closed and the shell crashed. The separate shared spectrum suite failed exactly the two new crosshair checks. At 494c56681 the split branch passed the earlier shell checks and failed only the two new stationary drop assertions, SC-189 and SC-575. The shell and the separate shared spectrum suite passed at 7b21396d2.

The full run at 7b21396d2 started before landing 35. Six validators, export and plug-in passed. Of 395 core suites, 393 passed, the optional external loudness check skipped and adi_acceptance_wts01 missed a transport start. It passed three isolated reruns. The shell missed the fixture peaks in `arrangementClipSelectionPaint`, then passed twice in isolation. The third isolated run had a different failure, SC-20 live recording peaks in `armAndRecord`. The comparison shell run on origin/main 16daa8194 passed. Neither failure reproduced there.

SC-309 overview · `drumEditor` · planned +20 test and +5 source, final tests +22 and source +6/−2. After the merge of landing 35 the shell failed just three new checks at c2e0fc60b. The overview uses the final movement for bank, row and return gestures. A still release after the modifier lifts preserves the preview. M and S are separate work.

For win: codex/arrangement-drop-release at 6a953ec59 is ready

The focused shell and the full run both passed on this exact head with landing 35. Six validators, 394 core passes with one optional external loudness skip, all four window suites, four export and four plug-in suites passed with warnings as errors. All 27 GUI workflow targets passed, 18 in core, three in the window set and six supplemental, including the scope checks. Native export passed separately. No failure from the prior head recurred.

Release audit closed for these claims. All 41 mouseUp definitions are listed above. A second pass over mouseDrag found the pad overview had no release handler. The rack mixer strip hands the drag to the framework. The separate browser, groove, MIDI tool, trim, automation and tempo fixes remain with their owners.

## Cancelling a held waveform edit · l-builder-d · 29 December 2026

CLAIMED SC-192, l-builder-d, 2026-12-29 · Follow-up after landing 36 on codex/waveform-cancel. In `sampleEditorMouse`, Escape or Undo during a Start, End or loop drag must end the gesture. Moving again or letting go must not write the old preview. Plan about 35 test and 18 source lines.

## Register check after landing 36 · l-builder-d · 29 December 2026

SC-241: already on main, test `browserTunings`. TU-02 covers the remaining imports.
SC-243: already on main for Velocity Shaper and Euclidean, test `clipViewTools`. User-installed tools and custom chord banks remain separate.
SC-271 and SC-434: already on main for the track chooser's 70 indices, test `trackPalette`. The measured colours still await approval under ADR-0211 d3.
SC-287: already on main for a known instrument, test `browserDevices`.
NEEDS A LIVE READING: SC-287: with an audio track selected and then with no track selected, compare double-clicking a saved instrument preset with dragging it into empty space. Does each create a MIDI track and arm it?
SC-323: already on main for floating window commands, test `pluginWindows`. The two physical editor focus checks remain.
SC-460: already on main for the mixer automation menu and reset, tests `mixerAutomationMenus` and `mixerAutomationReset`.
SC-484: already on main, tests `colorCabTile`, `chordCombInfo` and `colorDeviceUndo`.
SC-609: already on main under ADR-0283 d14, tests `oneShotLoadDefaults` and `dropSampleInstrument`. The earlier ruling keeps Classic looping for long samples.
SC-660 and SC-661: awaiting the author's descriptions of the intended edits.

## Warp Marker cancellation · l-builder-d · 29 December 2026

CLAIMED SC-202, l-builder-d, 2026-12-29 · Separate follow-up to `clipWarpSwitch` on codex/waveform-cancel. Verify that Escape and Undo during a held Warp Marker drag preserve the marker, both anchors and prior history after further motion and release. Plan about 24 test lines and 2 source lines using the SC-192 gesture guard.

## Editing day · core-1 · 29 December 2026

CLAIMED K01, core-1, 29 December 2026. adi_editing_day planned ~950 lines plus focused regressions.

K01 · 30 December 2026 · adi_editing_day planned ~950, final 1,077 additions including guide. Two hours passed (29,184 edits), six hours passed (49,152 edits, 96/219 commands). Two fixture corrections, no confirmed product defect. Merged 8492db653. Linux Werror passed adi_editing_day (25.07 s) and adi_project_files_tests (11.20 s). Full Linux build ran out of disk. Full suite and GUI go to the lead's Windows gate per the 10:00 note.
For win: codex/editing-day at bc5b22e68 is ready

## Test round time · core-2 · 29 December 2026

CLAIMED K02, core-2, 29 December 2026. Plan ~500 lines for group selection, count checks, CTest scheduling and event waits.
K02, core-2, 29 December 2026. Planned ~500 lines, final +1680 / -911 in 36 files including fixture moves. adi_group_selection_tests, adi_history_retention_fuzz_tests, adi_ui_document_tests, adi_clip_playback_tests, adi_library_tests and 13 more split Linux suites. 363 groups matched, 169183 in-group checks. Two workers 446 passed, one optional skip, zero failed. Round 1757 to 1933 s, half-time target missed. Four workers 1910 s, unchanged adi_history_list_tests failed once, three isolated passes. Window gate pending for adi_ui_shell_tests and full UI set.
For win: codex/faster-tests at be68ec82c is ready for review and Windows verification.
K02 review, core-2, 30 December 2026. Original plan ~500 lines, final +1695/-918 over main, including +14/-6 for the review repair. The allocation check found 11 of 12 before. All 15 registrations of 12 suites now pass, including every adi_warp_playback_tests part. validate_ci rejects stale counts. After merging b7f72dcc8 all 13 selected Debug tests passed across migration, document, group selection and library. Windows gate pending.
For win: codex/faster-tests at e3af08bcb is ready

## Imported samples · core-3 · 2026-12-29

CLAIMED PD-17, core-3, 2026-12-29

PD-17 · defaultImport, importOwnership, moveCheck, outsideArchive · planned about +700 after audit, final +699 / −156. Linux Werror all 394 passed, 1 skipped, 2 failed. Session Warp Legato passed 3/3 alone. Library worker priority failed 3/3 alone and 4/4 on main a191e7a88. All touched core suites passed. Windows still needs the GUI suites for ui_main, ui_browser, ui_clipview and test_ui_shell, plus native stem decoding.

For win: codex/copy-samples-in at d4eb5b318 is ready

PD-17 review · 30 December · moveCheck, reuseRecordedTake, colorCabTile and oneShotTile. Planned three review patches, final +194/-46 across six files, total +858/-167 against main. A root alias and blank relative paths now report the right location. Reuse a verified take without staging its audio, while Consolidate retains its private recipe folder.
All eleven regressions failed twice before the repairs, including three checked via a temporary headless tile mirror. Seven complete Linux suites passed 3,325 checks on 424df6dc8. After merging b7f72dcc8 the full warnings-as-errors build passed, 395 suites passed, one loudness skip. Only the library worker priority assertion failed and repeated three times, also 4/4 on unchanged main. Windows needs the full gate, both tile tests with built-ins enabled, short paths, junctions, drive case and Current Project after Undo.

For win: codex/copy-samples-in at 0a58051c8 is ready

## Note Editor ruler cancellation · l-builder-d · 29 December 2026

CLAIMED SC-225, l-builder-d, 2026-12-29 · Follow-up to the Note Editor drag release after landing 36 on codex/waveform-cancel. Only the loop and marker handles on the Note Editor ruler in `clipViewTime`. Escape clears the selection but leaves the preview and held drag active. Check Escape and Undo through further movement and release. Plan about 30 test and 24 source lines.

## Save Default Clip with audio envelopes · checker · 29 December 2026

CLAIMED SC-217, checker, 2026-12-29 · Save Default Clip follow-up on landing 36, `envelopeDefaults`. The staged audio envelopes go into the clip image but the Library default has nowhere to keep them. Test a clear refusal and preservation of the last saved settings on a later drop. Plan about 32 test and 3 product lines. No format change.

## Save Default Clip with RAM mode · checker · 29 December 2026

CLAIMED SC-219, checker, 2026-12-29 · `importWithChoices` follow-up on landing 36. The staged Arrangement RAM switch has no field in the sample defaults. Check that an attempt to save with RAM on says why it cannot save and leaves the earlier default intact. Plan about 17 test and 2 product lines. No format change.

## Project save and rescue · core-3 · 2026-12-29

CLAIMED J10-6, core-3, 2026-12-29 · Template audio after first save, plan 30 lines.
CLAIMED J10-4, core-3, 2026-12-29 · Save from a protected WAL folder, plan 32 lines.
CLAIMED J10-8, core-3, 2026-12-29 · Save As on a protected older song, plan 25 lines.

CLAIMED J10-5, core-3, 2026-12-29 · Media writes into a moved project folder, plan 115 lines.
CLAIMED J10-3, core-3, 2026-12-29 · Carry verified audio across share boundaries, plan 105 lines.

J10-6 · untitledTemplateMedia · planned 30, final +27/−6. Template audio survives first save.
J10-5 · recordingAfterFolderMove, collectAfterFolderMove, freezeAfterFolderMove · planned 115, final +120/−4. Refuse media writes into a moved or replaced folder.
J10-3 · networkSongToLocal · planned 105, final +101/−13. Stage audio the local copy cannot read from a share.
J10-4 · testWalProjectInFolderThatRefusesNewFiles · planned 32, final +29/−2. Protected WAL snapshots.
J10-8 · testReadOnlySaveAs · planned 25, final +24/−1. Upgrade the copy of an older read-only song.

Focused Linux run on 5d561a7c6 with warnings as errors passed 7/7 in 245.52 s and 4,450 checks. All core targets built, then 395 passed, one external loudness comparison skipped and only the worker priority assertion in adi_library_tests failed (0.43 s, total 3,544.66 s). All three isolated reruns failed at the same assertion (0.35 s each). Unmodified a191e7a88 had already reproduced the identical failure 4/4 earlier in this session. No touched suite failed.

For win: codex/save-rescue at 5d561a7c6 is ready

Save and media recovery review · core-3 · 2026-12-30
- J95-1 b79e7bc91 networkSourceAliases, J10-3 original plan 105, review +50/-12. Check the source's own physical share before choosing a link or local copy. Existing restrictions on timed backups are unchanged.
- J95-2 5141d87f6 networkMissingFile, J10-3 original plan 105, review +18/-1. Unavailable media can stay missing in a copy.
- J95-3 9a5f5bb19 networkFirstSave, J10-3 original plan 105, review +32/-2. Distinguish identical library audio from a retry whose previous flush was unconfirmed.
- J95-4 a20f254b4 extractAfterMove, importAfterMove, stemCaptureAfterMove, separationAfterMove, midiRecoveryAfterMove, writesAfterFolderReplacement, J10-5 original plan 115, review +176/-12. Protect eight more project writers. The container test reaches the guard before decoding.
- All 13 failures seen twice. The corrected first-save fixture reproduced the warning twice too. Merged b7f72dcc8. Linux warnings as errors, 10 focused suites passed with 4,676 checks. Full suite in 3,203.38 s with 395 passed and one external loudness comparison skipped. Only adi_library_tests failed the worker priority check (0.36 s), also on three isolated reruns (0.37, 0.32, 0.31 s). Unmodified b7f72dcc8 reproduced the same failure 4/4.
- Windows gate pending. The real mapped drive and DFS still need Windows checks for Save As, Save a Copy, template creation, Collect and Export and backup recovery. Test moved and replaced folders, protected WAL, read-only upgrades and native stems. Integrate both sets of edits with copy-samples-in in project_files.cpp, material_commands.cpp, its tests and the stem path.

For win: codex/save-rescue at a20f254b4 is ready

## CI round time · core-2 · 29 December 2026

CLAIMED K03b, core-2, 29 December 2026. Plan ~600 lines for CI scheduling, isolated Windows target selection, coverage proofs and validation.
K03b, plan ~600 lines, final +804/-99 over K02 including 389 timing rows. Linux Debug warnings as errors and acceptance, full build, two lists verified exactly once (216 + 231), 446 passed, one optional external loudness skip, zero failures. validate_ci 16 scenarios, test_windows_test_parts 5, test_land_checks 286, prior-proof tests 114. Mac memory, hosted linkers, closure and round time need live verification. Windows GUI check stays with win.
For win: codex/faster-round at de58c6f19 is ready
K03b review, core-2, 30 December 2026. Planned ~600 lines, final +910/-110 over corrected K02. Included b7f72dcc8 and e3af08bcb. Close runs no longer obscure earlier proofs or merged dry runs. test_already_proven 127, test_land_checks 292, test_land_top sh 231, validate_ci 16 scenarios, test_windows_test_parts 5, 3 Linux Debug tests passed. Verify the new parallel library and sample swap scheduling on Apple and the Windows gate on real runners.
For win: codex/faster-round at 99890b40d is ready

## Project sessions · core-3 · 2026-12-29

CLAIMED J10-7, core-3, 2026-12-29 · Restore backups and startup choices after history reload, plan 45 lines.
CLAIMED J10-2, core-3, 2026-12-29 · Report incomplete close checkpoints, plan 100 lines.
CLAIMED J10-1, core-3, 2026-12-29 · Preserve outside device edits at save and quit, plan 130 lines.

J10-7 · runExportDoorsProbe and headless history reload exercise, plan 45, final +54/-2. Rearm backups for the new connection and offer startup choices on a failed fallback.
J10-2 · closeChecksCheckpoint and headless close exercise, plan 100, final +97/-13. Warn about uncheckpointed edits on project switch and Quit.
J10-1 · outsideDeviceEdits, plan 130, final +198/-13. Replay other windows' edits on quiet devices. Protect newer rows on a race or a conflicting local patch.
Linux warnings-as-errors run on 5792e2354 passed all 3 focused suites (3,057 checks in 166.72 s). All core built. 395 passed, one loudness comparison skipped and the previously reproduced library worker priority assertion failed (0.33 s, total 3,302.11 s). The same assertion failed on all three isolated reruns (0.28/0.29/0.32 s) and 4/4 on unchanged main. No touched suite failed.
Linux headless lifecycle harness passed 16 checks. Windows needs the complete window gate, export probe, history reload and failed fallback, switch and Quit with a pinned reader, and two enabled instances editing one song.

For win: codex/session-rescue at 5792e2354 is ready

Session review · core-3 · 2026-12-30
- J96-1 e346fccba outsideAfterLocalKnob, plan 210, final +197/-21. Separate committed knob bytes from private edits. Skip unchanged controls during playback.
- J96-2 646808b37 outsideDeferredKnob, plan 65, final +57/-5. Update the reference after queued knobs settle.
- J96-3 fcb03a339 outsideWhenQuiet, plan 55, final +66/-21. Retry after transient input including during cloning. Keep late promotion from replacing the current image.
- Additional Undo gap ef465460b outsideFirstUndo, plan 90, final +71/-6. Restore witnessed opening controls and state when the first row goes away.
- J96-4 48d67db31 runExportDoorsProbe, plan 25, final +24/-1. Release the backup reader before the switch.
- J96-5 7796ffb38 runExportDoorsProbe, plan 10, final +8/-3. Keep the original startup services after failed history recovery.
- Additional close gap b6b5ca680 keptRedoReload, plan 8, final +21/-1. Include a failed checkpoint in the recovery warning.
- Linux tests reproduced 13 failures twice. Combined lifecycle and device test passed 58/58 twice after repairs. Real documents and readers, simulated service startup, window host and worker completion. Temporary harness removed. Merged b7f72dcc8. All 10 focused suites passed 6,173 checks in 187.41 s. Warnings as errors. The full run took 3,181.18 s. 395 passed, one external loudness comparison skipped. Only adi_library_tests failed the worker priority check in 0.39 s and three isolated retries in 0.28, 0.28 and 0.31 s. Unmodified b7f72dcc8 failed this same assertion 4/4.
- Windows gate pending for ui_main.cpp and the export probe. Check two windows with live automation, active plug-ins, queued edits and first Undo. Switch during a timed backup. Force double reload failure with a pinned reader, then reopen with MIDI Settings hidden and verify port changes. The native MIDI crash was not exercised on Linux.

For win: codex/session-rescue at b6b5ca680 is ready

## Playback costs · core-2 · 29 December 2026

CLAIMED K04, core-2, 29 December 2026. Plan ~900 lines for adi_block_benchmark, deterministic render checks and measured engine changes.
K04, core-2, 30 December 2026. Planned ~900 lines, final +934/-31 including all 270 playback rows. Five alternating pairs per row, median P50 change -18.90%, P99 lower in 245, worst lower in 204. Misses 48278 to 41012 of 216000. Dense automation tail varied. Both changes and merged build each matched all 200 renders byte for byte. adi_block_benchmark self-test, adi_clip_playback_tests, adi_streaming_warp_rates_tests and three more focused Release suites passed. Full Debug 395 passed, one optional skip, adi_library_tests priority failure repeated on unmodified main, fixed separately in K02. Nine merged Debug suites passed. Windows gate pending.
For win: codex/lighter-engine at 49a0600be is ready

## Audio Clip View clipboard focus · repairs · 2026-12-29

SC-682 · `clipViewDeleteKeepsClip` and `envelopeBreakpointStaysChosen` · planned 5 source and 14 test lines, final source +3/−1 and tests +14/−1 beyond the SC-681 changes at 5e552edd4. On 78e406543 all four Edit commands remained live with or without a selected Warp marker or breakpoint, and Cut removed the open clip (17 failures). At 541c209c4 the new checks passed. Five prior checks depended on duplicating the clip with envelope focus. The test now verifies the refusal, gives the Arrangement focus to duplicate, and retains every breakpoint assertion. Focused 416/416 at b39cc3ee7. The assertion probe and two 32-byte debug notices appeared before and after.

Full run passed on b39cc3ee7 with warnings as errors. Six validators, 394 core suites, four UI suites, four export and four plug-in suites passed. One optional loudness self-skip. All 27 GUI targets passed, six of them separately. No timeouts from the pause, no timing conclusions. Includes #1019 and the SC-681 branch in landing 37.
For win: codex/sc682-audio-clipboard-focus at b39cc3ee7 is ready.

## Clipboard shortcuts in the two analysis windows · repairs · 2026-12-29

CLAIMED SC-681, repairs, 2026-12-29 · Separate follow-up to the landed Delete checks in `browserDeleteKeepsSong`. The Analysis and Analysers window frames forward Cut, Copy, Paste and Duplicate keys to the song. Check default and reassigned shortcuts on their title bars and the page chooser with a selected clip. Leave Mix View, plug-in windows and transport keys alone. Plan 8 source and 45 test lines. Independent of the pending Browser, History and Clip View changes.

## Arrangement marker visibility · Codex Pro inspector · 2026-12-30

SC-72 · insertMarkerRevealsPosition in adi_ui_shell_tests (--marker-keys-only). Keyboard jumps to a locator, a clip edge or the playhead, and grid steps now reveal the insert marker as Home does. Visible jumps keep the view in place. Zoom and Follow stay unchanged. Planned 7 source and 45 test lines, final +5 source and +47 tests. Six failures at 1c3ba5d67. All 25 passed after the fix. The deliberate assertion probe and two 32-byte debug allocations appeared before and after.
For win: codex/sc72-marker-keys at dbd4a11ab is ready against landing 36. Warnings as errors. All 27 GUI suites, seams, six validators, four export and four plug-in suites passed. Full core run had 393 passes, one optional loudness skip and one failure. adi_app_control_tests missed its WebSocket reply at 13.78 s. It passed all three isolated repeats at the same commit in 2.20, 2.52 and 2.67 s.

## Editing adjacent tempo changes · Codex Pro inspector · 2026-12-30

SC-74 is on main for a single change at bar 2, test groupTracks.
CLAIMED SC-74, inspector, 2026-12-30 · Two ruler marks can share the three-pixel hit area. Check the edit opens at the closer mark, changes only its tempo and undoes in one step, including at the left edge. Live 12 §§9.1.1 and 25.5.8. Plan 15 source and 45 test lines.

## Clipboard shortcuts in the two analysis windows · repairs · 2026-12-30

SC-681 · `browserDeleteKeepsSong` · planned 8 source and 45 test lines, final source +7/−1 and tests +40/−0. On 8545edebf all 24 shortcuts reached the song, eight at each title bar and eight on the Analysers page chooser. At 5155930cd the 156 focused checks passed. Both original and reassigned Cut, Copy, Paste and Duplicate keys leave the clip, clipboard and Undo history alone. The two focused runs printed the assertion probe and two 32-byte debug allocation notices. Full run passed with warnings as errors, all 27 GUI targets, seams, six validators, 394 core suites, four export and four plug-in suites. One optional loudness skip.
For win: codex/sc681-analysis-shortcuts at 5155930cd is ready against #1019 (a191e7a88).

## Keyboard focus after Browser insertion and in MIDI Tools · repairs · 2026-12-30

CLAIMED SC-105, repairs, 2026-12-30 · Assigned follow-up to landing 37 on codex/focus-leftovers. Live 12 §§4.10, 41.2 and 41.22 give the track and shortcut but leave subsequent focus unspecified. After double-click or Enter inserts a clip, give the Arrangement focus as after a drop. Test Copy and Duplicate without a further click and keep failed loads in the Browser. Plan 20 source and 75 test lines.
CLAIMED SC-243, repairs, 2026-12-30 · Assigned second part on the same branch. Check Cut, Copy, Paste and Duplicate with MIDI Tools focused via menu, default and reassigned keys. Preserve local field editing. Plan 5 source and 20 test lines in addition to the existing SC-681 checks.

## Joined keyboard review · repairs · 2026-12-30

CLAIMED SC-681, SC-682, SC-72, SC-105, SC-243 and SC-240, repairs, 2026-12-30 · J98 and its check, assigned by win for codex/keyboard-focus-2. Combine the reviewed analysis, audio Clip View and marker-key changes with the two focus follow-ups on #1020. Reproduce the remaining panel, floating frame, drop and empty-header cases, time edits and Shift-arrow extension before changing them. Plan about 100 additional source and 210 test lines. No design or storage change.

## Global Groove Amount on Main · Codex Pro recorder · 30 December 2026
DF-W83 · songTempoEnvelope, groovePlayback, grooveRandomLoop and grooveAudio · planned +330 / -55, final +372 / -78. The chooser requires the Groove Pool tables. MIDI reads Main at each original attack, keeping the timing bounds and main's Random draws. Audio uses the same clock for authored and generated Warp markers, including later passes with different amounts, without changing the saved map. Extra lines cover those passes. The rendered comparison uses Re-Pitch. Session slots and Commit Groove keep the pool setting.
Tests alone on 16fa96ab4 failed one UI, three MIDI and one audio check. On 3ab775eb3 the added second pass still swung. After the correction 21f70352a passed the three suites and 32 Main checks. Its full run had one SC-161 Default Set failure in adi_ui_export_doors_tests at 7.85 s. Alone on that commit it passed in 14.51, 15.77 and 12.35 s.
Merged main b7f72dcc8. Full run on def209517 passed with warnings as errors, six validators, 395 core entries, four UI, four export including SC-161 and four plug-in tests. The optional FFmpeg comparison was skipped. All 27 GUI targets and native export passed.
For win: codex/groove-amount-playback at def209517 is ready

## Mixed take refused on both tracks · Codex Pro recorder · 30 December 2026
CLAIMED SC-679, recorder, 2026-12-30 · refusedRecordingKeepsMidi already tests keeping MIDI after audio refusal. For the open case where both fail, retain the MIDI reason as well as the kept audio location and gap warning. Check plain and loop takes. Planned +44 / -5.
CLAIMED SC-58, recorder, 2026-12-30 · follow-up for SC-679. Point to Capture MIDI when recent input remains for the refused take, without promising a recovery. Check that Capture still works and a take with no input gets no hint. Planned +34 / -2.

## Editing adjacent tempo changes · Codex Pro inspector · 2026-12-30

SC-74 · adjacentTempoMarks in adi_ui_shell_tests (--tempo-marks-only). The beat ruler chooses the nearest visible tempo mark in the three-pixel area. A change just off the left edge no longer takes the click. Planned 15 source and 45 test lines, final +18/−4 source and +51 tests. Four failures at fe7b78ef6. All 21 checks passed after the fix, including one-step Undo. The deliberate assertion probe and two 32-byte debug allocations appeared before and after.
For win: codex/sc74-tempo-ruler-hit at ccf2e95aa is ready against landing 37. Warnings as errors. All 27 GUI suites, seams, six validators, four export and four plug-in suites passed. In the full core run, 393 passed, one optional loudness test skipped and adi_agent_runtime_tests failed the Stop wait at 27.07 s. It passed three isolated repeats at this commit in 1.28, 1.18 and 3.02 s.

## Cancel held Clip View handles · l-builder-d · 30 December 2026

SC-192 · `sampleEditorMouse` · planned 35 test and 18 source lines, final tests +34 and source +28/−6 (0da33f71e). Escape or Undo ends a waveform marker or loop drag. More movement and release leave the previous edit and the Redo chain intact.
SC-202 · `clipWarpSwitch` · planned 24 test and 2 source lines, final tests +25 and source +1/−1 (f742683cf). The same guard covers Warp Markers from the press, preserving the source frame, tick and anchors.
SC-225 · `clipViewTime` · planned 30 test and 24 source lines, final tests +31 and source +26/−8 (5e28bc7d8). Both previews and the ruler selection clear when a Note Editor drag is cancelled. Later motion and release cannot restore them.

In `adi_ui_shell_tests`, test-only 06485cefd failed the six SC-192 and two SC-202 checks. With those fixed, 8b65e3e9d failed only the four new SC-225 checks. Focused shell, full run and all 27 GUI targets passed on 5e28bc7d8 before bringing in landing 37.

For win: codex/waveform-cancel at 1ce400cc8 is ready
Merged through #1020. Warnings as errors. On that exact commit all six validators, 394 core tests (one optional external loudness check skipped), four window suites, four export suites and four plug-in suites passed. All 27 GUI workflow targets passed, including the six run separately after the full check. Native export passed separately too.

## Muted track waveforms and notes · Codex Pro inspector · 2026-12-30

SC-76 already on main, test_ui_window_state checks the fresh-window default. SC-80 already on main, trackClipboard. SC-84 already on main, the Browser plug-in drop tests in test_ui_shell.
SC-90 already on main for the title and background, arrangementClipColour.
CLAIMED SC-90, inspector, 2026-12-30 · In ordinary Arrangement lanes, dim waveforms, notes and loop turns consistently when the track is deactivated. Compare the same material deactivated by clip, then check Undo. Live 12 §§6 and 8.1.1.1. Plan 14 source and 30 test lines.

## Sample Offset after resizing Clip View · checker · 30 December 2026

SC-217 · `clipWarpSwitch` · planned about 20 test and 6 source lines, final tests +33 and source +15/−4. Before the fix, resizing the panel during a drag lost the release and Undo before the next frame let a release bring the point back. The new checks failed six times on a9dd21194. A stationary release now keeps the preview when Shift lifts or the panel resizes. A final movement uses the new plot, one Undo restores the point and Escape or a change of history cancels the drag.

Before landing 37, 7f5d1ab03 passed focused shell. Full validators 6/0 core 395/4 ui 4/0 export 4/0 plug 4/0, optional loudness skipped. All failures preceded pause. Freeze 129 failed at 370.69, alone passed 106.92/108.44/152.07. Clip playback timed out at 600.15 (reverse Warp check also printed), alone passed 121.31/572.47 then timed out 603.61. Document failed after 2225.90 (device loss, simultaneous takes, render handoff), alone passed 1260.39/730.86/610.83. History retention timed out 1504.72, alone timed out 1509.00 then passed 1373.30/1414.11. No test timed out in the 19:36–23:31 pause during UI configuration. Timing across it excluded.

Unchanged b7f72dcc8 and final 983caeb23 both passed the full Debug run with warnings as errors, 6 validators, 394 core passed and optional loudness skipped, 4 window, 4 export, 4 plug and all 24 additional window targets passed. Clip playback and history took 137.26 and 973.37 seconds on main, 258.87 and 1010.80 on the final commit. The two earlier timeouts remain unexplained. No time limits changed.

For win: codex/sc217-keep-envelope-preview at 983caeb23 is ready

## Bounce and render checks · core-3 · 2026-12-30

CLAIMED J13-6, core-3, 2026-12-30 · Group bounce through mute and outside Solo, plan 63 lines.

CLAIMED J13-7, core-3, 2026-12-30 · Preserve dry Pre FX routing on Bounce in Place, plan 82 lines.
CLAIMED J13-8, core-3, 2026-12-30 · Retain the final sample in linear clip bounces and Whole Song, plan 112 lines.

J13-6 a27ee09f0 groupMutedOrExternalSoloBounce, plan 63, final +66/-1. The group bounce keeps its internal mix while ignoring the parent mute and outside Solo.
J13-7 294ed83ba inPlaceRefusesPreFxTap, plan 82, final +86/-5. Stop Bounce in Place before baking processing into a dry send or key.
J13-8 e0a098670 linearClipRoundedEndBounce, plan 112, final +109/-3. Keep all 48,019 samples of a linear clip in a frozen or live bounce and Whole Song.
All nine failures reproduced twice. Linux warnings as errors on b7f72dcc8, all 174 track-bounce checks passed. Full core in 3,170.29 s with 395 passed, one external loudness comparison skipped and only adi_library_tests failing its worker priority assertion (0.48 s). Three isolated retries failed identically (0.29, 0.28 and 0.27 s). Unmodified b7f72dcc8 had the same failure 4/4.
Windows gate pending for ui_shell.cpp. Exercise Ctrl+B with group mute or outside Solo and a picked linear clip before and after Freeze, Pre FX sends and keys in place, and Whole Song on both export pages.

For win: codex/bounce-coverage at e0a098670 is ready

CLAIMED J13-1, core-3, 2026-12-30 · Carry manual automation overrides into offline sessions, plan 250 lines with audio fixture.
CLAIMED J13-2, core-3, 2026-12-30 · Cue Switches and hidden Solo during export, plan 40 lines.
CLAIMED J13-3, core-3, 2026-12-30 · Keep audition switches out of saved state, history and renders, plan 145 lines.

J13-1 · 445cb4d49 · overriddenAutomationInOfflineRenders · planned 250, final +251/-4. Export, Bounce and Freeze use the manual device and fader settings. The test also restores one lane.
J13-2 · a415ff132 · offlineCueModeIgnoresHiddenSolo · planned 40, final +41/-4. Keep the whole group on Main in Cue mode, restore Solo when selected again.
J13-3 · 5fc6c99ee · listeningControls and listeningSwitchHistory · planned 145, final +142/-17. Clip and Limiter audition stays out of renders, history and recall.

All three reproduced twice before repair. All seven focused Linux suites passed on 5fc6c99ee in 184.59 s, with 4,210 checks across Document, Mix Limiter, Mix Document, Cue Monitor, Gesture Playback, Automation Snapshot and Track Bounce. Full Linux core with warnings as errors on 5fc6c99ee in 3,154.70 s, 395 passed and one loudness comparison skipped. Only adi_library_tests failed the worker priority assertion (0.38 s). Repeated alone three times with the same failure (0.32, 0.33 and 0.31 s). Unchanged b7f72dcc8 reproduced it 4/4.

Windows gate pending for ui_main.cpp, native device interaction and the actual Clip processing chain. Try overridden automation and selective re-enable in both Export pages, Freeze and both Bounce commands, Solo before Cue mode, then all seven live listening switches through save, Undo, reopen and render. Linux built the mix host and exercised a recording backend. Native Windows and macOS were not run.

For win: codex/render-listening at 5fc6c99ee is ready

## Joined keyboard review · repairs · 2026-12-30

J98 on #1020 includes the remaining audio, analysis, marker and focus changes. Shared guards and checks count once under SC-681. Counts below are added source/test lines. The follow-up budget was about 100/210 beyond the original plans. Combined diff +94/−27 source and +376/−5 tests. No design or format change.

- SC-681 · browserDeleteKeepsSong, checkPanelClipboard, browserTunings. Analysis plan 8/45, final 34/126 including shared edits. Block song edits from analysis, Project Files and plug-in frames by menu, default and remapped keys, including time edits. Detached Mix View retains song commands. A right-click below the track headers gives the header menu focus.
- SC-682 · clipViewDeleteKeepsClip, envelopeBreakpointStaysChosen, clipControllerEnvelope. Plan 5/14, final 4/13. Preserve local Delete in the Sample and envelope editors. Delete Time cannot remove a marker or point.
- SC-72 · insertMarkerRevealsPosition, songTempoEnvelope. Plan 7/45, final 7/75. Reveal keyboard jumps and the moving edge of Shift selections, including automation, without enabling Follow.
- SC-105 including SC-403 project drops · browserClipDrop, browserProjectTrackDrop, browserDeleteKeepsSong. Plan 20/75, final 29/108. Successful imports and mixer drops give clips the keyboard and project tracks get header focus. Keep Search if the user moved on. Live 12 §§4.10, 41.2 and 41.22 leave post-load focus open.
- SC-243 · clipViewTools. Plan 5/20, final 1/12. Keep the existing MIDI Tools focus check and apply it to clipboard and time commands.
- SC-240 · grooveFileImport, groovePoolRelease, clipWarpSwitch. Part of the shared 100/210 plan, final 19/42. Delete acts on the selected groove, including remapped Delete. Successful groove placement returns focus to the Arrangement.

Tests first at 91ce573fa gave 233 failed checks across Browser, markers, grooves, panel edits and MIDI Tools. This includes setup and expectation errors corrected during testing. All 35 tuning checks passed before changes. Omitted the proposed tuning fix because tuningSelected already requires keyboard focus. The first repair exposed Delete Time being handled as ordinary Delete in two editors, corrected in the final commit. Windows peer tests cover window focus. Native macOS dispatch remains unverified.

The superseded focus-only run at 720bc0db8 timed out in adi_library_tests at 122.97 s and alone at 120.29, 120.92 and 121.93 s. Main b7f72dcc8 passed in 97.11, 115.47, 83.37 and 84.37 s. Cause unresolved on that earlier commit.

At b540059c1 all seven focused groups passed (2,469 checks). Full Windows run with ADI_WERROR=ON passed all six validators, 394 core tests with one optional FFmpeg loudness skip, four UI, four export and four plug-in suites. adi_library_tests passed in 2.08 s. All 27 GUI workflow targets passed, including the six run separately after the full run.

For win: codex/keyboard-focus-2 at b540059c1 is ready against #1020 (b7f72dcc8).

## When audio and MIDI both fail to land · Codex Pro recorder · 30 December 2026
SC-679 · refusedRecordingKeepsMidi · planned +44 / -5, commit +43 / -8. Plain and loop takes retain both reasons and the kept WAV path and gap warning. An empty loop keeps its old warning.
SC-58 · refusedRecordingKeepsMidi · planned +34 / -2, commit +46 / -6. Suggest Capture MIDI for a track with played material and remaining live history. Test actual recovery after removing the write obstruction and check that Capture consumes the note. Together +88 / -13.
On unmodified b7f72dcc8 with tests only (4347fed74), the four message checks failed, and Capture recovered both notes. On 566393956 all 100 focused checks and all five focused suites passed. Full run with warnings as errors passed six validators and every suite except the optional FFmpeg skip and one adi_library_tests timeout at 120.50 s. All 27 GUI targets and native export passed.
Library alone on 566393956 passed in 108.05 s and timed out in 121.86 and 120.23 s. Its explicit 120 s limit takes precedence over CTest's command-line timeout. Same binary and test home directly, 77/77 each in 236.15, 30.64 and 114.66 s. Unmodified main b7f72dcc8 reproduced the timeout in the same slot, 12.97 s pass, 121.14 s timeout, 26.19 and 8.22 s pass. No test deadline changed.
For win: codex/mixed-take-capture at 566393956 is ready

## Global Groove Amount follow-up · Codex Pro recorder · 30 December 2026
CLAIMED DF-W83, recorder, 2026-12-30 · win assigned J100 on codex/groove-amount-playback after def209517. Test override and re-enable, sample-rate changes, frozen tracks, varying amounts across warped loops including Beats, prepared and R3 playback, short loops, the disabled menu and launched clips. Planned +700 / -130 including tests.

## MIDI Tool preview and Undo · repairs · 2026-12-30

CLAIMED SC-243, repairs, 2026-12-30 · Assigned J11 finding 4 on codex/midi-tool-preview. Test pending Auto Apply before Reset, transport, recording, rendering, file commands, external edits and Edit menu commands in clipViewTools. Keep Undo steps distinct. Plan about 45 source and 155 test lines. No storage change.

## Mix View time commands and next reservation · repairs · 2026-12-30

CLAIMED SC-681, repairs, 2026-12-30 · Final review on codex/keyboard-focus-2. J108 K1 and device tiles. Check time commands with Mix View control and tile focus, including Ctrl+Shift+X and Ctrl+Shift+Delete. Plan 10 source and 70 test lines.

CLAIMED SC-787, repairs, 2026-12-30 · Reserved per win after #1021, separate branch after MIDI Tool preview. Review Split, fades, Consolidate, Crop, Reverse and Rename keys in tool windows and panels against the Live 12 manual. Keep main menu availability distinct from unhandled keys in tool windows. Preliminary plan 30 source and 100 test lines.

## Clip window edits and tempo marks · Codex Pro inspector · 2026-12-30

SC-192, SC-202, SC-225, SC-74 and SC-217 · adi_ui_shell_tests --clip-window-only (sampleEditorMouse, clipViewTime, clipWarpSwitch, envelopeBreakpointStaysChosen, adjacentTempoMarks). An interrupted marker drag can no longer overwrite a keyboard edit or a restored step, keep Redo disabled, or take the next Undo after deletion. Escape restores the previous selection. Link, Loop and Length discard abandoned envelope previews. Clicks near edges and overlapping tempo marks use the drawn columns. The reported direct miss at x=0 did not reproduce with the actual tick resolution. The outer hit area at maximum zoom did fail. Transport state was tested, native Mac menu shortcuts were not. The first test build caught a shadowed test local, renamed before the run. 37/654 checks failed at 5b1656d9c, then 43/661 with added cases at bca905251, including downstream failures. All 661 passed at 30fe192e3. The deliberate assertion and two 32-byte debug allocations appeared on both sides. Joined diff +609/−24, including 404 test lines.
For win: codex/clip-window-2 at 30fe192e3 is ready against b7f72dcc8. Contains codex/waveform-cancel 1ce400cc8, codex/sc74-tempo-ruler-hit ccf2e95aa and codex/sc217-keep-envelope-preview 983caeb23. One full run with warnings as errors. All 27 GUI suites, seams, six validators, four export and four plug-in checks passed. Core 394 passed, optional adi_loudness_ffmpeg_tests skipped.

## Escape during a drag · Codex Pro inspector · 2026-12-30

CLAIMED ADR-0216 follow-up, inspector, 2026-12-30 · codex/escape-cancels on codex/clip-window-2. Test Escape during a pull and a later release, keeping the value and Undo history unchanged. Mix View scalar, built-in graph, Device View knob, mixer delay, cue and new sends, Arrangement brace, locator, signature and track header, Note Editor gestures, Clip View fields and Control Bar. Marker cancellation already covered by the base. Plan about 300 source and 300 test lines, separate commits per area.

## Export options · core-3 · 2026-12-30

CLAIMED J13-4, core-3, 2026-12-30 · Reject unsupported WAV and AIFF rates before rendering, plan 45 lines.
CLAIMED J13-5, core-3, 2026-12-30 · Preserve the chosen Loudness target and True Peak ceiling on reopening, plan 40 lines.

CLAIMED SC-714, core-3, 2026-12-30 · Existing J13-4 claim above, now numbered in the register.
CLAIMED SC-715, core-3, 2026-12-30 · Existing J13-5 claim above, now numbered in the register.

SC-714 / J13-4 · eaad90904 · exportRateAdmission · planned 45, final +42/-4. Block WAV and AIFF below 44100 Hz in both menus, preflight and render admission.
SC-715 / J13-5 · 83eef099f · exportLoudnessPreferences · planned 40, final +37/-2. Keep the dialog level choice until Settings changes.

Both reproduced twice. The two focused suites passed 624 and 402 checks in 16.00 s with warnings as errors. 83eef099f full Linux build and tests in 3,224.47 s. 395 passed and the loudness comparison skipped. Only adi_library_tests failed on worker priority (0.41 s), then identically alone (0.40, 0.28, 0.31 s). Same failure on unchanged b7f72dcc8 4/4. After the records-only merge of 8492db653 the build found no changes. All 397 suites ran again on 59b0e348a in 3,619.08 s, same 395 passes, skip and library failure (0.35 s, then 0.55, 0.49 and 0.48 s alone).

Windows gate pending for ui_export.cpp. Check both WAV and AIFF menus, a low-rate preset, project rate, 44.1 and 48 kHz exports, and closing and reopening with changed or unchanged loudness defaults. The existing behavior on opening the page is unchanged.

For win: codex/export-options at 59b0e348a is ready

## Mix View time commands · repairs · 2026-12-30

SC-681 · checkMixTimeCommands in mixChannelNavigation and mixViewShell. J108 K1 and the device tile follow-up. Planned 10 source and 70 test lines, final +7/−3 source and +78 tests since b540059c1. On test-only d7c9dfbac, 50 checks failed with channel search, channel list, Main meter, Stack toolbar or device tile focused. The tile handled shifted time shortcuts as device edits both directly and through the software peer. Time commands are now disabled and refused in those contexts. Ordinary device Cut and Delete and detached Mix View window commands still work.

d85b5d852 passed all 3,520 checks in eight focused groups, including 1,051 Mix View checks. Windows with warnings as errors passed six validators, all four UI suites and all 27 GUI workflow targets (24 additional suites). Per the final review request, the unchanged core was covered by the earlier full run at b540059c1.

For win: codex/keyboard-focus-2 at d85b5d852 is ready against #1020 (b7f72dcc8).

## Bounce coverage repairs · core-2 · 30 December 2026

CLAIMED K03d, core-2, 30 December 2026. Review B1 to B5 and four gaps. Plan 160 source and 360 test lines.
K03d, B1–B5 and gaps 1–4. Planned 160 source and 360 test lines, final +224/-78 source and +350/-2 tests since the main merge. adi_track_bounce_tests passed 241 checks including 960,000 export ends, 120,000 locator positions, Pre FX Audio From and key routing, Device Activator, nested drum returns and MIDI To with outside Solo. Six focused suites passed 1,568 checks. Full Linux core 395 passed, one optional loudness skip and one inherited library worker priority failure. Same failure in three background reruns and on main 8492db653, two ordinary-priority reruns passed. Windows GUI gate needed for Whole Song and Advanced export, rate changes, manual ranges and locator navigation.

For win: codex/bounce-coverage at c38829eb2 is ready

## Render listening final review · core-1 · 30 December 2026

CLAIMED K03e J119 findings 1–5 on codex/render-listening, core-1, 30 December 2026. Plan ~400 lines including stateful export, listening switch and gain stage regressions.

K03e, core-1. Planned ~400 lines, final +413/-79 on top of the main merge. Stateful capture and later automation in Export, Freeze and Bounce (adi_ui_document_tests), instrument overrides (adi_gain_stage_tests), six live switches and authored Gain Compensation (adi_mix_limiter_tests and adi_mix_document_tests). Confirmed the faults twice and passed the focused runs.
Linux Debug with warnings as errors, 397 tests in batches. 395 passed including discovery after its helper was built (first run missing dependency, then 3/3 isolated), one optional loudness comparison skipped. Only adi_library_tests failed worker priority on the first run and three retries at the runner's combined scheduling priority. Passed 3/3 each at default and intermediate priority. Same failure 4/4 on the previously tested b7f72dcc8 baseline, identical code to 8492db653. Windows gate still needs the GUI set, live panel and mapping, CLAP and VST3 state capture and actual render levels.
For win: codex/render-listening at e1834ba51 is ready.


## Global Groove Amount review repairs · Codex Pro recorder · 30 December 2026
DF-W83 · groovePlayback, songTempoEnvelope, grooveInputs, grooveLoopEdges and grooveLoopModes · planned +700 / -130, final +809 / -92 for the repairs. The extra lines include the two real slider paths and a bounded range lookup for changed loops inside a block. On the original engine with tests only (930a28fd3) the three freeze checks, four MIDI checks, eight Warp checks and both slider checks failed. The unavailable chooser explanation already passed. The short Main menu exits before the unrelated Show Automation entry, so I left it unchanged.
Both sliders override the enabled lane and Re-Enable returns to the lane. Rate changes recompile from the authored data. Freeze follows global and lane edits for assigned clips. R3 checks later ratios and follows moving physical loop edges. Reversed and strongly transposed loops use prepared pages in song time and Beats reprojects the grid. Session clips still need launch-time evaluation of the same playing Main lane. Also left open in DF-W83 are prepared loops with separate pitch edits.
After fixing a shadowed name, f828e43ca passed focused core and UI, all and all 27 GUI targets. Merged the four records from 8492db653. On f0433df11 warnings as errors, six validators, 395 core entries (optional FFmpeg skipped), four window, four export and four plug-in suites had no failures. All 24 remaining workflow targets passed and SC-506 native Save passed again.
For win: codex/groove-amount-playback at f0433df11 is ready.


## Mixed take recovery review · Codex Pro recorder · 30 December 2026
CLAIMED SC-679 and SC-58, recorder · win assigned J107 M1 and M2 on codex/mixed-take-capture after 566393956. Check that remaining MIDI is capturable, preserve both reasons outside the compensated range and on unusable audio. Planned +120 / -20 with the document and MIDI tests.

## Escape during held edits · Codex Pro inspector · 2026-12-30

ADR-0216 finding 7 · adi_ui_shell_tests --escape-drags-only. Escape ends the drag through further movement and release, keeping the prior value and Undo step. groupTracks and arrangementScrubEdgeScroll cover header reorder, signature, locator and loop brace. controlBarAdjustments, sendKnobs, clipViewFields, clipViewTools and clipWaveforms cover bar, mixer and clip fields. clipViewNotes, clipViewMore, clipViewTime and clipViewClipTime cover 12 note gestures. stripParamUndo and mixViewShell check live scalar restoration. builtinPanelWithoutConfigure checks a single-axis graph sends Cancel. Used the existing document preview owner. Ruler and Warp cancellation already passed in clipViewTime and sampleEditorMouse on this base. No extra sample trim, EQ or header resize changes without a failing case. Planned about 300 source and 300 test lines. Above clip-window-2, source +171/−47 and tests +265. 75/4086 checks failed before on 8679680a9. All 4089 passed on fda566ee6 with three shutdown checks added. Focused Windows teardown releases the dismissed menu peers. The deliberate assertion probe and two 32-byte debug allocations remain.

For win: codex/escape-cancels at 83659dc3f is ready against 8492db653, containing codex/clip-window-2 30fe192e3. Warnings as errors. One full run on fda566ee6 passed all 27 GUI suites, seams, six validators, four export and four plug-in checks. Core had 392 passes, optional loudness skip and two failures. adi_audio_recording_tests reported writer did not drain at 14.59 s, passed 3/3 alone at 8.42, 14.29, 9.40 s. adi_library_tests timed out at 120.33 s, passed 3/3 alone at 9.84, 3.97, 7.45 s. Main then added four Markdown changes only. After merging them, six validators, migrate, settings, param_ops, param_edits, seams and all 27 GUI suites passed again. On Windows check Escape with the pointer still held on a device knob, then move and release before trying a fresh edit.

## Recording faults · core-2 · 30 December 2026

CLAIMED K04a recording, core-2, 30 December 2026. J12 findings 7, 2, 3, 1, 5, 6, 8, staged 4 and checked recording follow-ups. Plan 360 source and 900 test lines. Separate from the refused-take work.
CLAIMED SC-738, core-2, 30 December 2026. J12 2 and 6. Plan 20 source and 150 test lines for the mixed punch tail and monitoring.
CLAIMED SC-736, core-2, 30 December 2026. J12 3. Plan 35 source and 90 test lines for dropout continuity.
CLAIMED SC-737, core-2, 30 December 2026. J12 1 and format admission. Plan 45 source and 120 test lines.
K04a recording, J12-7 pendingLoopStart, J12-5 midiReplaceRecordingMutesOldClipAndMonitorsLive, J12-8 recordedAutomationSurvivesSampleRateChange, midiCrashRecovery, recordWaitsForPlay and J12-4 trackAudioInputRecordingCompensatesSourceLatency. Whole branch plan 360 source and 900 test lines, final +188/-59 source and +891/-15 tests including the three rows below.
SC-738, b454a2bb6 and a0b8bc81b, mixedPunchOutKeepsCompensatedAudioTail and liveInputMonitoring. Plan 20 source and 150 test lines, final +14/-5 source and +108/-1 tests.
SC-736, 0d195a1da, dropoutDuringMidiAndAudioRecordingContinues and midiDropoutAcrossLoop. Plan 35 source and 90 test lines, final +8/-0 source and +133/-1 tests.
SC-737, 6cc4aab54 and a581f733d, unsupportedFormatWhileRecordingLandsTake and unsupportedFormatRefusesRecording. Plan 45 source and 120 test lines, final +13/-3 source and +126/-0 tests.
Linux core with warnings as errors, main 8492db653. 395/397 passed, one optional loudness comparison skipped. The library worker priority assertion failed in the full run and three isolated low-priority reruns, also three times on main. Two normal-priority reruns passed. All 136 focused recording checks and 72 crash recovery checks passed twice. Window build and GUI checks pending Windows, including recordWaitsForPlay.
For win: codex/recording-faults at fbc0ccab3 is ready

## Undo and editing faults · core-2 · 30 December 2026

CLAIMED K04a Undo, core-2, 30 December 2026. J11 findings 1, 2, 6 and 8. Plan 160 source and 260 test lines.
K04a Undo, J11-1 cyclicEdit and graph, J11-2 rangeTimeLaneScope, J11-6 authoredManualFadeShapes, J11-8 cropMidiEnvelopes. Plan 160 source and 260 test lines, final +170/-91 source and +193/-4 tests.
Linux core with warnings as errors, main 8492db653. 395/397 passed, one optional loudness comparison skipped. The library worker priority assertion failed in the full run and three isolated low-priority reruns, also three times on main. Two normal-priority reruns passed. The extracted Arrangement crop command passed twice in three cases. Full GUI build and checks pending Windows.
For win: codex/undo-faults at 8eff0f448 is ready

## Open plug-in windows and Undo · checker · 30 December 2026

CLAIMED J11 findings 3 and 5, checker, 2026-12-30 · codex/plugin-window-undo. Test pluginWindowStateUndo, trackClipboard and pluginWindows for pending patch edits before Redo, history and snapshot restores, Ungroup, and a displaced editor after same-ID replacement. Plan about 175 test and 40 source lines. No change to saved data.

## MIDI clips and Note Editor · Codex Pro inspector · 2026-12-30

CLAIMED SC-840 through SC-849 and SC-232 Session chase follow-up, inspector, 2026-12-30 · codex/note-editor-day on codex/clip-window-2 plus main. Controller tempo, looped cuts, multi-clip selection and tools, envelope time edits, quantize overlaps, negative ruler, folded pitches, Session chase and controller prefix paint. Plan eleven separate commits, about 1,500 source and 950 test lines in all, no song format change.

## Session recovery review · core-3 · 2026-12-30

CLAIMED J108 S1, core-3, 2026-12-30 · SC-703 built-in sample and knob recall, plan 60 lines.
CLAIMED J108 S2, core-3, 2026-12-30 · SC-703 Undo from another window after local first edits, plan 55 lines.
CLAIMED J108 S3, core-3, 2026-12-30 · SC-703 replacement device identity including remote host, plan 65 lines.
CLAIMED J108 S4, core-3, 2026-12-30 · SC-704 avoid the same-song close alert, plan 25 lines.

J108 S1 · 220f47b34 · outsideBuiltinSample · planned 60, final +56/-4. Restore opening built-in slots separately from knobs.
J108 S2 · dc83511d8 · outsideUndoLocalFirstEdit · planned 55, final +55/-6. Capture the first local value once as the committed batch arrives.
J108 S3 · 11c406c9f · outsideDeviceReplacement · planned 65, final +74/-5. Check identity including the host before recall and after clone loading.
J108 S4 · 369826c44 · reopeningCloseWarning · planned 25, final +23/-1. Keep the raw checkpoint result, skip the alert only for a same-file handoff.

All four reproduced twice before repair. All six focused Linux suites passed on 369826c44 in 203.48 s, including Document (2,470 checks), Remote Session, Session, Param Ops, Gesture Playback and UI Param Capture. Full Linux core with warnings as errors on 369826c44 took 3,620.06 s. 395 suites passed and one external loudness comparison was skipped. Only adi_library_tests failed on worker priority (0.43 s), then failed the same check alone three times (0.93, 1.11 and 1.05 s). Reproduced 4/4 on b7f72dcc8 here and 4/4 on unchanged 8492db653 by core-2 in K03d.

Windows gate pending for ui_main.cpp and the actual dialogs. With multiple windows enabled, verify Color Cab sample and knob Undo, first local knob and patch Undo/Redo from the other history view, Save, and replacement after reopening the second window. Try reopening the same file via Open Recent and an alias, then leaving a different file with a reader still open. Verify no false alert on handoff and a real warning on the latter. Native Windows and macOS were not run.

For win: codex/session-rescue at 369826c44 is ready

## MIDI Tool preview and Undo · repairs · 2026-12-30

SC-243 · clipViewTools and midiToolRender. Planned 45 source and 155 test lines, final +33/−16 source and +236 tests including the project window, render worker and three device gesture paths. Test-only f4c8e9735 on #1021 reproduced 28 failed checks. Reset now cancels the preview without writing defaults. Later edits, file actions, recording, render and transport use the shown notes. Undo can take back the next edit separately. Also tested Open Recent and window close. The preview stays provisional during rolling playback until the next action, including Stop. No change to the audio engine, song format or visible controls.

Used the actual render and recording entry points and the device controls in place of duplicating all checks at application callbacks. The draft's local transport name would hide the existing member. The recorder test uses callbacks, the window tests use software peers. Live audio and native system Quit were not exercised.

At f1aeb42be all 451 focused checks passed. Full Windows run with warnings as errors passed six validators, four UI, four export and four plug-in suites. Core had 393 passes, one optional loudness skip and one timeout in adi_library_tests at 120.19 s. Three consecutive isolated runs on the same head passed in 4.51, 1.99 and 2.22 s. All 27 GUI workflow targets passed, including six run separately. The initial full run remains recorded as failed.

For win: codex/midi-tool-preview at f1aeb42be is ready against #1021 (8492db653).


## Mixed take recovery review · Codex Pro recorder · 30 December 2026
SC-58 and SC-679 · liveHistoryConsumption, wrapAndIsolation, refusedRecordingKeepsMidi, mixedPunchKeepsMidi and recordMidiWhenAudioFallsBeforeSongStart · planned +120 / -20, final +143 / -24 for both repairs. Includes a small rolling buffer and a first callback without physical audio. Tests alone on 5e1627a22 failed two MIDI and three document checks. Both refused recordings still had playable notes after the MIDI write failure.
Capture MIDI and the availability hint now use the same event rule. The callback publishes the last usable serial. The punch and missing input paths keep both reasons and offer capture when it can help. A release or per-note pitch alone stays readable without a recovery promise.
Merged main 8492db653. On 0283b1971 the six focused core suites and document suite passed, then the full run with warnings as errors, six validators, 395 core entries (optional FFmpeg skipped), four window, four export and four plug-in suites had no failures. All 27 GUI targets and SC-506 native export passed.
For win: codex/mixed-take-capture at 0283b1971 is ready.

## Automation audit · repairs · 2026-12-30

Assigned J136 on codex/automation-day. Planned source/test lines below. SC-823 overlaps SC-840 on codex/note-editor-day. Review the two controller clocks together when landing and take only one implementation.

CLAIMED SC-820, repairs, 2026-12-30 · Native Mix function activator under automation, 10/15.
CLAIMED SC-821, repairs, 2026-12-30 · Keep the recorded automation pass through a loop change, 20/46.
CLAIMED SC-822, repairs, 2026-12-30 · Preserve tempo ramps through time edits, 399/102.
CLAIMED SC-823, repairs, 2026-12-30 · MIDI controllers follow ramps and late first tempo rows, 18/64.
CLAIMED SC-824, repairs, 2026-12-30 · Drag selected faders and pans from the values heard, 69/35.
CLAIMED SC-825, repairs, 2026-12-30 · Override automation at the saved value including low levels, 244/206.
CLAIMED SC-826, repairs, 2026-12-30 · Track Activator follows automation, 75/70.
CLAIMED SC-827, repairs, 2026-12-30 · MIDI mapping and automated controls, 51/157.
CLAIMED SC-828, repairs, 2026-12-30 · Parked device activators and upstream latency, 5/50.
CLAIMED SC-829, repairs, 2026-12-30 · Lane display changes between Copy Time and Paste Time, 4/4.


## Sound cards and MIDI devices · Codex Pro recorder · 30 December 2026
CLAIMED SC-860, SC-861, SC-862, SC-863, SC-864, SC-865, SC-866, SC-867, SC-868, SC-869, SC-870 and SC-871 · win assigned J138 on codex/sound-cards. Test format refusal and recovery, output grants, MIDI roles and port identity, device return, channel and format negotiation, transport detachment and no-device operation using simulated devices. Planned +1150 / -110 including tests and rows.

## Editing day review · core-3 · 2026-12-30

CLAIMED J143 patch 01, core-3, 2026-12-30 · codex/editing-day reducer, timeout, native journal path and per-clip frame checks, including both review gaps. Plan 90 lines. Leave patches 02 and 03 with the corresponding product repairs.

J143 01 · 3dbdbaad9 · adi_editing_day, planned 90, final +101/-21 including the guide. The old 12-step reduction tried 309 candidates twice and twice missed a point beyond the media and a missing length. The four-step reproducer now takes 64 trials from 12 and 21 from 128. All phases share caps of 64 trials up to 32 steps and 256 above, with a 60 s limit on starting another trial. Check positive known media lengths per clip, preserve the native journal path and allow 240 s for the short gate.

Main 8492db653 included. Linux warnings as errors, adi_project_files_tests passed 255 checks in 10.77 s. Short passed in 25.39 and 25.38 s, two seeds, 24 edits, five paired pastes, two save checks. Explicit four-step replay passed in 6.31 s. Only the test, its registration and guide changed. Full check left to the Windows gate per the K01 note. Try a non-ASCII temporary directory in Debug. Review checks 02 and 03 remain with the corresponding engine fixes.

For win: codex/editing-day at 3dbdbaad9 is ready

## Escape while holding a control · core-3 · 2026-12-30

J144-1 · plan 100, final +126 -4 · cancelDeviceSurface, midiDeviceLearn, midiLearnModes. A competing turn cannot join a held knob or override a refused lane.
J144-2 · plan 220, final +148 -17 · cancelDeviceSurface. Restore playback and recording state for single and paired previews. Drop cancelled passes before busy Stop or Save.
J144-3 · plan 35, final +11 -3 · arrangementScrubEdgeScroll. Release the held locator or loop before other Escape actions.
J144-4 · plan 150, final +166 -22 · mixerDragLive, rackMixer, sendKnobs. Release live and fallback controls including repeated cancellation and the next send.
J144-5 and shared coverage · plan 300 + 400, final +607 -123 · plottedGestures, stripParamUndo, hostedPanelXY, mixViewShell, mixerDragHeard and 43 shell cases. Covers teardown, refusal, EQ, XY, sidechain, popup levels, cab, trims, pads, sends, grooves, note tools, fades and further editor gestures.
Linux Werror 470504ffa with main 8492db653. 395 passed of 397 in 3559.61 s, one optional loudness skip. Library worker priority failed in the run and three isolated background repeats as on clean main. Both ordinary priority repeats passed. No change to that code.
Windows gate pending for all 27 GUI suites, including adi_ui_shell_tests --escape-drags-only and full shell, adi_ui_mix_functions_tests and adi_ui_eq_pages_tests. Check actual capture, unbounded pointer, external gesture boundaries and MIDI overlap. Coordinate the groove view with K03g.
For win: codex/escape-cancels-2 at 470504ffa is ready

CLAIMED J144-1, core-3, 2026-12-30 · Isolate mouse and MIDI turns and refuse without overriding automation. Plan 100 lines.
CLAIMED J144-2, core-3, 2026-12-30 · Restore automation on single and paired Cancel including busy retries and Stop. Plan 220 lines.
CLAIMED J144-3, core-3, 2026-12-30 · Give the held scrub gesture precedence. Plan 35 lines.
CLAIMED J144-4, core-3, 2026-12-30 · Release mixer and rack controls, including live and refused previews. Plan 150 lines.
CLAIMED J144-5, core-3, 2026-12-30 · EQ, XY, device panel teardown and remaining song controls. Plan 300 lines plus 400 for the Escape test table and inventory.

## Session groove playback · core-1 · 30 December 2026

CLAIMED K03g, SC-547 and DF-W83, core-1, 30 December 2026. Plan ~1,400 lines including launch, render and timing tests on codex/groove-amount-2.

SC-547 / DF-W83 · Main amount for Arrangement and launched MIDI and Warp, slider override, header and gesture refresh. Planned ~1,400 lines, +916 / -113 beyond the Arrangement branch (+2,054 / -240 total). adi_midi_clips_tests, adi_launch_midi_tests, adi_launch_audio_tests, adi_session_warp_integration_tests, adi_session_performance_capture_tests, adi_warp_playback_tests, adi_gesture_playback_tests passed. Recorded Re-Pitch matched Export, Freeze and Bounce to under 1e-15. Static median 306 → 308 microseconds for 24 tracks, moving 326. Linux 395 passed of 397, one optional comparison skipped and one known worker priority failure repeated only at the runner's priority. Windows gate needs the full GUI set including adi_ui_shell_tests, both Amount controls during playback, empty and legacy lanes, Re-Enable and audible Warp checks including Complex, Beats and Texture.

For win: codex/groove-amount-2 at 81aa24e52 is ready

## Session recovery follow-up · core-2 · 30 December 2026

CLAIMED K03h, core-2, 30 December 2026. J171, first touches across a history jump and queued Undo, outside changes under mix automation, and a replacement during clone. Plan 90 source and 155 test lines on codex/session-rescue-2 from 369826c44.
K03h from 369826c44. Plan 90 source and 155 test lines, final +76/-49 source and +158/-3 tests. 6113c566e outsideUndoLocalFirstEdit, 18ed41e12 outsideMixAutomation and outsideBuiltinSample, cfe386260 outsideReplacementDuringClone. Focused 90/90 and 183/183 twice, parameter ops and replay passed.
Linux core with warnings as errors, main 8492db653. 395/397 passed, one optional loudness comparison skipped. The library worker priority assertion failed in the full run and three isolated low-priority reruns, also three times on main. Two normal-priority reruns passed. Windows gate needs full GUI build and suites, two windows and history jumps under automation, live editor and device replacement, same-song reopen and close warnings during backup or history reload.
For win: codex/session-rescue-2 at cfe386260 is ready

## Tool windows and Arrangement keys · repairs · 2026-12-30

SC-787 · toolEditKeys. Planned 30 source and 100 test lines, final +17 source, +129 tests and one register row. Live 12 §§6.8, 6.9, 6.12, 6.13, 8.1.1.2, 8.4.2, 8.11, 41.2, 41.5 and 41.16 identify the shortcuts and targets. For unhandled keys in tool windows, applied the 30 December ruling. Split, Create and Delete Fades, Consolidate, Crop, Reverse and Rename stay out of the Arrangement when the tool has focus. An explicit enabled main menu choice remains available. No display or format change.

On 9dc99d1de the new checks failed 41 times. Expanded coverage on aacd4f4ba gave 46 failures, including MIDI Tools, MIDI envelopes, Groove Pool and Mix View controls. A plug-in frame already took the default Delete Fades key. Six focused groups passed on becf24520 (2,435 checks). The tests use software peers. Native macOS routing remains unverified.

Full Windows run with warnings as errors on becf24520 reported FAIL. Six validators passed. Of 395 core tests, 392 passed, one optional loudness check skipped, adi_agent_log_tests failed waiting for a lock (15.02 s) and adi_app_control_tests missed a WebSocket reply (17.00 s). Three of four UI suites passed including the shell. adi_ui_document_tests failed take landing and render checks (1653.80 s). Four export and four plug-in suites passed. Three isolated runs each on that same commit all passed. Agent log 1.92, 1.37, 2.41 s. App control 2.90, 3.40, 6.79 s. UI document 899.48, 919.25, 1182.82 s. All 27 GUI workflow targets passed including the rerun and six additional suites.

For win: codex/sc787-tool-keys at becf24520 is ready against #1021 (8492db653). Keep both shortcut guards where codex/keyboard-focus-2 touches the adjacent floating window dispatch.

## MIDI clips and Note Editor · Codex Pro inspector · 2026-12-30

Planned together, 1,500 source and 950 test lines. The eleven commits add 1,212 and remove 265 source lines, add 946 and remove one test line. Counts below are source then tests, excluding the register and the earlier clip-window work.

- SC-840 1ddbbe3fb · tempoRampsAndLateOrigin compares controller phase and sustain with TempoMap, including a late first event. +19/−39, +50.
- SC-841 6a39cd102 · loopedMidiSplitWrapsStartMarker checks a split and left trim past the first turn, Loop off and exact Undo. +25/−6, +48/−1.
- SC-842 449994b72 · clipViewMulti checks plain selection then Delete from both sides. +14/−3, +26.
- SC-843 e281f49a0 · clipViewMulti checks secondary-only transpose and Duplicate, Double in both clips, copied selection and Undo. +166/−62, +37.
- SC-844 845d6b181 · clipViewMulti covers Paste, Stretch, Velocity drawing, marker drags, typed Velocity and Chance, and Chance Down. +251/−69, +127.
- SC-845 79d182594 · cropMidiEnvelopes checks four time commands, pedal releases, curve values, one-step Undo and the displayed lane. Bezier pieces use bounded subdivision. +331/−3, +126.
- SC-846 9d9817d66 · overlaps and clipViewTime cover note and Arrangement quantize collisions, tail trims, on-grid targets, overflow refusal and Undo. The overlap pass uses the journal's checked calculation. +92/−20, +93.
- SC-847 b24716f4d · metersCountBars and clipViewClipTime check 3/4 and 4/4, negative ruler, grid, panning, selector and wrapped playhead. +100/−36, +110.
- SC-848 d2d307b5d · clipViewTime checks folded arrows, chord drag, modifier copy and Shift+Up. +154/−22, +60.
- SC-232 7c907141a · chaseNotesSwitch and chaseFlagsRespectSettings cover Session launches, wraps, CC, pitch, program, nonzero Start and allocation counters. +54/−5, +252.
- SC-849 f57997d29 · clipControllerEnvelope compares pixels either side of the first pressure point. +6, +17.

Before repairs, the tests alone on 75c575729 failed 14 checks across four core suites, 8 in seams, 7 in note edits and 36 across four shell modes. The old API used its existing bounds and render call. The Session switch also failed through the public interface. After repairs all five focused core suites including note transforms passed, plus seams, window state, note edits and the four modes. Reviewed ten offscreen pictures. After ensuring the Envelopes tab was open for the curve check, the four modes passed 944 checks. No format change.

Full Windows MSVC run on f57997d29 with warnings as errors passed all six validators, 394 core tests with the optional FFmpeg loudness test skipped, all four window checks, four export checks and four plug-in checks. The remaining 24 GUI targets passed on the same commit, covering all 27 GUI suites plus seams in total. The focused shell runs still printed the two 32-byte debug allocations. GCC and Clang were not run here.

For win: codex/note-editor-day at f57997d29 is ready against 8492db653, including codex/clip-window-2 30fe192e3. Check SC-823 on codex/automation-day against SC-840 and keep one controller clock. Reconcile the Session start scan in codex/groove-amount-2 with SC-232, keeping the chase switch and the groove-adjusted times. Also check codex/escape-cancels and codex/midi-tool-preview in the Note Editor. Windows gate should exercise Shift-select across two clips, Delete, Duplicate, Stretch and Chance with Undo, look left of bar 1 and copy a folded chord, then check pedal and curve edits and a Session launch with Chase off and on.

## Long sessions and large projects · core-3 · 2026-12-30

CLAIMED SC-900, core-3, 2026-12-30 · Release retired graphs and samples when the device has stopped. Plan 301 lines.
CLAIMED SC-901, core-3, 2026-12-30 · Limit open readers for distinct audio files. Plan 256 lines.
CLAIMED SC-902, core-3, 2026-12-30 · Retire devices after detaching capture and draining all readers. Plan 421 lines.
CLAIMED SC-903, core-3, 2026-12-30 · Index live clips and let idle paging workers sleep. Plan 445 lines.
CLAIMED SC-904, core-3, 2026-12-30 · Reclaim devices beyond the available Undo history. Plan 183 lines.
CLAIMED SC-905, core-3, 2026-12-30 · Index track lookups in the published view. Plan 93 lines.
CLAIMED SC-906, core-3, 2026-12-30 · Build controller identity by track and clip. Plan 106 lines.
CLAIMED SC-907, core-3, 2026-12-30 · Prune obsolete device comparison history. Plan 94 lines.
SC-908 is design only. No implementation in this set.

## Samples and Browser K08 · core-2 · 30 December 2026

CLAIMED SC-880, core-2, 30 December 2026. Arrangement drop and MIDI insert past Session clip IDs. Plan 10 source and 26 test lines.
CLAIMED SC-391, core-2, 30 December 2026. Reopened for clip playback and preview beyond the decoder tests on main. Plan 35 source and 73 test lines.
CLAIMED SC-881, core-2, 30 December 2026. Header-only import bounds. Plan 55 source and 66 test lines.
CLAIMED SC-882, core-2, 30 December 2026. Cold opening of over 32 compressed files. Plan 50 source and 34 test lines.
CLAIMED SC-883, core-2, 30 December 2026. Unwarped transpose defaults. Plan 5 source and 55 test lines.
CLAIMED SC-884, core-2, 30 December 2026. Unreadable library subfolders. Plan 55 source and 95 test lines.
CLAIMED SC-885, core-2, 30 December 2026. Peaks and transients cancellation. Plan 6 source and 10 test lines.
CLAIMED SC-886, core-2, 30 December 2026. Warp and sample assignment cancellation. Plan 44 source and 359 test lines.
CLAIMED SC-887, core-2, 30 December 2026. Crop decode pin lifetime. Plan 19 source and 52 test lines.
CLAIMED SC-888, core-2, 30 December 2026. Track header and mixer drops. Plan 69 source and 62 test lines.
CLAIMED SC-889, core-2, 30 December 2026. Copy-In extension handling. Plan 2 source and 16 test lines.
CLAIMED SC-890, core-2, 30 December 2026. Current Project audio names. Plan 15 source and 33 test lines.
CLAIMED SC-891, core-2, 30 December 2026. MIDI chooser extensions. Plan 3 source and 6 test lines.
- SC-880 7bbf61c69 dropAudioPastSessionSlotClip, placement 31/31 twice. Planned source/test +10/+26, actual source +30/-7 and tests +33/-1.
- SC-391 184d18ac4 truncatedCompressedClip and compressed, playback 12/12, preview 28/28 and PCM 52/52 twice. Planned source/test +35/+73, actual source +44/-8 and tests +82/-1.
- SC-881 d433b9dca headerBounds, progressive 111/111 twice. Planned source/test +55/+66, actual source +55/-7 and tests +79/-1.
- SC-882 7053fdccb savedHashesOnSessionOpen, progressive 115/115 and playback 12/12 twice. Planned source/test +50/+34, actual source +47/-36 and tests +43/-0.
- SC-883 15472a07b unwarpedTransposed, sample defaults 95/95 twice. Planned source/test +5/+55, actual source +5/-2 and tests +59/-1.
- SC-884 9aa887d66 unreadableSubfolderKeepsSiblings, library 82/82 twice with permission denial. Planned source/test +55/+95, actual source +60/-19 and tests +101/-0.
- SC-885 c7f51a0b4 media peaks and transient cancellation, 38/38 twice. Planned source/test +6/+10, actual source +18/-3 and tests +54/-0.
- SC-886 6d480b8b5 assignmentCancellation and decodeCancellation, sample slots 73/73, Warp import 35/35, actions 128/128, offline 170/170 twice. Planned source/test +44/+359, actual source +34/-22 and tests +299/-2.
- SC-887 2a871e09f cropAudioReleasesDecodePin, material commands 185/185 twice. Planned source/test +19/+52, actual source +15/-6 and tests +43/-1.
- SC-888 80c307640 midiFileDrop, extracted handlers 10/10 twice, window gate pending. Planned source/test +69/+62, actual source +77/-56 and tests +67/-0.
- SC-889 6f42c4e95 imports, material commands 187/187 and narrow-conversion probe twice, native Windows gate pending. Planned source/test +2/+16, actual source +5/-3 and tests +16/-0.
- SC-890 c2ef0ba21 currentProjectAudio, library query twice. Planned source/test +15/+33, actual source +15/-2 and tests +35/-0.
- SC-891 03927ff59 midiFileDrop, chooser pattern check twice, window gate pending. Planned source/test +3/+6, actual source +3/-1 and tests +6/-0.
Full Linux core at 03927ff59, warnings as errors, 397 suites in 2011.01 s. 395 passed, one optional loudness comparison skipped (missing external dependency), one failure in adi_library_tests (81/82). Only the existing "worker lowers its own OS priority" assertion failed under the lowest-priority launcher. Three isolated repeats there failed identically, as did three baseline runs on main 8492db653. Two ordinary-priority reruns passed. The new directory permission checks ran and passed. No thresholds or tests changed to accommodate the failure.
For win: codex/samples-day at 03927ff59 is ready for the Windows gate. No rows omitted. Run the full window set, especially adi_ui_shell_tests / midiFileDrop. Check .clip.adi onto the track header and Mixer, regular projects, mixed drops, Ctrl/Cmd, preview and Undo, and .midi in the actual import chooser. Confirm a Japanese extension with a legacy Windows code page (SC-889), non-elevated folder denial and recovery (SC-884), and native AAC. MSVC, Apple and actual window execution pending.

## Very large songs · core-3 · 2026-12-30

CLAIMED K05, core-3, 2026-12-30 · Seeded song maker and document timings with SQL work counts. Plan 380 lines.

## Mixer repairs · core-1 · 30 December 2026

CLAIMED SC-800, core-1, 30 December 2026. Plan 205 lines on codex/mixer-day.
CLAIMED SC-801, core-1, 30 December 2026. Plan 270 lines on codex/mixer-day.
CLAIMED SC-802, core-1, 30 December 2026. Plan 175 lines on codex/mixer-day.
CLAIMED SC-803, core-1, 30 December 2026. Plan 90 lines on codex/mixer-day.
CLAIMED SC-804, core-1, 30 December 2026. Plan 125 lines on codex/mixer-day.
CLAIMED SC-805, core-1, 30 December 2026. Plan 140 lines on codex/mixer-day.
CLAIMED SC-806, core-1, 30 December 2026. Plan 215 lines on codex/mixer-day.
CLAIMED SC-807, core-1, 30 December 2026. Plan 60 lines on codex/mixer-day.
CLAIMED SC-808, core-1, 30 December 2026. Plan 20 lines on codex/mixer-day.
CLAIMED SC-809, core-1, 30 December 2026. Plan 110 lines on codex/mixer-day.
CLAIMED SC-810, core-1, 30 December 2026. Plan 190 lines on codex/mixer-day.

SC-800 bc47693b6 · Plan 205, +218/-2. checkTrackMoveRouting and moveAndUngroupRoutingValidation, rollback and legacy loop recovery.
SC-801 720e01890 · Plan 270, +250/-19. rebuildAcrossGesture, precision, PDC, refusal, block size and Cancel.
SC-802 3a7b70076 · Plan 175, +108/-4. frozenForeignAdoption, live loops and first input gain.
SC-803 fcbae345e · Plan 90, +86/-1. frozenTracksSkipped, frozen audio, MIDI and Group children, RMS and Undo.
SC-804 91a1d0ed4 · Plan 125, +159/-9. cyclicSendBatches and cyclicSendRefused, including previously dropped sends.
SC-805 307b24bf0 · Plan 140, +227/-1. selectedSendTargets and multiTrackSendDrag, grouped Returns, Escape and one Undo.
SC-806 ec54d9273 · Plan 215, +279/-2. soloReturnAudibility and sendKnobs, planned paths, Cue and send automation.
SC-807 64678fdc2 · Plan 60, +36/-4. filterListenWeighting and permanentMainMeter, K-scales and dBFS.
SC-808 7a5e37fe9 · Plan 20, +7/-7. moveAndUngroupRoutingValidation, immediate edit notification.
SC-809 d178c5ded · Plan 110, +14/-2. testNestedMasterSumming, Post Mixer before both console encoders.
SC-810 open · Plan 190, 0 changed. ADR-0203 d9 and PLAN explicitly keep width and polarity in Utility. Applying stored strip fields would change playback of earlier songs.

Net +1381/-47. Nine focused suites passed. Linux 395 passed of 397, optional loudness check skipped, library worker priority failed at runner priority as on baseline and passed three times each at normal and +10. Windows gate needs the full GUI set including adi_ui_shell_tests (also --routing-choosers-only), adi_ui_shared_spectrum_tests, and real control drags with Escape and Undo. Check grouped Returns, cyclic send refusal, MIDI Map, automation, Return colour, K-12/14/20 and dBFS Filter Listen, and a hosted device during precision and delay switches. With groove-amount-2 keep nextCommitted for the committed and Cancel graphs and publish the groove projection on success. Keep both preview and rebuild tests.

For win: codex/mixer-day at 64678fdc2 is ready

CLAIMED SC-1100, core-3, 2026-12-30 · Adding an edit below the Undo limits should not read the whole log. Plan 65 lines.
CLAIMED SC-1101, core-3, 2026-12-30 · Copying several clips checks the song schema once per selection. Plan 100 lines.

CLAIMED SC-1102, core-3, 2026-12-30 · Check once for absent links and clip envelopes when copying a selection. Plan 65 lines.
CLAIMED SC-1103, core-3, 2026-12-30 · Read each selected track's clips without stepping over every other track for each copy and paste. Plan 60 lines.

CLAIMED SC-1104, core-3, 2026-12-30 · Pasting envelopes for a selection does not copy every staged note stream and clip for each destination. Plan 115 lines.

## Muted track contents · Codex Pro inspector · 2026-12-30

SC-90 · arrangementClipSelectionPaint in adi_ui_shell_tests --muted-track-only. Muting a track dimmed the clip body but left the notes, waveform and both loop lines dark. They now use the same mute state as the background. The clip selector keeps its own ink. Planned 14 source and 30 test lines, final +13/−12 source and +42 tests. No device changes.

For win: codex/sc90-muted-track-content at dab744e99 is ready against 8492db653. The test alone failed 4/38 comparisons on 15d4cfcd8. After the change all 38 passed including Undo. Inspected the pictures at twice normal size. The muted-track and muted-clip PNGs are byte-identical for MIDI and for audio within the same run. Windows with warnings as errors passed all six validators, 394 core tests with the optional FFmpeg loudness skip, all 27 GUI suites plus seams, four export and four plug-in checks. The focused run prints the harness assertion probe and the same two 32-byte debug allocations. Check both loop boundaries when toggling a track activator.

## Keep Latency in a track selection · Codex Pro inspector · 2026-12-30

NEEDS A LIVE READING: SC-758: On a US keyboard with M enabled, record the pitches, if any, on O, L, P, semicolon and apostrophe, the octave message after X, and the two lowest velocities reached by pressing C. The Live 12 diagram on p. 1004 ends at the upper C, the SC-594 measurement reports D and SC-758 calls for F. §17.3.2 lists steps of 20 without a confirmed floor of 1.
CLAIMED SC-766, inspector, 2026-12-30 · Apply Keep Latency to the selected recording tracks together, with one Undo. Check the button and monitor menu, a mixed selection and a click outside it. Plan 20 source and 55 test lines.

## Reversed Warp Markers · Codex Pro inspector · 2026-12-30

CLAIMED SC-764, inspector, 2026-12-30 · While SC-766 waits for a build, prepare the Sample Editor check for reversed marker positions, hit testing, motion, insertion and transient ticks on an asymmetric warp map. Shared Sample Editor part of SC-731 only, not Extract Groove or engine changes. Plan 35 source and 70 test lines.

## CPU meter · Codex Pro inspector · 2026-12-30

CLAIMED SC-768, inspector, 2026-12-30 · Prepare the Control Bar test during the build pause. Live 12 §37.1.1 p. 954 shows separate Average and Current switches and a single percentage readout. Check both loads together, each separately, Off and loss of the device. Plan 60 source and 55 test lines.

## First bar to last · core-2 · 30 December 2026

CLAIMED SC-1060, core-2, 30 December 2026. Frozen source Pre FX sidechains. Plan 3 source and 88 test lines.
CLAIMED SC-1061, core-2, 30 December 2026. Warp From Here clip bounds. Plan 75 source and 40 test lines.
CLAIMED SC-1062, core-2, 30 December 2026. Offline latency, retaps and long-delay render comparisons. Plan 88 source and 330 test lines.
CLAIMED SC-1063, core-2, 30 December 2026. Uncompensated click and Link timing. Plan 6 source and 80 test lines.
CLAIMED SC-1064, core-2, 30 December 2026. MIDI takes and slots on audio conversion. Plan 64 source and 90 test lines.
CLAIMED SC-1065, core-2, 30 December 2026. Record Quantize near take boundaries. Plan 7 source and 37 test lines.
CLAIMED SC-1066, core-2, 30 December 2026. Portable sample state when copying. Plan 8 source and 19 test lines.
CLAIMED SC-1067, core-2, 30 December 2026. Expired fades in Warp as Loop. Plan 29 source and 44 test lines.
- SC-1060 ad6da13d7 frozenPreFxSidechain, Freeze commands 209/209 twice. Planned source/test +3/+88, actual source +0/-3 and tests +101/-0.
- SC-1061 7189dc6e4 warpFromHereClampsBounds and warpFromHereMovesLateStart, Warp actions 137/137 twice. Planned source/test +75/+40, actual source +54/-1 and tests +72/-0.
- SC-1062 cbf1b372a uncompensatedOfflineRetap 112/112, uncompensatedExportAndFreezeLatency and groupLatencyParity 55/55 twice. Planned source/test +88/+330, actual source +71/-8 and tests +394/-3.
- SC-1063 9819179ab countInAndMetronomeUncompensated 374/374, latencyBoundary 194/194 twice. Planned source/test +6/+80, actual source +9/-3 and tests +42/-10.
- SC-1064 dd605adfa flattenMidiTrackDropsMidiTakes, Freeze commands 222/222, clip edit 668/668, edit plan 794/794 and playback 767/767 twice. Planned source/test +64/+90, actual source +57/-1 and tests +94/-0.
- SC-1065 OPEN recordQuantizeNeverFlingsToOppositeGridLine conflicts with arrangementMidiRecordTriplets and ADR-0286 d4, patch omitted. Planned source/test +7/+37, actual source +0/-0 and tests +0/-0.
- SC-1066 14b9a647e devicePresetRoundTrip 33/33 twice. Planned source/test +8/+19, actual source +8/-1 and tests +41/-0.
- SC-1067 ad78f0232 warpAsLoopClearsExpiredSplitFade, Warp actions 147/147 twice. Planned source/test +29/+44, actual source +29/-5 and tests +44/-0.
The graph, offline latency subset, transport and Link each passed twice with the thread checker at 9819179ab, 735 checks per round. No suppressions. The group used a real 2,053-frame delay, an internal post-FX sidechain and a 13-frame external return. Compared 6,272 stereo frames including the opening and tail with compensation both off and on. Live Main includes the return. Group files are compared upstream of that return. Whole-group Freeze uses the capture API. The document checks cover a serial-source Freeze, a group Bounce to New Track and a keyed Bounce in Place against compensated exports with live compensation disabled. A concurrent reader observed 256 delay changes in each precision.
Linux Debug, warnings as errors. GNU full build at ad78f0232. Clang built the focused targets. The full run took 2007.68 s for 397 suites. 395 passed, one optional loudness comparison skipped, and adi_library_tests failed on the worker lowering its own OS priority. The same assertion failed three times alone at lowest background priority here and three times on main 8492db653. Two isolated runs here at ordinary priority passed. No test changes or exclusions for that failure.
For win: codex/first-to-last at ad78f0232 is ready for the Windows gate, SC-1065 OPEN (ADR-0286 d4). Run the full GUI set. Check a frozen Pre FX key across a device preview and Undo, both Warp actions on split and late loops, Delay Compensation off with count-in and Link, group export and both bounces with a delayed key and return, MIDI takes and Session slots after Flatten and Undo, and a pasted embedded preset waveform with no source file. Native window, MSVC and Apple runs pending.

## Very large songs · core-3 · 2026-12-30 · results

- K05 seeded song driver, adi_large_song · plan 380 lines, final +410/-0 including instructions. Compared three sizes twice and checked saved music.
- SC-1100 underBudgetWork · plan 65, final +43/-0.
- SC-1101 copySchemaWork · plan 100, final +133/-46.
- SC-1102 copyLinkWork · plan 65, final +47/-5.
- SC-1103 selectedTrackWork · plan 60, final +30/-3.
- SC-1104 pasteWork · plan 115, final +74/-36.

For win: codex/large-songs at 63ac37076 is ready for the Windows gate. Debug with warnings as errors, 395 passed, one optional loudness comparison skipped. The library worker priority assertion failed, also 3/3 isolated at background priority, passed 2/2 at normal priority. Same failure previously reproduced 4/4 on the base 8492db653. Please check the window suites and Save As with 2,000 samples at normal handle limits. No song format change.

## Built-in instruments and effects · core-3 · 2026-12-30

CLAIMED SC-1000, core-3, 2026-12-30 · Delay and Echo link. Plan 145 lines.
CLAIMED SC-1001, core-3, 2026-12-30 · Instrument bypass reset. Plan 65 lines.
CLAIMED SC-1002, core-3, 2026-12-30 · MIDI effect flush. Plan 100 lines.
CLAIMED SC-1003, core-3, 2026-12-30 · Old presets. Plan 140 lines.
CLAIMED SC-1004, core-3, 2026-12-30 · Rack gates. Plan 40 lines.
CLAIMED SC-1005, core-3, 2026-12-30 · Note termination. Plan 60 lines.
CLAIMED SC-1006, core-3, 2026-12-30 · Crossover. Plan 95 lines.
CLAIMED SC-1007, core-3, 2026-12-30 · MPE controls and pedal release. Plan 650 lines.
CLAIMED SC-1008, core-3, 2026-12-30 · Shifter reset. Plan 90 lines.
CLAIMED SC-1009, core-3, 2026-12-30 · Note Length latch. Plan 25 lines.
CLAIMED SC-1010, core-3, 2026-12-30 · Arpeggiator repeats. Plan 25 lines.
CLAIMED SC-1011, core-3, 2026-12-30 · High sample rates. Plan 165 lines.

## External control · core-1 · 30 December 2026

CLAIMED SC-1040, core-1, 30 December 2026. Plan 35 lines on codex/control-day.
CLAIMED SC-1041, core-1, 30 December 2026. Plan 30 lines on codex/control-day.
CLAIMED SC-1042, core-1, 30 December 2026. Plan 35 lines on codex/control-day.
CLAIMED SC-1043, core-1, 30 December 2026. Plan 285 lines on codex/control-day.
CLAIMED SC-1044, core-1, 30 December 2026. Plan 140 lines on codex/control-day.
CLAIMED SC-1045, core-1, 30 December 2026. Plan 430 lines on codex/control-day.
CLAIMED SC-1046, core-1, 30 December 2026. Plan 90 lines on codex/control-day.
CLAIMED SC-1047, core-1, 30 December 2026. Plan 95 lines on codex/control-day.
CLAIMED SC-1048, core-1, 30 December 2026. Plan 310 lines on codex/control-day.
CLAIMED SC-1049, core-1, 30 December 2026. Plan 130 lines on codex/control-day.
CLAIMED SC-1050, core-1, 30 December 2026. Plan 55 lines on codex/control-day.

SC-1040 a0885724f, plan 35, +24/-4. adi_changeset_tests testGuardrails, internal operations.
SC-1041 e6edfed0f, plan 30, +25/-1. adi_changeset_tests testGuardrails, Undo-only fields.
SC-1042 593202db0, plan 35, +25/-4. adi_changeset_tests testGuardrails, marker prompt removal.
SC-1043 b0acfbd31, plan 285, +266/-3. adi_app_control_tests testLiveDragAndSyncGuard, active edits, groups, session sync.
SC-1044 de8fcb123, plan 140, +120/-5. adi_app_control_tests testAgentToolTimeoutAfterTaken, delayed owner.
SC-1045 b17e4a974, plan 430, +333/-18. testWire, testResponseFrameLimits and testLevel2, reply limits including level 2.
SC-1046 7559c7f5c, plan 90, +74/-3. adi_consent_tests testConcurrentLockContention and testBadLocalFiles.
SC-1047 568d04109, plan 95, +135/-5. adi_app_control_tests testLoopbackStandingConsentSurvivesReconnect, consent per pairing and route.
SC-1048 cb5f69724, plan 310, +242/-28. adi_control_mcp_tests testIdempotentPropose, both eviction orders and live status.
SC-1049 0ddadfc13, plan 130, +121/-9. adi_app_control_tests testLivePolicyReconfigure, existing connection, stop, startup notice.
SC-1050 518cb7cd0, plan 55, +44/-1. adi_control_mcp_tests testProjectionDetails, track and bar filters.

For win: codex/control-day at 6049a0edf is ready. All 11 rows included. Merged main 1d85573d6. Linux Debug with warnings as errors, six focused suites passed, then 446 passed, one optional loudness comparison skipped, zero failures in 3372.68 s. Windows gate still needed. Run the full GUI set, app control and consent suites. Check testLivePolicyReconfigure with an occupied port at startup and in Settings, disable and reconnect, tier and request limits, standing versus one-time consent, Windows file locks, slow agent calls, large replies and live review during drag, knob movement, export, rendering, take completion, recording and frozen group playback.

## Export matches playback · core-2 · 30 December 2026

CLAIMED SC-1105, core-2, 30 December 2026. Export, Freeze, Bounce and recombined tracks compared against live audio across generated songs. Plan 480 test lines and 6 build lines.

## Phase Nudge during playback · core-1 · 30 December 2026

CLAIMED SC-1540, core-1, 30 December 2026. Plan 45 lines on codex/nudge-thread.

SC-1540 · 45 lines planned, +38/-2 final. phaseNudgeDuringPlayback in adi_ui_document_tests failed twice on the two new checks before the repair. Passed 19/19 three times and 2397/2397 in the document suite. Press and release now read the published map on the owner thread. No other live owner render entry found. SC-358 and DF-E137 remain open for wider tempo behaviour.

For win: codex/nudge-thread at 1ad99627d is ready for landing 40. Linux warnings as errors, 395 of 397 passed. One optional loudness comparison skipped. The existing library worker priority check failed at +15 three times and passed at normal priority and +10 three times each, matching the baseline. Windows gate should run the full window set, especially controlBarAdjustments and phaseNudgeDuringPlayback, and press and release both nudge directions during live playback.

## Landing 40 core · core-2 · 30 December 2026

CLAIMED K06b, core-2, 30 December 2026. Join 13 reviewed heads in order on codex/landing-40-core from f64bae685. Check touched suites after each, six validators and final full Linux run. No new rows planned.
K06b final +12886/-1334 over main 1d85573d6. All 13 ready heads in order, including nudge-thread, plus updated landing 39. No new rows. SC-889 and SC-890 cover detected format and older catalogs. Integration repairs f138fc028 and 9e99a1053.
Linux WERROR 105/105 focused invocations after corrections and 2/2 on the updated base. Six validators passed. Final tree 833a636c2 tested at a27006552, unchanged after merging main. 447 selected, 446 passed, zero failed, one optional external loudness comparison skipped because its executable was unavailable. Total test time 3,439.89 s.
Open baseline issue: Save As after Paste 50 in the 200-sample exercise failed under the 1024-file limit on both the join and the prior main baseline. Passed twice each at 32768.
For win: codex/landing-40-core at c89f4b96c is ready for Windows checks. Run all nine shell parts, Escape drags, mix functions, EQ pages, shared spectrum and appearance first, then all window suites. Include render queue, document render, record and takes. Native window unbuilt here.

## Two songs, two windows and closing · checker · 31 December 2026

CLAIMED SC-920, checker, 2026-12-31 · read-only Info Text, plan 75 lines.
CLAIMED SC-921, checker, 2026-12-31 · same-song reopen and Undo, plan 105 lines.
CLAIMED SC-922, checker, 2026-12-31 · independent loading markers, plan 265 lines.
CLAIMED SC-923, checker, 2026-12-31 · export interruption, plan 45 lines.
CLAIMED SC-924, checker, 2026-12-31 · reachable export and progress windows, plan 25 lines.
CLAIMED SC-925, checker, 2026-12-31 · Settings ownership and fit, plan 65 lines.
CLAIMED SC-926, checker, 2026-12-31 · hidden Info Text drafts, plan 90 lines.
CLAIMED SC-927, checker, 2026-12-31 · second-launch activation and modal windows, plan 95 lines.

## Built-in instruments and effects · core-3 · 31 December 2026

- SC-1000 Delay timing, Echo measurements, echoReadouts, planned +145, final +136/-56.
- SC-1001 instrumentSustainWithAutomation, planned +65, final +73/-1.
- SC-1002 disarmFlushesThroughMidiEffect, planned +100, final +106/-2.
- SC-1003 migratedBuiltinPresets, planned +140, final +168/-0.
- SC-1004 rackInput, planned +40, final +45/-2.
- SC-1005 OneShot and Sampler midiControllers, planned +60, final +86/-6.
- SC-1006 extremeRates, planned +95, final +106/-3.
- SC-1007 instrumentMpeMasterControls and liveHistoryConsumption, planned +650, final +637/-37.
- SC-1008 shifterMidiBypassReset, planned +90, final +86/-3.
- SC-1009 noteLength, planned +25, final +16/-1.
- SC-1010 arpClock, planned +25, final +19/-1.
- SC-1011 lookahead, Auto Filter, EQ Eight, Overdrive, Resonators, Vocoder and builtinPanelWithoutConfigure, planned +165, final +183/-17.

For win: codex/instruments-day at add6b5763 is ready for the Windows gate. All 12 supplied rows covered. Linux full debug warnings as errors, 395 passed of 397, optional loudness comparison skipped, library worker priority failed as on main 8492db653. Isolated background 3/3 failed, normal 2/2 passed. Second compiler syntax and warning checks passed in 37 files. Windows needs the complete GUI set, especially adi_ui_shell_tests for echoReadouts (Time R, Sync R, SyncMode R and Offset R) and builtinPanelWithoutConfigure (Auto Filter and EQ Eight at 768 kHz, including EQ high quality).

## Plug-ins and recovery · core-3 · 31 December 2026

CLAIMED SC-1200, core-3, 2026-12-31 · Extreme latency. Plan 145 lines.
CLAIMED SC-1400, core-3, 2026-12-31 · Project leases. Plan 50 lines.
CLAIMED SC-1403, core-3, 2026-12-31 · MIDI journal tail. Plan 130 lines.
CLAIMED SC-1404, core-3, 2026-12-31 · Mixed recovery receipts. Plan 90 lines.
CLAIMED SC-1201, core-3, 2026-12-31 · Format change. Plan 85 lines.
CLAIMED SC-1203, core-3, 2026-12-31 · Retired parameters. Plan 70 lines.
CLAIMED SC-1405, core-3, 2026-12-31 · Decoded audio cache. Plan 80 lines.
CLAIMED SC-1406, core-3, 2026-12-31 · Warp cache. Plan 60 lines.
CLAIMED SC-1208, core-3, 2026-12-31 · Live cue timing. Plan 200 lines.
CLAIMED SC-1408, core-3, 2026-12-31 · Backup dates. Plan 35 lines.
CLAIMED SC-1409, core-3, 2026-12-31 · Scan dates. Plan 45 lines.
CLAIMED SC-1410, core-3, 2026-12-31 · Session recovery dates. Plan 40 lines.
CLAIMED SC-1401, core-3, 2026-12-31 · Crash holdoff (Windows). Plan 290 lines.
CLAIMED SC-1402, core-3, 2026-12-31 · Startup marker (Windows). Plan 25 lines.
CLAIMED SC-1202, core-3, 2026-12-31 · Parameter values (Windows). Plan 295 lines.
CLAIMED SC-1204, core-3, 2026-12-31 · Preset writes (Windows). Plan 75 lines.
CLAIMED SC-1205, core-3, 2026-12-31 · CLAP note release (Windows). Plan 290 lines.
CLAIMED SC-1206, core-3, 2026-12-31 · VST3 note release (Windows). Plan 190 lines.
CLAIMED SC-1207, core-3, 2026-12-31 · VST3 output parameters (Windows). Plan 55 lines.
CLAIMED SC-1407, core-3, 2026-12-31 · Backup rotation (Windows). Plan 55 lines.

## Mapped song backup · checker · 31 December 2026

CLAIMED SC-1106, checker, 2026-12-31 · Verify media when writing a backup from a mapped song folder. Plan 20 source lines and 65 test lines.

## First plug-in window fits · l-builder-d · 31 December 2026

CLAIMED SC-428, l-builder-d, 2026-12-31 · F1 follow-up for the first opening on codex/plugin-window-fits. Keep the editor size, title bar and close button reachable when the usual offset would push the frame past the usable edges. The saved-place fix is already on main. Planned 5 source lines and 40 regression lines.

## Audio clips, warping and time edits · core-2 · 31 December 2026

CLAIMED SC-1240, core-2, 31 December 2026. codex/warp-day clip_playback, planned +320/-5 plus register.
CLAIMED SC-1242, core-2, 31 December 2026. codex/warp-day material_commands, planned +82/-5 plus register.
CLAIMED SC-1360, core-2, 31 December 2026. codex/warp-day time_edit, planned +89/-15 plus register.
CLAIMED SC-1245, core-2, 31 December 2026. codex/warp-day streaming_warp_playback, planned +192/-41 plus register.
CLAIMED SC-1243, core-2, 31 December 2026. codex/warp-day warp_playback, planned +66/-0 plus register.
CLAIMED SC-1244, core-2, 31 December 2026. codex/warp-day clip_edit, planned +85/-2 plus register.
CLAIMED SC-1363, core-2, 31 December 2026. codex/warp-day time_edit, planned +58/-4 plus register.
CLAIMED SC-1361, core-2, 31 December 2026. codex/warp-day time_edit, planned +51/-2 plus register.
CLAIMED SC-1247, core-2, 31 December 2026. codex/warp-day material_commands, planned +176/-6 plus register.
CLAIMED SC-1246, core-2, 31 December 2026. codex/warp-day auto_fade_renders, planned +37/-2 plus register.
CLAIMED SC-1248, core-2, 31 December 2026. codex/warp-day auto_warp, planned +31/-1 plus register.
CLAIMED SC-1249, core-2, 31 December 2026. codex/warp-day warp_playback, planned +95/-13 plus register.
CLAIMED SC-1250, core-2, 31 December 2026. codex/warp-day streaming_warp_playback, planned +81/-3 plus register.
CLAIMED SC-1368, core-2, 31 December 2026. codex/warp-day time_edit, planned +43/-5 plus register.
CLAIMED SC-1252, core-2, 31 December 2026. codex/warp-day material_commands, planned +135/-7 plus register.
CLAIMED SC-1253, core-2, 31 December 2026. codex/warp-day clip_playback, planned +216/-16 plus register.
CLAIMED SC-1254, core-2, 31 December 2026. codex/warp-day warp, planned +49/-2 plus register.
CLAIMED SC-1369, core-2, 31 December 2026. codex/warp-day ui_seams, planned +36/-6 plus register.
CLAIMED SC-1372, core-2, 31 December 2026. codex/warp-day ui_seams, planned +22/-3 plus register.
CLAIMED SC-1241, core-2, 31 December 2026. codex/warp-day-window clip_properties, planned +141/-13 plus register.
CLAIMED SC-1362, core-2, 31 December 2026. codex/warp-day-window engine,time_edit,ui_shell, planned +62/-12 plus register.
CLAIMED SC-1364, core-2, 31 December 2026. codex/warp-day-window time_edit, planned +213/-5 plus register.
CLAIMED SC-1365, core-2, 31 December 2026. codex/warp-day-window ui_shell, planned +83/-2 plus register.
CLAIMED SC-1366, core-2, 31 December 2026. codex/warp-day-window ui_shell, planned +14/-6 plus register.
CLAIMED SC-1367, core-2, 31 December 2026. codex/warp-day-window ui_shell, planned +84/-12 plus register.
CLAIMED SC-1251, core-2, 31 December 2026. codex/warp-day-window ui_shell, planned +47/-3 plus register.
CLAIMED SC-1370, core-2, 31 December 2026. codex/warp-day-window ui_shell, planned +20/-4 plus register.
CLAIMED SC-1371, core-2, 31 December 2026. codex/warp-day-window ui_shell, planned +47/-1 plus register.

## Automation · repairs · 2026-12-31

Lines added, source/tests, planned → final. Each row includes its register entry separately.

SC-820 · 10/15 → 10/41 · functions and cleanCompressor. Expanded and folded activators switch the playing state and leave the function in place.
SC-821 · 20/46 → 20/46 · arrangementAutomation. Release retains the pass after Loop switches off or the tempo folds the playhead.
SC-822 · 399/102 → 407/133 · tempoRampTimeEdits. Insert, duplicate, delete, paste and Undo, both Bézier directions, mismatched joins, final surviving ticks and linear clip shifts.
SC-823 · 18/64 → 22/63 · timelines. Linear and Bézier tempo ramps, callback allocations and a late first tempo row.
SC-824 · 69/35 → 73/50 · relativeScalarOrigins and mixerDragHeard. Pan, volume, selection offsets and a silent automated peer.
SC-825 · 244/206 → 246/225 · automationPreview, recordedAutomationHoldsWhileStationary and mixerDragLive. Saved-value crossings, cancel, release, recorded peers, Send, Pan and quiet volume at −64.3 dB.
SC-826 · 75/70 → 74/86 · soloRules, mixerAutomationReset and focusWorkspace. Held mute steps, toggle from playback, Return to Default and Focus.
SC-827 · 51/157 → 32/157 · midiLearnModes. Track mute, pan, Pickup and two consecutive device switch messages in one frame.
SC-828 · 5/50 → 5/50 · testDeviceActivator. Parked audio and parameter chase behind 256 samples of latency.
SC-829 · 4/4 → 4/12 · timeClipboardGuards. Paste Time and Undo retain lane height and visibility. Rebinding still fails.

Test-only 23caa85c1 reproduced all ten on #1021. Focused 29ce19e60 passed four core and two UI suites, 678 document and shell checks plus the Mix View suite. The pause ended before testing. Inspected the expanded and folded device switches, mixer overrides, track switches, Stack and Focus in software-rendered pictures. Product sources match the delivery branch. The two local picture helpers stay out. Both focused shell runs logged the intentional assertion probe and the same pair of 32-byte CRT blocks on exit.

Windows full run on 822c7cce2 PASS. Six validators, 394 core passes and one optional adi_loudness_ffmpeg_tests skip, four UI, four export and four plug-in passes. All 27 GUI targets passed including the six extras. The short branch name failed checkout before the run, so the full check used the exact pushed commit ID.

For win: codex/automation-day at 822c7cce2 is ready on #1021. Overlaps with codex/recording-faults in AutomationPass::advance, codex/escape-cancels-2 in mixer and MIDI dispatch, codex/note-editor-day SC-840 in the controller clock and codex/mixer-day at the mixerDragLive test insertion. Nearby codex/session-rescue-2 adds close after the helper namespace. Windows gate, keep the rate-bearing spans and points with SC-821 wrap logic, the cancel guards around commitVolume and commitPan, and the accepted-only override in MIDI mapping with a fresh snapshot for mute. Keep one controller clock with the finite checks and both test sets. Exercise curved joins, grouped saved-value release, folded native switches and immediate MIDI toggles. Physical controls and live hardware remain unverified.

## Settings, shortcuts and controllers · repairs · 2026-12-31

Planned source/test additions for codex/settings-day on #1021. Check all affected GUI cases at 100 and 150 percent. The last item covers three controls from the broader partial SC-08.

CLAIMED SC-1020, repairs, 2026-12-31 · MIDI input ring overflow, 17/34.
CLAIMED SC-1021, repairs, 2026-12-31 · MIDI takeover disengagement and settings, 18/22.
CLAIMED SC-1022, repairs, 2026-12-31 · Relative encoder steps and Learn history, 22/14.
CLAIMED SC-1023, repairs, 2026-12-31 · Stable controller identity and older mappings, 38/42.
CLAIMED SC-1024, repairs, 2026-12-31 · Concurrent settings merges and retries, 153/78.
CLAIMED SC-1025, repairs, 2026-12-31 · Audio defaults and driver selection with the engine off, including Linux, 80/120.
CLAIMED SC-1026, repairs, 2026-12-31 · Remapped Note Editor actions and menus, 88/48.
CLAIMED SC-1027, repairs, 2026-12-31 · Computer MIDI Keyboard layouts and shortcuts, 25/75.
CLAIMED SC-1028, repairs, 2026-12-31 · Remapped Sample Editor, Arrangement and track header shortcuts, 27/89.
CLAIMED SC-1029, repairs, 2026-12-31 · Editable settings with active readers, part of SC-08, 3/22.

## Session View and comping · core-1 · 31 December 2026

CLAIMED SC-1300, core-1, 31 December 2026. Plan 85 lines on codex/session-day.
CLAIMED SC-1220, core-1, 31 December 2026. Plan 85 lines on codex/session-day.
CLAIMED SC-1221, core-1, 31 December 2026. Plan 135 lines on codex/session-day.
CLAIMED SC-1304, core-1, 31 December 2026. Plan 130 lines on codex/session-day.
CLAIMED SC-1231, core-1, 31 December 2026. Plan 130 lines on codex/session-day.
CLAIMED SC-1222, core-1, 31 December 2026. Plan 75 lines on codex/session-day.
CLAIMED SC-1223, core-1, 31 December 2026. Plan 60 lines on codex/session-day.
CLAIMED SC-1225, core-1, 31 December 2026. Plan 95 lines on codex/session-day.
CLAIMED SC-1226, core-1, 31 December 2026. Plan 160 lines on codex/session-day.
CLAIMED SC-1224, core-1, 31 December 2026. Plan 30 lines on codex/session-day.
CLAIMED SC-1227, core-1, 31 December 2026. Plan 50 lines on codex/session-day.
CLAIMED SC-1303, core-1, 31 December 2026. Plan 100 lines on codex/session-day-window.
CLAIMED SC-1301, core-1, 31 December 2026. Plan 115 lines on codex/session-day-window.
CLAIMED SC-1302, core-1, 31 December 2026. Plan 95 lines on codex/session-day-window.
CLAIMED SC-1305, core-1, 31 December 2026. Plan 95 lines on codex/session-day-window.
CLAIMED SC-1306, core-1, 31 December 2026. Plan 205 lines on codex/session-day-window.
CLAIMED SC-1307, core-1, 31 December 2026. Plan 110 lines on codex/session-day-window.

- SC-1300 6de81f254 · planned 85 lines, final +90/-4 · loopArchivesPreviousTake passed.
- SC-1220 6a7a5af75 · planned 85 lines, final +80/-2 · verifyHybridTrackGainSplit passed.
- SC-1221 89dbc587f · planned 135 lines, final +134/-16 · monitorAutoAndRecordingWithSession passed.
- SC-1304 6aee439ef · planned 130 lines, final +119/-10 · consolidateCompedMidi passed.
- SC-1231 554961c25 · planned 130 lines, final +135/-3 · saveAsDuringPendingSceneClockKeepsLaunchAudits and testSaveAsUpgradeActivatesSessionLaunch passed.
- SC-1222 c658aa276 · planned 75 lines, final +75/-2 · mappedAndClipOwnedLaneDeletion passed.
- SC-1223 c1a4d873c · planned 60 lines, final +59/-3 · slotsStayInTheirSong passed.
- SC-1225 0da403253 · planned 95 lines, final +76/-2 · legatoPreservesPhaseWhenStartInsideLoop passed.
- SC-1226 b42ca77f4 · planned 160 lines, final +157/-8 · backToArrangementPreparedScenes passed.
- SC-1224 08daaa229 · planned 30 lines, final +27/-1 · linkedFollowPastClipLength passed.
- SC-1227 489501a8e · planned 50 lines, final +47/-3 · sameSampleNoteRelease passed.
- SC-1303 997887cc5 · planned 100 lines, final +93/-4 · recordClearsTakeAudition (Windows pending).
- SC-1301 33123bcb2 · planned 115 lines, final +109/-1 · arrangementTakeLanes (Windows pending).
- SC-1302 15fc1d2f9 · planned 95 lines, final +88/-3 · mixStackViewReopen (Windows pending).
- SC-1305 94fb992ad · planned 95 lines, final +89/-1 · fadeEditorCrossfades (Windows pending).
- SC-1306 c83a3aa4f · planned 205 lines, final +207/-1 · midiTakePreview (Windows pending).
- SC-1307 9169e867d · planned 110 lines, final +98/-10 · arrangementAudioCompGestures and takeLanePlayback (Windows pending).

For win: codex/session-day at 489501a8e is ready. Linux Debug with warnings as errors ran 447 tests in 3089.02 s. 445 passed, one optional loudness check skipped and adi_gesture_playback_tests failed 1 of 779 checks on looped MIDI onsets while a drag was held with another track frozen. That suite passed alone three times on the same build in 17.34, 17.22 and 17.45 s. Cause unconfirmed. All 17 targeted test groups passed in the full run. codex/session-day-window at 9169e867d adds six unbuilt Windows changes on that core head. Please give it to a Windows session for the app and GUI checks, including adi_ui_shell_tests --mixview-only.

## Sound cards and MIDI devices · Codex Pro recorder · 31 December 2026
J138 planned +1150 / -110 together. Per-row plans below count the incoming patches before the register. Final counts include the row and tests in each commit.
SC-860 · testUnsupportedFormatSilencesAndPreservesState and unusableFormatSaid · planned +153 / -9, final +197 / -15. Silence until a valid prepare, preserve the clock and finish stopped takes.
SC-861 · deviceOutputGrantPublication · planned +27 / -5, final +36 / -4. Restore selected outputs after a driver restart.
SC-862 · adi_ui_shell_tests MIDI port table · planned +17 / -7, final +33 / -7. Enable input Remote and retain output and Sync restrictions.
SC-863 · replugRestoresSavedFormatAndChannels · planned +101 / -9, final +119 / -9. Restore a returned input or output even when no device is open.
SC-864 · combinedDriverPreservesInputsAndConfig · planned +83 / -4, final +115 / -12. Keep combined inputs, labels and permission through setup edits.
SC-865 · detachedTransportStopsPlayback · planned +64 / -1, final +77 / -1. Stop at detachment and discard queued playback before reconnect.
SC-866 · failedOrNoOpAudioEditDoesNotArmUserChoice · planned +68 / -22, final +77 / -24. Only a matching successful change can count as a user choice.
SC-867 · rateChangePreservesContinueAndSelection · planned +79 / -4, final +98 / -5. Preserve Continue and Play Selection time, including last-sample rounding.
SC-868 · midiPortsCore and the shell port host · planned +57 / -5, final +78 / -7. A reused identifier no longer transfers MIDI roles to a different name.
SC-869 · midiPortsReconcileDisplaced · planned +56 / -2, final +47 / -2. Retain displaced settings when a port moves or a new input takes its place.
SC-870 · savedRateNegotiationAndInputFormatGuard · planned +117 / -4, final +118 / -35. Check actual grants and restore playback after an unsupported recording grant.
SC-871 · noAudioDeviceGuardsAndOutputNoDevice · planned +171 / -9, final +250 / -21. Honour No Device across launch and return, guard playback and preview, and check both input-only paths.
Net +1233 / -130 against 1d85573d6 across 21 files. Source +479 / -120, tests +737 / -10, register +17. No song format change. Simulated devices only. Reviewed the rendered controls and messages, shortened the format warning to fit and rechecked it.
Tests before repairs failed on 6b5e98670 (8 session and 2 document), 5b8bd90a9 (14 shell), 8b20e469a (9 document and 2 shell) and c4bf1804a (7 window state and 18 shell). The pause interrupted both suites on 8b20e469a after 16944 s. Running them again on that commit reproduced the expected failures, including the new SC-378 assertion for SC-866. Each group passed after repair.
6371828f5 passed before landing 39. Merged 1d85573d6 and moved the seven new registrations into the devices, transport and settings groups. On ec1657714 with warnings as errors the full run passed all six validators, 444 core entries (optional FFmpeg skipped), all 18 window, four export and four plug-in tests with zero failures. All 27 GUI targets and the additional SC-506 native export passed.
For win: codex/sound-cards at ec1657714 is ready. Windows gate should check restart and output routing, device return with and without fallback, Engine Off and Settings reconnect, rejected grants, Continue and sample preview. codex/recording-faults SC-737 in codex/landing-40-core and codex/plugins-day overlaps SC-860 in audio_recording.cpp/.hpp and session.cpp. Keep one stop acknowledgement on both early exits and dropout (use observeStopped throughout if retaining SC-737), preserve formatPlayable_ through ordinary edits, and run both rows. Keep both register additions. The separate codex/mixer-day shell and register overlap is already joined in landing-40-core. For a person with hardware later, check USB or ASIO restart and unplug/return, headset mic rollback to 48 kHz and two MIDI devices trading identifiers with Remote enabled.

## Interrupted take recovery · Codex Pro recorder · 31 December 2026
CLAIMED SC-735, recorder, 2026-12-31 · Restore MIDI and mixed recordings on instrument tracks and reject frozen targets and group members before staging. Plan +120 / -10 with tests.
CLAIMED SC-743, recorder, 2026-12-31 · Preserve first Save on startup recovery of an Untitled song without reclassifying a named song. Plan +105 / -10 with tests.

## Mapped song backup · checker · 31 December 2026 · result

SC-1106 · backupWithProjectAudio · planned 20 source and 65 test lines, final +8/-1 source, +41/-2 tests, one register row. The mapped run failed three times before bba7fdbe7 and passed three times there and three more on 3df119471. --mapped-backup-only uses a Windows network drive for TEMP and TMP. The normal local fixture passes as well. Windows Debug with warnings as errors passed six validators, 443 core tests and one optional loudness skip, all 18 window registrations, all 24 extra GUI targets, four exports and four plug-in suites.

For win: codex/mapped-backup at 3df119471 is ready

## Plug-ins and recovery · core-3 · 31 December 2026

- SC-1200 · cc708c3f6 · testExtremePluginLatencyDoesNotOverflowOrCrash and testExtremeSidechainLatency · planned +145 · final +131/-23
- SC-1400 · 302bf67a8 · leasesDoNotLiveInTmp and recycledInodes · planned +50 · final +52/-3
- SC-1403 · e7b45fd8a · midiCrashRecovery · planned +130 · final +78/-1
- SC-1404 · c2e4aabcf · mixedMidiOnlyRecoveryReceipt and mixedAudioAndMidiLoopUndo · planned +90 · final +95/-8
- SC-1201 · ae80a2ab7 · pendingInputAcrossFormatChange · planned +85 · final +77/-8
- SC-1203 · bc11b11bb · newerPluginVersionDroppedParameter · planned +70 · final +76/-5
- SC-1405 · 0db117bf9 · deletedCacheFileRedecodesOnReopen · planned +80 · final +51/-3
- SC-1406 · f27fd89ea · restoredMtimeKeepsDistinctWarpResults · planned +60 · final +22/-1
- SC-1208 · eccd19c35 · dynamicRebuildAndRetapSyncCueTapsAndProblems · planned +200 · final +185/-38
- SC-1408 · ae55263a7 · backupsSucceedOnPreEpochClock · planned +35 · final +40/-1
- SC-1409 · 40cea018e · preEpochClockDoesNotQuarantinePlugins · planned +45 · final +45/-16
- SC-1410 · 3fd3a3bc5 · recoverAfterProcessExit · planned +40 · final +30/-2

For win: codex/plugins-day at 3fd3a3bc5 is ready. Includes main 1d85573d6. Linux Debug with warnings as errors. 446 of 447 passed in 3540.93 seconds, zero failures. The optional loudness comparison skipped because the external program was unavailable. Second compiler syntax and warnings passed for 22 changed units.

### Windows handoff

- SC-1401 · 72848cc21 · heldOffAfterACrash · planned +290 · final +297/-56 · awaits Windows
- SC-1402 · 0246c2f4d · interruptedStartup · planned +25 · final +24/-2 · awaits Windows
- SC-1202 · 4c06ed443 · testOutOfRangeParameterValuesAreSanitized and outOfRangeParameterValuesAreSanitized · planned +295 · final +297/-29 · awaits Windows
- SC-1204 · b1578468d · testLoadPresetFileDiscardsPendingParams · planned +75 · final +68/-0 · awaits Windows
- SC-1205 · 44a98a97f · testWildcardClapNoteOffAndChoke · planned +290 · final +303/-5 · awaits Windows
- SC-1206 · 55de187dd · contract with adiFixtureTransposeWildcardOff · planned +190 · final +140/-4 · awaits Windows
- SC-1207 · 643461eac · outputParameterChangesFollowController · planned +55 · final +54/-0 · awaits Windows
- SC-1407 · 8c9986e8b · backupsRotateOnVolumesWithoutFlush · planned +55 · final +64/-5 · awaits Windows

For win: codex/plugins-day-window at 8c9986e8b is local on 3fd3a3bc5, unbuilt and unpushed. Please give the eight open rows to the Windows session for the app, hosted plug-ins and the full GUI set.

## Undo, text and keyboards · core-3 · 31 December 2026

CLAIMED SC-1260, core-3, 31 December 2026
CLAIMED SC-1261, core-3, 31 December 2026
CLAIMED SC-1381, core-3, 31 December 2026
CLAIMED SC-1262, core-3, 31 December 2026
CLAIMED SC-1264, core-3, 31 December 2026
CLAIMED SC-1263, core-3, 31 December 2026
CLAIMED SC-1380, core-3, 31 December 2026
CLAIMED SC-1382, core-3, 31 December 2026
CLAIMED SC-1383, core-3, 31 December 2026
CLAIMED SC-1384, core-3, 31 December 2026
CLAIMED SC-1385, core-3, 31 December 2026
CLAIMED SC-1265, core-3, 31 December 2026
CLAIMED SC-1267, core-3, 31 December 2026
CLAIMED SC-1266, core-3, 31 December 2026
CLAIMED SC-1268, core-3, 31 December 2026
CLAIMED SC-1386, core-3, 31 December 2026
CLAIMED SC-1387, core-3, 31 December 2026
CLAIMED SC-1269, core-3, 31 December 2026
CLAIMED SC-1388, core-3, 31 December 2026

## Sample Editor, Mixer and Control Bar · Codex Pro inspector · 2026-12-31

SC-764 · clipWarpSwitchWithOnsets in --beat-origin-only. Reflect ticks after mapping source frames. Paint, click, drag, insert and undo on an asymmetric reversed map, including Escape after merging landing 39. Plan 35 source and 70 test lines, final +20/−11 source and +82 tests. Sample Editor part of SC-731 only. Extract Groove remains separate.
SC-766 · mixerMonitorControls in --mixer-monitor-only. The Track Options button and In/Auto menu set selected recording tracks in one Undo, including mixed values. An unselected click acts alone. Plan 20 source and 55 test lines, final +13 source and +59 tests.
SC-768 · controlBarFeedback in --cpu-meter-only. Average above Current, each independently switchable. One percentage follows the newly enabled level or the remaining level. Off clears both. Plan 60 source and 55 test lines, final +53/−21 source and +60 tests.

For win: codex/selected-latency-reverse-cpu at a7148b4be is ready against 1d85573d6. Tests alone on fe1ea370b failed 6/224, 4/29 and 6/63 respectively. All three passed on 2c67c8dbe and after merging main, 323/323, 29/29 and 63/63 on the final head. Inspected seven pictures. Check the reversed drag cancellation where landing 39 touched the same line. The focused runs show the assertion probe and two 32-byte debug allocations. No song format or sound changes.

Windows with warnings as errors, final head. Six validators, all 18 window cases, 24 other GUI targets, four export and four plug-in checks passed. Core 441 passed, optional FFmpeg loudness skipped, two failures in the shared run. The device-loss take check in adi_ui_document_tests_record (361.19 s) passed three times alone (86.55, 59.11, 54.01 s). The 140 BPM launch in adi_session_warp_integration_tests_tempo (37.41 s) passed three times alone (38.28, 42.24, 48.95 s). Both passed on main 1d85573d6 as well (122.38 and 83.18 s). The earlier full run on 2c67c8dbe before landing 39 had the same take check fail in adi_ui_document_tests (1072.02 s), then three passes alone (969.45, 793.18, 782.22 s). No isolated failure. Keep both checks under observation in the landing run. No GCC or Clang run here.

## Sample Editor keys · Codex Pro inspector · 2026-12-31

CLAIMED SC-770, inspector, 2026-12-31 · Live 12 §§9.2.3 and 41.11. Check Z and the fit keys in the Sample Editor, marker navigation and movement, and Delete for a time selection without touching the clip or its fixed anchors. Plan 110 source and 95 test lines. Check interaction with pending SC-764.

## First plug-in window placement · l-builder-d · 31 December 2026

SC-428 · `firstPluginFits` in `pluginWindows`. Planned 5 source and 40 test lines. Final source +25/-9 and tests +33. The first frame now fits on the chosen display at its own size. If it exceeds the work area the title bar and Close button stay reachable. Saved positions are unchanged.

The focused run failed 16 checks before the fix and passed all 13,387 after it. On main through #1022, the full run with warnings as errors passed all six validators, the core run (444 listed, one optional skip), all nine shell parts, six of seven document parts, seams, window state, four export probes and four plug-in checks. The render part stalled preparing Freeze in SC-700 for 30 seconds, then passed three complete runs alone on the same commit. All 27 GUI targets are covered, including the 24 additional targets. Native Windows export passed too. The earlier pre-merge progressive decode failure passed three times alone and in the merged run.

Both formats of both frozen editor builds passed all 40 off-screen placements with simulated work areas at 100, 125, 150, 175 and 200 percent on one and two screens. At 150 percent the measured 1268 by 654 frame starts 12 across and 18 down within 1280 by 672 logical pixels. Oversized frames at 175 and 200 percent keep their size and reachable controls.

For win: codex/plugin-window-fits at 1062ba85f0e234867aba1e9d50686579354ae7f4 is ready

## Looped Warp display · l-builder-d · 31 December 2026

CLAIMED SC-728, l-builder-d, 2026-12-31 · codex/warp-loop-display. Match the waveform, loop seams and Sample Editor to musical repeats after tempo changes. Keep physical loops on their existing clock. Planned 35 source lines and 55 test lines.

## Racks and routing · core-1 · 31 December 2026

CLAIMED SC-1320, core-1, 31 December 2026. Plan 95 lines on codex/racks-day.
CLAIMED SC-1321, core-1, 31 December 2026. Plan 170 lines on codex/racks-day.
CLAIMED SC-1322, core-1, 31 December 2026. Plan 45 lines on codex/racks-day.
CLAIMED SC-1342, core-1, 31 December 2026. Plan 145 lines on codex/racks-day.
CLAIMED SC-1343, core-1, 31 December 2026. Plan 30 lines on codex/racks-day.
CLAIMED SC-1324, core-1, 31 December 2026. Plan 60 lines on codex/racks-day.
CLAIMED SC-1325, core-1, 31 December 2026. Plan 65 lines on codex/racks-day.
CLAIMED SC-1344, core-1, 31 December 2026. Plan 130 lines on codex/racks-day.
CLAIMED SC-1340, core-1, 31 December 2026. Plan 150 lines on codex/racks-day-window.
CLAIMED SC-1341, core-1, 31 December 2026. Plan 195 lines on codex/racks-day-window.
CLAIMED SC-1323, core-1, 31 December 2026. Plan 135 lines on codex/racks-day-window.
CLAIMED SC-1326, core-1, 31 December 2026. Plan 110 lines on codex/racks-day-window.

- SC-1320 47d7c9282 · planned 95 lines, final +78/-9 · rackTracks passed.
- SC-1321 4a91d93dc · planned 170 lines, final +151/-16 · mixFunctionPresetsAndTrackDefaults passed.
- SC-1322 0cc5d5828 · planned 45 lines, final +52/-2 · deviceRangeEdits passed.
- SC-1342 2a185af8f · planned 145 lines, final +127/-5 · pasteDropsCrossGroupReturnSend passed.
- SC-1343 605b50369 · planned 30 lines, final +19/-3 · liveInputMonitoring passed.
- SC-1324 56c650a52 · planned 60 lines, final +55/-5 · rackAndInstrumentOrdering passed.
- SC-1325 09215c849 · planned 65 lines, final +49/-0 · moveDeviceRange passed.
- SC-1344 7f4b6f1a4, 22eb66aeb · planned 130 lines, final +178/-18 · deletedCueAndReferenceTracks, deletedReferenceRole and checkTrackHandler passed.
- SC-1340 07e0c50b2 · planned 150 lines, final +139/-5 · groupBounceFollowsAudioRouting and trackRenderMenu passed.
- SC-1341 24034188c · planned 195 lines, final +205/-10 · singleOutputCue and missingCueOutputStatus passed.
- SC-1323 4ca7ae85c · planned 135 lines, final +127/-14 · mixFunctionInsideRack passed.
- SC-1326 40cb0f44c · planned 110 lines, final +104/-2 · stackRackAvailabilityAndControls passed.

For win: codex/racks-day at a7af2722d and codex/racks-day-window at 40cb0f44c are ready. The window branch includes the core head and main ab05b07d4. Full Linux on 700a1eac5 had 445 passes, one optional skip and one failure in Undo sequences. SC-1344 follow-up passed 8/8 and three isolated Undo sequence runs. Mac 47/47 on the window head including all 27 GUI targets. Whole Windows run PASS on the same commit, validators 6/0, core 444/0 with one optional skip, UI 18/0, export 4/0 and plug-in 4/0. Manual hardware and interaction checks remain.

## Looped Warp display checks · l-builder-d · 31 December 2026

SC-728 · `waveformLoopRepeats` and `sampleEditorMouse`. Planned 35 source and 55 test lines. Final source +32/-12 and tests +44/-9. The waveform, loop notches, volume and fade preview ranges, selection and Follow playhead now use musical repeats for streaming Warp. Physical loops and reversed Complex renders keep their elapsed time. The display uses the mode, direction and formant setting in the snapshot. It cannot see a fallback to prepared audio decided at runtime.

Eight document checks and three Arrangement checks failed first. All 260 document and 1,706 Arrangement checks then passed. Full run through #1022 with warnings as errors, six validators, 18 window suites, four export and four plug-in probes passed. All 27 GUI targets and native export passed. Of 444 core tests, progressive decode failed its WAV loop comparison and passed three whole reruns alone on the same commit (19.97, 20.66 and 21.07 s). The optional loudness check was skipped. No changes to playback.

For win: codex/warp-loop-display at 223cee8e1f404f6639841c299b1532101ee50631 is ready

## Sample Editor keyboard actions · Codex Pro inspector · 2026-12-31

SC-770 · clipWarpSwitchWithOnsets, --beat-origin-only. Ctrl/Cmd with Left or Right selects an interior Warp marker, plain arrows move one grid step or one screen pixel with snapping off. Delete and Backspace remove markers in the selected time in one Undo without deleting the clip. Z fits the selection, X restores the view, W fits the source and H scales the displayed waveform using cached peaks across all channels without changing gain. Plan 110 source and 95 test lines, final +112/−7 source and +96/−2 tests. No format or playback change.

For win: codex/sc770-sample-keys at 6e0e0c35c is ready against 1d85573d6. The test alone on 08e9b1c8c failed 8/321 checks. Fixed one shadow warning before push. All 326 focused checks passed and I inspected the pictures before and after fitting. At landing check with SC-764 on codex/selected-latency-reverse-cpu, especially the arrow direction and deletion on reversed material. No text conflict in a trial merge calculation.

Windows with warnings as errors passed six validators, 18 window checks, the other 24 GUI targets, four export and four plug-in checks. Core 441 passed, optional FFmpeg loudness skipped. In the shared run adi_pitch_playback_tests failed on prime clip (60.69 s) and adi_render_queue_tests failed the SC-414 comparison (167.29 s). Both passed three consecutive runs alone on the same commit, 10.99, 9.06 and 10.10 s for pitch, 58.28, 37.58 and 181.56 s for the queue. The focused run printed the harness assertion probe and two 32-byte debug allocations. GCC and Clang not run here.

## Grooves sidebar · l-builder-d · 31 December 2026

CLAIMED SC-762, l-builder-d, 2026-12-31 · codex/grooves-sidebar. Keep User Library visible after the first and later library snapshots. Make Grooves behave like the other built-in category labels in Edit Mode, including rename and hide. Planned 15 source and 40 test lines.

## Arrangement automation editing · Codex Pro inspector · 2026-12-31

CLAIMED SC-772, inspector, 2026-12-31 · Check each part separately in the existing editing paths. Ctrl+Delete, Draw Mode modifiers, neighbor snapping, clicks and drags on segments, stretching earlier points and editing several values. Live 12 §§25.5 and 41.7, SC-551 and SC-552. Plan 165 source and 190 test lines.

## Interrupted take recovery · Codex Pro recorder · 31 December 2026
SC-735 · recoverInterruptedLoop and midiCrashRecovery · planned +120 / -10, final +66 / -19. Tests on 3f148b87d rejected valid instrument takes and staged frozen targets (2 core and 13 document failures including downstream checks). Both suites passed at 2a7e6e4a2. Validate all audio and MIDI destinations in one read before staging. MIDI and mixed instrument recordings recover in one Undo.
SC-743 · midiCrashRecovery and the File command checks · planned +105 / -10, final +113 / -40. At ecbbfaf45 both unnamed crash cases lost first Save, while a named Untitled kept Take Snapshot. Only an unnamed take uses version 2 of the temporary launch registration. Opening requires matching path, project UUID and native file identity. Legacy and named registrations remain version 1 with no first Save assumption. No changes to song or take plan formats.
Reviewed both File menus. The first local picture helper activated a different window. With the capture on the menu owner all four focused window groups passed on 5a1a2fd9b. Picture helpers excluded from the branch.
Full run on 0bdadb8fe over main 1d85573d6 with warnings as errors reported two failures among 444 core entries, optional FFmpeg skipped. adi_recording_commands_tests hit exit 38 awaiting the live write (211.18 s suite), then passed alone in 30.67, 28.33 and 22.88 s. adi_clip_playback_tests_edits failed the reverse Warp volume knot check (281.94 s suite), then passed alone in 20.43, 19.87 and 20.40 s. All reruns on that exact commit. Six validators, all 18 window, four export and four plug-in tests passed first time. All 27 GUI targets and SC-506 native Save passed.
For win: codex/take-recovery at 0bdadb8fe is ready. codex/landing-40-core and codex/plugins-day overlap in test_ui_document.cpp. Keep new-mixed and the unnamed file identity with the live and quantized loop modes, all five new runCase calls plus midi-loop-quantized and the recordingBoundaries function. Recheck the two core suites and document takes.

## Unstretched audio and reversed grooves · Codex Pro recorder · 31 December 2026
CLAIMED SC-777, recorder, 2026-12-31 · Test sample cancellation for unstretched Beats, Tones, Texture and Re-Pitch at source tempo, plus changes away and back and genuinely stretched controls. Plan +240 / -15.
CLAIMED SC-755, recorder, 2026-12-31 · Place swing in playback order on reversed audio for audition and Commit Groove. Check sparse and interior markers, persistence and Undo. Plan +135 / -10. Coordinate at landing with the Groove Amount work in warp_commands.

## Landing 41 review and join · core-2 · 31 December 2026

CLAIMED SC-1580, core-2, 31 December 2026. codex/instruments-day-review Split compressor test stack. live_compressor, planned +5/-0 plus register.
CLAIMED SC-1581, core-2, 31 December 2026. codex/instruments-day-review Limit all-off to active members. builtin_devices, planned +32/-2 plus register.
CLAIMED SC-1582, core-2, 31 December 2026. codex/instruments-day-review Release stale zone voices and route zone size. builtin_devices, sampler, planned +58/-2 plus register.
CLAIMED SC-1583, core-2, 31 December 2026. codex/instruments-day-review Reset MIDI when preparing devices. builtin_devices, planned +10/-0 plus register.
CLAIMED SC-1584, core-2, 31 December 2026. codex/first-to-last Avoid preset test shadowing. ui_document, planned +2/-2 plus register.
CLAIMED SC-1585, core-2, 31 December 2026. codex/first-to-last Keep subframe loop ends playable. warp_actions, planned +78/-10 plus register.
CLAIMED SC-1586, core-2, 31 December 2026. codex/control-day-review Check routing cycles and handle synchronization failure. app_control, planned +100/-4 plus register.
CLAIMED SC-1587, core-2, 31 December 2026. codex/control-day-review Keep concurrent one-time choices separate. consent, planned +62/-13 plus register.
CLAIMED SC-1588, core-2, 31 December 2026. codex/control-day-review Protect marker instructions on deletion. changeset, planned +38/-0 plus register.
CLAIMED SC-1589, core-2, 31 December 2026. codex/control-day-review Cache proposals and resolutions consistently. control_mcp, planned +10/-1 plus register.
CLAIMED SC-1590, core-2, 31 December 2026. codex/control-day-review Honor agent tool deadlines. app_control, planned +31/-3 plus register.
CLAIMED SC-1591, core-2, 31 December 2026. codex/control-day-review Match the local listener address family. app_control, planned +13/-7 plus register.
SC-1580 5830ff595 adi_live_compressor_tests, planned +5/-0 plus register, final +6/-0 including register. Peak pair 657,344 bytes. Regular and 3 constrained passes, then normal settings passed twice.
SC-1581 0a86878c3 adi_builtin_devices_tests, planned +32/-2 plus register, final +37/-2 including register. 3/3 built-in device, OneShot and Sampler suites. Built-in repeat 956/956.
SC-1582 b38b8ce54 adi_builtin_devices_tests and adi_sampler_tests, planned +58/-2 plus register, final +83/-1 including register. 4/4 including MIDI capture. Isolated built-in 964/964 and Sampler 139/139, including unrelated Data Entry.
SC-1583 9efaf768b adi_builtin_devices_tests, planned +10/-0 plus register, final +20/-0 including register. 17/17 instrument branch suites on Linux and 969/969 built-in checks on repeat. Unchanged format preserves bend.
SC-1584 833ff5e6c adi_ui_document_tests, planned +2/-2 plus register, final +3/-2 including register. Compiled with the same scoped diagnostic enabled. Removed the temporary diagnostic for the suite run.
SC-1585 d05db286c adi_warp_actions_tests, planned +78/-10 plus register, final +86/-20 including register. 9/9 suites on Linux. Repeat 171/171 with playback, export eligibility and exact Undo and Redo.
SC-1586 33a83d258 adi_app_control_tests, planned +100/-4 plus register, final +131/-18 including register. 7/7 suites and app control repeat. A new compressor and sidechain are accepted together. A cycle fails in preview and apply with unchanged history and request count.
SC-1587 957921046 adi_consent_tests, planned +62/-13 plus register, final +74/-13 including register. 7/7 suites and consent 84/84 on repeat, including a third connection and standing choices.
SC-1588 bf8041cfd adi_changeset_tests, planned +38/-0 plus register, final +42/-0 including register. 7/7 suites and changeset 143/143 on repeat with the prohibited operation refused.
SC-1589 9d74ce469 adi_control_mcp_tests, planned +10/-1 plus register, final +15/-2 including register. 7/7 suites and MCP 294/294 on repeat. Valid retry returns the original queued request.
SC-1590 454f3c3b4 adi_app_control_tests, planned +31/-3 plus register, final +32/-8 including register. 7/7 suites and app control repeat. The request applies once within 15 seconds. The 500 ms abandonment check still passes.
SC-1591 889f24085 adi_app_control_tests, planned +13/-7 plus register, final +15/-7 including register. The focused Linux suite and two isolated repetitions passed.
Joined on main ab05b07d4. The whole runs on feb358c00 preceded the Windows test correction. Linux Debug, GCC 15.2 and warnings as errors passed 446 of 447 in 3,122.96 s. The optional external loudness comparison skipped. No failures. Mac Debug with warnings as errors passed 473 of 474 in 1,683.25 s, including all 38 UI cases. The optional external loudness comparison skipped. No failures. Windows feb358c00 failed on the drag guard connection, repeated three times in isolation. On b9d6ad83a the app control rerun passed on Linux in 30.00 s and Mac in 32.32 s. Full Windows passed with warnings as errors, six validators, 443 core passes and one optional loudness comparison skipped, 18 window, four export and four plug-in passes. No failures. Physical hardware and interactive checks remain manual. SC-1065 remains open.
For win: codex/instruments-day-review at c415758f4 is ready as part of codex/landing-41-core at b9d6ad83a.
For win: codex/first-to-last at 93c1e6214 is ready as part of codex/landing-41-core at b9d6ad83a.
For win: codex/control-day-review at 889f24085 is ready as part of codex/landing-41-core at b9d6ad83a.
For win: codex/landing-41-core at b9d6ad83a is ready.

## Browser categories · l-builder-d · 31 December 2026

CLAIMED SC-763, l-builder-d, 2026-12-31 · Same Browser work on codex/grooves-sidebar after SC-762. Show saved clips under Clips, put devices before files and include Grooves in All, keep effect presets out of Sounds and let the rename shortcut reach factory categories. Planned 75 source and 105 test lines.

## Warp and reversed grooves · Codex Pro recorder · 31 December 2026
SC-777 · unstretchedWarp and originalRateLaunch · planned +240 / -15, final +196 / -7. Nine failed null checks on 976894b02 for Tones, Texture and Re-Pitch, Beats already exact. All 17 focused tests passed on 1afc023f9, including both directions, a changed interior marker, tempo return and a second-lap change, trimmed stereo preparation and Legato. New render cache key, no song format change.
SC-755 · grooveAudio and reversedGroovePhase · planned +135 / -10, final +77 / -9. Four reverse audition and Commit checks failed on 976894b02. All five focused tests passed on a59f80e0f including asymmetric odd-length maps, zero amount and Undo and Redo after reopen.
Full Windows run on a59f80e0f over main 1d85573d6 with warnings as errors passed six validators, 444 core entries (optional FFmpeg skipped), 18 window, four export and four plug-in tests. All 27 GUI targets and native export SC-506 passed.
For win: codex/warp-identity-and-groove at a59f80e0f is ready. Overlap with codex/landing-40 (codex/groove-amount-playback) and codex/warp-day. Keep directWarp off when grooveLaps contains this clip. Use directFrames_ only with empty laps_ and no placement.groove, including source ranges and sourceFrameAt. In warp_commands pass reverse to all three applyGroove calls and sample Amount at start+tick since tick is now audible. Drop the second reflection there. Check reversed LaunchGroove grid orientation separately. Use nullptr,48000 for both new projectAudioGrooves test calls and keep the varying and reverse flags distinct in grooveAudio. Recheck a straight first lap followed by swing, reverse, Legato and Commit.

## Take recovery review · Codex Pro recorder · 31 December 2026
CLAIMED SC-1730, recorder, 2026-12-31 · Opening the same file via a folder alias retains first Save. Plan +18 / -2.
CLAIMED SC-1731, recorder, 2026-12-31 · First Save after recovery retires the verified unnamed source and copied media. Plan +65 / -6.
CLAIMED SC-1732, recorder, 2026-12-31 · Refuse reused MIDI destinations for audio before staging and at commit preparation. Plan +17 / -3.
CLAIMED SC-1733, recorder, 2026-12-31 · Preserve the unnamed song on close after recovery refusal. Plan +60 / -4.
CLAIMED SC-1734, recorder, 2026-12-31 · Deferred recovery respects later user snapshots. Plan +30 / -3.
CLAIMED SC-1735, recorder, 2026-12-31 · Reject impossible high halves in narrow file identities. Plan +25 / -2.
CLAIMED SC-1736, recorder, 2026-12-31 · Check the first Save lease after history reload and repair if reproduced. Plan +40 / -4.

## Arrangement automation editing · Codex Pro inspector · 2026-12-31

SC-772 · automationMode, automationBreakpointModifiers, automationBreakpointDrags, automationCurveGestures and automationShiftStretch. One click splits a curve without changing it. Shift-click selects the segment. Dragging moves time and value. A stroke can switch between steps and freehand, with Shift at 1/25. Neighbor snap works without the grid. Shift-stretch on the left moves earlier points. A selection can flatten fully and Edit Value moves selected points together. Ctrl+Delete clears the displayed envelope. Plan 165 source and 190 test lines, final +167/−75 source, +130/−8 tests and one changed shortcut line in each of three PC references.

For win: codex/sc772-automation-editing at c2791cd49 is ready against 1d85573d6. The tests alone on 5c6c44566 gave 12 failures. After repair on cc6430eb2 the three PC shortcut references failed. Each generated map matched after adding just the new Delete Automation chord. On the final commit all 207 focused checks passed. Inspected eight pictures including the split curve, drag preview and result, Shift-stretch and flattened selection.

Windows with warnings as errors passed six validators, the full core run (444 listed, optional FFmpeg skipped), all 18 window cases, 24 additional GUI targets, four export and four plug-in tests. The focused run printed the harness probe and two 32-byte debug allocations. Mac with warnings as errors passed 48 tests covering the window suites and automation on cc6430eb2. Only the three PC references changed after that run. GCC not run.

## Sample Editor and mixer review · Codex Pro inspector · 2026-12-31

CLAIMED SC-1720, SC-1721, SC-1722, SC-1723, SC-1724, SC-1725, SC-1726, SC-1727, SC-1728, SC-1729, inspector, 2026-12-31 · Review of SC-764, SC-766, SC-768 and SC-770. Keyboard priority, Arrangement buttons, reversed Warp commands, frozen selection, waveform readiness, selection notification, remapped commands, frozen controls, marker selection and CPU bars. Check the four blockers first and keep the other changes small. Plan 110 source and 210 test lines. Stack the two reviewed branches for one final run.

## Take recovery after review · Codex Pro recorder · 31 December 2026
Test-only 558c25d7b gave the same 11 expected failures on Windows and Mac (four recording, six takes, one history). On fb00bb937 the focused Windows recording and four window groups passed. Ten Mac tests passed on fb00bb937, then again on the merged 2158a706a including all document groups, shell roots, window state and recording commands.
SC-1730 · midiCrashRecovery · planned +18 / -2, final +10 / -2. Match the SQLite main path even through another spelling. Keep the native identity, move and project checks.
SC-1731 · midiCrashRecovery · planned +65 / -6, final +38 / -1. The suggested direct lease call is private. Store adopts the original file only after a verified recovery succeeds. Pure identity queries grant no rights. Reopen the named copy and verify all clips, recorded media and cleanup for both MIDI and mixed crashes.
SC-1732 · recoverInterruptedLoop · planned +17 / -3, final +15 / -3. Refuse a reused MIDI track for audio before staging and again at commit preparation.
SC-1733 · recoveredUnnamedStaysOnClose · planned +60 / -4, final +43 / -2. Closing after a missing recording and ephemeral Arm retains the song for a retry. Ordinary untouched new songs still allow discard.
SC-1734 · midiCrashRecovery · planned +30 / -3, final +25 / -8. A named snapshot after Not Now keeps Take Snapshot when recovery runs later.
SC-1735 · recoverAfterProcessExit · planned +25 / -2, final +25 / -0. Reject nonzero high half with POSIX and legacy 64-bit identities, retain the wide case.
SC-1736 · keptRedoReload · planned +40 / -4, final +22 / -2. Keep separate reader locks and transfer creation rights only from the same original file after history reload.
Full Windows runs fb00bb937 and 2158a706a (merged main ab05b07d4) each passed with warnings as errors, six validators, 444 core entries (optional FFmpeg skipped), 18 window, four export, four plug-in tests, all 27 GUI targets and SC-506 native Save. No changes to the song format, artwork or audio callback.
For win: codex/take-recovery at 2158a706a is ready. Resolved landing 40 with the close warning guard, live and quantized loops, all recovery cases and recordingBoundaries. keptRedoReload runs on separate projects for the deliberate reload refusal and the successful first Save. Check the named copy, retained offline source, document takes and large groups.

## Sample Editor and mixer review · Codex Pro inspector · 2026-12-31

Plan 110 source and 210 test lines. Final changes above the two reviewed branches +59/−34 source, +195/−4 tests and 15 register lines. No format or audio callback change.

- SC-1720 3f6a3b25f · clipWarpSwitchWithOnsets checks W and H notes before sample zoom and Shift+W width fit.
- SC-1721 35fb794af · clipViewDeleteKeepsClip presses both Arrangement fit buttons while the sample retains focus.
- SC-1722 c3dbb094c · reversedWarpCommands checks transient promotion, quantizing, Warp From Here and Warp Selection as Loop with Undo. Changed the proposed example from literal 960-based ticks to fractions of the actual beat.
- SC-1723 8597b0ea1 · mixerMonitorControls freezes a third selected track. The other two change in one step.
- SC-1724 12235fff8 · clipWarpSwitchWithOnsets waits for idle and checks both peaks and transients.
- SC-1725 21dd6b190 · clipViewDeleteKeepsClip reads Delete availability after range and keyboard selection. Added command status notifications for the native menu.
- SC-1726 542bd95ed · clipWarpSwitchWithOnsets rebinds Insert Silence and Quantize and checks the captured markers.
- SC-1727 4c515ed75 · mixerMonitorControls checks the disabled but still ticked latency controls on a frozen strip. A stale menu action is guarded too.
- SC-1728 8ec6eea1b · clipWarpSwitchWithOnsets compares the marker colours inside and outside the deletion range.
- SC-1729 ddfecdda2 · controlBarFeedback checks separation between Average and Current at close readings.

On the original pair the tests alone at f0c3f3e7d failed four Warp checks and four window checks. With the additional cases at 62ae2bf04 nine window checks failed in total. SC-1724 and SC-1725 were checked separately by inspecting the wait and notification paths before and after. Direct menu queries already gave correct results before repair. No native cached menu or slow worker failure was induced.

Windows on 8ec6eea1b passed the focused tests, all 24 additional GUI targets and the full run except adi_recording_commands_tests at 130.96 s, recording did not finish. It passed three times alone in 38.60, 49.10 and 32.97 s. Mac passed all 43. After merging main ab05b07d4, Windows with warnings as errors passed six validators, core (444 listed, optional FFmpeg skipped), 18 window tests, four export, four plug-in and all 24 other GUI targets. All 1,906 focused checks passed. Inspected ten pictures and checked the three updated mixer pictures after merging. Harness probe and two 32-byte debug allocations. Mac with warnings as errors again passed all 43 tests including Warp actions. GCC not run.

For win: codex/sc770-sample-keys at e3c5f8b19 is ready against ab05b07d4. This includes codex/selected-latency-reverse-cpu at ac233cb95. Take the combined head once. Both reviewed branches now include landing 40. At landing check a reversed selection with a moved beat origin, the menu after keyboard selection and a frozen strip beside editable strips.

## MIDI arrival timing and releasing latched notes · Codex Pro recorder · 31 December 2026
CLAIMED SC-761, recorder, 2026-12-31 · Preserve monitored arrival spacing in recorded takes after late delivery without moving live playback into the past. Plan +170 / -10.
CLAIMED SC-753, recorder, 2026-12-31 · Release latched Note Length voices on the Latch off edge. Check both triggers and subsequent notes. Plan +95 / -8. SC-1009 covers silent releases with Latch on, retain that case at landing.

## Browser category checks · l-builder-d · 31 December 2026

SC-762 · `grooveSidebar`. Planned 15 source and 40 test lines. Final source +10/-2 and tests +66. Grooves stays in Categories across library refreshes. Selection, rename, hide and reload retain the correct label and Place.

SC-763 · `browserRoster`, `grooveSidebar` and `browserLabelEditing`. Planned 75 source and 105 test lines. Final source +57/-18 and tests +67/-5. Clips searches saved clips. Sounds lists instrument presets and follows the plug-in scan. All keeps effect presets, lists devices before files and includes Grooves. The rename shortcut works on built-in categories.

Focused checks failed 5 of 1,486 and then passed 1,486 of 1,486 for SC-762. SC-763 failed 7 of 1,492 and then passed 1,495 of 1,495.

After merging #1023 the full Windows run passed with warnings as errors. Six validators, 444 core cases with zero failures and the optional loudness check skipped, 18 window suites, four exports and four plug-in checks. All 27 GUI targets and native export passed, covering 47 distinct GUI and export cases. The Mac built the application and all 27 GUI targets with warnings as errors and passed 44 of 44 tests.

On the earlier #1022 base the core recording takes suite stopped after 145.87 s without an assertion. It passed in the window run and three times alone in the same core build (58.55, 99.44 and 79.94 s). It passed on both systems at the new head.

For win: codex/grooves-sidebar at 569a5de56a8d7df6b006c6c1ac8be0665fc8ef07 is ready

## Warp loop review · l-builder-d · 31 December 2026

CLAIMED SC-1740, l-builder-d, 2026-12-31 · codex/warp-loop-display. Match the display clock to the streaming limits for Tones, Complex and Complex Pro and reject unknown modes. Planned 40 source and 35 test lines.

CLAIMED SC-1741, l-builder-d, 2026-12-31 · Carry the device rate through all looped display and curve edits and repaint on a rate change. Planned 25 source and 30 test lines.

CLAIMED SC-1742, l-builder-d, 2026-12-31 · Use the prepared clock for matching stored pitch edits except in Re-Pitch. Planned 15 source and 35 test lines.

CLAIMED SC-1743, l-builder-d, 2026-12-31 · Check Sample Editor seeking into a prepared loop. Planned 30 source and 30 test lines.

### Opening, switching and closing songs · checker · 2026-12-31

SC-920 · objectInfoText · planned 75 lines, final +70 / -8. Read-only songs reject Info Text edits and allow all five exit commands.
SC-921 · slowProjectOpen · planned 105, final +110 / -1. Keep the same writable song open. A necessary handoff preserves Undo for this window and stops at an outside edit.
SC-922 · heldOffAfterACrash · planned 265, final +247 / -47. Ignore live sibling loads, keep abandoned markers until the right song opens.
SC-923 · exportPage · planned 45, final +43 / -7. Ask once, ignore repeat cancellation and stale answers.
SC-924 · exportPage · planned 25, final +17 / -0. Bring back Export after a display change. Open and Save progress use the same rule.
SC-925 · windowPlaces · planned 65, final +55 / -2. Reopened Settings fits the current song display.
SC-926 · objectInfoText · planned 90, final +99 / -13. Hiding Info View releases focus, retains a failed draft and lets Undo restore the previous text.
SC-927 · launchIsolation · planned 95, final +74 / -11. A second launch raises the song and shown dialogs in order, keeping the modal on top.

Counts are per repair commit. After merging main ab05b07d4 the total is +709 / -86, including the register. All eight failed first. Ten pictures checked offscreen. No song format or audio callback changes.

For win: codex/two-songs at e6eef05ddbedec3292dd4a1f56d2e4218d6d0096 is ready. Windows full pass, six validators, 444 core (optional FFmpeg loudness skipped), 18 UI, 4 export and 4 plug-in programs with no failures, plus all 24 extra GUI targets. Check same-file Undo, independent startup markers, cancellation, display changes, hidden drafts and modal order. The merge with codex/sc772-automation-editing at c2791cd49 conflicts in test_ui_shell.cpp even on main alone. Keep both test groups. Take recovery at 2158a706a merges cleanly.

## Plug-in and Session review for landing 41 · core-2 · 31 December 2026

CLAIMED SC-1610, core-2, 31 December 2026. codex/plugins-day-review Recover audio after MIDI-only placement. ui_document, planned +50/-17 plus register.
CLAIMED SC-1611, core-2, 31 December 2026. codex/plugins-day-review Ignore obsolete parameters on outside edits. param_live_replay, planned +46/-7 plus register.
CLAIMED SC-1612, core-2, 31 December 2026. codex/plugins-day-review Publish consistent latency and monitoring times. cue_monitor, planned +58/-3 plus register.
CLAIMED SC-1613, core-2, 31 December 2026. codex/plugins-day-review Retain expression across interrupted recording passes. ui_document, planned +63/-2 plus register.
CLAIMED SC-1614, core-2, 31 December 2026. codex/plugins-day-review Read parameters after format changes. param_live_replay, planned +49/-25 plus register.
CLAIMED SC-1615, core-2, 31 December 2026. codex/plugins-day-review Avoid clock-dependent Warp media changes. warp, planned +10/-4 plus register.
CLAIMED SC-1616, core-2, 31 December 2026. codex/plugins-day-review Check outside Undo with partial device state. param_live_replay, planned +36/-4 plus register.
CLAIMED SC-1617, core-2, 31 December 2026. codex/session-day-review Handle optional take lanes when selecting clips. ui_shell, planned +5/-5 plus register.
CLAIMED SC-1618, core-2, 31 December 2026. codex/session-day-review Prepare launch audio before input monitoring. gesture_playback, planned +126/-4 plus register.
CLAIMED SC-1619, core-2, 31 December 2026. codex/session-day-review Keep copied take automation references valid. recording_commands, planned +56/-0 plus register.
CLAIMED SC-1620, core-2, 31 December 2026. codex/session-day-review Refresh latency when recording clears audition. ui_document, planned +94/-0 plus register.
CLAIMED SC-1621, core-2, 31 December 2026. codex/session-day-review Keep held notes during a late graph change. gesture_playback, planned +82/-5 plus register.
CLAIMED SC-1622, core-2, 31 December 2026. codex/session-day-review Wait for launch audio readiness. launch_audio_runtime, planned +9/-12 plus register.
CLAIMED SC-1623, core-2, 31 December 2026. codex/session-day-review Clear hidden auditions without allocating in a changed frame. ui_shell, planned +12/-10 plus register.
SC-1610 ba704589f adi_ui_document_tests, planned +50/-17 plus register, final +64/-19 including register. Keep interrupted audio available after placing only MIDI.
SC-1611 e211d38a7 adi_param_live_replay_tests, planned +46/-7 plus register, final +36/-10 including register. Ignore obsolete plug-in controls during outside edits.
SC-1612 da7c715e4 adi_cue_monitor_tests, planned +58/-3 plus register, final +46/-3 including register. Publish graph latency before exposing a stable compensation update.
SC-1613 c9fd12cea adi_ui_document_tests, planned +63/-2 plus register, final +67/-2 including register. Keep expression on notes held across interrupted loop passes.
SC-1614 e0fd87fcf adi_param_live_replay_tests, planned +49/-25 plus register, final +52/-25 including register. Refresh same-instance device tokens before copy and outside edits.
SC-1615 bf6996df3 adi_warp_tests, planned +10/-4 plus register, final +16/-4 including register. Wait for a changed source revision in the Warp cache test.
SC-1616 91dfe1839 adi_param_live_replay_tests, planned +36/-4 plus register, final +14/-5 including register. Restore opening controls left unchanged by outside state recall.
SC-1617 0e8e491d3 adi_ui_shell_tests, planned +5/-5 plus register, final +6/-5 including register. Check the optional take lane before selecting a clip.
SC-1618 1bf9f550e adi_gesture_playback_tests, planned +126/-4 plus register, final +127/-3 including register. Prepare launch audio before input monitoring in gesture previews.
SC-1619 2a2e2b491 adi_recording_commands_tests, planned +56/-0 plus register, final +62/-0 including register. Keep take copies free of dangling automation references.
SC-1620 fd37a3629 adi_ui_document_tests, planned +94/-0 plus register, final +96/-14 including register. Read recording delays after clearing take auditions.
SC-1621 052ad2a53 adi_gesture_playback_tests, planned +82/-5 plus register, final +79/-6 including register. Keep a sounding note when enabling its clip loop.
SC-1622 623c44bb6 adi_launch_audio_runtime_tests, planned +9/-12 plus register, final +10/-12 including register. Wait for the recorded take before discarding it in the launch test.
SC-1623 239797bcb adi_ui_shell_tests, planned +12/-10 plus register, final +23/-10 including register. Avoid temporary storage while clearing hidden take auditions.
Joined e9b6c96ec passed Linux 446 and Mac 473 with one optional skip each. Windows flagged five frame allocations and a Freeze failure. Two isolated Freeze runs passed. The last change was confined to the window, its test and the register. Mac shell and document passed 16/16 at f42f1f9e7. Main b9c064597 passed the landing checks, including Windows core and UI. The final standalone Windows all result was overwritten before retrieval.
For win: codex/plugins-day-review at 91dfe1839 is ready. Already included in landing 41 on main b9c064597.
For win: codex/session-day-review at 239797bcb is ready. Already included in landing 41 on main b9c064597.
For win: codex/landing-41-core at f42f1f9e7 is ready. Already included in landing 41 on main b9c064597.

## Settings, keys and MIDI controllers · repairs · 2026-12-31

Lines added to source/tests, planned → final. Register entries counted separately.

SC-1020 · 17/34 → 21/56 · midiInputFeedCases. Recover from a dropped Note Off before or during playback. Keep Track voices during Remote bursts.
SC-1021 · 18/22 → 15/96 · settingsAvailabilityAndTestTone and controlBarMidiMap. Reacquire after outside moves. Retain Pick-Up and Value Scaling through pending feedback and consecutive tempo changes.
SC-1022 · 22/14 → 33/32 · midiLearnModes. Accelerated encoders, neutral steps, correction after a misleading first pair and single-step Undo.
SC-1023 · 38/42 → 38/53 · midiMapMode. Changed port identifiers, duplicate names, original mappings and Focus Dial.
SC-1024 · 153/78 → 145/99 · testConcurrentInstancesMergeAndRetry. Merge independent edits and resets, keep legacy delay limits and retry after contention.
SC-1025 · 80/120 → 87/114 · audioRestoreDefaults and linuxBackendChooser. Restore while open or stopped, refuse during recording or export and select the preferred Linux backend while stopped.
SC-1026 · 88/48 → 88/48 · clipViewClipTime. Remapped Note Editor actions, original keys and menus.
SC-1027 · 25/75 → 26/84 · computerMidiKeyboard, deviceCompareCommands and deviceClipboard. Shifted shortcuts across layouts and in Arrangement, repeat protection.
SC-1028 · 27/89 → 77/127 · deleteArrangementSelection, clipViewDeleteKeepsClip and clipFades. Remapped Sample Editor, Arrangement and track keys, fade deletion through the menu.
SC-1029 · 3/22 → 3/22 · settingsAvailabilityAndTestTone. Value box, Loop/Warp Short Samples and Transient sensitivity. SC-08 remains partial.

Test-only 45b5c9b60 reproduced all ten faults at 100% and 150% with 46 failures per scale. Inspected software pictures at both scales. The full Windows run at 48030c6ab found the same delayed SC-59 Pick-Up failure in core and UI, repeated in all three isolated reruns in each build. Fixed pending feedback. Test-only 549db8bd1 reproduced all five review findings, including lease timing and ring storage. Fixed them in the affected row commits.

Before the merge, focused Windows build 3230f48d3 passed 1,200 checks at each scale. Inspected software pictures during the repairs. Forcing all nine shell parts to 150% gave the same 84 failures in seven parts as main 1d85573d6 with the same scale changes. Both focused runs logged the intentional assertion probe and the two 32-byte debug allocations at exit.

Merged #1023. The first build found an obsolete device-choice flag. The combined editor test also tried to insert a Warp marker after switching to MIDI. Kept the new device tracking and ran the sample checks before SC-787 leaves the audio clip. The merged focused tests passed on the Mac at 100% and 150% on 43f3ba69e. Scale and picture helpers stay local.

Windows full run PASS on 61b745fae. Six validators, 444 core with one optional loudness skip, 18 UI, four export and four plug-in suites. Warnings as errors. Mac app build and all 27 GUI targets passed on 61b745fae. The first run passed 11 tests including settings, all shell parts and window state. The remaining 25 GUI targets passed in 31 tests including all document parts.

For win: codex/settings-day at 61b745fae is ready on #1023. Overlap with codex/midi-tool-preview in Clip View, file actions and the shell. Keep shortcut dispatch and pending note edits together. Check Shift+B and Shift+A on the canvas with the computer keyboard on, reassign Delete in both editors, turn a mapped tempo knob twice before a frame and restore audio defaults with the engine off. Simulated drivers only. Live hardware and real Linux backend selection remain unverified.

## Arrangement automation editing after landing 40 · Codex Pro inspector · 2026-12-31

SC-772 · Kept both test commands where the Main tempo test met the automation editing test. No change to the repair or its line count. Both commands pass separately, 58 Main automation and 209 editing checks. Eight pictures identical to the ones inspected. Same assertion probe and two small debug allocations.

For win: codex/sc772-automation-editing at 2834b7ad7 is ready against ab05b07d4, replacing c2791cd49. Full Windows with warnings as errors passed six validators, 444 core entries with optional FFmpeg skipped, 18 window tests, four export and four plug-in tests. Also passed the 24 other GUI targets, four focused window tests and 48 Mac tests including the automation and window suites.

## MIDI tool edits · Codex Pro inspector · 2026-12-31

CLAIMED SC-774, inspector, 2026-12-31 · Check Reset with a live preview, Redo after cancelling a preview, Velocity Shaper note selection with a time range and breakpoint hit testing, and hidden Swing in Quantize Settings. Live 12 §11.1, §11.2.7 and §11.2.12. Plan 65 source and 115 test lines.

## Notes and takes · core-1 · 31 December 2026

CLAIMED SC-1640, core-1, 31 December 2026. Plan 225 lines on codex/notes-and-takes.
CLAIMED SC-1641, core-1, 31 December 2026. Plan 45 lines on codex/notes-and-takes.
CLAIMED SC-1642, core-1, 31 December 2026. Plan 55 lines on codex/notes-and-takes.
CLAIMED SC-1643, core-1, 31 December 2026. Plan 195 lines on codex/notes-and-takes.
CLAIMED SC-1644, core-1, 31 December 2026. Plan 65 lines on codex/notes-and-takes.
CLAIMED SC-1645, core-1, 31 December 2026. Plan 355 lines on codex/notes-and-takes.
CLAIMED SC-1646, core-1, 31 December 2026. Plan 155 lines on codex/notes-and-takes.
CLAIMED SC-1647, core-1, 31 December 2026. Plan 145 lines on codex/notes-and-takes.
CLAIMED SC-1648, core-1, 31 December 2026. Plan 60 lines on codex/notes-and-takes.
CLAIMED SC-1649, core-1, 31 December 2026. Plan 125 lines on codex/notes-and-takes.
CLAIMED SC-1650, core-1, 31 December 2026. Plan 50 lines on codex/notes-and-takes.
CLAIMED SC-1651, core-1, 31 December 2026. Plan 305 lines on codex/notes-and-takes.
CLAIMED SC-1652, core-1, 31 December 2026. Plan 80 lines on codex/notes-and-takes.

- SC-1640 345dc3bad · refuseReboundRecoveryFile passed · planned 225 lines, final +122/-24.
- SC-1641 a8616ccd6 · mixedLinearTake passed · planned 45 lines, final +45/-0.
- SC-1642 8d065a789 · recoverInterruptedLoop passed · planned 55 lines, final +43/-5.
- SC-1643 aa69099ef · recoveredTakeKeepsItsGaps passed · planned 195 lines, final +163/-13.
- SC-1644 8d065a789 · recoverSongDelay passed · planned 65 lines, final +58/-2.
- SC-1645 d71aa34eb · delayedReleaseSurvivesRebuild passed · planned 355 lines, final +260/-12.
- SC-1646 17c975308 + fixture 9eb5accab · failedRefreshPreservesFrozenState passed · planned 155 lines, final +104/-36.
- SC-1647 17c975308 · testFailedRebuildRestoresOwnerBindings passed · planned 145 lines, final +200/-73.
- SC-1648 a8616ccd6 · midiOverdub passed · planned 60 lines, final +50/-0.
- SC-1649 d71aa34eb · testComputeSplitsPreservesEventOrigins passed · planned 125 lines, final +99/-2.
- SC-1650 f7ffa2489 · punchCapturesOnlyTheBrace passed · planned 50 lines, final +40/-2.
- SC-1651 959d0751c · testGlideSpansFullBlockAcrossSubBlockSplits passed · planned 305 lines, final +177/-17.
- SC-1652 40b807092 · recoveryWarningsAppendInsteadOfOverwrite passed · planned 80 lines, final +70/-7.

Tests db57243d4, portable frozen group fixture 9eb5accab. Full Linux 446 passed and Mac 473 passed, one optional skip each at 9eb5accab. Windows there failed history timing and control connection before slot reassignment. Merged landing 41's control test correction at 31ebff72d. Rechecked the changed test on Linux and Mac. Both earlier Windows failures passed in the new full run.

Windows full 31ebff72d FAILED. Six validators passed. Core 441 passed, 2 failed, 1 skipped (optional loudness) of 444. UI 18/18, export 4/4, plug-in 4/4 passed. All seven changed suites and gesture playback passed. In the same build slot, on the same commit and tree, each failing suite ran alone three times with the original checks. adi_consent_tests dropped concurrent approvals in the full run (1/84 in 0.67 s), then passed 84/84 three times (0.32, 0.31, 0.46 s). adi_ui_document_tests_render stalled during SC-697 Bounce preparation for 30.010821 s (1/208 in 493.54 s). Reruns passed (281.81 s), failed a different check (Freeze host handoff, 1/208 in 157.22 s) and passed (409.73 s). The identical host handoff assertion failed on origin/main ab05b07d4 (1/208 in 377.67 s). The original bounce failure did not recur.

For win: codex/notes-and-takes at 31ebff72d is ready. Manual cloud hydration, system compression and physical remounts untested. Wider device lifecycle rollback deferred in DF-E102a.

## Essential extensions · repairs · 2026-12-31

CLAIMED SC-739, repairs, 2026-12-31 · codex/required-extension on #1023. Check the read-only notice and Save As when an essential extension cannot be read. Preserve normal Save As for protected files and the rules for future minor versions. Plan 23 source and 52 test lines.

## Recording and editing across tempo ramps · Codex Pro recorder · 31 December 2026
CLAIMED SC-756, recorder, 2026-12-31 · Keep valid linear and Bézier clocks when committing a Session slot or capturing a Session performance. Plan +220 / -40.
CLAIMED SC-734, recorder, 2026-12-31 · Edit the tempo inside a ramp at the playhead and preserve tension when converting unwarped durations. Plan +125 / -12.

## Clip View loop and shared properties · Codex Pro inspector · 2026-12-31

CLAIMED SC-776, inspector, 2026-12-31 · Check Set Loop Length while off, loop eligibility, mixed selection and shared Start, End, Position, Length, Warp, Gain and Pitch edits. Live 12 §§8.2.1, 8.9 and 8.13. Plan 210 source and 200 test lines.

## Arrangement automation lanes · Codex Pro inspector · 2026-12-31

CLAIMED SC-778, inspector, 2026-12-31 · Check inactive envelopes, lane controls and menus, resizing and folding, drag readouts, envelope shortcuts and Undo feedback against Live 12 §§25.3–25.5 and 41.7. Plan 310 source and 230 test lines.

## Recording and editing across tempo ramps · Codex Pro recorder · 31 December 2026
SC-734 · adi_ui_seams_tests and unwarpedTempoRamps in adi_clip_playback_tests_edits · planned +125 / -12, final +65 / -10. Inside a ramp use the playhead and interpolated BPM. Retain tension on the outgoing curve and when measuring both clocks for unwarped clips, including Undo and Redo.
SC-756 · slotTempoRamps in adi_slot_recording_commit_tests, performanceTempoRamps and performedTempoAfterRamp in adi_session_performance_capture_tests · planned +220 / -40, final +140 / -26. Preserve linear and Bézier maps, including the clock before and after a performed tempo. Varying tempo within the performance still needs clock receipts. Refuse a scene change that would reshape a ramp outside the recorded interval.
The four Mac groups failed as expected at test-only 7c5efb0c1. Both edits passed on 41ac4da37, all four on b7e58778b. Windows place 8 on b7e58778b with warnings as errors passed six validators, 444 core entries (optional FFmpeg skipped), 18 window, four export and four plug-in tests. The Mac built adi_app and all 27 GUI targets on that same commit, 41/41 tests passed.
For win: codex/recording-tempo-ramps at b7e58778b is ready over ab05b07d4.

## Device moves and recording inputs · Codex Pro recorder · 31 December 2026
CLAIMED SC-724, recorder, 2026-12-31 · Keep separate plug-in outputs attached to their instrument across track moves and Undo in staged 1.31. Plan +140 / -10.
CLAIMED SC-726, recorder, 2026-12-31 · Respect audio-only Rack and Drum return destinations for insert, move and paste. Plan +150 / -12.

### Bypassed plug-in controls · checker · 2026-12-31

CLAIMED SC-719, checker, 2026-12-31 · codex/sc719-clap-bypass. Check pending CLAP parameter changes and state capture during bypass in adi_clap_tests. Plan 58 test and 24 host lines. Keep bypass audio dry, no change to song data.

## Scene clocks and Follow Actions · Codex Pro recorder · 31 December 2026
CLAIMED SC-727, recorder, 2026-12-31 · Return to authored tempo and meter after a clock scene when resuming Arrangement playback or editing the map. Cover freeze and Undo. Plan +310 / -35.
CLAIMED SC-733, recorder, 2026-12-31 · Prevent silent loss of a Follow Action aimed at a scene that needs its clock prepared. Check configured targets and scene changes. Plan +180 / -15.

## Browser and Hot-Swap · Codex Pro inspector · 2026-12-31

CLAIMED SC-780, inspector, 2026-12-31 · Check Q with no device focus, opening the current folder, closing from the bar and sidebar, folding device folders and switching the Drum Rack and pad target. Live 12 §§23.2.4, 24.6.1 and 41.4. Plan 255 source and 165 test lines using the existing swap paths.

## MIDI tool slider input · Codex Pro inspector · 2026-12-31

CLAIMED SC-782, inspector, 2026-12-31 · Verify individual reset, typing and fine drag on the Velocity Shaper and Euclidean controls. They now derive from ValueSlider but do not enable value edits. Plan 15 source and 75 test lines.

### Plug-in history and sample defaults · checker · 2026-12-31

J11 findings 3 and 5 · pluginWindowStateUndo, trackClipboard, pluginWindows · planned 175 test and 40 source lines, final +214 tests and +39 / -9 source. History and snapshot moves retain the pending edit for Redo. A refused state save blocks Ungroup. A device replacement closes the displaced editor even if it reuses the ID. The separate stored-reload path already calls requirePluginState and is unchanged.
SC-217 · envelopeDefaults · planned 32 test and 3 source lines, final +33 / -1 tests and +3 source. Save Default Clip refuses one or several audio envelopes and preserves the last default for the next drop.
SC-219 · importWithChoices · planned 17 test and 2 source lines, final +17 tests and +2 source. RAM mode gives a refusal before writing a sample default, keeps Undo intact and preserves both kinds of drop.

Tests alone failed on 9d1e4946d and db41e4b93. Combined focus passed. The intermediate a1aa2f110 recording failure passed alone in 150.77, 81.06 and 58.85 seconds. It passed in the full run too. No format changes.

For win: codex/clip-defaults at c9fdc51bd59ce46bfd72d3b90c83e249d68866fb is ready under the isolated rerun rule. This includes codex/plugin-window-undo at 0be5237f0. Take the combined head once. Main ab05b07d4 is included and codex/two-songs merges cleanly. Full Windows result FAIL, six validators passed, core 444/1 with optional FFmpeg loudness skipped, UI 18/0, export 4/0, plug 4/0. The single render failure was the host handoff in adi_ui_document_tests_render at 371.70 seconds. Three isolated reruns passed at 130.21, 133.24 and 130.72 seconds. Cause unknown. All 24 extra GUI targets passed on the same head.

## MIDI tool edits · Codex Pro inspector · 2026-12-31

SC-774 · test_midi_tools, clipViewTools and clipViewNoteGrid. Reset clears pending Shaper and Euclidean previews. Redo after cancelling a preview already worked. Selected notes take precedence over a time range. Shaper points require a hit on both axes. Note Editor and Arrangement Quantize Settings ignore hidden Swing and preserve the Functions setting. Plan 65 source and 115 test lines, final +43/−21 source and +93/−10 tests.

For win: codex/sc774-midi-tool-edits at 8d4a62d0a is ready against ab05b07d4. Tests alone on 4c3d4a82c failed one core and eight editor checks on Mac. With the Arrangement dialog covered, eec55ee53 failed one core and nine editor checks on Windows. The first repair exposed a gesture in SC-243 that still pressed at the top after moving a point to the bottom. Corrected the press and checked the point.

Final commit with warnings as errors passed 43 tests on Mac and the Windows focused run, 24 additional GUI targets and 693 MIDI tool checks. Inspected four pictures covering Shaper hit testing, preview and Reset and Euclidean Reset. The focused run printed the harness probe and two 32-byte debug allocations. The Windows whole run passed six validators, 18 window, four export and four plug-in suites. Nine of 444 core suites failed on that run. The optional FFmpeg test was skipped. Changeset, plug-in discovery, metronome clicks, auto-fade renders, slow device 129, steady Warp streaming, render queue and both large and render document suites then passed three times each in isolation at the same commit. GCC not run.

## Note Editor rulers and menu · Codex Pro inspector · 2026-12-31

CLAIMED SC-784, inspector, 2026-12-31 · Check independent ruler zoom, X, Draw Mode, Deactivate on the note ruler and Split eligibility. Live 12 §§10.2, 10.4.1, 10.5.7–10.5.8. Plan 120 source and 115 test lines.

## Keyboard navigation · Codex Pro inspector · 2026-12-31

CLAIMED SC-786, inspector, 2026-12-31 · Check Tab on locators and in Settings, keyboard context menus, Escape from the Mixer and Group folding keys. Live 12 §§40.1.2, 40.4.1, 41.16, 41.19 and 41.29. Plan 315 source and 210 test lines.

### Plug-in automation · checker · 2026-12-31

CLAIMED SC-721, checker, 2026-12-31 · codex/sc721-automation-echo. Check that lane feedback preserves automation, and a deliberate editor gesture still reaches the processor. Plan 90 tests and 35 implementation lines, using the existing host fixtures. No format changes.

## Rack defaults and exported switch state · Codex Pro recorder · 31 December 2026
CLAIMED SC-750, recorder, 2026-12-31 · Preserve playable Drum Rack pads, chain mixes and selectors in track defaults and supported presets. Keep drum chain Save Preset off under ADR-0314. Use existing song fields only. Plan +350 / -20.
CLAIMED SC-744, recorder, 2026-12-31 · Include unsaved Rack Auto Select settings in Collect and Export for staged 1.50. Plan +65 / -5.

### CLAP parameter lists · checker · 2026-12-31

CLAIMED SC-723, checker, 2026-12-31 · codex/sc721-automation-echo alongside SC-721. Check added and restored parameters across live restart, including the existing automation indices. Plan 55 test and 20 implementation lines. No format changes.

## MIDI arrivals and latched notes · Codex Pro recorder · 31 December 2026
SC-753 · unlatchNoteLength in adi_midi_effects_tests · planned +95 / -8, final +82 / -13. Switching Latch off by hand or automation releases latched notes on the correct frame for either trigger. Held keys still trigger timed notes on release.
SC-761 · lateMonitoredMidi in adi_ui_document_tests_record · planned +170 / -10, final +130 / -19. Late timestamped port notes retain their original spacing and the monitor buffer offset in preview and in recorded clips. Live playback stays inside the current callback.
The test alone for SC-753 failed nine checks on Windows at 1dc90afd4 and Mac at e7b3eaa85. The latter also failed the two SC-761 checks. Note Length passed on Windows at 05bb13c17. On d2cc58406 the Mac built adi_app and passed five focused groups. Windows passed all 27 GUI targets, including the four focused window checks, and the native export check.
Windows place 5, d2cc58406, warnings as errors. First whole run failed. Six validators, four export and four plug-in checks passed. Core reported 444 entries with ten failures (adi_undo_walk_budget_tests, adi_ui_document_tests_record, adi_ui_document_tests_takes, adi_ui_document_tests_large, adi_recording_commands_tests, adi_ui_document_tests_render, adi_streaming_warp_playback_tests_steady, adi_auto_fade_renders_tests, adi_automation_recording_tests, adi_render_queue_tests), optional FFmpeg skipped. Window reported 18 entries with two failures (adi_ui_document_tests_large, adi_ui_document_tests_render). The Undo walk timed out at 600 seconds. After DONE each of those twelve entries passed three consecutive isolated runs in its original build tree with a 1200-second limit, 36/36 on d2cc58406.
Landing note for SC-1009 in codex/instruments-day. Keep both the silent-release retirement in MidiNotes::handle and the Latch edge handling, including both tests near noteLength().
For win: codex/midi-latch-and-arrivals at d2cc58406 is ready over ab05b07d4.

## Exports, backups and history · core-1 · 31 December 2026

CLAIMED SC-1660, core-1, 31 December 2026. Plan 150 lines on codex/files-and-exports.
CLAIMED SC-1661, core-1, 31 December 2026. Plan 235 lines on codex/files-and-exports.
CLAIMED SC-1662, core-1, 31 December 2026. Plan 310 lines on codex/files-and-exports.
CLAIMED SC-1663, core-1, 31 December 2026. Plan 210 lines on codex/files-and-exports.
CLAIMED SC-1664, core-1, 31 December 2026. Plan 260 lines on codex/files-and-exports.
CLAIMED SC-1665, core-1, 31 December 2026. Plan 185 lines on codex/files-and-exports.
CLAIMED SC-1666, core-1, 31 December 2026. Plan 80 lines on codex/files-and-exports.
CLAIMED SC-1667, core-1, 31 December 2026. Plan 85 lines on codex/files-and-exports.
CLAIMED SC-1668, core-1, 31 December 2026. Plan 330 lines on codex/files-and-exports.
CLAIMED SC-1669, core-1, 31 December 2026. Plan 125 lines on codex/files-and-exports.
CLAIMED SC-1670, core-1, 31 December 2026. Plan 200 lines on codex/files-and-exports.
CLAIMED SC-1671, core-1, 31 December 2026. Plan 110 lines on codex/files-and-exports.
CLAIMED SC-1672, core-1, 31 December 2026. Plan 40 lines on codex/files-and-exports.
CLAIMED SC-1673, core-1, 31 December 2026. Plan 160 lines on codex/files-and-exports.
CLAIMED SC-1674, core-1, 1 January 2027. Plan 30 lines on codex/files-and-exports for the background Freeze refusal seen in SC-693.

SC-1660 · batchDoesNotExhaustDescriptors · plan 150 lines, final +126/-14 · f9fb82192.
SC-1661 · movedSongBackupRecoveryReachesRecordedMedia · plan 235 lines, final +131/-6 · 40d35261b + b01544204.
SC-1662 · testReadModelNeverThrowsOnFutureOrCorruptAuxiliaryTables · plan 310 lines, final +237/-60 · b1cf6a1c3.
SC-1663 · testNavigationReadsInsideWriteTransaction · plan 210 lines, final +183/-34 · 4f9dd061f + 16271059c.
SC-1664 · publicationRetries and publication · plan 260 lines, final +174/-74 · f9fb82192.
SC-1665 · offlineRouteAdmission · plan 185 lines, final +150/-8 · 7c3a3dbab.
SC-1666 · serviceHostRunsOnOwnerThread · plan 80 lines, final +43/-2 · eb36d6dd6.
SC-1667 · integration · plan 85 lines, final +42/-9 · eb36d6dd6.
SC-1668 · testUpgradeOnExhaustedDiskQuota · plan 330 lines, final +237/-1 · b7c8e600d.
SC-1669 · changedLocalMediaWarnsOnSave · plan 125 lines, final +48/-5 · 40d35261b.
SC-1670 · moveBetweenReadsOnlyTraversedOpBlobs · plan 200 lines, final +136/-35 · 4f9dd061f.
SC-1671 · aiffExports · plan 110 lines, final +55/-8 · bb0b54087.
SC-1672 · aiffExports · plan 40 lines, final +19/-6 · bb0b54087.
SC-1673 · exportPage · plan 160 lines, final +101/-23 · db6ad546a.
SC-1674 · mutedMidiDoesNotForward · plan 30 lines, final +25/-0 · e5544a322.

Tests 08b64b2fa and ccf3411c0. The 15 rows share five more lines for the register heading and table. Total +1712/-285 against main 7b85aa81b. GCC 13 and 15 accepted all 21 changed translation units. No real quota or network share exercised.

Full Linux 446 passed and Mac 473 passed at 16271059c, one optional loudness skip each. Windows at 16271059c failed render queue and document rendering. Queue passed three isolated runs. Document rendering passed twice then hit the SC-693 cap. Three main comparisons passed. SC-1674 now refuses that background Freeze before the first block. Six related suites passed on both Linux and Mac at e5544a322.

Windows all e5544a322 failed 8/444 core and 4/18 window, optional loudness skipped, validators 6/6, export 4/4 and plug-in 4/4 passed. Merged landing 42 at 2bf622b8a. Linux 19/19 and Mac 21/21 passed. Windows retested the affected suites and all earlier failures. The combined run failed 2/21 core and 2/5 window. All four passed three times alone on the same tree in the same slot (automatic fades, document render, large document and shell recording). The four migration variants passed separately. Full-run failures and the isolated outcomes are reported separately.

For win: codex/files-and-exports at 2bf622b8ab7ad5357c27dc8e8f07753d1fce18d0 is ready.

## Song lifecycle and Mix View keyboard navigation · core-4 · 1 January 2027

CLAIMED SC-1700, core-4, 1 January 2027 · planned +1/-1
CLAIMED SC-1701, core-4, 1 January 2027 · planned +5/-2
CLAIMED SC-1702, core-4, 1 January 2027 · planned +13/-0
CLAIMED SC-1703, core-4, 1 January 2027 · planned +34/-26
CLAIMED SC-1704, core-4, 1 January 2027 · planned +22/-4
CLAIMED SC-1705, core-4, 1 January 2027 · planned +7/-5
CLAIMED SC-1706, core-4, 1 January 2027 · planned +3/-0
CLAIMED SC-1707, core-4, 1 January 2027 · planned +6/-1
CLAIMED SC-1708, core-4, 1 January 2027 · planned +19/-9
CLAIMED SC-1709, core-4, 1 January 2027 · planned +57/-19
CLAIMED SC-1710, core-4, 1 January 2027 · planned +1/-0
CLAIMED SC-1711, core-4, 1 January 2027 · planned +35/-17
CLAIMED SC-1712, core-4, 1 January 2027 · planned +19/-0
CLAIMED SC-1713, core-4, 1 January 2027 · planned +71/-5
CLAIMED SC-1714, core-4, 1 January 2027 · planned +29/-19
CLAIMED SC-1715, core-4, 1 January 2027 · planned +56/-12
CLAIMED SC-1716, core-4, 1 January 2027 · planned +7/-1
CLAIMED SC-1717, core-4, 1 January 2027 · planned +20/-3
CLAIMED SC-1718, core-4, 1 January 2027 · planned +7/-1
CLAIMED SC-1719, core-4, 1 January 2027 · planned +4/-1

Shared test batch planned +988 lines.

## Arrangement clock continuity · Codex Pro recorder · 1 January 2027
CLAIMED SC-2046, recorder, 2027-01-01 · Preserve the beat on global return and rebuild the authored map on Stop, seek, loop or map edit. Plan +280 / -40.
CLAIMED SC-2047, recorder, 2027-01-01 · Capture the actual return to the written map, including a ramp and two scenes. Plan +240 / -30.

## Arrangement and main window · core-2 · 1 January 2027

CLAIMED SC-1760, core-2, 1 January 2027. codex/arrangement-and-window ui_seams,ui_note_edits, planned +11/-0 plus register and shared tests.
CLAIMED SC-1761, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +8/-3 plus register and shared tests.
CLAIMED SC-1762, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +5/-3 plus register and shared tests.
CLAIMED SC-1763, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +105/-44 plus register and shared tests.
CLAIMED SC-1764, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +9/-0 plus register and shared tests.
CLAIMED SC-1765, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +6/-4 plus register and shared tests.
CLAIMED SC-1766, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +6/-5 plus register and shared tests.
CLAIMED SC-1767, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +32/-17 plus register and shared tests.
CLAIMED SC-1768, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +28/-8 plus register and shared tests.
CLAIMED SC-1769, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +12/-0 plus register and shared tests.
CLAIMED SC-1770, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +91/-14 plus register and shared tests.
CLAIMED SC-1771, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +7/-3 plus register and shared tests.
CLAIMED SC-1772, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +30/-8 plus register and shared tests.
CLAIMED SC-1773, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +50/-26 plus register and shared tests.
CLAIMED SC-1774, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +7/-6 plus register and shared tests.
CLAIMED SC-1775, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +9/-1 plus register and shared tests.
CLAIMED SC-1776, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +43/-18 plus register and shared tests.
CLAIMED SC-1777, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +19/-1 plus register and shared tests.
CLAIMED SC-1778, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +25/-5 plus register and shared tests.
CLAIMED SC-1779, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +27/-2 plus register and shared tests.
CLAIMED SC-1780, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +7/-7 plus register and shared tests.
CLAIMED SC-1781, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +7/-0 plus register and shared tests.
CLAIMED SC-1782, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +9/-1 plus register and shared tests.
CLAIMED SC-1783, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +18/-0 plus register and shared tests.
CLAIMED SC-1784, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +31/-7 plus register and shared tests.
CLAIMED SC-1785, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +2/-0 plus register and shared tests.
CLAIMED SC-1786, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +13/-7 plus register and shared tests.
CLAIMED SC-1787, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +30/-10 plus register and shared tests.
CLAIMED SC-1788, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +57/-3 plus register and shared tests.
CLAIMED SC-1789, core-2, 1 January 2027. codex/arrangement-and-window ui_shell, planned +34/-0 plus register and shared tests.
SC-1760 7a2d0f06c adi_ui_note_edits_tests, adi_ui_seams_tests, planned +11/-0 plus register, final +17/-0 including register. Refuse drops and clip insertion on frozen tracks.
SC-1761 f47f32d98 adi_ui_shell_tests, planned +8/-3 plus register, final +9/-3 including register. Pause Follow and bound volume curve drags.
SC-1762 c2467bd52 adi_ui_shell_tests, planned +5/-3 plus register, final +6/-3 including register. Defer project changes while an editor opens.
SC-1763 421e7ba3d adi_ui_shell_tests, planned +105/-44 plus register, final +106/-44 including register. Clip automation paths to the visible time span.
SC-1764 aad7c1e5d adi_ui_shell_tests, planned +9/-0 plus register, final +10/-0 including register. Protect the main lane during take selections.
SC-1765 1b40f3aba adi_ui_shell_tests, planned +6/-4 plus register, final +8/-4 including register. Keep edge navigation in the automation lane.
SC-1766 5a519411f adi_ui_shell_tests, planned +6/-5 plus register, final +12/-6 including register. Delete selected fades on secondary and scrolled clips.
SC-1767 858cd9c6f adi_ui_shell_tests, planned +32/-17 plus register, final +48/-21 including register. Include covered lanes in automation selections.
SC-1768 10ff7166b adi_ui_shell_tests, planned +28/-8 plus register, final +43/-10 including register. Clear old breakpoints and drafts when extending a selection.
SC-1769 115344f64 adi_ui_shell_tests, planned +12/-0 plus register, final +13/-0 including register. Release ruler selections during keyboard navigation.
SC-1770 e610a3d20 adi_ui_shell_tests, planned +91/-14 plus register, final +92/-14 including register. Keep only visible selections when folding tracks.
SC-1771 42287c157 adi_ui_shell_tests, planned +7/-3 plus register, final +8/-3 including register. Respect Mix View Focus page controls during edits.
SC-1772 64bf9e3b1 adi_ui_shell_tests, planned +30/-8 plus register, final +31/-8 including register. Keep song shortcuts out of active text fields.
SC-1773 e148656c0 adi_ui_shell_tests, planned +50/-26 plus register, final +60/-28 including register. Follow device focus and ignore hidden Arrangement targets.
SC-1774 1a3d45489 adi_ui_shell_tests, adi_time_edit_tests, planned +7/-6 plus register, final +8/-6 including register. Respect Lock Envelopes when pasting time.
SC-1775 c392a8c04 adi_ui_shell_tests, planned +9/-1 plus register, final +12/-2 including register. Replace crossed freehand volume samples.
SC-1776 8e7fd8caf adi_ui_shell_tests, planned +43/-18 plus register, final +44/-18 including register. Keep the outgoing Song Tempo ramp when stretching time.
SC-1777 f80c3abb4 adi_ui_shell_tests, planned +19/-1 plus register, final +20/-1 including register. Keep the end value of a pasted Song Tempo ramp.
SC-1778 be964b4b4 adi_ui_shell_tests, planned +25/-5 plus register, final +26/-5 including register. Check frozen destinations before import and clip edits.
SC-1779 c51c978b5 adi_ui_shell_tests, planned +27/-2 plus register, final +8/-1 including register. Hide the Groove Pool behind Mix View and restore panel navigation.
SC-1780 e821bc7d1 adi_ui_shell_tests, planned +7/-7 plus register, final +8/-7 including register. Disable commands for the hidden Clip View.
SC-1781 264f82ec8 adi_ui_shell_tests, planned +7/-0 plus register, final +8/-0 including register. Leave docked Mix View when navigating to other views.
SC-1782 e9decf2b2 adi_ui_shell_tests, planned +9/-1 plus register, final +12/-1 including register. Close and reopen the detached Mix View window.
SC-1783 ccecdaa73 adi_ui_shell_tests, planned +18/-0 plus register, final +20/-0 including register. Show the selected plug-in under Auto-Hide.
SC-1784 9a819f01d adi_ui_shell_tests, planned +31/-7 plus register, final +32/-7 including register. Keep typed fade lengths through switches and tab changes.
SC-1785 15fc86a4b adi_ui_shell_tests, planned +2/-0 plus register, final +4/-0 including register. Drag the active value of a held segment.
SC-1786 cbb69fbe6 adi_ui_shell_tests, planned +13/-7 plus register, final +14/-7 including register. Allow loop edges to move freely with snapping off.
SC-1787 8ff69083a adi_ui_shell_tests, planned +30/-10 plus register, final +31/-10 including register. Toggle individual tracks in a range selection.
SC-1788 12eb2fc33 adi_ui_shell_tests, planned +57/-3 plus register, final +58/-3 including register. Restore track heights when cancelling a resize.
SC-1789 c6a0fc981 adi_ui_shell_tests, planned +34/-0 plus register, final +35/-0 including register. Dismiss inline ruler editors on focus changes.
Shared tests 4d433901d +1148/-3. SC-1767 cf6f3a346 adi_ui_shell_tests renamed two local indexes for MSVC, +3/-3.
Mac whole 473 passed, Linux whole 446 passed, one optional skip each. After landing 42, Mac 18/18 and Linux 9/9. GCC 13 and 15 compiled all three changed Linux units.
Windows 53a1a66cf had 443 core passes and one optional skip, 4/4 plug-in and 6/6 validators. Both UI and export builds stopped at a shadowed member.
Windows cf6f3a346 built both parts, 6/6 validators, 4/4 export, 17/18 UI. adi_ui_document_tests_render stalled in Freeze finalization then passed 3/3 alone on this revision. Mac automation and arrangement 2/2.
For win: codex/arrangement-and-window at cf6f3a346 is ready.

## Clip properties and automation lanes · Codex Pro inspector · 2027-01-01

SC-776 · disableWarpOnLoop, clipViewFields and clipViewMulti. Loop must be off for unwarped audio, with off and Undo still available for old loops. Set Length while off ends the loop at the playhead. Mixed clips keep their common fields. Start, End, Position, Length and Warp apply together or fail together. Gain and Pitch join at the limits and stay together on reversal. Plan 210 source and 200 test lines, final +191/−84 source and +146/−8 tests.

SC-778 · automationMode, automationAdditionalLanes, automationBreakpointDrags, automationRangeEdits and automationTempoAxis. Lane header shortcuts, folding, height, menus, dotted empty envelopes, readouts, guide, Undo pulse and envelope-only editing shortcuts. Height stays with the view. Plan 310 source and 230 test lines, final +252/−70 source and +135/−1 tests.

Before repair the Mac failed one core and 11 editor checks for SC-776, then one core and 13 editor checks with real sample files including a missing second source. SC-778 failed 15 checks. Moved the guide behind the curve after three picture failures. The tempo fixture now writes two real Pan values. Mac passed 52 at edd9b993a, 42 at 3d75e2c46 and 52 at 6b524563b. The first Windows whole run at 6b524563b passed six validators, 18 window, four export and four plug-in suites, with one core failure in 444 and optional FFmpeg skipped. The render queue failed the SC-414 scaling check at 255.54 s, then passed alone three times at 21.65, 21.90 and 30.28 s. Kept both envelope shortcuts and Delete on selected handles when merging landing 41. At f3e1f19b3 all nine Linux suites passed under GCC 15. GCC 13 also compiled all four changed non-window files with warnings as errors. At the same merge Windows passed six validators, nine core, four window and all 24 additional GUI targets. Inspected twelve pictures with 217 multi-clip and 229 automation checks passing. The harness's assertion probe ran and two 32-byte debug allocations remained. Mac passed 51 tests.

## Browser and MIDI editing · Codex Pro inspector · 2027-01-01

SC-780 · drumEditor, oneShotTile, browserDevices, browserCurrentProject and audioDrop. Q follows the current track, opens the matching device or sample folder and can exit from the bar, title or sidebar. D switches between the Rack and a pad. The Rack list stays empty when no compatible kit exists. Existing chain presets omit Receive mappings, so only the pad accepts a sample and the Rack cannot be replaced with an unrelated device. No end-to-end replacement of a whole kit. Plan 255 source and 165 test lines, final +258/−33 source and +118 tests.

SC-782 · clipViewTools. Shared typed edits, fine drag and reset in the Shaper and Euclidean controls. Plan 15 source and 75 test lines, final +3/−11 source and +51 tests.

SC-784 · clipViewTime and clipViewClipTime. The piano ruler zooms in pitch and the time ruler in time. X fits the full clip. Draw Mode, deactivate and Split follow the selection. Plan 120 source and 115 test lines, final +69/−43 source and +71/−7 tests.

Before repair the Mac failed 13 Hot-Swap checks, then the hidden panel and project sample cases. Four MIDI slider checks and nine Note Editor checks failed in the combined tests. Corrected an audio track fixture and restored the height used by the next draw gesture after 36 editor failures. Kept the remappable zoom action and the Browser's All ordering from landing 41.

## Keyboard navigation · Codex Pro inspector · 2027-01-01

SC-786 · groupTracks, arrangementKeyboardNavigation, arrangementTabOrder, settingsInfoView, browserContextMenus, deviceClipboard, toolEditKeys and groovePoolRelease. Tab reaches each locator in time order and Delete acts there. Settings observes its own wrapping switch. Escape from an idle mixer returns to the selected title. Plus and minus open and close groups even with automation shown. Shift+F10 and the Menu key go to the focused control. Plan 315 source and 210 test lines, final +252/−50 source and +132 tests.

On the Mac before repair all seven focused suites failed at 808b5c2d4 with 18 checks, including both sides of Settings wrap and the two passes over the groove. The software peer routes the keys and inspects menus without opening a native popup. Windows passed seven of eight focused suites at 3f14dbace. The failing locator check read the previous frame. At b93e19f33 both the committed edit and the next frame passed, but an immediate Tab skipped the remaining locator. The shortcut now reads the current song and continues from the former locator position. The immediate Tab failure also reproduced on Mac. The earlier full Windows run at 3f14dbace failed the locator check, consent, document record, large and render, and the VST3 key Freeze check. All passed in the full run at 8a5e095d3. With warnings as errors Windows passed six validators, 444 core entries with optional FFmpeg skipped, all 18 window suites, four export and four plug-in suites, plus 24 additional GUI targets. Seven separate focused runs passed 2,750 checks. Reviewed the changed automation pictures, Browser device list, Shaper and Euclidean controls. The assertion probe ran and two 32-byte debug allocations remained. Mac passed all 51 tests at 8a5e095d3. The Linux-tested core and core test files are unchanged since f3e1f19b3.

For win: codex/sc786-keyboard-navigation at 8a5e095d3 is ready against b9c064597. Includes codex/sc776-clip-properties edd9b993a, codex/sc778-automation-lanes f3e1f19b3, codex/sc780-browser-hot-swap 3549c18c3, codex/sc782-midi-slider-input 43b81e660 and codex/sc784-note-rulers 4cb448be8. Take the combined head once.

## Follow Actions and scene tempo · Codex Pro inspector · 2027-01-01

CLAIMED SC-2050, inspector, 2027-01-01

CLAIMED SC-2051, inspector, 2027-01-01

CLAIMED SC-2052, inspector, 2027-01-01

CLAIMED SC-2053, inspector, 2027-01-01

CLAIMED SC-2054, inspector, 2027-01-01

CLAIMED SC-2055, inspector, 2027-01-01

CLAIMED SC-2056, inspector, 2027-01-01

CLAIMED SC-2057, inspector, 2027-01-01

CLAIMED SC-2058, inspector, 2027-01-01

CLAIMED SC-2059, inspector, 2027-01-01

Reserved for codex/follow-scene-clock. Plan 650 source and 650 test lines for precomputed clocks, trigger choices, edits, transport, late preparation, performance capture and playback.

## Clip View and clip editing · core-2 · 1 January 2027

CLAIMED SC-1790, core-2, 1 January 2027. codex/clips-and-notes clip_edit, planned +64/-0 plus register and shared tests.
CLAIMED SC-1791, core-2, 1 January 2027. codex/clips-and-notes clip_edit, planned +76/-11 plus register and shared tests.
CLAIMED SC-1792, core-2, 1 January 2027. codex/clips-and-notes warp_actions, planned +26/-0 plus register and shared tests.
CLAIMED SC-1793, core-2, 1 January 2027. codex/clips-and-notes warp_actions, planned +12/-1 plus register and shared tests.
CLAIMED SC-1794, core-2, 1 January 2027. codex/clips-and-notes clip_edit, planned +65/-0 plus register and shared tests.
CLAIMED SC-1795, core-2, 1 January 2027. codex/clips-and-notes clip_edit, planned +9/-1 plus register and shared tests.
CLAIMED SC-1796, core-2, 1 January 2027. codex/clips-and-notes material_commands, planned +9/-5 plus register and shared tests.
CLAIMED SC-1797, core-2, 1 January 2027. codex/clips-and-notes note_diff, planned +36/-7 plus register and shared tests.
CLAIMED SC-1798, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +5/-3 plus register and shared tests.
CLAIMED SC-1799, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +51/-25 plus register and shared tests.
CLAIMED SC-1800, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +22/-9 plus register and shared tests.
CLAIMED SC-1801, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +1/-1 plus register and shared tests.
CLAIMED SC-1802, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +5/-12 plus register and shared tests.
CLAIMED SC-1803, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +2/-2 plus register and shared tests.
CLAIMED SC-1804, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +16/-2 plus register and shared tests.
CLAIMED SC-1805, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +7/-2 plus register and shared tests.
CLAIMED SC-1806, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +161/-31 plus register and shared tests.
CLAIMED SC-1807, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +20/-18 plus register and shared tests.
CLAIMED SC-1808, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +5/-5 plus register and shared tests.
CLAIMED SC-1809, core-2, 1 January 2027. codex/clips-and-notes ui_shell, planned +8/-6 plus register and shared tests.
SC-1790 14ebb9c64 adi_clip_edit_tests, planned +64/-0 plus register, final +70/-0 including register. Advance unlinked envelopes at a cut or trim.
SC-1791 df9cce906 adi_warp_actions_tests, planned +76/-11 plus register, final +77/-11 including register. Update unwarped source and loop limits on sample replacement.
SC-1792 62248b863 adi_warp_actions_tests, planned +26/-0 plus register, final +27/-0 including register. Retime linked envelopes with Warp and Stretch.
SC-1793 277fa20bd adi_warp_actions_tests, planned +12/-1 plus register, final +4/-0 including register. Follow the Warp From Here map in linked envelopes.
SC-1794 d6dd31afa adi_clip_edit_tests, planned +65/-0 plus register, final +66/-0 including register. Mirror linked modulation when reversing warped audio.
SC-1795 9322d43ef adi_clip_edit_tests, planned +9/-1 plus register, final +10/-1 including register. Keep shared MIDI grooves through Consolidate.
SC-1796 982ce197d adi_material_commands_tests, planned +9/-5 plus register, final +10/-5 including register. Distinguish dry renders under automated groove amount.
SC-1797 6746cecbb adi_note_diff_tests, planned +36/-7 plus register, final +37/-7 including register. Clear variations on ordered note replacement.
SC-1798 e9b4d2213 adi_ui_shell_tests, planned +5/-3 plus register, final +6/-3 including register. Guard the middle stretch handle on one-tick spans.
SC-1799 11cc62af7 adi_ui_shell_tests, planned +51/-25 plus register, final +56/-25 including register. Cancel Note Editor drags and restore marquee selections.
SC-1800 4dfceeed4 adi_ui_shell_tests, planned +22/-9 plus register, final +33/-11 including register. Finish pending MIDI tool previews before Clip View edits.
SC-1801 10ff35cbc adi_ui_shell_tests, planned +1/-1 plus register, final +2/-1 including register. Keep background notes out of Focus mode hit tests.
SC-1802 405e6755a adi_ui_shell_tests, planned +5/-12 plus register, final +7/-12 including register. Resolve velocity marker ties by height and selection.
SC-1803 a52f5d8e8 adi_ui_shell_tests, planned +2/-2 plus register, final +3/-2 including register. Hide MIDI strips while editing envelopes.
SC-1804 c9dc4988b adi_ui_shell_tests, planned +16/-2 plus register, final +17/-2 including register. Keep stepped fields open and close stale editors.
SC-1805 c964853f5 adi_ui_shell_tests, planned +7/-2 plus register, final +8/-2 including register. Place an unwarped split clip's End in its source clock.
SC-1806 d3a572450 adi_ui_shell_tests, planned +161/-31 plus register, final +162/-31 including register. Apply Warp and Warp Mode across selected audio clips.
SC-1807 544df944c adi_ui_shell_tests, planned +20/-18 plus register, final +21/-18 including register. Paint Note Stretch pointers within the stretch strip.
SC-1808 6bd35cee4 adi_ui_shell_tests, planned +5/-5 plus register, final +6/-5 including register. Respect the snap bypass modifier on Trim strokes.
SC-1809 7fcab73ff adi_ui_shell_tests, planned +8/-6 plus register, final +9/-6 including register. Use the shared decimal reader for MIDI Map percentages.
Shared tests dfd6455af +1098/-1. Whole Mac 473 passes, one optional skip. Whole Linux 445 passes, one optional skip, metronome failed then passed 3/3 alone. Merged landing 42, Linux 7/7, both GCC versions 9/9 and Mac 14/14.
Windows ea90a6e58 passed six validators, 18 UI, four export and four plug-in checks. The core build stopped on four warnings about shadowed locals in test_clip_edit.cpp.
SC-1790 and SC-1794 4fd7887f8 adi_clip_edit_tests, test fixture scope +4/-1. Linux passed, both GCC versions passed. Windows core 442 passes, one optional skip and consent failed on concurrent grants. Consent passed 3/3 alone on the same commit.
For win: codex/clips-and-notes at 4fd7887f8 is ready.

## Arrangement clock hand-back · Codex Pro recorder · 1 January 2027
SC-2046 · adi_session_scene_clock_tests · planned +280 / -40, final +180 / -19 including shared Session code. Global return keeps the playing beat, click and 24 PPQN grid while the written map resumes. Stop, seek, loop turn and map edits retire elapsed history. Track return leaves the clock alone.
SC-2047 · adi_session_performance_graph_tests, adi_launch_capture_tests · planned +240 / -30, final +163 / -51. A bounded receipt records a global clock return even without a clip transition. The recorded map, two scene tempos and a later curve survive Undo, Redo and reopen with identical audio.
Both failures reproduced before the fixes on Linux and Mac. Final 51b08249f over 22601b5b5 passed all six changed C++ units with GCC 13.4 and 15.2, Linux whole 446 passed plus optional FFmpeg skipped, Mac 49/49 including all 27 GUI targets, Windows 5 focused 8/8. Windows 8 whole core 444 entries, optional FFmpeg skipped, 6 failures. In place 5 at the identical SHA, adi_session_warp_overlay_delay_tests, adi_sample_preview_tests, adi_auto_fade_renders_tests, adi_progressive_decode_tests, adi_render_queue_tests and adi_ui_document_tests_render each passed three times alone with timeout 1200 (18/18). Windows 8 also passed all 6 validators, 18 window, 4 export and 4 plug-in entries.
For win: codex/arrangement-clock-return at 51b08249f6cd78b0ad9b26932f95cdafe2f24ab7 is ready for landing 42.

## Routing and scene work already joined on landing 42 · Codex Pro recorder · 1 January 2027
SC-724 · adi_track_delete_tests (pluginOutputsFollowDevice) · planned +140 / -10, final +91 / -1 at ff4f92d71.
SC-726 · adi_device_ops_tests (testRackDestinations) · planned +150 / -12, final +68 / -1 at 025310089.
SC-733 · adi_session_ops_tests (clockSceneFollows) · planned +180 / -15, final +105 / -2 at 0d1af702e.
SC-727 · adi_session_scene_clock_tests · planned +310 / -35, final +168 / -9 at 97403a3ab. Global hand-back corrected by SC-2046 and SC-2047 above.
All four commits are ancestors of 22601b5b5. The earlier combined e9d6e818e passed 41 Mac entries including all 27 GUI targets. Its whole Windows run failed adi_session_performance_graph_tests. Both clock suites pass on 51b08249f. Please use the landing 42 work and the correction above. No separate merge of codex/scene-clock-return is needed.

## Undo, text and keyboards · core-3 · 1 January 2027

- SC-1260 (8c54e4e9f) testBuiltinRangeUpgradePreservesFreezeAndHistory and testBuiltinUpgradeAfterCompaction, planned +530, final +568/-16.
- SC-1261 (eb0452169) testUndoPastForkOnOlderBranchKeepsRedoLine, planned +260, final +204/-52.
- SC-1381 (175a6193c) longNonAsciiCollectExport, planned +110, final +118/-5.
- SC-1262 (63c0b03b0) colorDeviceUndo, planned +90, final +58/-10.
- SC-1264 (10f1185a8) pluginWindowStateUndo, planned +75, final +77/-2.
- SC-1263 (1cc72ce87) restoreStateRefusedDuringPlayback, planned +110, final +93/-6.
- SC-1380 (427141a84) tempoField, midiMapMode, clipVolumeCurveVisibility, exportPage and exportAdvanced, planned +145, final +131/-40.
- SC-1382 (2252ec988) exportPage, planned +145, final +131/-12.
- SC-1383 (bf863733f) independentAnalysers, planned +135, final +130/-23.
- SC-1384 (d02cd6b52) computerMidiKeyboard, pluginWindows and arrangementTakeLanes, planned +230, final +226/-39.
- SC-1385 (61eb0eb58) sharedValueSlider, clipViewTime and clipVolumeCurveManyClips, planned +190, final +171/-16.
- SC-1265 (5300f73c8) groupTracks, sendKnobs and testTransientLeafProtection, planned +205, final +178/-19.
- SC-1267 (872074236) midDragUndoCancelsDrag, planned +230, final +206/-0.
- SC-1266 (20d0cec00) testConcurrentBeginRejectedWhileGestureOpen, planned +105, final +100/-4.
- SC-1268 (497cb3342) selectionReconciledAfterRedoAndUndo, planned +180, final +189/-7.
- SC-1386 (4aac6eb3b) highContrastAppearance, planned +35, final +27/-14.
- SC-1387 (cb0e29224) clipViewTime, planned +100, final +93/-7.
- SC-1269 (544fba68b) recordingBlocksHistoryPanelMutations, planned +60, final +52/-0.
- SC-1388 (74f1ef75b) locators, planned +25, final +18/-3.

Counts refer to individual repair commits, including tests and register rows. Merge bd88561b2 includes main b9c064597 and reconciles the two Undo paths, MIDI Learn, key mappings and Export resize. Core already landed with landing 41.

Linux 446/447 and Mac 473/474, zero failures, one optional loudness skip each. Both GCC versions passed all 20 portable units. Windows bd88561b2 passed six validators, 18 window, four export and four plug-in groups. First whole run on this head had four failures in 444 core tests plus the optional skip. Auto Fade Renders, document large, document render and Session Warp Legato each passed three isolated repeats on the identical commit. No timeout changed. On 74f1ef75b Auto Fade Renders also timed out once and passed all three repeats. Physical layouts, tablet, touchpad, monitor switching and an external editor remain manual.

For win: codex/undo-day at 6d7926e75 is ready. Already in main.
For win: codex/undo-day-window at bd88561b2 is ready.

## Document and clip playback · core-3 · 1 January 2027

CLAIMED SC-1810, core-3, 1 January 2027
CLAIMED SC-1811, core-3, 1 January 2027
CLAIMED SC-1812, core-3, 1 January 2027
CLAIMED SC-1813, core-3, 1 January 2027
CLAIMED SC-1814, core-3, 1 January 2027
CLAIMED SC-1815, core-3, 1 January 2027
CLAIMED SC-1816, core-3, 1 January 2027
CLAIMED SC-1817, core-3, 1 January 2027
CLAIMED SC-1818, core-3, 1 January 2027
CLAIMED SC-1819, core-3, 1 January 2027
CLAIMED SC-1820, core-3, 1 January 2027
CLAIMED SC-1821, core-3, 1 January 2027
CLAIMED SC-1822, core-3, 1 January 2027
CLAIMED SC-1823, core-3, 1 January 2027
CLAIMED SC-1824, core-3, 1 January 2027
CLAIMED SC-1825, core-3, 1 January 2027
CLAIMED SC-1826, core-3, 1 January 2027
CLAIMED SC-1827, core-3, 1 January 2027
CLAIMED SC-1828, core-3, 1 January 2027
CLAIMED SC-1829, core-3, 1 January 2027

## Rack defaults and Collect and Export · Codex Pro recorder · 1 January 2027
SC-744 · adi_collect_export_tests (exportRackSwitches) · planned +65 / -5, final +51 / -5. The ZIP snapshot includes current Auto Select switches in both states on staged 1.50 without writing the live song.
SC-750 · adi_ui_document_tests_presets (trackRackDefaults, rackChainPresets) · planned +350 / -20, final +177 / -2. Restore Rack mixer and selector state, Drum Rack pads and sends. Match return tracks by ordinal or refuse an unrepresentable restore. Individual Drum chain Save Preset stays off per ADR-0314.
Tests first on 940800499 showed both defects on Mac. Final d002bbb1b over b9c064597 passed 4/4 focused groups on Windows and Mac, all 27 GUI targets in 44/44 Mac entries, GCC 13.4 and 15.2 on all six changed C++ files, Linux whole 446 passed and optional FFmpeg skipped. Windows 5 whole passed 6 validators, 18 window, 4 export and 4 plug-in entries. Of 444 core entries, optional FFmpeg skipped and two failed. adi_app_control_tests missed the reply for request 5 and adi_progressive_decode_tests failed on concurrent publication. Each passed three times in isolation on the same commit with timeout 1200 (6/6).
For win: codex/rack-defaults-and-export at d002bbb1bfc9e72d8cbd3f1261c66d5814833f11 is ready.

## Mixer, clip launching and Browser · Codex Pro recorder · 1 January 2027
CLAIMED SC-1830, recorder, 2027-01-01 · Stop transport with a prepared clock scene, check overlap with SC-2034. Plan +18 / -6.
CLAIMED SC-1831, recorder, 2027-01-01 · Capture unwarped Session PCM across tempo changes. Plan +18 / -7.
CLAIMED SC-1832, recorder, 2027-01-01 · Protect library entries when a scan root disappears. Plan +45 / -10.
CLAIMED SC-1833, recorder, 2027-01-01 · Preserve distinct names and skip malformed file names during scans. Plan +106 / -25.
CLAIMED SC-1834, recorder, 2027-01-01 · Restore Scene Follow after Stop All or Stop Track. Plan +19 / -6.
CLAIMED SC-1835, recorder, 2027-01-01 · Keep quantized Legato handover at a scene boundary. Plan +6 / -4.
CLAIMED SC-1836, recorder, 2027-01-01 · Cancel Follow and Repeat on a deleted clip. Plan +17 / -8.
CLAIMED SC-1837, recorder, 2027-01-01 · Capture held controllers on instrument tracks. Plan +5 / -2.
CLAIMED SC-1838, recorder, 2027-01-01 · Keep pending clip region edits after Capture and Insert Scene. Plan +7 / -2.
CLAIMED SC-1839, recorder, 2027-01-01 · Honor input monitoring and arm state during solo. Plan +110 / -18.
CLAIMED SC-1840, recorder, 2027-01-01 · Verify Browser publication path hashing on the supported compilers. Plan +10 / -1.
CLAIMED SC-1841, recorder, 2027-01-01 · End invalid Mixer drags, preserve surviving sends. Plan +109 / -12.
CLAIMED SC-1842, recorder, 2027-01-01 · Keep dragged Mixer strips and sliders stable during layout changes. Plan +87 / -39.
CLAIMED SC-1843, recorder, 2027-01-01 · Stop hidden or obsolete Browser auditions. Plan +35 / -7.
CLAIMED SC-1844, recorder, 2027-01-01 · Preserve shell and UTF-8 plug-in identity during Browser drags. Plan +32 / -9.
CLAIMED SC-1845, recorder, 2027-01-01 · Respect grouped return boundaries for Drum returns. Plan +85 / -21.
CLAIMED SC-1846, recorder, 2027-01-01 · Initialize mixer sends on asynchronous instrument load. Plan +23 / -12.
CLAIMED SC-1847, recorder, 2027-01-01 · Prepare silent sends for new tracks and groups. Plan +70 / -8.
CLAIMED SC-1848, recorder, 2027-01-01 · Locate restored Places by configured root. Plan +14 / -7.
CLAIMED SC-1849, recorder, 2027-01-01 · Preserve search and refresh scan notices. Plan +18 / -7.
Shared regression tests planned +1250 / -35. Only proven defects need a repair.

## Freeze preparation · core-4 · 2 January 2027

CLAIMED SC-2060, core-4, 2 January 2027 · preparing Freeze on Windows · planned +60/-8 including tests

### Plug-in automation feedback and parameter restart · checker · 2027-01-02

SC-721 · testAnEchoDoesNotBecomeAnEdit, testOverrideAndReenable and editorAndAutomationFollow. Plan +90 tests and +35 implementation. Final +94 tests and +62/-12 implementation. Only active lanes filter feedback. A gesture still reaches the processor. Preview publications, restart, writing and re-enable also update the marks.
SC-723 · testRescanAllPreservesIndicesAndClearKeepsTheLane. Plan +55 tests and +20 implementation. Final +45/-3 tests and +14/-5 implementation. Read the requested CLAP list between deactivate and activate, keep existing indices and append new IDs. No format changes.

For win: codex/sc721-automation-echo at 38d188ac852300c5057c3a2ee580bc9b2cf8d7cf is ready for landing 44 under the isolated rerun and merge rules. Main 7b85aa81b merged. Only the register conflicted. Identical source and test changes before and after the merge. The merged head passed all six validators, 11 focused core, 1 UI, 4 plug and 24 extra GUI tests.

The tests failed first at 5a7ddfe8a. Full runs on dd03d1774 before the main merge. Mac 473 passed and one optional skip. Linux 445 passed, one optional skip and metronome_clicks failed to start playback, then passed alone in 40.52, 34.50 and 37.03 seconds. GNU 15 full core build and GNU 13 syntax checks passed. Windows full core had two failures in 444. Freeze preparation stalled at 30 seconds in auto_fade_renders and consent dropped a concurrent approval. The shared slot was reused before the final status was read. Rechecked the two suites plus all UI 18/18, export 4/4 and plug 4/4 on the same commit. Three further isolated passes each, auto_fade_renders in 13.99, 13.61 and 13.68 seconds, consent in 0.68, 0.58 and 0.62 seconds. Extra GUI 24/24.

Merge note for J337 and SC-723. The parameter list must stay protected while the device restarts. Avoid a nested ReactivationGate::Hold that opens the gate before activate. Keep the existing outer hold across prepare and use a single hold for a standalone rescan.

## Mixer, Session launches and Browser · Codex Pro recorder · 2 January 2027

SC-1830 · adi_session_scene_clock_tests · planned +18/-6, final +0/-0 · c53c0c5a9, 72b3ffa49.
SC-1831 · adi_session_performance_capture_tests · planned +18/-7, final +0/-0 · b7e58778b, 72b3ffa49.
SC-1832 · adi_library_tests / vanishedRootFailsWithoutMarkingMissing · planned +45/-10, final +124/-22 shared 1832–33 · dd8c93aa6.
SC-1833 · adi_library_tests / names · planned +106/-25, final +124/-22 shared 1832–33 · dd8c93aa6, 7691167da.
SC-1834 · adi_launcher_tests / sceneFollowRecoversAfterStop · planned +19/-6, final +23/-7 shared 1834–36, 1838 · e28a3b97f.
SC-1835 · adi_launcher_tests / quantizedSceneLaunchLongLegatoCue · planned +6/-4, final +23/-7 shared 1834–36, 1838 · e28a3b97f.
SC-1836 · adi_launcher_tests / deletedPlayingClipCancelsFollowAndRepeat · planned +17/-8, final +23/-7 shared 1834–36, 1838 · e28a3b97f.
SC-1837 · adi_session_performance_capture_tests / instrumentTrackHeldControllerCapture · planned +5/-2, final +1/-1 · a81982d0f.
SC-1838 · adi_launcher_tests / captureRetargetPreservesPendingRegionEdit · planned +7/-2, final +23/-7 shared 1834–36, 1838 · e28a3b97f.
SC-1839 · adi_mixer_tests / testHearing · planned +110/-18, final +93/-43 · 7a8176b6a.
SC-1840 · adi_browser_sample_query_tests · planned +10/-1, final +0/-0 · 72b3ffa49.
SC-1841 · multiTrackSendDrag · planned +109/-12, final +141/-55 shared 1841–42, 1846 · f019d2a35, 9092cfee6.
SC-1842 · rackMixer, plainRackDrag · planned +87/-39, final +141/-55 shared 1841–42, 1846 · f019d2a35, 7691167da, 9092cfee6.
SC-1843 · browserPreview · planned +35/-7, final +55/-11 shared 1843–44, 1848–49 · 21e3d8a0d.
SC-1844 · browserDevices · planned +32/-9, final +55/-11 shared 1843–44, 1848–49 · 21e3d8a0d.
SC-1845 · adi_device_ops_tests / testDrumEdits, adi_mixer_tests / testSoloAcrossSends, drumEditor · planned +85/-21, final +53/-10 · 994721fa6, 7691167da.
SC-1846 · sendKnobs · planned +23/-12, final +141/-55 shared 1841–42, 1846 · f019d2a35, 9092cfee6.
SC-1847 · firstSendDragHeard, returnInGroup · planned +70/-8, final +39/-7 · 74daebc71, 859da374b.
SC-1848 · browserMissingPlace · planned +14/-7, final +55/-11 shared 1843–44, 1848–49 · 21e3d8a0d.
SC-1849 · browserPlaceScan · planned +18/-7, final +55/-11 shared 1843–44, 1848–49 · 21e3d8a0d.

Rows sharing a repair show the same group total. Shared tests planned +1250/-35, final +965/-0. Total against landing 42 is +529/-156 in source and +25/-0 in the register, plus tests.
SC-1830 and SC-1831 are covered by SC-2034 and SC-756. Both new regression cases passed on the landing changes. SC-1840 compiled on all three platforms, so the proposed path hash replacement was dropped.

Windows 7691167da passed 6 validators, 443 core, 18 UI, 4 export and 4 plug-in checks. Linux 7691167da passed 446 core tests. After merging main 7b85aa81b, Windows 9092cfee6 passed 6 validators, 19 core and all 9 UI shell parts. Mac 9092cfee6 passed 473 tests, including all 27 GUI targets. Each full run skipped only the optional FFmpeg test. GCC 13.4 and 15.2 each compiled all 15 changed core and test translation units with warnings as errors on both commits.

For win: codex/mixer-launch-browser at 9092cfee6039d5e3e543d612adc756e57bfb07dc is ready.

## Sample instruments and Settings · Codex Pro recorder · 2 January 2027

CLAIMED SC-1850, recorder, 2027-01-02 · Resolve Drum Pad hot-swap ownership through racks. Plan +5 / -4.
CLAIMED SC-1851, recorder, 2027-01-02 · Forward live channel expression through Rack Gate. Plan +4 / -2.
CLAIMED SC-1852, recorder, 2027-01-02 · Deliver each sample state edit once. Plan +27 / -30.
CLAIMED SC-1853, recorder, 2027-01-02 · Apply On Drum Rack defaults to dropped pads. Plan +50 / -10.
CLAIMED SC-1854, recorder, 2027-01-02 · Check locks and Freeze before storing edited samples. Plan +35 / -8.
CLAIMED SC-1855, recorder, 2027-01-02 · Check locks and Freeze before device insertion. Plan +5 / -1.
CLAIMED SC-1856, recorder, 2027-01-02 · Keep Sampler gains aligned and silence bank voices on reset. Plan +55 / -15.
CLAIMED SC-1857, recorder, 2027-01-02 · Show live controls in Settings Find. Plan +125 / -35.
CLAIMED SC-1858, recorder, 2027-01-02 · Restore live audio defaults. Plan +47 / -9.
CLAIMED SC-1859, recorder, 2027-01-02 · Show the open audio input. Plan +12 / -6.
CLAIMED SC-1860, recorder, 2027-01-02 · Restore input after a failed output-only change. Plan +20 / -5.
CLAIMED SC-1861, recorder, 2027-01-02 · Allow supported Browser racks on pads and returns. Plan +10 / -5.
CLAIMED SC-1862, recorder, 2027-01-02 · Route nested single-axis card gestures. Plan +6 / -5.
CLAIMED SC-1863, recorder, 2027-01-02 · Edit integer Sampler controls and label slice values. Plan +32 / -10.
CLAIMED SC-1864, recorder, 2027-01-02 · Refresh the Settings theme after restoring defaults. Plan +8 / -2.
Shared regression tests planned +575 / -12. Keep only demonstrated fixes.

## Scene Follow Actions with tempo and meter · Codex Pro inspector · 2 January 2027

The ten rows shared a plan of 650 source and 650 test lines. Final counts below give source / test lines added and still present, excluding the merged work. Each shared line counts once, including the common clock and test fixture under SC-2051. Total 452 / 435.

- SC-2050 · clockSceneFollows · scene edits and history · 2 / 17
- SC-2051 · followBoundaries · prepared clock and sample boundaries · 231 / 95
- SC-2052 · followShort and followLong · repeated launches and rounding · 78 / 47
- SC-2053 · followSelection and followTargets · both choices and target order · 2 / 29
- SC-2054 · followExternal · external tempo and scene meter · 4 / 2
- SC-2055 · followEdit, followUndo and followChanged · pending launch after an edit · 21 / 38
- SC-2056 · captureFollowClock · recorded clock and offline samples · 17 / 94
- SC-2057 · followStopTransport, followStopAll and followHandBack · cancel or return · 15 / 39
- SC-2058 · followLate · clock update after a pinned callback · 33 / 38
- SC-2059 · warpedFollowClock · destination tempo and outgoing tails · 49 / 36

Full runs at 127bdbad6 with warnings as errors passed on Windows and Linux. Windows passed six validators, 443 core tests, 18 UI suites, four export and four plug-in suites, plus the remaining 24 GUI targets for all 27 applicable targets. Linux GCC 15.2 passed 446 of 447. Both systems skipped adi_loudness_ffmpeg_tests. The Windows run lacked ffmpeg on PATH. GCC 13 compiled the ten changed translation units with warnings as errors.

On e61869818 after merging landing 42, Windows passed the six validators and 22 focused tests, including the separate adi_session_tests. Linux passed all four focused suites (session_ops, session_scene_clock, session_performance_graph and warp_launch). GCC 13 again compiled the ten changed translation units with warnings as errors.

For win: codex/follow-scene-clock at e61869818dcec09f0cd308ff7573dfdadb850674 is ready

## Window tests under AddressSanitizer · Codex Pro inspector · 2 January 2027

- K17l · ADI window regression check for SC-1865 · no line budget assigned. Added 100 lines to the workflow, validator and landing tools and 46 to their tests. Removed 13 and 18 respectively. No DAW source changed.
- GUI memory check runs the nine shell and seven document parts on Ubuntu for full-ci, main and dispatch under the existing changes rule. A full landing or a prior run used as proof needs this result as well as the three shells.
- Historical workflow dispatch on the trial branch. [Before the repair](https://github.com/arieladi/Adi/actions/runs/53235223085) only adi_ui_shell_tests_browser failed. [After the repair](https://github.com/arieladi/Adi/actions/runs/53235249542) all 16 passed. UBSan stopped the repaired reference too, so this job uses ASan alone. Removed the trial branch.
- At 5c1817f51 on main 7b85aa81b, validate_ci passed 11 sections, test_land_checks 305 and test_already_proven 129. Windows slot 4 all passed with six validators, 444 core, 18 window, four export and four plug-in tests listed. The other 24 GUI targets passed. Linux debug-all listed 447 with zero failures. Both systems skipped adi_loudness_ffmpeg_tests.

For win: codex/window-memory-check at 5c1817f516f8b75eacb5c7ecd592b17111948fe6 is ready

## Devices, pitch editing and displays · Codex Pro inspector · 2 January 2027

CLAIMED SC-1925, inspector, 2027-01-02
CLAIMED SC-1926, inspector, 2027-01-02
CLAIMED SC-1927, inspector, 2027-01-02
CLAIMED SC-1928, inspector, 2027-01-02
CLAIMED SC-1929, inspector, 2027-01-02
CLAIMED SC-1930, inspector, 2027-01-02
CLAIMED SC-1931, inspector, 2027-01-02
CLAIMED SC-1932, inspector, 2027-01-02
CLAIMED SC-1933, inspector, 2027-01-02
CLAIMED SC-1934, inspector, 2027-01-02
CLAIMED SC-1935, inspector, 2027-01-02
CLAIMED SC-1936, inspector, 2027-01-02
CLAIMED SC-1937, inspector, 2027-01-02
CLAIMED SC-1938, inspector, 2027-01-02
CLAIMED SC-1939, inspector, 2027-01-02
CLAIMED SC-1940, inspector, 2027-01-02
CLAIMED SC-1941, inspector, 2027-01-02
CLAIMED SC-1942, inspector, 2027-01-02
CLAIMED SC-1943, inspector, 2027-01-02
CLAIMED SC-1944, inspector, 2027-01-02

## Controls, floating windows and plug-in scanning · core-2 · 2027-01-02

CLAIMED SC-1945, core-2, 2027-01-02 (planned +27/-12 plus shared tests and register)
CLAIMED SC-1946, core-2, 2027-01-02 (planned +3/-0 plus shared tests and register)
CLAIMED SC-1947, core-2, 2027-01-02 (planned +9/-11 plus shared tests and register)
CLAIMED SC-1948, core-2, 2027-01-02 (planned +24/-13 plus shared tests and register)
CLAIMED SC-1949, core-2, 2027-01-02 (planned +4/-2 plus shared tests and register)
CLAIMED SC-1950, core-2, 2027-01-02 (planned +22/-1 plus shared tests and register)
CLAIMED SC-1951, core-2, 2027-01-02 (planned +30/-1 plus shared tests and register)
CLAIMED SC-1952, core-2, 2027-01-02 (planned +25/-17 plus shared tests and register)
CLAIMED SC-1953, core-2, 2027-01-02 (planned +25/-4 plus shared tests and register)
CLAIMED SC-1954, core-2, 2027-01-02 (planned +9/-2 plus shared tests and register)
CLAIMED SC-1955, core-2, 2027-01-02 (planned +1/-0 plus shared tests and register)
CLAIMED SC-1956, core-2, 2027-01-02 (planned +12/-0 plus shared tests and register)

## Sample instruments and Settings · Codex Pro recorder · 2 January 2027

SC-1850 · dropSampleInstrument · planned +5/-4, final +12/-29 · 99d975192.
SC-1851 · testRackGateLiveExpression · planned +4/-2, final +12/-29 · 99d975192.
SC-1852 · dropSampleInstrument and documentLifetime · planned +27/-30, final +12/-29 · 99d975192.
SC-1853 · dropSampleInstrument · planned +50/-10, final +66/-30 · ca6b932ec.
SC-1854 · assignmentAndPlayback · planned +35/-8, final +66/-30 · ca6b932ec.
SC-1855 · builtinInstrumentPlacement · planned +5/-1, final +66/-30 · ca6b932ec.
SC-1856 · adi_sampler_tests · planned +55/-15, final +37/-10 · c748b95b9.
SC-1857 · linuxBackendChooser and userShortcuts · planned +125/-35, final +78/-69 · 770dcd187.
SC-1858 · audioRestoreDefaults · planned +47/-9, final +0/-0 · 2ccb96f8b (SC-1025), test 770dcd187.
SC-1859 · combinedAudioInputName · planned +12/-6, final +19/-4 · 562c38655.
SC-1860 · noAudioDeviceGuardsAndOutputNoDevice · planned +20/-5, final +19/-4 · 562c38655.
SC-1861 · drumPadSample and drumEditor · planned +10/-5, final +4/-2 · fb0829148.
SC-1862 · builtinPanelWithoutConfigure · planned +6/-5, final +20/-8 · 46a326489.
SC-1863 · oneShotTile · planned +32/-10, final +20/-8 · 46a326489.
SC-1864 · highContrastAppearance · planned +8/-2, final +78/-69 · 770dcd187.

Rows sharing a repair show the same source group total. Shared tests planned +575/-12, final +467/-10. Total against 7b85aa81b is +236/-152 in source and +20/-0 in the register, plus tests.
The test-only commit 43dc3d157 failed in 5 core and 6 window suites on Windows. The Mac also failed appearance and the separate Shortcuts check in Arrangement. SC-1858 was a fixture error. SC-1025 already applies live audio defaults via the application callback. The existing test now checks the device manager buffer size too.
46a326489 passed 14 focused Windows and 15 focused Mac checks. Windows place 5 passed 6 validators, 443 core, 18 window, 4 export and 4 plug-in checks. Mac passed 473 tests including all 27 GUI targets. Linux passed 446 tests. Each full run skipped only the optional FFmpeg loudness test. GCC 13.4 and 15.2 each compiled all 11 changed core and test translation units with warnings as errors.

For win: codex/instruments-and-settings at 46a3264894427087f2af6fb1a499c52273e6b2f9 is ready.

## Recording MIDI and playing on stage · core-2 · 2027-01-02

CLAIMED SC-1500, core-2, 2027-01-02 (planned +279/-21 plus register)
CLAIMED SC-1280, core-2, 2027-01-02 (planned +53/-8 plus register)
CLAIMED SC-1281, core-2, 2027-01-02 (planned +142/-6 plus register)
CLAIMED SC-1282, core-2, 2027-01-02 (planned +118/-3 plus register)
CLAIMED SC-1283, core-2, 2027-01-02 (planned +441/-47 plus register)
CLAIMED SC-1284, core-2, 2027-01-02 (planned +68/-0 plus register)
CLAIMED SC-1285, core-2, 2027-01-02 (planned +253/-16 plus register)
CLAIMED SC-1286, core-2, 2027-01-02 (planned +203/-16 plus register)
CLAIMED SC-1287, core-2, 2027-01-02 (planned +75/-2 plus register)
CLAIMED SC-1505, core-2, 2027-01-02 (planned +4/-3 plus register)
CLAIMED SC-1290, core-2, 2027-01-02 (planned +114/-19 plus register)
CLAIMED SC-1291, core-2, 2027-01-02 (planned +105/-0 plus register)
CLAIMED SC-1292, core-2, 2027-01-02 (planned +54/-0 plus register)
CLAIMED SC-1293, core-2, 2027-01-02 (planned +136/-4 plus register)
CLAIMED SC-1294, core-2, 2027-01-02 (planned +33/-0 plus register)
CLAIMED SC-1295, core-2, 2027-01-02 (planned +70/-1 plus register)
CLAIMED SC-1502, core-2, 2027-01-02 (planned +136/-15 plus register)
CLAIMED SC-1501, core-2, 2027-01-02 (planned +75/-6 plus register)
CLAIMED SC-1288, core-2, 2027-01-02 (planned +118/-6 plus register)
CLAIMED SC-1289, core-2, 2027-01-02 (planned +30/-0 plus register)
CLAIMED SC-1503, core-2, 2027-01-02 (planned +41/-7 plus register)
CLAIMED SC-1504, core-2, 2027-01-02 (planned +26/-6 plus register)

### MIDI tools, external gear and meters · checker · 2027-01-02

CLAIMED SC-1520, checker, 2027-01-02 (planned +67/-3 plus register)
CLAIMED SC-1521, checker, 2027-01-02 (planned +60/-19 plus register)
CLAIMED SC-1420, checker, 2027-01-02 (planned +159/-7 plus register)
CLAIMED SC-1422, checker, 2027-01-02 (planned +119/-6 plus register)
CLAIMED SC-1423, checker, 2027-01-02 (planned +177/-13 plus register)
CLAIMED SC-1440, checker, 2027-01-02 (planned +86/-5 plus register)
CLAIMED SC-1441, checker, 2027-01-02 (planned +53/-3 plus register)
CLAIMED SC-1443, checker, 2027-01-02 (planned +18/-1 plus register)
CLAIMED SC-1424, checker, 2027-01-02 (planned +57/-1 plus register)
CLAIMED SC-1444, checker, 2027-01-02 (planned +66/-1 plus register)
CLAIMED SC-1445, checker, 2027-01-02 (planned +25/-2 plus register)
CLAIMED SC-1446, checker, 2027-01-02 (planned +17/-1 plus register)
CLAIMED SC-1421, checker, 2027-01-02 (planned +135/-3 plus register)
CLAIMED SC-1442, checker, 2027-01-02 (planned +186/-34 plus register)
CLAIMED SC-1524, checker, 2027-01-02 (planned +380/-32 plus register)
CLAIMED SC-1525, checker, 2027-01-02 (planned +129/-28 plus register)
CLAIMED SC-1522, checker, 2027-01-02 (planned +45/-9 plus register)
CLAIMED SC-1523, checker, 2027-01-02 (planned +25/-11 plus register)
CLAIMED SC-1425, checker, 2027-01-02 (planned +46/-2 plus register)
CLAIMED SC-1426, checker, 2027-01-02 (planned +122/-10 plus register)
CLAIMED SC-1447, checker, 2027-01-02 (planned +90/-1 plus register)
CLAIMED SC-1526, checker, 2027-01-02 (planned +18/-3 plus register)
CLAIMED SC-1527, checker, 2027-01-02 (planned +27/-0 plus register)

## Document edits and warped playback · core-3 · 2 January 2027

The shared test commit 3fc018a33 was planned at +1712/−2 and finished at +1764/−3, including the network-folder test hook. The lines below count each repair separately. The register adds twenty checks and a five-line heading.

SC-1810 · renderClipFadesKeepsModulationAndGroove · planned +29/−0 · final +29/−0 · eafc6b78c.
SC-1811 · testPreparedLoopTempoSlowdown · planned +1/−1 · final +1/−1 · 6debe53ef.
SC-1812 · beatsTransposeModulationAcrossTempo · planned +92/−0 · final +103/−5 · 1799e12c2.
SC-1813 · nativeModesAndOnsets · planned +2/−0 · final +2/−0 · 40caa6862.
SC-1814 · adi_pitch_playback_tests (modulated Warp comparison) · planned +8/−4 · final +8/−4 · eafc6b78c.
SC-1815 · preparedLapRetainedFades · planned +5/−7 · final +5/−7 · eafc6b78c.
SC-1816 · hotSwapPresetClearsStaleParams · planned +5/−0 · final +5/−0 · 0ce7b9808.
SC-1817 · testComplexProModulatedFormants, audioClipModulation · planned +9/−4 · final +9/−4 · 6debe53ef.
SC-1818 · beatsPingPongTurnaround · planned +2/−2 · final +2/−2 · 40caa6862.
SC-1819 · beatsPreserveBarResidentAndInvalidation · planned +29/−3 · final +29/−3 · 1fd51d9b3.
SC-1820 · testSteadyLoopNoDrift · planned +10/−3 · final +13/−3 · 6debe53ef.
SC-1821 · autoGainStageGuardsAndLiveState · planned +25/−3 · final +25/−3 · d955f5353.
SC-1822 · trackRenderUnfreezeFlattenHistoryGuards · planned +35/−0 · final +35/−0 · d955f5353.
SC-1823 · collectAndRelinkRespectActiveJobsAndExport · planned +37/−0 · final +37/−0 · d955f5353.
SC-1824 · stopRecordingSettlesHeldSurfaceGesture · planned +45/−17 · final +49/−19 · 9935dab08.
SC-1825 · refusedDeviceCutAndHotSwapKeepHistoryClean · planned +72/−3 · final +96/−11 · 0ce7b9808.
SC-1826 · documentSnapshotSaveRecordAndCaptureMidiGuards · planned +44/−1 · final +44/−1 · d955f5353.
SC-1827 · pagedLaunchSlotsVerifyNetworkMedia · planned +2/−0 · final +2/−0 · 1fd51d9b3.
SC-1828 · trackRenderMenu · planned +1/−1 · final +1/−1 · 5e8a3432a.
SC-1829 · runExportDoorsProbe · planned +4/−0 · final +4/−0 · 5e8a3432a.

Linux on da98a6805 passed 446 of 447 tests with one skipped loudness reference. The full Mac run on 5e8a3432a passed 473 of 474 with the same skip. After merging landing 42, all 59 focused Mac checks passed. GCC 13 and 15 each compiled all 14 changed portable units with warnings as errors on both revisions.

Windows on da98a6805 passed 6 validators, 18 window tests, 4 Export tests and 4 plug-in tests. The full core run had 440 passes, one skipped loudness reference and three failures in 444 entries. The failures were adi_ui_document_tests_large (automation during Bounce and Freeze), adi_ui_document_tests_render (render stalls) and adi_consent_tests (concurrent approvals). Each failed suite then passed three consecutive isolated runs on da98a6805, nine verified passes in total.

For win: codex/document-and-warp at da98a6805f54f74abd2b9f0dced9b62f6e9d218e is ready.

## Settings that work · recorder · 2027-01-02

CLAIMED SC-2061, recorder, 2027-01-02
CLAIMED SC-2062, recorder, 2027-01-02
CLAIMED SC-2063, recorder, 2027-01-02
CLAIMED SC-2064, recorder, 2027-01-02
CLAIMED SC-2065, recorder, 2027-01-02
CLAIMED SC-2066, recorder, 2027-01-02
CLAIMED SC-2067, recorder, 2027-01-02
CLAIMED SC-2068, recorder, 2027-01-02
CLAIMED SC-2069, recorder, 2027-01-02
CLAIMED SC-2070, recorder, 2027-01-02

## MIDI and Key Map · core-1 · 2 January 2027
CLAIMED SC-2071, core-1, 2 January 2027. Plan 360 lines on codex/map-everything. MIDI input resolution and relative modes, manual inventory.
CLAIMED SC-2072, core-1, 2 January 2027. Plan 410 lines on codex/map-everything. Stored note ranges, key and high-resolution sources.
CLAIMED SC-2073, core-1, 2 January 2027. Plan 380 lines on codex/map-everything. Mapping browser, range and mode editing.
CLAIMED SC-2074, core-1, 2 January 2027. Plan 340 lines on codex/map-everything. Keyboard learn, dispatch and held inputs.
CLAIMED SC-2075, core-1, 2 January 2027. Plan 260 lines on codex/map-everything. Mixer and crossfader targets.
CLAIMED SC-2076, core-1, 2 January 2027. Plan 390 lines on codex/map-everything. Session slots and scenes.
CLAIMED SC-2077, core-1, 2 January 2027. Plan 300 lines on codex/map-everything. Relative Session navigation and stops.
CLAIMED SC-2078, core-1, 2 January 2027. Plan 510 lines on codex/map-everything. Clip View mappings.
CLAIMED SC-2079, core-1, 2 January 2027. Plan 350 lines on codex/map-everything. Copy, duplicate, delete, Collect and old songs.
CLAIMED SC-2080, core-1, 2 January 2027. Plan 260 lines on codex/map-everything. Recording, override, held controls and integration.
QUESTION FOR WIN: reserve a schema minor for SC-2072 if needed for controller_maps note_low and note_high (nullable MIDI note bounds, msg_num remains root). May I extend the existing protocol/msg_type/mode vocabulary for computer keys, 14-bit CC, relative variants and momentary, plus scene targets and track slot:<scene id> parameters? Existing columns otherwise suffice. No schema change until your reply.
