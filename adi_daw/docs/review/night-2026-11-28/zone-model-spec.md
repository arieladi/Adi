# One sample zone and its mappings: OneShot's slices, Sampler's layers, the Drum Rack

Written 28 November 2026, from the local repository only (GitHub closed; nothing built or run).

## Summary (for the director)

1. A **zone** is one sample and how it sounds. A **mapping** says which note plays it. Tonight's Sampler
   work already built most of the zone, inside the Sampler. It is close to right and needs four small
   fixes before it lands.
2. Old projects are safe as built: a Sampler or OneShot with nothing new saved sounds as before, and a
   test pins the Sampler's sound to 26 measured values.
3. OneShot's hand-placed slice markers were stored inside the saved copy of the sample. Every marker
   move then stores the whole sample again. They should move out before that work lands (choice B).
4. In Live a Drum Rack pad is a chain holding a Simpler, with the pad's note and choke on the chain.
   So ADI's Drum Rack shares the zone code with OneShot, not a zone table. That is already the plan.
5. The two sessions changed OneShot's sound engine separately, in clashing ways (11 conflicts).
   One must be redone on top of the other before either lands (choice D).
6. Build order: the shared zone type first, then the Sampler, then OneShot's slices, then the
   conversions between them, then the Drum Rack after the racks.

---

## 1. What was read

| Branch | Head | What |
|---|---|---|
| `origin/main` | 411b3a5ca | DECISIONS.md up to ADR-0266, PLAN.md (DEV-02, DEV-04, DEV-21), SANITY-CHECK.md (SC-482, SC-483), `docs/review/device-parity-2026-11-28.md` (SC-482, SC-483), `src/adi/dsp/oneshot.{hpp,cpp}`, `pd/devices/OneShot.pd`, `docs/format/schema.sql`, `docs/format/SPEC.md` §"Built-in sample roles", `docs/format/TEXT-PROJECTION.md` §"Opaque plugin state" |
| `origin/win/adr-0269` | | ADR-0267 to ADR-0271 |
| `origin/basics/sampler-chain` | 536b20062 | `src/adi/dsp/sampler.{hpp,cpp}`, `src/adi/dsp/oneshot.hpp`, `src/adi/pd_builtins/native_devices.{hpp,cpp}`, `src/juce/builtin_host.cpp`, `src/adi/sampler_declarations.hpp`, `tests/test_builtin_devices.cpp`, `tests/test_sampler.cpp` |
| `origin/basics/sampler-log` | | `collab/basics/sampler.md` |
| `origin/basics/oneshot-chain` | 7316f5428 | `src/adi/dsp/oneshot.{hpp,cpp}`, `src/adi/sample_slots.{hpp,cpp}`, `src/juce/builtin_samples.cpp`, `docs/ENGINE-SAMPLE-SLOTS.md`, `pd/devices/OneShot.md` |
| `origin/basics/oneshot-log` | | `collab/basics/oneshot.md` |

Both chains branch from main at 629a48341 and are not on main. Line numbers below name their branch.

---

## 2. What exists today

### 2.1 On main

- **Sampler** (read in the code). The built-in `org.adidaw.builtin.sampler` runs the core
  `device::Sampler` in "slot mode": 32 fixed layers, layer *i* plays the host's sample slot *i*+1.
  Each layer is a whole OneShot voice engine. Main has no saved zone shape: every filled slot plays
  over every key and velocity, at root C3. The project stores parameters (role `state`) and the 32
  samples (roles `sample:1` to `sample:32`).
- **OneShot** (read in the code). One sample slot (`pd/devices/OneShot.pd:12`,
  `adi.sample $0 1 Sample`). Everything about how the sample plays is a **parameter**: Mode, Start,
  End, Length, Loop, Loop length, Loop fade, Snap, Sample gain, Transpose, Detune and the slice
  controls (`src/adi/dsp/oneshot.cpp` on main, the `specs[]` table, lines 22-62). OneShot has no
  root key; its engine pitches against a fixed `rootKey_ = 60` that only the Sampler changes
  (`oneshot.hpp:127-129` on main). In Slice mode, slice *k* plays on note 36 + *k*
  (`oneshot.cpp:390` on main, `slice(e.dim - 36, ...)`).
