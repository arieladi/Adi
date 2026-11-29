# ADI-Shaper, local round: the log

## 29 November — Gathered chain measured on all eleven stages

The editor, shared-reader Pitch and routed MIDI/stereo key are on the gathered chain. The measurements below cover the saved settings used in this run. Round 3 below records the earlier state of the work.

At 48 kHz each processor rendered the same 144,000 stereo frames with 256- and 2048-frame callbacks. Each stage was isolated at full wet in one full-range band. Fixed and moving curves ran at 120 BPM. The moving curve had four unequal points and three corner weights. Volume, Width, Pan, Filter, Sweep, Drive, Crush and Time used kick and bass. Pitch used independent stereo tones, Noise used silence, and Room used independent left and right impulses. Each MIDI run contained three off-grid notes. Each external-key run alternated hits between key channels, with a separate silent-key control. Values are the larger stereo RMS differences across the two block sizes, in full-scale amplitude.

| Stage | Fixed | Moving | MIDI restart | Stereo key restart | Clock delay, frames ADI / model | Key delay, frames ADI / model |
|---|---:|---:|---:|---:|---:|---:|
| Volume | 0 | 5.37075e-09 | 0.00157554 | 0.00162483 | 0 / 0 | 672 / 672 |
| Width | 7.90614e-09 | 7.91698e-09 | 7.91783e-09 | 7.89031e-09 | 0 / 0 | 672 / 672 |
| Pan | 0 | 1.5105e-08 | 1.50429e-08 | 1.5064e-08 | 0 / 0 | 672 / 672 |
| Filter | 3.20787e-08 | 6.08542e-08 | 6.59619e-08 | 6.42067e-08 | 0 / 0 | 672 / 672 |
| Sweep | 0.000351552 | 0.000762074 | 0.0015573 | 0.00168363 | 0 / 0 | 672 / 672 |
| Drive | 3.6188e-05 | 0.000620755 | 0.00196855 | 0.00212557 | 16 / 16 | 688 / 688 |
| Crush | 5.64753e-08 | 2.72171e-07 | 1.83493e-07 | 8.69048e-07 | 0 / 0 | 672 / 672 |
| Time | 0 | 0.00178448 | 0.0018596 | 0.00186917 | 0 / 0 | 672 / 672 |
| Pitch | 2.06853e-05 | 2.41537e-05 | 2.48312e-05 | 2.49534e-05 | 0 / 0 | 672 / 672 |
| Noise | 0.0316779 | 0.0182522 | 0.018083 | 0.0181064 | 0 / 0 | 672 / 672 |
| Room | 0.000988373 | 0.000463777 | 0.000642822 | 0.000642779 | 0 / 0 | 672 / 672 |

**Clock, notes and order.** A one-eighth Volume cycle measured 16,000 frames at 90 BPM and 11,250 at 128 BPM in both processors. A hard reset crossed half-height within one sample of the model. One stored gate opened on frames 7,301, 53,857 and 109,317 in both processors at both block sizes. Seventy of the 144,000 stereo frames exceeded 1e-5 amplitude difference around sharp edges. The ADI project test separately saved the shape, reopened the project, and played three MIDI clips through its registered device. Swapping Filter and Drive changed the output by 0.0200369 RMS in ADI and 0.0198442 in the model. Restoring the order reproduced the initial render byte for byte in both. The ADI session test did this with one journal undo.

**Curves and stored shapes.** Across 34 captured curves, the largest gain RMS difference was 3.50e-6. A pair of selected points retained its relative geometry and weights through a measured move. Marquee selection preserved the curve and displayed eight handles. Exact pen placement and the editor transforms without paired gesture captures remain open. The nine held shapes, seeded in the DSP core, responded to C-sharp through A across four octaves. The maximum settled gain difference was 7.64e-6. Project recall of the current curve passed. Saving the entire nine-slot library is still open.

