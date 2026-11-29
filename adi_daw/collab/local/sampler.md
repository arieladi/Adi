# Sampler up to Live 12's Sampler (SC-483), the local night's log

The mission: the Sampler up to Live 12's Sampler, in the order of the chain's log
(`git show origin/basics/sampler-log:adi_daw/collab/basics/sampler.md`) and the list
`adi_daw/docs/review/device-parity-2026-11-28.md`, part SC-483 (row numbers below count
that part's features from 1, its section rows not counted, as the chain's log does).
Zones are built as `ADI-local/zone-model-spec.md` (written the same night, not in the
repository) asks, where that is mine to decide.

- Branch: `local/sampler`, made from `origin/basics/sampler-chain` (536b20062), with
  `origin/main` (411b3a5ca) merged in at 217c5598d (three files, no conflict).
- GitHub was closed: nothing pushed, no pull request. Built and tested on the build PC,
  slot 5, through `slot.sh` (MSVC Debug, warnings as errors).
- Read the chain's log first: "Where things are" there says where the Sampler's code,
  its parameters and its zone table live.

## Round 1 (28 to 29 November 2026)

### What was done

| Commit | What | Rows |
|---|---|---|
| 217c5598d | `origin/main` merged into the chain. | |
| 827edf922 | The zone table as the zone model spec's 3.4 asks (its items 1 to 4; see below). Zone Scale. | 16, 46 |
| edc65f6c4 | Round Robin reset, parameter 53. | 19 |
| b66b26316 | A test: a new zone table before every block while 32 layers play allocates nothing (the spec's test 7). This log. | |

**827edf922, in detail.**

1. *Fades are positions in the stream.* The `zones` stream writes each range as Live and
   PLAN DEV-02 do: four whole numbers, low, high, where the rise ends, where the fall
   begins (no fade = `[low, high, low, high]`). In memory `Sampler::Range` keeps fade
   widths, because the bank mode's saved form (role `component`, from before SC-483,
   used by tests only) and its tests use them; `zoneJson`/`zoneFrom` (`ZoneForm::Slot`)
   turn one into the other exactly. A range that is not four whole numbers in 0..127 is
   refused, one out of order becomes widths that `valid` refuses, and `publishSlotZones`
   refuses a non-whole range too. The hosted test `samplerZones` wrote widths
   (`[0,59,0,0]`); it now writes positions (`[0,59,0,59]`), with a comment why.
2. *The zone fades' law is the instrument's.* Parameter 52, "Zone fade: constant
   power", on by default as every zone's was (row 16: Live's one Lin/Pow switch). In slot
   mode a zone's own `constantPower` is neither read nor saved; the bank mode keeps it.
   `slotZoneState` set the law per zone; it now sets parameter 52 and also checks that a
   zone's own field changes nothing in slot mode.
3. *Newer fields survive.* What a zone object, or the table object, holds that this
   build does not know is kept (as CBOR, per slot, on the message thread) and written
   back under the known fields on save; an edit of a slot keeps them.
4. *Undo of the first zone edit is heard at once.* New `DeviceInstance::resetState(role)`
   (default: does nothing, returns false). `ParamOps`, when a state row is cleared (the
   inverse of an edit that created the row), calls it before taking the baseline; the
   built-in host passes it to the native's own roles; the Sampler returns to the fresh
   table. Plug-ins keep their chunk as before.
5. *Scale* (row 46): zone field `scale`, percent, 100 by default; the pitch moves
   `scale/100` semitones a key from the root (`OneShot::Travel::keyScale`, 1 = OneShot's own
   arithmetic bit for bit). -200..200 accepted.

**edc65f6c4.** Parameter 53 "Round Robin reset": Off, 1/16, 1/8, 1/4, 1/2, 1 bar, 2 bars,
4 bars. While the song plays, the first note in each step of the grid starts the cycle again
(Forward: the first matching layer; Backward: the last). The step is computed from the
block's `TransportInfo` (bar, beat, the quarter's remainder, tempo) and the note's frame.
Stopped: no grid, and starting the song restarts the cycle.

