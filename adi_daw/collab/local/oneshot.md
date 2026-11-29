# local/oneshot — log (night of 28-29 November, rounds 1 to 3)

## Round 3 (29 Nov, from 06:25)

- **Branches:** `local/oneshot-r3`, made from `local/oneshot-r2` at a4fc570e (round 2's last
  commit; `local/oneshot-r2` is still checked out in round 2's worktree, and the name `oneshot-r3`
  was already taken, see below). It holds everything of rounds 1 and 2 and goes on from them.
  Beside it, **`local/oneshot-sampler-trial`**: this branch with the Sampler chain merged on top,
  a trial for ruling 5 (not for landing on its own word).
- **origin/main** is still 411b3a5c (merged in round 1): nothing to merge. GitHub stayed closed.
- **No ruling arrived** (no ADR after ADR-0271 on `origin/win/adr-0269`, nothing new in
  `ADI-local/`). So round 3 did the one thing that unblocks landing without a ruling: it **built and
  proved option (a) of ruling 5** (OneShot first, the Sampler on top), so the director's choice is
  between two finished things, and wrote the parity list's last missing test for a row OneShot plays.
- **Found:** a branch `oneshot-r3` (another workflow's worktree, head 1cecb2ea, 28 Nov 21:04, never
  pushed) holds an older, separate take of the amp envelope's Loop modes on top of
  `basics/oneshot-chain`. Round 1's 430c5785 does the same with tests, plus the filter and pitch
  envelopes' choosers, so 1cecb2ea is superseded; it is not merged anywhere and nothing here uses it.
  Whoever cleans up may delete that branch (not done here: not this session's).

| # | Branch, commit | What | Proof |
|---|---|---|---|
| 9 | trial, 041f4a4b | **Merge of `local/sampler-r3` (0d08cd79, the Sampler seat's round 3 head at 06:25) onto this chain.** All conflicts were in `oneshot.cpp/.hpp` (10 hunks + 1). Both chains' additions kept side by side: OneShot's own controls and the Sampler's `Travel` (sustain/release loops, ping-pong, reverse by ticket, interpolation, its own pitch/filter/Aux envelopes with slopes, Shaper, Spread tickets). Clashes resolved: OneShot's private envelope state renamed `ModEnvelope` (the Sampler's public `Envelope` keeps its name, `sampler.cpp` uses it); OneShot's Loop enum renamed `LoopMode` (the Sampler's `enum class EnvelopeLoop` has the same order and values); the song's time is one pair `songQuarters_`/`quarterStep_`, set once a block from the device clock while it plays, else the block's transport (round 2's fix; the Sampler's copy read only the block's transport); the loop step is the Sampler's general one (from/to, ping-pong, tail) as a lambda run on both of Spread's read positions, so Spread's lower voice has its own `backward2`; the crossfade reads mirrored for a reversed voice, linear when either chain says so; filter octaves sum OneShot's terms first and the Sampler's envelopes last; the Shaper sits around OneShot's circuit/Morph filter. Every term the other chain adds is `+ 0` or `* 1` when unheard, in each chain's own order, so each alone plays bit for bit as before. | core, filter `oneshot\|sampl\|builtin\|device_presets`: **11 of 11** (06:46), MSVC /WX clean: `adi_oneshot_tests` (legacyState and every SC-482 test), `adi_sampler_tests` (the Sampler's 26-probe saved-before test and every SC-483 test), `adi_builtin_devices_tests`, the sample slot/preset/settings tests. |
| 10 | trial, 5fb59343 | Test `spreadThroughTravel`: the two combinations neither chain had alone. A reversed note (Sampler ticket) with Spread 100: both halves read the ramp backwards (left 8191 - 1000 x up, right 8191 - 1000 x down at frame 1000). A ping-pong loop (Travel) with Spread 100: each half turns at the end on its own (at 9,000 each is as far back as it ran past) and the held note goes on. No allocation. | core, filter `oneshot`: 2 of 2 (06:57). |
| 11 | r3, 4f4f9ac5 | Test `oneShotRegion` for the parity row "a fixed region once with one voice and without Classic's Loop, Length or Voices": with Length 25, Loop on and Voices 8 set, One-Shot plays the whole region once and stops, and a second note replaces the first; Classic with the same settings is cut by Length, loops, and sounds two notes together. | see Checks. |

### Round 3 checks

| When | Head | Mode | Result |
|---|---|---|---|
| 29 Nov 06:32 | 041f4a4b (trial) | core, filter `oneshot\|sampl\|builtin\|device_presets` | validators ok; 11 of 11. |
| 29 Nov 06:48 | 5fb59343 (trial) | core, filter `oneshot` | 2 of 2. |
| 29 Nov 06:58 | 5fb59343 (trial) | **all** | Validators ok. Core **287 of 291**; UI **3 of 4**. Failed: `adi_agent_log_tests` (the three multi-process checks; fails on the base, round 1), `adi_library_tests` (timeout; on the base too, round 1), `adi_ui_document_tests` ("opening yields to the owner between slow plug-in loads"; fails on main 411b3a5c, round 2), `adi_warp_playback_tests` ("prime warped project") and `adi_scan_cache_tests` ("stamped admission waits for another registry writer"): the last two re-run below. `adi_link_playback_tests` passed this time. |
| 29 Nov 07:48 | b414adf9 (trial + r3's commits) | core, filter `oneshot\|sampler_tests\|warp_playback\|scan_cache` | 4 of 5: `adi_oneshot_tests` (with `oneShotRegion` and `spreadThroughTravel`), `adi_oneshot_pd_tests`, `adi_sampler_tests`, `adi_warp_playback_tests` pass (warp's failure was load). `adi_scan_cache_tests` failed on a different check ("reliable changed stamp still retires only the typed automatic block", 307 s beside four others). |
| 29 Nov 08:00 | **411b3a5c (the base)** | core, filter `scan_cache` | 1 of 1 (50 s alone). |
| 29 Nov 08:09 | b414adf9 (trial) | core, filter `scan_cache` | **1 of 1** alone: its two failures were load (a different check each time, a registry-writer timing test; nothing of OneShot or the Sampler is in it). |
| 29 Nov 08:19 | d925dbde (r3, without the Sampler) | core, filter `oneshot` | 2 of 2 (`oneShotRegion` passes on this chain alone too). |

**State of the full check (round 3, the trial):** every failure left fails on the base too
(`adi_agent_log_tests`, `adi_library_tests`, `adi_ui_document_tests`'s one check) or passed when run
again alone (`adi_warp_playback_tests`, `adi_scan_cache_tests`). Nothing in OneShot, the Sampler,
the sample slots or their tests fails. The trial is as clean as the base on tonight's build PC.

### What the trial is and is not

It is the zone-model spec's step 0 **in its first half**: one engine that plays both devices, with
both chains' old-sound tests passing on it. It is **not** the second half the spec also names (one
`Envelope` for both, OneShot's ADSR as "initial 0, peak 1, end 0"; one Spread). That unification
changes OneShot's sound in the last bits (OneShot's segments step before the sample, the Sampler's
read the level before the step; OneShot's Spread is one voice with two read positions, the Sampler's
two voices with tickets), so it needs `legacyState` loosened or a ruling that the last-bit change is
allowed; it was not done unattended. Recommended as a separate, later step after landing.

The Sampler seat may commit after 0d08cd79. Its later commits are mostly in `sampler.cpp` and its
tests; one that touches `oneshot.cpp` again merges onto the trial with the same rules (above).

### Next (round 4)

1. The trial's full check is as clean as the base (see Checks). If ruling 5 comes back (a): the
   trial is what lands; merge the Sampler seat's later commits onto it the same way, and the
   trial's log commits (`local/oneshot-r3` is merged into it at b414adf9; merge it again for later
   log commits).
   If (b): drop the trial branch; nothing on `local/oneshot-r3` depends on it.
2. Ruling 6 (slices' own role) is still the other thing landing waits for.
3. Without rulings: nothing on the parity list is left that is not a reading, a director's choice,
   another seat's file or an op name (the row map below says which). Next free ids unchanged:
   canvas object 178, canvas id 81, `p` 80, enum after `PitchEnvRepeat`.

### The SC-482 rows, where each stands on this chain (for whoever marks the parity list)

Row numbers are the lines of `docs/review/device-parity-2026-11-28.md`. "Item n" is the earlier
log's (`origin/basics/oneshot-log`); "r1", "r2", "r3" this log's rounds.

| Rows | State on this chain |
|---|---|
| 238, 239, 244, 246, 248, 254-256, 261, 262, 267, 270, 274, 284, 309, 310, 317, 319, 329 | `has` before SC-482. |
| 245 | r1 7969c555 (`region_start`), test `loopFadeAndRegionStart`. |
| 247, 249, 250, 251, 257, 320, 321 | r1 09b2ac88, tests in `soundControls`. |
| 253 | r3 4f4f9ac5, test `oneShotRegion`. |
| 259 | `sliceKeys` (DF-E46: refused past End, cut at End). |
| 260 | item 8 (Sensitivity) + r1 09b2ac88 (stops at 64). |
| 263 | item 9 + r2 e45e9731 (plays from the markers after reopening). |
| 264, 265 | item 9: move and delete as Undo steps (`prepareSampleSlices`); the gesture is the window's. |
| 266 | not built: reading 3 and ruling 6. |
| 268, 269 | item 8 (Mono, Poly, Retrigger slice tests). |
| 271 | f29a42b0 (fades against the slice and the Thru region). |
| 273, 275-282, 240 | not built: Warp (For the director 2; DEV-34 for 240). |
| 285, 287-292, 295, 296 | item 2 (circuits, Drive, Filter < Vel, < Key), `filterCircuits`. |
| 286 | 7316f542 (Morph), `filterMorph`. |
| 293, 294, 241, 242 | window (devices seat): response curve drag, display switch, expanded view, zoom. |
| 298 | `has` in law; Live's segment slopes are reading 6. |
| 299 | r1 430c5785, `ampEnvelopeLoop`. |
| 300, 301 | item 1 + r1 1f252efc, `filterEnvelope`, `pitchEnvelope`, `modEnvelopeLoops`. |
| 303 | r2 f4af6e41, `lfoShapes`. |
| 304 | r2 c5345876 (sync follows the tempo); Live's division list is reading 2. |
| 305-308 | item 3, `lfoControls`. |
| 311, 312, 323 | r2 c5345876, `lfoTargets`. |
| 314, 315 | item 5, `panControls`. |
| 316 | item 6, `spreadVoices` (+ `spreadThroughTravel` on the trial). |
| 318 | `has` in law; Vel > Vol's curve is reading 4. |
| 322 | not built: For the director 1 (the wheel reaches devices in semitones of the input's 2-st master range, so a device range is an engine question too). |
| 324, 325 | item 4, `glideModes`. |
| 327 | r1 7969c555 (`loop_fade_power`); "suppressed while Warp is on" waits for Warp. |
| 331, 332, 333 | r1 dd4f1aaa, item 7: the commands; the menu entries are the window's. |
| 328, 330, 334, 335 | not built: op names (Convert to Sampler, reveal in browser, Slice to Drum Rack, Slice to new track) and DEV-04. |

### For the director (round 3)

5. **(again, now with both options built)** Which chain lands first. (a) is built and proved on
   `local/oneshot-sampler-trial` (both chains' old-sound tests pass on one engine; see Checks).
   **Recommendation: (a)**, landing the trial; the unification of the two envelope and Spread
   designs afterwards, as its own step with its own ruling on last-bit sound changes.

---

## Round 2 (29 Nov, from 03:30)

- **Branch:** `local/oneshot-r2`, made from `local/oneshot` at b4f1058d (round 1's last commit).
  `local/oneshot` itself is still checked out in round 1's worktree, so git would not switch to it
  here; the earlier log's rule ("use a local branch of another name") was followed. Nothing is lost:
  `local/oneshot-r2` holds all of `local/oneshot` and goes on from it. Whoever lands it takes
  `local/oneshot-r2`.
- **origin/main** has no commit beyond 411b3a5c, which round 1 merged: nothing to merge.
- **No ruling arrived** on pitch bend range, Warp or Transient manual markers, and the LFO's
  discrete sync divisions are not read yet, so round 2 took the parity list's rows that OneShot
  already plays but whose own test was missing (status `part`), and fixed what they found.

| # | Commit | What | Proof |
|---|---|---|---|
| 6 | c5345876 | **Fix:** a synced LFO read only the block's first-sample tempo, while the amp envelope's Beat and Sync read the device clock's (the engine splits segments where the tempo changes). It now takes the device clock's tempo while the song plays, else the block's, as they do. Songs without a tempo change inside a block sound as before. Tests (new `lfoTargets` in `adi_oneshot_tests`) for rows 304, 311, 312 and 323: the synced period halves (1500 -> 750 samples) when the tempo doubles during a note, the first cycle is the note's tempo's, the device clock wins over the block's tempo, and an LFO in Hz keeps 2400 samples through the change; LFO pan swings a centred note hard right, left, right at constant power and through the centre; LFO filter holds the cutoff at 2 fc and fc/2 (read against the state-variable filter's exact bilinear response, within 0.01) and at 0 leaves it; a clip envelope's Transpose (ParamValue) at its frame doubles a ramp's read increment, a mapped control's modulation (ParamMod) moves it back and lets it go, the stored value is the automated one. | `adi_oneshot_tests`, `adi_oneshot_pd_tests`: 2 of 2. |
| 7 | f4af6e41 | Test for row 303: each of the six LFO shapes recovered sample by sample from a full-depth volume LFO on two notes 1,200 samples apart, each voice on its own phase; Random holds a value a cycle and draws a new one. | 2 of 2. |
| 8 | e45e9731 | Test for row 263 (the parity list's own: "reopen the project"): after Undo, the project is closed and opened again and keys 36..39 play from the stored markers. | see Checks. |

### Round 2 checks

| When | Head | Mode | Result |
|---|---|---|---|
| 29 Nov 03:50 | b4f1058d | core, filter `agent_log\|adi_library_tests\|link_playback` | 0 of 3: the same three fail as in round 1 (agent_log's three multi-process checks, library timeout, link_playback's tempo checks). The PC was not quiet (the run waited nine minutes for a build place), so the "quiet PC" run asked for is still owed; all three fail on the base too (round 1). |
| 29 Nov 04:21 | c5345876 | core, filter `oneshot` | 2 of 2. |
| 29 Nov 04:28 | f4af6e41 | core, filter `oneshot` | 2 of 2. |
| 29 Nov 04:40 | e45e9731 | core, filter `oneshot\|sample_slots` | 3 of 3. |
| 29 Nov 04:45 | 9d1e773c | validators (local) | schema, ops, pd, ci, parity: all pass. |
| 29 Nov 05:45 | 9d1e773c (all round 2 work) | **all** | Validators ok. Core 285 of 291; UI 3 of 4. Failed: `adi_agent_log_tests`, `adi_library_tests` (timeout), `adi_link_playback_tests` (all three as on the base, round 1); `adi_app_control_tests` (a WebSocket reply), `adi_clip_playback_tests` (timeout at 600 s), `adi_ui_document_tests` (core and UI: "opening yields to the owner between slow plug-in loads"; core also "first save names the active project", 668 s under load). |
| 29 Nov 06:06 | 9d1e773c | core, filter `adi_app_control\|adi_clip_playback\|adi_ui_document` | 2 of 3: app_control and clip_playback pass alone (load). ui_document fails again on "opening yields to the owner between slow plug-in loads". |
| 29 Nov 06:22 | **411b3a5c (origin/main, the base)** | core, filter `adi_ui_document` | 0 of 1: the same check fails on main, so it is not this work (a timing check on plug-in loading; OneShot is not in it). |

**State of the full check (round 2):** every failure left fails on the base too: `adi_link_playback_tests`,
`adi_agent_log_tests`, `adi_library_tests` (round 1's base runs) and `adi_ui_document_tests`'s
"opening yields to the owner between slow plug-in loads" (main 411b3a5c, 06:22). The other two
passed alone. Nothing in OneShot, the sample slots or their tests fails.

### Next (round 3)

Switch to `local/oneshot-r2` (or a new name if git says it is checked out elsewhere). Then take any
ruling that has arrived: 5 (merge order) and 6 (slices' role) are the ones that unblock landing;
1 to 3 of round 1 unblock features. Without rulings nothing on the parity list is left that is not
a reading, a director's choice, another seat's file or an op name. Next free ids unchanged:
canvas object 178, canvas id 81, `p` 80, enum after `PitchEnvRepeat`.

### Merging with the Sampler chain (measured, not done)

`git merge-tree` of this branch against tonight's `local/sampler-r2` (438f3ffd) conflicts in two
files only: `src/adi/dsp/oneshot.cpp` (10 hunks) and `oneshot.hpp` (1 hunk). The Sampler's side is
small (+244 -42 in those two files: `queueNoteGain`'s ticket with reverse, cents, pan, partner;
`Travel` with its own `Envelope`s, loops, interpolation; `EnvelopeState`); this side is about a
thousand lines. Re-expressing the Sampler's additions on this engine is therefore the smaller job
(zone-model-spec choice D (a)); the landing-conflict map recommends the reverse order. Either way it
is one author's day; who does it is the director's call (For the director 5). Not started: the
Sampler seat is still committing tonight and its file is its own (ADR-0248).

---

## Round 1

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

5. **(round 2) Which chain lands first, OneShot or Sampler** (zone-model-spec choice D; the
   landing-conflict map says Sampler first, the zone spec says OneShot first). Measured tonight: 11
   conflict hunks, all in `oneshot.cpp/.hpp`; the Sampler's part of them is about 250 lines, this
   chain's about 1,000. **Recommendation:** (a) OneShot first, the Sampler's `Travel`, ticket and
   envelope additions re-expressed on top of it, proved by the Sampler's 26-probe test
   (`samplerSavedBefore`) and OneShot's `legacyState`; the smaller rewrite, and both old-sound tests
   check it.
6. **(round 2) Where hand-placed slice markers are stored** (zone-model-spec choice B). They are
   still inside the `sample:1` blob as built in item 9 of the earlier log, so each marker move
   stores the whole sample again. **Recommendation:** as the spec, (a) a small `slices` role of its
   own, before this chain lands; about a day, mostly `prepareSampleSlices`, `restoreBuiltinSample`
   and the `reverseAndCrop` test tail. Not started without the ruling, because it adds a stored role
   that every later build must read. The list's shape already is the spec's (sorted frames, 0
   implied, at most 63).

### The readings, in one list (one sitting with Live 12 and Simpler)

1. Pitch bend range of Simpler on ordinary MIDI bend (the parity list says +-5).
2. The LFO's synced rates: Live's list of divisions (ADI: a continuous period in quarter notes).
3. Whether hand-placed markers in Transient mode play beside the detected ones and survive a
   Sensitivity change.
4. Vel > Vol's curve at 0, 50 and 100 % (ADI's own law).
5. The Voices chooser's list (ADI: every number 1..32).
6. The envelopes: filter and pitch envelopes' default times and sustain; the three envelopes'
   segment slopes; the Loop chooser's order, its controls' ranges and defaults; whether Beat and
   Sync jump back or return over Loop time; whether Trigger skips Sustain.
7. The filter: Filter < Vel's span; Drive on Clean and on the notch; each circuit's law; Morph's
   stops and Drive.
8. LFO Attack's range; Glide time's range and default; whether legato Glide restarts the sample.
9. Spread's law; Sensitivity's default and steps; the linear loop crossfade's curve; whether
   Normalize reads the whole file or the region.

### Reserve (register rows this stream leaves for whoever may take ids)

- Reserve: a DEFERRED row "OneShot Warp (eight parity rows; design: render through warp.hpp vs a
  live stretcher)".
- Reserve: a DEFERRED row "OneShot pitch bend range (+-5 per the parity list; old projects keep +-2)".
- Reserve: a DEFERRED row "OneShot Slice to Drum Rack, Slice to new MIDI track, Convert to Sampler
  (need op names and DEV-04)".
- Reserve: a DEFERRED row "OneShot window work: waveform flags, opened view, zoom, markers, filter
  display, menu entries Reverse/Crop/Normalize (devices seat)".
- Reserve: a DEFERRED row "OneShot readings (the list above)".

No schema minor, ADR number, register id or op name was taken.
