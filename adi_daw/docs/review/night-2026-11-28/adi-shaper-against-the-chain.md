# ADI-Shaper: what is already built but not on main

28 November 2026. Read only, from the local repository. Nothing was built or run here (no compiler on this PC).
Branches read: `origin/main` at `411b3a5ca`; the chain `origin/basics/shaper-chain` at `e96e6fdaf`; its log
`origin/basics/shaper-log` at `4f914731e` (`adi_daw/collab/basics/shaper.md`); the clones seat's log
`origin/clones/log` at `af95bb103` (`adi_daw/collab/clones.md`); the panel stack `origin/clones/shaper-curve-edit`
at `b3d393b36`; ADR-0267 to ADR-0271 on `origin/win/adr-0269`. All file paths below are under `adi_daw/`, and
all line numbers are on the chain unless another branch is named.

## Summary

1. Much of ADI-Shaper's missing sound is already built, on a branch that has not landed: `basics/shaper-chain`. It adds Time, Noise and Reverb, so the device goes from 7 stages to 10 and from 418 controls to 772.
2. On the 178-feature list, main has 21 has, 24 part and 130 missing. The chain has 45 has, 46 part and 84 missing. Both have 3 out. The chain's own log says 43, 48 and 84. After reading the tests I moved six rows: four up, two down.
3. Three of the four "later stages" in the draft's choice A are already built. Only Pitch is left. DEV-31 forbids a second pitch kernel, so Pitch has to be built on the Shifter's.
4. The curve editor (free points, pens, selection, grid, scope trace) exists on `clones/shaper-curve-edit`, not on the chain. It waits for your sheet. Draft row DEV-NEW-1 is about half there.
5. MIDI-note and sidechain triggers work inside the shaper's engine, but the device cannot receive them: its Pd object has only a stereo input. Fixing that is a small job for the Devices seat.
6. The log says every shaper test passes on the chain. The full check of everything was still waiting for a build place. Three other suites failed earlier on timing and have not been re-run alone.
7. Six gathered pieces were measured against ShaperBox only on their own branches. Nobody has measured them again on the gathered device.
8. Each ADI-Shaper on the chain reserves 48 MiB for Time's memory, even when Time is off.

## 1. The chain and what it holds

- Its log says (`shaper.md` lines 3-8) that it lands only on your word and that it opens no pull request. It sits on main's
  merge base `629a48341`. Main has two newer commits, and neither touches a shaper file (read with `git log`).
- 68 commits beyond main and 38 files changed, about 10,400 lines added. All of them are shaper code and shaper tests:
  `src/adi/dsp/adi_shaper*`, `pd/devices/ADI-Shaper.pd`, `tests/test_adi_shaper*`, `cmake/devices/adi_shaper.cmake`,
  plus one line in `src/adi/pd_builtins/adi_shaper_tilde.cpp` and one in `adi_shaper_transport.hpp`. No window file
  is touched (read with `git diff --stat`).
- Stages (read in the code, `src/adi/dsp/adi_shaper.hpp:31-36`): Volume, Width, Pan, Filter, Sweep, Drive, Crush, Time,
  Noise, Reverb. The rack plays them in a saved order, from the Pd ids 716-726 (`adi_shaper.cpp:1585-1600`).
- Controls: the Pd file declares 772 `adi.param` on the chain and 418 on main (counted). The Pd ids run in blocks
  1-463, 536-723, 725-764, 850-858 and 865-936. The engine's enum is the Pd id minus one (`adi_shaper.hpp:42-74`).
- The new engine files are `adi_shaper_time.*`, `_noise.*`, `_reverb.*`, `_audio_trigger.*`, `_follower.*`,
  `_follower_filter.hpp` and `_fold_tables.hpp`. The new suites are `test_adi_shaper_time`, `_noise`, `_reverb` and
  `_follower_filter` (`cmake/devices/adi_shaper.cmake:3-9`).
- **Read in the code: the device cannot hear notes or a key.** The engine has `noteOn`, `useVolumeNotes`,
  `useExternalWidthKey` and a `process(..., KeyInput)` (`adi_shaper.hpp:170-184`, `adi_shaper.cpp:1477-1523`). The Pd
  object makes one stereo signal inlet pair. It calls `process` with four pointers and no key, and it has no MIDI
  method (`src/adi/pd_builtins/adi_shaper_tilde.cpp:30-41`). The clones log (line 991) also says that the Devices-owned
  wrapper must still forward the exact sample and transport revision to `syncAtSample`. Today the transport calls
  `sync(..., 64)` (`adi_shaper_transport.hpp:20`).
- **Read in the code: triggers restart Volume only.** The triggered render is called for the Volume stage alone
  (`adi_shaper.cpp:1532-1537`). The trigger controls are Volume's: Pd 754-759 (Sync, Loop or OneShot, and an end
  point) plus 760-764 (threshold, detail, profile, shift, smoothing).
- **Read in the code: memory.** `prepare` allocates three Time histories of 2^21 stereo frames whether Time is on or
  off (`adi_shaper.cpp:180-184`; `adi_shaper_time.hpp` `capacity = 1U << 21`). The header comment says: "Three
  stereo Time histories require 48 MiB per prepared rack, including bypassed racks" (`adi_shaper.hpp:163-164`).

## 2. The 178 features, on main and on the chain

