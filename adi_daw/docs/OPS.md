# The op vocabulary — step 3

**Status:** framework complete and **implemented** — machinery in
`src/adi/ops.{hpp,cpp}`, catalogue in `src/adi/ops_catalog.cpp`, undo in
`src/adi/history.{hpp,cpp}`. The tables also record intended vocabulary that
has no native handler yet; a catalogue row is not an implementation claim.
`adi_tool ops` is the current registered vocabulary.

The implemented ops have handlers and inverses, covering most of the
P0 editing surface. `adi_tool ops` lists them. Roughly half are generated from a
table rather than hand-written: most of P0 is "set one column, the inverse is the
old value", and 24 textually identical handlers is 24 chances to get a `WHERE`
clause wrong. Generated, that failure mode does not exist and the 25th is one
line.

`adi_catalog_tests` exercises native handlers by applying and undoing them,
then checking that the state came back. The round-trip corpus
(`adi_replay_tests`, ADR-0021 §7.4) and the feature suites check captured input
and replay without ambient reads. A planned row's presence in this document
proves neither handler coverage nor measured Live parity.

The contracts in §1–§8 are the part that is expensive to change.

Every durable project-material edit is an **op**: a typed, scoped, attributed,
invertible command appended to the `ops` table in the same transaction that
performs it (SPEC §8.1, ADR-0003). History naming/navigation and UI/session
metadata use their stated metadata APIs; they do not invent undo operations.
This document defines the editing contract and the intended vocabulary.

Optional history retention (ADR-0213, SPEC §8.3) has a separate savepoint inside
`OpJournal::commit`. A recoverable checkpoint/pruning failure returns a successful
edit with `CommitResult::retentionWarning`; the edit's rows, journal clocks,
caller hook and applied-batch delivery still complete. A final caller hook may
reject the entire transaction as before. Protected history above its budget also
reports through the warning; callers can surface that deferral without treating
the edit as failed. Compaction does not append an undo operation.

---

## 1. What we took, and from where

Read before writing: MAGDA's `magda::remote::OperationRegistry`
(`reference/magda-core/magda/daw/api/remote_api.hpp`) and Zrythm's action model
(`reference/zrythm/src/actions/`, `src/gui/backend/legacy_actions/`).

**From MAGDA — the registry shape.** Three things, all of which their code
argues for better than a summary can:

- **Exactly one scope per operation, not a set.** Their reasoning, which is
  correct: every operation belongs to exactly one thing a user would decide
  about, and a set "would invite combinations nobody can reason about from a
  settings checkbox."
- **The handler lives on the descriptor**, not in a table keyed by name, "so a
  transport cannot reach a different implementation than the one declared."
- **Scope defaults to the safe value, paired with a registry-wide assertion that
  every write declares something else** — so a new write op that forgets its
  scope is caught at startup, "rather than by a client discovering it can edit."

**From Zrythm — the taxonomy, and one thing we had missed entirely.** Their
`UndoableAction` declares, per action, not just how to undo but *what it
disturbs*: `needs_pause()`, `needs_transport_total_bar_update()`,
`affects_audio_region_internal_positions()`. Their new `UndoStack` takes a
`CallbackWithPausedEngineRequester`.

Not every mutation can be applied to a running engine by swapping a snapshot.
Our op descriptor therefore declares its engine impact (§4).

**From neither: persistence.** Worth stating plainly, because it was described
to us the other way round. **Zrythm's undo is not persistent either** — the new
stack is a Qt `QUndoStack`, the legacy one an in-memory `UndoStack`. MAGDA's
terminates in JUCE's in-memory `UndoManager`. Both die with the process. Zrythm
gives us *how to carve edits into actions*, not how to persist them.

---

## 2. Op identity and naming

`domain.verb`, lowercase, dot-separated, stable forever once shipped.

A name is an API. Renaming one is a format break, because it appears in every
`ops.op_type` row of every project ever saved. Get it right or accept it.

## 3. The descriptor

```cpp
struct OpDescriptor {
    std::string_view  name;              // "clip.move"
    std::string_view  summary;
    Scope             scope;             // exactly one — §5
    EngineImpact      engineImpact;      // — §4
    Schema            payloadSchema;     // CBOR-shaped, closed
    OpHandler         apply;             // never null for a write
    InverseBuilder    buildInverse;      // never null for a write
    bool              coalescable;       // §6.4
    bool              ephemeral;         // §10
};
```

**Registry invariants, asserted at startup — the process refuses to start if any
fails:**

1. Every op with `scope != Read` has a non-null `apply` **and** `buildInverse`.
2. Every op has a closed payload schema: unknown fields rejected, not ignored.
   **An empty schema is legal and meaningful** — `transport.play` takes no
   parameters, and an empty closed schema says "takes nothing, and any field is
   an error". An earlier draft of this invariant rejected an empty schema on a
   write op, on the theory that it meant someone had forgotten to declare one;
   it cannot tell the two cases apart, and a forgotten schema fails loudly on
   first use regardless, because every field is then rejected as unknown.
   **This applies to a payload arriving from a caller, and is not in conflict
   with §8 rule 3, which preserves unknown fields read back from the log.** They
   are opposite directions of travel and the distinction is load-bearing:

   - A **caller** (UI, script, agent) is asking us to *do* something. An unknown
     field is a typo or a version mismatch, and accepting it silently means the
     caller believes it set something it did not. **Reject.**
   - Reading an op **already in the log**, an unknown field belongs to a newer
     build. Dropping it would corrupt a log we are only carrying. **Preserve.**

   Conflating the two is how a format quietly loses data, so the implementation
   has two separately-named functions rather than one with a flag.
3. No two ops share a name.
4. Every name matches `^[a-z][a-zA-Z0-9]*\.[a-z][a-zA-Z0-9]*$`.
5. **No payload schema contains a field whose value may be resolved from ambient
   state** (§7). Enforced by schema review, not by the compiler — see §7.4.

## 4. Engine impact

```cpp
enum class EngineImpact {
    None,          // no audio-domain effect (renaming a track)
    Snapshot,      // applied live by publishing a new snapshot — the common case
    GraphRebuild,  // topology changed; graph prepared off-thread, then swapped
    RequiresPause, // cannot be done live: engine stops, applies, restarts
};
```

`RequiresPause` must stay a small, explicitly justified set — every member is a
click or stall the user hears. In the catalogue it currently has **exactly one
member**, `project.setSampleRate`, and the validator prints the list on every run
so growth is visible rather than gradual. The other two cases that need a stopped
engine — changing audio device, closing the project — are application actions
that mutate no project state, so they are not ops at all.

## 5. Scopes

| Scope | Covers |
|---|---|
| `read` | Observation only. Never writes, never appends to the op log. |
| `edit` | Mutates project content: tracks, clips, notes, automation, devices. |
| `transport` | Play, stop, record, locate, loop. |
| `hardware` | Controller maps, audio/MIDI device binding, input routing. |

Agent capability tiers (AI-AGENT.md §2) are now *defined* as scope sets:

| Tier | Scopes |
|---|---|
| Observe | `read` |
| Propose | `read`, plus may build an op batch it may not commit |
| Apply | `read`, `edit`, `transport` |

`hardware` is never granted to an agent. Repointing someone's audio device or
rewriting their controller map is not an editing action.

## 6. Inverses

### 6.1 The rule

An op's inverse is computed **before** the forward op is applied, inside the same
transaction, from the state about to be overwritten. If `buildInverse` cannot
produce a correct inverse, the op does not commit.

### 6.2 Three shapes, in order of preference

1. **Symmetric** (`sym`) — same op with the prior arguments. A `track.rename`
   inverse carries the track ID and its previous name. Most ops should be built
   to land here.
2. **Paired** (`pair`) — a dedicated opposite. `track.create` ↔ `track.delete`.
3. **State capture** (`cap`) — a CBOR blob of everything the forward op
   destroyed. Required for anything lossy.

### 6.3 What state capture costs, and why it is bounded

**Media is never captured.** Deleting a track unlinks its media references; it does
not delete audio. The inverse of "delete a 40-clip audio track" is the track row,
its clips and its device state — a few hundred KB — not gigabytes. The
content-addressed media pool (ADR-0005) is what makes this true.

`track.delete {id}` captures all columns and SQLite storage types of the deleted
track subtree and its transitive foreign-key children: clips and streams, lanes,
mixer/summing rows, nested device chains, parameters, state hashes and panels.
It also removes internal routing edges, automation owned by a deleted
track/clip/device/edge, and their controller bindings. External hardware port ids
remain hardware ids even when numerically equal to a deleted object. Surviving
rows changed by `ON DELETE SET NULL` (for example aliases or VCA membership) are
captured as before/after images. Media pool, shared state blobs and plug-in refs
stay in place; the inverse carries references, not their bytes. Weak remark
anchors remain, and can be shown as orphaned remarks.

The paired inverse is `track.create` with the legacy descriptive fields plus an
optional `contents` object (version 1, root id, ordered typed row images). Ordinary
create and old captured inverses without `contents` remain supported. The full
restore validates expected current rows and identities before writing, refuses
collisions or changed surviving rows, restores under the journal transaction,
and verifies the causal image and foreign keys. Composite keys and future keyed
foreign-key children are included. Affected tables with triggers, generated
columns, no declared primary key, or an affected `SET DEFAULT` reference refuse
atomically until their effects have an explicit safe capture path; they are not
silently dropped. Unknown extension/session rows without ownership foreign keys
remain untouched. All capture and restoration runs on the owner thread.

Where an inverse would still exceed a threshold (proposed: 4 MB), the op is
marked `lossy_undo` and the user is told **before** it commits. Silently dropping
undo is not acceptable; neither is a 2 GB op log.

For a new rack `device.remove` or `chain.delete`, the journal accepts
an encoded inverse of up to 4 MiB. A larger inverse returns `lossy_undo`
and rolls back the entire transaction, including any earlier operations.
Existing history replays at its recorded size. Shared state blobs remain
in the pool. Only the captured references count toward the limit.

### 6.4 Gestures: preview, then one committed action

ADR-0216 supersedes the proposed 300 ms journal merge. `GestureSession`
(`adi::gesture::Session`) owns one begin/update/commit/cancel lifetime, one
actor and one frozen label. Updates carry absolute input and derive requests
from the captured origin and the current committed base; a preview never becomes
the next update's origin. A foreign commit triggers reapplication on its new
base, or a named suspension if the captured target no longer matches.

Continuous scalars publish live values without journal writes. Structural
preview runs the real handlers in a scratch transaction, captures owned model
and presentation data, then rolls back before preparing or publishing it.
Unsupported topology or mixed preview composition refuses explicitly. Preview
and cancellation never append ops or leave state blobs in the project.

Commit executes one `OpJournal` transaction, capturing inverses from the
committed state being replaced. A semantic no-op creates no transaction.
Cancel clears only this owner's preview and preserves newer committed edits;
a refused restoration remains owned for retry. SQL durability and later runtime
presentation are separate outcomes: a runtime failure cannot resubmit an
already durable edit. Open gestures, undrained callback reservations and capture
faults fence Undo, Redo, revert and branch/source replacement.

`ParamOps` and native controls use this same lifetime; surface and control
clients must adopt it when they bind gestures. A quiet interval may detect the end of input without a release; it
never merges committed transactions or implements Undo-and-recommit. The
`coalescable` descriptor remains a symmetric-inverse capability, not a timer or
permission to discard arbitrary captured state. A gesture writes automation
only through the separately armed AU-03 recording path.

[ENGINE-GESTURES.md](ENGINE-GESTURES.md) documents the built coordinator,
submission capability, runtime ownership, explicit retry and current adapter
limits. Live interaction-label parity remains NOT RUN until the measurement
seat records it.

---

## 7. Determinism: ops never read ambient state

**This is the contract the whole catalogue depends on, and it generalises beyond
selection.**

### 7.1 Selection is session state, and ops know nothing about it

Selection lives in Layer 3 (`session_state`), written on a debounce and on clean
close, so the workspace restores exactly. It **never** enters the op log as
input.

Two failure modes this avoids, both real:

- **If selection were op state**, every mouse click would be a transaction. The
  undo tree fills with navigation, and undoing an accidental delete takes five
  keystrokes.
- **If ops could target "whatever is selected"**, the system loses determinism. An
  agent or script firing `clip.delete` while the user clicks a different track a
  millisecond before commit destroys the wrong data. That is not a race we can
  test our way out of; it has to be impossible by construction.

The UI is the translator. On Delete, it reads the ephemeral selection, resolves
it to entity IDs, and embeds those absolute IDs in the payload:
`clip.delete { ids: [92, 93] }`. The op has no concept of selection.

### 7.2 The rule is broader than selection

Selection is one instance of a general hazard. **No op payload may contain a
value that the handler resolves from ambient state.** Also banned as implicit
inputs:

| Ambient thing | Must be passed as |
|---|---|
| Current selection | explicit `ids` |
| Playhead position | explicit `pos_ticks` |
| Current grid / snap | explicit `grid_ticks` |
| "The current track" | explicit `track_id` |
| Loop / cycle region | explicit `start`, `end` |
| Current tool or mode | explicit parameters |
| Default new-clip length | explicit `length_ticks` |

`note.quantize { clip_id, grid: "current" }` has exactly the same bug as
targeting the selection, and would be exactly as hard to reproduce.

The test: **an op replayed from the log a year later, on a machine with a
different UI state, must do precisely what it did the first time.** If it
wouldn't, it is reading ambient state.

### 7.3 IDs are allocated by the caller, not the handler

A consequence that is easy to miss and expensive to retrofit.

`clip.create` takes the new clip's ID **in its payload**. It does not allocate one
and return it. Reason: undo a `clip.create`, then redo it, and the clip must come
back with the *same* ID — otherwise every later op in the redo chain that
references it is now pointing at nothing. The same applies to tracks, lanes,
devices, chains, automation lanes, markers and note IDs.

Handlers therefore reject an ID that already exists rather than reassigning. The
allocator lives with the caller (UI, script, agent), which draws from a
project-scoped counter in `adi_meta`.

This is what makes the op log **replayable**, not merely undoable — and
replayability is what step 4's round-trip corpus will actually test.

### 7.4 How this is enforced

Invariant 5 in §3 cannot be checked by a compiler. It is enforced by:

- **Code review of every new op schema**, against the table in §7.2.
- **A replay test in the step-4 corpus**: apply a log to an empty project twice,
  under deliberately different UI state, and assert the resulting projects are
  byte-identical after canonical text projection (ADR-0007). An op reading
  ambient state fails this.

### 7.5 Selection and undo — the one place they touch

Undoing a delete should restore what was selected, or the user has to find their
clips again. That is a genuine requirement, and it is *not* a reason to weaken
§7.1.

Resolution: the **first op of each transaction** may carry an advisory
`sel_before` CBOR blob in `ops.tags`, recording what was selected when the
transaction began. It is:

- never an input to `apply` — handlers cannot read it;
- purely a UI hint on undo;
- droppable by compaction, and safely ignorable by any reader.

Selection influences the *view* after an undo. It never influences *what* an op
does. Keeping it out of the payload and in advisory metadata is what lets both
statements be true.

---

## 8. Encoding

CBOR (RFC 8949), deterministic encoding per §4.2, via `nlohmann/json` (ADR-0016).

One concrete advantage over MAGDA's JSON transport: **CBOR has real integer
types.** Their code carries a `jsonInteger()` helper to prove a value integral
and in range before casting, because JSON has one numeric type. Our tick
positions are `i64` at 5,765,760 PPQ and exceed a double's 2^53 exact range — a
silent truncation in JSON, a non-issue in CBOR.

1. **Deterministic** encoding: shortest-form integers, sorted map keys, no
   indefinite-length items. Identical input must encode byte-identically,
   because payloads reach content hashes and the text projection.

   Deterministic, *not* RFC 8949 §4.2 canonical — the two differ and only the
   weaker one is needed or provided. §4.2 orders keys by encoded bytes, which is
   length-first (`"z"` before `"aa"`); nlohmann orders them lexicographically.
   Byte-level interoperability with a foreign canonical encoder is not a
   requirement, and claiming it while not having it would be worse than not
   having it. See ADR-0025.
2. Map keys are **short strings** (`"id"`, `"t"`, `"pos"`), not integers.
   Integer keys were specified here originally and are not implementable with
   `nlohmann::json`, whose object keys are always strings in both directions; a
   one-character CBOR string key costs one byte more than an integer key, which
   is the whole price. Key names are as permanent as op names and are **never
   reused** for a different meaning. See ADR-0025.
3. Unknown keys are **preserved** on read and re-emitted on write (ADR-0008,
   ADR-0012). An older build must not strip a newer build's fields from an op it
   is merely carrying.
4. No floats where an integer will do. Tick positions are integers. Gain is `f64`
   because it genuinely is.

---

## 9. The catalogue

`S` scope: `e` edit · `t` transport · `h` hardware
`E` engine: `N` none · `S` snapshot · `G` graph rebuild · `P` requires pause
`Inv` inverse: `sym` symmetric · `pair` paired · `cap` state capture · `—` not undoable (§10)
`P` priority per FEATURES.md.

### 9.1 Project and time

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `project.setName` | e | N | sym | P0 |
| `project.setScaleMode` | e | S | sym | P1 |
| `project.setTimeRulerFormat` | e | S | sym | P1 |
| `project.setTempo` | e | S | sym | P0 |
| `project.insertTempoEvent` | e | S | pair `removeTempoEvent` | P0 |
| `project.removeTempoEvent` | e | S | cap | P0 |
| `project.setTempoCurve` | e | S | sym | P2 |
| `project.insertTimeSignature` | e | S | pair `removeTimeSignature` | P0 |
| `project.removeTimeSignature` | e | S | cap | P0 |
| `project.insertKeyEvent` | e | S | pair `removeKeyEvent` | P2 |
| `project.removeKeyEvent` | e | S | cap | P2 |
| `project.setKeyScale` | e | S | sym | P2 |
| `tuning.create` | e | S | pair `tuning.delete` | P2 |
| `tuning.delete` | e | S | cap | P2 |
| `tuning.replace` | e | S | sym | P2 |
| `project.setSampleRate` | e | **P** | sym | P0 |
| `project.setTimecodeOrigin` | e | N | sym | P3 |
| `project.setFrameRate` | e | N | sym | P3 |

`project.setTimeRulerFormat {format}` (SC-361, staged 1.38) accepts the six
display formats numbered 0 to 5. `project.setScaleMode {enabled,root,scale}`
(SC-362, staged 1.39) stores the switch, root pitch class and scale id.

`project.insertTempoEvent` accepts `{pos,bpm,curve?,id?,tension?}`. The
optional literal `id` and `tension` preserve an existing canonical tempo event
through HI-01's remove/insert preview and commit (ADR-0216). Omitted fields
retain the historical allocation/default behavior. `project.removeTempoEvent`
captures `pos`, `bpm`, `curve`, `id` and `tension` in its insert inverse. Both
operations reproject the tick lengths of non-looping Warp-off audio clips at
their existing musical starts to preserve their audible duration. The
inverse records the prior and projected lengths of changed clips for Undo
and Redo. Older entries without those lengths replay only the tempo event.
The existing-row gesture producer requires an exactly round-trippable
canonical typed row and preserves every tempo-event field except BPM. See
`ENGINE-GESTURES.md`.

Native key changes and ADR-0178 tuning definitions use the explicit-ID
payloads in `ENGINE-TUNING-EDITS.md`. Inserts never upsert. Replacing a tuning
validates all existing selected degrees; deleting a referenced tuning refuses.
All six handlers capture complete inverses, use the journal transaction, and
request a snapshot update without retuning notes. The text projection covers
the five existing relational scale tables. No schema/binary-layout change.