### Checks

| Head | Mode | Result |
|---|---|---|
| 217c5598d (the merge, before any change of mine) | all | core: 285 of 291 passed, 6 failed: `adi_agent_log_tests`, `adi_scan_cache_tests`, `adi_recording_commands_tests`, `adi_warp_playback_tests`, `adi_link_playback_tests`, `adi_ui_document_tests` (the last two 89 s and 602 s: timeouts and timing under load). ui: 4 of 4 passed. None of the six touches the Sampler. |
| 827edf922 | core, filter: the five Sampler suites, `adi_param_ops*`, `adi_param_live*` and five of the six above | 9 of 12 passed. All Sampler, built-in, OneShot, sample-slot and parameter-op suites passed. Failed again: `adi_agent_log_tests` (child processes), `adi_warp_playback_tests` ("prime warped project"), `adi_link_playback_tests` (tempo history): they failed the same way on the merge before my change. `adi_scan_cache_tests` and `adi_recording_commands_tests` passed this time. |
| edc65f6c4 | core, filter: the five Sampler suites and `adi_warp_playback_tests` | 6 of 6 passed. `adi_warp_playback_tests` passes alone: its failures above were the load. |
| b66b26316 | **all** | core: **288 of 291 passed**, 3 failed: `adi_agent_log_tests`, `adi_link_playback_tests`, `adi_library_tests` (timeout, 120 s). ui: **4 of 4 passed** (the four window suites and the app). |
| b66b26316 | core, filter: the three that failed | all three fail again alone: `adi_agent_log_tests` (its three child-process checks), `adi_link_playback_tests` (tempo-history checks, different ones each run), `adi_library_tests` (timeout, twice alone). |

**What remains, and why I believe none of it is this work's.** `adi_agent_log_tests` and
`adi_link_playback_tests` failed the same way on the merge 217c5598d, before any change of
mine. `adi_library_tests` passed on that merge's full run and times out now; it builds and
scans a media library on disk with worker threads (`tests/test_library.cpp`: the library
index, media ops and the store) and reaches none of the files this branch changed (the
Sampler and OneShot cores, `ParamOps`' cleared-state branch, the built-in host, the
`DeviceInstance` interface). Not proven: whoever continues should run
`adi_library_tests` on 217c5598d and on this head on a quiet build PC; if it passes on the
first and times out on the second, the cause is here after all.

### Decisions taken here, and why

- **Positions in the stream, widths in memory.** The stream is what is kept for ever; memory
  can change later without a format rule. Rewriting every bank-mode test's ranges to
  positions would have been a large change of tests that prove nothing new. When the shared
  `KeyMap` type of the spec is made (its step 1), memory can follow the stream.
- **The fade law stays `sin(w * pi/2)`** (ADI's constant-power law from before), not the
  `sqrt(w)` of PLAN DEV-02's sfizz vectors. Changing it would change every saved bank state's
  sound, and DEV-02 says Live's measured law decides. See "For the director", 2.
- **The stream keeps version 1.** No saved project holds a `zones` stream yet (main never
  wrote one; the chain has not landed), so the position form is version 1's meaning.
- **Round Robin reset reads the block's `TransportInfo`, not the device clock.** The device
  clock (`NodeIo::deviceTransport`) reaches only built-ins flagged `usesTransportPosition`,
  and that flag changes how the graph feeds the device (its events at arrival, its tempo);
  turning it on for the Sampler is not a change to make without its own proof. The
  transport gives the bar, the beat and the quarter's remainder: exact for beats of a
  quarter or shorter; for a half- or whole-note beat (2/2, 3/2) a step finer than the beat
  may come up to a quarter early. Written in `Sampler::robinStep`.
- **Reset items are ADI's**: Off, 1/16 to 1/2, 1, 2, 4 bars (`kRobinResetQuarters`).

### Not done, and why

- The spec's choice E (one row per layer instead of one `zones` row) and choice D (which of
  the two OneShot engine changes is redone) are the director's; nothing was changed for them.
  Built on the chain's engine as it is.
