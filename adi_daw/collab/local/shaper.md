# ADI-Shaper, local round: the log

**This chain lands only on the director's word.** Branch `local/shaper`, local only (GitHub was closed for the
night), started from `origin/basics/shaper-chain` at `e96e6fdaf`. The chain's own log, which holds the survey of
the clones seat's 78 branches and the 178-row score, is `adi_daw/collab/basics/shaper.md` on
`origin/basics/shaper-log`; this file continues it. Build place: slot 6 (`slot.sh local 6 ...`).

Read with it: `ADI-local/adi-shaper-against-the-chain.md` (28 November), the reading of what the chain holds
and what is really missing. Its build order put "the rest of DEV-NEW-1 as plain functions", "DEV-NEW-2 (shapes
switched by MIDI)" and "triggers" after the panel join; the mission for this round asked for them now, sound and
controls and tests only, without the panel.

## Where the work stands (read this first if you continue it)

Round 1 of this branch (28-29 November, unattended). Head: see the last row of "What was done".

1. **Made certain.** `origin/main` merged (`294d2d1ae`). Full check (`all`) at that head: core build OK,
   290 of 295 core tests pass, all 4 window suites pass. The five that failed touch no shaper file (see
   "Checks"); three passed when run again with a filter; two (`adi_agent_log_tests`,
   `adi_link_playback_tests`) fail the same way on `origin/main` itself in slot 6, so they are the build PC's,
   not this branch's.
2. **Built** (sound, controls in the core, tests; no window, no look): the free curve joined to the ten-stage
   rack, the drawing operations as plain functions, nine shapes held ready and switched by notes, restart by
   note for every stage with tempo sync that stays locked. All of it is **built to the manual, not yet measured
   against the model.**
3. Full check (`all`) of the new code at `0498e529c`: 296 of 297 core tests pass, 4 of 4 window suites pass; the
   one failure, `adi_agent_log_tests`, fails on `origin/main` too. Every existing shaper test passes unchanged,
   so the existing settings sound as before.

Next, in this order: the director's answers below (the Pd declarations of the pool, saving the held shapes,
the notes into the device); then the rows the score still shows (`basics/shaper.md` step 3 and
`ADI-local/adi-shaper-against-the-chain.md` section 6).

## What was done, with its commit

| Commit | What | How it was proved |
|---|---|---|
| `294d2d1ae` | Merged `origin/main` (`411b3a5ca`, two commits: `collab/` and `docs/DEFERRED.md` only, no shaper file). Clean. | Five validators pass. Full check: see "Checks". |
| `c151f102f` | **The free curve, joined to the ten-stage rack**; the drawing functions; held shapes; restart by note. See "The free curve" below. | `257229435`: all shaper suites pass. |
| `257229435` | The drawn-Pan check compares level panning only (a held eight-point tap reads whole samples of delay; a drawn one moves). Test only. | Same check. |
| `c13eda1df` | Two `int` indexes in the pool header spelled as `std::size_t` (GCC and Clang `-Wsign-conversion`). No value changes. | Full check below. |
| `0498e529c` | Test: every stage on, a pool edit that leaves no point changes no sample, before and during playback. | Full check below. |

## The free curve (any number of points)

Built to the manual, not yet measured against the model.

- **The point pool** is the clones seat's, taken unchanged from `clones/shaper-curve-edit` at `b3d393b36`:
  `src/adi/dsp/adi_shaper_wave.hpp` (`AdiShaperWaveBank`: 512 points shared by 66 curves, two words per point,
  host ids 2049-3072; a point has x, y, a bend and a shape Hold / Line / Bend / SourceCorner, and a SourceCorner's
  bend makes it hard, medium or soft) and `adi_shaper_corner.hpp` (the rounded corners' spline). Its tests come
  over as `tests/test_adi_shaper_wave.cpp`, with the panel's scope assertions left with the panel (a comment in
  the test says so): the sound assertions are all kept.
