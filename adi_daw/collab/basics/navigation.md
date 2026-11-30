# Arrangement and editor navigation, 30 November 2026

Code branch `basics/navigation-chain`, based on `origin/main` at `b93e940e84d934a4505823370d01a101363d1d8c`. Report branch `basics/navigation-log`.

The chain touches the Window seat's Arrangement, Clip View, theme, settings, value controls, and transport UI. The engine changes cover metronome playback and durable clip scale settings. The Mix View changes cover Classic Scope value controls and the shared analysis views.

| Item | Code commit | Change | Verification | State |
|---|---|---|---|---|
| 1 | `a63d1e84` | Mac Control-wheel anchors at the pointer. Command-wheel uses the selection, and track-name positions are translated into the lanes. | Synthesized wheel events on lanes, names and both editors. | PR requested |
| 2 | `5b7c10f1` | Pinch zooms at the pointer across the Arrangement. Option-pinch resizes the track under the pointer. | Synthesized magnify events cover lanes, names, both rulers, scrub and Overview, plus editor regression coverage. | PR requested |
| 3 | `54f3470f` | A discrete wheel notch zooms ×1.6, with pointer fallback for an offscreen selection or marker. | Native-sized synthetic notches, two-notch and smooth deltas across Arrangement and both editors. | PR requested |
| 4 | `284c5fd2` | Shift-wheel pans using the horizontal delta when present and pauses Follow. | Synthesized horizontal Mac and vertical Windows forms in all three views. | PR requested |
| 5 | `9e07cbee` | A downward beat-time ruler drag zooms in at the pointer. | Synthesized down and up drags check direction and anchor. | PR requested |
| 6 | `407e505b` | The hand tool preserves Follow on press and pauses it on a horizontal pan. | Synthesized hand drag and ordinary click exercise the Follow transitions. | PR requested |
| 7 | `8073c973` | `+` and `-` use ×1.6 steps. The geometry and saved view reach the 30th step measured in R3. | A clicked insert marker anchors the steps. Tests also cover both editors, a tiny fit range and close-scale lane, fade, loop, and ruler rendering. | PR requested |
| 8 | `e2e36d88` | Wheel events over the rulers, scrub area and Overview use Arrangement wheel handling. | Synthesized wheel events on each surface check the shared handler and pointer coordinates. | PR requested |
| 9 | `df60a8c3` | The ruler uses `editing.zoomInRuler` for vertical zoom and pans sideways with either setting. | Synthesized drags with the setting off and on. | PR requested |
| SC-366 | `ca2c66ed` | Dragging the minutes-and-seconds ruler pans the timeline. | Synthesized drags test horizontal and vertical movement. | PR requested |
| Track folding | `7170a1c6` | Left folds and Right unfolds the tracks selected in the names. | Synthesized title clicks and key presses cover multiple rows and lane arrow keys. | PR requested |
| SC-371 | `05b5fefa`, references `7d303e7e` | Mappable previous and next locator commands jump to and select a locator. | Synthesized mapped key presses step and Delete removes the selected locator. | PR requested |
| 10 / SC-439 | `855ff7fe` | A time range needs at least four logical pixels of movement. | Synthesized 350 ms holds, 1–3 px wobble, a zoomed-out slip and a longer drag cover lanes and clips. | PR requested |
| 11 | `028c0240`, references `91c9082b` | Selected clip bodies are painted with an opaque selection background below their notes and waveform. The title uses the clip colour. | Synthesized clip selection and software image checks cover audio and MIDI. | PR requested |
| 12 | `c51e41a0` | Delete selects the next surviving visible track or the preceding row if it was last. | Synthesized header selection and repeat Delete cover single and multiple tracks. | PR requested |

## Verification