- The spec's test 6 (a new sample and its zone in the same block): the core test harness hands
  sample and table together between blocks, so the mismatch cannot appear there; it needs the
  host's two publications. Not written.
- Rows 20 to 31 (the layer list's commands: delete, duplicate, rename, distribute, sort,
  normalize, select matching) are editor operations over the table; none built yet.

## Round 2 (29 November 2026, night)

**Branch.** `local/sampler` is still checked out in round 1's worktree, which this round may not
touch, so round 2 works on **`local/sampler-r2`**, made from `local/sampler` (2810a8c68): it is
`local/sampler` plus this round's commits, a fast-forward of it. Whoever continues: take
`local/sampler-r2` (or fast-forward `local/sampler` to it once round 1's worktree is gone).
`origin/main` had not moved (411b3a5ca, already merged at 217c5598d).

### What was done

| Commit | What | Rows |
|---|---|---|
| c90d6fada | The layer list as functions over the zone table: `src/adi/sampler_layers.hpp/.cpp` (namespace `adi::sampler`), its tests in `tests/test_builtin_devices.cpp` (`samplerLayerListTable`, `samplerLayerListProject`). | 21 to 25, 28 to 31 |
| a7f2ddca6 | The project test reads what the running Sampler holds, not `appliedState`'s answer (it answers "changed", and an opener's empty sample on an empty slot changes nothing). | |

**c90d6fada, in detail.**

- *Table functions* work on the stream's own object (`{"version":1,"zones":[...]}`, ranges as
  positions), so a field an edit does not touch, and any field a newer build wrote, stays:
  `distributeEvenly` (row 24: the selected layers, in the order given, share 0..127 in equal
  adjoining parts, no fades; for the key, velocity or select editor), `distributeAroundRoots`
  (row 25: halfway between neighbouring roots, the lower layer takes an odd gap's middle key,
  layers with one root share one range, the lowest from 0, the highest to 127),
  `matchingRange` (row 30: all four positions equal), `renamed` (row 23),
  `normalizedGain` (row 28: the peak to 0 dBFS, gain kept in -90..24 dB, a silent layer
  unchanged), `normalizedPan` (row 29: pan = (L² - R²)/(L² + R²), which balances the two
  peaks under the Sampler's pan law `sqrt(1 -+ pan)`), `samplePeaks` (per channel, between the
  zone's start and end, read from the sample state's own float backup).
