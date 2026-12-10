# The Export page, from its three sheets

The window seat builds the Export page from the three agreed sheets
(`collab/window/design/proposals/export-1`, `export-2`, `export-3`), by ADR-0270 and ADR-0272, and after an
export the file in ADI's own Browser (ADR-0275 d3). The order is the director's: sheet 1 whole, then sheet 2's
four columns and presets without the command line. Sheet 3 and the command line wait for the engine.

Chains: `basics/export-page-chain`; since 1 December, stacked on it, `basics/fade-controls-chain` (the fade
system's window controls, item 2 of that day's list); since 2 December, from main, `basics/fades-finish-chain`
(the fade system's window finished: the fade editor, the curve's range handles, gestures on many clips). This
log: `basics/export-page-log`.

| SC | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| SC-471, SC-470, SC-469 | `basics/export-page-chain` @ `c99f49a94` (first pushed at `e2c3e7a59`) | **Sheet 1, whole.** Set up (What, File, Level, Where; "Before it starts"; the length, time and size; Cancel and Export), Running (the page dimmed, the bar, the bar of the song, the percent and time left, Cancel) and Done (the file written, its length, format, size and level, Close). | `adi_ui_shell_tests` in Debug with no display; CI's 27 UI suites; the export probes; a three-way review before the commit. | PR requested |
| SC-471 | `basics/export-page-chain` @ `62f6386a4` (sheet 2 `7cfff7b91`, its review's fixes `a85fae851`) | **Sheet 2, the advanced side.** Simple or Advanced in the page's head strip; four columns (what to export, which parts, in which formats, names and what will be written); presets kept in the user's app data. One file for each source, part and format ticked, named as the list shows them and resolved by the renderer's own `resolveName`; two files that would take one name are refused by that name. A source that cannot be rendered is left out by its name with its files (ADR-0270 d2); "a text file listing what was exported" is written beside the files after their delivery is settled. | `exportAdvanced` in `adi_ui_shell_tests` (the four columns, the jobs, the refusals, the names, presets, the sheet's measures); the app's batch probe through the advanced side's admission; a second three-way review (28 findings confirmed, all fixed or listed below). | PR requested |
| SC-470 | `basics/export-page-chain` @ `62f6386a4` (`f02378f2f`) | **Show in Browser (ADR-0275 d3).** The Status Bar's one button after an export opens ADI's Browser at the file's folder with the file selected (several files: the first). In a Place: the Place chosen, its folders opened, the file selected; a file not yet indexed asks for a rescan and is selected when it comes in. Outside every Place: under Current Project, selected. The Done note says the same. | `adi_ui_shell_tests`: a file in a Place, one not yet indexed, one outside every Place; the button's words fit its width. | PR requested |
| — | `basics/export-page-chain` @ `11c0bfb9a`, `62f6386a4` | **Merges of main**: #853 (the export-safety follow-ups) and main at `787c4ebe3` (#854 to #857). The page keeps the safety work: the owner's admission check given to the page and first under "Before it starts", every track a batch asks for admitted (`batchAdmissionTracks`), Selected Tracks Only for a hardware-MIDI-only track, the doors closed to edits and saves while an export runs, delivery settled only after the cancellation and rollback checks. | The full headless suite and the window suites (below). | PR requested |

| — | `basics/export-page-chain` @ `cd300a515` (merge `a699f8d1b`, fix `cd300a515`) | **Left out of the last landing: MSVC `/W4 /WX` stopped on C4456** in `tests/test_ui_shell.cpp` (`exportPage`): the Show in Browser check (`f02378f2f`) named its file `exported`, hiding the function's `std::optional<ExportChoices> exported`. The file is now `inPlace`. **Merge of main at `21e5aaab6`** (#859: the export-safety, saving, navigation and recording chains), two conflicts, both sides kept: in `src/adi/render/queue.cpp` main's `unavailableDevices` (its `Control`, the bypass only for a foreground export with a warning handler) over this chain's `forEachUnavailable`, which `unavailableForExport` still shares; in `src/juce/ui_main.cpp` `beginAudioExport`, main's lease taken by the document's `beginExport` and this chain's `rendering` flag. | Linux, the whole tree, the full headless suite and the window suites (below). Windows: the repository's Step 7 UI workflow, dispatched on `cd300a515` (run 46677258054): MSVC 19.4 with `/W4 /WX` built the shell and every window suite, the 27 window tests passed, the four Export checks in the real program passed, the native window smoke passed. | PR requested |
| — (ADR-0273 d3, d6, d9; ADR-0275 d4; ADR-0278 d9) | `basics/fade-controls-chain` @ `a4092f49a` (the controls `a6f15d4ef`, an MSVC fix `a4092f49a`; on `basics/export-page-chain` @ `cd300a515`) | **The fade system's window controls,** from the agreed sheets fades-1 and fades-3, with the engine's existing ops. **The clip's volume curve on the clip** (fades-3, 1), where its line is shown (the clip's button, Alt+Shift+V): a click on the line adds a point where the level already is, and the drag goes on with it; a drag on a point moves it in time and level, between its neighbours; a double-click removes it; Alt and a drag on a stretch between two points bends it, up louder; Ctrl (Cmd) and a drag draws freehand, replacing the points under the stroke; a dot on each point; the waveform follows while dragging; Escape cancels. **Auto Fades** (fades-1, 1): the sheet's box (switch, In, Out, equal power or equal gain) in a call-out from a track name's right-click: "Auto Fades..." for the song, "Auto Fades on This Track..." for the track, which otherwise shows the song's. **The fade editor's curve** (fades-1, 3): a double-click on a fade opens it for the selected clips with that fade; points added, moved, removed and bent as on the clip; the six shape tiles; a fade with no shape of its own starts from the curve it plays, so any fade can now take points; Done writes all clips. Each gesture is one step of Undo (`clip.setVolumeEnvelope`, `arranger.setAutoFades`, one `clip.setFades` batch on Done). | `clipVolumeCurveVisibility` in `adi_ui_shell_tests`: each curve gesture is one step and its Undo; Escape writes nothing; the bend raises the line and moves no point; the dots at a clip's first and last frames; the Auto Fades box at its sheet size, each change one step by Undo and Redo, a typed non-time refused, the track's own beside the song's; the fade editor opened by a double-click, its points, tiles, Done in one step, Cancel and a side without a fade writing nothing. The full headless suite and the window suites (below); MSVC by the Windows workflow: at `a6f15d4ef` (run 46687542215) it stopped on C4458 (a local `last` hiding the canvas's member), fixed at `a4092f49a`: run 46690603357, MSVC with `/W4 /WX`, green on the build, the 27 window tests, the four Export checks and the native smoke. | PR requested |
| — (the director's answer of 1 December, through win) | `basics/fade-controls-chain` @ `51b5a3e6e` | **Auto Fades: three switches, and a track back to the song's.** The box's one switch is now three separate toggles, "Fade in at clip starts", "Fade out at clip ends" and "Crossfade where clips touch", each writing only its own field (`fadeIn`, `fadeOut`, `crossfade`) through `arranger.setAutoFades`, for the song and for one track; the In and Out lengths and the law are as built. A track's box has "Use the song's Auto Fades", enabled while the track has its own: it clears the track's row (`settings` omitted), so the track follows the song again. Each change is one step of Undo. The box is 90 tall, the lengths and the law on a second row. | `clipVolumeCurveVisibility` in `adi_ui_shell_tests`: each switch on the song's box turns its own field alone, one step by one Undo and one Redo; a switch turned off leaves the other two; on a track, a switch gives the track its own with the song's unchanged, one step; the track's crossfade switch changes the track's alone; "Use the song's Auto Fades" clears the row, the track then equal to the song's, one step; a track that already follows the song writes nothing. An independent review of the diff (three lenses, each finding put to a refuter) left one name to change in the test, done. Linux: the whole tree, `ctest -LE performance` 374 of 375 (the same check 6b), all 21 window suites; at `51b5a3e6e` the 21 window suites again. Windows: run 46755257914, MSVC `/W4 /WX`, green on the build, the 27 window tests, the four Export checks and the native smoke. | PR requested |
| — (win's list of 2 December, 1; ADR-0273 d2, d7; ADR-0276 d2; fades-1 part 3) | `basics/fades-finish-chain` @ `82a00eadc` (from main `f42b99471`) | **The fade editor finished, at the sheet's 1096 by 646.** **The Crossfade tab:** the fade out of the earlier of two overlapping selected clips and the fade in of the later on one picture over their overlap, both clips' sound behind them, the sheet's four switches: equal power or equal gain (the engine's curve 3 or 1), Link lengths, Mirror (the other curve follows the one drawn), Slide the cut (a drag across the picture moves where the ramps meet along the overlap). The window is the overlap less the limits `prepareCrossfade` applies (each clip's fades, loop seams, the audible end); a longer length is clamped and the Status Bar says so; clips that only touch get none, the tab says so and Done refuses; a stored crossfade is drawn where it is, and Done on an untouched one writes nothing. **Length** in ms or beats, **Shared across clips** (the five relations of Set Fades, through `prepareSetFades`), the **Curve** slider, **Presets** (Save, Delete, "Make this the fade new fades start from") kept in `fade-presets.json` in the app's data as the Export page keeps its presets (`src/adi/ui/fade_presets.hpp`), nothing in the song. The chosen fade is taken by every new fade made where a clip had none: a handle drag, Create Fades, the clip menu's fades, Set Fades, Repeat Last Fade, the editor's Done. **The clip's own sound** behind the curve, as it will be heard (gain, volume curve, the fade). Escape puts back a drag in hand. Done is one `clip.setFades` batch, one step of Undo; Cancel writes nothing. **"Hear it while you change it"** is drawn and toggles; its sound is not built (below). | `adi_ui_shell_tests`: `clipVolumeCurveVisibility` (the panel's size, Length and its unit, the Curve slider, Escape, the sound painted, presets saved, chosen, deleted, read back and writing nothing to the song, new fades taking the chosen fade by a handle drag and by the clip menu, Shared across clips Graded and To the pointer) and a new `fadeEditorCrossfades` (the overlap filled and the cut in its middle, both sounds, Done in curve 3, an untouched Done writing nothing, Link, the slide and its Escape, equal gain, Mirror on and off, a length clamped, a stored fade out kept off-centre, the audible end, a click on a flat stretch adding no point, a focus change writing nothing, touching clips refused). Every write one step: one Undo takes it back, one Redo brings it again. Review in two lenses, each finding put to a refuter: five confirmed, all fixed in the commit with a test each. Linux: the whole tree, 375 of 376 (check 6b), the 21 window suites; Windows: run 46935440673, MSVC `/W4 /WX` green (below). | PR requested |
| — (win's list of 2 December, 2; fades-3 part 2) | `basics/fades-finish-chain` @ `a70c53d1c` | **Part of the clip's volume curve shaped.** A drag in the body of a clip whose line is shown, boxing points, picks them, and the sheet's handles stand on a box around them: Tilt left, Move all, Scale and Tilt right along its top, Scale around the middle on its right, Stretch in time at its bottom. Move all moves the picked points by the same dB; Scale spreads them from the quietest, louder parts moving more; a tilt raises or lowers one side, the other end held, and with Alt squeezes or spreads that side around the average; Scale around the middle draws them to the average or away; Stretch in time lays the same shape over a longer or shorter stretch from the first point, overwriting points it now covers. A drag over no point, or one that leaves the clip, is the ordinary time selection; on one clip with its line shown it is a stretch of time with one handle at its top, raising or lowering it with a 10 ms ramp each side. Shift while selecting snaps from one detected hit to the next (the Sample Editor's onsets). Shift is finer on a handle, Escape cancels, each drag is one `clip.setVolumeEnvelope`, one step of Undo. | `clipVolumeCurveShaping` in `adi_ui_shell_tests` (new): the box's pick and its six handles; Move all, Scale, Tilt left and right, Alt on a corner, Scale around the middle, Stretch in time each by its numbers, its Undo name, one Undo and one Redo; the box held through a stretch; Escape; a drag onto another track or past the clip keeping its time selection; a stretch of time lifted with its ramps; snapping from hit to hit both ways, and none without Shift. Review: four confirmed, all fixed: a time selection lost when the drag left the clip, the box lost while stretching, the commit's first line, and a test lambda named `near`, which is a macro under `windows.h`. Linux and Windows as the row above (`08fe58407` carries it). | PR requested |
| — (win's list of 2 December, 3; fades-3 part 3, fades-1 part 2; ADR-0276 d2) | `basics/fades-finish-chain` @ `08fe58407` | **Gestures on many clips.** With several audio clips selected, a drag from one clip's line (not a point) moves every selected clip's line by the same dB (`clip_volume::moveLevel`; a clip with none gains a flat level); with Shift the move is graded by the clips' place in time, with the fades' own grading. A click without a drag still adds a point to that clip alone; points, bends and freehand stay on the clip under the pointer. The clip's menu has **Volume Curve**: Copy, Paste (laid from each clip's start, the Status Bar counting points that fall off) and Paste, Fit to Clip, one batch, one step. **While a fade is dragged** with several clips selected, the sheet's tag beside the pointer ("Fade out 240 ms ×7") and under it **the chooser** of how the drag is shared: Same fade, Graded by time, Same share of each clip, To the pointer, To the next clip, in the fade editor's names and order, the one in use in the accent and Shift's beside the relation the setting gives (ADR-0276 d2, Graded by default). The button is held, so a relation is picked with keys 1 to 5. Every clip that will change shows its fade as planned; Escape cancels; the release is one `clip.setFades` batch, one step. | `clipVolumeCurveManyClips` in `adi_ui_shell_tests` (new): the line moved on three clips by one dB and its Undo name; Shift graded (1, 2/3, 1/3); Escape; a click adding one point; the menu and Paste disabled until a copy; Paste from the start and Fit to Clip with the Status Bar's count; fade drags plain, with Shift, keys 2, 3, 4, 1 over Shift, Shift set to To the pointer and key 5 To the next clip, each its relation, the tag's count and ×N and the lengths; the other clips' handles where the plan puts them; no chooser on one clip; the tag alone on a curve drag; the editor's five names the same. Each one step by Undo and Redo. Review: one confirmed (the Status Bar blamed looping for every refused copy), fixed. Linux and Windows as the row above (`08fe58407` carries it). | PR requested |
| — (win's word of 3 December: main's #865 and #866 into the chain) | `basics/fades-finish-chain` @ `cf195cd94` (merge `9ed8af100`, fix `cf195cd94`) | **Merge of main at `daecd3f2b`** (#865, #866), two conflicts in the fade editor, #865's rules kept over this chain: **no sheet notes in the product**: besides #865's title and instruction line, this chain's own notes go (the line about the sound behind the curve, the two lines about fades in playback and Write Fades into Audio, the length label in the picture, the sentence for clips that only touch, now said in the Status Bar), and the sheet's Crossfade strip, the sheet's note on a tab it could not show: its heading, small picture and grey words; the four crossfade switches stand on the Crossfade tab itself under its picture, shown there alone; the panel is #865's 464 tall. **Both sides keep their edits, Done writes only what changed**: #865's per-side memory holds each side's typed length and unit with its curve; Done writes every side whose curve changed or whose length was typed, one op per clip, one step, nothing when nothing changed; the Crossfade tab's Done writes the crossfade. **A double-click opens the editor only on the fade's line** (#865's `fadeLineAt`). **The 4 px slop** (#865's `movedPastSlop`): this chain's range handles and the line move on several clips took any motion for a drag; both now wait for it (`cf195cd94`). | `adi_ui_shell_tests`: #865's checks pass on the merged editor (its blank band under the curve measured at the curve's width, beside which the right column's "Hear it" stands); new: a length typed on one side kept while the other side's curve is edited, both written in one step; the crossfade switches on their tab alone, inside the panel; a handle pressed with a 2 px slip writes nothing; a 2 px slip on several clips' line adds one point to that clip and moves no line. Linux: the whole tree, `ctest -LE performance` 375 of 377 (check 6b, and main's new `adi_ui_read_only_save_tests`, which needs a user who cannot write its fixture: this container runs as root), the window suites 21 of 22 (that same probe). Windows: run 47206063161 at `cf195cd94`, MSVC `/W4 /WX` green on the build, the 27 window tests, the four Export checks and the native smoke; Ubuntu and macOS green. | PR requested |
| — (win's word of 4 December: Gemini's pre-landing review, section A of `collab/gemini.md` at `45f1752e`) | `basics/fades-finish-chain` @ `071242149` (`5681c5dc5`, `9b5521c7e`, `611e78abb`, `ba74e33ce`, `071242149`) | **Each finding of section A checked in the code and fixed.** `5681c5dc5`: **"Hear it while you change it" is gone** (A2.1, A6.1): it did nothing, since nothing loops a range without the song's loop and the engine plays only stored fades; the band under the curve is empty again at #865's width. `9b5521c7e`: **the presets file is never written over when it cannot be read** (A1.3, A6.3): broken, unopenable, a newer version's, or with any part this build cannot read; Save, Delete and Make this... then change nothing and say why, the application refuses the write too, a failed write leaves no `.new` beside it; **a taken name is asked about**: Save turns to Replace, a second press replaces, another name withdraws, as #865's export presets. `611e78abb`: **the Curve slider is a ValueSlider** (A2.2; ADR-0278 d11, d13). `ba74e33ce`: **Done keeps every tab's edits** (A1.1): the fade sides' and the crossfade's together in one step, the crossfade's sides its own, an untouched crossfade never written beside other edits nor rewritten, a fade and a crossfade that would overlap refused, the sharing chosen giving no fade side a length on the Crossfade tab; **a curve chosen goes to every selected clip whose curve differs and to none equal**; **the Crossfade tab writes nothing unchanged** (A3.1: sides already exact left out, a length retyped no touch, a minus sign no length); **the editor's slide, bend and point drag wait for the 4 px slop**, latched, with no `shapeChanged()` without a real change and Escape taking the mark back (A1.2 for the editor). `071242149`: MSVC C4456 in a test. Not yet here: the 4 px slop of the fade drag and the volume curve's Point and Bend on the canvas (A1.2, A3.2) and the added point's value in the test (A6.2), which win's `basics/review-fixes-window` fixes on main: merged with its rules when it lands. | `adi_ui_shell_tests`: a test for each fix, each shown to fail with its fix taken out (the slide test strengthened until it did); a second review of the four commits (two lenses, each finding put to a refuter) confirmed ten defects in their first version, all fixed in them: Escape kept the "chosen" mark, the sharing gave a length on the Crossfade tab, untouched crossfades were rewritten, a fade tab's edit beat the crossfade's side, fades could overlap, the slop did not latch, a partly broken presets file was written over, an unused capture for Clang 14, a test that could not fail; and the first `242601f2f`/`60e544baf` did not compile alone, so the four were made again (pushed with a lease over my own `34099297d`), each built alone. Linux: the window suites 21 of 22 (the root-only probe); Windows: run 47263050208 at `071242149`, MSVC `/W4 /WX` green on the build, the 27 window tests, the four Export checks and the native smoke; Ubuntu and macOS green. | waits on main's `basics/review-fixes-window`, then PR requested |

Files of other seats touched: `src/adi/render/queue.cpp` and `queue.hpp` (engine: `unavailableForExport`, the
render's own filter for unavailable plug-ins), `src/adi/ui/export_choices.hpp` and `export_preferences.hpp`
(export), `src/juce/ui_browser.cpp` and `.hpp` (the Browser: `revealExported`).

## Proof of the fade system finished (2 December)

Linux, Debug with `-Werror`, at `08fe58407`: the whole tree built with no warning; `ctest -LE performance` with
`DISPLAY` unset passed **375 of 376** in 464 s, the one failure the same check 6b of `adi_acceptance_wts01` (no Pd);
all **21 window suites** passed (`ctest -R '^adi_ui_'`). Each item was built and tested alone before the next
began, then reviewed in two lenses (behaviour against its sheet; MSVC and GCC compile safety), each finding put to
a refuter; the confirmed ones were fixed in that item's commit with a test that fails without the fix. Windows:
the repository's Step 7 UI workflow, run 46935440673 at `08fe58407`: MSVC with `/W4 /WX` built the shell and every
window suite, the **27 window tests** passed, the **four Export checks** in the real program passed, the native window
smoke passed; the same run's Ubuntu and macOS jobs green. The chain stands on main alone; the three items land in
order, each head carrying the ones before it.

## Proof of the fade controls (1 December)

Linux, the same build as below, at `a6f15d4ef`: the whole tree built; `ctest -LE performance` with `DISPLAY` unset
passed **374 of 375** in 542 s, all **21 window suites** among them, the one failure the same check 6b. At
`a4092f49a` (one function's two flags renamed) the 21 window suites passed again. Windows: run 46690603357 at
`a4092f49a`, green (the row). The chain lands after `basics/export-page-chain`, on which it stands.

## Proof at `cd300a515` (1 December)

Linux (GCC 13, 4 cores), Debug, `ADI_WERROR=ON`, `ADI_WITH_JUCE=ON`, `ADI_WITH_PD=OFF`, `ADI_ACCEPTANCE=ON`, the
whole tree built. With `DISPLAY` unset, `ctest -LE performance` passed **374 of 375** in 527 s, including all
**21 window suites** (`adi_ui_*`). The one failure is `adi_acceptance_wts01`'s check 6b, the same as before (a
build without Pd; win's ruling of 30 November). Windows: run 46677258054 of the Step 7 UI workflow, MSVC with
`/W4 /WX`, green on the build, the 27 window tests, the four Export checks and the native smoke; the macOS leg of
that run was cancelled by GitHub before it started, the Ubuntu leg passed. The full `ci.yml` matrix was also
dispatched on `cd300a515` (run 46677272860).

## Proof at `62f6386a4`

Linux, Debug, `ADI_WERROR=ON`, `ADI_WITH_JUCE=ON`, `ADI_WITH_PD=OFF`, `ADI_ACCEPTANCE=ON`, the whole tree built.
With `DISPLAY` unset, `ctest -LE performance` passed **361 of 362** in 585 s, including all **21 window suites**
(`adi_ui_*`) and the export-safety suites (render queue, tracked render queue, background budget, export while
playing, export destination, jobs, separated stems, the export probes and the batch-MIDI probe). The one failure
is the session suite's check 6b, the test's own fault in a build without Pd (win's ruling of 30 November).
MSVC with warnings as errors: asked of the Windows checker at `62f6386a4` (see "For win").

## Where the built page departs from the agreed sheets

Win shows the director the built page beside the sheets. Nothing further departs from them until then.

**Sheet 1 (export-1)**

1. **The tail of reverbs and delays starts off;** the sheet draws it on. The renderer stops at the range's end
   and cannot render a tail yet, so on it would keep Export back (it says why when turned on).
2. **A track through a hardware MIDI output keeps Export back;** the sheet draws Export lit beside that line.
   The engine refuses such an export (ADR-0270 d2).
3. **That line is the engine's words** ("Keys sends MIDI to hardware and needs real-time rendering."), not the
   sheet's ("'Keys' plays through a hardware MIDI output and cannot be exported.").
4. **Loudness offers -14, -16 and -23 LUFS** besides Off and Peak at 0 dB (Live's Normalize). The sheet draws
   only the chooser at "Off (as it plays)"; Live has no loudness target. `kExportLoudnessTargets`.
5. **The level on Done shows only where the renderer measured it** (a loudness or peak target), and as true peak
   in dBTP; the sheet draws "Peak -1.4 dBFS · -13.8 LUFS integrated" for every export.
6. **Dither is greyed at 32-bit float,** as Live's is; the sheet does not say.
7. **The page is 730 tall** (its head strip 30, its content, room for four lines under "Before it starts");
   the sheet draws it 900 tall, mostly empty below "Before it starts".
8. **Where starts at the song's folder** (or the render folder set in Settings), as before; the sheet's example
   shows an "Exports" folder inside the song.
9. **Sizes before the export are estimates:** PCM exactly, MP3 at 320 kbps, FLAC at about 60 % of PCM.
10. **Done has no button of its own and its note reads "The Status Bar keeps this line, with Show in Browser."**
    The sheet drew Show in folder on the page and in the Status Bar; the director's word and ADR-0275 d3 leave
    one, in the Status Bar, showing the file in ADI's Browser.

**Sheet 2 (export-2)**

11. **No time estimate** after the count and size ("about 2 minutes"): the render's speed is not known before a
    render runs, and a guess would be shown as a fact.
12. **What the renderer cannot do yet is shown and refused by its reason,** where the sheet draws it working:
    "Each track as it reaches the mix" (on in the sheet), "Each track dry, before the fader", "Returns printed
    into the tracks that feed them", the count-in bar, a mono file beside each, the FLAC and MP3 cards ("MP3 to
    listen" is ticked in the sheet), shaped dither, and the Date and Key tokens. Frozen tracks always render as
    their freeze plays them.
13. **With the two mix switches off (the default), each file is the track's own signal after its fader,**
    without its sends, group or Main; the page does not say so in words.
14. **A left-out line reads "Main is left out (2 files): Keys sends MIDI to hardware ..."**, naming the line
    left out and why; the sheet's reads "'Keys' plays through a hardware MIDI output: its 8 files are left out."
15. **The card editor is not on the sheet:** Edit and "+ Add a format" open the card in the column's place, its
    rows as the Simple page's (28 apart, controls 230 wide), with Done and Remove.
16. **The name's text between tokens changes in turn on a click** ("_", " - ", " ", "."), and a click on a token
    takes it out; the sheet draws the chips but not how they are edited.
17. **Presets are the user's only** (one file in the app's data); ADR-0205 d9 also names presets per project.
18. **The page is 1872 wide and 690 tall on the advanced side,** with its buttons under the columns where the
    sheet draws the command line (not built, by order). The window centres again on ADI's and stays on its screen.

## The fade controls: where they depart from the sheets, and what is not built

Built from fades-1 (parts 1, 2 and 3) and fades-3 (parts 1, 2 and 3): items 1 to 4 below on 1 December, the rest
on 2 December. Nothing else of the sheets' look was changed.

1. **Auto Fades is reached from a track name's right-click,** in a call-out holding the sheet's box. The sheet
   draws the box inside its picture of the Arrangement, with no entry to it; sheet 2 names the track's entry
   "Fades on this track..." for a different page (a fade chosen for every clip, ticked for later clips), which
   is not built. The two entries are "Auto Fades..." (the song) and "Auto Fades on This Track...".
2. **Auto Fades has three switches,** not the sheet's one (the director's answer of 1 December), and a second
   row for the lengths and the law; the box is 90 tall where the sheet's is 62.
3. **The fade editor** (2 December; since main's #865 merged on 3 December, 1096 by 464, starting at its tabs,
   none of the sheet's notes drawn: its title, instruction line and Crossfade strip). Where it departs:
   - The switches are the shared switch look (`LiveLook::drawToggleButton`, as in the Auto Fades box), a few pixels
     off the sheet's 24-pixel pill with its label at +32.
   - Presets: the chooser is editable, and a preset's name for Save is typed into it; the sheet has no name field.
     Picking the preset already shown does not apply it again (a JUCE chooser reports only a change).
   - Equal power is drawn as the engine plays it, the square root (curve 3, what `prepareCrossfade` writes); the
     sheet's small picture draws sine and cosine. The "Equal power" shape tile is unchanged.
   - Slide the cut moves where the ramps meet along the overlap, both ramps centred on it; when the ramps fill the
     overlap, as `prepareCrossfade` makes them, the cut moves only once the length is shortened. See "For win".
   - With Link lengths off, Length sets the ramp in hand (the curve last clicked); the sheet does not say.
   - The Curve slider on a curve of more than two points raises or lowers every point between the fixed ends alike;
     on two points it sets the stretch's bend.
   - The four crossfade switches stand on the Crossfade tab, in a row under its picture, where the sheet drew them
     in its strip of notes about that tab; they show on that tab alone.
   - Not drawn by the sheet: the Crossfade tab disabled without two audio clips on one lane that touch or overlap,
     the four switches disabled without an overlap, and a faint line at the cut. Clips that only touch leave the
     picture empty; the Status Bar says why.
   - **Not built: the sound of "Hear it while you change it".** The switch is drawn and toggles. Nothing loops a
     range without the song's loop (`TransportMailbox` plays a range once; the loop brace is set by
     `arranger.setLoopRange` and `transport.setLoopEnabled`, steps of Undo, which Cancel must not leave), and the
     engine plays only stored fades: the editor's curve is unsaved until Done. It needs the engine's work, a looped
     preview of a range and a fade heard without being stored. See "For win".
4. **Undo's names** are the window's: "Add Volume Point", "Move Volume Point", "Delete Volume Point", "Bend
   Volume Curve", "Draw Volume Curve", "Change Fade Shape", "Move Volume Curve", "Paste Volume Curve",
   the range handles' ("Move", "Scale", "Tilt", "Spread", "Squeeze", "Stretch Volume Points", "Scale Volume Points
   Around the Middle", "Raise" or "Lower Volume Range"), the editor's "Change Fade" and "Change Crossfade", and the
   engine's "Set Auto Fades".
5. **fades-3 part 2, the range handles** (2 December):
   - The sheet's names beside the handles are read as its notes and are not drawn, as the automation transform
     draws none; the handles show whenever points are picked (the automation transform's only on hover), as the
     sheet's white circles.
   - The box is 8 px wider than the points each side, at least 24 px, the clip body's height less 6 px.
   - The sheet gives no numbers: Move all, Scale and the tilts follow the pointer on the curve's scale; Alt on a
     corner and Scale around the middle double the distances from the average at half the box's height up and
     remove them at half down; Stretch in time keeps its handle under the pointer.
   - The ramps of a stretch of time are 10 ms each side, outside the stretch.
   - **Snapping from hit to hit is Shift** held while selecting (fades-3 says only "the key for it"): Alt turns
     the grid off, Ctrl draws freehand, Ctrl+Alt pans. See "For win".
   - In a looping clip a box picks within the one pass it started in; a stretch of time across a loop's wrap, or a
     time selection over two clips or tracks, gets no handle.
6. **fades-3 part 3 and fades-1 part 2, many clips** (2 December):
   - With several clips selected, a drag from the line moves every clip's line; the new point comes only on a click
     without a drag (see "For win"). With Shift the full move goes to the end of the selection nearer the held clip.
   - Copy, Paste and Paste, Fit to Clip sit in a new **Volume Curve** submenu of the clip's menu; the sheet does not
     place them. A looping clip is refused, with the reason in the Status Bar (it is not one stretch of its file).
   - The sheet names the chooser beside the pointer but draws only the tag: it is drawn in the tag's style, a row
     for each relation with a ring, the one in use filled in the accent, its number key on the right and "Shift" on
     the row Shift gives. The button is held, so a relation is picked with 1 to 5.
   - fades-1 part 2's note says Shift is always Graded; ADR-0276 d2 (newer, replacing ADR-0275 d2) makes it a
     setting, Graded by default, and the chooser shows which. **The setting has no entry in Settings:** the window's
     seam is `ArrangementCanvas::setShiftFadeRelation`, used so far only by the tests; its key belongs under
     `src/adi/settings/**`, the engine's. See "For win".
   - The tag and chooser show only with two or more audio clips selected; a curve drag shows the tag alone.
7. **Not reached:** Session View's clips (ADR-0275 d4); the fade new fades start from is not taken by Paste Fades,
   which copies another clip's fades with their shape.

## Item 3 of 1 December, parked: Color Cab's three controls and Echo's readouts (SC-504, SC-505)

Not built; what was found, for the next session or the seat that owns it.

- **Color Cab (SC-504, sheet devices-8).** Gamma, Smoothing and Pitch exist only as `dsp::ColorCabOptions`
  (`src/adi/dsp/colorcab.hpp`). The saved sample state carries Size alone (`colorCabSize` in
  `src/juce/builtin_samples.cpp`: `inspectBuiltinSample`, `design`, `resizeColorCabSample`), and the patch has
  one parameter, Mix. So the three knobs need three more keys in that state, a rebuild of the colour off the
  audio thread for any of the four (today only for Size), and the card (`src/juce/builtin_cards/color_cab.hpp`):
  Size as the sheet's five buttons (64 to 1024), GAMMA 0.50, SMOOTHING 0.5 oct, PITCH 0 st (bipolar), and the
  sheet's captions. `builtin_samples.cpp` is not the window's path: see "For win".
- **Echo (SC-505).** The readout under each knob is drawn with `drawFittedText` inside the knob's own box
  (`src/juce/ui_builtin_cards.cpp`, the end of the card button's paint), so the painted value cannot leave its
  43-pixel box (`builtin_cards/echo.hpp`, ids 32 to 42). What overlapped in the walk is likely drawn while a
  knob turns, outside that paint. Echo needs the Pd backend to be drawn at all (`adi_ui_shell_tests
  --builtin-card org.adidaw.builtin.echo` refuses it in a build without Pd), so it could not be seen here.

## For win

- **The Browser's right-click reaches the computer's folder already:** "Show in File Manager" on a file row and
  on a Place (`BrowserPanel::addRevealItem`). Live's is named "Show in Explorer" / "Show in Finder"; nothing was
  built or renamed here.
- **The session suite's check 6b** ("Utility is not available through this built-in loader") fails in a build
  without Pd, as on main: recorded by win as the test's, not fixed on this chain.
- **The Windows checker:** at `62f6386a4` MSVC stopped on C4456 in the Show in Browser check, which clang's
  `-Wshadow-all` had not been run on (it was run on the page's sources only). Fixed at `cd300a515` and proved by
  the repository's own Windows workflow (above), so the head to land is `cd300a515`.
- **Answered on 1 December:** Auto Fades' three switches and a track's way back to the song's are built
  (`51b5a3e6e`).
- **Answered on 2 December:** Color Cab's three controls and `src/juce/builtin_samples.cpp` are the Codex work
  seat's; not touched here.
- **"Hear it while you change it" needs the engine** (the fade editor, above): a looped preview of a range that is
  not the song's loop, and a fade heard in playback before it is stored. Whose, and when?
- **Slide the cut:** is moving where the ramps meet along the overlap, both centred on it, what the sheet means, or
  should the two curves be warped to cross elsewhere inside the same fade?
- **The setting for Shift on fade drags (ADR-0276 d2)** has no key in Settings; the window's seam is ready
  (`setShiftFadeRelation`). The key is the engine's (`src/adi/settings/**`).
- **Shift for snapping from hit to hit** (fades-3 part 2 names no key): is Shift the one wanted?
- **A drag from the line with several clips selected** moves every clip's line (fades-3 part 3) instead of adding a
  point and dragging it; a click still adds one. Is that the reading wanted?
- **Should the fade editor's "Shared across clips" start from the relation last picked at the pointer?** It starts
  at Same length; the two lists share their order and names.
- **The automation mission (3 December): its chain already exists, so I did not build it.** When I came to create
  `basics/automation-live-chain` from main, it was on the remote with 14 commits from this account
  (`d3df7de10` SC-513 to `93b012d1b` SC-519, then seven follow-ups to `28c985979`, 20:48 to 21:13 UTC), no
  session attribution, its CI runs dispatched. No cloud session of mine made it; another seat is on it. I did not
  push to it or start a second copy. Who carries SC-513 to SC-519: that seat, or should I take its chain over or
  build after it? Meanwhile I read it (read only, at `28c985979`) against your seven rows and rules, each finding
  put to a refuter; **14 confirmed, 11 distinct**, for whoever lands it (lines are on `28c985979`):
  - **SC-513, Stretch and Skew on a fader lane commit linear in dB** (`ui_arrangement.cpp:5802`,
    `finishAutomationTransform`'s `std::lerp(range.minimum, range.maximum, fraction)`; `automation_clipboard.cpp:455`):
    the lane and the handles are on the fader's scale, so a release lands off its preview (Top handle to half
    height: +6 dB becomes -32 dB, drawn at about 36 %, not 50 %), and a skew misses its line.
  - **SC-513, a transform refits a trimmed slice in dB** (`automation_clipboard.cpp:487-503`) while the engine
    now evaluates it in meter depth (`curves.cpp:121-127`): a step at the selection's edge (about 1.5 dB in a
    worked case), the slice ends can be pushed past -60 or +6 dB where the scale clamps; no check catches it.
  - **SC-513, SPEC's "existing songs" is not exact** (`SPEC.md:635`): retained trimmed segments on fader lanes
    hold guards written under the old rule and now jump at their cut points (about 9 dB in a worked case: -35 dB
    guard, -25.7 dB after it); the beat-axis paragraph (`SPEC.md:603`) has no date and does not say that segments
    across a tempo change, retained slices included, play a different shape.
  - **SC-513, Insert Shape still builds in linear dB** (`ui_arrangement.cpp:5436`, ADSR at `5452`): on a Volume or
    send lane a sine, triangle or ADSR now comes out bent toward the foot, a visible change outside the rows.
  - **SC-514:** the Light theme's `automationInactive` (`theme.cpp:250`, `0xffbd747e`) is darker than the active red,
    not a pale tint; `paintReplacement` (`ui_arrangement.cpp:5127`) strokes a draft on a lane not being edited in
    full red; the pixel checks (`test_ui_shell.cpp:33389`) sample the dot, not the line.
  - **SC-515:** the readout's check (`test_ui_shell.cpp:33331`) does not cover the shadow or the dark text.
  - **SC-516:** the hover highlight of a transform handle is gone (`ui_arrangement.cpp:5876`), a change no row asks for.
  - **SC-518:** a segment click with a 1 to 3 px tremor adds a breakpoint (`ui_arrangement.cpp:6498`, no slop:
    #865's 4 px rule); a click that used to insert a point now selects the segment, and the double-click that
    inserts has no test (`ui_arrangement.cpp:8814`).
  Three claims were refuted (the selection fill's opacity, the skew line's corners, the handles hidden while one
  is dragged). Nothing was changed on that branch.
- **Done on the Crossfade tab with nothing else edited** makes the crossfade the tab shows on clips that have
  none, and writes nothing where one exists untouched; an untouched crossfade is never written beside the other
  tabs' edits (Gemini's A1.1 case d). Is that the reading wanted?
- **"Hear it while you change it"** was taken out, not built: it needs the engine to loop a range without the
  song's loop and to play a fade before it is stored.
- **The fades chain landed** (to `071242149`, with main's review-fixes-window): nothing left on it from here.
- **The automation takeover (`basics/automation-live-chain`), where it stopped on 5 December** (the weekly
  usage limit cut the run): four of the eleven fixes are on the chain, pushed, each with its tests and a
  review of its own, each finding put to a refuter and the confirmed ones fixed in the commit:
  `4fe7eb886` Stretch and Skew on a Volume or send lane commit by fader height, so a released handle lands
  where its outline showed (F0/F4/F9); `0d5ae9192` a trimmed Volume slice is refitted on the scale the lane
  plays, no step at the selection's edge, a quiet pair of knots keeping its slice (F1); `d9375c80e` SPEC §6.3.3
  says how existing songs change on fader and beat curves, trimmed segments included, with worked numbers
  checked against the engine (F2); `14a0dc848` Insert Shape on a Volume or send lane follows the fader's scale
  (F3/F10). Still to do, in this order: the Light theme's tint and the line's pixel check (SC-514, F6, F11; a
  first draft kept as a patch, not committed), the segment click's 4 px slop (SC-518, F5), the draft's colour on
  a lane not edited (SC-514, F8), the readout's shadow and dark text checked (SC-515, F13), the handles' hover
  (SC-516, F7), the double-click insert's test (SC-518, F12); then main merged (its e07cc74d5 tests assume a dB
  floor and need restating on the fader scale at the merge), the suites, Windows, and "PR requested". Not
  marked "PR requested" yet. Two points for you, parked by the run: the engine switches to beat progress on
  `constantFramesPerTick() == 0` while edits use `edit::TimeMap::variableTempo_` (they differ only for a ramp
  whose tempos are all equal); and SPEC §9.2's sentence on `automation_segment_ranges` could point to §6.3.3's
  beat progress.
- **Now on DF-E123** (the sanitizer faults), from main; the automation fixes resume after it.
- **DF-E123, the sanitizer faults (7 December): three PRs, for win to land.**
  - [#878](https://github.com/arieladi/Adi/pull/878) (`basics/df-e123-launch-midi` @ `dcd7a2df9`), fault 1,
    with the DEFERRED row: `adi_launch_midi_tests` freed the runtime's nothrow `new` (std::stable_sort's
    temporary buffer in `LaunchMidiClip::prepare`) with its own `free`; it now takes
    `tests/replace_operator_new.hpp`. Not possible outside the test. PR requested.
  - [#879](https://github.com/arieladi/Adi/pull/879) (`basics/df-e123-pd-ubsan` @ `a582317de`), fault 3: UBSan's
    function-type check off for `libpd_static` alone, under clang alone (Pd calls every method through its
    registered signature by design); behind it the object-walk fuzz showed a float-to-int overflow in Pd's
    `canvas_connect` (that check off for libpd too) and a 169-byte leak in Pd's `canvas_msg` on malformed text
    (named in `tools/sanitizers/lsan.supp`). All 28 Pd suites pass under the sanitizers. PR requested.
  - [#880](https://github.com/arieladi/Adi/pull/880) (`basics/df-e123-sanitizer-job` @ `c21710408`, merging the
    two): `tools/run_sanitizers.sh` and CI's `sanitizers` job (clang ASan + UBSan, leaks on, 30 suites
    counted), in the gate; closes DF-E123. Locally 30 of 30 pass (clang 18); on GitHub, its own run
    47814303831, job `sanitizers`: clang 21.1.8, 30 of 30 pass, 14 minutes. PR requested.
- **DF-E123 (2), parked: `adi_native_plugin_host_tests` did not time out here.** With the CLAP fixture built,
  under the sanitizers, on main at `8a0c1e50a`: 0.1 s a run; 30 repeats and 20 under full CPU load pass; with the
  fixture missing it fails in 8 s, with a host that never answers in 5 s, with one that dies at once: no hang,
  and not slow, so no timeout to propose. Can you send your failing output (or the commit, compiler and ctest
  command)? The `sanitizers` job now runs it on every PR.
- **Proposed, not done (DF-E123):** about 110 other suites replace only the plain `operator new` forms, the
  same latent fault as fault 1; none trips today because their code does not use the nothrow or aligned
  forms. A sweep to `replace_operator_new.hpp` would close it for good. And for Pd: instead of the two
  switched-off checks and the leak suppression, `canvas_connect`'s range check and `canvas_msg`'s free could
  go through the existing Pd overlay (`src/juce/pd_loader_fix.cmake`), if you want Pd changed rather than
  the checks narrowed.
- **8 December.** [#881](https://github.com/arieladi/Adi/pull/881) (`basics/link-expiry-test` @ `f72653117`, base
  main): the expiry of a completely primed Link tempo candidate is tested (Gemini's review of 559617c57): the
  gate let go, the candidate primed, the budget passed: prepare false, the candidate retired, 120 BPM kept. One
  owner-only, read-only seam, `Session::externalTempoCandidateForTest()`. The check fails with the retirement
  taken out; 20 runs and the sanitizers pass. PR requested.
- [#882](https://github.com/arieladi/Adi/pull/882) (`basics/operator-new-sweep`): 96 suites take
  `replace_operator_new.hpp`; `test_launch_midi` is left to #878; 19 are left as they are and listed in the PR
  (failure injection, a size, a delete that does more, builtin_realtime's own macros): moving them needs a
  throwing or size-seeing hook in the header, a design change I did not force. The review of the swap found one:
  `gesture_graph`'s counter throws its injected failures, put back. Full Debug suite 374 of 377 (6b, the root-only
  probe, and gesture_graph's first version, since put back and passing); the sanitizer script 30 of 30 with
  #878–#880 merged in. PR requested.
- **Seen, not chased:** #878's first CI run timed out `adi_ui_document_tests` on ubuntu gcc (600 s; its output
  stopped after the recording-recovery checks), a suite #878 does not touch; re-run green; main's five runs
  before were green. The log is kept. `adi_session_warp_integration_tests` passed in my -j3 run (94 s); not seen
  failing.
- **The automation chain (`basics/automation-live-chain`), its seven fixes done (8 December): PR requested.**
  Each with its tests, each reviewed, every confirmed finding fixed in its own commit: `e87f63f06` SC-514, a
  pale tint for the envelope of a lane outside the edit in every theme, a `theme.cpp` token for each, and the
  line's own pixels checked (F6, F11; the Light theme's tint from the saved patch); `e12c75af6` SC-518, a
  segment click with a 2 px slip still selects the segment (F5; main's `pressMoved` had fixed it, the test is
  new); `1c3e8e960` SC-514, a draft in a lane outside the edit takes that lane's tint, the edited lane's still
  red (F8); `55f5e01fb` SC-515, the readout's shadow, dark text and value checked (F13); `9f6c4513d` SC-516,
  the hovered transform handle highlighted again (F7); `56b9075a1` SC-518, a double-click on a curved segment
  cuts a breakpoint in and keeps the curve played on both sides; on a stepped lane at the held value; the grid
  snap paths tested (F12). Merges with main at `f3c8a0775` without conflict. Windows: the UI workflow on
  `56b9075a1` stopped at "Fetch pinned sources" (below), so it ran on `basics/automation-live-chain-proof`
  (the chain merged with the PFFFT fix, not for landing): run 48286396714, MSVC `/W4 /WX` green on Windows,
  macOS and Ubuntu.
- **Gemini fixes done** (the review of `e12c75af6`, LAND AFTER FIXES), on the same branch, each test seen
  failing first: `a2d83fb2d` (1) a transform handle dragged to the foot, or under it, writes silence (-150 dB),
  not -70 dB (SPEC §6.3.3); (2) Insert Shape's troughs and ramp ends at the foot are silence; (3) a
  double-click that adds a breakpoint selects it and gives its lane the keys, so Delete and the arrows act on
  it, as in Live (all three of its paths); (6) a refit at one meter depth is held to the lane's range, as the
  refit between two depths was. (4) and (5) were already fixed: `1c3e8e960` (F8) and `9f6c4513d` (F7).
  `0965cc62c`: the review of `a2d83fb2d` (three lenses, each finding put to two refuters) confirmed one: Insert
  Shape did not clamp silence to a lane stored with a floor above -150 dB (legal in the format, never made by
  ADI), so a shape there was refused; the trough now goes to that floor, as the transform's does; tested.
  **Please land the chain, `basics/automation-live-chain` @ `0965cc62c`.** Linux at `0965cc62c`: the whole
  tree, `ctest -LE performance` 375 of 377 (check 6b without Pd, and the read-only save probe, which needs a
  user who is not root); the window suite 7318 checks with only the two known projects-folder lines.
  Windows: run 48318561757 on `basics/automation-live-chain-proof` @ `18c713237` (the chain at `0965cc62c`
  with the PFFFT fix, not for landing; delete it when you like), MSVC `/W4 /WX` green on Windows, macOS
  and Ubuntu.
- **Every CI run stopped at "Fetch pinned sources" from 8 December:** Bitbucket deactivated PFFFT's upstream
  workspace ("deactivated due to inactivity", HTTP 403). `basics/pffft-mirror` @ `eff6ec288` reads the same
  pinned commit, `02fe7715…` (tag v1.0.0), from bungee's own organisation's copy, as the pthreads4w row reads
  a mirror; the tree is byte-identical to the one fetched from Bitbucket before. You opened it as #883, landed 9 December.
- **The records of 9 December: [#887](https://github.com/arieladi/Adi/pull/887) (`basics/records-1209` @
  `3625597da`, from main), for you to land. PR requested.** A: the DECIDED lines on Redux and Shifter
  (matched, not cloned: ADR-0284 d4), Shifter's delay (ADR-0283 d13 over ADR-0247 d9; planned, SC-603),
  Session View as the LIVE window (ADR-0280 d1; Tab kept, as that entry keeps it), the Stack's lens
  (ADR-0280 d4; its removal deferred, main's STACK still grows the row under the pointer) and the plug-ins'
  public repository (ADR-0284). B: DF-E124 (Bitwig's devices and modulation as a goal), DF-E125 (Linux with
  a professional PCIe card through ALSA), DF-R16 (his plug-ins on macOS as VST3, CLAP and AU), his ask on
  DF-W79, and from the Cubase 16 intake SC-674 to SC-676 and DEV-39, reserved in RESERVATIONS (whose DF-E
  line was one behind). C: ADR-0285, a DRAFT for you to check against his words. Not settled, for you:
  - **ADI Prism:** no entry, log or PR says it leaves the suite; ADR-0284 does not name it. If he said so,
    an entry is owed; the line says only that no entry settles it.
  - **His words of 1, 4, 8 and 30 November/December** (AU, the PCIe card, the spectrum default, Bitwig,
    "please take all that you recommended") are not in the repository; the rows quote only what your job
    quotes. Entries are owed for AU (it adds to ADR-0278 d14), the Info box default (ADR-0244 d7, ADR-0257
    d12 say spectrogram) and the Cubase 16 intake. So DEV-39 is a refinement, not decided.
  - **ADR-0285's readings:** a single click on the Info box restarts its picture (the building seat's
    choice); Auto-zoom read as not crossing ADR-0280 d4's "no automatic zoom" (his switch, acting on a
    choice).
  - **Left as they are, out of this job:** `collab/SEATS.md` still says the plug-ins' repository is private
    and lists Prism; FEATURES, BUILD-BRIEF, LANES and the feature index list Prism; PLAN TM-SV-05 still
    puts Session View in the main window's centre; parity 7.3 row 31 still marks Use Large Track Height
    built; DF-W79 has no DECIDED line.
