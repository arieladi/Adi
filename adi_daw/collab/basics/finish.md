# Finish queue

Code is on `basics/finish-chain`, based on `origin/main` at `21e5aaab6637ca905edcdedcf6abc94c8e0b62eb`. Win reviews and lands the chain. The cumulative proof head is `b732dfd3b741b95b2d123c92100bf29a5c5695aa`.

| Row | Source | Integrated change | Commit |
| --- | --- | --- | --- |
| SC-450 | `basics/test-chain-2` `d4ff06904`; Test and Integrate logs | Undo and Redo arrows, command state and Info text. Preserve main's plug-in editor Undo path and render polling. The fixture now checks editor-open and editor-closed arrow state. | `84070f8e0` |
| SC-236 | `basics/midi-chain` `9d0446547`, `88a7e95b7`, `31f65c04c`; MIDI log | Legato extends the final notes to the range end, loop end or unlooped End marker. Refresh the shell fixture after deleting the middle note and check the Undo step. | `6ffafe90d` |
| SC-237 | `basics/midi-chain` `9d0446547` | Fold follows the editor into the next MIDI clip and uses that clip's pitches. | `b3ab2ef4e` |
| SC-232 | `basics/midi-chain` `0e0b34eb3`; Wincheck log | Persist default-on Chase MIDI Notes (ADR-0203 d21). Append command 29088, extend the stable-name and title tables, order check and three keymaps. Preserve Session playback and adjust Arrangement chase. Rename the shadowed test variable from the Wincheck report, and rely on main's existing `/bigobj` for ProjectDocument. | `7fbe3ce73` |
| SC-233 | `basics/midi-chain` `b193251fa` | Use note onsets in the edited clip's selected time. Copy preserves offsets from the start; Duplicate advances the range. | `17ea99da1` |
| SC-189 | `basics/sc-374-held-mode-keys` `61faeea59`; Edit log | Drop one clip in the existing below-track target to create a track and clone its device chain. Capture live plug-in state first. Preserve move identity, remap envelopes and retain audio aliases. The mouse fixture checks move, copy and Undo. | `e8bd21e03` |
| SC-363 | `d3022a429` | Set or clear Song Start from a locator or loop brace. Exercise both menus while retaining main's locator, recording and playback behavior. | `710a9b77c` |
| SC-365 | `c742cf668`, `e37f58321` | Give locator labels the saved colour and use main's existing multi-row palette. Check the selected swatch, persisted colour and Undo. | `8c8bdc540` |
| SC-371 | `8f65cd9e8`, `5f51a7d20`; main `05b5fefa3` | Main already selects locators with mappable Previous and Next commands and tests Delete. The Live 12 reading in SC-371 specifies no default keys, so main's IDs and bindings stand. | Main |
| SC-372 | `6725df556`, `a823ea400`, `83c760568`, `d216c17a2` | Menu and Shift+F10 open the selection's menu. Escape cancels a drag before moving focus to a track title. Main's Left and Right folding stays in place. Clip Panels is command 29089. Keep existing field editors and the context-menu hook in the software peer regression. | `82a9343ee` |
| SC-373 | `26f2d2d06`, `cab383214` | Ctrl+Space on PC and Option+Space on Mac play the selection to its exact end. Preserve main's loop and punch handling, Session handover, async Warp priming and render admission. Keep the existing Count-In reset call unambiguous. The graph probe checks the boundary inside a buffer. | `796f77ad1` |
| SC-374 | `0b1ac69a3` | Holding A restores the prior Automation Mode after release. A short tap keeps the new state. Main's held B path already restores Draw and Trim. | `9b51da28b` |
| SC-188 | `basics/sc-188-latest-clipboard` `cf5b9e1f8`, `61b85200f` | The latest successful clip, time, track, envelope, note or device copy owns Paste. A refused note Cut keeps the previous copy, and SC-233 still works on a time selection. The Device View fixture covers both directions of copy ownership. | `ded61b973` |
| SC-169 | `basics/sc-169-pre-upgrade-copy` `39241218d`; ADR-0258 d9 and ADR-0278 d9/d16 | Compare the pre-upgrade reader and writer to the leased file at open, snapshot and publication. Preserve commit-only WAL reads and main's copy-before-DDL migration. The replaced-file probes use a real schema 1.23 song and exercise the 1.24 fade boundary. | `135064d7d` |
| SC-252 | `basics/sc-252-empty-candidate` `501e5999f`; Routing log | Archive overwritten concrete audio aliases independently of the original. Check the main lane, archived audio, Undo and Redo. | `e0a6138f1` |
| SC-253 | `e6d1d5bef`, `4d2d33508`, `7b850adb0`, `377a0ab43`, `0614f17dd` | Header Delete targets only its take lane, including on repeat. Restore the count and Insert controls, match their painted hit areas, and register Show and Insert aliases at IDs 29091–29092. The empty-lane guard extends main's implementation and the mapped key explains the refusal. | `e30414741` |
| SC-261 | `f26e1d35a`, `e01a309be`, `27a88fde7`, `98435aa65` | Revalidate Main and Cue menu selections against the current hardware. Route compatible selected Audio To tracks in one checked edit. Use pointer traversal in the published Cue control batch. Main already carries the physical-channel policy (`25c80ab59`) and pointer traversal in both Cue voice loops (`100e74e36`). | `3173d9d11` |
| SC-269 | `basics/sc-269-main-candidate` `92a071309` | Retain compensation history on routes excluded during Resampling. Check precision and exclusion transitions. | `c64bfd1ea` |
| SC-276 | `basics/sc-276-monitor-candidate` `30c8780f2`, `038ac1f4d` | Hold the MIDI input snapshot through enqueue so retirement cannot race the transfer. Main already implements the Auto-monitor raw-pointer search (`846bfa5bc`). | `677dd6956` |
| SC-404 | `basics/sc-404-main-epoch-candidate` `98b49cb04`, `0316a5812` | Retry failed note-off and pedal releases on the exact output before fresh packets. Pin the feed epoch for a whole block. Fake outputs cover reconnects and equal display names. | `b732dfd3b` |