### 9.2 Tracks and lanes

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `track.create` | e | G | pair `track.delete` | P0 |
| `track.delete` | e | G | cap | P0 |
| `track.reorder` | e | S | sym | P0 |
| `group.setFreezeScope` | e | G | sym | P1 |
| `track.setFreeze` | e | G | sym | P1 |
| `track.setParent` | e | G | sym | P1 |
| `track.rename` | e | N | sym | P0 |
| `track.setColor` | e | N | sym | P1 |
| `track.setRole` | e | G | sym | P1 |
| `track.setMute` | e | S | sym | P0 |
| `track.setSolo` | e | S | sym | P0 |
| `track.setSoloDefeat` | e | S | sym | P2 |
| `track.setArm` | e | G | sym | P0 |
| `track.setMonitorMode` | e | G | sym | P0 |
| `track.setRecordQuantize` | e | S | pair `track.restoreRecording` | P1 |
| `track.setPlayQuantize` | e | S | pair `track.restoreRecording` | P1 |
| `track.setKeepMonitoringLatency` | e | S | pair `track.restoreRecording` | P1 |
| `track.restoreRecording` | e | S | cap | P1 |
| `track.setInput` | e | G | sym | P0 |
| `track.setTimeBase` | e | S | sym | P0 |
| `track.setKind` | e | G | sym | P1 |
| `track.setAutomationMode` | e | N | sym | P2 |
| `track.setLocked` | e | N | sym | P1 |
| `lane.create` | e | S | pair `lane.restore` | P1 |
| `lane.delete` | e | S | pair `lane.restore` | P1 |
| `lane.reorder` | e | S | pair `lane.restore` | P1 |
| `lane.rename` | e | N | pair `lane.restore` | P1 |
| `lane.setMute` | e | S | pair `lane.restore` | P1 |
| `lane.restore` | e | S | cap | P1 |
| `lane.setCompTarget` | e | S | sym | P1 |

CT-01 journal slice: `createTakeLane(store,id,track,name="Lane")` prepares
`lane.create {id,track,row}` with a complete typed native row. Creation inserts
at the top (`ord=0`) and renumbers this track's existing take lanes in their
prior `(ord,id)` order. The helper resolves SQL defaults once into the recorded
row; replay does not reevaluate them. Identities are explicit, positive and must
be free. Supported owners are audio, MIDI and instrument tracks; the created
kind is `take`, with mute and legacy comp-target flags initially zero.

`lane.delete {id}` explicitly deletes its clips and every captured child stream
before deleting the lane, then compacts the remaining take-lane order. It never
uses `ON DELETE SET NULL` to promote material to main. Source media rows and
paths remain pooled. Inverse `lane.restore {changes}` preserves complete typed
rows, extension columns/BLOBs, aliases and the exact previous order; unknown
cascade/SET NULL effects refuse the whole journal transaction.

`lane.reorder {track,lanes:[ids...]}` names every take lane of that track exactly
once, in the desired order. `lane.rename {id,name}` and `lane.setMute {id,on}`
change stored metadata; mute does not implement audition. These operations also
use captured `lane.restore` inverses. Missing/foreign/duplicate IDs, unsupported
lane kinds and unchanged requests refuse without a history entry. The legacy
`lane.setCompTarget` row remains designed, **not registered**: its meaning needs
resolution under the main-lane-copies model. See `ENGINE-TAKE-LANE-OPS.md` for the
implemented boundary and remaining CT-01 work.

N31 per-track policy (schema 1.14): track.setRecordQuantize {id,on,grid?},
track.setPlayQuantize {id,on,grid?,forgivenessMs?}, and
track.setKeepMonitoringLatency {id,on}. Grid is 1/4, 1/8, 1/16 or 1/32;
omitted/null grid retains the selected grid while on=false selects Free.
Play-Q forgiveness is explicit 0..1000 ms, initially zero. Each inverse is
track.restoreRecording {id,row?,triplets?}: a complete typed prior optional row, including
unknown fields/BLOBs; omitted/null row restores absence. No coalescing discards
those captures. SC-562: track.setRecordQuantize also takes `triplets?`, which
follows grid: absent or "none" with a grid stores the straight grid and removes
the triplet row; "only" or "with" (grid 1/8 or 1/16 only) stores the base grid
plus a 1/8T, 1/8+1/8T, 1/16T or 1/16+1/16T row; triplets without grid refuses,
and omitted grid keeps both. The inverse's `triplets` is the captured row, null
for absence, or omitted (a pre-1.32 inverse) to leave the row alone. A row
whose base differs from record_grid is ignored. `triplets` "only" or "with"
requires staged minor 1.32. Snapshot TrackNode.recording exposes every field. A caller's
new-track batch appends trackRecordingDefaults(id, record.quantize choice,
keepMonitoringLatency) with values already read from settings; replay never
reads app preferences. A triplet choice ("1/8T", "1/8+1/8T", "1/16T",
"1/16+1/16T") appends its straight grid plus `triplets`; while 1.32 is staged
recordQuantizeDefaultFor gives a song without the table the straight grid. The recording writer and live Play-Q scheduling are
separate work, not claimed implemented by these policy ops.

`track.setKind {id, kind}` turns an empty audio track into a MIDI track, or an
empty MIDI or instrument track into an audio track, as Live 12 does when a clip
or file of the other kind lands on it (SC-567, ADR-0283 d2). A new submission
refuses any other change, and a track that holds a clip (in any lane or Session
slot) or a device; a chain left after its last device was deleted holds nothing.
It also refuses a track whose old kind's routing is still set (its input, an audio
track's Audio From route, a MIDI track's MIDI To route), which the caller clears in
the same batch first, so no store holds a route its new kind cannot carry. Its
symmetric inverse restores the old kind exactly (`audio`, `midi` or
`instrument`), and Undo and Redo apply it without the emptiness check, since the
batch's own clips are undone first.

`track.setRole {id, role?}` assigns `kick`, `bass`, `vocal` or `reference`;
omission or explicit null clears it. It targets an audio/MIDI/instrument/group/
return track, never Main or a metadata-only track. A reference assignment refuses
when another reference exists; a single batch can clear the old role then assign
the new one. No implicit extra ids enter the payload. Its symmetric inverse
captures the nullable old role; an unknown stored future role refuses overwrite
so undo never loses it. Graph rebuild makes the N23 cue backend re-read the role.
This op requires win's native `tracks.role` format/migration. Until that lands,
it refuses atomically with a format-unavailable error; it never changes the
schema. The snapshot reads null on older schemas and preserves native role text
(including unknown future values) for display/sharing.

### 9.3 Clips

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `clip.create` | e | S | pair `clip.delete` | P0 |
| `clip.delete` | e | S | cap | P0 |
| `clip.attachAudio` | e | G | pair `clip.detachAudio` | P0 |
| `clip.detachAudio` | e | G | cap | P0 |
| `clip.move` | e | S | cap | P0 |
| `clip.resize` | e | S | cap | P0 |
| `clip.split` | e | G | pair `clip.join` | P0 |
| `clip.join` | e | G | cap | P1 |
| `clip.duplicate` | e | G | pair `clip.delete` | P0 |
| `clip.setName` | e | N | sym | P1 |
| `clip.setColor` | e | N | sym | P1 |
| `clip.setMute` | e | S | sym | P0 |
| `clip.setGain` | e | S | sym, coalescable | P0 |
| `clip.setLoop` | e | S | cap | P0 |
| `clip.setContentOffset` | e | S | sym | P1 |
| `clip.setFade` | e | S | sym | P0 |
| `clip.setFades` | e | S | cap | P0 |
| `clip.setVolumeEnvelope` | e | S | cap | P1 |
| `arranger.splice` | e | G | cap | P0 |
| `arranger.setAutoFades` | e | G | cap | P1 |
| `clip.setAlias` | e | S | sym | P2 |
| `clip.makeUnique` | e | S | cap | P2 |
| `clip.consolidate` | e | S | cap | P2 |
| `clip.setLane` | e | S | pair `lane.restore` | P1 |
| `clip.setStartMarker` | e | S | cap | P1 |
| `clip.setEndMarker` | e | S | cap | P1 |
| `clip.setTimeSignature` | e | S | cap | P1 |
| `clip.setProgram` | e | S | cap | P1 |
| `clip.setScale` | e | S | cap | P1 |
| `clip.setPitchEdits` | e | S | cap | P1 |
| `clip.splitPitchSegment` | e | S | cap | P1 |
| `clip.mergePitchSegments` | e | S | cap | P1 |

`clip.setPitchEdits` replaces one clip's complete set of authored pitch edits
in the reserved schema 1.27 table. The operation captures the previous set
for Undo. The request identifies the source hash, rate, frame count, analysis
version and configuration. Each edit includes its original source-note
bounds and its destination and controls. An empty set without authored
segmentation clears the clip's edits. Worker evaluation of an edit set
requires matching source analysis.

`clip.splitPitchSegment` and `clip.mergePitchSegments` use the same source
identity and complete edit rows, with the resolved `segmentation` required.
The split image contains at least two segments and the merge image at least one.
The producer resolves note bounds and corrections before submitting each
action as its own Undo step. The journal captures the previous clip row or
its absence. Undo restores that capture, and Redo and replay use the submitted
image. Boundary correction and previously recorded structural images continue
through `clip.setPitchEdits`.

`clip.setLane {id,lane?}` preserves the clip identity and all child rows. A
positive lane must exist, be a take lane and belong to the clip's track; omission
or null selects main (`lane_id IS NULL`). Cross-track attachment refuses. A
`clip.move` across tracks also refuses while a take lane is attached; compose
explicit detach, move and attach operations in one journal batch when intended.

N17 compatibility: when the optional clip_playback_details table is present,
Start clears its content offset and retained fade domains, End clears its
physical source limit, and a loop-window edit clears both physical loop
endpoints. A switch-only loop edit retains the dormant window. Inverses capture
the full typed details row, including future fields or row absence; undo and
redo restore it. This optional SQL seam adds no dependency on N17's schema.

`clip.move {id,to,track}` and `clip.resize {id,pos,length}` take arrangement
ticks. Linear clips store their placement in nanoseconds. An anchored resize
of unlooped audio with known source bounds preserves the native start and
cannot extend over the playable end. Other linear resizes convert both
endpoints through the tempo map. A same-track move keeps its lane. Undo
restores the exact native placement. Redo preserves the end recorded when
the resize was committed, including the effects of historical entries.

N33 Main Clip Properties: `clip.setStartMarker {id,ticks}` and
`clip.setEndMarker {id,ticks}` use source-relative musical ticks (0..2^50).
Start precedes End. Moving Start pins the old default End; placement/length
stay fixed. End bounds non-loop playback; Loop uses its own window.
`clip.setLoop {id,on,start?,length?}` edits the existing loop columns atomically;
enabling needs a nonnegative start and positive length. A broken old loop can
always be disabled without supplying a new window.
`clip.setTimeSignature {id,num?,den?}` takes both fields (1..255, power-of-two
1..128), or neither to inherit the project. `clip.setScale {id,root?,scale?,mask?}`
takes all three fields, or none to inherit: root 0..11, a nonempty scale id and
root-relative 12-bit mask including the tonic. Fields apply to this clip only.
These ops capture the full clip and optional property row for exact undo,
updating in place without cascading children; clearing retains extensions.
SC-56 gives MIDI clips `clip.setProgram {id,bank?,subBank?,program?}`,
stored in `midi_clip_programs` since schema 1.33. Each selector takes 1–128.
The edit replaces the selection, so omitting a field clears it and providing
only the id removes the row. Undo restores the previous selection. Every new
and upgraded song holds the table; in a song that lacks it, the Clip View
hides these controls and the edit is refused.
`clip.delete` also captures all native clip cascade rows and external alias
links. Legacy captured create payloads remain readable. No unknown child-table
capture is claimed. It also takes the automation lanes the clip owns
(`owner_kind` 'clip', with their streams) and the MIDI mappings that target it
(`controller_maps`, `target_kind` 'clip'), which no foreign key removes; a split,
a copy or a paste leaves both with the original clip. A Redo of a deletion
logged without them leaves them, so its Undo can still restore every row.

The clip.setFades payload is {id,in?:{ticks?,startTicks?,curve?,tension?,source?,shape?},out?:{...}}.
It is audio-only; ticks are nonnegative and no longer than the clip's musical
span, curve is 0..5, tension is finite [-1,1] or null for legacy arithmetic.
The two distances are inward from each side's clip edge. `ticks` locates the
peak, and `startTicks` locates the zero-gain handle. A positive `startTicks`
must precede its peak, and a zero or omitted value puts it at the clip edge.
An explicit `source {base, begin, end}` supplies captured source endpoints in
Warp ticks (`base=0`) or unwarped nanoseconds (`base=1`). This gives prepared
manual fades and paired overlap fades a common position while retaining each
clip's source clock. A source interval replaces the `startTicks` field.
Since schema 1.24, `shape` takes any number of ordered interior points
between fixed silence and unity endpoints. Each point has normalized
`position`, `gain`, and the `tension` of the segment leaving it. An empty
array clears the custom shape. Changing a length preserves those points.
Each selected side must set at least one known field. Both sides are one edit;
its inverse captures native fields and the typed details and shape rows or absence.

Manual fade commands prepare one batch across the selected audio clips.
Lengths can be equal, graded by the clips' times, proportional to each clip,
or fitted to the pointer or next clip. A plain drag uses equal lengths.
Shift defaults to chronological grading and accepts a different gesture policy.
The explicit menu retains every relation. Linked lengths keep independent zero
handles and shapes. Crossfade uses equal gain or equal power, aligns both
ramps to the same available overlap, and reports a touching or silent edge.
Copy carries both fades and their shapes. Paste, per-side removal, and Repeat
each use one Undo step when they change stored fades. Smooth Comp Edges uses
native fades with one Undo and keeps the clip's level curve intact. Punch adds
short native crossfades where playable audio spans the enabled recording edges.

`clip.setVolumeEnvelope {id,points}` replaces the level curve on one audio
clip. Each point has an absolute source `frame`, `db` from −150 to +12, and
`tension` from −1 to +1 for the segment leaving it. A stored slice
keeps the original segment when a split inserts a point. Frames increase
strictly, a zero-point curve plays at unity, and −150 dB represents silence.
Submit clip requests in one batch to make a single Undo step. The renderer
evaluates the curve at the source position after Warp or reverse and applies
it before the track's devices in Arrangement and Session View. Clip gain and
authored fade ramps multiply the curve independently. Trims leave its stored
points intact. Copy takes the source's visible curve from the start or scales
it to the destination's visible length when fitted. A volume-only
change marks a frozen cache stale until its source matches again or the
user unfreezes. Renders that depend on a stale cache require a fresh freeze.

Write Fades into Audio prepares a new owned WAV and swaps it into the clip
in one journal transaction. The original media and authored ramps are
available through Undo. For ordinary clips the native source geometry stays
intact. Warp, Loop and active pitch transforms require an explicitly
authorized derived render. Use copy-only for a transformed clip with an
authored level curve. The result is an owned WAV with the fades applied, and
the original clip keeps its source and level curve. The engine returns the
actual media-pool ID even when it reuses an identical WAV.

The clip.split op and its captured inverse clip.join take {id,changes}:
full typed before/after rows, never ambient ID allocation. One cut creates one
new piece; two ordered interior cuts create a middle and a right piece in the
same op. The left piece keeps id, and the one or two new clip IDs are distinct
from it and each other. All pieces keep the source track, kind and time_base.
Captured children belong only to those pieces; the source's existing material
is not rewritten. clip.join restores the captured source and removes all new
pieces, without allocating IDs or recapturing their source clocks. A prepared
two-cut split and an appended clip.setMute for its middle piece can be committed
as one expected-head transaction and one undo step (ADR-0153; N17).
`prepareSplits` prepares one or two cuts per selected clip using one project
snapshot and shared clip and child identity allocation (N55). It reports
per-clip refusals and returns the accepted captures for one expected-head
commit and one Undo.
The clip.duplicate op creates only one captured clip and its children; its inverse
is clip.delete.
Delete captures full native rows, opaque children and external alias links.
`arranger.setAutoFades` saves zero or one Arrangement playback policy at project
or track scope. Omit `track` for the project and omit `settings` to clear the row.
An absent track inherits the project. An absent project row leaves all three
switches off. The op captures the previous row for Undo. Its automatic gains
are applied in playback and every render, without changing any clip's stored
fades. A frozen audio track that uses them shows stale until it is frozen again.

The arranger.splice op applies arrangement-only captured row deltas; its inverse
swaps them. Project changes are limited to length_ticks. Before-image mismatch,
unknown/generated columns or uncaptured foreign-key effects refuse the edit.
UNIQUE map positions and automation ordinals move in safe order; restore creates
parents before children, including arranger sections and tuning bindings.
Composite key_map_degrees targets encode id as {key_map_id,degree}; existing
single-key packets keep their integer id. Every field of a composite FK is
matched together. Replay uses captured values without evaluating defaults.
Time edits include a saved-loop before/after pair when they move the brace used
by Loop or Punch. An active default brace has a null before-row, which Undo
restores as an implicit brace. A new splice keeps the legacy `on` field as stored
or uses `false` when creating the brace row. Delete Time keeps a positive brace
when its full span is removed and switches Loop off in the same transaction
outside Undo. Undo and Redo move only the brace. Delete Time preserves the old
end context, full tuning children and both global automation curve domains.
Whole-Set Copy Time captures a value without journaling. Cut/Paste/Duplicate
Time use arranger.splice with source-relative timeline data remapped to captured
native ids. Paste inserts the source tempo integral for linear objects, carries
source map/automation context into the gap and restores the destination context
at its end. Root map events may be overwritten at zero with exact typed undo.
Clipboard tuning/lane/media contracts and the captured journal head are checked.
These commands add no opcode; their recorded requests replay independently of
clipboard or window state.

Window callers use clip_commands.hpp and material_commands.hpp, rather
than assembling row images. Prepared edits carry ADR-0153's expected head,
including the empty root, and must be committed with their captured options.
See [the editing API](ENGINE-EDIT-COMMANDS.md) for units, thread ownership,
supported commands and explicit refusals.

### 9.4 Audio clips and warping

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `audioClip.setSource` | e | S | sym | P0 |
| `audioClip.setSourceWindow` | e | S | sym | P0 |
| `audioClip.setWarpEnabled` | e | S | sym | P1 |
| `audioClip.setWarpMode` | e | S | sym | P1 |
| `audioClip.setEnvelope` | e | G | sym | P1 |
| `groove.set` | e | G | sym | P2 |
| `clip.setGroove` | e | G | sym | P2 |
| `groove.setAmount` | e | G | sym | P2 |
| `audioClip.insertWarpMarker` | e | S | pair `removeWarpMarker` | P1 |
| `audioClip.moveWarpMarker` | e | S | sym, coalescable | P1 |
| `audioClip.removeWarpMarker` | e | S | cap | P1 |
| `audioClip.setWarpMarkers` | e | S | cap | P1 |
| `audioClip.setTranspose` | e | S | sym | P1 |
| `audioClip.setRam` | e | G | sym | P1 |
| `audioClip.setWarpSettings` | e | G | sym | P1 |
| `audioClip.setFormant` | e | S | sym | P2 |
| `audioClip.setReverse` | e | S | sym | P1 |
| `audioClip.setChannelMode` | e | S | sym | P2 |

**Warp controls (SC-211, schema 1.30).** `audioClip.setWarpSettings {id,settings}` patches
the named numeric fields in `clip_warp_settings`. Null restores a measured
default and an empty object removes the row. Undo restores the prior values
or removes a first edit. The controls survive switching modes and Warp off.