**Time.** Stereo impulse markers measured three short spans of 240, 960 and 1920 frames. For fixed height h and span S, the measured age is max(0, ceil(S × (1 − h)) − 1). Correcting the rounding matched all 42 measured positions at both callback sizes on both channels. Fixed kick and bass changed from 0.00183762 RMS difference to identical samples. Moving Time still reads about one frame earlier on both slopes. Its interpolation remains open.

**Pitch.** The cyclic mode and Shifter share the stereo reader. At unison and centered grain, both cyclic processors reported zero latency and peaked 625 frames after the impulse. The model's other three modes reported 1687, 2381 and 2861 frames. Those modes and independent formant, density and stereo-link controls remain open.

**Other differences.** The fixed Noise level was 0.0384 dB below the model with ADI's independently generated signal. Its keyed-minus-silent level envelope correlated at 0.9956 or better. The generated Room had a different tail. Its largest left impulse sample arrived after 129 frames in ADI and 1124 in the model. Predelay onset matched at 13 of 16 settings and was one frame late at the other three. Fixed and moving Sweep and Drive had zero best integer lag. Fitting gain alone left a moving residual in both. Crush jitter at 40% produced 0.00681 RMS difference. The independent Width follower key agreed to within 9.74e-8 settled gain.

**Device paths.** The registered device handles notes within the callback at their sample offset and accepts a separate stereo key. The editable canvas receives notes on the Pd tick and uses the graph channel count for its input routing. The stereo editable and registered routes passed their key tests. The older two-input route retained bit equality with its Pd canvas on mono and wide graphs.

**Callback cost.** At 48 kHz the registered device and model processed identical stereo kick and bass with moving Filter followed by Drive. Both reported 16 frames of latency. The same warmed setup ran ten trials per processor per block size, with 2048 timed callbacks per trial and alternating processor order. The paired 192,000-frame captures differed by 0.00058839 RMS at both sizes.

| Block, frames | Median µs ADI / model | Pooled p99 µs ADI / model | Worst trial p99 µs ADI / model | Deadline misses out of 20,480, ADI / model |
|---:|---:|---:|---:|---:|
| 256 | 73.6 / 143.5 | 134.9 / 227.2 | 147.0 / 260.2 | 2 / 3 |
| 2048 | 589.1 / 1052.5 | 1228.4 / 1590.6 | 1976.4 / 1825.1 | 2 / 0 |

The deadlines were 5.333 and 42.667 ms. Every individual trial's p99 was below its deadline. At 2048 the model had the lower worst-trial p99 and zero individual overruns. These measurements apply to this stage order, these settings and the observed system load.

**This chain lands only on the director's word.** Branch `local/shaper`, local only (GitHub was closed for the
night), started from `origin/basics/shaper-chain` at `e96e6fdaf`. The chain's own log, which holds the survey of
the clones seat's 78 branches and the 178-row score, is `adi_daw/collab/basics/shaper.md` on
`origin/basics/shaper-log`; this file continues it. Build place: slot 6 (`slot.sh local 6 ...`).

Read with it: `ADI-local/adi-shaper-against-the-chain.md` (28 November), the reading of what the chain holds
and what is really missing. Its build order put "the rest of DEV-NEW-1 as plain functions", "DEV-NEW-2 (shapes
switched by MIDI)" and "triggers" after the panel join; the mission for this round asked for them now, sound and
controls and tests only, without the panel.

## Where the work stands (read this first if you continue it)

**Round 3 (29 November, unattended) is on the branch `local/shaper-r3`**, which starts at `local/shaper-r2`'s head
`023b481ba` (that branch is still checked out in round 2's worktree, so git would not check it out here; nothing of
round 2 was changed). To continue, take `local/shaper-r3`; it is a plain descendant of both earlier branches.

Round 3 in short:

1. No answer from the director (A, B, C below), so the pool's Pd declarations and the switches were **not** added,
   and the descriptor test that rejects 2049 stays as it is.
