# Take lanes, 28 November 2026

ADR-0269 decision 4 brings the audio take-lane engine and project data forward. The work is on `basics/takes-chain`, with CT-01 through CT-05 as the checklist. The MIDI recorder keeps its current behavior.

## Reservations for win

- Reserve: schema minor for take lanes and comp choices, **none proposed**. Existing `lanes`, `clips.lane_id`, audio source windows and main-lane clips already represent the takes and the saved comp. Please record this disposition in the register. Any newly required persistent field will get a separate request here before implementation.
- Reserve: op names for take choice, drag and swipe, **reuse `arranger.splice`** for a single captured edit and the existing lane ops for capture. Audition uses live session state. Please record the reuse in the register. No new op names or numbers are being assigned on this chain.

## What the window sheet must settle

- Start from the ADR-0247 take-lanes sheet, including folded and expanded tracks, the lane count, lane names, speaker buttons and source highlights. Add the day-one whole-pass click target and show what remains selectable, editable and auditionable on a take lane.
- Show range drag and swipe at normal and narrow zoom. Specify the hit areas, mode or modifiers, whether motion crosses lanes in one gesture, snapping, the preview and commit behavior, and what the ground beneath an incomplete take looks like. Show how a selected span and copied-source highlights differ.
- Give the comp and lane audition targets and feedback in the track header or lane headers, including how to return to the comp and how that feedback reads with the lanes folded. Show how audition state differs from the saved comp choice.
- Show the default short fades at outside edges and seams, or specify the zoom at which they appear. Confirm that an overlap crossfade is a separate action from the short default fades now required at every comp edge. Show what the UI does at short clips and boundaries without source handles.
- Confirm the menu and keyboard paths, including Copy Selection to Main Lane and how to cancel a pending swipe. Show what remains visible after Undo, after a reopen, and while recording the next pass.

## Engine and data

| Row | Chain and head | What changed | How it was proved | State |
|---|---|---|---|---|
| CT-01 to CT-05 | `basics/takes-chain` from `bd60f9a51` | Comparing the landed recorder, lane playback, comp splice and media guards with ADR-0269 d4. | Headless Windows and Linux tests planned. | In progress |