- **The sample's stored form** (read in SPEC.md and the code). A `sample:<n>` row holds one CBOR blob:
  kind, version 1, the device's uid, the slot number, the media hash, the source rate, the channel
  count, and the **whole sample's audio** as float (`source_f32le`). The blob's name is the BLAKE3 hash
  of all of it (`sample_slots.cpp:47-55` on the oneshot chain, `addState`).
- **The Drum Rack** (read in PLAN.md DEV-04). Nothing built. The plan already says: "a sample drop
  makes a OneShot chain", choke is done by the rack's router, and pads show the chains' Receive notes.
  The rack tables exist: `device_chains` keeps `key_zone`, `vel_zone`, `chain_zone` as BLOBs of
  (low, high, low_fade, high_fade), NULL meaning the full range (`docs/format/schema.sql:620-634`).
  DEV-02 says the BLOB is exactly 4 bytes, with low ≤ low_fade ≤ high_fade ≤ high: the fades are
  **positions**, as in Live's own Sampler layout (PLAN DEV-02, RK6).
- **What an agent can read** (read in TEXT-PROJECTION.md). A `plugin_state` blob shows in the text
  projection only as its length and a digest. A zone kept in device state is invisible there.

### 2.2 What the Sampler chain built tonight (`origin/basics/sampler-chain`)

Read in the code:

- `Sampler::Zone` (`src/adi/dsp/sampler.hpp:10-30`): key, velocity and sample-select ranges, each
  `{low, high, fadeLow, fadeHigh}` as doubles (lines 7-9); root, start, end, loop start, loop end,
  sustain loop on, forward-and-back, release mode (0-3), release loop start, release crossfade, loop
  crossfade, gain in dB, pan, detune, the two loops' own detunes, `constantPower` (the zone fades' law),
  and, for the old bank mode only, `channels`, `sampleRate` and `std::vector<float> samples`.
- The zone table is a **state stream of its own**, role `zones` (`sampler_declarations.hpp:104`),
  beside `state` and `sample:1..32`. The host lists, saves and loads it through new virtuals on
  `NativePdDevice` (`native_devices.hpp`, the `stateRoles/saveState/loadState/pumpMainThread` block;
  `native_devices.cpp:417-428`; `builtin_host.cpp:210, 215, 232`).
- Saving lists only the slots that differ from a fresh zone, each with its slot number, as CBOR
  version 1 (`sampler.cpp:286-298`). Loading refuses the whole table, keeping the old one, if any zone
  is invalid, a slot is out of 1..32 or listed twice (`sampler.cpp:299-327`). A missing field takes a
  fresh zone's value (`zoneFrom`, `sampler.cpp:37-64`).
- The table is published with the lock-free `SnapshotPublisher` (`sampler.cpp:271-285`). The audio
  thread re-applies all 32 zones to their voice engines when the table's sequence changes
  (`sampler.cpp:690-695`, `applyZone` at 258-270).
- Round Robin chooses one matching layer per note-on (`chooseLayers`, `sampler.cpp:421-496`).
- Tests (read in the code; the log says they passed on MSVC Debug on slot 9): `slotZoneState`
  (`tests/test_sampler.cpp:267`), `slotLoops` (406), `slotQuality` (540), `slotPitch` (643),
  `slotEnvelopes` (707), `slotRoundRobin` (814); hosted and in a project through reopening and Undo,
  `samplerZones` (`tests/test_builtin_devices.cpp:903-978`); the old sound held as 26 probes within
  1e-6, `samplerSavedBefore` (`test_builtin_devices.cpp:847`).

### 2.3 What the OneShot chain built tonight (`origin/basics/oneshot-chain`)

Read in the code:

- 26 new OneShot parameters after `VelToVol` (`oneshot.hpp`, the enum), each defaulting to the old
  sound; `legacyState` (`tests/test_oneshot.cpp:790`) proves a 41-parameter state renders the same.
- Slices placed by hand (`prepareSampleSlices`, `src/adi/sample_slots.cpp:263-302`). The list is
  written as a `slices` field **inside the `sample:1` blob**, next to the audio, and the whole blob is
  written again (`sample_slots.cpp:290-294`, then `addState`). Restoring the slot passes the list into
  `prepareOneShotSample` (`src/juce/builtin_samples.cpp:214-218`), so the sample is prepared again.
- Reverse and Crop write a changed copy of the file and assign it (`sample_slots.cpp:167-261`).
- Sensitivity keeps 21 transient lists in every prepared sample (`oneshot.hpp`, `PreparedSample`).