- *Project edits*, each ONE journal batch of ordinary `device.loadState` ops (no new op type),
  prepared off the audio thread and committed by the existing `commitSampleAssignment`
  (blobs, hash check, the journal head): `prepareZones` (any table edit: one op of role
  `zones`), `prepareDeleteLayers` (row 21: the slots' samples empty, their zones fresh),
  `prepareDuplicateLayers` (row 22: each filled layer, sample and zone, into the lowest empty
  slot; refused when all 32 are filled), `prepareSortLayers` (row 31: by name, key, velocity
  or select, ascending or descending), `prepareNormalize` (rows 28, 29). A sample written to a
  slot that had no row first gets the empty sample, the opener of `sample_slots.cpp`, so
  Undo empties the running slot.
- *A layer's name* (row 23) is the stream field `name`. The DSP core does not read it: the
  table keeps it as it keeps every field it does not know, and writes it back (comment in
  `sampler.hpp`). Without one, the list's name is the sample's file name
  (`media_files.orig_name` by the sample's media hash: `layerName`).
- Proved in the test: each edit plays as it should in a running Sampler fed by the glue
  (`ParamOps::appliedState`), and Undo plays as before (normalize, duplicate, delete); sort
  moves samples with their zones and sounds the same; a missing device and slot 33 are refused.

**Decisions taken here, and why.**

- **Sort moves layers between the filled slots.** ADI's layers are 32 fixed slots, Live's list
  is a list. A sort writes the filled layers into the slots that were filled, in the new
  order; empty slots stay where they are; equal layers keep their order (stable). Moving a
  sample is its `sample:n` row rewritten with the other slot's sample.
- **Duplicate goes to the lowest empty slot**, not "just after" the original: slots are fixed
  places, and the list order is the slot order.
- **Names sort without case** (ASCII lower-case), as a file browser does.
- **Normalize reads the part the layer plays** (start to end), not the whole file. Live's
  choice is a reading owed (below).
- **No row 20, 26, 27 here**: choosing a layer from a list, zooming the range editor and
  revealing the source in the Browser are editor surfaces; their look is the director's
  (ADR-0243). The functions they will call exist.

### Checks (round 2)

| Head | Mode | Result |
|---|---|---|
| 217c5598d (the merge, before any change) | core, filter `adi_library_tests` | **fails: timeout (120 s)**, as it did on b66b26316 (three times alone). So its timeout is not this branch's work: it is the build PC's load (eight sessions) or a fault already on main. Settled. |
| c90d6fada | core, filter: the four Sampler suites (`adi_sampler_tests`, `adi_builtin_devices_tests`, `adi_oneshot*`, `adi_sample_slots`) | 4 of 5 passed; `adi_builtin_devices_tests` failed two of its new checks (the test's own two mistakes: see a7f2ddca6). Built clean, MSVC Debug, warnings as errors. |
| a7f2ddca6 | core, the same filter | **5 of 5 passed.** |
| a7f2ddca6 | **all** | core: **287 of 291 passed**, 4 failed: `adi_project_files_tests` (a busy external writer's timing), `adi_agent_log_tests` (its three child-process checks, as on the merge 217c5598d), `adi_progressive_decode_tests` (a concurrent publication), `adi_ui_document_tests` ("opening yields to the owner between slow plug-in loads"). `adi_library_tests` passed this time. ui: **3 of 4 passed**, `adi_ui_document_tests` the same check. Built clean in both (MSVC Debug, warnings as errors). |
| 438f3ffd2 (a7f2ddca6 and this log) | core, filter: the three besides `adi_agent_log_tests` | `adi_project_files_tests` and `adi_progressive_decode_tests` **pass alone** (the load). `adi_ui_document_tests` fails again, the same check: a timing check of opening a project with slow plug-ins, which failed on the merge 217c5598d before any change of mine too (round 1's first row) and reaches nothing this round changed (two new files called only by the Sampler's tests, and a comment in `sampler.hpp`). |

**What remains, and why it is not this work's.** `adi_agent_log_tests` and
`adi_ui_document_tests` failed on the merge 217c5598d before any change of mine and fail the
same way now; the code this round added is reached only by its own tests. Whoever lands the
chain should run both on main on a quiet build PC.

## Round 3 (29 November 2026, night)

**Branch.** `local/sampler-r2` is checked out in round 2's worktree, so round 3 works on
**`local/sampler-r3`**, made from `local/sampler-r2` (2767e8dcb): a fast-forward of it, and so
of `local/sampler`. Whoever continues: take `local/sampler-r3`. `origin/main` had not moved
(411b3a5ca, merged at 217c5598d).

### What was done

| Commit | What | Rows | Parameters |
|---|---|---|---|
| 7da7675e1 | The pitch and filter envelopes' A, D and R Slope; the Aux envelope with two destinations. | 83 (curves), 90, 91 (Aux) | 54 to 74 |
| 8a9a7922e | Loop modes for the pitch, filter and Aux envelopes (first law; replaced by the next). | 85 | 75 to 83 |
| 796a0b6aa | The Loop modes take OneShot's amp envelope laws (SC-482): one law for both devices. | 85 | 75 to 83 |
| 454b2ecb0 | The Shaper: Soft, Hard, Sine, 4-bit, before or after the filter. | 79, 80 | 84 to 87 |

(Row numbers as the chain's log counts them; in the list's own table these are the rows
"Adjust envelope endpoint levels and the curvature", "Generate an independent loopable
auxiliary envelope", "Send the auxiliary envelope to two ... destinations", "Repeat the ...
envelope in Loop, Beat, Sync or Trigger modes", "Choose a Soft, Hard, Sine or 4-bit
waveshaper curve" and "Route the waveshaper before or after the filter".)

**In detail.** Every new parameter's default is the sound the Sampler had without it, so a
project saved before them opens and sounds the same (the 26-probe sound test still passes);
ids only added (54 to 87, the Sampler's own next ids, as rounds 1 and 2 took 52 and 53); no
allocation or lock on the audio thread (`renderSlots` audits every block of every new test);
no look changed (parameters only, no surface).

- *Slopes* (`OneShot::sloped`): a segment at slope s (parameter / 100, -1..1) goes
  `(1 - exp(-5 s t)) / (1 - exp(-5 s))` of its way at fraction t of its time; exactly t at
  slope 0, so the envelopes are as before bit for bit. Halfway: 92.4 % at s = 1, 7.6 % at
  s = -1 (one curve turned round). Parameters 54 to 56 (pitch: attack, decay, release),
  57 to 59 (filter).
- *Aux envelope*: on (60), attack, decay, sustain, release, initial, peak, end (61 to 67, the
  ranges of the other two), its slopes (68 to 70), destination A and its amount (71, 72),
  B and its amount (73, 74). Destinations: Off, Pitch, Cutoff, Volume, Pan
  (`OneShot::AuxTo`); amounts -100..100 %. ADI's laws (`oneshot.hpp`): Pitch 48 a L semitones,
  Cutoff 6 a L octaves, Volume times `1 - a (1 - L)` above 0 and `1 + a L` below, Pan + a L.
  Unheard (and so exact: + 0 and * 1) unless on with a destination that has an amount.
  Live has 29 destinations; the other 25 need the modulation to reach those parameters per
  voice, which the voice engine does not have: not built.
- *Loop modes* (`OneShot::EnvelopeLoop`), three parameters an envelope: the mode (None,
  Trigger, Loop, Beat, Sync, Live's order), Loop time (.1..20000 ms, 100) and Repeat
  (.0625..16 quarter notes, 1): the pitch envelope's 75 to 77, the filter's 78 to 80, the
  Aux's 81 to 83. Trigger ignores note-off and releases after the decay; Loop goes back to
  the initial level over the loop time at the end of the decay of a held note and attacks
  again; Beat does the same at every Repeat from the note-on; Sync on the song's grid of
  Repeat (Beat while the song is stopped). None is every envelope as before, line for line.
- *Shaper*: on (84), type (85: Soft, Hard, Sine, 4-bit), amount (86, 0..100 %), after the
  filter (87, off: before). ADI's curves on the signal times a drive `1 + 15 x amount`
  (`OneShot::shaped`): `tanh`, clip to -1..1, `sin(y pi/2)` (folds above 1), clip and round
  to 1/8. Per voice, per channel, after the loop crossfade.
- Tests: `test_sampler.cpp` `slotEnvelopes` (slopes of all three segments, pitch and filter),
  `slotAuxEnvelope`, `slotEnvelopeLoops`, `slotShaper`, and the declarations (87, each new id,
  range and default); `test_builtin_devices.cpp` `samplerSession` counts 87 (comment says why).

### Decisions taken here, and why

- **The Loop modes are OneShot's (SC-482), not my first reading of Live's manual.** The OneShot
  chain (`local/oneshot-r2`, 430c57852 and 1f252efca) had built the same chooser for OneShot's
  envelopes. My first version (8a9a7922e) jumped back to the initial level at a repeat and put
  Sync's first repeat on the nearest sixteenth note (the manual's sentence as I remember it).
  Two laws for one Live control in two ADI devices would be a fault of their own, and choice D
  (a) would redo the Sampler's envelopes on OneShot's anyway; so 796a0b6aa takes OneShot's
  order, ranges, defaults and laws, and the difference from the manual is one reading owed
  for both devices (For the director, 3).
- **The Aux envelope's amounts are per destination, the envelope has none**: Live's Aux has
  "A" and "B" amounts and no amount of its own.
- **The Shaper's amount is a drive, not a dry/wet**: Live's Shaper has one Amount; how Live's
  curve grows with it is a reading owed.
- **The volume envelope is not touched.** Its slopes, its Initial, Peak and End levels, its
  Loop modes, Time < Vel and the global Time and Time < Key all live in OneShot's own amp
  envelope, which the OneShot chain has rebuilt (its amp Loop chooser) and which the zone
  model spec's choice D unifies with the Sampler's `Envelope`. A third version of it here
  would be a third thing to merge. They are the first work after D.

### Checks (round 3)

| Head | Mode | Result |
|---|---|---|
| 7da7675e1 | core, filter: the five Sampler suites (`adi_sampler`, `adi_builtin_devices`, `adi_oneshot`, `adi_oneshot_pd`, `adi_sample_slots`) | **5 of 5 passed.** Built clean, MSVC Debug, warnings as errors. |
| 8a9a7922e | core, the same filter | 4 of 5 passed: `adi_sampler_tests` failed one check, the first Sync law's ("the first repeat on the song's sixteenth note"). Not chased: that law was replaced in the next commit, whose own Sync checks pass. |
| 796a0b6aa | core, the same filter | **5 of 5 passed.** |
| 796a0b6aa | **all** | core: **288 of 291 passed**, 3 failed: `adi_agent_log_tests` (its three child-process checks, as on the merge 217c5598d and in rounds 1 and 2), `adi_ui_document_tests` ("opening yields to the owner between slow plug-in loads", as on the merge and in round 2), `adi_app_control_tests` ("receive its WebSocket reply", a local socket's timing). ui: **4 of 4 passed**. Built clean in both (MSVC Debug, warnings as errors). |
| 0d08cd793 (the Shaper, 454b2ecb0, and the log) | core, filter: the five Sampler suites and `adi_app_control_tests` | **The five Sampler suites passed**; `adi_app_control_tests` failed again, the same check. |
| 2767e8dcb (round 2's head), 7da7675e1, 8a9a7922e | core, filter `adi_app_control_tests`, one run each | passed, passed, passed. |
| 5c60d9212 (round 3's head) | core, filter `adi_app_control_tests` | failed (06:47 run, alone), then **passed** (07:12 run, alone). |

**What remains, and why it is not this work's.** `adi_agent_log_tests` and
`adi_ui_document_tests` failed on the merge 217c5598d before any change of this branch and
fail the same way in every full check since. `adi_app_control_tests` is a flake under the
build PC's load: it failed three times in a row on round 3's code and then passed alone on the
same head, and it reaches nothing of the Sampler (a loopback WebSocket client with a
three-second read timeout, an audio track, the Browser catalogue: `tests/test_app_control.cpp`).
No full check was run after the Shaper (454b2ecb0): the five Sampler suites passed on it, and
it touches only the Sampler's and OneShot's voice code that those suites cover.

## For the director

1. **The spec's choices A to E are yours** (`ADI-local/zone-model-spec.md`, "For the
   director"). This round built only what needed no choice. Recommendation: E (a), one
   stored row per layer, decided before the Sampler lands, because after landing ADI must
   read both forms for ever.
2. **The zone fades' constant-power law.** Built: ADI's `sin(w * 90 degrees)`. PLAN DEV-02's
   vectors are sfizz's `sqrt(w)` (0, .5, .70711, .86603, 1 over keys 1 to 5). Both keep the
   power constant across a crossfade; they differ inside it. Recommendation: keep ADI's law
   until Live is read (one sitting: two overlapping zones, a sine, the midpoint level), then
   make Live's the law of both the Sampler and the racks.
3. **Readings owed from Live** (each one constant): the Scale range (built -200..200, default
   100); the Round Robin reset's menu items; whether stopping the song restarts the cycle.
   Round 2 adds: whether Normalize Volume reads the whole sample or the played part (built:
   the played part) and the level it aims at (built: 0 dBFS peak); where Duplicate puts the
   copy (built: the lowest empty slot); how Distribute Around Root Key splits an odd gap
   (built: the lower layer takes the middle key).
   Round 3 adds: the slope curve (built: `(1 - exp(-5 s t)) / (1 - exp(-5 s))`); the Aux
   envelope's depth on each destination (built: 48 semitones, 6 octaves, full volume, full pan
   at 100 %); the Shaper's four curves and how its Amount drives them (built: a drive of 1 to
   16); the Loop modes' Loop time and Repeat ranges (built: OneShot's, .1..20000 ms and
   .0625..16 quarter notes); and, for the Sampler and OneShot at once, what a Beat or Sync
   repeat does (built: back to the initial level over Loop time, then the attack) and where
   Sync's first repeat falls (built: on the song's grid of Repeat; Live's manual, as I read
   it, says the nearest sixteenth note).
4. **The layer list's surface** (rows 20, 26, 27: the list, the zoom, Show in Browser) waits for
   its sheet. The operations it will call are built and tested (round 2).
5. **Choice D now gates the rest of the envelopes.** The volume envelope's slopes and levels,
   its Loop modes, Time < Vel and the global Time and Time < Key are OneShot's amp envelope,
   which the OneShot chain rebuilt. Recommendation, as the spec's: D (a), land OneShot first;
   then the Sampler's `Envelope` (with this round's slopes, Loop modes and Aux) becomes the one
   envelope both use, and the volume envelope's additions follow on it. This round's Loop
   modes already have OneShot's laws, so that step moves code and decides nothing.

## Reserve

- Nothing reserved. Not taken: no schema minor, no ADR number, no register id, no op name.
  Parameters 52 and 53 are the Sampler's own next ids (as the chain took 25 to 51), and so
  are round 3's 54 to 87.
- If win wants it written down: `DeviceInstance::resetState` is a new host hook ("a device
  whose role has a value without a row returns to it when the row is cleared"); one ADR line
  could record it beside the `zones` stream's own (the chain's log, "Reserve").

## Next (in the mission's order)

0. Round 4 starts from `local/sampler-r3` (this log's commit is its head). First a full check
   (mode all) of that head: the last full one was of 796a0b6aa, before the Shaper.
1. Not yet run anywhere: Linux GCC/Clang and macOS (warnings as errors). Round 3's code was
   written for them (every narrowing spelled, no braced temporaries kept as views).
2. Envelopes: done in round 3 for the pitch, filter and Aux envelopes (slopes, Loop modes, the
   Aux's two destinations). Left, all on the volume envelope and so after choice D (For the
   director, 5): its A, D and R Slope and Initial, Peak, End levels (row 83 for the volume
   envelope), its Loop modes (row 85), Time < Vel (row 84) and the global Time and Time < Key
   (row 87 in the chain's count: "Scale every envelope's timing globally").
3. Not gated, in the list's order, each a voice addition behind `OneShot::Travel` (a fresh
   Travel is OneShot's own sound): the modulation oscillator (rows 59 to 63: FM or AM, 21
   waves, its envelope), LFOs 2 and 3 with their two targets (rows 92 to 101; LFO 1's
   Attack, Retrigger, Offset and key tracking the OneShot chain built for OneShot: after D),
   the MIDI tab's routings (rows 102 to 113). More Aux destinations need per-voice modulation
   of those parameters first.
4. Zones still open: the spec's test 6 (needs the host's two publications), choice E.