- Beats uses `preserve` (0 for transients, 1 for a bar, otherwise the note
  denominator), `loop_mode` (0 off, 1 forward, 2 back-and-forth) and
  `transient_envelope` (percent). The grid follows the clip's Warp markers.
- `tones_grain` and `texture_grain` are milliseconds. Tones selects the R3
  window at 50 ms. Texture takes `fluctuation` in percent and a stable `seed`.
- Complex Pro applies `formants` in percent when transposed. The stored
  `envelope` value defaults to 128. R3 has no equivalent control, so Clip
  View leaves that field out (ADR-0188 d2).

**RAM mode (SC-219).** `audioClip.setRam {id,ram}` adds or removes the
Arrangement audio clip's `clip_ram` row. Schema 1.34's migration defaults to disk playback
and carries forward the RAM setting of existing Session clips. A song older
than 1.34 has no `clip_ram`: the op is refused there and the Clip View hides
the switch. Assigning a
clip to a slot copies its RAM choice into the launch settings. For a slotted
clip, `session.setLaunchSettings` updates both rows in one undo step.
Real-time playback prepares resident pages off the audio thread. If their
total would exceed the resident audio budget, the player reports the affected
clip and streams it. Offline rendering keeps its existing paged reader.

**Grooves (MI-05, staged for 1.36).** `groove.set` takes a positive pool
`id` and a `pattern` object containing the complete `groove_pool` row.
An empty object removes the groove. Its inverse carries the previous row
and the list of assignments in `_clips`. Changing a pattern in place keeps
every assignment. `clip.setGroove` takes a clip `id` and a pool ID in
`groove`, or zero to select None. `groove.setAmount` takes the global
percentage `amount` or an empty request to restore the absent default.
These operations leave the clip's source notes and Warp markers intact.

Commit Groove groups one `note.applyDiff` on MIDI or a captured
`arranger.splice` on Warp markers with `clip.setGroove` set to None.
An unchanged performance needs only the assignment cleared. Undo restores
both the performance and the assignment. Extract Groove reads only the
playing portion of the source, beginning at its content offset. Dragging
a groove to empty time on a MIDI track makes one editable clip and its
note stream together. Re-extracting those notes creates a pool entry
that can replace another through Hot-Swap.

**Clip modulation (SC-217, staged for 1.35).** `audioClip.setEnvelope`
takes the audio clip `id`, the `lane` (`gain`, `transpose` or `sample_offset`)
and an `envelope` object. Its `linked` and `loop` switches are booleans.
`start`, `end`, `loopStart` and `length` are local ticks. Each entry of
`points` is `[tick, value, curve, pointId]` in playback order, with curve 0
for hold or 1 for linear. The empty object clears the lane. Undo restores
the previous envelope and its row identity, or removes the first edit.
The editor submits a whole drag on release. Only authored points enter
history. See SPEC §6.4 for units and clocks.

**Warp material edits (N17).** The captured clip/range/Time producers also
accept attached Warp audio. They preserve AWRP/source windows and capture
source musical fade domains in clip_warp_fade_domains (schema 1.13), so Split
retains the original curve on both pieces with no new internal edge fade.
clip.setFades uses that domain for an authored Warp handle pair and the existing
nanosecond domain for an unwarped source. A selected side at the clip edge
returns to its legacy edge-based envelope. The inverse captures both complete
typed domain rows or their absence.

**Captured Warp import (N17).** `clip_edit::prepareImportAudio` with
`ImportOptions::warp` analyzes the source off the callback, then captures
`audio_clips.warp_markers` (AWRP), source trim, mode and musical clip length
inside the existing `clip.duplicate` row image. `commitMaterial` groups that
image with its optional `media.import`/`media.relink` as one undo step. Undo,
redo and replay restore the literal marker bytes; they do not rerun detection.
The options and six modes are described in ENGINE-WARP.md. This producer
does not imply that the individual catalogue Warp setters above are applied.
Bounce explicitly sets Warp off before preparing its import.

**Existing clean clip's Warp button (N17).** Call
`clip_edit::prepareSetWarp(store, clipId, WarpOptions, referenceRate)` off the
callback, retaining the document generation, then `commitPrepared`.
The producer captures an `arranger.splice` full-row edit of the existing clip,
its audio source and playback/fade metadata; no file analysis runs in apply,
undo or redo. Enable captures trim/map/mode and musical duration; disable
captures the actual physical source duration/pins. Cancellation, changed head
or changed source bytes rejects commit. This clean-import API refuses edited
source offsets, loops, aliases, End markers, reverse/pitch, trimmed extents
and unknown future marker rewrites (ENGINE-WARP.md). Individual catalogue
Warp setters remain separate from this captured producer.

### 9.5 Notes and expression

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `note.insert` | e | S | pair `note.delete` | P0 |
| `capture.createMidi` | e | G | pair `clip.delete` | P1 |
| `note.delete` | e | S | cap | P0 |
| `note.move` | e | S | cap | P0 |
| `note.resize` | e | S | cap | P0 |
| `note.setVelocity` | e | S | sym, coalescable | P0 |
| `note.applyDiff` | e | S | cap | P0 |
| `note.setReleaseVelocity` | e | S | sym, coalescable | P2 |
| `note.setChannel` | e | S | sym | P1 |
| `note.setProbability` | e | S | sym, coalescable | P2 |
| `note.setTuning` | e | S | sym, coalescable | P2 |
| `note.setMute` | e | S | sym | P1 |
| `note.quantize` | e | S | cap | P0 |
| `note.transpose` | e | S | sym | P0 |
| `note.restoreNotes` | e | S | cap | P0 |
| `note.applyGroove` | e | S | cap | P2 |
| `note.legato` | e | S | cap | P2 |
| `noteExpression.write` | e | S | cap | P1 |
| `noteExpression.clear` | e | S | cap | P1 |
| `cc.write` | e | S | cap | P0 |
| `cc.delete` | e | S | cap | P0 |
| `cc.restoreStream` | e | S | cap | P0 |
| `sysex.write` | e | S | cap | P3 |

MI-01/MI-02: `note.applyDiff {clip,stream_id,from,added[],removed[],changed[],create?,overlap?}`
is one noncoalescable edit of the canonical musical notes stream
(`stream_kind='notes'`, NULL channel and controller). It writes that stream
once, in the same transaction as the op and any removed expression rows.
`clip` and `stream_id` are literal signed SQLite identities. `from` is the
64-character lowercase BLAKE3 of the complete original ANOT, including header,
future record tails and trailer; `"absent"` denotes a missing row, distinct from
a present empty stream. The canonical row identity, hash, full old record bytes
and affected expression sets must still match at commit. A stale diff refuses;
it is never rebased or reduced to the notes that still happen to exist.

Record packets are closed objects `{bytes}` containing a CBOR byte string (or
an array of integral bytes for JSON callers). `added` contains full records,
`removed` contains `{record:{bytes},expressions:[full captured typed rows...]}`,
and `changed` contains `{old:{bytes},new:{bytes}}`. Removed expression rows come
from owner capture, including an explicitly empty set; they are preconditions
and deletion captures, not arbitrary curve writes. Duplicate identities across
sections, absent targets, colliding additions, identity-changing replacements,
old-byte mismatches and unsupported record extents refuse before mutation.
Future-width additions must supply their complete opaque tail. A retained
record's existing tail, unedited flags and note-relative expression remain
unchanged. Without `overlap`, the packet is a literal MI-01 mutation. With the
versioned MI-02 envelope below, the handler recomputes its overlap effects;
neither path reads an ambient merge policy.

Every known note field is validated before narrowing: nonzero uint64 ID,
signed start, positive duration with checked endpoint, key 0..127, velocity
1..127, release velocity 0..127, channel 0..15, probability 0..10000, uint16
flags, finite cents within -1200..+1200, and zero reserved word. Negative starts
and note IDs above INT64_MAX remain valid. Expression joins preserve the ID's
bits in SQLite's signed integer representation. Strict musical stream admission
requires a supported stride, version at least one, header flags limited to
SortedByTime and truthful advertised ordering. Whole records are stably sorted
by start only when an advertised sorted stream gains notes or changes starts;
other edits preserve order, and exact inverse capture restores original bytes.

An absent stream requires a caller-allocated `stream_id` and `create`, the full
typed canonical row captured by the owner with native empty ANOT data. Defaults
are evaluated once in a private scratch database during capture, then carried
as literal values. Apply validates the identity, address, native empty baseline,
row shape and free destination, replaces only data, and inserts that literal row.
Unsupported future default functions, generated columns or required fields
refuse capture. No unknown future value or wider record tail is invented.
Undo restores exact row absence, rather than leaving an empty stream behind.
After applying captured rows, the handler rereads their complete typed values
before the transaction can commit. SQLite affinity coercion or trigger changes
that differ from the predicted result cause rollback; INTEGER and REAL storage
classes are distinct even when their numeric values compare equal.
The connection's actual row-change delta must also equal the planned row
changes. Hidden trigger writes, including a second same-value stream update,
refuse and roll back rather than violating the single-write contract.

The public `notes::captureNotes`, pure `prepareDiff` and owner `commitDiff` in
`note_diff.hpp` capture a coherent row/expression/head snapshot and add the
expected-head and source-file guards. The prepared result is zero requests for
a semantic no-op, otherwise one `note.applyDiff`; its literal effects can feed
a preview. Details and examples are in [ENGINE-NOTE-DIFF.md](ENGINE-NOTE-DIFF.md).

MI-02's `notes::prepareOverlapDiff` in `note_overlap.hpp` produces the same op
with an optional closed envelope:

```text
overlap: {
  version: 1,
  intent: {added:[{bytes}], removed:[{bytes}], changed:[{old:{bytes},new:{bytes}}]},
  expression_guards: [{note_id:uint64, rows:[complete typed SQL rows...]}]
}
```

The outer arrays contain the complete effective mutation, including every
induced shortening and removal; inner `intent.removed` contains plain records,
while outer removals retain their full expression packets. The handler fully
validates the original intent before composing effects, recomputes version 1
against the current stream, and compares the entire effective diff. Omitted,
extra or contradictory effects refuse. Array order is canonicalized, without
silently deduplicating identities or dropping extra outer no-op changes.
Guards name exactly the retained changed identities, including empty expression
sets, and compare complete rows with SQLite storage classes preserved. Missing,
duplicate or extra guard identities refuse. Removed-expression and added-orphan
guards keep their MI-01 meaning. A changed expression row cannot bypass these
guards merely because the ANOT hash stayed the same.

Version 1 uses the stored key only; channel, cents and inactive flags do not
partition collisions. Additions and start/duration/key changes are incoming
drivers; stage all drivers and exclude their original identities and explicit
removals before resolving victims. Touching half-open intervals do not overlap.
If an incoming interval covers a victim's original start, remove that victim;
otherwise shorten its end to the earliest incoming start strictly inside it.
A survivor keeps its identity, start, flags, opaque tail and expression bytes;
no second fragment or identity is invented. Same-key overlapping incoming
drivers refuse with `IncomingOverlap`, because no precedence is adopted.
Unrelated preexisting overlaps remain literal. More than 100000 original
victim/driver collisions refuses the complete preparation with
`CollisionLimitExceeded`; a successful preview is never truncated.

`PreparedOverlap` binds its owned immutable source capture, requests and
preview. `commitOverlapDiff` preserves the mandatory captured head and source
guards, including a null head and a no-op, and permits only actor/detail/label
and advisory first-request `selBefore` metadata. A modified raw request is a
separate submission: removing its entire optional envelope may yield a valid
literal MI-01 request. Undo restores exact captured rows without resolving
historical overlaps. Versioned Redo recomputes the stored rule and must agree
with its recorded inverse; other valid intents yielding identical material
are not distinguished by that inverse. Old literal packets and scalar wrappers
retain their prior replay semantics. The rule and its fixed resource bound are
versioned; future corrections must not reinterpret existing version-1 history.

This is the documentary interpretation adopted from PLAN MI-02 and ADR-0203
d1/d7, with measured Live boundary/channel/expression parity still open.
Intentional stretch expression scaling is a separate producer requirement.
The exact table, preview contract and limits are in
[ENGINE-NOTE-OVERLAP.md](ENGINE-NOTE-OVERLAP.md).

`notes::prepareBatch(snapshot, ops)` accepts the editor's ordered scalar note
operations for one captured clip, including any resize or delete it already
added to handle overlaps. It emits one `note.applyDiff` request and writes the
canonical stream at most once. The batch preserves the scalar operation order
for equal-time notes, changes between an absent and an empty stream, and the
expression rows a deletion removes when an ID is reused. Its versioned
sequence and inverse preserve those results on Undo and Redo.

The five original P0 entries (`note.insert`, `note.delete`, `note.move`,
`note.resize`, `note.setVelocity`) delegate to the same checked full-stride
kernel. Scalar insertion into an existing wider future stream refuses because
it cannot supply an unknown tail. Its historical implicit first-stream creation
is retained only for the native table-column shape; a future-column creation
uses the explicit captured diff API instead. Existing-stream edits retain all
unknown typed columns. New deletion captures every matching expression row in
every dimension and restores it, including inactive/unknown flags, on Undo.
Move and resize preserve expression bytes without cropping or stretching them.

Historical inverse dispatch is unchanged: insert pairs with delete, delete
with insert, and move/resize/velocity remain self-inverse operation names.
The first four now emit a versioned exact `note_capture` inverse packet, which
their handlers validate in addition to accepting valid historical scalar
inverses. The packet is not a forward submission field. Velocity retains its
scalar old-value inverse and coalescable descriptor, so a sequence can restore
the original velocity without an intermediate-state hash. `note.restoreNotes`
still requires an identical identity set; it is not the add/remove inverse.
History supplies the original operation's inverse bytes as borrowed replay
metadata. A verified pre-MI-01 scalar insert/delete retains the historical
expression-row behavior through repeated Undo/Redo. New captured Redo
reuses its recorded creation identity and literal defaults, recomputes the
forward intent, and refuses any disagreement with the captured result. Neither
path reads the current head to guess which historical format it is executing.

N34: `note.setMute {clip,note,muted}` sets the note's active flag as
`active = !muted`. `note` is its exact uint64 ANOT id, not a row index;
zero/unassigned, absent and duplicate targets are refused. The MIDI clip and
its canonical notes stream must exist. Undo restores the old muted bit.
The handler patches only bit0 in the original record stride, preserving all
other fields/flags, unknown future tails, header and trailing bytes, row id and
other streams. An unreadable stream is refused without an empty/lossy rewrite.
After committing, refresh Session and N32's Clip View read. Deactivating a held
note releases it on the next published playback callback.

Implemented transform payloads:

- `note.quantize {clip, note_ids[], grid_ticks, origin_ticks, strength, swing,
  starts, ends, alternate_grid_ticks?}` supplies every setting explicitly. `note_ids` is a nonempty,
  duplicate-free array of positive uint64 IDs. `grid_ticks` is positive and at
  most INT64_MAX/2; `origin_ticks` is signed. Strength and swing are fixed-point
  percentages from 0 to 10000 (100.00%). Swing delays odd divisions by up to half
  a grid division. A positive optional alternate grid adds its lines at the same
  origin, applying swing to each grid independently. Nearest-grid ties choose the
  later line; fractional strength rounds the integer movement toward its target
  on a half tick. Starts and ends
  may be chosen independently. Start-only preserves duration. Independently
  quantized endpoints that collapse keep a one-tick duration. Overflow refuses
  the complete op. All arithmetic uses integers, including above 2^53 ticks.
- `note.transpose {clip, note_ids[], semitones}` shifts only the listed pitches.
  Semitones is an integer from -127 to 127. If any selected pitch would leave
  0..127 the entire op refuses; intervals are never silently clipped. Tuning,
  velocity, channel, flags, probability, note IDs and attached expression stay.
  Its inverse uses the opposite semitone distance on the same explicit IDs.
- `note.restoreNotes {clip, stream:{bytes}}` is the captured quantize inverse.
  Bytes is a CBOR byte string (or an array of byte integers for a JSON caller).
  The restored stream must contain exactly the existing note identities. This
  captures exact ordering, stream flags, future record tails and any trailer,
  rather than reconstructing a normalized stream. Its own inverse captures the
  previous bytes. Unknown/malformed streams and false SortedByTime flags refuse.

Quantize sorts whole raw records stably by time; each record keeps its extension
bytes. All transforms are one native undo transaction, irrespective of selection
size; multiple clip requests may share one transaction. Selection flag bits and
UI selection/grid/playhead state are never read. The owner can build requests
with `notes::quantizeRequest` / `transposeRequest` in note_transforms.hpp.
Controller-lane write/delete remains the next Phase C increment.

Implemented controller-lane editing uses existing addressed `event_streams`
rows (`stream_kind='cc'`, ACTL), with channel 0..15 and controller 0..127:

- `cc.write {id,clip,channel,controller,points[]}` upserts explicit point IDs in
  that stream. `id` is its explicit SQL row ID, required even on creation.
  A point is `{id,time,value,tension?,curve?,flags?}`: positive uint64 ID,
  signed relative musical ticks, finite normalized double value 0..1, tension
  -1..1 (default 0), curve 0..5 (default Hold), byte flags (default 0).
  Duplicate incoming IDs, unsupported layouts, invalid values and slot/ID
  collisions refuse the whole op. Unmentioned points retain their raw bytes.
- `cc.delete {id,clip,channel,controller,point_ids[]}` removes only listed
  points. Empty/duplicate/missing selections refuse. Deleting the last point
  retains an empty addressed lane.
- `cc.restoreStream {id,clip,channel,controller,state:{data}}` is the captured
  inverse. Data is NULL for previous absence, or `{bytes}` containing compact
  CBOR binary (JSON callers may supply byte integers). Undo of first creation
  removes its row. Existing streams restore exact bytes, including future
  record tails/header flags/trailer. The same ID/address collision checks apply.

Controller address 129 identifies the channel pitch wheel for these three ops.
Its ACTL row uses `stream_kind='pitchbend'`, the same channel, and a NULL SQL
controller. The normalized extremes are 0 and 1, with .5 for neutral. Losing an
envelope's playback owner returns the channel wheel to neutral. Notes retain their
separate per-note pitch expression. Standard MIDI file import and export translate
the 14-bit channel wheel wire value to and from this lane. Capture MIDI retains
both normalized typed channel wheel events and the physical parser's unowned pitch
events on their respective channels.

Streams are sorted stably by time. Updating an existing future record preserves
its full tail, while insertion of a new record into an unknown wider layout
refuses. Values retain full normalized precision; MIDI byte quantization belongs
at the host boundary. `controllers::readLanes` returns typed points, raw bytes and
per-lane errors; an unbound NULL address is distinct from channel/controller zero.
ClipNode.controllers publishes the same data immutably, and every field/raw
change participates in structural sharing. SnapshotBuilder reads all project
fields in one SQLite read transaction, including when another connection edits
between the controller and clip queries. The row model carries these lanes too.
`controllers::prepareWrite` finds the addressed slot, allocates explicit stream
and point IDs (zero input point IDs request new IDs), and validates the request
under one owner-side read transaction. It reserves/writes nothing. The returned
request contains all actual IDs. `commitPrepared` refuses a changed history head
or another file/open Store client; retain the document generation across async
work, as with the other prepared editing APIs. The window needs no SQL access.
These are editing/read APIs; ordinary controller-event playback/host routing is
the next increment. No schema or audio-callback change accompanies this one.

