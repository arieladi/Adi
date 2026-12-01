# Finish queue

Started from `origin/main` at `21e5aaab6637ca905edcdedcf6abc94c8e0b62eb`. Code goes on `basics/finish-chain`. Win reviews and lands the chain.

| Row | Source | Integrated change | Proof |
| --- | --- | --- | --- |
| SC-450 | `basics/test-chain-2` `d4ff06904`, with the Test and Integrate logs | Undo and Redo arrows, command state and Info text. Kept the open plug-in editor's Undo path and main's render polling. Added a fixture for editor-open and editor-closed arrow state. | Head `aede83de7136dd090b401de165910513eacfb52a`. Linux headless build and [Step 7 UI](https://github.com/arieladi/Adi/actions/runs/46722589631) in progress. |
| SC-236 | `basics/midi-chain` `9d0446547`, `88a7e95b7`, `31f65c04c`, with the MIDI log | Legato extends the final notes to the range end, loop end or unlooped End marker. Updated the shell fixture to refresh after deleting the middle note, and made the undo assertions safe when history is absent. | Commit `f1a1addea`. Proof pending on the cumulative MIDI head below. |
| SC-237 | `basics/midi-chain` `9d0446547` | Fold follows the editor into the next MIDI clip and uses that clip's pitches. Kept the clip-switch fixture. | Commit `177a42847`. Proof pending. |
| SC-232 | `basics/midi-chain` `0e0b34eb3` | Persist the default-on Chase MIDI Notes switch (ADR-0203 d21). Appended command 29088 and updated the stable name, order check and three keymap fixtures. Kept main's Session MIDI handover with the Arrangement scheduler's chase control. | Commit `35fa1ac15`. Proof pending. |
| SC-233 | `basics/midi-chain` `b193251fa` | Cut, Copy, Delete and Duplicate use note onsets in the edited clip's selected time. Copy preserves offsets from the start; Duplicate advances the selection. | Cumulative MIDI head `e658e9a03`. Dispatched both `ui.yml` and `ci.yml`. |

SC-447 `9c9947fbf` stays outside the chain. Main writes the measured audio gap and continues the take (ADR-0271 d13–d14). The SC-27 MIDI loop-recording commits stay outside this pass. Main carries MIDI loop recording under ADR-0272 d4.

## For win

- SC-232. The MIDI log places the command beside Delay Compensation provisionally. Check Live 12's Options menu order and chase-off behavior at a loop wrap when a reference installation is available.
- SC-277. The candidate stages two additive tables. `track_inputs` stores the destination track, source track and Pre FX, Post FX or Post Mixer tap. `track_outputs` stores Sends Only or No Output. Reserve one format minor and add both tables to the canonical schema and migration before taking the branch.
- SC-406. Reserve a format step for MIDI output routing to persist the optional paired `mpeZone` (lower or upper) and `mpeMembers` (1–15) with the hardware destination. Define legacy defaults and reader compatibility for the route JSON. The candidate also applies the chosen zone to open plug-in instances.

## Resume

The first five fixes are committed and published through `e658e9a03`. Wait for the first Windows UI job and the cumulative MIDI UI and CI jobs and read their counts. The next code item is the edit queue, beginning with SC-189 and the held-mode branch. Main already has fragmentary-bar repair, the Insert Silence prompt, and its own implementation of the two locator command IDs. Compare the remaining effects against main before applying them. Then take SC-188, SC-169, and the allowed routing candidates in the requested order.