How I scored: the log's table (`shaper.md` lines 257-447) was the starting point. I checked its "has" rows against
the chain's controls and test functions. For a feature to count as "has", I followed the parity list's own rule
(`docs/review/device-parity-2026-11-28.md` line 5): a working path, plus a test that exercises it. I did not run
any test, so a "has" here means the test exists, not that I saw it pass. The log says that it passes (section 5).
States in bold differ from main. Rows marked "changed from the log" are where my reading disagrees with the log.
"Held on" names a branch outside the chain that holds the row, and that row is not counted.

**Counts.** On main: **21 has, 24 part, 130 missing, 3 out**, the same as the parity list. On the chain, by my
reading: **45 has, 46 part, 84 missing, 3 out**. The chain's log has 43, 48, 84, 3. The difference is six rows: 35, 41,
66 and 143 move up to "has", and 138 and 142 move down to "part".

| # | What the model does (the parity list's words) | On main | On the chain | Evidence on the chain, or where it is held |
|---|---|---|---|---|
| | **Meet the Shapers, pp. 9–28** | | | |
| 1 | The parameter slider shifts the whole modulation curve vertically while retaining its shape until it hits an endpoint. | missing | missing |  |
| 2 | The editor shows which parameter is currently modulated by the curve or follower. | missing | missing |  |
| 3 | The contour reads from a buffer of recent audio to stutter, reverse, slow or scratch playback. | missing | **has** | Time stage, controls 416-463; Time stage, Pd 416-463; tests `test_adi_shaper.cpp:1919-2123`, `test_adi_shaper_time.cpp` |
| 4 | Its vertical time range can follow the LFO length or use fixed musical or millisecond ranges. | missing | **has** | Time Range: Follow, 1/2/4/8 bars, 2.5/10/20 ms |
| 5 | It can jump instantly at hard curve steps or fade the jump to suppress clicks. | missing | missing | the Time curve is Hold or Linear per band (Pd 427, 441, 455); I found no jump-fade control (my reading) |
| 6 | Its editor shows the time offset and the line marking the current buffer’s start. | missing | missing |  |
| 7 | The contour shifts pitch by up to two octaves in either direction. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch); first-generation Pitch on `clones/adi-shaper-sources` is one grain shifter (height, grain); DEV-31 rejects a second pitch kernel beside the Shifter |
| 8 | It offers Complex, Vocals, Drums and Vintage processing for different source material. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 9 | It provides three fixed grain sizes in Complex mode and a continuous grain-size setting in Vintage mode. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 10 | It can shift formants separately from pitch in Vocals and Drums modes. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 11 | It can link formants to pitch so they shift together. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 12 | Density adjusts filling of short gaps when formant and pitch shift differ. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 13 | Its pitch editor can snap the contour to semitone steps and highlight musical intervals. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 14 | It supports fine pitch edits in cents and can reset the whole-semitone offset while retaining the cents. | missing | missing | held on `adi-shaper-sources` / two-head-reader (first-generation Pitch) |
| 15 | The Drive contour controls how hard audio hits the nonlinear stage. | has | has |  |
| 16 | It offers twelve distortion styles, including clipping, asymmetry and wavefolding. | part | part | three styles plus Round Hard Clip, Power Saturation and three Folds; Saturate, HardClip, Rectify (Pd 293) plus Round Hard Clip (928-930), Power Saturation (931-933), Fold Sine/Triangle/Saw (934-936): eight of twelve, my count |
| 17 | It adjusts input and output gain independently around the distortion. | has | has |  |
| 18 | Grip suppresses quiet input to emphasize loud portions of the signal. | missing | missing |  |
| 19 | Push offsets the signal before compatible distortion styles to create asymmetry. | missing | missing |  |
| 20 | Accent changes the response to modulation peaks. | missing | missing |  |
| 21 | Tone blends in low-pass or high-pass filtering as Drive increases. | missing | missing |  |
| 22 | A transfer graph shows how the selected style reshapes the input. | missing | missing |  |
| 23 | It adds a generated or sampled noise source to the input. | missing | **part** | generated White and Pink only; no sampled source; Noise source menu Off, White, Pink (Pd 542, 570, 598) |
| 24 | It provides a categorized library of noise sources. | missing | **part** | two generated sources; no library |
| 25 | It imports user audio for use as a noise source. | missing | missing |  |
| 26 | It gives noise level and pitch independently shaped contours. | missing | **has** | Noise Level and Pitch contours |
| 27 | It trims the noise level separately from the contour. | missing | **has** | Noise Trim |
| 28 | It filters the noise with independent high-pass and low-pass edges. | missing | **has** | Noise High Pass and Low Pass |
| 29 | It can make the added noise mono or audition the noise without dry input. | missing | **has** | Noise Mono and Noise Only |
| 30 | It lets the noise follow the input envelope or duck when that input gets louder. | missing | missing |  |
| 31 | It convolves audio with a selectable impulse response. | missing | **part** | ADI's own generated room; no chosen impulse response; one built-in ADI room, `adi_shaper_reverb.hpp` ("the built-in ADI room") |
| 32 | It ships the maker’s categorized impulse responses. | out | out |  |
| 33 | It imports user impulse-response files. | missing | missing |  |
| 34 | Separate curves control the level fed into the reverb and the level returned from it. | missing | **has** | Room Send and Return contours |
| 35 | It delays the wet onset by a time or song division. | missing | **has** | **changed from the log's part.** Predelay is free time in its lower half (up to 150 ms) and a tempo division (1/16 to 1/4 note) in its upper half: `adi_shaper_reverb.cpp:132-139`; tested `test_adi_shaper_reverb.cpp:135-143` "free and tempo-synced predelays" |
| 36 | It adjusts decay and can cut off the tail at a gated duration. | missing | **has** | Decay and Gate |
| 37 | It scales the impulse-response size independently of decay. | missing | **has** | Size |
| 38 | It narrows or widens only the wet stereo image. | missing | **has** | Room Width |
| 39 | It can clear the tail when playback reaches a hard zero point in the wet contour. | missing | **has** | Clear Tails |
| 40 | It can follow or duck the input envelope to control the reverb tail. | missing | missing |  |
| 41 | Its dedicated dry/wet balance can retain full dry level while bringing in wet signal. | missing | **has** | **changed from the log's part.** The dry/return law (dry stays full up to half mix) is tested at 0, 25, 50, 75 and 100 % in every layout: `test_adi_shaper.cpp:1864-1912` |
| 42 | It filters each band with choices of clean and warm low-pass, high-pass, band-pass, notch and peak circuits. | part | part | Peak added (913-915); no warm circuits, no notch |
| 43 | It offers 6, 12 and 24 dB/octave filter responses. | part | **has** | 24 dB low-pass and high-pass added (916-918) |
| 44 | It independently shapes cutoff and resonance. | has | has |  |
| 45 | Its stereo control offsets cutoff in opposite directions for the two channels. | missing | **has** | Filter Stereo Offset (850-852) |
| 46 | Its Warm filters can add adjustable saturation inside the resonance feedback loop. | missing | missing |  |
| 47 | Its Safe Resonance switch can permit or prevent self-oscillation in compatible Warm filters. | missing | missing |  |
| 48 | Its Hard Distortion switch changes the warm feedback circuit to hard clipping. | missing | missing |  |
| 49 | It draws a filter response that follows cutoff and resonance modulation. | missing | missing |  |
| 50 | It selects a flanger, a phaser or no effect per band. | has | has |  |
| 51 | The phaser offers four all-pass stage counts. | has | has |  |
| 52 | Independent contours control center frequency and feedback. | has | has |  |
| 53 | It can flip feedback polarity to change peaks into notches or alter the flanger’s timbre. | has | has |  |
| 54 | It can shift the left and right center frequencies in opposite directions. | missing | **has** | Sweep Stereo Offset (853-855) |
| 55 | It modulates bit depth down toward one bit and can pass through at maximum. | has | has |  |
| 56 | It can dither before quantization. | has | has |  |
| 57 | It can add a DC bias before reducing bit depth. | missing | **has** | Crush Bias (865-867), round 2 |
| 58 | It independently modulates resampling rate and can pass the input at the host rate. | has | has |  |
| 59 | It can add controlled irregularity to resampling time. | missing | **has** | Crush Jitter (871-873), round 2 |
| 60 | It can low-pass the input before resampling. | missing | **has** | Crush Prefilter switch (874-876), round 2 |
| 61 | It can attenuate treble with an output shelf. | missing | **has** | Crush Treble (868-870), round 2 |
| 62 | It shapes gain between silence and unity. | has | has |  |
| 63 | It trims the gain at the output of the Volume stage. | missing | missing | held on `shaper-curve-edit` (Volume Trim) |
| 64 | It can overlay an external sidechain waveform behind the Volume contour. | missing | missing |  |
| 65 | It pans using an independent contour and stereo balance. | has | has |  |
| 66 | It can use four stereo-balance gain laws or combine the channels before panning. | part | **has** | **changed from the log's part.** Four laws (Pd 925-927), tested `test_adi_shaper.cpp:574-615`; Stereo Transfer (919-921) moves the far channel into the near one and keeps the signed sum, tested `test_adi_shaper.cpp:283-312` |
| 67 | It blends level panning and short interchannel delay. | has | has |  |
| 68 | It sets a maximum Haas delay between zero and 40 ms. | missing | **has** | Pan Delay Range 0-40 ms (922-924) |
| 69 | It draws a vectorscope to show stereo balance and correlation. | missing | missing |  |
| 70 | It shapes side gain from mono through natural width to double width. | has | has |  |
| 71 | It provides a separate width-stage output gain. | missing | missing | held on `shaper-curve-edit` (Width Gain) |
| 72 | It draws a vectorscope to show stereo width and correlation. | missing | missing |  |
| | **Shaper Selection Screen, Shaper Bar and Top Bar, pp. 29–30** | | | |
| 73 | The selection screen adds up to one instance of each available Shaper or Tool to the serial chain. | part | part | ten stages; still no add and remove |
| 74 | Quick presets initialize selected Time, Volume or Reverb stages to useful starting configurations. | missing | missing |  |
| 75 | Clicking a stage selects its controls and chart for editing. | part | part | held on `shaper-curve-edit` (panel) |
| 76 | A stage switch enables or bypasses the module without removing its settings. | part | part | Time, Noise and Room have switches too |
| 77 | It removes a stage and its effect from the rack. | missing | missing |  |
| 78 | Master Bypass returns dry audio while preserving the mix setting for reactivation. | part | part |  |
| 79 | Master Mix scales every stage’s per-band mix together. | has | has |  |
| 80 | A quick guide explains wave-editing gestures. | missing | missing |  |
| | **Preset Library, Preset Browser, Main Menu and Help Bar, pp. 30–34** | | | |
| 81 | It saves and recalls a complete custom setup through a preset library. | part | part |  |
| 82 | It lets the user step through and favorite whole-device presets. | part | part |  |
| 83 | It offers a library filter by name, category, pack, favorite and included or excluded Shaper. | part | part |  |
| 84 | It supplies ready-to-use whole-rack presets for common production tasks and sound-design styles. | missing | missing |  |
| 85 | It provides the maker’s presets and older the model’s libraries. | out | out |  |
| 86 | It syncs its preset library to download new presets and back up user presets. | missing | missing |  |
| 87 | It initializes the entire rack or resets only the selected stage. | part | part |  |
| 88 | It saves and loads a preset as a portable FXP file. | part | part |  |
| 89 | It can set and remove a user-defined startup preset. | part | part |  |
| 90 | It reports the hovered control, preset waveform name or precise point position in a help bar. | part | part |  |
| 91 | It offers display scaling and a high-contrast mode. | missing | missing |  |
| 92 | It can enable OpenGL graphics on Windows. | missing | missing |  |
| 93 | Its menu opens help and exposes update, system-information and licensing actions. | missing | missing |  |
| 94 | It can smooth retriggers to suppress clicks, adding lookahead for triggered Volume. | missing | **part** | Trigger Smoothing switch; the look-ahead is not checked; Trigger Smoothing (Pd 764) adds look-ahead; the added latency is tested (`test_adi_shaper.cpp:2131-2150`); the click fade itself I found no check for |
| 95 | It reports 16 samples of latency while Drive is loaded. | has | has |  |
| 96 | It can reserve Drive latency while Drive is disabled to keep the rack’s delay consistent when switched. | part | part |  |
| | **Wave Presets and Wave Palette, pp. 35–36** | | | |
| 97 | It loads a preset waveform while preserving the other settings in the selected stage and band. | missing | missing |  |
| 98 | It offers a built-in set of waveform templates suited to each Shaper. | missing | missing |  |
| 99 | It ships the maker’s original preset waves. | out | out |  |
| 100 | It keeps user favorite waves available across instances. | missing | missing |  |
| 101 | It imports and exports a collection of favorite waves. | missing | missing |  |
| 102 | It stores up to nine waves tied to their source stage and band within the current setup. | missing | missing |  |
| 103 | It height-matches a loaded wave to the current shape when requested. | missing | missing |  |
| 104 | MIDI notes switch stored waves to their original stages and bands while note C can still retrigger. | missing | missing |  |
| 105 | It automates wave-slot selection separately for each target LFO. | missing | missing |  |
| | **Shaper Oscilloscope and LFO Wave Editor, pp. 36–41** | | | |
| 106 | An oscilloscope overlays incoming and processed audio against the current contour. | missing | missing | held on `shaper-curve-edit` (panel trace) |
| 107 | The scope can show separated stereo, overlaid stereo, peak magnitude or an automatic stage-specific display. | missing | missing |  |
| 108 | The scope temporarily displays a filtered external detector signal while relevant controls are hovered. | missing | missing |  |
| 109 | It draws freely placed points that can be added, moved and removed. | part | part | held on `shaper-curve-edit` (free points) |
| 110 | It makes each point hard, medium or soft independently, allowing hard steps and smooth arcs in the same shape. | part | part | held on `shaper-curve-edit` (corner shapes) |
| 111 | The line pen can draw, resize and repeat straight segments. | part | part | held on `shaper-curve-edit` (line pen) |
| 112 | The arc pen can draw, resize and repeat curved segments. | missing | missing | held on `shaper-curve-edit` (arc pen) |
| 113 | The S-curve pen can draw, resize and repeat segments with an inflection. | missing | missing | held on `shaper-curve-edit` (S pen) |
| 114 | Grid snap can constrain point creation and movement, including straight and triplet grids. | missing | missing | held on `shaper-curve-edit` (grid) |
| 115 | It selects all or several points and can move, scale or skew the selection. | missing | missing | held on `shaper-curve-edit` (marquee and group) |
| 116 | It deletes selected points or clears the entire shape. | missing | missing | held on `shaper-curve-edit` (panel) |
| 117 | It randomizes point positions and weights for a selection or the whole shape, and can keep the rhythm when requested. | missing | missing |  |
| 118 | It applies double-time or triple-time to the whole wave or selection. | missing | missing |  |
| 119 | It nudges the wave or selected points horizontally in grid increments or smaller steps. | missing | missing |  |
| 120 | It undoes and redoes edits independently for each stage and band. | part | part |  |
| 121 | It snaps existing points to the grid. | missing | missing |  |
| 122 | It flips a wave or selection horizontally or vertically. | missing | missing |  |
| 123 | It copies a wave between bands, stages or instances and can scale it on paste. | missing | missing |  |
| 124 | A modulation trace shows the actual processed shape after smoothing and envelope modulation. | missing | missing |  |
| | **LFO Settings and MIDI Setup, pp. 41–43** | | | |
| 125 | It synchronizes the contour to host song position and tempo. | has | has |  |
| 126 | It offers beat lengths from a 128th note to 32 bars with straight, dotted and triplet choices and quick divisions. | part | part | held on `shaper-curve-edit` (sync divisions) |
| 127 | Its free-running clock spans 0.02 Hz to 5.24 kHz and aligns to project position at playback start. | part | part |  |
| 128 | MIDI Pitch mode sets the LFO speed to the note frequency with an octave transpose control. | missing | missing |  |
| 129 | Each band can run with independent clock settings. | has | has |  |
| 130 | It links mode, length and trigger for multiple bands. | missing | missing |  |
| 131 | It progressively smooths hard LFO transitions. | part | part |  |
| 132 | An incoming MIDI note restarts the contour. | missing | **part** | the core takes a note-on; the host's MIDI route to the device is not checked; core `noteOn` (`adi_shaper.cpp:1489-1491`), tested `test_adi_shaper.cpp:2617`; the Pd object has no MIDI inlet (`adi_shaper_tilde.cpp:30-41`), so the device cannot receive notes |
| 133 | An audio transient in the main input restarts the contour. | missing | **part** | Volume contours only (754-759); Volume contours only: the triggered render is called for Volume alone (`adi_shaper.cpp:1532-1537`) |
| 134 | Triggered contours can loop following each restart or play once and hold their end value. | missing | **part** | Volume contours only (754-759) |
| 135 | A triggered one-shot can stop at a movable end marker inside the curve. | missing | **part** | Volume contours only (754-759) |
| 136 | It chooses host MIDI or a hardware port as input and filters to one MIDI channel or all channels. | missing | missing |  |
| | **Audio Trigger Setup, pp. 44–45** | | | |
| 137 | An external sidechain transient can restart the contour independently of the main input. | missing | **part** | the core takes a key signal; the host route is DEV-05; the core takes `KeyInput` (`adi_shaper.hpp:170-184`); the Pd object passes no key (`adi_shaper_tilde.cpp:41`); host route is DEV-05 |
| 138 | The detector only accepts transients above an adjustable threshold. | missing | **part** | **changed from the log's has.** Trigger Threshold (Pd 760) exists, but no test sets it; only the default is exercised (a quiet burst is ignored, `test_adi_shaper.cpp:2206`) |
| 139 | It can audition the detector input after filtering. | missing | missing |  |
| 140 | It limits the transient detector to an adjustable high-pass and low-pass range. | missing | missing |  |
| 141 | It selects Drums, General or Complex transient detection. | missing | **has** | Trigger Profile: Fast, Balanced, Extended; ADI's own three profiles Fast, Balanced, Extended (Pd 762), tested for latency and restart frame; not shown to match the model's three |
| 142 | It adjusts detector sensitivity independently of the input threshold. | missing | **part** | **changed from the log's has.** Trigger Detail (Pd 761) exists, but no test sets it |
| 143 | It advances or delays a transient trigger by up to four milliseconds. | missing | **has** | **changed from the log's part.** Shift 0 against 100 moves the restart from 479 to 863 frames at 48 kHz (`test_adi_shaper.cpp:2153-2167`): 384 frames, 8 ms, so plus or minus 4 ms (my arithmetic) |
| 144 | It can emit a selected MIDI note for each detected transient. | missing | missing |  |
| | **Multiband Editor and Routing and Mixing, pp. 45–46** | | | |
| 145 | Each stage independently splits the audio into one, two or three bands with adjustable crossover frequencies. | has | has |  |
| 146 | Each crossover edge can use a 6, 12 or 24 dB/octave slope. | has | has |  |
| 147 | The band editor displays the input spectrum and modulation values for the selected stage. | missing | missing | held on `shaper-curve-edit` (spectrum) |
| 148 | It solos a band and mutes the other two for audition. | missing | missing |  |
| 149 | It can reorder Shapers by dragging in the serial stage chain. | missing | **part** | the order is saved and played (716-726); no dragging; order saved and played, Pd 716-726; tests `stagePermutations` and `nonlinearOrder`, `test_adi_shaper.cpp:1749-1817`; no drag |
| 150 | Each band independently blends the dry and processed signal. | has | has |  |
| | **Envelope Follower, pp. 47–54** | | | |
| 151 | A switch enables continuous amplitude-driven modulation alongside the LFO for supported stages. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 152 | Attack controls how quickly the envelope rises. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 153 | Hold keeps the detector response up for a chosen duration. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 154 | Release controls how quickly the envelope falls. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 155 | Adaptive Release shortens the recovery from brief peaks relative to sustained signal. | missing | missing |  |
| 156 | Threshold selects the input level needed for the follower to respond. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 157 | Amount sets the strength and direction of the follower’s effect on the target. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 158 | Shift offsets the envelope vertically. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 159 | Depth scales the contour’s modulation range before applying the envelope. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 160 | Add and Multiply combine the audio envelope with the drawn shape in different ways. | missing | **part** | Width (727-753) and the Crush hold rate (877-903) only |
| 161 | The detector can follow the crossover band or use freely chosen frequencies. | missing | **part** | the Crush hold follower only: split band or full stage input (904-906) |
| 162 | Free detection offers independent high-pass and low-pass cutoffs. | missing | **part** | the Crush hold follower only: detector high-pass and low-pass (907-912) |
| 163 | The follower can track an external sidechain independently of the signal being shaped. | missing | **part** | Width follower takes the key; the host route is DEV-05; the Width follower takes the key in the core (`test_adi_shaper.cpp:2531-2616`); the device passes no key |
| 164 | Solo Sidechain auditions the filtered detector signal through the output. | missing | missing |  |
| | **Tools, pp. 55–60** | | | |
| 165 | The Compressor can be placed anywhere in the shaping chain and compresses above a threshold at a selectable ratio. | missing | missing |  |
| 166 | Its attack, hold and release independently shape gain reduction. | missing | missing |  |
| 167 | Its adaptive release responds faster to transient peaks. | missing | missing |  |
| 168 | Manual or automatic makeup gain raises output after compression. | missing | missing |  |
| 169 | The Compressor can filter the detector, use an external key or audition that filtered key. | missing | missing |  |
| 170 | The Compressor can use the shared three-band editor to apply independent settings by band. | missing | missing |  |
| 171 | An Oscilloscope Tool can monitor at any position in the chain without processing audio. | missing | missing |  |
| 172 | The Oscilloscope sets its display length and can trigger from sync, MIDI or audio. | missing | missing |  |
| 173 | It vertically zooms a displayed waveform. | missing | missing |  |
| 174 | It can show left, right, overlaid or split stereo channels. | missing | missing |  |
| 175 | It overlays the external sidechain on the main signal. | missing | missing |  |
| 176 | It freezes and resumes the display while audio continues. | missing | missing |  |
| 177 | It marks above-full-scale input without clipping the audio. | missing | missing |  |
| | **Automation Target Indicators, p. 61** | | | |
| 178 | A shortcut reveals which of the visible controls are automation targets. | part | part |  |

