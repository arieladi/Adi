# Take lanes, 28 November 2026

ADR-0269 decision 4 brings the audio take-lane engine and project data forward. The work is on `basics/takes-chain`, with CT-01 through CT-05 as the checklist. The MIDI recorder keeps its current behavior.

## Reservations for win

- Reserve: schema minor for take lanes and comp choices, **none proposed**. Existing `lanes`, `clips.lane_id`, audio source windows and main-lane clips already represent the takes and the saved comp. Please record this disposition in the register. Any newly required persistent field will get a separate request here before implementation.
- Reserve: op names for take choice, drag and swipe, **reuse `arranger.splice`** for a single captured edit and the existing lane ops for capture. Audition uses live session state. Please record the reuse in the register. No new op names or numbers are being assigned on this chain.

## What the window sheet must settle

- Start from the ADR-0247 take-lanes sheet, including folded and expanded tracks, the lane count, lane names, speaker buttons and source highlights. Add the day-one whole-pass click target and show what remains selectable, editable and auditionable on a take lane.
- Show range drag and swipe at normal and narrow zoom. Specify the hit areas, mode or modifiers, whether motion crosses lanes in one gesture, snapping, the preview and commit behavior, and what the ground beneath an incomplete take looks like. Show how selection and copied-source highlights differ, which matches remain highlighted after an independent comp edit, and how dragging a highlight edge behaves at a source boundary.
- Give the comp and lane audition targets and feedback in the track header or lane headers, including how to return to the comp and how that feedback reads with the lanes folded. Show how audition differs from the saved comp choice and what the control says while a Session clip owns that track or the track is frozen.
- Show the default short fades at outside edges and seams, or specify the zoom at which they appear. Confirm that an overlap crossfade is a separate action from the short default fades now required at every comp edge. Show what the UI does at short clips and boundaries without source handles.
- Confirm the menu and keyboard paths, including Copy Selection to Main Lane and how to cancel a pending swipe. Show what remains visible after Undo, after a reopen, and while recording the next pass.

## Engine and data

| Row | Chain and head | What changed | How it was proved | State |
|---|---|---|---|---|
| CT-01 | `c88b44a3e`, tested in `fb053d1ee` | Take and comp audition select the Arrangement source on that track. The selection lives in the open session and can be read back. A refused graph rebuild restores the previous sources. Lane-only media already counts as referenced and stays in a collected project. | `adi_clip_playback_tests`, `adi_freeze_commands_tests`, `adi_take_lane_ops_tests`, `adi_media_ops_tests`, `adi_collect_export_tests`. The callback test pins a live block during a switch, and the archive test unlinks only after the final lane reference is gone. | Engine and data proved |
| CT-02 | `9c83ae015`, tested in `fb053d1ee` | Each audio loop pass keeps its aligned source window in a separate take lane. Muted lanes are skipped when reusing an earlier lane. Stop places the latest pass on the main lane and retains the earlier material outside a partial pass. One shared WAV keeps the captured samples. | `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_ui_document_tests`. The 3½-pass case checks alignment, one media row, reopen and one Undo or Redo per pass. | Engine and data proved |
| CT-03 | `fb053d1ee` | ADR-0269 d4 keeps today's MIDI pass behavior. | The existing MIDI cases in `adi_recording_commands_tests` and `adi_ui_document_tests` passed. | Existing path verified |
| CT-04 | `568c95dad` and `f6ab1e461`, tested in `fb053d1ee` | `prepareChooseTake` selects the whole pass by clip ID. `prepareTakeToMain` accepts a range in either direction for drag and swipe. Each action makes one captured `arranger.splice` and writes independent main-lane clips. The strict covered-range producer carries forward the held engine-win work at `2d911206a`. | `adi_edit_plan_tests`, `adi_edit_plan_playback_tests`, `adi_clip_edit_tests` and the document and collection suites. They verify stale-head refusal, exact Undo and Redo, mixed-clock placement, and audio and fades in a copy with a fresh history baseline. | Engine and data proved |
| CT-05 | `9c83ae015`, tested in `fb053d1ee` | Explicit edits and the initial loop comp use 4 ms fades at new edges, limited to half the clip for short pieces. Existing authored fades at untouched edges are preserved. The raw lane clips stay available for audition. | The placement and recording suites compare PCM at the seams and short fades. The document test checks the 4 ms lengths on the recorded 90 BPM clock after Stop, whole-pass choice and a reverse swipe. | Engine and data proved |

The chain at `51c77654b` includes the 1128d landing stack at `74e4ba256` and `origin/main` at `411b3a5ca`. The latter merge changes only Markdown from the tested code. The landing stack's sample-swap test passed on Windows too. The two fixture corrections use the project copy's fresh history baseline and the current media hash constraint. Schema, operation, parity and CI validators passed.

All 11 targeted suites passed under headless Windows MSVC Debug with warnings as errors. Both WTS-01 suites and the realtime benchmark passed under `ctest -L acceptance` in 476.69 seconds total. The realtime benchmark took 401.99 seconds.

Linux verification is pending the normal landing run. The Ubuntu SSH host timed out, and the available workflow dispatch also schedules the shared macOS runner.

The day-one range edit clears its chosen extent and copies the audio found in that span. Selecting a wholly empty span is refused. The whole-pass choice replaces that pass's native extent. Audition follows the track's existing routing and Session clip ownership. These are the engine contracts for the sheet above.

Please review the engine and data chain for the combined landing stack. The whole-pass and swipe interactions in the window follow the sheet.
