# Take lanes, 28 November 2026

ADR-0269 decision 4 brings the audio take-lane engine and project data forward. The work is on `basics/takes-chain`, with CT-01 through CT-05 as the checklist. The 29 November rulings govern additive MIDI loop recording and comp edges.

## Reservations for win

- Reserve: schema minor for take lanes and comp choices, **none proposed**. Existing `lanes`, `clips.lane_id`, audio source windows and main-lane clips already represent the takes and the saved comp. Please record this disposition in the register. Any newly required persistent field will get a separate request here before implementation.
- Reserve: op names for take choice, drag and swipe, **reuse `arranger.splice`** for a single captured edit and the existing lane ops for capture. Audition uses live session state. Please record the reuse in the register. No new op names or numbers are being assigned on this chain.

## What the window sheet must settle

- Start from the ADR-0247 take-lanes sheet, including folded and expanded tracks, the lane count, lane names, speaker buttons and source highlights. Add the day-one whole-pass click target and show what remains selectable, editable and auditionable on a take lane.
- Show range drag and swipe at normal and narrow zoom. Specify the hit areas, mode or modifiers, whether motion crosses lanes in one gesture, snapping, the preview and commit behavior, and what the ground beneath an incomplete take looks like. Show how selection and copied-source highlights differ, which matches remain highlighted after an independent comp edit, and how dragging a highlight edge behaves at a source boundary.
- Give the comp and lane audition targets and feedback in the track header or lane headers, including how to return to the comp and how that feedback reads with the lanes folded. Show how audition differs from the saved comp choice and what the control says while a Session clip owns that track or the track is frozen.
- Confirm the menu and keyboard paths, including Copy Selection to Main Lane and how to cancel a pending swipe. Show what remains visible after Undo, after a reopen, and while recording the next pass.

## Engine and data

| Row | Chain and head | What changed | How it was proved | State |
|---|---|---|---|---|
| CT-01 | `c88b44a3e`, tested in `fb053d1ee` | Take and comp audition select the Arrangement source on that track. The selection lives in the open session and can be read back. A refused graph rebuild restores the previous sources. Lane-only media already counts as referenced and stays in a collected project. | `adi_clip_playback_tests`, `adi_freeze_commands_tests`, `adi_take_lane_ops_tests`, `adi_media_ops_tests`, `adi_collect_export_tests`. The callback test pins a live block during a switch, and the archive test unlinks only after the final lane reference is gone. | Engine and data proved |
| CT-02 | `9c83ae015`, tested in `fb053d1ee` | Each audio loop pass keeps its aligned source window in a separate take lane. Muted lanes are skipped when reusing an earlier lane. Stop places the latest pass on the main lane and retains the earlier material outside a partial pass. One shared WAV keeps the captured samples. | `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_ui_document_tests`. The 3½-pass case checks alignment, one media row, reopen and one Undo or Redo per pass. | Engine and data proved |
| CT-03 | `ae42c8cfa`, MIDI change `6e9e6c87d` | Each MIDI loop pass adds its notes to one clip per track, with one Undo per pass. | Recording-command and document fixtures check additive notes, held notes closing at the wrap, controllers, expression, mixed audio/MIDI grouping, Undo and Redo. | Additive loop recording |
| CT-04 | `568c95dad` and `f6ab1e461`, tested in `fb053d1ee` | `prepareChooseTake` selects the whole pass by clip ID. `prepareTakeToMain` accepts a range in either direction for drag and swipe. Each action makes one captured `arranger.splice` and writes independent main-lane clips. The strict covered-range producer carries forward the held engine-win work at `2d911206a`. | `adi_edit_plan_tests`, `adi_edit_plan_playback_tests`, `adi_clip_edit_tests` and the document and collection suites. They verify stale-head refusal, exact Undo and Redo, mixed-clock placement, and source audio in a copy with a fresh history baseline. | Engine and data proved |
| CT-05 | `ae42c8cfa`, dry-comp change `da146c932` | Whole-pass choice, range edits and the initial loop comp leave new edges dry. Authored fades at untouched edges retain their values. | Placement, driver, recording, document and collection fixtures check zero automatic fade lengths, exact PCM and retention of authored fades. | Comp behavior verified |

### CT-03 under the 29 November ruling