**If the panel stack is joined.** Fourteen rows say "held on `shaper-curve-edit`": 63, 71, 75, 106, 109-116, 126
and 147. I did not score them, for two reasons. The panel has never been joined to the ten-stage device; the clones
log of 25 November (line 44) says the free points were joined only in a private comparison. And its look is not
agreed. My inference: Volume Trim (63) and Width Gain (71) would become "has", since they are sound and controls.
The editor rows (109-116) would become "has" or "part" only after the join is tested.

## 3. The eight draft rows against the chain

The draft is `ADI-parity-plan-rows-draft.md`, section 1a, lines 40-47.

| Draft row | On the chain | On the panel stack (not the chain) | What is left |
|---|---|---|---|
| DEV-NEW-1, curve tools on a selection | not at all | **partly**. Marquee selection; moving, scaling and skewing a group (`src/juce/adi_shaper_panel.cpp:561-600` on `shaper-curve-edit`); snap to 1/32 (line 1409); Line, Arc and S-curve pens that repeat (`adi_shaper_panel.hpp:70`, `penSizes_`, `repeatPen_`) | Randomize (with keep-rhythm); double and triple time; nudge; snap existing points; flip; copy and paste scaled; move the whole curve with the parameter slider; the gesture guide. I found none of these in the panel source (searched for random, flip, copy, paste, nudge). The clones log and the chain log (step 4) both say these belong as plain functions in `src/adi/dsp/` beside the wave bank, with headless tests |
| DEV-NEW-2, shape library and nine slots | not at all | not at all. `AdiShaperWaveBank` (`src/adi/dsp/adi_shaper_wave.hpp` on `shaper-curve-edit`) is the free-point store: 512 point slots shared by 66 curves, at Pd 2049-3072. It is not a shape library or a palette | All of it. It needs MIDI notes to reach the device first (section 1) |
| DEV-NEW-3, presets and ADI templates | not at all | not at all | All of it. The generic preset path on main is unchanged |
| DEV-NEW-4, triggers and sync | **partly**. A one-shot end marker, for Volume only (Pd 757-759, tested `test_adi_shaper.cpp:2169-2179`). Note-on restart, in the engine only (`test_adi_shaper.cpp:2617`) | none | MIDI Pitch rate with octave; linking bands; MIDI channel filter (choice G); hearing the filtered detector; a MIDI note out per transient (choice G). Not in this row, but needed: triggers for every stage, not only Volume (DEV-31), and forwarding notes into the device |
| DEV-NEW-5, per-band follower | **partly**. A full follower (On, Add/Multiply, Amount, Depth 2x/4x/8x, Offset, Threshold, Attack, Hold, Release) on Width (Pd 727-753) and on Crush's hold rate (877-903). A band-or-full detector with high-pass and low-pass, on the Crush hold only (904-912). Tests at `test_adi_shaper.cpp:2218-2530`, `2660-2760` | none | Adaptive release; the follower on the other stages; solo the detector; the external key into the device (DEV-05) |
| DEV-NEW-6, the signal behind the curve | not at all | **partly**. Input and output traces (`adi_shaper_scope.hpp`, `traces_` in the panel); an input spectrum (`src/juce/adi_shaper_spectrum.hpp`). Look not agreed | Scope modes; hovered detector; played-shape trace; moving-parameter mark; Time line; Drive transfer graph; filter response; sidechain behind Volume; vectorscopes; help bar; automation-target shortcut |
| DEV-NEW-7, the chain: remove, solo, tools | **partly**. Stage order is saved and played (Pd 716-726, tests `test_adi_shaper.cpp:1749-1817`). The row's own test ("Filter then Drive, swap, undo") could largely be proven in the engine today. That is my inference; the undo half needs the host | none | Remove a stage; master bypass that keeps the mix; band solo; reserved Drive latency; dragging the order (needs the sheet); Compressor; Scope tool |
| DEV-NEW-8, pitch steps, user noise and IRs | not at all. There is no Pitch stage. Noise has White and Pink only (Pd 542). Reverb is one built-in ADI room (`adi_shaper_reverb.hpp`) | none | All of it, after Pitch exists |

