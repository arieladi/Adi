# Basics device parity

SC-481, SC-482 and SC-483 are the review queue in the [28 November parity prompt](../prompts/2026-11-28-device-parity-lists.md). The review records the code and tests on `origin/main` and places each model feature on the proposed device card.

| SC | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| SC-481 | `basics/parity-lists` [21878d0af328](https://github.com/arieladi/Adi/commit/21878d0af32804e701b09f6380ef88efdeb86cee) | 178 features with card placements and PLAN coverage. Recorded the sound comparison and measured difference for each of the seven implemented Shapers. | Cableguys v3.6 manual and the clones seat’s measurements. Shaper core, stage, registered Pd and Session suites passed. | PR requested |
| SC-482 | `basics/parity-lists` [1caf68894e73](https://github.com/arieladi/Adi/commit/1caf68894e733f6205a193fe4aa0db4fd6a06ac1) | 89 features mapped to ADI code, proposed card locations, proving checks and PLAN coverage. | Live 12 Instrument Reference §31.11. OneShot core, Pd and built-in device suites passed. | PR requested |
| SC-483 | `basics/parity-lists` [8d11282e9395](https://github.com/arieladi/Adi/commit/8d11282e9395659608b8c9047481b1c5daa826fa) | 116 features mapped to ADI code, proposed card locations, proving checks and PLAN coverage. | Live 12 Instrument Reference §31.10. Sampler and built-in device suites passed. Source anchors and table counts checked. All 14 targeted headless CTests and six validators passed. | PR requested |

## Joined OneShot and Sampler chain, 29 November

The comparison uses Win’s published `basics/oneshot-sampler-chain` at `7cf6790e1`. The two instruments use the Simpler and Sampler sections of the Live 12 Instrument Reference. [Baseline](https://github.com/arieladi/Adi/commit/7cf6790e1bdfe9bf34306b03a55c7293a41caa0b) · [Comparison](https://github.com/arieladi/Adi/blob/basics/oneshot-sampler-chain/adi_daw/docs/review/device-parity-2026-11-28.md)

| SC | Head on the joined chain | What changed | How it was proved |
|---|---|---|---|
| SC-482 / SC-483 | [86d0dd51d](https://github.com/arieladi/Adi/commit/86d0dd51d) | Added the `on the chain` column. OneShot has 51 `has`, 22 `part`, 16 `missing` and 0 `out`. Sampler has 34 `has`, 50 `part`, 32 `missing` and 0 `out`. | Checked the 205 scores and their source links at the published baseline. |
| SC-482 / SC-483 | [25a1f240d](https://github.com/arieladi/Adi/commit/25a1f240d) | Shared sample playback data and kept the two instruments’ selection mappings. | Compared 102,800 bytes of pre-change and post-change stereo renders for the two instruments. The renders matched exactly. |
| SC-482 | [6aa64f070](https://github.com/arieladi/Adi/commit/6aa64f070) | Loaded an unwarped clip’s region and forward loop into OneShot through the project command. | Document and sample-slot tests cover source bounds, rendered playback, and one Undo. |
| SC-482 | [44b163611](https://github.com/arieladi/Adi/commit/44b163611) | Saved manual slice markers in source-bound state beside the sample. | Legacy and new state reopen and render at the right markers. Edits leave the sample hash intact. Preset recall and Undo exercise both formats. |
| SC-482 | [1a3a43fd6](https://github.com/arieladi/Adi/commit/1a3a43fd6) | Preserved authored Transient markers across sensitivity changes. | DSP and project tests check marker order, playback and the 64-slice cap. |
| SC-482 | [c3f2fad84](https://github.com/arieladi/Adi/commit/c3f2fad84) | Added Re-Pitch Warp, beat-duration fitting, and half and double duration. Added OneShot parameter IDs 81–83. | Core and hosted Pd tests check tempo changes and the pitch-rate link. Independent stereo renders with Warp off matched the prior output exactly. |
| SC-483 | [e99d40c35](https://github.com/arieladi/Adi/commit/e99d40c35) | Validated the four stored fade positions per hosted range. Preserved the older bank format and its fade law. | Sampler tests check positional round trips, malformed input and bank recall. |
| SC-483 | [e35a0322c](https://github.com/arieladi/Adi/commit/e35a0322c) | Covered saved named multisample presets. | A recalled preset plays both mapped audio sources at the stored gain. Undo restores the earlier sound. |
| SC-483 | [cdd6e760a](https://github.com/arieladi/Adi/commit/cdd6e760a) | Covered saving and inserting a mapped Sampler as the default. | Project tests check both zones, embedded audio, exact playback and Undo. |
| SC-482 | [ff6292eee](https://github.com/arieladi/Adi/commit/ff6292eee) | Carried a two-endpoint Re-Pitch clip’s musical bounds and loop into OneShot. | Tests cover loop and End bounds, rejected maps and the unwarped import path. The exact head passed 10 targeted Linux Debug CTests with Pd and warnings as errors. All 11 changed C++ translation units also passed explicit shadow checks. |
| SC-482 / SC-483 | [c43ddcb7a](https://github.com/arieladi/Adi/commit/c43ddcb7a) | Added a Windows instrument check for Pd and MSVC `/WX` in the same build. | The workflow passes Actionlint and selects the same ten targeted CTests. |
| SC-482 | [81b1a2157](https://github.com/arieladi/Adi/commit/81b1a2157) | Imported interior Re-Pitch markers into source-bound Warp state separate from PCM and slices. | Tests cover distinct slopes, tempo and mode changes during a note, Beat Slice, loop wraps, reopen, named and default presets, Undo, and callback allocations. |
| SC-482 | [1cbf8baab](https://github.com/arieladi/Adi/commit/1cbf8baab) | Kept the real-time Warp lookup off the MSVC Debug iterator proxy lock. | The callback searches the immutable marker array directly. |

The exact `1cbf8baab` Linux Debug build passed ten CTests with Pd enabled and warnings as errors. These include the document, preset, real-time allocation and WTS-01 session suites. Its Warp-off stereo output matched the original joined baseline across 102,800 rendered bytes from both instruments. [Native Windows Pd and `/WX` run for this revision](https://github.com/arieladi/Adi/actions/runs/46263144613)

Parity work still includes time-stretching Warp modes with independent pitch, the waveform clip-drop and marker gestures, and Sampler’s device conversion, oscillator, multi-LFO and MIDI/MPE routing. These gaps remain in the comparison.