### 2.4 The two chains collide

Read with `git merge-tree` (legacy mode, nothing written): merging the two chains gives 11 conflict
hunks, all in `src/adi/dsp/oneshot.hpp` and `oneshot.cpp`. Both chains add a nested `struct Envelope`
to `OneShot` with different members; both add pitch and filter envelopes to `Voice` in different ways;
both add Spread in different ways (the OneShot chain gives one voice a second read position,
`position2`; the Sampler chain starts a second voice with a `partner` ticket on `queueNoteGain`).
My inference: whichever lands second must re-express its additions on the other's engine.

---

## 3. The design

### 3.1 The rule that splits zone from mapping

What Live does, as I read it (to confirm in Live where marked):

- **How a sample sounds and travels** belongs to the sample: in Sampler, each zone's Sample-tab
  settings (root key, detune, volume, pan, start, end, the sustain and release loops with their modes,
  crossfades and detunes). In Simpler, the same things are the instrument's own controls, because
  Simpler holds one sample.
- **Which note picks it** is the mapping: Sampler's key, velocity and sample-select ranges with
  their fades; Simpler's slice number (slice *k* on note 36 + *k*); a Drum Rack pad's Receive note.
- **How a note starts, stops and cuts other notes** is the instrument's or the rack's: voices,
  retrigger, Classic / 1-Shot / Slice, Trigger / Gate, Mono / Poly / Thru, Round Robin, Spread, Glide
  on the instrument; the choke group on the Drum Rack pad's chain (PLAN DEV-04).

This settles the reviewers' split. The sustain and release loop modes are "playback" and stay in the
zone, as in Live. Choke, Trigger/Gate and the 1-Shot mode stay out: they decide what a note does, not
what the sample is. Two fields of tonight's zone break the rule and should move (3.4).

### 3.2 The data shape

Three pieces, in a new header `src/adi/dsp/sample_zone.hpp` (my proposal):

**`SampleZone`: the sound.** Trivially copyable, no vector, no string.

| Field | Unit and range | Default (= today's sound) | Today in Sampler::Zone |
|---|---|---|---|
| `root` | key 0..127 | 60 | `root` |
| `detune` | cents -50..50 | 0 | `detune` |
| `gainDb` | -90..24 dB | 0 | `gainDb` |
| `pan` | -1..1 | 0 | `pan` |
| `start`, `end` | fractions of the sample, start < end | 0, 1 | same |
| `loop` | sustain loop on | false | `loop` |
| `loopStart`, `loopEnd` | fractions; loopEnd < 0 = the zone's end | 0, -1 | same |
| `loopFade` | 0..1 | 0 | `crossfade` |
| `pingPong` | sustain loop forward and back | false | same |
| `release` | 0 stay in loop, 1 play on, 2 release loop, 3 that loop forward and back | 0 | same |
| `releaseLoop`, `releaseFade` | fractions, 0..1 | 0, 0 | same |
| `loopDetune`, `releaseDetune` | cents -50..50 | 0, 0 | same |

What it does not hold: the audio and its hash. Those stay in the `sample:<n>` row of the same slot.
**The slot number is the zone's identity** inside a device; it already names the sample's row. Writing
the hash a second time into the zone would make two places that can disagree.

**`KeyMap`: a Sampler layer's mapping.** Three ranges (key, velocity, sample select), each
(low, high, low_fade, high_fade) as **integer positions** 0..127 with low ≤ low_fade ≤ high_fade ≤ high.
That is the shape PLAN DEV-02 fixes for the rack's chain zones, so a Sampler layer and an Instrument
Rack chain share one type and one weight function with both fade laws (my proposal).

**The slice map: OneShot's mapping.** No stored zone per slice. A slice is a stretch of the one zone
found at note-on: slice *k* = note − 36 (read in the code, `oneshot.cpp:548` on the oneshot chain). Its
boundaries come from Slice by (Region, Beat, Transient at a Sensitivity, Manual). Only Manual's markers
are data: a sorted list of frames, 0 implied, at most 63 (read in the code, `sample_slots.cpp:282-287`).

**The pad map: the Drum Rack's mapping.** Not in any device. It is the pad chain's row in
`device_chains`: Receive note, Play note, choke group. Those columns do not exist yet (PLAN DEV-04,
"the schema has no Receive, Play or Choke"); they come with DEV-04 as a schema minor. The pad's sound
is a OneShot on that chain, with its own one zone.

So the "shared zone" is shared **in code**: one type, one validation, one CBOR form, one function that
turns it into voice settings. It is not one table that three instruments point into. A table shared
across devices would break presets, copy and paste and Hot-Swap, which carry a device's own rows.

### 3.3 Where it is stored, and why

| Piece | Stored in | Why |
|---|---|---|
| Sampler's zones and key maps | device state of the Sampler (`plugin_state`), as built | Live keeps them inside the device and its preset. Presets take every role. Copy, paste, Hot-Swap and Undo already work for device state. No schema minor. Not parameters: 32 layers × ~25 values would be 800 rows on the card and in every automation chooser (the session's reason, which I share). |
| OneShot's zone | OneShot's **parameters**, as today | Live's Simpler automates Start, End, Loop, Length, Fade, Gain, Transpose and Detune. Moving them into state would break Live's way and every saved automation lane. |
| OneShot's Manual slice markers | a role of its own, `slices`, in device state (proposal, choice B) | Not inside `sample:1`, see 3.4. |
| A Drum Rack pad's note and choke | the project's tables (`device_chains`, DEV-04) | In Live they belong to the rack's chain. The router reads them (PLAN DEV-04). |