**The draft's section 2 is now out of date.** It lists DEV-31's work as still to do, but the chain already has much
of it: the Time stage and its range; Noise's level and pitch contours, trim, filters, mono and noise-only; Reverb's
send and return, predelay (time and tempo), decay, gate, size, width, clear-tails and dry/wet; Filter's stereo
offset, peak and 24 dB; Crush's bias, jitter, prefilter and treble; Pan's four laws, transfer and 0-40 ms range;
adding stages, and reordering them in the engine; the Volume audio retrigger with loop or once, smoothing,
threshold, profile, detail and shift. Still to do in DEV-31: Pitch; Time's jump fade; a Noise library and sampled
sources; a choice of impulse responses; Noise and Reverb follow or duck; Filter's warm circuits, notch, drive, safe
resonance and hard drive; Drive's Grip, Push, Accent, Tone and four more styles; triggers beyond Volume; the editor.
The draft's build-order step 9 ("DEV-31's four later stages (choice A)") should become "Pitch".

## 4. The clones seat's branches the chain did not take

I checked all 78 `clones/shaper-*` and `clones/adi-shaper-*` branches with `git merge-base --is-ancestor` against
the chain. 42 of them are not ancestors of it. What they hold:

- **The panel stack, five branches, not taken** (held for your sheet and the after-3-December window, clones log
  lines 221-223 and 270): `shaper-panel-reconcile-1125` `a801fcf93`, `-rack-1125` `3e494ff41`, `-grid-1125`
  `0ec16c922`, `-trim-1125` `a0aa1b64f` and the top `shaper-curve-edit` `b3d393b36`. That is 7 commits, 29 files and
  about 9,700 lines. Inside: the free-point bank `src/adi/dsp/adi_shaper_wave.hpp` (Pd 2049-3072); corner shapes
  `adi_shaper_corner.hpp`; a scope tap `adi_shaper_scope.hpp`; the JUCE panel `src/juce/adi_shaper_panel*.cpp/hpp`
  and `adi_shaper_spectrum.hpp`; `cmake/devices/adi_shaper_panel.cmake`; four panel test files; Volume Trim (Pd
  3073-3075) and Width Gain (3076-3078); the rack-wrench opener; stepped sync divisions. It also has its own older
  copy of Time. The chain log (lines 65-88) records the conflicts: 9 shaper files and 3 window files (`ui_devices.cpp`,
  `ui_main.cpp`, `test_ui_shell.cpp`). It says to keep the chain's Time.
