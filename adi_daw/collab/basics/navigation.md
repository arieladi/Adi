# Arrangement and editor navigation, 30 November 2026

Code branch `basics/navigation-chain`, based on `origin/main` at `b93e940e84d934a4505823370d01a101363d1d8c`. Report branch `basics/navigation-log`.

| Item | Code commit | Change | Verification | State |
|---|---|---|---|---|
| 1 | `ecf327e7` | Mac Control-wheel anchors at the pointer. Command-wheel uses the selection, and track-name positions are translated into the lanes. | Synthesized wheel events on lanes, names and both editors. | Test run pending |
| 5 | `329deb5d` | A downward beat-time ruler drag zooms in at the pointer. | Synthesized down and up drags check direction and anchor. | Test run pending |
| 6 | `3662327a` | The hand tool preserves Follow on press and pauses it on a horizontal pan. | Synthesized hand drag and ordinary click exercise the Follow transitions. | Test run pending |
| 7 | `29b58002` | `+` and `-` use ×1.6 steps. The geometry and saved view reach the 30th step measured in R3. | A clicked insert marker anchors the steps. Tests also cover both editors, a tiny fit range and close-scale rendering. | Test run pending |
| 9 | `a56e48d5` | The ruler uses `editing.zoomInRuler` for vertical zoom and pans sideways with either setting. | Synthesized drags with the setting off and on. | Test run pending |
| SC-366 | `5032b6eb` | Dragging the minutes-and-seconds ruler pans the timeline. | Synthesized drags test horizontal and vertical movement. | Test run pending |
| Track folding | `f8715982` | Left folds and Right unfolds the tracks selected in the names. | Synthesized title clicks and key presses cover multiple rows and lane arrow keys. | Test run pending |
| SC-371 | `214b500b` | Mappable previous and next locator commands jump to and select a locator. | Synthesized mapped key presses step and Delete removes the selected locator. | Test run pending |
| 10 / SC-439 | `3f0b1639` | A time range needs at least four logical pixels of movement. | Synthesized 350 ms holds, 1–3 px wobble, a zoomed-out slip and a longer drag cover lanes and clips. | Test run pending |
| 11 | `ee1aa888` | Selected clip bodies are painted with an opaque selection background below their notes and waveform. The title uses the clip colour. | Synthesized clip selection and software image checks cover audio and MIDI. | Test run pending |
| 12 | `c8e1276f` | Delete selects the next surviving visible track or the preceding row if it was last. | Synthesized header selection and repeat Delete cover single and multiple tracks. | Test run pending |

## For win

- The 30 November comparison was supplied as a detailed summary. The separately written full comparison has not turned up in the checkout, available refs, or connected sources. The implementation can be checked against that document when it is available. The repo sources consulted include ADR-0129, the director's earlier test queue, the sanity register, and Live 12.4 readings R1–R9 on `basics/live-readings-log`.
- The director's Mac is needed to check real trackpad pinch delivery over lanes, names, rulers, scrub and Overview, Option-pinch track height, real Control-wheel and Command-wheel routing, and Shift-wheel horizontal deltas from a Mac mouse. Synthesized JUCE events exercise event handling.
- Live's documented locator keys are user mappings. ADI exposes the two commands in Shortcuts with unassigned defaults. The existing clip-edge navigation keys are retained.