- **The join is new, and small.** The panel stack joined the pool by rewriting the render for an eight-stage
  rack; the chain's rack has ten stages and has moved on. Here the pool joins at the contour instead: every
  contour gains a pointer to its curve's view. With a point on its curve, a contour reads the pool (heights 0..1;
  Width reads them as 0..2, Pan as -1..1, every other stage as they are), never claims to be constant, and so
  takes the per-sample paths every stage already has. With no point the pointer is null and every path is the
  one it was: the existing suites prove it. Drive and Time have one curve per band, so their second lane is
  ignored. The core reads the pool words through `set()` at ids 2048-3071 (the host's 2049-3072) and rebuilds
  the curves at the start of the next `process()`.
- **What a drawn curve does not do yet:** Reverb's Clear Tails watches a drawn return curve only at the samples
  it plays (the eight-point return also finds a zero between samples); Crush never takes the flat-hold capture
  for a drawn hold curve; a flat drawn curve takes the per-sample path (it costs, it sounds the same: tested for
  Pan and Width against the same flat eight points).
- **The drawing operations as plain functions** (`src/adi/dsp/adi_shaper_draw.hpp/.cpp`, namespace
  `adi::dsp::shaper_draw`, no window): `line`, `arc` (a bend -1..1), `sCurve` (two arcs, one inflection halfway),
  `steps`, `ramps` (each ends in a hard step: two points at one x), `corners` (hard, medium, soft), `smooth`
  (each height toward its neighbours' mean), `snap` (a grid of n per cycle, triplet, and optional height steps),
  `randomise` (heights and corner weights, and positions unless the rhythm is kept; a fixed seed gives a fixed
  result on every platform), `repeat` (double and triple time), `flipVertical`, `erase`. Each works on x0..x1 and
  leaves the rest. `replaceCurve` writes a curve into the pool's words (releasing its old slots, taking free slots
  lowest first, refusing and changing nothing when there is no room), `readCurve` reads one back, `heightAt` says
  what the pool plays at x. Tested in `tests/test_adi_shaper_draw.cpp`.
- **Shapes held ready, switched by notes** (rows 102 and 104): `storeWave(slot, curve, points)`,
  `clearWave`, `recallWave`, `useWaveNotes`. Nine slots; each shape keeps the stage, band and lane it was stored
  from. With wave notes on, C# to A in any octave recall slots 1 to 9 onto their own curves, C still restarts,
  A# and B do nothing. A recall changes what plays, not the words the host saved (see "For the director").
- **Restart by note for every stage** (row 132 beyond Volume): `useNotes(stage, band, on)`. A note restarts the
  band's contour at the start of the next process call. A tempo-synced band then counts its cycles from the
  note's song position (an anchor), so the next transport sync keeps it where the note put it instead of
  snapping it back to the bar; a free-running band starts its cycle again. Turning it off returns the band to the
  song's grid at once. Volume keeps its own trigger (`useVolumeNotes`).
- **Tempo sync made certain by tests:** a synced contour gives the same samples in one 4,096-frame call and in
  64-frame calls told the exact position; after a tempo change both stay on the song position.

## Checks

| Head | Mode, filter | Result |
|---|---|---|
| `294d2d1ae` (main merged) | `all` | Core build OK; 290/295 passed. Failed: `adi_project_files_tests` (a busy external writer), `adi_agent_log_tests` (three child writers), `adi_scan_cache_tests` (two crash strikes), `adi_link_playback_tests` (tempo publish and repair), `adi_ui_document_tests` (yield between slow loads). Window: build OK, 4/4 passed. |
| `257229435` | `core`, `shaper\|` + the five | Build OK (warnings as errors). 16/18 passed: every shaper suite, the new `adi_shaper_wave_tests` and `adi_shaper_draw_tests` included; `adi_project_files_tests`, `adi_scan_cache_tests`, `adi_ui_document_tests` passed this time. Failed again: `adi_agent_log_tests`, `adi_link_playback_tests`. |
| `411b3a5ca` (`origin/main`, checked out alone for this) | `core`, those two | Both fail on main too, with the same checks. They are the build PC's tonight (process spawning; Link tempo timing under eight sessions' load), not this branch's. |
| `0498e529c` (this round's code) | `all` | **Core build OK; 296/297 passed**: all 14 shaper suites, `adi_shaper_wave_tests` and `adi_shaper_draw_tests` among them. The one failure is `adi_agent_log_tests` (three child writers), which fails on `origin/main` too. `adi_link_playback_tests` passed this time. Window: build OK, 4/4 passed. |

Five validators pass at every head above.

## Unfinished

- **The pool's words are not in `ADI-Shaper.pd`.** The core takes ids 2049-3072, but the patch declares none, so
  no host saves or sends a drawn curve yet; the device's descriptor test still rejects 2049 as undeclared (it
  should, until the director answers A below). The panel stack's way: an `adi.param` and `msg ... p <id - 1>`
  per word, appended as the four Crush ports were (the chain's log, item 2, says how).
- **The nine held shapes and the switches are core functions only**: `storeWave`, `useWaveNotes`, `useNotes`
  have no Pd ids. Reserve: the Pd ids for the nine held shapes (or one saved blob, the director's B), one
  "wave notes" switch, and 27 "restart by note" switches (nine stages after Volume, three bands).
- **The device cannot hear notes.** `adi_shaper_tilde.cpp` has no MIDI method (Devices-owned wrapper), so
  `noteOn` is reached only from the core's tests. Unchanged here.
- Not built: the horizontal flip, nudge, copy and paste between bands, scale on paste, the whole-curve shift
  by the parameter (row 1), height-matching a loaded wave (row 103), slot selection by automation (row 105).
- Not measured: everything in "The free curve" above. The note map (C# to A for slots 1 to 9) is this round's
  reading of the manual.
- The panel stack (`clones/shaper-curve-edit`) is still not merged; its pool now is, unchanged but for two
  index casts (`c13eda1df`). Its Volume Trim and Width Gain wait for the director's B in the reading file.

## For the director

Nothing here blocks the next round. Three choices only you can make:

**A. How a drawn curve is saved.** The core plays 512 points through 1,024 words (ids 2049-3072).
- a. Declare the 1,024 words in `ADI-Shaper.pd`, as the clones seat's panel stack did. **Recommended**: it is
  the pool's own design and every host path already handles parameters. Cost: the canvas roughly doubles, and
  the words must be kept out of the generic device view and its automation list.
- b. Save the curves as one blob in the device's state instead. Cost: a schema minor (reserved through win).
- c. Wait for the panel's sheet. Cost: nothing drawn is saved until then.
Reply: "A a", "A b" or "A c".

**B. Does switching a held shape by note change what is saved?**
- a. No: a recall changes what plays; the saved curve stays the one drawn (as built tonight). **Recommended**
  for now: nothing a note does at play time rewrites the project.
- b. Yes: a recall also writes the saved words, like a parameter change. Cost: a route from the audio thread to
  the host's parameters.
Reply: "B a" or "B b".

**C. Notes into ADI-Shaper.** The Devices seat's wrapper forwards no MIDI; without it rows 104 and 132 stay
core-only. **Recommended**: ask the Devices seat to forward notes to `noteOn` and add the switches reserved in
"Unfinished". Reply: "C yes" or "C later".