2. Re-ran `adi_library_tests` alone (slot 6, filter `^adi_library_tests$`): it **timed out again at 120 s**, with
   no output, though it was the only test running in the slot. Seven other sessions were building on that PC; the
   suite's index worker runs at background priority, which its own CMake comment says turns 2 s into 137 s beside
   busy work. This branch changes no file outside the shaper's (every one of the 45 changed paths has "shaper" in
   it), so I read it as the load again. It still wants one run on a quiet PC before landing; so does
   `adi_ui_document_tests`, which `ui` mode runs only together with the other window suites.
3. **Built** (sound and core functions and tests, no ids, no look), each built to the manual, not yet measured
   against the model. See "Round 3".
   - Double and triple time on a **selection** (row 118's missing half): `repeatSelection` (`6b8bca48f`).
   - Restart by note made more certain: tests for a loop jump back past the note and far ahead, a note while the
     song is stopped, and a note inside a host block (`9d7b469d7`, test only; no code needed changing).
   - The free curve's two known gaps closed: Clear Tails now hears a drawn return's zero point between samples
     (`b92ebfa26`, `c241b493a`), and a flat drawn Crush hold curve takes the flat capture (`50bab574e`).
4. Checks: the full check (`all`) of `597a9dbab` passed 294/297 core and 3/4 window; every shaper suite passed.
   The four failures are the same four as round 2's, in suites this branch does not touch (see "Checks", round 3).

Next, in this order: the director's A, B and C (with "A a": append the pool's Pd declarations and the reserved
switches to `ADI-Shaper.pd` and update the descriptor test that rejects 2049); one run of `adi_library_tests`
and `adi_ui_document_tests` on a quiet PC; then the Reserve items under "Unfinished". Nothing else on the
mission's list is left that needs no id: the free curve, its drawing operations, the held shapes, tempo sync and
restart by note are all built in the core and tested.

**Round 2 (29 November, unattended) is on the branch `local/shaper-r2`**, which starts at `local/shaper`'s head
`261a69593` and adds this round's commits. Why a second name: `local/shaper` is still checked out in round 1's
worktree, and git refuses to check one branch out twice; nothing of round 1 was changed. To continue, take
`local/shaper-r2` (or fast-forward `local/shaper` to it once that worktree is gone: it is a plain descendant).

Round 2 in short:

1. `origin/main` is still `411b3a5ca`, already merged; `origin/basics/shaper-chain` is contained. Nothing to merge.
2. The director has not answered A, B or C below (nobody answers tonight), so the pool's Pd declarations and the
   switches were **not** added: they wait for "A a" or "A b".
3. **Built**: the editor's remaining operations as plain functions with tests: horizontal flip, nudge (grid steps
   and the pool's finest step), move, scale and skew a selection, the whole-curve vertical shift, height-match,
   copy and paste with scale (`01e8ac2f5`). Built to the manual, not yet measured against the model. See "Round 2:
   the further editor operations".
4. **Scored again**: on `local/shaper`'s code the 178-row list moves 15 rows from missing to part. See "The score
   on this branch".
