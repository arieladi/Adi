# Built-in device panels

DEV-36 follows ADR-0267 and ADR-0243. The images show parts of the approved sheets and the corresponding Device View panels captured headlessly from the Debug app components. The sheets use illustrative settings. The captures use factory settings and generated audio through the normal document, device feed and analysis paths.

[Agreed look, sheet 3](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-3.png)

The chain started at `origin/main` `17faaa0ea`. A merge check against `ad3fcbebd` after #853 landed was clean.

The full Linux Debug headless run passed **385 of 385** with `ctest -LE performance --parallel 2`. The five-job run hit a Link Warp preparation deadline. Link passed by itself and in the full two-job rerun.

The same source built the full ADI app and verification targets on Windows with MSVC Debug `/WX`, JUCE and Pd. The device preset, built-in device, UI document and acceptance suites passed. `adi_ui_shell_tests` failed one existing assertion on the runner about JUCE making a plug-in window topmost. [Windows verification](https://github.com/arieladi/Adi/actions/runs/46281994064)

## Color Cab

**PR requested** · `basics/device-panels-chain` · [`b40674736e`](https://github.com/arieladi/Adi/commit/b40674736e16c3c816f4835c7849ed38c35a4fe0)

The source tile, stored colour target, output spectrum, Dry/Wet and stereo meter use the approved arrangement. Main exposes Dry/Wet and its sample slot. Size, Gamma, Smoothing and Pitch Offset in the drawing have no controls on this base, so their space is empty.

[Sheet 8](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-8.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved color-cab](device-panels/color-cab-sheet.png) | ![Built color-cab](device-panels/color-cab.png) |

## Chord Comb

**PR requested** · `basics/device-panels-chain` · [`c2e539993c`](https://github.com/arieladi/Adi/commit/c2e539993c955801467736686b427b3bb96c9f37)

Eight state buttons show the existing fixed chord states and their notes. The transfer uses the actual active comb frequencies. The jazz voicing labels and typed or played note edits in the reference are future device controls.

[Sheet 8](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-8.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved chord-comb](device-panels/chord-comb-sheet.png) | ![Built chord-comb](device-panels/chord-comb.png) |

## Sampler

**PR requested** · `basics/device-panels-chain` · [`010329597e`](https://github.com/arieladi/Adi/commit/010329597ed01e2f02adcba5d7939cf78d106c1c)

The selector and waveform show the actual 32 sample slots. The opened map highlights the active slot over the keyboard. Main’s assignments span the full keyboard and velocity range. The sheet also shows per-zone start, end and root settings that this device has yet to declare.

[Sheet 7](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-7.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved sampler](device-panels/sampler-sheet.png) | ![Built sampler](device-panels/sampler.png) |
| ![Approved sampler-opened](device-panels/sampler-opened-sheet.png) | ![Built sampler-opened](device-panels/sampler-opened.png) |

## OneShot

**PR requested** · `basics/device-panels-chain` · [`eb0fe1cdb5`](https://github.com/arieladi/Adi/commit/eb0fe1cdb540a291024759cbe4c31b07816880f8)

Classic and 1-Shot use the agreed card and open editor, including the actual waveform, trim and loop markers and the extended controls. Slice uses its existing panel.

[Sheet 7](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-7.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved oneshot](device-panels/oneshot-sheet.png) | ![Built oneshot](device-panels/oneshot.png) |
| ![Approved oneshot-opened](device-panels/oneshot-opened-sheet.png) | ![Built oneshot-opened](device-panels/oneshot-opened.png) |

## ADI-Shaper

**PR requested** · `basics/device-panels-chain` · [`a0393141f7`](https://github.com/arieladi/Adi/commit/a0393141f75d135275f69c3f3a6b12b24bab4fd9)

The face shows the active shape over the signal. The opened panel groups all seven stages, three bands and the actual contour point controls. The crossover values are editable in fields.

[Sheet 6](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-6.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved shaper](device-panels/shaper-sheet.png) | ![Built shaper](device-panels/shaper.png) |
| ![Approved shaper-opened](device-panels/shaper-opened-sheet.png) | ![Built shaper-opened](device-panels/shaper-opened.png) |

## Vocoder

**PR requested** · `basics/device-panels-chain` · [`b38ac41a2a`](https://github.com/arieladi/Adi/commit/b38ac41a2a9d19fb2b55131ea520a9f7386bfbb2)

The compact panel groups carrier, levels and filter-bank controls. Its graph edits the actual band gains using handles, with the measured output in blue behind them. The arrow opens the existing full panel.

[Sheet 5](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-5.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved vocoder](device-panels/vocoder-sheet.png) | ![Built vocoder](device-panels/vocoder.png) |

## Resonators

**PR requested** · `basics/device-panels-chain` · [`5a5818b6f5`](https://github.com/arieladi/Adi/commit/5a5818b6f50653505587e11c279a0b197e3d8da7)

The five resonator rows expose their pitch and gain with the global controls beside them. Every declared control fits on the card.

[Sheet 5](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-5.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved resonators](device-panels/resonators-sheet.png) | ![Built resonators](device-panels/resonators.png) |

## Shifter

**PR requested** · `basics/device-panels-chain` · [`03593c248d`](https://github.com/arieladi/Adi/commit/03593c248d0d9a12fdb623773ddb307be115e785)

The primary knob follows the pitch, frequency or ring modulation mode. The lower display follows the active settings and the arrow opens the existing full panel.

[Sheet 5](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-5.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved shifter](device-panels/shifter-sheet.png) | ![Built shifter](device-panels/shifter.png) |

## Phaser-Flanger

**PR requested** · `basics/device-panels-chain` · [`3605e1e466`](https://github.com/arieladi/Adi/commit/3605e1e466c13dd52bb40a17f98dc7561709e89b)

The main control and mode buttons sit above the response and modulation controls. The arrow opens the existing full panel.

[Sheet 5](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-5.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved phaser-flanger](device-panels/phaser-flanger-sheet.png) | ![Built phaser-flanger](device-panels/phaser-flanger.png) |

## Chorus-Ensemble

**PR requested** · `basics/device-panels-chain` · [`ac2747afb3`](https://github.com/arieladi/Adi/commit/ac2747afb35c0fb0ef8f484124c6e5ea71233e59)

The three modes and stereo meter sit above the modulation row, with Amount and Rate prominent. All controls fit on the card.

[Sheet 5](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-5.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved chorus-ensemble](device-panels/chorus-ensemble-sheet.png) | ![Built chorus-ensemble](device-panels/chorus-ensemble.png) |

## Hybrid Reverb

**PR requested** · `basics/device-panels-chain` · [`748e542c1e`](https://github.com/arieladi/Adi/commit/748e542c1edbc1c4a0f07ec3117423ba7a6cf189)

The Impulse sample slot and algorithm envelope share the top row above the routing and Decay controls. The right graph reads the actual decay, delay and freeze settings. The source waveform appears in the Impulse tile. The card follows main’s 14 controls, including the two Predelay time variants.

[Sheet 4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-4.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved hybrid-reverb](device-panels/hybrid-reverb-sheet.png) | ![Built hybrid-reverb](device-panels/hybrid-reverb.png) |

## Echo

**PR requested** · `basics/device-panels-chain` · [`c36f6addad`](https://github.com/arieladi/Adi/commit/c36f6addad20493803d5c32d9acf93188491ed0a)

Echo opens directly to the approved full panel. Time, filter, feedback and character follow the sheet. The panel keeps all 50 controls reachable, including the free and synced time variants. Its full width gives the lower modulation labels room.

[Sheet 4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-4.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved echo-opened](device-panels/echo-opened-sheet.png) | ![Built echo-opened](device-panels/echo-opened.png) |

## Redux

**PR requested** · `basics/device-panels-chain` · [`388dd0bddb`](https://github.com/arieladi/Adi/commit/388dd0bddb9a17283313193615498e583f4849dd)

Rate and Bits share the main row. Jitter, Shape, Octave and Dry/Wet sit above the Pre, Post and DC Shift row.

[Sheet 4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-4.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved redux](device-panels/redux-sheet.png) | ![Built redux](device-panels/redux.png) |

## Overdrive

**PR requested** · `basics/device-panels-chain` · [`ab008e69f3`](https://github.com/arieladi/Adi/commit/ab008e69f3f0c34fe38340d66239b6aeeb47a811)

The Drive dial sits above the real filter response. Frequency and bandwidth can be reached by dragging the node or editing their fields. The fields replace the read-only values in the drawing.

[Sheet 4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-4.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved overdrive](device-panels/overdrive-sheet.png) | ![Built overdrive](device-panels/overdrive.png) |

## Utility

**PR requested** · `basics/device-panels-chain` · [`bf38a67bf1`](https://github.com/arieladi/Adi/commit/bf38a67bf144de732be9aab146f2e61f6041836c)

Gain is the large dial. The channel buttons, polarity, mono, DC, mute and bass mono row sit beside the stereo meter. Width shows its Mid/Side counterpart when that mode is active.

[Sheet 4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-4.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved utility](device-panels/utility-sheet.png) | ![Built utility](device-panels/utility.png) |

## EQ

**PR requested** · `basics/device-panels-chain` · [`c5bfdb622e`](https://github.com/arieladi/Adi/commit/c5bfdb622e8dda1340367bae3af3bb9844a3fd95)

Selected-band Frequency, Gain and Q sit beside the real eight-band transfer and output spectrum. The numbered band cells, pair of banks and mode reach all 87 controls. Audition and Hi Quality appear beneath the meter. The response follows the selected bank in L/R or M/S. A dragged frequency/gain pair makes one Undo step.

[Sheet 4](https://github.com/arieladi/Adi/blob/ab9e4aabd/adi_daw/collab/window/design/proposals/devices-4.png)

| Agreed sheet | Built panel |
| --- | --- |
| ![Approved eq](device-panels/eq-sheet.png) | ![Built eq](device-panels/eq.png) |

## EQ name

**PR requested** · `basics/device-panels-chain` · [`70d76a2711`](https://github.com/arieladi/Adi/commit/70d76a271172bfb019e8f41d486e144d9ab86125)

The built-in is named EQ in the Browser, Device View and newly written history. Old songs and presets still resolve `org.adidaw.builtin.eq-eight`. Only the legacy default name is interpreted as EQ on read. Device IDs, settings, saved rows and custom names keep their existing meaning.

## For win

- Sheet 4 shows the whole Echo. The compact Echo card and its arrow need a drawing.
- The other views ADR-0267 lists as still to draw are OneShot Slice and the opened Phaser-Flanger, Shifter and Vocoder. The floating preset list also needs its sheet.

The Device View and its shell fixture are Window seat files. The native control gesture, the Color Cab display metadata and the EQ compatibility test also touch the device host, engine snapshot and document test.
