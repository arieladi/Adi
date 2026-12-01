# The Export page, from its three sheets

The window seat builds the Export page from the three agreed sheets
(`collab/window/design/proposals/export-1`, `export-2`, `export-3`), by ADR-0270 and ADR-0272, and after an
export the file in ADI's own Browser (ADR-0275 d3). The order is the director's: sheet 1 whole, then sheet 2's
four columns and presets without the command line. Sheet 3 and the command line wait for the engine.

Chain: `basics/export-page-chain`. This log: `basics/export-page-log`.

| SC | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| SC-471, SC-470, SC-469 | `basics/export-page-chain` @ `c99f49a94` (first pushed at `e2c3e7a59`) | **Sheet 1, whole.** Set up (What, File, Level, Where; "Before it starts"; the length, time and size; Cancel and Export), Running (the page dimmed, the bar, the bar of the song, the percent and time left, Cancel) and Done (the file written, its length, format, size and level, Close). | `adi_ui_shell_tests` in Debug with no display; CI's 27 UI suites; the export probes; a three-way review before the commit. | PR requested |
| SC-471 | `basics/export-page-chain` @ `62f6386a4` (sheet 2 `7cfff7b91`, its review's fixes `a85fae851`) | **Sheet 2, the advanced side.** Simple or Advanced in the page's head strip; four columns (what to export, which parts, in which formats, names and what will be written); presets kept in the user's app data. One file for each source, part and format ticked, named as the list shows them and resolved by the renderer's own `resolveName`; two files that would take one name are refused by that name. A source that cannot be rendered is left out by its name with its files (ADR-0270 d2); "a text file listing what was exported" is written beside the files after their delivery is settled. | `exportAdvanced` in `adi_ui_shell_tests` (the four columns, the jobs, the refusals, the names, presets, the sheet's measures); the app's batch probe through the advanced side's admission; a second three-way review (28 findings confirmed, all fixed or listed below). | PR requested |
| SC-470 | `basics/export-page-chain` @ `62f6386a4` (`f02378f2f`) | **Show in Browser (ADR-0275 d3).** The Status Bar's one button after an export opens ADI's Browser at the file's folder with the file selected (several files: the first). In a Place: the Place chosen, its folders opened, the file selected; a file not yet indexed asks for a rescan and is selected when it comes in. Outside every Place: under Current Project, selected. The Done note says the same. | `adi_ui_shell_tests`: a file in a Place, one not yet indexed, one outside every Place; the button's words fit its width. | PR requested |
| — | `basics/export-page-chain` @ `11c0bfb9a`, `62f6386a4` | **Merges of main**: #853 (the export-safety follow-ups) and main at `787c4ebe3` (#854 to #857). The page keeps the safety work: the owner's admission check given to the page and first under "Before it starts", every track a batch asks for admitted (`batchAdmissionTracks`), Selected Tracks Only for a hardware-MIDI-only track, the doors closed to edits and saves while an export runs, delivery settled only after the cancellation and rollback checks. | The full headless suite and the window suites (below). | PR requested |

| — | `basics/export-page-chain` @ `cd300a515` (merge `a699f8d1b`, fix `cd300a515`) | **Left out of the last landing: MSVC `/W4 /WX` stopped on C4456** in `tests/test_ui_shell.cpp` (`exportPage`): the Show in Browser check (`f02378f2f`) named its file `exported`, hiding the function's `std::optional<ExportChoices> exported`. The file is now `inPlace`. **Merge of main at `21e5aaab6`** (#859: the export-safety, saving, navigation and recording chains), two conflicts, both sides kept: in `src/adi/render/queue.cpp` main's `unavailableDevices` (its `Control`, the bypass only for a foreground export with a warning handler) over this chain's `forEachUnavailable`, which `unavailableForExport` still shares; in `src/juce/ui_main.cpp` `beginAudioExport`, main's lease taken by the document's `beginExport` and this chain's `rendering` flag. | Linux, the whole tree, the full headless suite and the window suites (below). Windows: the repository's Step 7 UI workflow, dispatched on `cd300a515` (run 46677258054): MSVC 19.4 with `/W4 /WX` built the shell and every window suite, the 27 window tests passed, the four Export checks in the real program passed, the native window smoke passed. | PR requested |
Files of other seats touched: `src/adi/render/queue.cpp` and `queue.hpp` (engine: `unavailableForExport`, the
render's own filter for unavailable plug-ins), `src/adi/ui/export_choices.hpp` and `export_preferences.hpp`
(export), `src/juce/ui_browser.cpp` and `.hpp` (the Browser: `revealExported`).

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

## For win

- **The Browser's right-click reaches the computer's folder already:** "Show in File Manager" on a file row and
  on a Place (`BrowserPanel::addRevealItem`). Live's is named "Show in Explorer" / "Show in Finder"; nothing was
  built or renamed here.
- **The session suite's check 6b** ("Utility is not available through this built-in loader") fails in a build
  without Pd, as on main: recorded by win as the test's, not fixed on this chain.
- **The Windows checker:** at `62f6386a4` MSVC stopped on C4456 in the Show in Browser check, which clang's
  `-Wshadow-all` had not been run on (it was run on the page's sources only). Fixed at `cd300a515` and proved by
  the repository's own Windows workflow (above), so the head to land is `cd300a515`.