The cost of device state (read in TEXT-PROJECTION.md): the text projection shows it as a length and a
digest. An agent or a person reading the project cannot see a layer's root key. ADI owns these streams,
so the projection could decode ADI's own built-in roles (`zones`, `slices`) as readable fields, as it
already projects `plugin_params`. That is choice A.

### 3.4 What tonight's work needs before it lands

**Sampler chain (fits; four small reshapes).** Every one is cheap now, because no saved project has a
`zones` stream yet (main never wrote one). After landing, each becomes a format rule kept for ever.

1. **The fades are widths in the code and positions in the plan.** Read in the code: `weight`
   (`sampler.cpp:248-257`) treats `fadeLow` as a width (gain = (x − low) / fadeLow), and `valid`
   (`sampler.cpp:226-231`) checks `fadeLow + fadeHigh ≤ high − low`. PLAN DEV-02 and the schema
   comment use positions. Recommendation: write positions in the stream, as Live and DEV-02 do, and
   make the ranges integers. Then one `Range` type serves the Sampler and the racks.
2. **The zone fades' law is per zone in the code, instrument-wide in Live.** Read in the code:
   `constantPower` is a zone field (`sampler.hpp:15`). The parity review (row "Switch the zone fades
   between linear and constant-power laws") and the session's own "Next" item 3 say Live has one
   switch for the instrument. Recommendation: make it a Sampler parameter (next free id, 52, default
   constant power as today) and drop it from the zone.
3. **Unknown fields are lost on save.** Read in the code: `zoneFrom` reads only the names it knows and
   `saveSlotZones` writes only `zoneJson`'s (`sampler.cpp:10-64, 286-298`). A project opened in an
   older ADI and saved there loses the newer fields. SPEC promises the opposite for sample roles
   ("Unknown fields ... remain"). Recommendation: keep each zone's loaded object and write the known
   fields over it.
4. **Undo of the first zone edit leaves the running device wrong.** The session's log says so itself:
   the first edit creates the `zones` row, Undo removes it, and the running Sampler keeps the edited
   table until the project is reopened. Its advice is that each editor writes the fresh table first.
   Recommendation: fix it once in the host instead. When an ADI built-in's own role disappears, the
   host loads that role's fresh value (an empty table) into the device. Then no future op can forget.

One more, which is choice E: one `zones` row for all 32 layers, or one row per layer (`zone:1` to
`zone:32`, beside `sample:1` to `sample:32`). With one row, every edit rewrites the whole table, and two
people editing two different layers at once (ADR-0263's collaboration) collide on one row. With a row
per layer, an edit touches one layer only, and a slot's sample and zone sit side by side. Cost now:
`saveSlotZones`/`loadSlotZones` become per slot (about a day with the tests).

The bank mode (`Sampler::Sampler()`, `publishZones`, role `component`, `sampler.cpp:361-384,
742-798`) is used by tests only (read in the code: no source file calls `publishZones`). It is the one
place a zone holds audio. My inference: it can be removed once the slot tests cover what its tests do.

**OneShot chain (fits, one reshape): the `slices` field must leave the sample blob.** Read in the code:
`prepareSampleSlices` writes the list into the `sample:1` state and stores the whole blob again; the
blob's name is the hash of everything in it, the audio included (`sample_slots.cpp:47-55, 290-294`).
My inference from that: every added, moved or deleted marker stores another full copy of the sample
(up to 4M stereo frames, about 32 MB) in `state_blobs` and in the Undo history, and prepares the whole
sample again, the 21 transient passes included. Twenty marker moves on a long loop could add hundreds
of megabytes to the song file. Recommendation: a OneShot role `slices` (a small CBOR list), loaded by
`OneShotNative` like the Sampler's `zones`; the sample stays untouched. A dragged marker then costs a
few bytes. Cost: rework of commit 3a19f22f (`prepareSampleSlices`, the `restoreBuiltinSample` hook,
the test tail of `reverseAndCrop`, one line of `ENGINE-SAMPLE-SLOTS.md`), about a day. That is choice B.

The same fact matters for the Drum Rack later (my inference). Because the slot number and the device's
uid are inside the sample blob, the same audio in sixteen pads is sixteen different blobs. Live's
"Slice to Drum Rack" would store the sample sixteen times. A version 2 of the built-in sample state,
with the audio in a blob of its own keyed by its hash, would fix it. That is SPEC work for before
DEV-04, not now (open question 4).

---

## 4. Old projects open and sound the same

| Saved by | Holds | Opens as | Proof |
|---|---|---|---|
| main, Sampler | `state` with 24 values, `sample:n` rows, no `zones` | the fresh table: every filled slot over every key and velocity, root 60, the rest at defaults; parameters 25-51 at their defaults | read in the code: `Sampler(SlotBacked)` publishes a fresh table (`sampler.cpp:70-79`); a missing `zones` row means no `loadState` call, so that table stays; the host gives a missing parameter its default (DF-E57, as the session's log states; I did not trace the host's line); `samplerSavedBefore` holds 26 probes within 1e-6 |
| main, OneShot | 41 parameter values, `sample:1` | the same 41 values, the rest at defaults | `legacyState` (`test_oneshot.cpp:790`), bit-identical render (log) |
| tonight's chains, if they land as they are | `zones` with width fades; `slices` inside `sample:1` | must be read for ever | why 3.4 reshapes them **before** landing |

Rules for every later field: add to `SampleZone` with the old sound as its default, to the CBOR writer
and reader, to `valid`, and to the voice setup. Never renumber a parameter id. A Sampler test pins the
sound of each saved form, as `samplerSavedBefore` does.

If choice E is taken after `zones` has landed, the reader must accept both the single table and the
per-layer rows. Taking it before landing avoids that.

---

## 5. Operations and Undo

Every edit below is one journal batch and **one Undo step**, through the existing `device.loadState`
op (for `zones`/`zone:n`/`slices`) and `device.setParam` (OneShot's zone). No new op type is needed. Per
ADR-0269 d10, each op states what it reads and what it changes; the right-hand column says it.

| Operation | Writes | Reads | Undo |
|---|---|---|---|
| Set a layer's sound (root, tune, gain, pan, start, end, loops) | that layer's zone | that layer's zone | the old zone |
| Set a layer's key, velocity or select range or fade | that layer's key map | the same | the old map |
| Add a layer (a sample dropped on an empty slot) | `sample:n` and a fresh zone `n` | the slot's two rows | both rows as they were, the empty sample explicit (the existing "opener" of `ENGINE-SAMPLE-SLOTS.md`) |
| Delete a layer | `sample:n` empty, zone `n` fresh | the same | both back |
| Move or swap layers (if Live's zone list allows reordering: open question 2) | both slots' rows | the same | both back |
| Distribute ranges across selected layers (parity review row "Evenly distribute") | the selected key maps | the same | the old maps |
| OneShot: Start, End, Loop and the rest | parameters, as today | | `device.setParam`'s inverse |
| OneShot: add, move or delete a slice marker | `slices` | `slices` | the old list |
| Convert OneShot → Sampler (Live has it) | a new Sampler device: `sample:1`, zone 1 made from OneShot's parameters | OneShot's parameters and `sample:1` | the device removed |
| Convert Sampler → OneShot (parity review row "Convert a Sampler preset") | a new OneShot from layer 1 | layer 1's rows | the device removed |
| Slice to Drum Rack (DEV-04, later) | a rack, one chain per slice with its Receive note, a OneShot per chain with Start/End set to its slice | the OneShot's parameters, `sample:1`, `slices` | the rack removed |

Two functions make the conversions exact: `zoneFromOneShot(parameters)` and the existing reverse,
`applyZone` (`sampler.cpp:258-270`, which already turns a zone into OneShot's Start, End, Length, Loop,
Loop length, Fade and Detune). A conversion test renders before and after.

**A drag in a zone editor** (my proposal, by ADR-0269 d8's pattern for a plug-in window): while the
mouse is down the editor publishes the zone to the running device directly, with no journal entry.
On release, one `device.loadState` records the whole gesture as one step. Undo pressed during a drag
first ends the gesture. The editor's look is for its sheet (ADR-0243); this is only the behaviour.

**The first edit's Undo** must silence what it added in the running device. Fixed in the host (3.4,
item 4), not in each op.

---

## 6. Audio-thread rules

Read in the code, and to keep:

- Zone tables cross to the audio thread only through `SnapshotPublisher`: one acquire-load, one
  release-store, no lock, no free, no allocation on the audio side (`engine/publisher.hpp`, its header
  comment). Old tables are freed by `pumpMainThread` on the message thread.
- Everything a block uses is sized in `prepare`: the event list, `chosen_`, `scratch_`
  (`sampler.cpp:394-401`). Per block, values sit on the stack (`Values`, 128 doubles).
- Parameters go to the voices by index, no string lookup (`playLayer`, `sampler.cpp:520-531`).
- A new table is applied to the voice engines on the audio thread with atomic stores
  (`applyZone` → `setRealAt`); notes already sounding keep the region they latched at note-on.

New rules (my proposal):

- `static_assert(std::is_trivially_copyable_v<SampleZone>)`. Today's `Zone` carries a
  `std::vector<float>` (`sampler.hpp:29`); it is empty in slot mode, but one copy on the audio thread
  would allocate. The shared type must make that impossible.
- The layer index in `chosen_` is `std::int8_t` with −1 for none (`sampler.hpp:130-131`). That caps
  the layers at 127. If choice C raises the cap, widen it first.
- The sample (`sample:n`) and the zone travel by different publishers: the host's sample slots and the
  Sampler's own table. My inference: for one block a note can meet a new sample with the old zone, or
  the reverse, when a layer is added or replaced. A test should look for it (7, test 6). If it is heard,
  the zone table can carry each slot's sample generation and a layer plays only when the two agree.
- The gain law `std::pow(10, gainDb/20)` runs once a block per sounding layer
  (`sampler.cpp:638`). That is allowed (no allocation); cache it on the zone if a profile shows it.

---

## 7. Tests

Each is the smallest that proves its point. "Exists" means read in the code on the named branch.

1. **Old Sampler sound**: `samplerSavedBefore` (exists, sampler chain). Keep it through every reshape of
   3.4; it is the guard.
2. **Old OneShot sound**: `legacyState` (exists, oneshot chain).
3. **The zone's stream**: write, read, write again gives the same bytes; a fresh layer is not written; a
   field from a newer build survives a save (new, 3.4 item 3); each refusal leaves the old table
   (exists in part, `slotZoneState`, `test_sampler.cpp:267`).
4. **Fade positions**: DEV-02's vectors. Keys 1..5 across a fade give 0, .5, .70711, .86603, 1 under
   the power law and 0, .25, .5, .75, 1 under the gain law (PLAN DEV-02, "unresolved test"). Run the
   same vectors through the Sampler's key map and a rack chain's zone: one function, the same numbers.
5. **First edit, then Undo, without reopening**: the running Sampler is silent again where it was
   before the edit (new; today `samplerZones` proves it only through reopening, per the log).
6. **Sample and zone together**: add a layer while a note-on lands in every block for 200 blocks; no
   block plays the new sample with the old zone's range (new).
7. **No allocation**: swap zone tables every block while 32 layers play, under the allocation guard
   that `adi_builtin_realtime` uses (new case in that suite).
8. **Slices stored apart**: moving one marker ten times adds ten small blobs and no audio blob; the
   slice plays the same after reopening (new, after choice B).
9. **Conversions**: OneShot → Sampler → OneShot renders the same within 1e-6 for a looped Classic-mode
   sample (new).
10. **Live parity**: the parity review's tests for SC-483's Zone tab rows, one per row, as the Sampler
    seat already works them.

---

## 8. Build order

0. **Unify OneShot's engine** (choice D). One `Envelope` with Sampler's richer shape (initial, peak,
   end), where OneShot's ADSR is the case initial 0, peak 1, end 0; one Spread. Both chains' "old
   sound" tests must pass on the result. Nothing else can land cleanly before this.
1. **The zone type.** Move `Sampler::Zone`'s sound fields into `SampleZone`, its ranges into `KeyMap`
   with integer position fades; `constantPower` becomes Sampler parameter 52; unknown fields kept; the
   host's fresh-value-on-absence fix; per-layer rows if choice E. A pure refactor, proved by test 1.
2. **The Sampler**, first among the instruments, because its zones are already data and its parity list
   (SC-483) is mostly zone work: the editor's operations of section 5, Distribute, Auto select, then
   the readable projection if choice A.
3. **OneShot's slices** to their own role (choice B), before the OneShot chain lands. OneShot is P1 and
   its zone stays its parameters, so this is all OneShot needs from the zone work.
4. **The conversions** OneShot ↔ Sampler, on `zoneFromOneShot` and `applyZone`.
5. **The Drum Rack** (DEV-04), after the racks (DEV-01 to DEV-03; ADR-0258 d15 moves it to the racks'
   step): pads are chains with a OneShot each; Receive, Play and choke in `device_chains`; then Slice to
   Drum Rack, after the sample state stores audio once (open question 4).

---

## For the director

**A. Can an agent or a person read a Sampler's layers in the project's text view?**
Today they are a sealed block there. (a) Show ADI's own built-in settings as readable fields;
(b) leave them sealed. Recommendation: (a). It fits your sentence about a project readable by people
and machines. Cost: a small addition to the text view, about a day, after step 1.

**B. Where OneShot keeps the slice markers you place by hand.**
(a) In a small list of their own; (b) inside the stored copy of the sample, as built tonight.
Recommendation: (a). With (b), every marker you move stores the whole sample again; a long loop could
grow the song by hundreds of megabytes in one sitting. Cost: about a day of rework, before it lands.

**C. The Sampler's 32 layers.** Live has no such small limit; a sampled piano with several velocities
needs well over 100. (a) Keep 32 until the zone editor exists, then raise it; (b) raise it now.
Recommendation: (a). Raising it touches the declarations, the saved roles, memory (every layer is
held whole in memory) and one counter that stops at 127. Cost of waiting: big multisample instruments
cannot be built yet.

**D. Which of tonight's two sessions is redone.** Both changed OneShot's sound engine, and they clash.
(a) Land OneShot first, then redo the Sampler's envelopes and Spread on top of it; (b) the reverse.
Recommendation: (a). OneShot is the higher priority (P1), and the Sampler's 26 measured sound values
make the redo checkable. Cost: the Sampler's two envelope and Spread commits redone, about a day.

**E. Two people editing two layers of one Sampler at the same time.**
(a) One stored row per layer, so both edits survive; (b) one row for the whole table, as built, so
the second edit collides with the first. Recommendation: (a), taken before the Sampler lands, when it
costs about a day; after landing, ADI must read both forms for ever.

## Open questions

1. **Live readings** (one sitting with Live 12): the zone fades' law and its default; whether a
   zone's fade starts at full silence at its outer edge; whether replacing a sample in a Sampler zone
   keeps its root key and loop points; whether Sampler's per-zone Start and End can be automated (the
   session says not; I could not check it).
2. Whether Live's Sampler zone list can be reordered by hand. It decides whether "move layer" is needed,
   and Round Robin's order follows the list.
3. Whether a OneShot with slices converted to a Sampler should make one layer per slice (Live's own
   behaviour to read), or one layer with the whole sample.
4. When the built-in sample state should store the audio once, apart from the slot number and device
   (a version 2 of the format in SPEC.md). The Drum Rack's Slice to Drum Rack needs it; nothing earlier
   does, except choice B if (b) is chosen.
5. Whether the one-block mismatch between a new sample and its zone (section 6) is ever heard. Only
   test 6 can tell; I could not run it.
6. Nothing here was built or run tonight. Every "passed" above is the sessions' own log, not my result.