Playback prepares immutable per-track controller timelines off the callback.
Musical/linear placement, source offsets, clip loops and tempo ramps use
musical curve phase; curves use the shared six-shape evaluator. Overlapping lanes
at the same channel/CC use the latest clip start, then greatest clip ID. Empty
lanes send nothing. Invalid lanes and aliases report preparation errors. Preparation is capped
at one million spans and placed points. Controllers are sampled on a global
64-sample cadence and at exact point/placement/note boundaries, independent of
callback size, with exact state chased on start/seek.

Controller values remain doubles through graph compensation and VST3 mapped
parameters. CLAP uses MIDI bytes on a port advertising MIDI/MIDI-MPE, alongside
native CLAP notes when that is the chosen note dialect; quantization occurs only
at that boundary. Unsupported CLAP ports and unmapped VST3 controllers are counted
by each host's `unsupportedControllers()`. VST3 mapping discovery retains the
existing limitation to a reachable edit controller; no mapping is invented for a
two-component plug-in whose controller JUCE does not expose.

Owned sustain/sostenuto/hold-2 (CC64/66/69) are released before note-offs on stop,
seek, transport/clip wrap, mute or generation replacement. A source keeps pending
release ownership through graph delay and retries rejected/full-list releases,
including after the lane disappears. Ordinary CC values hold after a clip ends.
Controller pressure reserves note-event space and rotates addresses;
`MidiClips::droppedControllers()` counts deferred/refused updates. Callbacks use
fixed state and prepared arrays, with no Store access, allocation or locks.

Implemented controller-lane editing uses existing addressed `event_streams`
rows (`stream_kind='cc'`, ACTL), with channel 0..15 and controller 0..127:

- `cc.write {id,clip,channel,controller,points[]}` upserts explicit point IDs in
  that stream. `id` is its explicit SQL row ID, required even on creation.
  A point is `{id,time,value,tension?,curve?,flags?}`: positive uint64 ID,
  signed relative musical ticks, finite normalized double value 0..1, tension
  -1..1 (default 0), curve 0..5 (default Hold), byte flags (default 0).
  Duplicate incoming IDs, unsupported layouts, invalid values and slot/ID
  collisions refuse the whole op. Unmentioned points retain their raw bytes.
- `cc.delete {id,clip,channel,controller,point_ids[]}` removes only listed
  points. Empty/duplicate/missing selections refuse. Deleting the last point
  retains an empty addressed lane.
- `cc.restoreStream {id,clip,channel,controller,state:{data}}` is the captured
  inverse. Data is NULL for previous absence, or `{bytes}` containing compact
  CBOR binary (JSON callers may supply byte integers). Undo of first creation
  removes its row. Existing streams restore exact bytes, including future
  record tails/header flags/trailer. The same ID/address collision checks apply.

Streams are sorted stably by time. Updating an existing future record preserves
its full tail, while insertion of a new record into an unknown wider layout
refuses. Values retain full normalized precision; MIDI byte quantization belongs
at the host boundary. `controllers::readLanes` returns typed points, raw bytes and
per-lane errors; an unbound NULL address is distinct from channel/controller zero.
ClipNode.controllers publishes the same data immutably, and every field/raw
change participates in structural sharing. SnapshotBuilder reads all project
fields in one SQLite read transaction, including when another connection edits
between the controller and clip queries. The row model carries these lanes too.
`controllers::prepareWrite` finds the addressed slot, allocates explicit stream
and point IDs (zero input point IDs request new IDs), and validates the request
under one owner-side read transaction. It reserves/writes nothing. The returned
request contains all actual IDs. `commitPrepared` refuses a changed history head
or another file/open Store client; retain the document generation across async
work, as with the other prepared editing APIs. The window needs no SQL access.
These are editing/read APIs; ordinary controller-event playback/host routing is
the next increment. No schema or audio-callback change accompanies this one.

Playback prepares immutable per-track controller timelines off the callback.
Musical/linear placement, source offsets, clip loops and tempo ramps use
musical curve phase; curves use the shared six-shape evaluator. Overlapping lanes
at the same channel/CC use the latest clip start, then greatest clip ID. Empty
lanes send nothing. Invalid lanes and aliases report preparation errors. Preparation is capped
at one million spans and placed points. Controllers are sampled on a global
64-sample cadence and at exact point/placement/note boundaries, independent of
callback size, with exact state chased on start/seek.

Controller values remain doubles through graph compensation and VST3 mapped
parameters. CLAP uses MIDI bytes on a port advertising MIDI/MIDI-MPE, alongside
native CLAP notes when that is the chosen note dialect; quantization occurs only
at that boundary. Unsupported CLAP ports and unmapped VST3 controllers are counted
by each host's `unsupportedControllers()`. VST3 mapping discovery retains the
existing limitation to a reachable edit controller; no mapping is invented for a
two-component plug-in whose controller JUCE does not expose.

Owned sustain/sostenuto/hold-2 (CC64/66/69) are released before note-offs on stop,
seek, transport/clip wrap, mute or generation replacement. A source keeps pending
release ownership through graph delay and retries rejected/full-list releases,
including after the lane disappears. Ordinary CC values hold after a clip ends.
Controller pressure reserves note-event space and rotates addresses;
`MidiClips::droppedControllers()` counts deferred/refused updates. Callbacks use
fixed state and prepared arrays, with no Store access, allocation or locks.

**Retrospective MIDI input memory (ADR-0132 d9).** `engine/midi_memory.hpp`
provides a bounded `MidiMemory(inputId,trackId,sampleRate,noteChannelBase,capacity)`
for each explicitly eligible input/track. Allocate it before callbacks; default
capacity is 65,536 events, bounded 2..1,048,576. One producer serializes controls,
`push(Event,absoluteDriverSample)` and `advance(exclusiveBlockEnd)`, including
silent blocks. Armed OR monitored input listens independently of transport
play/record; neither gate retains input. Queue gate changes to that producer.
Input on/off, explicit discontinuity, backwards clocks, malformed musical input
and a pinned-slot drop begin a new epoch. Forward rests preserve the history.

Snapshots retain typed note-on/off, expression and controller events, double
values, uint64 identities, integer timestamps above 2^53, original packet frames
and coincident serial order. Input channels are declared rather than guessed:
MpeParser notes use 1..16, while clip notes use 0..15; controllers always address
0..15 and controller 0..127. The memory preserves the declared note convention
and never reconstructs MPE allocation. Note keys/velocities, controller addresses/
values, finite expression values and times are checked. Unassigned release IDs
remain unassigned for owner resolution. Addressed ParamValue/ParamMod events are
ignored without clearing musical history. Feed live input only, never playback
or controller-delivery feedback. No MIDI byte encoding or float narrowing occurs.

The single owner calls `snapshot(output,error)` off callback and receives an
immutable bounded history with input/track/format/convention/epoch, current
exclusive end sample and a `prefixDropped` notice when capacity evicted older
events. This is not a promise that a retained suffix contains complete notes or
a complete phrase. A concurrent overwrite/in-flight slot refuses the entire
snapshot with empty output; callers may retry. Slot ownership avoids data races;
the producer never waits for a reader, instead dropping/counting that event and
starting fresh history. Stats distinguish copied/dropped/ignored/invalid input.
Producer controls/parser/copy calls allocate, lock, log and perform file I/O
nowhere. Constructor/destructor and snapshot work belong off callback.

This increment supplies exact rolling input and the actual MPE-parser handoff,
not automatic host/UI wiring, phrase detection, Live tempo/loop inference or a
native committed clip. Owner-side Capture must resolve complete notes and missing
prefixes before preparing edits. Existing ANOT velocity bytes and AEXP floats
cannot preserve every arbitrary captured double; persistence must name/refuse
that limitation rather than silently narrow it. No schema/new opcode or measured
Live parity claim is introduced by the RAM memory.

Optional graph workers are runtime scheduling, not project editing.
Graph/GraphHost/Session::setParallelRendering takes explicit measured frame and
eligible-width thresholds, with optional owner-created driver initialization.
Only independently safe nodes opt in; callback-affine providers stay serial.
Private render scratch/counters, fixed consumer sums and completion barriers
preserve existing audio/event contracts in both widths. See
`ENGINE-GRAPH-WORKERS.md` for lifecycle, FP environment, failure and benchmark
contracts. No project opcode/schema/blob-layout change.

Scale highlighting, ruler and Fold projections are runtime read concerns.
`engine::readClipScaleContext` resolves clip-local/inherited scale and explicit
tuning degrees coherently without reading notes or writing history. Held
contexts offer bounded pitch/membership queries with an explicit absolute
tonic; they do not retune notes. See `ENGINE-SCALE-CONTEXT.md` for limits,
non-octave periods and native pitch precision. No new opcode or schema.

Scale highlighting, ruler and Fold projections are runtime read concerns.
`engine::readClipScaleContext` resolves clip-local/inherited scale and explicit
tuning degrees coherently without reading notes or writing history. Held
contexts offer bounded pitch/membership queries with an explicit absolute
tonic; they do not retune notes. See `ENGINE-SCALE-CONTEXT.md` for limits,
non-octave periods and native pitch precision. No new opcode or schema.

`engine::readScaleTimeline` resolves the global per-key tuning map in one
owner snapshot. Held contexts apply at exact inclusive int64 tick boundaries;
nextChangeAfterTicks returns the next strictly later boundary without overflow.
Reads/compilation are owner work; bounded callback lookups allocate nothing.
The global map preserves separate clip-local overrides and never retunes stored
notes. See `ENGINE-SCALE-TIMELINE.md` for lifetime, budgets and errors. This is
a runtime read API, with no new opcode or schema.

Scala file parsing is owner preparation, not a log operation.
`engine::parseScala(bytes,id,name)` captures an explicit owned definition,
including the final repeat period and double cent offsets. See
`ENGINE-SCALA-IMPORT.md` for its bounded accepted grammar and errors. Native
writer integration logs resolved values; replay never reads the original file
or recomputes ratios. No opcode/schema/binary-layout change in the parser.

Scale highlighting, ruler and Fold projections are runtime read concerns.
`engine::readClipScaleContext` resolves clip-local/inherited scale and explicit
tuning degrees coherently without reading notes or writing history. Held
contexts offer bounded pitch/membership queries with an explicit absolute
tonic; they do not retune notes. See `ENGINE-SCALE-CONTEXT.md` for limits,
non-octave periods and native pitch precision. No new opcode or schema.

Scale highlighting, ruler and Fold projections are runtime read concerns.
`engine::readClipScaleContext` resolves clip-local/inherited scale and explicit
tuning degrees coherently without reading notes or writing history. Held
contexts offer bounded pitch/membership queries with an explicit absolute
tonic; they do not retune notes. See `ENGINE-SCALE-CONTEXT.md` for limits,
non-octave periods and native pitch precision. This read concern adds no opcode or schema; native scale writes are in §9.1.

Implemented controller-lane editing uses existing addressed `event_streams`
rows (`stream_kind='cc'`, ACTL), with channel 0..15 and controller 0..127:

- `cc.write {id,clip,channel,controller,points[]}` upserts explicit point IDs in
  that stream. `id` is its explicit SQL row ID, required even on creation.
  A point is `{id,time,value,tension?,curve?,flags?}`: positive uint64 ID,
  signed relative musical ticks, finite normalized double value 0..1, tension
  -1..1 (default 0), curve 0..5 (default Hold), byte flags (default 0).
  Duplicate incoming IDs, unsupported layouts, invalid values and slot/ID
  collisions refuse the whole op. Unmentioned points retain their raw bytes.
- `cc.delete {id,clip,channel,controller,point_ids[]}` removes only listed
  points. Empty/duplicate/missing selections refuse. Deleting the last point
  retains an empty addressed lane.
- `cc.restoreStream {id,clip,channel,controller,state:{data}}` is the captured
  inverse. Data is NULL for previous absence, or `{bytes}` containing compact
  CBOR binary (JSON callers may supply byte integers). Undo of first creation
  removes its row. Existing streams restore exact bytes, including future
  record tails/header flags/trailer. The same ID/address collision checks apply.

Streams are sorted stably by time. Updating an existing future record preserves
its full tail, while insertion of a new record into an unknown wider layout
refuses. Values retain full normalized precision; MIDI byte quantization belongs
at the host boundary. `controllers::readLanes` returns typed points, raw bytes and
per-lane errors; an unbound NULL address is distinct from channel/controller zero.
ClipNode.controllers publishes the same data immutably, and every field/raw
change participates in structural sharing. SnapshotBuilder reads all project
fields in one SQLite read transaction, including when another connection edits
between the controller and clip queries. The row model carries these lanes too.
`controllers::prepareWrite` finds the addressed slot, allocates explicit stream
and point IDs (zero input point IDs request new IDs), and validates the request
under one owner-side read transaction. It reserves/writes nothing. The returned
request contains all actual IDs. `commitPrepared` refuses a changed history head
or another file/open Store client; retain the document generation across async
work, as with the other prepared editing APIs. The window needs no SQL access.
These are editing/read APIs; ordinary controller-event playback/host routing is
the next increment. No schema or audio-callback change accompanies this one.

Playback prepares immutable per-track controller timelines off the callback.
Musical/linear placement, source offsets, clip loops and tempo ramps use
musical curve phase; curves use the shared six-shape evaluator. Overlapping lanes
at the same channel/CC use the latest clip start, then greatest clip ID. Empty
lanes send nothing. Invalid lanes and aliases report preparation errors. Preparation is capped
at one million spans and placed points. Controllers are sampled on a global
64-sample cadence and at exact point/placement/note boundaries, independent of
callback size, with exact state chased on start/seek.

Controller values remain doubles through graph compensation and VST3 mapped
parameters. CLAP uses MIDI bytes on a port advertising MIDI/MIDI-MPE, alongside
native CLAP notes when that is the chosen note dialect; quantization occurs only
at that boundary. Unsupported CLAP ports and unmapped VST3 controllers are counted
by each host's `unsupportedControllers()`. VST3 mapping discovery retains the
existing limitation to a reachable edit controller; no mapping is invented for a
two-component plug-in whose controller JUCE does not expose.

Owned sustain/sostenuto/hold-2 (CC64/66/69) are released before note-offs on stop,
seek, transport/clip wrap, mute or generation replacement. A source keeps pending
release ownership through graph delay and retries rejected/full-list releases,
including after the lane disappears. Ordinary CC values hold after a clip ends.
Controller pressure reserves note-event space and rotates addresses;
`MidiClips::droppedControllers()` counts deferred/refused updates. Callbacks use
fixed state and prepared arrays, with no Store access, allocation or locks.

**Retrospective MIDI input memory (ADR-0132 d9).** `engine/midi_memory.hpp`
provides a bounded `MidiMemory(inputId,trackId,sampleRate,noteChannelBase,capacity)`
for each explicitly eligible input/track. Allocate it before callbacks; default
capacity is 65,536 events, bounded 2..1,048,576. One producer serializes controls,
`push(Event,absoluteDriverSample)` and `advance(exclusiveBlockEnd)`, including
silent blocks. Armed OR monitored input listens independently of transport
play/record; neither gate retains input. Queue gate changes to that producer.
Input on/off, explicit discontinuity, backwards clocks, malformed musical input
and a pinned-slot drop begin a new epoch. Forward rests preserve the history.

Snapshots retain typed note-on/off, expression and controller events, double
values, uint64 identities, integer timestamps above 2^53, original packet frames
and coincident serial order. Input channels are declared rather than guessed:
MpeParser notes use 1..16, while clip notes use 0..15; controllers always address
0..15 and controller 0..127. The memory preserves the declared note convention
and never reconstructs MPE allocation. Note keys/velocities, controller addresses/
values, finite expression values and times are checked. Unassigned release IDs
remain unassigned for owner resolution. Addressed ParamValue/ParamMod events are
ignored without clearing musical history. Feed live input only, never playback
or controller-delivery feedback. No MIDI byte encoding or float narrowing occurs.

The single owner calls `snapshot(output,error)` off callback and receives an
immutable bounded history with input/track/format/convention/epoch, current
exclusive end sample and a `prefixDropped` notice when capacity evicted older
events. This is not a promise that a retained suffix contains complete notes or
a complete phrase. A concurrent overwrite/in-flight slot refuses the entire
snapshot with empty output; callers may retry. Slot ownership avoids data races;
the producer never waits for a reader, instead dropping/counting that event and
starting fresh history. Stats distinguish copied/dropped/ignored/invalid input.
Producer controls/parser/copy calls allocate, lock, log and perform file I/O
nowhere. Constructor/destructor and snapshot work belong off callback.

This increment supplies exact rolling input and the actual MPE-parser handoff,
not automatic host/UI wiring, phrase detection, Live tempo/loop inference or a
native committed clip. Owner-side Capture must resolve complete notes and missing
prefixes before preparing edits. Existing ANOT velocity bytes and AEXP floats
cannot preserve every arbitrary captured double; persistence must name/refuse
that limitation rather than silently narrow it. No schema/new opcode or measured
Live parity claim is introduced by the RAM memory.

The live `MpeParser` now tracks a plain channel's note identity per key, so
distinct-key chords can release out of order through the router and Capture.
An MPE member retains its existing single-note expression ownership. Unmatched
releases keep identity zero; reset clears the per-key map without recycling IDs.
Same-key retrigger retains the existing newest-identity release policy; this
increment does not invent FIFO ownership for ambiguous repeated MIDI-1 keys.

Ordinary CCs now emit typed Controller events on zero-based channels with their
original 0..127 address and normalized double value. This includes zone-master
controls and ordinary pedals on member channels. Member-channel CC74/106 retains
the original MPE per-note timbre path and exact 14-bit combination. Outside a
member, CC74/106 stays ordinary addressed CC. Other high-resolution CC pairs keep
both original addressed components, without pretending a missing LSB arrived.
The native controller route can recover their original MIDI-1 wire values.
Consumed data bytes with their status bit set are refused before state changes,
array indexing or normalization; a malformed timbre MSB cannot seed a later pair.
Sink refusal remains counted/nonblocking. Parsing/reset/delivery allocates and
performs callback I/O nowhere. Program change, SysEx, poly aftertouch and full
native Capture composition are outside this input correction; no schema/opcode
or measured Live parity claim is introduced.

Implemented controller-lane editing uses existing addressed `event_streams`
rows (`stream_kind='cc'`, ACTL), with channel 0..15 and controller 0..127:

- `cc.write {id,clip,channel,controller,points[]}` upserts explicit point IDs in
  that stream. `id` is its explicit SQL row ID, required even on creation.
  A point is `{id,time,value,tension?,curve?,flags?}`: positive uint64 ID,
  signed relative musical ticks, finite normalized double value 0..1, tension
  -1..1 (default 0), curve 0..5 (default Hold), byte flags (default 0).
  Duplicate incoming IDs, unsupported layouts, invalid values and slot/ID
  collisions refuse the whole op. Unmentioned points retain their raw bytes.
- `cc.delete {id,clip,channel,controller,point_ids[]}` removes only listed
  points. Empty/duplicate/missing selections refuse. Deleting the last point
  retains an empty addressed lane.
- `cc.restoreStream {id,clip,channel,controller,state:{data}}` is the captured
  inverse. Data is NULL for previous absence, or `{bytes}` containing compact
  CBOR binary (JSON callers may supply byte integers). Undo of first creation
  removes its row. Existing streams restore exact bytes, including future
  record tails/header flags/trailer. The same ID/address collision checks apply.