Each pass now adds notes, controllers and expression to the same MIDI clip on its track. Stop writes one
Undo group per nonempty pass. A mixed recording puts the matching audio and MIDI in the same group.
A compatible existing clip keeps its material and receives the additions. When that merge would alter
unrelated material, the new passes share one take-lane clip. The live preview accumulates the notes.
Playback of the accumulated clip begins after Stop. [ADR-0272 d4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/docs/DECISIONS.md#L21492)

### CT-05 under the 29 November rulings

The former 4 ms default has been removed from comp edits and from the initial and recovered audio loop
comp. Tests now require zero fade lengths at new edges and compare the PCM at the seams. Authored
fades survive at untouched edges. Smooth Comp Edges belongs to the fade system on
`basics/tracks-chain`. It applies short fades in one Undo step and uses a real crossfade where the
audio allows. The approved take-lanes sheet also sets crossfades off by default. [ADR-0247 d1](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/docs/DECISIONS.md#L19173) · [ADR-0272 d1](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/docs/DECISIONS.md#L21474) ? [ADR-0273 d5](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/docs/DECISIONS.md#L21559)

### Original take-lane verification

The chain at `51c77654b` includes the 1128d landing stack at `74e4ba256` and `origin/main` at `411b3a5ca`. The latter merge changes only Markdown from the tested code. The landing stack's sample-swap test passed on Windows too. The two fixture corrections use the project copy's fresh history baseline and the current media hash constraint. Schema, operation, parity and CI validators passed.

All 11 targeted suites passed under headless Windows MSVC Debug with warnings as errors. Both WTS-01 suites and the realtime benchmark passed under `ctest -L acceptance` in 476.69 seconds total. The realtime benchmark took 401.99 seconds.

Linux verification is pending the normal landing run. The Ubuntu SSH host timed out, and the available workflow dispatch also schedules the shared macOS runner.

The day-one range edit clears its chosen extent and copies the audio found in that span. Selecting a wholly empty span is refused. The whole-pass choice replaces that pass's native extent. Audition follows the track's existing routing and Session clip ownership. These are the engine contracts for the sheet above.

Please review the engine and data chain for the combined landing stack. The whole-pass and swipe interactions in the window follow the sheet.

## 29 November — CT-02 and CT-04 take selection, save and names

Starting with the approved ADR-0247 take-lanes sheet, a primary click on a recorded audio clip
chooses its full pass. A Draw Mode swipe previews the range while moving and installs it in the
comp on release. Ordinary drag still selects a range, followed by Enter or Copy Selection to Main
Lane. Escape, stale selection and zero-length moves do not write a comp edit. The existing take-lane
audition controls play one take on that track and return to the comp when toggled off.

Each changed choice is one captured splice. Its placed clips, names and source windows save in the
project's main-lane rows. The save/reopen and fresh-history copy tests confirm the saved comp plays
with those choices. A separate Undo test restores the prior comp. Raw takes retain their media
references for collection. The comp has the names of its copied sources. The view has its existing
selection highlight. The still-open sheet work is the lasting source highlight and its editable
edge.

Live and recovered audio pass clips get `Take 1`, `Take 2` and onward. New lane headers use the
same label, while reused headers keep their names. Later recordings on a track skip names already
in use. The shared WAV keeps its track-based name. Tests cover live and recovery, and two recordings
on one track with a renamed header and clip, then Undo and Redo after reopen.

Reserve: no new schema minor or op names are needed. The choice reuses `arranger.splice` and the
recording uses the existing lane and clip ops. Win can record that reuse in the register.

`basics/takes-chain` head `a1df8f0ad` includes the published MIDI recording chain `afb19944c`,
main `39eb77ed8` and 1129c `e6454394c`. The Debug application and test binaries built with MSVC
warnings as errors, using two jobs.

The headless baseline did not commit the whole-pass click or the reverse swipe. On the take chain,
all 552 focused Arrangement checks passed. All 356 recording-command checks and 1,246 document
checks passed. The focused shell printed the same two 32-byte unfreed allocations at Debug CRT
teardown on both the baseline and the take chain.

The full shell suite passed in 390.53 seconds. The 35 targeted Windows suites all passed after
rerunning the collection fixture with the current no-fade expectation. Its 161 checks passed,
including the history-free comp and take-only source. The existing symlink cases were skipped
because this Windows account lacks the link privilege. All three acceptance tests passed in
432.98 seconds. Schema, op, parity and CI validators passed. Linux with DISPLAY unset remains for
the landing run because the existing Linux SSH host is unreachable.

## CT-03 and CT-05 verification for landing

The MSVC Debug build used warnings as errors and two jobs. The 28 focused MIDI loop checks,
all 37 targeted headless Windows suites, and all three acceptance tests passed. The 1129d update
from `ab9e4aabd` to `f320918f3` changed only shell fixtures. The shell was rebuilt and its full suite
passed in 380.60 seconds on the proposed head. Schema, op, parity and CI validators passed. The
Linux SSH host timed out, so the no-display Linux run remains for landing CI.

**PR requested** for `basics/takes-chain` at `ae42c8cfa`, including main `17faaa0ea` and 1129d `f320918f3`.