- **The first generation, nine branches, 19 November**: `adi-shaper`, `-drive-crush`, `-editor`, `-follower`,
  `-modulation`, `-order`, `-performance`, `-sources`, `-time`. This is the device from before its rebuild. Only one
  thing in it is found nowhere else: the Pitch stage (`src/adi/dsp/adi_shaper_pitch.*`, `tests/test_adi_shaper_pitch.cpp`
  on `adi-shaper-sources`). Read in the code: it is one grain shifter with two inputs, height and grain. The grain
  window is 1 to 100 ms (`adi_shaper_pitch.cpp:128`). My reading of its ratio table is plus or minus two octaves
  (line 118). It has no modes and no formants. DEV-31's reject column (`docs/PLAN.md:975`) refuses "a second pitch
  kernel beside the devices lane's Shifter".
- **`clones/two-head-reader` `9b7cd7caa`** (not named shaper, but its Pitch depends on it): a shared delay reader,
  `src/adi/dsp/two_head_reader.hpp` and its test, 197 lines. It waits for the Devices seat's review (clones log
  lines 530 and 1422-1424). The "cyclic Pitch" for the shaper (item 14) waits on that review. I found it on no
  branch.
- **Superseded, nothing to take** (the chain log's reading, lines 151-162; I did not diff them): `shaper-noise-port`,
  `shaper-reverb-port`, `shaper-audio-retrigger`, `shaper-power-saturation`, `shaper-rounded-clip`,
  `shaper-split-slew`, `shaper-drive-margin-1125` and `shaper-crush-hold-follower`. The log itself says it judged
  `drive-margin-1125` "by its names, not by a test". There are also 14 older generations of the panel, ported into
  `shaper-curve-edit`.
- **Taken by port, so not ancestors but in the chain**: `shaper-sweep-stereo` (as `8f0502e06`), the four Crush
  branches (`599d639ea`, `4a5190b7d`, `0e90b9dfd`, `292fbc558`) and `shaper-time-locate-regression` (`824c5b65b`).

## 5. Does it build and pass (what the chain's log says)

I could not build. Everything below is from the log (`shaper.md` lines 12-42, 104-118):

- At `88b23c576` the first slot check (slot 7, core, all suites) built, and two shaper suites failed. Both were fixed
  in `697369409`; the fixes were test code only.
- At `a5a105670` (filter `shaper`), every shaper suite passed, including Crush with all four ports, Time, Sweep,
  Filter, Drive, Room, follower filter and session. `adi_shaper_pd_tests` stopped at a hard-coded count. At
  `e96e6fdaf` (filter `shaper_pd`), it passed, with the four Crush Pd checks on both the native and the editable canvas.
- A full `all` check of `e96e6fdaf`, core plus window suites, started at 20:02 and was waiting for a build place.
  The log does not give its result.
- Three other suites failed in the core run at `88b23c576`: `adi_project_files_tests`, `adi_agent_log_tests` and
  `adi_link_playback_tests`. The log calls them timing checks run while eight suites shared the PC, and asks for them
  to be re-run alone. That has not been done.
- "Five validators pass" at the merges `c2ca47d20` and `3d942454e`.
- Not measured again on the gathered device: the Sweep stereo offset, the Crush hold follower, and the Crush bias,
  treble, jitter and prefilter. The log calls each one "built to the branch". One more choice is the merge's own and
  was not measured: while the hold follower moves the rate, Crush skips the flat capture at a full-rate plateau
  (log line 109).
- The Pd canvas grows from 61,528 bytes to 114,589. The panel would take it to about 223,000. `cmake/devices/pd_native.cmake:12-13`
  says large canvases are kept as counted bytes because of MSVC's 65,535-byte limit, and the slot build succeeded
  at the chain's size. My inference: the size is fine at the chain's size and has not been tried at the panel's size.

## 6. The corrected build order, for what is really still missing

The draft orders the work editor-first, because it assumed the stages were missing. Most of the stages are built,
and the editor waits for your sheet. So the order below puts the work that needs no picture first.

0. **Land the chain's sound** (choice A). First, the full check must pass. Then re-run the three timing suites
   alone. Then measure the six "built to the branch" pieces on the gathered device. After that it lands, after
   3 December and on your word. It has no look, so ADR-0243 d1 does not hold it.
1. **Let the device hear notes and a key** (Devices seat). In `adi_shaper_tilde.cpp` and the native factory, forward
   MIDI notes to `noteOn`, and forward a second stereo pair as `KeyInput` (the host's key route is DEV-05). Forward
   the transport to `syncAtSample` (clones log line 991). This is small, and rows 132, 137 and 163 become testable
   in the device.
2. **Volume Trim and Width Gain**, taken from the panel stack without its look (choice B).
3. **Triggers for every stage**, not only Volume, with the detector's own filters and audition (rows 133-135,
   139-140; DEV-31 and DEV-NEW-4).
4. **The panel join**, after sheet 6 is agreed: put the wave bank, the corners and the scope tap onto the ten-stage
   device. The chain log (lines 65-96) describes how. This is new work, not a merge.
5. **The rest of DEV-NEW-1**, as plain functions beside the wave bank with headless tests: randomize, double and
   triple time, nudge, snap existing points, flip, copy and paste, the whole-curve shift and smoothing.
6. **DEV-NEW-2**, shapes and the nine slots switched by MIDI (needs step 1).
7. **The rest of DEV-NEW-4**: MIDI Pitch rate, band linking, the MIDI channel filter, and MIDI out (choice G).
8. **DEV-NEW-3**, presets and ADI templates (needs the floating list's sheet, ADR-0267 d7).
9. **DEV-NEW-7, M6 part**: remove a stage, master bypass, band solo, reserved Drive latency, and dragging the order.
10. **DEV-NEW-5**: the follower on every stage, adaptive release, solo detector, and Noise and Reverb follow or duck
    (rows 30 and 40).
11. **DEV-31's stage remainders**: Drive's Grip, Push, Accent, Tone and four more styles; Filter's warm circuits,
    notch, drive, safe resonance and hard drive; Time's jump fade; ADI-made noise sources and impulse responses to
    choose from.
12. **Pitch, on the Shifter's kernel** (choice C), after the review of `clones/two-head-reader`, with DEV-NEW-8's
    pitch extras. Then user noise and impulse files (DEV-NEW-8).
13. **The rest of DEV-NEW-6** (the drawings).
14. **The Compressor and Scope tools** (P2).

## For the director

**A. Land the chain's sound without the panel.**
- a. After the full check passes and the six pieces are measured again, land `basics/shaper-chain` after 3 December,
  separately from the curve editor. **Recommended.** It has no look. On the list, 46 rows stop being "missing", and "has" goes from 21 to 45.
  Cost: about 10,400 lines arrive in one go, plus one full check and one measurement session.
- b. Wait until the panel is joined, and land both together. Cost: the sound waits for the sheet.
Reply: "A a" or "A b".

**B. Volume Trim and Width Gain now.** Both are sound controls sitting inside the held panel stack.
- a. Take them out and onto the chain now, with no look. **Recommended.** Cost: a small hand join of six controls
  (Pd 3073-3078).
- b. Leave them with the panel.
Reply: "B a" or "B b".

**C. This replaces the draft's choice A.** Time, Noise and Reverb are built; only Pitch is missing.
- a. Build Pitch on the Shifter's kernel through the shared reader, once the Devices seat has reviewed
  `clones/two-head-reader`. **Recommended.** This follows DEV-31's rule. Cost: it waits on that review.
- b. Port the 19 November grain shifter as it is. Cost: it breaks DEV-31's "no second pitch kernel", and it has one
  mode and no formants.
Reply: "C a" or "C b".

**D. Time's 48 MiB in every ADI-Shaper.**
- a. Keep it for now and write a deferred row (ADR-0239's register). **Recommended.** Cost: 20 instances take about
  1 GB of memory.
- b. Reserve the memory only when Time is switched on. Cost: engineering work, and Time switched on during
  playback stays silent until its memory is ready.
Reply: "D a" or "D b".

The draft's choices B to G are not affected by the chain.

One-line reply: "A a, B a, C a, D a".

## Open questions

- What did the full check of `e96e6fdaf` on the build machine show? And do the three timing suites pass when
  run alone?
- Do the Sweep stereo offset, the Crush hold follower and the four Crush ports still match ShaperBox on the
  gathered device?
- Does `shaper-drive-margin-1125`'s content really live in the chain? The log judged it by names only.
- What does Time do when 8 bars is longer than its history? The history is 2^21 frames: about 43.7 s at 48 kHz,
  21.8 s at 96 kHz (my arithmetic). I did not find the clamp in `updateTimeRanges` (`adi_shaper.cpp:608-625`).
  Also, "Fixed bars use the measured 4/4 scale in all meters" (line 611).
- Do ADI's trigger profiles Fast, Balanced and Extended behave like the model's Drums, General and Complex? The
  tests check only their timing.
- Does the panel's 223 KB canvas still build under MSVC through `pd_native.cmake`?
