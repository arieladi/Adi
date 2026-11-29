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
4. **The layer list's surface** (rows 20, 26, 27: the list, the zoom, Show in Browser) waits for
   its sheet. The operations it will call are built and tested (round 2).

## Reserve

- Nothing reserved. Not taken: no schema minor, no ADR number, no register id, no op name.
  Parameters 52 and 53 are the Sampler's own next ids (as the chain took 25 to 51).
- If win wants it written down: `DeviceInstance::resetState` is a new host hook ("a device
  whose role has a value without a row returns to it when the row is cleared"); one ADR line
  could record it beside the `zones` stream's own (the chain's log, "Reserve").

## Next (in the mission's order)

1. Done in round 2: `adi_library_tests` (times out on the merge too: not this work's) and the
   layer list's operations. Not yet run anywhere: Linux GCC/Clang and macOS.
2. Envelopes, the plan round 2 left (not started, no code written):
   - **Slopes** (row 83) for the pitch and filter envelopes first: three parameters each
     (attack, decay, release slope, -100..100 %, default 0), ids 54 to 59 at the end of
     `sampler_declarations.hpp`; three fields in `OneShot::Envelope`; in
     `EnvelopeState::advance` the segment's fraction `phase` becomes
     `(1 - exp(-k phase)) / (1 - exp(-k))`, `k = 5 slope` (positive: fast first), and at slope
     0 exactly `phase`, so a saved project sounds the same bit for bit. ADI's law; Live's is a
     reading owed. Update `samplerSession`'s parameter count (53) with a comment.
   - **The auxiliary envelope** (rows 90, 91): a third `OneShot::Envelope` in `Travel`, with
     two destinations, each a menu and an amount; the voice-level destinations OneShot can
     take today are pitch, cutoff, volume and pan (Live has 29: the rest need the modulation
     to reach those parameters per voice). Ids after the slopes.
   - **Loop modes** (row 85: Loop, Beat, Sync, Trigger) and **velocity to envelope time**
     (row 84); then the volume envelope's slopes and end levels (OneShot's own volume
     envelope, shared with the OneShot instrument: mind the spec's choice D).
3. Zones still open: the spec's test 6 (needs the host's two publications), choice E.