Streams are sorted stably by time. Updating an existing future record preserves
its full tail, while insertion of a new record into an unknown wider layout
refuses. Values retain full normalized precision; MIDI byte quantization belongs
at the host boundary. `controllers::readLanes` returns typed points, raw bytes and
per-lane errors; an unbound NULL address is distinct from channel/controller zero.
ClipNode.controllers publishes the same data immutably, and every field/raw
change participates in structural sharing. SnapshotBuilder reads all project
fields in one SQLite read transaction, including when another connection edits
between the controller and clip queries. The row model carries these lanes too.
`controllers::prepareWrite` finds the addressed slot, allocates explicit stream
and point IDs (zero input point IDs request new IDs), and validates the request
under one owner-side read transaction. It reserves/writes nothing. The returned
request contains all actual IDs. `commitPrepared` refuses a changed history head
or another file/open Store client; retain the document generation across async
work, as with the other prepared editing APIs. The window needs no SQL access.
These are editing/read APIs; ordinary controller-event playback/host routing is
the next increment. No schema or audio-callback change accompanies this one.

Playback prepares immutable per-track controller timelines off the callback.
Musical/linear placement, source offsets, clip loops and tempo ramps use
musical curve phase; curves use the shared six-shape evaluator. Overlapping lanes
at the same channel/CC use the latest clip start, then greatest clip ID. Empty
lanes send nothing. Invalid lanes and aliases report preparation errors. Preparation is capped
at one million spans and placed points. Controllers are sampled on a global
64-sample cadence and at exact point/placement/note boundaries, independent of
callback size, with exact state chased on start/seek.

Controller values remain doubles through graph compensation and VST3 mapped
parameters. CLAP uses MIDI bytes on a port advertising MIDI/MIDI-MPE, alongside
native CLAP notes when that is the chosen note dialect; quantization occurs only
at that boundary. Unsupported CLAP ports and unmapped VST3 controllers are counted
by each host's `unsupportedControllers()`. VST3 mapping discovery retains the
existing limitation to a reachable edit controller; no mapping is invented for a
two-component plug-in whose controller JUCE does not expose.

Owned sustain/sostenuto/hold-2 (CC64/66/69) are released before note-offs on stop,
seek, transport/clip wrap, mute or generation replacement. A source keeps pending
release ownership through graph delay and retries rejected/full-list releases,
including after the lane disappears. Ordinary CC values hold after a clip ends.
Controller pressure reserves note-event space and rotates addresses;
`MidiClips::droppedControllers()` counts deferred/refused updates. Callbacks use
fixed state and prepared arrays, with no Store access, allocation or locks.

**Retrospective MIDI input memory (ADR-0132 d9).** `engine/midi_memory.hpp`
provides a bounded `MidiMemory(inputId,trackId,sampleRate,noteChannelBase,capacity)`
for each explicitly eligible input/track. Allocate it before callbacks; default
capacity is 65,536 events, bounded 2..1,048,576. One producer serializes controls,
`push(Event,absoluteDriverSample)` and `advance(exclusiveBlockEnd)`, including
silent blocks. Armed OR monitored input listens independently of transport
play/record; neither gate retains input. Queue gate changes to that producer.
Input on/off, explicit discontinuity, backwards clocks, malformed musical input
and a pinned-slot drop begin a new epoch. Forward rests preserve the history.

Snapshots retain typed note-on/off, expression and controller events, double
values, uint64 identities, integer timestamps above 2^53, original packet frames
and coincident serial order. Input channels are declared rather than guessed:
MpeParser notes use 1..16, while clip notes use 0..15; controllers always address
0..15 and controller 0..127. The memory preserves the declared note convention
and never reconstructs MPE allocation. Note keys/velocities, controller addresses/
values, finite expression values and times are checked. Unassigned release IDs
remain unassigned for owner resolution. Addressed ParamValue/ParamMod events are
ignored without clearing musical history. Feed live input only, never playback
or controller-delivery feedback. No MIDI byte encoding or float narrowing occurs.

The single owner calls `snapshot(output,error)` off callback and receives an
immutable bounded history with input/track/format/convention/epoch, current
exclusive end sample and a `prefixDropped` notice when capacity evicted older
events. This is not a promise that a retained suffix contains complete notes or
a complete phrase. A concurrent overwrite/in-flight slot refuses the entire
snapshot with empty output; callers may retry. Slot ownership avoids data races;
the producer never waits for a reader, instead dropping/counting that event and
starting fresh history. Stats distinguish copied/dropped/ignored/invalid input.
Producer controls/parser/copy calls allocate, lock, log and perform file I/O
nowhere. Constructor/destructor and snapshot work belong off callback.

This increment supplies exact rolling input and the actual MPE-parser handoff,
not automatic host/UI wiring, phrase detection, Live tempo/loop inference or a
native committed clip. Owner-side Capture must resolve complete notes and missing
prefixes before preparing edits. Existing ANOT velocity bytes and AEXP floats
cannot preserve every arbitrary captured double; persistence must name/refuse
that limitation rather than silently narrow it. No schema/new opcode or measured
Live parity claim is introduced by the RAM memory.

The live `MpeParser` now tracks a plain channel's note identity per key, so
distinct-key chords can release out of order through the router and Capture.
An MPE member retains its existing single-note expression ownership. Unmatched
releases keep identity zero; reset clears the per-key map without recycling IDs.
Same-key retrigger retains the existing newest-identity release policy; this
increment does not invent FIFO ownership for ambiguous repeated MIDI-1 keys.

Ordinary CCs now emit typed Controller events on zero-based channels with their
original 0..127 address and normalized double value. This includes zone-master
controls and ordinary pedals on member channels. Member-channel CC74/106 retains
the original MPE per-note timbre path and exact 14-bit combination. Outside a
member, CC74/106 stays ordinary addressed CC. Other high-resolution CC pairs keep
both original addressed components, without pretending a missing LSB arrived.
The native controller route can recover their original MIDI-1 wire values.
Consumed data bytes with their status bit set are refused before state changes,
array indexing or normalization; a malformed timbre MSB cannot seed a later pair.
Sink refusal remains counted/nonblocking. Parsing/reset/delivery allocates and
performs callback I/O nowhere. Program change, SysEx, poly aftertouch and full
native Capture composition are outside this input correction; no schema/opcode
or measured Live parity claim is introduced.

`midi_capture.hpp` adds owner-side `capture::prepareMidi(store,snapshot,spec,error)`
and `commitMidi`. The spec supplies a fresh positive clip ID, project tick
position, explicit integer source range containing the complete retained input,
name and held-note closing policy. Source driver timestamps are independent of
project placement. A coherent read checks the regular unlocked/unfrozen target,
new identities and the current tempo map. Every note/CC boundary must roundtrip
its exact sample at the captured rate. Prefix-truncated histories, serial/time
gaps, unknown/duplicate ownership, mismatched releases, zero-duration notes,
and unsupported expressions refuse without writes. Existing ANOT
velocity bytes accept only source values that roundtrip exactly through the
MIDI-1 word; arbitrary doubles are refused, never silently quantized. CC values
remain full double. Held notes optionally close at the explicit Capture end with
release velocity zero. The caller retains document generation across async work.

Preparation returns one `capture.createMidi` request with fully resolved clip/
stream IDs and native binary images. Commit requires the same still-open Store
pointer/client and captured head, including NULL; a supplied transaction veto
cannot replace the head guard. Callback misuse returns `callback` before SQL or
allocation. The operation writes each stream once, so large captures avoid
per-note stream rewrites. One undo removes the new clip and cascaded streams;
Redo/replay uses only captured values, independent of input devices or UI state.

The closed opcode payload contains `clip` (the existing explicit MIDI clip.create
row packet), `controllers` (array of `{id,channel,controller,bytes}`), and optional
`notes` (`{id,bytes}`). Bytes are CBOR binary known-v1 sorted ACTL/ANOT images,
with exact record stride/count and no opaque trailer. At most 2,064 controller
addresses (2,048 CCs plus 16 channel pitch wheels) and 1,048,576 total points/notes
are accepted. All stream IDs are
explicit positive int64; record IDs remain uint64. Fresh records are checked for
unique identities, times within the clip, valid domains/curves/velocity/channel/
probability/tuning and zero reserved/flag fields. Invalid/future images,
duplicate/occupied IDs/addresses, locked/frozen targets and late SQL failure
roll back clip, streams and journal together. Existing rows are never overwritten.
This adds an opcode, not a schema or binary-layout change.

Native playback retains its existing CC first-value chase, ordinary-control
hold, pedal-release ownership and cross-stream ordering. The exact raw input
transcript remains in memory; this is not a promise to persist its cross-stream
serial ordering or unknown controller state before a first point. Automatic Live
phrase/tempo/loop inference, full-double note/expression persistence and host/UI
Capture command wiring remain explicit subsequent work. No measured Live parity
claim is introduced by this native MIDI-1/CC Capture path.

### 9.6 Automation

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `automation.createLane` | e | S | cap | P0 |
| `automation.deleteLane` | e | S | cap | P0 |
| `automation.writePoints` | e | S | cap | P0 |
| `automation.deletePoints` | e | S | cap | P0 |
| `automation.movePoints` | e | S | cap | P0 |
| `automation.setCurve` | e | S | cap | P1 |
| `automation.restoreData` | e | S | cap | P1 |
| `automation.clearLane` | e | S | cap | P1 |
| `automation.setLaneEnabled` | e | S | cap | P1 |
| `automation.setLaneVisible` | e | N | cap | P1 |
| `automation.setDefaultValue` | e | S | cap | P2 |
| `automation.restoreLane` | e | S | cap | P1 |

The native lane lifecycle in `automation_lanes.hpp` implements create/delete,
clear, enable, visibility and default-value edits, all on the document owner.
`createLane(LaneSpec)` resolves every creation default into a complete `row`
payload. The outer `id` must match its explicit positive row ID. The polymorphic
owner must exist; parameter reference must be nonempty; time base is 0/1;
value domain is normalized/real/enum; finite defaults must respect optional
min/max; height is nonnegative. No handler allocates an identity or reads a UI
selection. An existing ID refuses creation instead of overwriting the lane.

Delete and clear payloads contain `id`; setters contain `id` and `value` (boolean
for enable/visibility, finite double within lane bounds for default value).
Clear removes points and their `automation_segment_ranges` rows from every
arrangement/clip stream while retaining data-row IDs, clip addresses, header
version/stride/flags and trailers. An unreadable stream refuses the whole transaction, including any earlier clears. Delete
cascades all streams. `automation.restoreLane` captures a `state` object holding
the exact original row or null and every data row (`id`, `clip`, CBOR binary
`bytes`, and `ranges` containing each complete typed `automation_segment_ranges`
row), and restores its own inverse. Range IDs, nullable clip addresses, source
values, progress intervals and unknown SQLite columns survive exactly. Historical
packets without `ranges` restore their recorded bytes but cannot reconstruct
curve metadata that was never captured. Legacy scalar metadata and malformed
opaque stream bytes are preserved by deletion undo, without applying new-lane
validation to the captured state. Explicit row/stream ID collisions fail within
the journal transaction. Each setter currently captures the full lane rather
than coalescing gestures; visibility has no forward engine impact. No schema,
Automation Arm, shape preset or playback change is introduced by lifecycle ops.

The native point-editing increment implements `writePoints`, `deletePoints`,
`movePoints`, `setCurve` and captured `restoreData` in `automation_edits.hpp`.
The lifecycle operations above supply lane creation and deletion.
All edits run on the document owner through `OpJournal`, never in a callback.

Every point-edit request contains `id` (explicit automation_data row ID), `lane`
(existing automation_lanes ID), and `clip` (JSON null for arrangement, otherwise
an existing clip ID). The complete address must match the stored row; an absent
row can be created only by writePoints and only if its lane/clip slot is free.
No handler generates IDs, reads UI selection, or consults the grid.
New point values must meet the lane's inclusive minimum and maximum where
present. History can replay values stored by earlier versions.

- `writePoints.points`: array of `{id,time,value,curve,tension}`. Positive full
  uint64 point IDs upsert existing points or insert new ones. Time is nonnegative
  int64 in the lane's unit, value is finite double, curve is 0..5 (SPEC §6.3.2),
  tension is finite -1..1 stored as float. Existing flags/reserved bytes survive.
- `movePoints.points`: `{id,time,value}` for existing points only; times/values
  are absolute, avoiding delta overflow and ambient snapping. Curve and tension
  survive. This increment captures exact inverses rather than coalescing moves;
  the UI can submit a completed gesture or a single batch.
- `deletePoints.ids` / `setCurve.ids`: nonempty arrays of existing positive
  uint64 IDs. setCurve also carries curve and tension. A duplicate or missing
  selection refuses the whole edit. Empty resulting streams remain addressed.
- `restoreData`: internal inverse packet with the same address, object `state` containing boolean
  `present`, CBOR binary `bytes` and an array `ranges` of complete typed range
  rows; restores original bytes, range cells and IDs, or row absence. It captures
  its own inverse and does not normalize the original stream. Range addresses
  must match the data row and clip. Legacy packets without `ranges` clear the
  addressed range rows rather than applying stale ordinals to restored bytes.

Edits sort whole records stably by time, including coincident-point order. Known
prefix edits and deletion retain header version/flags, per-record opaque suffixes,
reserved bytes and trailing data. Insertion into a wider, newer or unknown-flag
stream is refused because unknown fields cannot be invented. Duplicate/zero
stored point IDs and unreadable streams refuse edits. Undo/redo retains the exact
original layout even across reordering. Retained curve ranges follow the actual
point identity to its new record index. A slice survives time-only movement
while its endpoint identities, values and outgoing curve/tension remain the
same; insertion, deletion, changed adjacency or endpoint values invalidate the
replaced segments, and a curve edit invalidates its old source domain. Unrelated
slices and all their unknown columns survive. Invalid stored range addresses or
ordinals refuse point edits atomically; clear can remove their rows. Caller
beforeCommit rejection rolls back streams, range rows and journal together.
Caller-provided shape points use the existing six
curve formulas; this increment adds no Live shape preset or parity claim, Automation Arm, clip-envelope playback, or automated send levels.

`automation_shapes.hpp` adds owner-thread shape generation and prepared inclusive
range replacement, expressed as the existing deletePoints/writePoints operations
in one transaction (no new opcode). The named templates are sine, triangle,
sawtooth/inverse, square, exponential rise/fall, logarithmic rise/fall and ADSR.
Geometry/defaults are explicit implementation behavior awaiting Live parity;
blocked official-manual access is not evidence that these presets match Live.

`ShapeSpec` carries the lane-unit range, low/high values, cycles and resolution.
Sine starts low and peaks halfway; triangle is linear; saws run to the opposite
endpoint and restart at each cycle; square uses Hold points at its half-cycle.
Curved ramps use the shared exponential/logarithmic formulas at tension +1.
ADSR uses explicit attack/decay/release fractions in hundredths of a percent and
a normalized sustain level; zero-duration phases create coincident steps. Sine is linearly sampled at the requested resolution; triangle, saws and ramps
retain exact vertices/native curve descriptors regardless of resolution. Cycles are
bounded 1..128 and steps/cycle 2..2048. All times are placed with integer quotient
and remainder, including beyond 2^53. Nonfinite/reversed ranges, unknown shapes,
overlapping ADSR phases and insufficient time resolution are refused.

`prepareShapeInsertion` reads one SQLite snapshot without writing/reserving IDs,
respects an outer read transaction, and resolves fresh positive uint64 point IDs
that avoid every existing identity. It refuses unknown AAUT insertion layouts,
ambiguous identities, wrong data/lane/clip addresses and lane-bound violations.
It replaces points in inclusive [start,end], retaining outside records; the
resulting points determine interpolation across either boundary, with no promise
of unchanged extrapolated sound outside a boundary lacking its own point.
`commitShapeInsertion` checks the original open Store/client and commits with an
explicit expected head, including an expected NULL head. Stale work changes
nothing; exact row absence/bytes are restored in one undo. Callers keep their
own document generation across asynchronous preparation. This adds no UI or
Automation Arm/recording behavior.

The Automation Arm recording foundation is `engine/automation_recording.hpp`:
one `AutomationRecorder` per explicit data/lane/optional-clip target and producer.
Arm defaults on and transport recording off. Manual parameter edits remain on
ParamOps; only manually sourced, explicitly timestamped gestures enter this
capture. Playback, echo and modulation events must not be submitted.

Exactly one producer calls controls/push; the UI queues gate changes to that
producer rather than racing it from another thread. A separate single consumer
calls drain/stats. Times are nonnegative int64 in lane units, never guessed from
drain time. Begin/Value/End preserve double values; ungestured Value begins an
implicit gesture; equal-time samples coalesce to the last value. Disarm/Stop
close the open gesture at the supplied time using the last value. A new Begin
closes the prior gesture at its last timestamp; the caller must delimit loop or
seek boundaries explicitly. Backward/nonfinite input invalidates the gesture.

Producer calls use a fixed SPSC ring and perform no allocation, Store/plugin I/O,
locks or logging. Overflow taints a whole gesture. Only completed healthy gestures
leave drain; rejected data is counted, never silently committed as a partial
curve. The consumer point budget also rejects the whole gesture. Gates and
accepted/dropped/ignored statistics are inspectable, with discarded-gesture
statistics owned by the consumer. Zero ring capacity safely rejects everything.

`prepareRecordedAutomation` uses `prepareAutomationWrite` to resolve fresh point
identities and one native delete/write transaction. Raw input must have zero IDs,
flags/reserved bytes and ordered finite values/tensions/known curves; replacement
uses the captured inclusive time range and preserves exact undo. Document/client
and history-head guards are identical to shape preparation. No schema or new
opcode is needed. This provides engine capture/commit APIs, not automatic wiring
of every host callback or the existing UI Arm button: those producers must supply
correct lane-unit timestamps and serialize controls on their producer thread.
No clip-envelope playback or send-level automation is claimed by recording capture.

Session's document-owner write policy is separate from the SPSC producer gates.
`setAutomationWriteState(armed,recording)` exposes the default on/off policy;
`beginAutomationWrite(lane)` requires both gates and an existing playable strip,
send or device lane. It temporarily excludes that lane from automation binding and
clears its previous ordinary override. Manual parameter/fader ops committed while
that lane is writing do not create an ordinary override. Other lanes retain the
usual override behavior. Re-Enable Automation does not cancel active recording.

The owner closes the producer gesture, drains and commits its captured points,
refreshes Session, and only then calls `finishAutomationWrite(lane,true)` to follow
the new curve. Turning a gate off prevents new writes but does not prematurely
resume old automation while captured data is pending. On capture/commit failure,
`finishAutomationWrite(lane,false)` explicitly leaves a normal manual override.
Deleted/disabled/unrecognized lanes drop stale writing state at rebuild. Unknown
or gated starts and finishing an inactive write are refused. A rebuild failure
returns false while retaining the requested policy for a subsequent owner-side
rebuild retry, as Re-Enable Automation does. These are owner-side
APIs; they introduce no Store calls/allocations into audio callbacks. The UI/host
coordinator must still map timestamps/targets and serialize matching recorder
producer controls; no automatic host callback wiring or measured Live parity is
claimed. No schema or opcode change is required.

Clip-relative `automation_data` now plays as absolute-value overlays on existing
track/device/send lanes. Values remain in the lane's declared normalized/real/enum
domain; this does not invent a relative-modulation mode absent from the format.
The arrangement stream (or default value) remains the fallback outside active
half-open clip placements. Latest audible clip start wins overlap, with higher
clip ID as the tie breaker; ending/muting/deleting the winner exposes the
underlying clip at its ongoing phase, then the arrangement.

