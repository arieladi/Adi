# local/oneshot — log (night of 28-29 November, round 1)

The OneShot stream, worked locally while GitHub is closed: OneShot up to Live 12's Simpler (SC-482).
Feature list: `docs/review/device-parity-2026-11-28.md`, part SC-482. The stream's earlier log is
`git show origin/basics/oneshot-log:adi_daw/collab/basics/oneshot.md` (items 1..9: envelopes,
filter circuits, LFO, glide, pan, spread, reverse and crop, sensitivity, slices by hand). How the
code is laid out is written there ("How the work is laid out") and holds unchanged.

- **Branch:** `local/oneshot`, local only (nothing pushed), made from `origin/basics/oneshot-chain`
  at 7316f542 (which already held two items the old log does not list: f29a42b0 slice fades
  against the slice and the Thru region, a test; 7316f542 Morph).
- **Build place:** slot 4 on the build PC (`bash /d/adibuild-tools/slot.sh local 4 ...`).
- **Next free (after this round):** canvas object **178**, canvas id **81**, `p` **80**, enum after
  `PitchEnvRepeat` (OneShot now has 80 controls; the first 41 are the pre-SC-482 ones).

## What was done

| # | Commit | What | Proof |
|---|---|---|---|
| 0 | 49b2704c | Merged `origin/main` (2 commits: win's log, RESERVATIONS, DEFERRED; no code). | Full check, below. |
| 1 | 430c5785 (+ test fix in 7969c555) | Amp envelope Loop chooser (Classic): `amp_loop` None/Trigger/Loop/Beat/Sync, `amp_loop_time` (0.1..20000 ms, 100), `amp_repeat` (1/16..16 quarter notes, 1). Trigger plays A and D then releases, held or not (note-off does not cut it); Loop returns a held note to 0 over Loop time at the decay's end and starts again; Beat restarts every Repeat from note-on; Sync where the song's position crosses a multiple of Repeat (latched at note-on from the device clock or the block's transport; stopped transport counts as Beat). None is the old envelope, untouched. | `adi_oneshot_tests` `ampEnvelopeLoop`: each mode's stages read off a 0.5 sample; Loop's cycle length constant; Beat restarts at 6000 and 12000; Sync at 3000 and 9000 for a song 1/8 quarter in; One-Shot ignores the chooser; a state of 69 values (before these) opens with None and renders identically; no allocation. |
| 2 | 7969c555 | `loop_fade_power` (on = constant power, the old curve; off = linear) and `region_start` (Classic's Start inside the flags, Length counted from it, stopping at the End flag; 0 = old path, untouched). | `loopFadeAndRegionStart`: mid-fade 0.707 vs 0.5 on a constant; flags 100..900 with 25 % / 50 % play frames 300..700; Length 100 % stops at the End flag; One-Shot ignores it. |
| 4 | 09b2ac88 | Tests only, for rows OneShot already plays (the parity list's own test for each): Sample gain apart from Volume in all three modes; Transpose -48/+12/+48 and Detune +50 as read-increment ratios; the voice limit replacing the oldest (C3, C4, C5 on a ramp, 2 vs 3 voices); Retrigger on/off on one key; Snap on a stereo file reads the LEFT channel's crossings for start, end and loop (Classic) and both flags (One-Shot); Slice by Transient stops at 64. | `soundControls` in `adi_oneshot_tests`. |
| 5 | 1f252efc | Filter and pitch envelopes' own Loop choosers (`fe_loop`, `fe_loop_time`, `fe_repeat`, `pe_loop`, `pe_loop_time`, `pe_repeat`): `Envelope::runLooped`, the amp laws on each envelope's level, in every mode; Trigger keeps the envelope through note-off. None runs the old `run()`. | `modEnvelopeLoops`: the pitch envelope read on a ramp in each mode; the filter envelope's Loop closes the cutoff after the decay and is bit-identical before it; a 74-value state opens with None and renders identically. |
| 3 | dd4f1aaa | `prepareSampleNormalize` (`src/adi/sample_slots.{hpp,cpp}`): Sample gain set so the file's loudest sample reaches 0 dBFS, one `device.setParam`, one Undo step "Normalize Sample Gain"; silent sample refuses. Not wired to the tile (devices seat). | `adi_sample_slots_tests` `reverseAndCrop` tail: the ramp's 399/400 peak gives the predicted normalized gain; sample untouched; Undo; missing device refuses. |

## Checks

| When | Head | Mode | Result |
|---|---|---|---|
| 28 Nov 22:57 | 49b2704c (merge) | all | Validators ok. Core 287 of 291 pass; UI 4 of 4. Failed: `adi_link_playback_tests` (fails on the base too, Link tempo/clock), `adi_scan_cache_tests`, `adi_ui_document_tests`, `adi_project_files_tests` (timing checks, none touches OneShot). |
| 28 Nov 23:48 | 430c5785 | core, filter `oneshot\|sampl\|builtin\|device_presets\|project_files\|scan_cache\|link_playback\|ui_document` | 12 of 15. `adi_scan_cache_tests` and `adi_ui_document_tests` pass alone: load. `adi_link_playback_tests` as on the base. `adi_project_files_tests` fails again on "a busy external writer refuses promptly" (a timing check, file locking; nothing here touches it). `adi_oneshot_tests`: my own new Loop-period check assumed exactly 1200 samples a cycle; fixed in 7969c555 to measure the cycle. |
| 29 Nov 00:11 | dd4f1aaa | core, filter `oneshot\|sampl\|builtin\|device_presets\|project_files` | 12 of 12 (`adi_project_files_tests` passes here: its earlier failure was load). |
| 29 Nov 00:29 | 09b2ac88 | core, filter `oneshot` | 2 of 2 (`adi_oneshot_tests`, `adi_oneshot_pd_tests`). |
| 29 Nov 00:55 | 1f252efc | core, filter `oneshot\|sampl\|builtin` | 10 of 10. |
| 29 Nov 01:15 | 4ff39383 (all work) | **all** | Validators ok. Core 287 of 291; UI 4 of 4. Failed: `adi_link_playback_tests` (as on the base), `adi_clip_playback_tests` (passes alone at 02:13: load), `adi_agent_log_tests`, `adi_library_tests` (timeout). |
| 29 Nov 02:13 - 03:30 | re-runs | core, filters | `adi_agent_log_tests` ("all three child writers append", separate processes) fails the same way on the BASE 49b2704c at 02:39. `adi_library_tests` timed out on 4ff39383 (twice more), on 430c5785 (oneshot files only) and on the BASE 49b2704c at 03:23, after passing on the base at 22:57 and 02:39: a hang that comes and goes with the build PC's state, not with this work (it is the library index's scan threads and SQLite; it runs none of OneShot's or sample_slots' code). |

**State of the full check:** every failure left fails on the base too, in the same tonight's
conditions: `adi_link_playback_tests` (known), `adi_agent_log_tests` and `adi_library_tests`
(environment on the build PC: multi-process and thread-timing tests while eight sessions build).
Nothing in OneShot, the sample slots or their tests fails. Worth one quiet-PC run of those three.

## Unfinished (in the parity list's order), for whoever continues

- **Warp** (eight rows: Warp in any mode, Beats/Tones/Texture/Re-Pitch/Complex/Complex Pro, fit to
  bars, x2 and /2). `src/adi/audio/warp.hpp` holds an OFFLINE renderer for clips (a private PCM
  file per plan); Simpler's Warp needs keys to change pitch while time follows the song, which is a
  live per-voice pitch shift or a render per played pitch. Not started: it needs a design (see "For
  the director" 2).
- **Slice to Drum Rack / to a new track with a clip**, **Convert to Sampler**: these build other
  devices and tracks through ops; they need op names this session may not take. Not started.
- **Window work** (the devices seat's `src/juce/ui_devices.cpp`): waveform flags, opened view, zoom,
  marker gestures, the response/envelope display, menu entries for Reverse, Crop, Normalize. The
  commands under them exist (`prepareSampleReverse`, `prepareSampleCrop`, `prepareSampleSlices`,
  `prepareSampleNormalize`).
- **Readings** (one sitting with Live 12; each a single question): everything the earlier log's
  "For the director" 2, 4 and 7 lists, and from this round: the Loop chooser's order and its three
  controls' ranges and defaults; whether Beat and Sync jump to the initial value or glide back over
  Loop time (ADI: they return over Loop time); whether Trigger skips Sustain (ADI: yes, it releases
  at the decay's end); whether Normalize reads the whole file or the region (ADI: the whole file);
  the linear crossfade's exact curve.
- **Pitch bend range** (row "Simpler's five-semitone range"): OneShot's native path bends +-2 st
  (`MpeZone::masterBendSemitones`); see "For the director" 1. Not changed.
- **Auto marker to manual in Transient mode** (row: "preserve manual markers when sensitivity
  changes"): ADI keeps Transient's and Manual's lists apart; Live seems to let manual markers live in
  Transient mode beside the detected ones. Not changed: a reading first (see 3 below).

## For the director

1. **Pitch bend range.** The parity list says Simpler bends +-5 semitones; OneShot's native voice
   bends +-2 (the engine's master range) and its Pd fallback +-48 (MPE). Moving the default to 5
   changes how every saved project with a bend sounds. **Recommendation:** a `Pitch bend range`
   control (0..48 st) defaulting to 5 for a new OneShot, with states saved before it loading 2 so
   they sound as they did; take the reading of Live's range first.
2. **Warp in OneShot.** Either a live stretcher per voice (latency, CPU, a new engine part) or a
   render of the sample at the song's tempo with keys repitched by resampling (cheap, but then keys
   change formants and the render follows tempo changes late). **Recommendation:** the render route
   through the existing `warp.hpp` renderer, the voice reading the warped copy, as a first step;
   needs the warp seat's agreement on the render cache.
3. **Manual markers in Transient mode.** Whether Live plays hand-placed markers beside the detected
   ones in Transient mode (and keeps them through a Sensitivity change). **Recommendation:** take the
   reading; if yes, Transient plays the union of the detected list and the manual list (old projects
   hold no manual list, so they play the same).
4. The earlier log's "For the director" 1, 3, 5, 6 stand (new controls in the generic panel; Reverse,
   Crop and now Normalize in the tile's menu; the `slices` field in SPEC.md; markers on the tile).
   The generic panel now lists 39 new controls after the first 41.

No schema minor, ADR number, register id or op name was taken.