5. **Checks**: every shaper suite passes (13/13); the full check (`all`) of `01e8ac2f5` passed 294/297 core and
   3/4 window. The four failures are timing checks in suites this branch does not touch, and each is explained in
   "Checks" (two fail on `origin/main` itself; two are the build PC's load tonight). Existing settings sound as
   before: every existing shaper test passes unchanged.

Next, in this order: the director's A, B and C; then a quiet-PC re-run of `adi_library_tests` and
`adi_ui_document_tests`; then the Reserve items under "Unfinished".

Round 1 of this branch (28-29 November, unattended), as it was written then:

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
| `01e8ac2f5` | Round 2. **The further editor operations** in `adi_shaper_draw.hpp/.cpp`, with five new test functions in `test_adi_shaper_draw.cpp`. No sound path changed. | `core`, filter `shaper`: 13/13 passed. Full check below. |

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

## Round 2: the further editor operations

Built to the manual, not yet measured against the model. All in namespace `adi::dsp::shaper_draw`, no window, each
on a list of points (so the same function serves any band, stage or instance: read a curve with `readCurve`, edit,
write it with `replaceCurve`).

- **`flipHorizontal(points, x0, x1)`** (row 122, with `flipVertical` from round 1). A range of 0..1 is the whole
  wave: it mirrors about the middle of the cycle, the segment across the cycle's turn included. Any other range
  selects the points in it, which mirror about the middle between the first and the last of them, and the curve
  outside them is kept exactly: the incoming segment still arrives at the
  height it did, the outgoing one still leaves at its height. Lines, bends (the bend changes sign: a slow start
  becomes a slow end) and held steps mirror exactly; a held step gains one point, where it must now end. Rounded
  corners stay corners with their weights; the spline through them mirrors within 0.05 in the test (not exactly:
  a corner at the cycle's start lands one pool position short of its end). Tested: the whole wave sample by sample
  against the original read backwards, twice-flipped equals the original, a selection of steps, a selection of
  lines (inside mirrored, outside unchanged), corners, one point.
- **`nudge(points, x0, x1, dx)`** (row 119), with `gridStep(divisions, triplet)` and `fineStep` (one of the pool's
  8,191 positions). The whole wave turns around the cycle (a point at the cycle's end counts as its start, so a
  hard step at the turn stays a hard step in its order); a selection moves and stops at the point beside it, or at
  the cycle's ends, never past. Tested: three turns played against the original shifted, a grid-step nudge, the
  ramps' hard step across the turn, a selection stopping at its neighbour and at the end.
- **`moveSelection`, `scaleSelection`, `skewSelection`** (row 115). Move by dx and dy; scale about an anchor (factors
  0 or more), positions held between the points beside the selection; skew leans the heights across the selection,
  the left end lowered and the right raised by half the amount. My reading: the manual's "skew" is this lean of
  heights; if it is a horizontal shear of positions instead, it is a two-line change.
- **`shiftVertical(points, x0, x1, amount)`** (row 1). The shape is kept until a point meets 0 or 1; that point
  stays there. This is the edit; **the slider form is not built**: the manual's parameter slider moves the curve
  without rewriting it, which needs one more control per stage and band in the render (Reserve, below).
- **`matchHeight(points, reference)`** (row 103): the heights are scaled and moved so their lowest and highest match
  the reference's; a flat wave takes the middle of the range. It reads the points' own heights; a rounded corner may
  pass beyond them.
- **`copyRange` and `pasteRange`** (row 123). A `Clip` keeps the copied points with positions 0..1 across the copied
  part; a paste replaces the points in its range, stretched or squeezed to fill it, heights scaled and moved and
  stopped at 0 and 1. Tested through the pool's words: a whole wave copied from curve 3 to curve 40 plays the same;
  a scaled paste plays 0.25 + 0.5 x the heights; a part pasted into a wider range fills it and the points there make
  way.

## Round 3: a selection in double time, the note's grid, and the drawn curve's two gaps

Built to the manual, not yet measured against the model.

- **`repeatSelection(points, x0, x1, times)`** (row 118, the selection form; `6b8bca48f`). The points from x0 to x1
  play `times` times across the span from the first of them to the last (the span is the selected points', as
  `flipHorizontal` mirrors about its selected points). Each copy starts at the first point's height and ends at
  the last one's: where they differ, one copy joins the next with a hard step (two points at one x, in order);
  where they are equal the copies run on with no extra point. The last copy ends on the original last point, so
  the curve after the selection leaves it as before, and the curve before it arrives as before. A range of 0..1
  is `repeat` (the whole wave). One point, no point or `times` below 2 change nothing. Bends and held steps are
  shapes relative to their segment, so they compress exactly; rounded corners at a join see new neighbours, so
  their spline there is not the original's (not tested beyond lines, bends and holds). Test
  `repeatingASelection`: double time over a bend, a hold and a step, sample by sample against the original; triple
  time over lines with the hard step at each join; equal end heights; the whole wave equals `repeat`; the
  do-nothing cases.
- **The note's grid holds** (row 132; `9d7b469d7`, test only). Test `noteGridHolds`: after a note at song
  position 1, loop jumps to 0.25, 0, 37 and 2.5 play exactly what a band counting from the note plays (the
  anchor is kept; negative distances wrap); a note while the song is stopped restarts the contour (a synced band
  stands still while stopped) and its grid holds when the song starts; a note at frame 100 of a 256-frame host
  block, with the host splitting the block there, restarts at that frame and the next block keeps it. All of
  this passed on the code as it was: nothing needed changing.
- **Clear Tails hears a drawn zero** (row 39 with a drawn return; `b92ebfa26`, the C4459 rename `c241b493a`). The
  eight points' linear return gives a zero node to the frame nearest it, so a zero between two samples still
  clears the tail; a drawn return was heard only at its samples, so a V drawn down to zero almost never cleared.
  Now a drawn point at zero (Hold, Line or Bend; a rounded corner is left out, its spline need not reach it) in
  the half-open span (p - step/2, p + step/2] returns zero, found by binary search over the curve's points, so
  only a drawn return with Clear Tails on pays for it. Test `drawnReturnClearsTails`, the eight points' own test
  repeated with a drawn V: the same result at blocks of 256 and 2,048 (RMS under 2e-7) at 120 and 119.73 BPM,
  the tail cleared (RMS over 1e-4 against Clear Tails off), and a lowest point of 0.0001 keeps the tail sample
  for sample.
- **A flat drawn Crush hold is flat** (`50bab574e`). A drawn curve never claims to be constant, so a drawn hold
  curve with every point at one height did not take the flat capture eight equal points take (the one that,
  at the top, passes every frame and skips the prefilter). Now it does, when the pool says the curve is
  constant. Test `drawnFlatHoldIsFlat`: a drawn flat hold at the top against eight points at 100, within 1e-6,
  over 2,048 frames. I first wrote it at 0.5 too, and it failed at frame 15 (`808fba524` prints where): the pool
  keeps a height in 16 bits, so a drawn 0.5 plays as 0.5000076, which moves the hold clock and so the held
  frames. The check was wrong there, not the code (the flat capture differs from the moving one only at the
  top), so it compares the top only, with a comment saying why (`597a9dbab`). Worth knowing for any later
  "drawn equals eight points" check: compare heights the 16 bits hold exactly.

What a drawn curve still does not do: a flat drawn curve still takes the per-sample path in the other stages (it
costs, it sounds the same: tested for Pan and Width in round 1).

## The score on this branch (the 178 rows)

Starting point: the chain's score in `ADI-local/adi-shaper-against-the-chain.md` section 2 (**45 has, 46 part, 84
missing, 3 out**). The rule is the parity list's: "has" needs a working path a user reaches and a test. Nothing on
this branch reaches a user yet: the pool's words and the held shapes have no Pd ids and the device hears no notes.
So no row becomes "has"; 15 rows move from **missing to part**, each with a working core path and a test:

| # | Row (short) | Evidence on `local/shaper-r2` | What keeps it from "has" |
|---|---|---|---|
| 1 | slider shifts the whole curve | `shiftVertical`, test `shiftingAndMatching` | the edit only; the slider form needs a control (Reserve) |
| 102 | nine waves held, tied to stage and band | `storeWave`/`recallWave`, test `heldShapesSwitchByNote` | no Pd ids, not saved (director's B) |
| 103 | height-match a loaded wave | `matchHeight`, test `shiftingAndMatching` | no shape library to load from; no panel |
| 104 | notes switch held waves; C still restarts | `useWaveNotes`/`noteOn`, test `heldShapesSwitchByNote` | the device hears no notes (director's C) |
| 112 | arc pen | `arc`, test `lineArcAndS` | no panel; the pool's words not declared (A) |
| 113 | S-curve pen | `sCurve`, test `lineArcAndS` | as 112 |
| 114 | grid snap, straight and triplet | `snap`, `gridStep`, tests `snapping`, `nudging` | snapping while drawing is the panel's |
| 115 | select, move, scale, skew | `moveSelection`, `scaleSelection`, `skewSelection`, test `movingScalingSkewing` | the selection gesture is the panel's |
| 116 | delete points, clear the shape | `erase`, `replaceCurve` with no points, tests `lineArcAndS`, `emptyPoolChangesNothing` | as 112 |
| 117 | randomise, keep the rhythm | `randomise`, test `randomising` | as 112 |
| 118 | double and triple time, whole wave or selection | `repeat`, `repeatSelection` (round 3), tests `repeatAndFlip`, `repeatingASelection` | as 112 |
| 119 | nudge by grid or smaller steps | `nudge`, `fineStep`, test `nudging` | as 112 |
| 121 | snap existing points | `snap`, test `snapping` | as 112 |
| 122 | flip horizontally or vertically | `flipHorizontal`, `flipVertical`, tests `horizontalFlip`, `repeatAndFlip` | as 112 |
| 123 | copy between bands, stages, instances; scale on paste | `copyRange`, `pasteRange`, test `copyAndPaste` | as 112 |

Rows 109-111 (free points, corner shapes, line pen) were already "part" on the chain and stay so; row 132 (a note
restarts the contour) stays "part" though it now covers every stage. **On `local/shaper-r2`: 45 has, 61 part, 69
missing, 3 out** (178). If the director answers "A a" and the Devices seat forwards notes ("C yes"), rows 102, 104 and
132 can become "has" with a device test; the editor rows wait for the panel's sheet.

## Checks

| Head | Mode, filter | Result |
|---|---|---|
| `294d2d1ae` (main merged) | `all` | Core build OK; 290/295 passed. Failed: `adi_project_files_tests` (a busy external writer), `adi_agent_log_tests` (three child writers), `adi_scan_cache_tests` (two crash strikes), `adi_link_playback_tests` (tempo publish and repair), `adi_ui_document_tests` (yield between slow loads). Window: build OK, 4/4 passed. |
| `257229435` | `core`, `shaper\|` + the five | Build OK (warnings as errors). 16/18 passed: every shaper suite, the new `adi_shaper_wave_tests` and `adi_shaper_draw_tests` included; `adi_project_files_tests`, `adi_scan_cache_tests`, `adi_ui_document_tests` passed this time. Failed again: `adi_agent_log_tests`, `adi_link_playback_tests`. |
| `411b3a5ca` (`origin/main`, checked out alone for this) | `core`, those two | Both fail on main too, with the same checks. They are the build PC's tonight (process spawning; Link tempo timing under eight sessions' load), not this branch's. |
| `0498e529c` (this round's code) | `all` | **Core build OK; 296/297 passed**: all 13 shaper suites, `adi_shaper_wave_tests` and `adi_shaper_draw_tests` among them. The one failure is `adi_agent_log_tests` (three child writers), which fails on `origin/main` too. `adi_link_playback_tests` passed this time. Window: build OK, 4/4 passed. |

| `01e8ac2f5` (round 2's code) | `core`, `shaper` | Build OK (warnings as errors). **13/13 passed**, `adi_shaper_draw_tests` with its five new functions among them. |
| `01e8ac2f5` | `all` | **Core build OK; 294/297 passed**: every shaper suite. Failed: `adi_agent_log_tests` and `adi_link_playback_tests` (both fail on `origin/main` too, see above), `adi_library_tests` (timeout at 120 s). Window: build OK, 3/4 passed; `adi_ui_document_tests` failed one timing check ("opening yields to the owner between slow plug-in loads"). |
| `f50d0c89b` (the log only, on top) | `core`, `adi_library_tests` + draw | Draw passed; `adi_library_tests` timed out again. Its CMake comment says why: the index worker runs at background priority and took 137 s instead of 2 s beside busy suites; this branch touches no library file. **The build PC's load, not this branch.** |
| `f50d0c89b` | `ui`, twice | 3/4 both times; `adi_ui_document_tests` failed the same timing check (and once the SC-430 Save As check too). The printed line: 1,586 ms wall with one owner turn of 898 ms, so one turn was held off the processor for most of a second; the check wants under a third of the wall. |
| `0498e529c` (round 1's code, between those two runs) | `ui` | 4/4 passed. Round 2 changed no file the window suites use but `adi_shaper_draw.*` (functions nothing in them calls), so I read the three failures as load: the run times grew 203 s, 319 s, 376 s as the night went on. Re-run `adi_ui_document_tests` and `adi_library_tests` on a quiet PC before landing. |

Round 3 (branch `local/shaper-r3`):

| Head | Mode, filter | Result |
|---|---|---|
| `023b481ba` (round 2's head) | `core`, `^adi_library_tests$` | Build OK. **Timed out at 120 s** again, the only test in the slot, no output. Seven other sessions were building; see "Round 3 in short", item 2. |
| `9d7b469d7` | `core`, `shaper_draw` | Build OK; 1/1 passed (`repeatingASelection`, `noteGridHolds` new). |
| `b92ebfa26` | `core`, `shaper` | **Build failed**: MSVC C4459, the helper's local `nodes` hid the file's Chebyshev roots. Renamed in `c241b493a`. |
| `c241b493a` | `core`, `shaper` | Build OK; 12/13 passed. `adi_shaper_draw_tests` failed one check, the flat hold at 0.5 (the check was wrong there: see "Round 3"). Every other shaper suite passed, so the Clear Tails change leaves the existing settings as they were. |
| `808fba524` | `core`, `shaper_draw` | Build OK; failed, and printed the first difference (0.5 only; the top matched). |
| `597a9dbab` | `all` | Five validators OK. **Core build OK; 294/297 passed**: all 13 shaper suites, `adi_shaper_draw_tests` with this round's four new functions among them. Failed: `adi_agent_log_tests` (three child writers) and `adi_link_playback_tests` (tempo restart and backward-seek repair), both of which fail on `origin/main` too (round 1's row above); `adi_library_tests` (timeout, as above). **Window: build OK, 3/4 passed**; `adi_ui_document_tests` failed "SC-430: staged Save As publishes with the warning saved alongside its result" (523 s run; the same check failed once in round 2 under load). These are the four that failed at round 2's head, for the same reasons; this round touched only `adi_shaper.cpp`, `adi_shaper_draw.*` and their test. |

Five validators pass at every head above (run here before each full check, and by the slot).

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
- Not built (after round 3): the whole-curve shift **by the parameter slider** (row 1: the edit is built, the
  slider is not), slot selection by automation (row 105). (Double and triple time on a selection, round 2's third
  item, is built in round 3.) Reserve: one "shift" control per stage, band and lane for the slider form (66 curves, or 33 if
  only the first lane), and one "wave slot" control per target for row 105.
- Not measured: everything in "The free curve" above. The note map (C# to A for slots 1 to 9) is this round's
  reading of the manual.
- The panel stack (`clones/shaper-curve-edit`) is still not merged; its pool now is, unchanged but for two
  index casts (`c13eda1df`). Its Volume Trim and Width Gain wait for the director's B in the reading file.

## For the director

Still open after round 2 (no answer arrived; round 2 built only what needs none of them). With "A a" the next
round appends the pool's 1,024 words to `ADI-Shaper.pd`; with "C yes" the held shapes and note restarts become
testable in the device. Three choices only you can make:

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