Owner-thread compilation reads clip-relative points with their original curves,
content offset and musical loop window. It handles musical/linear placements,
tick/nanosecond envelopes, the pre-loop intro, loops starting inside their window,
and tempo ramps. Native curve phase survives trimming and tempo changes rather
than being renormalized between cropped samples. Nanosecond envelopes use elapsed
seconds plus the musical content offset; while looping, the musical loop phase
maps back through the source-relative tempo clock. All six shared curves and
coincident-point ordering are preserved. Device-event emission includes exact
rounded clip/point/wrap boundaries between the existing cadence ticks. Strip
processing retains its existing control grid and smoothing; both graph widths
read the same immutable envelope values. Transport seeks/wraps use the pure
sample-position lookup, with no callback allocations or Store access.

Compilation is bounded per lane: 1,048,576 native clip points/change boundaries,
16,384 accepted placements, and a corresponding repeat budget. Over-budget or
invalid clip streams are refused whole and named while valid neighbors and
arrangement playback remain. Empty streams do not mask arrangement data. The clip
must belong to the lane owner's track (including nested-device chains). Unknown
clocks, aliases, unsupported owners and loops shorter than one session sample
remain explicitly refused; clip-owned relative gain/modulation semantics are not
claimed. Tempo ramps are integrated as in arrangement playback (TM-TT-01).
No schema/opcode/UI change or measured Live parity claim is introduced.

Send gain automation addresses an existing track-origin `routing` row of kind
`send`, with `owner_kind="routing"`, its row ID as `owner_id`,
`param_ref="gain_db"` and `value_domain="real"` (dB). Other routing parameters,
domains and non-send targets are named and not played. Disabled lanes do not
bind; duplicate gain lanes report first-wins ownership. Arrangement and absolute
clip envelopes use the same compiler as faders; a send's clip must belong to its
source track. The send's second strip stage reads the lane with the existing
control cadence and five-millisecond smoothing at either precision, retaining
the existing silence threshold and +24 dB ceiling. Enable Send and solo remain
gates; source mute, Pre/Post behavior, source automation and track-delay/PDC
remain in the first stage. Graph lifetime holders retain both stages' programs.

For solo reachability, an enabled automated send potentially carries signal if
its arrangement/default or any clip point rises above silence. This conservative
whole-program decision keeps the edge reachable without rebuilding topology or
PDC during playback; actual gain always follows the current curve. An arbitrary
audio destination can therefore remain solo-reachable during a silent section
of a send that is audible elsewhere. A wholly silent lane does not open it.
This policy is explicit implementation behavior, not measured Live parity.

Manual `routing.setGain` changes override only that send's lane, independently of
equal numeric track IDs; Re-Enable resumes its curve. Send lanes participate in
Session's begin/commit/refresh/finish recording policy above, without permanently
overriding recorded manual movement. Changing Enable Send does not override gain.
Existing native lane/point ops supply editing and undo; no schema/new opcode or
UI/host producer wiring is introduced.

### 9.7 Devices, chains, macros

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `pluginRef.register` | e | N | pair `pluginRef.unregister` | P1 |
| `pluginRef.unregister` | e | N | cap | P1 |
| `device.insert` | e | G | pair `device.remove` | P0 |
| `device.remove` | e | G | cap | P0 |
| `device.move` | e | G | sym | P0 |
| `device.setEnabled` | e | S | sym | P0 |
| `device.setParam` | e | S | sym, coalescable | P0 |
| `device.loadState` | e | S | cap | P0 |
| `device.setPreset` | e | S | cap | P1 |
| `device.setExpressionRoute` | e | S | sym | P1 |
| `device.setPanel` | e | N | sym | P0 |
| `device.rename` | e | N | sym | P1 |
| `device.setLatency` | e | G | sym | P0 |
| `chain.create` | e | G | pair `chain.delete` | P1 |
| `chain.delete` | e | G | cap | P1 |
| `chain.reorder` | e | G | sym | P1 |
| `chain.rename` | e | N | sym | P1 |
| `chain.setColor` | e | N | sym | P1 |
| `chain.setZones` | e | S | sym | P2 |
| `chain.setMute` | e | S | sym | P1 |
| `chain.setSolo` | e | S | sym | P1 |
| `chain.setVolume` | e | S | cap `chain.restoreMix` | P1 |
| `chain.setPan` | e | S | cap `chain.restoreMix` | P1 |
| `chain.restoreMix` | e | S | cap | P1 |
| `chain.setDrum` | e | G | sym | P1 |
| `chain.setDrumSend` | e | G | cap | P1 |
| `macro.setValue` | e | S | sym, coalescable | P1 |
| `macro.rename` | e | N | sym | P1 |
| `macro.map` | e | S | pair `macro.unmap` | P1 |
| `macro.unmap` | e | S | cap | P1 |
| `macro.setRange` | e | S | sym | P1 |

SC-308 adds `chain.setColor` for a rack's child chain. Its `id` names the
chain. `color` is a palette index from 0 through 69, or null to clear it.
The inverse restores the previous swatch or absence. The optional row in
`device_chain_colors` requires the staged 1.42 step. A song without the
table still loads the chain and its sound.

A named chain preset in the User Library belongs to its rack type. Recall
appends a chain to a selected rack of that type or inserts a rack to hold
it. One transaction creates the chain and its nested devices with fresh
IDs. The optional `chain.create` fields `muted`, `soloed`, `color`, `keyZone`,
`velZone` and `chainZone` also travel in the inverse of `chain.delete`.
A zone is an array of four bytes in the order in DEV-02. A missing zone
has full range.

SC-304 and DEV-04 add the optional `drum` object to `chain.create`.
The owner must be a Drum Rack with [1.44 storage](format/pending/rack-drums-1.44.md).
The keys are `receive`, `play`, `choke` and `return`. Omitted note fields mean
All Notes, unchanged pitch and no choke. A return has no note fields.
One Drum Rack can have up to six returns.

`chain.setDrum {id,receive?,play?,choke?}` replaces the entire mapping of a
drum chain. Omit all three values to receive All Notes. The two pitches run
from 0 to 127 and the choke group from 1 to 16. A pad swap changes only
these mappings in one batch.

`chain.setDrumSend {id,chain,returnChain,db}` connects a pad to a return in
the same rack. Use `returnTrack` in place of `returnChain` to route a return
to a song return. That destination replaces the rack sum. A send keeps its
source chain. Pass only `id` to remove a send or restore the rack output.
Undo of creation restores the absence of that row.

SC-303 adds `chain.setVolume {id,db}` and `chain.setPan {id,pan}` for
rack-owned chains in the staged [1.43 format](format/pending/rack-chain-mix-1.43.md).
The first edit creates a mix row. Each inverse `chain.restoreMix {id,row?}`
restores the previous pair, removing the row if it was absent. Undo of
`chain.delete` restores the chain mix and switches with its other contents.
`chain.setMute` and `chain.setSolo` keep the original chain flags. Unfolded
tracks and chains belong to the window and have no journal entries.

DEV-03 (SC-304) captures the chain and all affected rows in `contents`
when deleting a chain. Undo passes this image to `chain.create` in the
same transaction. It includes nested devices, their parameters and state
references, zones, routing, mappings and links cleared on surviving rows.
Undo refuses a changed survivor. Redo checks the captured subtree before
removing it again. Older chain operations retain their recorded behaviour.
New child chains require a rack parent. A `device.move` destination must
lead to a track without passing through the moving device.

N7's `ParamOps::uiEvent` emits the existing `device.setParam` requests with
the same first-touch opener and normalization as a plug-in's own edit capture.
Commit each completed gesture's batch as one transaction; unbracketed UI edits
finish on the ordinary drain timer. Session-connected UI input overrides its
device automation lane before gesture completion, without an extra op. Runtime
overrides resume through Session's existing Re-Enable API. The UI and plug-in
captures have separate producers. `docs/ENGINE-UI-PARAM-CAPTURE.md` defines the
commit, lifetime, refusal and delayed-echo contract. No new vocabulary/schema.

N47 delivers successful journal and History mutations to existing live plug-ins
through the Store's owned applied-batch feed. Undo carries actual inverse payloads
in execution order, including the opener's cleared inverse; commit and Redo
carry forwards. Branch switches and snapshot reverts retain both traversal legs.
Observers run after COMMIT. `ParamOps::attachSession` subscribes through the
Session; its ordinary owner drain applies queued receipts before capturing new
edits. A refused live delivery retains its ordered retry position and reports
separately from the already committed SQL result. State bytes and the final
parameter projection for state-touched devices belong to that exact receipt,
so delayed replay does not read a newer transaction's rows. See
[Live parameter replay](ENGINE-PARAM-REPLAY.md) for ownership and admission.

`device.loadState` may carry `undoLiveHash` for the live plug-in state captured
at window opening. The value is a 64-character lowercase BLAKE3 string. Its
bytes must already exist in `state_blobs` or be admitted with the request in
the same transaction. Undo records that hash as `liveHash` in the inverse,
alongside the previous stored `hash` and `hint`. A null stored `hash` clears
the stored row and still allows delivery of `liveHash` to the live instance.
Redo uses the forward `hash`. Existing packets can omit the optional field.

For SC-326, staged with schema 1.46, `device.setPanel` and `device.insert`
accept `axes`, an array of two distinct parameter IDs in X then Y order.
A null entry leaves one axis free. A null field clears both. Without
the field a panel edit retains the assignments except for controls
removed from its list. Undo restores the previous choices. A drag
writes both parameter values in one history step.

Device clipboard (N18): readDeviceCopy(Store&,id), in device_copy.hpp,
returns the device's stored root as a device.insert payload, plus the referenced
plug-in metadata. The clipboard excludes the removal's identity-bound contents.
It is a read on the Store's owner, including
read-only projects: no live plug-in call, state-byte copy or op. Stored params,
state hashes, panel order, expression route, nullable rack kind and remote host
reference are retained. Native order/latency/parameter flags remain signed
64-bit; device.insert accepts optional rackKind and remoteHost (null clears).

Undo of rack removal restores its nested chains, devices, macros, and the
macro mappings that cascaded at removal. It also restores typed child rows
and shared-state references. The clipboard retains the rack's root metadata.

prepareDevicePaste captures an ordered batch with a caller-supplied new ID,
destination chain and optional before-device. It normalizes that chain's
integer ordinals in its existing (ord,id) order, inserts immediately before the
selection (or appends), and captures every move. One undo restores exact prior
ordinals, including legacy ties and large values. Paste checks the copied
plug-in's format/UID/shell identity and remote endpoint identity, so ID reuse
after history changes cannot select a different plug-in or host; labels and
binary relocation remain compatible. commitDevicePaste preserves
the captured expected head, including a null root. Keep the document generation
with an asynchronous result; cross-project state/ref import and nested rack
images are not supplied and return explicit refusals. The reader still exposes
a rack's root metadata and hasNestedChains. Flush pending host edit capture
before reading if the clipboard should include that gesture.

`prepareDevicePasteForTrack(Store&, copy, newId, track)` (N51) appends through
the track's first top-level chain in `(ord,id)` order. If none exists it stages
`chain.create` before `device.insert`, with no preparation writes. Both are one
undoable transaction: Undo removes the new device and its new chain; Redo restores
the same identities. `PreparedDevicePaste::chainId` reports the selected/staged
chain. The existing chain/before-device API retains its insertion behavior.
The track-target packet carries the expected head, source connection, exact
track/chain/device destination guards (including absent sets/identities), and
plug-in-reference row through the common captured submission path. Submit that
packet intact with `commitDevicePaste` or the ordinary journal/submitter;
partial/tampered/appended packets refuse, and an invalid partial offer does not
poison the authentic offer. Same-head external target changes refuse before any
order move or chain write. All owned state/parameters remain the stored clipboard
image; nested-rack and cross-project limitations still apply. The caller refreshes
Session/ProjectView after commit; the window binds the new append API when it
has a track destination without a selected device. Preparation uses the existing
bounded native MAX-id strategy; shared allocator consolidation is the M2 follow-up.


The browser calls prepareBuiltinInsert(store, uid, track, beforeDevice) then
commitBuiltinInsert with its captured expected head. Preparation allocates all
IDs and captures the complete typed plugin_refs row (including future columns
and BLOBs) in pluginRef.register's {id,row}; unregister takes {id} and captures
that full row for its inverse. A used reference cannot be unregistered (FK).
The batch creates a reference/track chain only when absent, orders the device
before the selected device or at the chain end, and commits one undo group.
No scanning, filesystem access or ambient ID allocation occurs in handlers.

N28's prepareSampleAssignment/prepareSampleClear produce ordinary media.import
(or relink) and device.loadState requests as one undo group. The built-in
sample:<slot-id> role stores CBOR content in state_blobs, identified by its
captured hash; no PCM/profile bytes enter the op payload. The first assignment
writes the empty baseline first, so live undo restores the empty slot before
removing the originally absent state row. Existing inverses preserve that role
and format hint exactly. See ENGINE-SAMPLE-SLOTS.md for the window's call path,
rate conversion, missing-file snapshot and immutable-content publication limit.



### 9.8 Routing and mixer

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `return.setSendTap` | e | G | cap | P1 |
| `routing.connect` | e | G | pair `routing.disconnect` | P0 |
| `routing.disconnect` | e | G | cap | P0 |
| `routing.setKeyTap` | e | G | state capture (absent = Post Mixer) | P1 |
| `routing.setGain` | e | S | sym, coalescable | P0 |
| `routing.setPan` | e | S | sym, coalescable | P1 |
| `routing.setPreFader` | e | G | sym | P0 |
| `routing.setSendTap` | e | G | cap, sym | P1 |
| `routing.setEnabled` | e | S | sym | P0 |
| `routing.setTrackAudioInput` | e | G | cap | P1 |
| `routing.setTrackAudioOutputMode` | e | G | cap | P1 |
| `routing.reorder` | e | S | sym | P1 |
| `mixer.setVolume` | e | S | sym, coalescable | P0 |
| `mixer.setPan` | e | S | sym, coalescable | P0 |
| `mixer.setPanMode` | e | S | cap, sym | P1 |
| `mixer.setPanLeft` | e | S | cap, sym, coalescable | P1 |
| `mixer.setPanRight` | e | S | cap, sym, coalescable | P1 |
| `mixer.setWidth` | e | S | sym, coalescable | P2 |
| `mixer.setInputGain` | e | S | sym, coalescable | P1 |
| `mixer.setPhaseInvert` | e | S | sym | P1 |
| `mixer.setDelay` | e | G | sym, coalescable | P1 |
| `group.setSumming` | e | G | sym | P1 |
| `group.setSummingFlavor` | e | G | sym | P1 |
| `group.setSummingDrive` | e | S | sym, coalescable | P1 |
| `mixer.setPanLaw` | e | S | sym | P2 |
| `mixer.setVcaGroup` | e | S | sym | P2 |

N12: `mixer.setPanMode {id,mode}` selects `"stereo"` or `"split"` on an
existing mixer strip. `mixer.setPanLeft {id,pan}` and
`mixer.setPanRight {id,pan}` position each input of the stereo pair, finite
-1..+1. Values persist while dormant in the other mode; existing `mixer.setPan`
is dormant in split mode. The optional additive settings row starts at stereo,
left -1, right +1. Inverses capture prior scalar values and first-touch absence
(`_erase`); mode inverses use `_restore` to retain an unknown future mode exactly.
Those bookkeeping fields are for replay, not window controls. All updates retain
unrelated settings columns. Refresh Session and Snapshot after committing. Track
lanes `panLeft` and `panRight` use real -1..+1 units and the existing override /
Re-Enable Automation path. The window does not implement the panning matrix.

`return.setSendTap {id, pre}` is one return-owned Pre/Post choice (ADR-0203 d3).
`return.setSendTap {id, click: true}` is the physical switch. A mixed return
chooses Post first. A uniform return toggles its setting. The click clears
individual tap overrides on every incoming send, including disabled sends,
and captures their complete rows in the same Undo step.
It persists with zero sends and changes the inherited tap in one undo step.
`routing.connect` accepts optional `midiPort` and `midiChannel` together for
an external MIDI destination on a MIDI or instrument track. Use `dstKind`
`hw_out`, `dst` 0 and `kind` `main`. Disconnect and Undo preserve the
port identifier and its selected channel. Minor 1.28 also allows paired
`mpeZone` (`lower` or `upper`) and `mpeMembers` (1–15) on the same hardware route.

`routing.setTrackAudioInput {id, source, tap, device?, output?}` requires
minor 1.31 (`track_inputs`). The input comes from another track at `pre_fx`,
`post_fx`, or `post_mixer`, or from one output of a hosted instrument on it:
`plugin_output` with `device` and `output`, the VST3 output bus index or the
CLAP output port id (ADR-0292).
Clearing the source restores the track's usual input. The tap is used for
recording and is captured before playback is suppressed on the receiver.
Moving a hosted instrument off its source track, or into a rack chain, clears
the Audio From that names it in the same Undo step. A bare `device.move` that
would leave such a route behind is refused. A Browser import of a
whole song keeps the Audio From and MIDI To between the tracks it brings and
clears only those whose source stays behind. Bounce to New Track with the
mixer copies the Audio To mode. Flatten refuses while an Audio From hears the
track's Pre FX. Bounce in Place refuses while a plug-in output is heard on
Monitor In. Bounce in Place and Flatten remove or switch off the track's
devices, so both refuse while another track hears one of its plug-in outputs.
A route that would close a feedback loop is refused and nothing changes: the
receiver may not hear a track that already hears it, through another Audio
From, its group, a send, a device key, a drum return send or MIDI To.

`routing.setTrackAudioOutputMode {id, mode, ref?}` requires minor 1.31
(`track_outputs`). Only `ext_out` requires and accepts `ref`, a physical
`ext:stereo:L` pair or `ext:mono:N` channel (SPEC §6.7, SC-615). Both `ext_out`
and `sends_only` bypass the saved direct route. Sends, sidechain keys and
hardware MIDI keep their routes. `normal` removes the optional row and
restores the direct route. It is refused when that route would close a
feedback loop, judged on the whole commit (below). Undo restores the prior
mode and reference.

Other edits can close a loop through an Audio From too. These ops refuse it
with a sentence and change nothing:

- `routing.setTrackAudioInput` (above).
- `track.setParent`: a track moved into a group it hears. The window's drag
  into a group commits the same op.
- `routing.connect`: a main route or send between two tracks, and a device
  key (`kind` `sidechain`) from a track.
- `routing.setEnabled` switching a main route or a key on: it adds its edge.
- `routing.setMidiTrackOutput`.

Each of these is checked on the song it leaves, so the order of a batch can
matter for them.

Removing a route, or switching one off, can also close a loop: a track's main
route gone brings back its edge into its group or the Main, and any route gone
can let a send the plan had dropped play again. A track's output back to
Normal brings back its edge into its group, or a main route that Sends Only or
Ext. Out bypassed. `routing.disconnect`, `routing.setEnabled` switching off
and `routing.setTrackAudioOutputMode` back to `normal` are judged on the whole
commit instead, since a later op of it may route the track elsewhere. The
window's Audio To switches the mode back to Normal and removes the old route,
then connects the new one. So a grouped track that hears its group can still
move from the Main, Sends Only or Ext. Out to another track in one edit. Such
a commit is refused with the sentence of its first such op whose track is on
the new loop: "This route would create a feedback loop." for a route (its
source track), "This output would create a routing loop." for the mode. When
another op closed the loop, the sentence is "This edit would create a
feedback loop." The mode back to Normal is judged even in a song with no
Audio From, since its bypassed route can close a loop of main routes alone.
An agent's preview asks the same question as Apply, so the review shows the
same refusal with the same sentence.