Main already carries the SC-186 fragment repair (`fcae7a1bd`), SC-187 Insert Silence prompt (`c6c708645`), and SC-354 Add Locator behavior. SC-447 `9c9947fbf` stays outside the chain because ADR-0271 d13–d14 rules that a measured gap is written and the take continues. The SC-27 MIDI loop-recording commits stay outside this pass because main carries MIDI loop recording under ADR-0272 d4.

## Proof

- The current Linux GCC Debug build registers 387 headless suites with Pd, WTS-01 and the agent helper enabled. Full CTest and the separate JUCE shell run are building at the cumulative head. A registered count is not a pass count. Eight focused suites passed in 16.52 seconds, 2,777 checks in total and zero failures. Migration 474, Cue 302, graph 291, recording 416, MIDI clips 763, transport 66, window state 207, note edits 258. The remaining two changes at this head touch only JUCE sources outside the headless build, so all eight executables match the current head's inputs.
- [Step 7 UI, cumulative head](https://github.com/arieladi/Adi/actions/runs/46728035892) and [DAW CI, cumulative head](https://github.com/arieladi/Adi/actions/runs/46728044499) were dispatched for the same SHA. Read the Windows `ADI_WERROR=ON` GUI job and both Linux results before requesting a PR.
- The earlier SC-450 head `aede83de7` passed the 27 Linux Step 7 UI suites. [Linux job](https://github.com/arieladi/Adi/actions/runs/46722589631/job/142911877427)
- [First SC-450 Windows job](https://github.com/arieladi/Adi/actions/runs/46722589631/job/142911877198) failed at build, with zero suites run. The GitHub API reported exit 2. The redirected compiler log was blocked in Cloud. A shadowing name in the new code and the separately documented SC-232 test shadowing name were corrected in the current chain. The first run alone does not identify the Windows compiler diagnostic.
- Linux compiler preflights passed the integrated Session, transport, ProjectDocument, track image, store, project files, migration and recording test translation units. The earlier UI preflight caught a duplicate declaration in SC-372 and the migration fixture's deduced return type. Both were corrected. The integrated arrangement, clip editor, app and shell fixture then passed their individual preflights before the last routing changes.
- Cloud setup smoke on the original SC-450 head created and opened a schema 1.24 project and reported 28 integrity checks, zero errors and zero warnings. The Node helper ran 15/15. The schema, op, layout, CI and parity validators passed.

## For win

- SC-372. Verify the physical Menu key on hardware. The software-peer fixture exercises the key state and the Shift+F10 route.

- SC-232. The MIDI log places the command beside Delay Compensation provisionally. Check Live 12's Options menu order and chase-off behavior at a loop wrap when the reference installation is available.
- SC-253. This chain preserves main's combined Automation and take lane display. The Routing log asks whether Live's exit from Automation Mode on Show/Insert should supersede it.
- SC-269. The candidate restores compensation history across the excluded route. The Routing log separately identifies the placement of a Resampling take with nonzero Main-path latency, including punch and loop boundaries.
- SC-277. Reserve a format minor for `track_inputs` (destination, source track, and Pre FX, Post FX or Post Mixer tap) and `track_outputs` (Sends Only or No Output). Put the staged DDL in the canonical schema and migration. The Routing log also describes the separate nonexclusive MIDI routing and post-effects MIDI delivery gaps.
- SC-406. Reserve a format step for the existing MIDI output route's CBOR `channel_map` to persist the optional paired `mpeZone` (lower or upper) and `mpeMembers` (1–15) with the hardware destination. Specify how earlier readers handle the added fields. The Routing log also asks for project-owned per-device zone storage when compatible plug-ins need independent settings across reopen.

## Outside review WIP

Compared `b33d59e00` with main. Main already incorporates the outside review's runtime fixes:

- Recording discard releases its ownership lock before removing the folder (`b93390872`, with shared-preview cleanup in `96ba72860)). Recording recovery scans use UTF-8 and ignore unrelated Unicode entries, with tests at both directory levels. Startup matches a requested project's file identity when finding interrupted takes.
- Backup restore checks directory identity on case-insensitive volumes (`f4d18439d`). Main checks the migration copy's folder by filesystem identity. Old Linux filesystem magic constants and direct headers are supplied on platforms that need them.
- Missing Main Out stays off unrelated outputs (`25c80ab59`), and Main already uses pointer traversal for Cue voices (`100e74e36`) and MIDI Auto monitoring (`846bfa5bc`). First-open MIDI ports are published to the window and the first device processor is connected to the MIDI output feed.
- Main sorts Favorites during a plug-in scan (`a2b0648e2`), imports MIDI files activated in Browser Places, refreshes open Undo History after a snapshot, and refreshes Current Project after Collect All and Save (`0bf77b33d`, with tests including `bb6f022bd`).
- Main dims Show Take Lanes where there are none (`02816c4c5`), removes misleading sort flags on Project Files columns (`945d7e2c6`), and restores a hidden Browser when Settings enables Info View (`fcf37e6e6`). Portable test paths and header fixes are already included, including `d8c8467cf`.

No runtime finding from that WIP required applying the parked commit. The cumulative runs cover the inherited regression fixtures where registered.

## Resume

The requested code chain is published at `b732dfd3b741b95b2d123c92100bf29a5c5695aa`. Linux proof is running in `/workspace/Adi`, where the working checkout is on this head. Read the CTest results and the exact GitHub jobs above, repair any integration failures in their owning commits, and record passed and failed counts. Mark **PR requested** with the exact head after proof. Win lands it.