- Linux Debug GCC with `ADI_WERROR=ON` passed all 372 headless CTests, the SPEC binary layout check, all six repository validators and 6,074 shell checks. All 28 Linux peerless window suites and 4 real-process Export probes passed. The local Debug builds omit linker debug symbols to stay within the workspace disk limit.
- The first macOS, Linux and Windows MSVC window builds passed. The macOS shell suite reported 6,070 checks and two failures, both reference renders changed by item 11. Pixel comparison found the same 3,381 changed pixels in the selected clip body of each fixture. `91c9082b` updates those pixels in the two expected images. [First Step 7 UI run](https://github.com/arieladi/Adi/actions/runs/46480709700)
- The first Linux and Windows shell runs also showed the two new unassigned locator entries missing from all three PC shortcut reference maps. `7d303e7e` copies the generated reference text. All four Windows Export probes passed in that first run. The queued clip-fixture-only run was superseded before it started. [Superseded Step 7 UI run](https://github.com/arieladi/Adi/actions/runs/46484044719)
- Windows MSVC Debug, macOS and Linux window verification passed with `ADI_WERROR=ON` at `7d303e7e108518691970f5e6a3f98ea5754f31a0`. [Current Step 7 UI run](https://github.com/arieladi/Adi/actions/runs/46485226211)
- The first Windows MSVC headless build exhausted runner disk while writing `.ilk` and `.pdb` files at link. [First Windows headless run](https://github.com/arieladi/Adi/actions/runs/46480747279)
- The Windows MSVC headless retry passed all 372 CTests and the repository validators with Debug and `ADI_WERROR=ON`. The runner omitted debugging symbols and incremental linker artifacts. Its checkout `91c9082b` has the same sources and headless fixtures as `7d303e7e`. [Current Windows headless run](https://github.com/arieladi/Adi/actions/runs/46484995361)

## Second part

| Item | Code commit | Change | Verification | State |
|---|---|---|---|---|
| A | `a158335b` | Shared slider precision, focus, delayed click entry, resets and steps across device knobs, mixer controls, Settings, transport, Clip View, Rows, waveform zoom, Quantize Amount, Cue Volume and Classic Scope. | Isolated shared-input probe passed 37 checks. Integrated Debug/Werror shell passed. | PR requested |
| B | `b24f09c6` | Nominal click amplitude 0.8. The Metronome row controls a per-click latched level from −70 to +12 dB. The click soft knee starts at 0.95 amplitude and approaches full scale. Decay grows from nominal above +2 dB to twice nominal at +12 dB. The menu offers keyboard entry for both level rows. | Focused Linux Cue Monitor and Transport Settings passed 620 checks. They cover count-in, tail, rolling clicks, level changes in flight and Cue preview gain. | PR requested |
| Move selection | `bdb5ab59` | Drag and arrow-key moves use committed clip bounds for the selected range and insert marker. Multi-clip selections span the earliest start to the latest end. | Fourteen focused Linux checks passed, including one and two audio tracks moved two bars in both directions across a tempo change. The old code failed eight movement assertions. | PR requested |

## Second-part verification

- The final Linux Debug GCC/Werror source passed 372 headless CTests and 6,221 shell checks. The first shell attempt caught JUCE cursor warping on a software peer. The shared slider now requires a native peer handle before warping. The Clip Gain keyboard test then passed with its software host visible. All 28 Linux peerless window suites and four real-process Export probes also passed on this exact source.
- Windows MSVC Debug with `ADI_WERROR=ON` passed all 372 headless CTests and the repository validators. Its pinned source `fa95e8b0` differs from the final source in two JUCE-only changes, the cursor-warp guard and the Clip Gain test host visibility. [Windows headless run](https://github.com/arieladi/Adi/actions/runs/46496605786)
- The exact source `bdb5ab599821c0476e700aff7bcb8a9f8a994956` passed the full Step 7 UI matrix on Linux, macOS and Windows, including Windows MSVC with `ADI_WERROR=ON`, all four Windows Export probes and the Windows native smoke. [Window run](https://github.com/arieladi/Adi/actions/runs/46500361271)

## Third part

| Item | Code commit | Change | Verification | State |
|---|---|---|---|---|
| C | `802de5f7` | Note Editor themes use dedicated white, darker black and octave-line colours. Highlight Scale defaults off. The Scale and Highlight header targets and their keyboard actions follow the clip's Scale Mode. | Software paint and synthesized input checks across all four themes. | PR requested |
| D | `436ccae4`, test `ec45f941` | Audio and MIDI Clip View show Scale, Root and Name in one row. Each chooser has its own mixed indicator. A clip remembers its root and name while Scale Mode is off through a clip-scoped advisory extension in the existing `.adi` format. | The integrated Linux Debug/Werror clip-properties suite passed 101 checks, including reopen, Undo/Redo, copy, split, deletion and clip ID reuse. Synthesized picker and mixed-selection input checks passed. The headless note-edit test checks that reactivation restores the remembered values even after the project scale changes. | PR requested |
| E | `938217f0` | The Info spectrogram shows a one-pixel crosshair and a bounded frequency, pitch with cents, and dBFS readout drawn from the displayed history cell. It polls the pointer so the Info box receives clicks. The change reuses `e4db45806`, `a31c571e3` and `d6eff615e` from the Mix View chain. | The integrated Linux shared-spectrum suite passed 558 checks, including a 440 Hz sine near A3 at −6 dBFS, crosshair and box geometry, and parent hit testing. | PR requested |

## Third-part verification

- The source at `938217f00f6a13b3ce4b78d7aefc94dca77fc28c` passed the hosted Linux, macOS and Windows window matrix, including Windows MSVC with `ADI_WERROR=ON`, the native smoke and all four Export probes. It also passed all 28 local Linux Debug/Werror peerless window suites and four local real-process Export probes. The Linux ABI check and six repository validators passed. The published head `ec45f9416751efa7ac6fc494126b93caedfdb298` adds one headless-only test update. [Window run](https://github.com/arieladi/Adi/actions/runs/46508234080)
- The first Linux headless run passed 369 of 370 standard suites. The remaining test expected the old payload when switching Scale Mode off. `ec45f941` updates the expected payload and adds a reactivation check. On the final source, Linux Debug/Werror passed all 372 headless CTests, including both performance suites and both acceptance-labelled suites.
- Windows MSVC Debug with `ADI_WERROR=ON` passed all 372 headless CTests, all repository validators and the SPEC layout check on the exact published head `ec45f9416751efa7ac6fc494126b93caedfdb298`. The first run passed compilation and was superseded during CTest. [Final Windows headless run](https://github.com/arieladi/Adi/actions/runs/46510219156) · [Superseded run](https://github.com/arieladi/Adi/actions/runs/46506186874)
- C and D each update the masked Clip View reference for their own visual change. C changes only the Note Editor region. D changes 1,773 pixels within Main around the relocated Scale and Loop controls.
- The first integrated window run showed the old D reference and a failed Info hit test. The hit test now makes its software root visible during hit testing, as JUCE requires.

## For win

- The 30 November comparison was supplied as a detailed summary. The separately written full comparison has not turned up in the checkout, available refs, or connected sources. The implementation can be checked against that document when it is available. The repo sources consulted include ADR-0129, the director's earlier test queue, the sanity register, and Live 12.4 readings R1–R9 on `basics/live-readings-log`.
- The director's Mac is needed to check real trackpad pinch delivery over lanes, names, rulers, scrub and Overview, Option-pinch track height, real Control-wheel and Command-wheel routing, and the detent magnitude and horizontal Shift-wheel deltas from a Mac mouse. Synthesized JUCE events exercise event handling.
- Live's documented locator keys are user mappings. ADI exposes the two commands in Shortcuts with unassigned defaults. The existing clip-edge navigation keys are retained.
- The post-Delete selection follows the visible regular-track list or the visible return-track list when deleting a return. Main cannot be selected as the next deletion target.
- The director's Mac can confirm physical Cmd-click reset, Control-click context menus, Shift pressed or released mid-drag, pen-tablet cursor behavior and keyboard focus after the native metronome menu opens a level editor. Synthesized events exercise the JUCE routes.
- The shared value controls give the requested gestures priority across the Live, Cubase and Bitwig modifier presets. Bitwig's manual assigns its own Cmd/Ctrl-click and numeric double-click to typing. A separate preset-specific mapping would need Win's ruling. [Bitwig User Guide](https://www.bitwig.com/userguide/latest/user_interfacing/)
- Settings and view controls save their own state. Project-backed parameter resets and typed edits use project Undo. The Arrangement Position field moves the insert marker as a transport navigation action.
- The Live manual describes moving and selecting clips. A direct Live reading is still needed for the selection span after moving disjoint clip picks. The current implementation keeps the moved clips picked and displays their enclosing span. [Live 12 Arrangement View](https://www.ableton.com/en/live-manual/12/arrangement-view/)
- Native `.adi` projects retain the inactive scale choice without a file-format bump. The `.aditxt` projection omits advisory extensions, so a round trip through it loses that choice. Choosing a root or name while Scale Mode is off retains ADI's existing activation behaviour. The Live 12 manual describes inactive clips retaining scale settings. Live 11.0.5 describes those values as grayed out. Win can check the chooser interaction in the current Live version on the director's Mac. [Live 12 Editing MIDI](https://www.ableton.com/en/live-manual/12/editing-midi/#folding-and-scales) · [Live 11.0.5 release notes](https://www.ableton.com/en/release-notes/live-11/#live-1105)
- The director's Mac can confirm pointer polling and Info box clicks over the compact spectrogram on the native desktop, and the three new Clip View controls at his display scale.

PR requested · `ec45f9416751efa7ac6fc494126b93caedfdb298`