The journal asks for the whole commit whenever it holds an op that can move
an edge: a `routing.*` op, `track.create`, `track.delete`, `track.setParent`,
`device.insert`, `device.remove`, `device.move`, `chain.create`,
`chain.delete`, `chain.setDrum` or `chain.setDrumSend`. So a deleted track
whose sender would play into a group it hears, a keyed device moved onto a
track that hears the key's source, a track or a device brought back with an
Audio From in its rows, and a batch whose steps each pass alone are refused
with "This edit would create a feedback loop." In a song with no Audio From
yet, the journal asks only when the commit stored one.

No other op an agent can commit adds or brings back an edge the count takes.
`track.setKind` turns only an empty audio track into a MIDI track or back,
both one kind of node, after its routes are cleared. `track.reorder`,
`track.setFreeze`, `group.setFreezeScope` and `device.setEnabled` leave the
count as it is: it takes every track in id order, frozen or not, and every key
whatever its device does. The send tap ops change a tap, and every tap counts
the same. `track.setInput` names an external input or Resampling, which records
the Main's output, and the plan joins no edge for either. A paste, a duplicate and a library track are
`track.create` with contents. Undo and Redo are not checked: each returns to a
state the song has held.

The count takes device keys and drum return sends, which the realiser joins
before any Audio From. A key counts as entering its whole track: the keyed
device may be the instrument that a `pre_fx` tap follows, and the song does
not say which devices play notes. So a track that keys a device on another
track may not hear that track at any tap. A plug-in output tap counts as the
end of its track. Keys alone that go round, with no Audio From, are left to
the realiser as before, and a song without an Audio From is checked as
before. The window offers in Audio From and Audio To only what the ops take.

An edit adds a loop when it puts a track on one that was not on one before. A
song that already holds a loop, from an older or edited file, still takes
every edit that adds none, and the edit that clears it; a second loop
elsewhere is refused.

Ordinary new routing.connect sends inherit an explicit choice on their return.
A conflicting new per-edge routing.setPreFader edit refuses; the same value is
allowed. Historical scalar payloads retain their old apply semantics. Absent
preferences preserve legacy row taps and expose uniform or mixed state; no
migration rewrites existing audio. A producer for a new send captures the
uniform legacy choice as literal ops before creating it.

`routing.setSendTap {id, tap}` chooses `pre_fx`, `post_fx`, or `post_mixer`
for one send (ADR-0245 d10). Omit `tap` to inherit the return's setting again.
The inverse restores the prior tap or inheritance. An explicit change to the
return default with `pre` preserves individual choices. The snapshot marks unequal
effective taps as mixed.

A return inside a group accepts sends from descendants of that group. Its
output joins those descendants before the group's devices. Moving a track or
subgroup out removes any sends it loses access to, with the rows and their
taps captured in the same undo step. Group-copy producers append
`copyGroupSendRequests` after the cloned track ops in one transaction so
internal sends target the copied returns.

Its captured inverse uses internal optional restore {current, target}, each with
nullable choice and ordered incoming {id, pre} values. It checks current flags,
choice presence and edge set before writing. Restores update only tap columns,
never replace rows, so unrelated/future metadata remains in place. Undo of a new
preference restores absence. All writes belong to the journal transaction.

routing.disconnect now captures its full typed row into optional routing.connect
row metadata, including gain, pan, ordinal, enable, origin, channel-map BLOB and
future columns. Captured reconnects restore the raw row exactly and bypass tap
inheritance. Old six-field inverse payloads remain accepted. No UI state or
application settings enters a payload.

### 9.9 Markers, arranger, snapshots

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `marker.create` | e | S | pair `marker.delete` | P1 |
| `marker.delete` | e | S | cap | P1 |
| `marker.move` | e | S | sym, coalescable | P1 |
| `marker.rename` | e | S | sym | P1 |
| `marker.setColor` | e | S | cap | P1 |
| `marker.resize` | e | S | cap | P1 |
| `marker.setNote` | e | S | cap | P1 |
| `marker.setPrompt` | e | S | cap | P1 |
| `arranger.createSection` | e | N | pair `deleteSection` | P2 |
| `arranger.deleteSection` | e | N | cap | P2 |
| `arranger.resizeSection` | e | N | sym | P2 |
| `arranger.reorderChain` | e | N | sym | P2 |
| `arranger.setRepeats` | e | N | sym | P2 |
| `snapshot.create` | e | N | pair `snapshot.delete` | P2 |
| `snapshot.recall` | e | S | cap | P2 |
| `snapshot.delete` | e | N | cap | P2 |
| `snapshot.rename` | e | N | sym | P2 |

`marker.create {id,pos,time_base?,name?,kind?,length?,color?,note?,prompt?}`
creates a locator or cycle marker. Time base defaults to musical (0, ticks),
linear (1) uses nanoseconds. `pos` and `length` stay in that base's units.
Kinds are position (default), cycle, chapter and sync. A supplied length defaults
the kind to cycle. Cycles require positive length. `marker.move {id,pos}` keeps
its base, and `marker.resize {id,length}` resizes cycles. New positions are
nonnegative and a cycle end must be within the same range, up to 2^50 musical
ticks or the maximum signed 64-bit nanosecond value. History can replay marker
positions saved by older versions. `marker.rename {id,name}`
and `marker.setColor {id,color?}` edit identity/colour (omit colour to clear;
otherwise a Live palette index 0..69). Notes/prompts use `{id,text}`, including
an empty string to clear. Prompts are literal stored data, never executed here.
All changes rebuild the immutable marker snapshot, without rebuilding audio.

Delete's inverse captures the complete marker and optional `marker_details` row,
including unknown columns and typed BLOBs. It never overwrites an existing id.
Colour/resize inverse updates the row in place, retaining child rows; note/prompt
undo restores details presence and values. A batch shares one undo transaction,
and a later error rolls back rows and audit data together.

### 9.10 Media

**Retrospective audio memory (ADR-0132 d9).** `engine/audio_memory.hpp`
provides one `AudioMemory(inputId, sampleRate, channels, seconds=30)` per physical
input that may be captured. This is separate from transport recording. Exactly
one producer serializes `setListening(armed,monitored)` and `push(planarInput,
frames,firstStreamSample)`; UI gate changes must be queued to that producer.
The driver clock is explicit and independent of playhead seeks/loops. Either
gate keeps memory listening; switching between armed and monitored preserves
continuity. Switching listening on/off clears the logical retained history.
Discontinuities, clock restarts and rejected input begin a new epoch, so the
latest capture is always a contiguous suffix rather than spliced unrelated audio.

Storage is allocated before callbacks, with a 256 MiB per-input cap; invalid
identity/format/duration is refused at construction. Default stereo 48 kHz holds
11.52 MB of float sample payload plus chunk metadata and one spare chunk. The
latest configured duration is retained exactly, including irregular callbacks
and callbacks larger than the ring. Null input channels mean digital silence.
Counts/timestamps that overflow, negative values and callbacks over 1,048,576
frames are rejected and counted; zero frames is a no-op. The source is the
physical driver's float input, not a narrowed internal double graph bus.

The document owner calls `snapshot(output,error)` off callback. It returns an
immutable interleaved copy with input ID, epoch, first stream sample, format and
frames. Float bits, including signed zero/NaN payloads and above-unity samples,
are preserved without normalization, quantization or dither. The existing Float32
WAV writer can persist it on the owner before `media::prepareImport` below.
Chunk ownership prevents concurrent sample access: the producer never waits for
a reader, instead dropping/counting a pinned segment and starting fresh history.
Snapshots that encounter in-flight/overwritten chunks fail explicitly with empty
output; callers may retry. Producer gates/copies allocate, lock and perform file
I/O nowhere. Snapshotting, persistence and import are owner work. This API does
not automatically attach physical inputs, wire a Capture UI command, materialize
an undoable clip, infer MIDI tempo, or claim Live parity; those are subsequent
Capture integration work. No new opcode/schema is needed for the RAM buffer.

**Retrospective audio memory (ADR-0132 d9).** `engine/audio_memory.hpp`
provides one `AudioMemory(inputId, sampleRate, channels, seconds=30)` per physical
input that may be captured. This is separate from transport recording. Exactly
one producer serializes `setListening(armed,monitored)` and `push(planarInput,
frames,firstStreamSample)`; UI gate changes must be queued to that producer.
The driver clock is explicit and independent of playhead seeks/loops. Either
gate keeps memory listening; switching between armed and monitored preserves
continuity. Switching listening on/off clears the logical retained history.
Discontinuities, clock restarts and rejected input begin a new epoch, so the
latest capture is always a contiguous suffix rather than spliced unrelated audio.

Storage is allocated before callbacks, with a 256 MiB per-input cap; invalid
identity/format/duration is refused at construction. Default stereo 48 kHz holds
11.52 MB of float sample payload plus chunk metadata and one spare chunk. The
latest configured duration is retained exactly, including irregular callbacks
and callbacks larger than the ring. Null input channels mean digital silence.
Counts/timestamps that overflow, negative values and callbacks over 1,048,576
frames are rejected and counted; zero frames is a no-op. The source is the
physical driver's float input, not a narrowed internal double graph bus.

The document owner calls `snapshot(output,error)` off callback. It returns an
immutable interleaved copy with input ID, epoch, first stream sample, format and
frames. Float bits, including signed zero/NaN payloads and above-unity samples,
are preserved without normalization, quantization or dither. The existing Float32
WAV writer can persist it on the owner before `media::prepareImport` below.
Chunk ownership prevents concurrent sample access: the producer never waits for
a reader, instead dropping/counting a pinned segment and starting fresh history.
Snapshots that encounter in-flight/overwritten chunks fail explicitly with empty
output; callers may retry. Producer gates/copies allocate, lock and perform file
I/O nowhere. Snapshotting, persistence and import are owner work. This API does
not automatically attach physical inputs, wire a Capture UI command, infer MIDI
tempo, or claim Live parity. No new opcode/schema is needed for the RAM buffer.

`recording::captureMemory(store,snapshot,track,timelineStartSample,workFolder)`
materializes a valid snapshot as a private bit-preserving Float32 WAV take,
resolving this open project's identity. Timeline placement is explicit and
independent of the input stream timestamp. Then use the existing
`recording::prepareCommit` / `recording::commit` path to publish owned media and
create/attach the playing clip in one native undo step. Preparation and commit
require the same still-open Store handle/client plus the captured journal head;
a different/reopened connection requires fresh preparation. Caller document
generation remains necessary across async work. Failed/stale commits preserve
the private PCM for retry; failed materialization removes only its own work.
Callbacks are refused before file/database access. This reuses N20's publication,
dedup, rollback and exact sample-boundary musical placement rather than introducing
another asset/journal path. See ENGINE-AUDIO-RECORDING.md for recovery and limits.

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `media.import` | e | N | pair `media.unlink` | P0 |
| `media.unlink` | e | N | cap | P1 |
| `media.relink` | e | S | sym | P1 |
| ~~`media.embed`~~ | — | — | retired, ADR-0127 | — |
| ~~`media.extract`~~ | — | — | retired, ADR-0127 | — |
| `media.setName` | e | N | sym | P2 |

**Implemented media payloads (ADR-0143).** Path-taking callers use
`media::importMedia(store, path, id, importedUtc)` and
`media::relinkMedia(store, id, path)`. Relative input paths are relative to the
`.adi` folder. These APIs hash the file before submitting a captured payload;
the journal handlers never re-read files on undo, redo or replay. Duplicate
content returns the existing media id without logging a duplicate import.

**Import-to-clip (N5).** Call `media::prepareImport(store, path, mediaId,
importedUtc, request)` off the audio thread. It captures without changing project
rows/history. `result.audio` supplies source `sampleRate`, `channels`, `frames`,
including for deduplicated media. Append the captured request when its
`opType` is nonempty, and use `result.mediaId`. A reused id (`existing=true`)
usually needs no op; missing/stale paths instead produce a captured
`media.relink` so the imported clip can play from the matching file.
Append `clip.create` and `clip.attachAudio`, then commit the entire request list
once. A failure rolls back media, clip and attachment together. Undo removes
these rows in reverse order; Redo uses captured payloads without reading files.
Existing deduplicated rows keep their stored metadata; capture still supplies
current source dimensions to the caller.

**Audio input recording (N20).** Session::startRecording captures selected
AudioIo inputs into worker-owned WAV files. After stop/acknowledgment and owner
poll, recording::prepareCommit(store, AudioRecordingResult, ClipIds[]) captures
one media/import-or-relink + clip/create + audio/attach batch for the whole
pass; recording::commit applies it as one native undo step. No new opcode or
schema is required. Head, source-project, sample-boundary, file-hash and
publication guards preserve a take for retry on failure. Replay/redo use the
captured rows, never the recorder. See ENGINE-AUDIO-RECORDING.md for the caller's
document-generation/driver contracts, publication ownership and initial linear,
raw-input scope; per-device channel configuration remains win/window work.

`clip.attachAudio {id, media, frames}` attaches source frames `[0,frames)` to
an existing audio clip, with Warp off and all audio properties at defaults.
`frames` must be positive and within the media's frame count when known. Missing
media/clip, a non-audio clip or an existing attachment is refused.
`clip.detachAudio {id}` captures the attachment as its inverse. It refuses
edited source windows, warp, pitch/formant, reverse or channel mode so removal
cannot lose those edits. Neither op reads a file. The UI supplies explicit clip
position/length through `clip.create`; attachment frames are at the immutable
source rate, not the project rate (SPEC §4.3).

`clip.delete` now captures an existing audio attachment in the optional `audio`
object of its inverse `clip.create` payload. That object contains exactly the
`audio_clips` columns other than `clip_id`, including nullable warp-marker bytes
as an array. Recreating the clip restores that row in the same transaction;
deleting and undoing an imported clip therefore preserves its playable content.
The optional decode-cache argument to `prepareImport` lets a worker supply its
configured cache; otherwise the process cache is used. A temporary pin is
released when metadata capture ends.

- `media.import`: `{id, row}`. `row` contains exactly `hash_blake3`, `orig_name`,
  `rel_path`, `abs_path_hint`, `sample_rate`, `channels`, `frames`, `duration_ns`,
  `format`, `bit_depth`, `size_bytes`, `missing`, `imported_utc`, `peaks`.
  Hash is 64 lowercase hexadecimal digits. Text: hash/name/format (non-null),
  paths (nullable). Integer metadata is nullable except `missing` (0 or 1).
  Peaks is a nullable byte array. Fresh import captures file size and the
  caller's timestamp. Recognized audio also captures source rate, channels,
  decoded frame count, duration and detected format; native PCM/Float32 WAVs
  also capture bit depth. Non-audio retains nullable audio metadata and an empty
  format. Known corrupt/unsupported audio fails capture.
  `embedded` is always 0 and cannot be supplied. Inverse: `media.unlink {id}`.
- `media.unlink`: `{id}`. Captures every above column, including nulls and
  peaks, into its inverse `media.import`. Never deletes a disk file. Refuses
  embedded/chunk-backed rows and rows still used by audio clips or frozen
  tracks, so undo cannot lose a cascading reference or legacy bytes.
- `media.relink`: `{id, hash, paths: {rel_path, abs_path_hint, missing}}`.
  Hash must equal the row's identity; the path-taking API verifies the new
  file's BLAKE3. Captures the old three location fields as a symmetric inverse.
  Moving/renaming content does not allocate a new media id.

`media::relinkMediaBatch` accepts an owner-side selection of media ids and
candidate paths. It verifies every candidate's BLAKE3 before submitting the
ordinary `media.relink` requests in one journal transaction. A mismatch,
unreadable file, unknown or embedded media id, duplicate id, empty selection,
read-only project or journal failure changes no selected media location. One
Undo restores every old location; Redo replays the captured locations without
filesystem reads. The existing single-file `relinkMedia` uses the same path.
Clip attachments, content identities and source metadata remain unchanged.

This is the atomic publication part of TM-MD-03 for caller-selected exact
matches. Automatic discovery/ranking, `resolveSession`, `searchMissing`,
playback hash verification and its metadata memo, explicit Offline state and
different-content Replace remain separate work. Verification does not lock
external files against changes after capture; it is not a playback integrity
guarantee.

`adi_tool extract-media` is legacy maintenance, not the retired embedding op.
`collect-export` snapshots and relocates a copy, never the original. These
commands do not invent schema migrations or rewrite historical op payloads.

### 9.11 Transport, hardware, extensions

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `cue.setMode` | t | G | — | P1 |
| `cue.setOutput` | t | S | — | P1 |
| `cue.setVolume` | t | S | — | P1 |
| `cue.setTrack` | t | G | — | P1 |
| `cue.setReference` | t | G | — | P1 |
| `mixer.setMainOutput` | t | S | — | P1 |
| `mixer.setSoloInPlace` | t | G | — | P1 |
| `transport.play` | t | N | — | P0 |
| `transport.stop` | t | N | — | P0 |
| `transport.seek` | t | N | — | P0 |
| `transport.setLoop` | t | S | — | P0 |
| `arranger.setLoopRange` | e | S | cap | P0 |
| `transport.setLoopEnabled` | t | S | — | P0 |
| `transport.setRecord` | t | G | — | P0 |
| `transport.setMetronome` | t | S | — | P1 |
| `transport.setCountIn` | t | S | — | P1 |
| `transport.setLaunchQuantization` | t | S | — | P1 |
| `transport.setSongStart` | t | S | — | P1 |
| `controller.bind` | e | N | cap | P1 |
| `controller.unbind` | e | N | pair `controller.bind` | P1 |
| `controller.map` | h | N | pair `controller.unmap` | P2 |
| `controller.unmap` | h | N | cap | P2 |
| `controller.setRange` | h | N | sym | P2 |
| `controller.setTakeover` | h | N | sym | P2 |
| `extension.write` | e | N | cap | P1 |
| `extension.delete` | e | N | cap | P1 |

Cue controls are saved performance commands in Transport scope, not undo steps:
`cue.setMode {on}` selects Solo/Cue; `cue.setTrack {id,on}` changes the Cue selection
without editing a track's stored solo flag. `cue.setOutput {first}` selects a
zero-based stereo pair (even 0..62); `cue.setVolume {db}` accepts -150..+6 dB.
`cue.changeVolume {db}` uses the same range and captures the previous value for
Undo when a focused value control is reset, stepped, or edited by typing.
`mixer.setMainOutput {first}` selects Main's stereo pair using the same numbering.
From minor 1.31 both also take `output_ref`, `ext:stereo:L` or `ext:mono:N`
(ADR-0291, SPEC §8.4); an older song opened read-only keeps `first`.
`cue.setReference {on,id?}` selects/engages exclusive reference audition. Omitted
id retains the target (or the native reference role when present). Invalid or
non-audio/Main targets fail. `mixer.setSoloInPlace {on}` controls return audibility
in Solo mode. The caller refreshes ProjectView and Session after success.

Cue is Post FX / pre-fader listening, including muted tracks. Reference audition
keeps its source's volume/pan automation, ignores its Main mute, and bypasses Main
and parent effects/faders with a 5 ms complementary swap. It reaches monitor and
Cue Out; normal Cue selections and clicks are suppressed during the exclusive
swap. Cue Volume scales both. Declaring an audition target alone does not change
its ordinary Main route: the native `tracks.role='reference'` designates the
permanently excluded project reference, once that format field exists (N38).
Offline `performanceState=false` ignores Cue/selection/swap but retains native
project-role exclusion and normal stored solo/mute behavior.

`arranger.setLoopRange {start, end}` sets the Arrangement loop and punch positions
in one Undo step (ADR-0269 d9). Bounds are musical ticks with `0 <= start < end`.
`transport.setLoopEnabled {on}` and `transport.setPunch {in, out}` save switches
independently of those positions and stay outside Undo. The default brace spans
four 4/4 bars from zero. The legacy `transport.setLoop {on, start?, end?}` still
accepts a combined change outside Undo. Omitted bounds keep the current brace.
`transport.setMetronome {on}` and `transport.setMetronomeOptions {recordingOnly?,
rhythm?, eighthNotes?, sound?, levelDb?}` stay outside Undo. `rhythm` uses the project
format’s beat-division codes. Older callers can set `eighthNotes` for 1/8 or Auto. `transport.setMetronomeLevel
{levelDb}` captures the previous click level for Undo. Both level writers accept
-70 to +12 dB, with 0 dB as the default. Each beat latches the click's sound,
gain and decay. A failed batch rolls back
session metadata along with its ops. The Snapshot impact refreshes ProjectView
and Session. Session applies loop changes on the driver at the next callback
and renders the metronome only while playing, aligned to the graph's actual
compensated output latency, including loop wraps. Default output is the first stereo
pair, outside Main's device/fader chain; N23 routes it through Cue Out/volume. Offline
export/analysis sets `SessionSpec::performanceState=false` so saved monitoring
loop/click choices do not change rendered material.

`transport.setCountIn {bars}` saves one of `0` (None), `1`, `2`, `4`.
`transport.setLaunchQuantization {code}` saves Global Quantization in
`session_state` outside Undo. Codes 0–13 are None, 8 Bars, 4 Bars, 2 Bars,
1 Bar, 1/2, 1/2T, 1/4, 1/4T, 1/8, 1/8T, 1/16, 1/16T and 1/32. The
default is 1 Bar. The driver reads the setting from its pinned timing generation.
`transport.setSongStart {on, start?}` saves a nonnegative musical tick when on;
`on:false` clears the override. Both use session metadata, Snapshot impact and
the same ephemeral/audit/batch-rollback rules as loop/click. A missing song start
uses the insert marker or active time selection supplied by the caller.

The driver calls `Session::RenderBlock::startPlayback(insertMarkerTick, recording)`
between slices using its pinned generation. The saved song start wins over that
fallback. Ordinary Play starts immediately; only a record start uses Count-In.
Prepare the armed recorder on the owner before the driver command. During the
lead-in the timeline is held, input monitoring runs and no clip/recording timeline
advances. Count-In clicks use the launch's effective tempo and meter, through
Cue Out/volume, even when the ordinary metronome is off. The callback splits at
the exact launch sample, preserving the suffix's input/output pointers and
physical stream timestamp. No lead-in audio is written to a take. Stop, explicit
Play, locate, a device format change or a device stop (`Session::release`) cancels
the pending lead-in. Direct
`transport().locate/play` is the explicit-seek path and bypasses default-start
policy; the window must marshal these commands to the driver, not mutate it
concurrently. Offline `performanceState=false` ignores both saved start choices.
The count-in split supports64 physical input channels (the recorder's existing
limit) and output widths through `max(64, SessionSpec::channels)`; an invalid
slice format refuses before rendering either half. The UI binding and measured
Live count-in/punch behavior remain separate from this native start contract.

`controller.bind` (ADR-0195 d3) takes `{id, binding}`; binding names all
14 non-id columns of `controller_maps`, including explicit nulls. It inserts
or replaces that project row and captures the previous row for one-step undo.
An explicit null binding clears the row (the inverse of first Learn).
`controller.unbind {id}` captures the complete removed row. Both replay only
resolved data; neither reads machine settings. Learn resolves an automation
lane to its owner and parameter, requires the port Remote role, and refuses
the current Focus Dial CC before constructing an op. Runtime dispatch checks
the live reservation first; a project binding that collides is reported as
shadowed and cannot fire. Hardware-scope map/unmap remain separate planned ops.

N10 controller Learn can address a mixer control before it has an automation
lane: learnControllerTarget(bindingId, kind, targetId, paramRef, sourceCC,
observedValues, policy, error) returns one resolved controller.bind request.
It never creates a lane or reads a project, device or app setting. The existing
lane-based learnController resolves its owner/param_ref and calls the same
producer. Remote permission, Focus Dial reservation, source/channel/CC,
absolute/relative detection and takeover use that explicit policy snapshot.
Native target kinds and positive IDs are validated by the producer; the commit
also verifies current target existence. A caller running an asynchronous Learn
session must keep its document generation and expected-head guard, as for other
producers. The op payload stays unchanged: captured binding fields only, no
machine policy or display-name resolution during replay. No schema/opcode change.

SC-59 uses the same binding for MIDI Map Mode. A Note On with positive velocity
learns a toggle. A note and a CC with the same port, channel and number are
distinct sources. The Focus Dial reserves only its CC. For MIDI notes and CCs,
the Mapping Browser writes normalized endpoints. A range with the first endpoint
above the second in 0..1 means Invert Range. For a switch the endpoints delimit
the on interval of its controller. Other controls use their automation travel
(including fader taper). Only the final parameter value is committed for a turn.
The port queue, pickup position and current Learn selection stay out of the song.

### 9.12 Info Text and remarks (ADR-0228, ADR-0131)

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `info.setText` | e | S | sym | P1 |
| `remark.add` | e | N | pair `remark.remove` | P2 |
| `remark.edit` | e | N | sym | P2 |
| `remark.resolve` | e | N | sym | P2 |
| `remark.remove` | e | N | cap | P2 |

`info.setText {kind,id,text}` (SC-367, staged 1.41) edits a track, clip,
device or rack chain. Empty text clears the note. Undo retains its row id.
The note belongs to the object and stays separate from remarks.

A remark is project data, so it is edited through ops and undoes like anything
else (ADR-0131 d2). Payloads, all keys permanent:

- `remark.add {id, kind, target, param?, author, detail?, text, created, resolved?}`
  — `kind` is `track`, `clip` or `device`; `param` names a device parameter and
  is legal only when `kind` is `device`; `author` is `user` or `agent`.
- `remark.edit {id, text}` · `remark.resolve {id, resolved}` · `remark.remove {id}`.

A remark keeps its weak target ID when a track, clip or device is deleted.
Owner-side producers allocate those row IDs with `RowIds::next`, which includes
remark targets in the read snapshot. Use one allocator per edit and submit
the literal IDs with the head from that same snapshot. Undo, Redo and stored
baseline navigation restore material and anchors together. A note ID belongs
to its clip's note stream. Use the guarded note edit path for changes prepared
from a snapshot. An automation range's `record_index` locates a record in its
own data stream.

Two §7 points specific to remarks:

- **`created` is in the payload.** The handler never reads a clock; the caller
  stamps the time once, and a replay writes the same row.
- **`author` is in the payload, and `ops.actor` is not consulted.** A handler
  cannot see who submitted it (§7.2: who ran an op must not change what it did).
  The agent's tool layer therefore **MUST** always send `author: "agent"` — the rule
  that lets a human tell who wrote what (ADR-0131 d3) is enforced where the
  agent's requests are built, not in the handler.

### 9.13 Session scenes and clip slots

| Op | S | E | Inv | P |
|---|---|---|---|---|
| `scene.create` | e | G | cap | P2 |
| `scene.delete` | e | G | cap | P2 |
| `scene.reorder` | e | G | cap | P2 |
| `scene.rename` | e | G | cap | P2 |
| `scene.setTempo` | e | G | cap | P2 |
| `scene.setSignature` | e | G | cap | P2 |
| `scene.setEnabled` | e | G | cap | P2 |
| `session.setSlotClip` | e | G | cap | P2 |
| `session.clearSlot` | e | G | cap | P2 |
| `session.setStopButton` | e | G | cap | P2 |
| `session.setLaunchMode` | e | G | cap | P2 |
| `session.setLaunchQuant` | e | G | cap | P2 |
| `session.setLaunchSettings` | e | G | cap | P2 |
| `session.setFollowAction` | e | G | cap | P2 |
| `session.launchClip` | s | N | — | P2 |
| `session.launchScene` | s | N | — | P2 |
| `session.stopTrack` | s | N | — | P2 |
| `session.stopAll` | s | N | — | P2 |
| `session.cancelSceneLaunch` | s | N | — | P2 |
| `session.backToArrangement` | s | N | — | P2 |
| `session.setFollowActionsEnabled` | s | S | — | P2 |
| `session.setTrackArm` | s | G | — | P0 |
| `session.clearTrackArmOverrides` | s | G | — | P0 |
| `capture.sessionPerformance` | e | G | cap | P2 |

`session.setTrackArm {id, armed}` saves a manual Arm switch outside Undo.
First-instrument Exclusive Arm and Bounce in Place include
`session.clearTrackArmOverrides {id, armed, exclusive?}` in the same transaction
as their authored edits. This clears active manual settings that oppose the
intended authored Arm state. Exclusive mode also clears opposing manual arms
on the other tracks. Undo and Redo replay the authored changes and leave later
manual choices in place.

- `scene.create {id, ord, name?, color?}` inserts at an explicit order.
  `scene.delete {id}` removes the scene and its slots.
  `scene.reorder {scenes}` supplies the complete ordered list of scene IDs.
  `scene.rename {id, name}` sets its name.
- `scene.setTempo {id, bpm}` and `scene.setSignature {id, numerator, denominator}`
  set the scene values. `scene.setEnabled {id, tempo?, signature?}` changes one
  or both enable flags. A disabled value is retained.
- `session.setSlotClip {track, scene, clip}` assigns a same-track clip to a
  slot. Its Arrangement placement is captured for Undo.
  `session.clearSlot {track, scene}` removes the occupied clip and retains
  the slot's Stop-button choice. `session.setStopButton {track, scene, on}`
  sets that choice. A missing row means an empty slot with Stop.
- `session.setLaunchMode {clip, mode}` uses Trigger 0, Gate 1, Toggle 2 or
  Repeat 3. `session.setLaunchQuant {clip, quant}` uses Global 0 and the
  fourteen explicit transport codes offset by one.
  `session.setLaunchSettings {clip, legato?, velocity?, fade?, ram?}` edits the
  supplied fields. Velocity amount is normalized from 0 to 1.
- `session.setFollowAction {clip?, scene?, enabled, duration, actionA, jumpA?,
  actionB, jumpB?, chanceB, linked?, loops?}` targets exactly one clip or scene.
  Duration uses ticks and Chance B is a percentage. Jump carries a literal
  scene ID. Linked timing and loop counts belong to clips.

The launcher accepts `session.launchClip {track, scene, clip, incarnation,
release?, velocity?}`, `session.launchScene {scene, incarnation, velocity?}`,
`session.stopTrack {track, incarnation}`, `session.stopAll {incarnation}`,
`session.cancelSceneLaunch {scene, incarnation}` and
`session.backToArrangement {track?, incarnation}`. An absent track in the last
command covers every track. A gesture carries literal IDs and one live
incarnation. The driver validates the whole gesture against its pinned
generation. An owner can dispatch directly or deliver the committed audit batch
as one gesture. A live Session with persisted slots subscribes to its Store's
committed batches. The journal retains the commands outside the Undo head.
For an enabled tempo or signature, the owner prepares the scene and its
effective clock together for a Global boundary. A clock-bearing scene
launch or cancellation is submitted on its own. While playback runs,
the prepared generation needs one complete render buffer of lead.
`session.setFollowActionsEnabled {on}` saves the global playback switch
outside Undo. The default is enabled. The driver reads it from the pinned
performance snapshot.

`capture.sessionPerformance {changes}` places a prepared Session performance
in the Arrangement in one undo transaction. The preparation pins the exact
slot material and checks the performed clock. The literal change images
contain the copied clip rows and their dependent material, along with the
Arrangement ranges displaced by launches and stops. Applied scene tempo and
meter can be recorded in the same changeset. Authored clock values resume
outside the capture interval. The journal restores the recorded rows without
running the launcher again.
The `RenderBlock::observeLaunchCapture` tape detects performed gain and
region overrides. An override needs complete PCM ranges for its run.
For raw resident audio played at its source rate, the optional PCM range tape
records fractional loop wraps, live region revisions and supported gain steps.
Capture can place those ranges as linear Arrangement clips against the original
verified source file. Recorded gain needs Float32 playback at unity authored
gain and a dB value that reproduces the performed multiplier exactly.

**How many ops:** `tools/validate_ops.py` counts the tables above and prints the
total and the count per priority (check 7). No number is written here: every
pull request that added an op rewrote it to the same new value, so two such pull
requests merged cleanly and left the count wrong. Every P0 and P1 feature in
FEATURES.md has a corresponding op, or is explicitly a runtime concern with no
persisted state. Counted and consistency-checked by `tools/validate_ops.py`, not
asserted.

---

## 10. Ops that are not undoable, and why that is fine

Plug-in scan child management is an owner-side application service, not a
project operation. `scan::runProcess` provides explicit executable/argument
launch, bounded stdout, deadline/cancellation and child-tree cleanup; it refuses
audio callbacks before allocation or OS access. See ENGINE-SCAN-PROCESS.md.
This process boundary alone does not change the CLAP/VST3 discovery methods or
implement their durable quarantine; those integration items remain separate.

Plug-in scan quarantine is shared application data in PluginRegistry version 2,
not a project op. Owner beginScan commits a pending marker before child launch;
opaque connection/attempt tickets constrain completion, failures retain a named
block, and explicit blockScan/unblockScan provide disable/re-enable. scanBlocks
exposes bounded sorted owned rows for the window. Callback entry points refuse
before SQL/allocation. See ENGINE-SCAN-QUARANTINE.md. Discovery/helper integration
is separate; this persistence API alone does not move existing scans out of
process or change project/runtime instantiation policy.

The integration in ENGINE-PLUGIN-SCANNER.md now connects both foundations:
ClapHost/Vst3Host directory discovery and the VST3 loader's direct path hint
always use the dedicated bounded helper, with whole path-bound metadata/format
validation before successful quarantine completion. Reports expose failures,
cancelled/unavailable service retains the old catalogue, and CMake places the
mandatory helper beside its consumers. Runtime instantiation remains in process;
no project op, project schema or blob layout changes.

The `transport.*` ops are **performance**, not editing. They write no project
state, and appending them to undo history would bury the last real edit under
navigation.

ADR-0101 d4 restores the Session launch operations as ephemeral. The Transport
scope includes Cue and monitor commands that save performance controls in the
session layer. Session launches change the live launcher state and keep their
audit rows outside Undo.

They still go through the registry — same validation, same scopes, same
attribution — and still emit an op row, tagged `ephemeral`. Undo skips ephemeral
ops; the audit trail does not. So "what did the agent do at 14:32" stays
answerable, and Ctrl-Z still lands on the thing you actually changed.

Compaction (SPEC §8.3) may drop ephemeral ops first.

---

## 11. Still open

1. ~~**CBOR key-name table.**~~ **RESOLVED** — the key names live in the
   registry, as a `Field` table beside each op's descriptor in `src/adi/ops.cpp`.
   That is the one place a reader of the op must already be looking, and it
   means a key cannot be added without also declaring its type and whether it is
   required. They are permanent once shipped, exactly like op names.
2. **Batch failure semantics.** An agent request is one `txn_id`; a partial
   failure mid-batch is presumed all-or-nothing per SPEC §3.5, but the rollback
   path for a `GraphRebuild` op that fails halfway is not written down.
3. **Score, chord track, expression maps, VariAudio, groove pool.** The five
   format gaps in FEATURES.md §12. No schema, therefore no ops.
4. **Comping ops.** `lane.*` gives the structure; the comp *edit* gestures
   (swipe-to-comp, promote take) need their own verbs and are not yet named.


Ordinary AAC-LC import (`docs/ENGINE-AAC-IMPORT.md`) uses the existing
`media.import`/`media.relink` and complete native clip producer. Content-sniffed
M4A/MP4 and ADTS record their original compressed-source hash and exact decoded
audio dimensions; cache PCM is regenerable, copy-in preserves original bytes.
Media+clip remain one undo action, with Warp off by default. This adds no opcode
or project schema; general mono/stereo import does not relax NI Stems' aligned
stereo export/group-import contract.

The completed model/service result gateway (`media/separated_stems.hpp`,
`docs/ENGINE-SEPARATED-STEMS.md`) captures N phase-aligned named WAVs and creates
their owned media, group, tracks and Warp-off clips in one native journal action.
Exact request/model/source provenance is inserted into the existing
`agent_requests` audit table in that same transaction; it is not a new opcode or
schema and is not removed by music undo. Failed SQL may retain unreferenced
content-addressed pool audio for safe GC/retry. This gateway runs no inference.

The NI Stems worker producer (`media/stem_import.hpp`,
[ENGINE-NI-STEMS.md](ENGINE-NI-STEMS.md)) captures the original container and
aligned decoded WAVs, then submits existing `media.import`/`media.relink`,
`track.create`/`track.setColor`, `clip.create` and `clip.attachAudio` operations
in one native transaction. It adds no opcode or schema table. The master is
retained in the container, excluded from the playing stem group. Document
identity/generation/head guards and no-clobber file publication precede the
commit point; one Undo removes the whole group. NI export remains application
queue state, without project operations. NI Stems normalization must be Off:
Queue add/update and direct rendering refuse Peak/Loudness before source,
codec or staging work until encoded AAC verification exists (PLAN EX-10).
Ordinary WAV normalization remains supported.

### Whole-track freeze state

Freeze and Unfreeze are user commands composed by the native producers from
`track.setFreeze`, with `group.setFreezeScope` for a captured group. There are
no registered `track.freeze` or `track.unfreeze` opcodes. Both directions use
explicit before/after state and the existing media/material operations.

track.setFreeze carries id, before and after objects. Each captured state holds
armed, frozen, media and render (the complete frozen_renders row or null). The
handler requires the current state to equal before, validates the closed after
shape, then installs it. The inverse swaps the two captures. No filesystem or
device loading occurs in apply. After a native batch, undo or redo, frozen
source fingerprints and flags must remain valid; edits to baked source material
require unfreezing first. Root fader, pan, width, phase, delay, mute, solo and
outgoing sends stay live. So do the fader, pan, mute and Audio To of a track
whose plug-in output a frozen track hears (ADR-0292). A live control on a
track whose mix the freeze does hear, such as a key source after its mixer,
takes the full check and is refused, so the song stays editable. Freeze
preparation/publication is described in ENGINE-FREEZE.md.

Group freeze also uses group.setFreezeScope with id and closed before/after
objects containing members (null, or captured id/armed pairs). Installation
checks complete current descendant membership and original arm flags, disarms
members and stores their provenance. Removal restores those arm flags. Its
inverse swaps captures. Root cache, scope and media changes remain one native
transaction; group scopes are validated before commit/undo/redo.

Dedicated track bounce producers (`bounce_commands.hpp`,
[ENGINE-BOUNCE.md](ENGINE-BOUNCE.md)) compose the existing native vocabulary:
Bounce to New Track groups sibling reorder/create/color, optional Main connect,
media import/relink, complete clip creation, naming and optional original mute.
Whole-track Bounce in Place groups full material replacement, parked insert
bypass, baked input-gain reset and optional disarm. Both play Warp off and use
one undo transaction with project/document/head guards. No new opcode or schema
is required. In-place preparation refuses partial extents or live incoming
main/send audio rather than applying a baked mix twice.

### Stored history baselines (schema 1.21)

`history.root` is internal history metadata with a single required Text field,
`state_hash`. Its Read descriptor has no apply handler or inverse: journal
submission is refused. It is excluded from the editing catalogue count above.
Compaction may replace an old transaction boundary with this hash reference or
allocate an origin metadata record. Neither is a user edit or undo step.
`history_roots` verifies the reference; named snapshots and dead ends keep their
existing sequence references when their step history is compacted. All roots
are hidden from `recent`, Undo/Redo steps and the timeline's step list.
