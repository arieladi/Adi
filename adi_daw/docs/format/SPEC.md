# The `.adi` Project Format — Specification

**Version:** 0.1 — DRAFT. Nothing here is frozen. No compatibility promise is
made until this document says `STABLE`.
**Container:** SQLite 3
**Companion files:** [`schema.sql`](schema.sql) (normative DDL),
[`RATIONALE.md`](RATIONALE.md) (why, and what we rejected)

Key words **MUST**, **MUST NOT**, **SHOULD**, **MAY** are used as in RFC 2119.

---

## 1. Scope and design goals

`.adi` is the native save format of ADI. It is designed to be:

1. **Fast to save incrementally** — a save is proportional to what changed, not
   to the size of the project, so autosave can run during playback.
2. **Impossible to half-write** — every save is an atomic transaction.
3. **Forward compatible by default** — an older build that opens a newer project
   preserves everything it doesn't understand, and says so out loud when that
   data is musically essential.
4. **Complete** — the file holds not just the music but the *session*: window
   positions, zoom, selection, undo history, controller mappings. Reopening a
   project puts you back exactly where you were.
5. **Specified well enough to reimplement** — a third party MUST be able to write
   a correct reader from this document alone, without reading our source.

### Non-goals

- **Not** a format other DAWs will open. Interop happens through converters
  (`.dawproject`, MIDI, AAF, stems), not through shared files. See RATIONALE §4.
- **Not** a streaming/interchange format for the audio engine. It is a
  persistence layer. The audio thread never touches it. See RATIONALE §3.
- **Not** a text format. A diffable text projection is a derived export, not the
  file you work in. See ADR-0007.

---

## 2. Identity

| Property | Value |
|---|---|
| Extension | `.adi` |
| Alias extension | none. `.adibundle` is retired (ADR-0127): media is never embedded, and a shareable project is a ZIP (§10.4) |
| MIME type | `application/vnd.adi.project` |
| SQLite `application_id` | `1094994225` (= `0x41444931`, ASCII `ADI1`) |
| SQLite `user_version` | `schema_major * 1000 + schema_minor` |
| UTI (macOS) | `org.adidaw.project` |

A reader **MUST** verify `application_id` before trusting any table. A SQLite
file with the wrong `application_id` is not a `.adi` and MUST be rejected with a
clear message rather than partially parsed.

> **Known extension collision:** `.adi` is also used by ADIF amateur-radio
> contact logs (a plain-text format). There is no registry to conflict with and
> no overlap in application domain, and the SQLite magic header plus
> `application_id` disambiguates unambiguously on content. We accept the
> collision. It is worth knowing about before someone reports it as a bug.

---

## 3. Container rules

### 3.0 Minimum SQLite version

A reader **MUST** use **SQLite 3.37.0 or later** (November 2021). Every table in
`schema.sql` is declared `STRICT`, and an older SQLite does not ignore that
keyword — it fails to parse the schema, so it cannot open a `.adi` at all.

The requirement buys type enforcement on 23 `REAL` columns. Without `STRICT`,
flexible typing lets a `TEXT` value sit in a numeric column and the C API coerces
it on read, so a reader returns a number that is not what is stored, silently.
For a format meant to be reimplemented from this document, a declared type that
is merely advisory is a trap. See ADR-0029.

### 3.1 Required pragmas on create

```sql
PRAGMA application_id = 1094994225;
PRAGMA user_version   = 1034;          -- schema 1.34
PRAGMA page_size      = 4096;          -- set before the first write; see §3.4
PRAGMA encoding       = 'UTF-8';
PRAGMA foreign_keys   = ON;
```

New application projects are initialized by `Store::create` with the singleton
`project` row (`id=1`, name `Untitled`, sample rate 44,100 Hz, ADR-0203 d18).
Initialization precedes the first op: it creates no undo step. Converters and
low-level fixtures that supply their own project data use `Store::createEmpty`.
The default applies to new rows; opening an existing project preserves its rate.

The window's **New** command calls `Store::createNewProject`: the project row,
Main (id 1), two MIDI and two audio tracks (ids 2 to 5, in that order), their
mixer strips, and 120 BPM / 4/4 maps at zero form the history root. This keeps
Live's default Set (ADR-0209 §10 d10); CTZ is a separate template. No bootstrap
op is appended and no UI protection is needed to keep Main through Undo.
`Store::create` remains the row-only factory for callers that supply their own
track/template layout. The root is persisted in the file and survives reopening,
undo/redo, history branching and reverting to a snapshot taken before any edit.

### 3.2 Required pragmas while a project is open

Local projects use `journal_mode = WAL` and `synchronous = NORMAL`. The
write-ahead log lets render and export read a consistent snapshot while the
user keeps editing. The connection uses `busy_timeout = 5000`.

An open project in a recognized synced folder or on a network volume uses
`journal_mode = DELETE` and `synchronous = EXTRA` (ADR-0258 d7). SQLite also
syncs the containing directory when removing its rollback journal. Each successful
commit is present in the `.adi` file, and SQLite removes its rollback journal
at the end of the transaction. The app recognizes configured OneDrive roots,
macOS iCloud Drive and CloudStorage, and supported network filesystems. For
another sync service, `ADI_SYNC_PROJECTS` can name an absolute synchronized
folder. Folder matches use whole components of the canonical project path.

The Status Bar tells the user when the project is in such a location. A file
copied between transactions carries all committed changes. Use Save a Copy or
Collect and Export to take a consistent copy of an open project.

### 3.3 Close policy — the WAL sidecar rule

**A cleanly closed `.adi` MUST be exactly one file on disk.**

While a local project is open in WAL mode, SQLite maintains `foo.adi-wal` and
`foo.adi-shm` alongside it. A copy of `foo.adi` taken in that state can open
cleanly while missing every change since the last checkpoint.

When closing a WAL project or publishing a **Save As** / **Export** copy,
the writer **MUST** fold the write-ahead log:

```sql
PRAGMA wal_checkpoint(TRUNCATE);
PRAGMA journal_mode = DELETE;
```

If `-wal` files are found next to a `.adi` at open time, the reader MUST let
SQLite recover them normally (that is the crash-recovery path working as
designed) and SHOULD tell the user the project was recovered from an unclean
shutdown, naming how much was recovered.

### 3.4 Page size

`page_size` **MUST** be 4096 unless a project's measured blob profile justifies
otherwise, and it can only be set before the first write. 4096 matches the write
granularity argument in RATIONALE §2: a single note edit dirties one or two
pages. A larger page size makes big blob reads marginally faster and small edits
strictly more expensive; we optimise for the edit.

### 3.5 Atomicity

Every user-visible action **MUST** be one SQLite transaction. A transaction that
writes core-tier data **MUST** also append its op-log row (§8.1) inside the same
transaction. There is no valid state in which the project changed but the op log
did not.

### 3.6 Concurrency

Exactly one process **MAY** have a project open for writing. The writer takes an
advisory lock row in `session_lock` carrying host name, PID, and a heartbeat
timestamp, so a second instance can say *"open in ADI on STUDIO-PC since
14:32"* rather than silently corrupting expectations. A stale lock (heartbeat
older than 60 s) MAY be broken by the user after an explicit prompt.

Any number of readers MAY open the project read-only.

---
### 3.7 Save As and Save a Copy (ADR-0203 d6)

`Store::saveCopy(path)` uses SQLite backup to capture committed WAL data; the
source is unchanged. Its parent must exist. The default `StoreFileCollision::Fail`
refuses an existing destination. After the caller obtains replacement consent,
`saveCopy(path, StoreFileCollision::ReplaceConfirmed)` replaces a closed regular
file. A private stage is checkpointed/closed, synced and atomically renamed;
there is no visible copy fallback. Missing media does not prevent a save. No save
op is appended. An existing SQLite WAL, SHM or rollback journal at the destination
refuses the operation without deleting recovery material.

Shared copies keep the current song as the starting point for new Undo history.
**Keep Undo history** also includes the existing operations, branches and named
history snapshots. Both choices remove agent requests and any agent-supplied
Undo labels from the published database. The new project UUID requires separate
authorization for a requested plug-in server, and legacy server enable flags
are cleared.

Relative media locations are rebased for the destination folder. Files with
existing history retained also rebase captured media.import/media.relink paths on
**every history branch and their inverses**. The old implicit audio/ fallback is
retained when it is the existing source.

`Store::saveAs(path)` copies the complete file and switches the **same Store object** to
its new writable database. Existing History/OpJournal objects still address it.
The caller refreshes ProjectView/Session and its displayed filename after
success. Project name, UUID, writer identity, history, snapshots and UI/session
state are preserved. Owner-thread use requires no active SQL transaction or
live SQL statements; old database references must not be retained across the
switch. `saveAs(path, StoreFileCollision::ReplaceConfirmed)` uses the same explicit
replacement policy; the default still refuses an existing file. The active file,
including hardlink and symlink aliases, cannot be its own destination. A shared
native lease held before every Store opens SQLite and until it closes refuses
replacement of another live Store, including a read-only Store. The lease travels
with the database during Save As. This is replacement protection, not the future
one-writer/session policy. See [ENGINE-PROJECT-REPLACE](../ENGINE-PROJECT-REPLACE.md)
for native lease scope and durability limits.

A failed copy leaves the source active; a copy that succeeded but could not be
opened for switching is retained and reported as such. A successful switch can
report a warning if another reader prevented the old WAL from being folded.
A directory-sync failure after publication also returns success with a durability
warning: the old file has already been replaced. Save As verifies the published
file identity before switching; a different replacement in that interval keeps
the original project active and reports that the copy could not be selected.
A shared copy requires a format version whose private fields are known.
Internal backups may copy an unknown newer major verbatim. The result
remains read-only, and Save As into an editable Store refuses that major.

### 3.8 Collect All and Save / Collect and Export

`Store::collectAllAndSave()` copies hash-verified external media into `audio/`
beside the current project and atomically saves those locations. The collected
set includes the current pool and media captured by imports, unlinks and relinks
on **all history branches**, including assets absent from the current pool.
Each content hash has one local file; names use the full hash and a safe source
extension. Matching existing files are reused; different contents and symlinks
are refused. Nothing is overwritten. A failed copy or SQL update rolls back
all location changes and removes only files published by that call. A crash can
leave unreferenced files. Legacy embedded media must first be extracted.

This is location maintenance, not an undoable edit: media identity, musical
state, op/transaction ids, branch heads and snapshot bookmarks remain intact.
Captured paths on both sides of history ops become local, absolute hints are
cleared and missing flags reset. Undo/Redo and branch switching keep using the
collected files after the folder moves. It requires a writable supported Store,
no live SQL statements and no active transaction, and runs off the audio thread.
The caller refreshes its view/session after success. Committed WAL data is saved;
a blocked passive checkpoint is reported as a warning, with success retained.

`Store::collectAndExport(zip)` uses the existing streaming ZIP64 STORE exporter
on a private SQLite backup, collects that copy by the same rules, checks it,
folds its WAL and publishes the archive without replacing an existing output.
The live source and its paths/history stay unchanged. Read-only sources are
supported. The default archive uses the shared copy privacy policy above.
Choose **Keep Undo history** to collect both the song and its history-only
media. A missing or changed asset selected for collection fails export without
a partial ZIP. `media::collectExport(input, zip)` is the path-based entry point
used by `adi_tool collect-export`, which accepts `--keep-undo-history`.

## 4. The time model

This is the most consequential decision in the format, because combining Ableton
(beat-native, everything warps) with Cubase (musical *or* linear time, per
track) means the format cannot pick one domain.

### 4.1 Two domains, declared per object

Every positioned object carries a `time_base`:

| `time_base` | Unit | Column | Meaning |
|---|---|---|---|
| `0` = musical | ticks | `pos_ticks` | Follows the tempo map. Moves when tempo changes. |
| `1` = linear | nanoseconds | `pos_ns` | Absolute wall-clock. Pinned to picture/timecode. |

An object **MUST** populate exactly the column matching its `time_base`; the
other **MUST** be `NULL`. Readers MUST NOT infer one from the other — the
conversion is a function of the tempo map and is the runtime's job, not the
file's.

### 4.2 Musical time: `ADI_PPQ = 5765760` ticks per quarter note

```
5765760 = 2^7 × 3^2 × 5 × 7 × 11 × 13
```

This constant is chosen, not arbitrary. It is divisible by:

- **every tuplet from 2 to 16** — triplets, quintuplets, septuplets, 11- and
  13-tuplets are all *exactly* representable, with no accumulated rounding.
  Conventional PPQs handle the common cases and then quietly stop: 960 (Logic)
  and 480 (Cubase) divide cleanly by 2, 3, 4, 5, 6 and 8, but **960/7 = 137.14…
  and 480/7 = 68.57…**, so a septuplet is rounded at every note, and 11- and
  13-tuplets are worse. Rounding compounds across a decade of edits, and it is
  unacceptable in notation, where a septuplet is not an approximation of
  anything.
- **128th notes, and 128th-note tuplets** (2^7).
- **every common interchange PPQ** — 24 (MIDI clock), 96, 192, 384, 480, 960 —
  so importing and re-exporting a MIDI file is lossless in both directions.

Range at `i64`: ±1.6 × 10¹² quarter notes ≈ 25,000 years at 120 BPM. Overflow is
not a practical concern; readers MUST still range-check, because a corrupt file
is not a hypothetical.

**Positions of events inside a clip are relative to the clip's origin**, not to
the project. Moving a clip is therefore one row update and touches no event data.

### 4.3 Linear time: `i64` nanoseconds

Nanoseconds, not samples, because a project's sample rate can change and every
sample-domain position would then be wrong. `i64` ns gives ±292 years.

Sample-exactness where it actually matters — the read position inside a source
audio file — is stored in **frames at that file's own immutable sample rate**
(§6.4), which is exact by construction and never needs rescaling.

### 4.4 Tempo and signature maps

`tempo_map` is a list of `(pos_ticks, bpm, curve)`. `curve` supports `jump`,
`linear` and `bezier` ramps, because Cubase-style tempo ramps and Ableton-style
tempo automation must both round-trip.

The tick↔nanosecond mapping is *derived* from this map and **MUST NOT** be
cached in the file. A cached mapping is a second source of truth and will
eventually disagree with the first. Runtimes cache it in memory.

`time_signature_map` is independent of `tempo_map`: they change at different
places and conflating them is a common and annoying format bug.

---

## 5. Layer structure

Five layers, each with a different compatibility contract:

| Layer | Contents | If a reader doesn't understand it |
|---|---|---|
| **0 — Container** | `application_id`, `user_version`, `adi_meta` | Refuse to open |
| **1 — Core** | Timeline, tracks, clips, events, routing, mixer | Refuse to open (major) / ignore column (minor) |
| **2 — Plugin state** | Opaque plugin byte streams + param mirror | Preserve; warn on render |
| **3 — Session** | Op log, undo tree, UI state, controller maps | Ignore safely |
| **4 — Extensions** | Namespaced opaque data | Preserve; warn if `essential` |

Layer 3 is the one a minimal third-party reader can skip entirely and still be
correct. That is deliberate: it keeps the barrier to writing a `.adi` reader low.

---

## 6. Layer 1 — the core model

Full DDL is in [`schema.sql`](schema.sql). This section specifies the parts a
DDL listing can't express.

### 6.1 Tracks

One `tracks` table, self-referencing via `parent_id`, ordered by
`index_in_parent`. `kind` covers: `audio`, `midi`, `instrument`, `group`,
`return`, `master`, `vca`, `marker`, `tempo`, `signature`, `chord`,
`arranger`, `video`, `transposition`.

**A group is one object** (ADR-0044): a collapsible container in the timeline
*and* a summing bus in the mixer. There is no separate `folder` kind. This
reverses what this section used to say — that Cubase's signal-free folder and
Ableton's bus are distinct and we model both. ADI follows Ableton, and carrying
the other alongside it would leave a container that looks like a group and
whose fader does nothing.

**A `color` column holds an index into the colour palette, `0` to `69`, never an RGB
value** (ADR-0211). The theme turns it into a colour when drawing, as Live does; `NULL`
is "no colour of its own": a track shows the auto-colour or the default, a clip its
track's. The same holds for `clips`, `markers`, `arranger_sections` and `macros`.

**A track with no `main` routing row routes to its parent, or to the master if
it has none** (ADR-0065). The default is a rule, not a row, so a project where
every track routes the obvious way stores no `routing` rows at all.

`routing.origin` records whether a connection was made by grouping (`'auto'`)
or by the user (`'user'`). An `'auto'` row is a materialisation of that
default and grouping keeps it pointing at the right place; a `'user'` row is
the user's own routing and grouping **MUST NOT** touch it. Re-parenting a
track **MUST** leave no state in which it is inside a group and routed
elsewhere by an `'auto'` row.

**`audio`, `midi` and `instrument` are hints** (ADR-0045). They set the icon,
the default device and what a double-click creates. A reader **MUST NOT** infer
from them what a track may contain: a MIDI clip on an `audio` track is legal,
and always was — `clips.track_id` has never consulted `tracks.kind`. The
remaining kinds name a role in the signal graph and do bind.

### 6.2 Clips and lanes

`clips` sit on a `(track_id, lane_id)` pair. Under ADR-0225, a NULL `lane_id`
is the main lane. A comp is copies of chosen take segments on that main lane,
as Live 12: the copies' own fades over their handles form any enabled crossfades.
Take lanes are heard only while auditioned; one auditioned lane per track is
session state, not an undo operation. REAPER's lane masking/play-all layering
and Bitwig's comp-region sliding are not adopted.

The existing `lanes` table and nullable clip address support this representation;
they do not supply a comping engine by themselves. CT-01 still has to provide
the single accessor for timeline clips that play and move every reader to it:
main lane, or the auditioned take lane, never a Session slot. The current engine
has no such lane filter. Loop recording, take selection/main-lane copying and
their undo behavior remain CT-01 to CT-05 work. Live audition and crossfade
boundary measurements remain NOT RUN.

A track may hold clips of **several kinds at once** — an audio clip and a MIDI
clip on one track is the normal case, not an edge case (ADR-0045). The device
chain receives both, and an instrument in that chain **adds** its output to the
audio already present rather than replacing it.

A clip is `kind ∈ {audio, midi, automation, video, marker}` and carries position,
length, loop window, fades, gain and mute. Loop fields are separate from position
and length so that a looping clip is *one* object rather than N repeats — the
Ableton model, and the correct one.

### Local Main Clip Properties (schema 1.16, N33)

`clip_properties` is an additive optional row keyed by clip id, removed with its
clip. A NULL end marker derives from content offset plus visible duration.
Local signature fields are both NULL or both present; local scale fields are
all NULL or all present. NULL means the project context at the clip's start.
Start remains `clips.content_offset_ticks`. The op that moves Start pins the
previous default End, making source markers independent of placement. End gates
source playback when Loop is off. Loop's existing start/length/switch control
repeats and ignore End while on. The audio and MIDI readers apply the same rule.

Numerator is 1..255 and denominator a power of two through 128. A local scale is
12-TET: root 0..11, nonempty id and a root-relative 12-bit mask with the tonic.
Inherited native project tunings remain available to the window. Local fields
are projected on their clip; an empty optional row is permitted. Inverses retain
row presence, unknown columns and SQLite types without a scalar delete/reinsert.
Deleting a clip captures its whole row, native stream/expression/audio/envelope/
property child rows and the alias links the foreign key would set NULL.

### Bank, Sub-Bank and Program (schema 1.33, SC-56)

`midi_clip_programs` is an optional row keyed by a MIDI clip's id, removed with
its clip, absent when Bank, Sub-Bank and Program are all unset (Live 12 manual,
8.3.2). Each selector is NULL (no message) or 1 to 128, as the Clip View shows
it; at least one is set. Playback sends the set ones zero-based, Bank as
controller 0, Sub-Bank as controller 32, then Program, at the start of an
Arrangement clip or on a Session launch, before the clip's notes; a loop seam
sends nothing again (`docs/ENGINE-CLIP-PROPERTIES.md`). `clip.setProgram`
replaces the whole selection in one undoable edit. Copies, splits and
duplicates carry the row with the clip; Consolidate keeps it only when every
source holds the same three values, and is refused when they differ
(ADR-0299). The row has no text syntax yet.

### 6.3 Event streams — the BLOB contract

Every core-tier BLOB begins with a **16-byte stream header**:

```
off  size  type     field
  0     4  char[4]  fourcc      'ANOT' notes, 'AAUT' automation,
                                'AEXP' note expression, 'ACTL' CC/controller,
                                'ASYX' sysex, 'AWRP' warp markers
  4     2  u16      version     layout version, starts at 1
  6     2  u16      rec_size    bytes per record in THIS blob
  8     4  u32      count       number of records
 12     4  u32      flags       bit0: records sorted ascending by time
                                bit1: time values are ns, not ticks
                                bits 2..31 reserved, MUST be 0
```

followed by `count × rec_size` bytes. All integers are **little-endian**. Floats
are IEEE 754.

> **This is the forward-compatibility mechanism for binary data, and it is
> mandatory.** A reader **MUST** stride by `rec_size` from the header, never by
> `sizeof(its own struct)`.
>
> `rec_size` **MUST** be either a size that some released version of this record
> type used, or greater than the reader's own record size. Any other value is
> rejected: it would land inside a field and tear it, yielding a value that is
> neither the writer's nor the documented zero default, with no error raised.
> See ADR-0023. If `rec_size` is larger than the reader knows, the
> extra tail bytes are a newer version's fields: skip them and preserve the blob
> byte-for-byte on save. If smaller, the missing fields take their documented
> defaults. This lets us add a field to every note in the world without a schema
> migration and without breaking older builds.

**Granularity rule (MUST):** a core-tier BLOB **MUST NOT** span more than one
user-visible editable object. One notes blob per MIDI clip. One automation blob
per lane per clip. Never one per track, and never one per project. See
RATIONALE §2 for why this rule is the difference between a fast format and a slow
one wearing a fast format's clothes.

#### 6.3.1 `ANOT` — note record, v1, 40 bytes

```
off  size  type  field           notes
  0     8  i64   start_ticks     relative to clip origin
  8     8  i64   dur_ticks       > 0
 16     8  u64   note_id         stable within clip; 0 = unassigned
 24     1  u8    key             0..127
 25     1  u8    vel_on          1..127
 26     1  u8    vel_off         0..127  (release velocity)
 27     1  u8    channel         0..15
 28     2  u16   flags           b0 mute, b1 selected, b2 has_expression,
                                 b3 tied_to_next, b4 ghost, b5..15 reserved
 30     2  u16   probability     0..10000 = 0.00%..100.00%
 32     4  f32   tuning_cents    -1200.0..+1200.0, per-note microtuning
 36     4  u32   reserved        MUST be 0
```

`note_id` is not decoration. It is the anchor for per-note expression (§6.3.2),
for op-log inverses that must identify *which* note moved, and for the AI agent
to reference a note without ambiguity. It MUST be stable across a save/load
cycle and MUST NOT be reused within a clip.

`probability` and `tuning_cents` are in v1 rather than bolted on later because
retrofitting a per-note field is the exact churn the stream header exists to
avoid — but it is still cheaper to reserve the space now.

#### 6.3.2 `AEXP` — per-note expression, v1, 24 bytes

Stored one row per `(clip_id, note_id, dimension)` in `note_expression`, so
editing one note's pressure curve rewrites only that curve.

```
off  size  type  field
  0     8  i64   time_ticks      relative to NOTE start
  8     4  f32   value           dimension-defined, see below
 12     4  f32   tension         -1.0..+1.0 curve shape
 16     1  u8    curve           0 hold, 1 linear, 2 exp, 3 log, 4 s-curve,
                                5 bezier (shape from `tension`)
 17     1  u8    flags
 18     6  —     reserved        MUST be 0
```

`dimension`: `0` pitch (semitones, ±48), `1` pressure (0..1), `2` timbre/slide
(0..1), `3` gain (dB), `4` pan (−1..1), `≥64` plugin-defined.

**Curve shapes (normative, ADR-0159).** A point's `curve` and `tension` shape
the segment from that point (x = 0, value v0) to the next (x = 1, value v1).
Every reader — the engine, a converter, the UI — **MUST** draw it with these
formulas; `src/adi/engine/curves.hpp` is the reference implementation.

```
v(x) = v0                         x <= 0       (for hold: x < 1)
v(x) = v1                         x >= 1
v(x) = v0 + (v1 - v0) * u(x, t)   otherwise    t = tension clamped to [-1, 1]

E(x, t) = (e^(k x) - 1) / (e^k - 1),   k = t · ln 1000        (use expm1)

curve 0  hold      u = 0 for x < 1                (v0 until the next point, then v1)
curve 1  linear    u = x
curve 2  exp       u = E(x, t)
curve 3  log       u = 1 - E(1 - x, t)            (exp reflected through the centre)
curve 4  s-curve   u = E(2x, t) / 2               for x <= 1/2
                   u = 1 - E(2 - 2x, t) / 2       for x >  1/2
curve 5  bezier    the quadratic bezier from (0,0) to (1,1) with its control point
                   at (1/2 + t/2, 1/2 - t/2):  solve x = (1 + t) s - t s² for s in
                   [0, 1] (s = 2x / ((1 + t) + sqrt((1 + t)² - 4 t x))), then
                   u = (1 - t) s (1 - s) + s²
any curve at t = 0 (except hold) is exactly linear: u = x
```

- **Tension's sign: positive bends the way the shape's name says.** exp starts
  slow and ends fast, log starts fast, the s-curve is steepest in the middle, and
  bezier bows below the line like exp. Negative tension bends the other way;
  exp at −t is log at +t. An importer that knows no tension writes 0 and gets
  a straight line for every shape.
- **Why ln 1000.** At |t| = 1 the exponential spans a 1000:1 range, which is
  the 60 dB of a classic exponential fade. It is steep enough to draw a fade
  that sounds even, and not so steep that the curve is a step.
- **Properties a reader can rely on:**
  - u(0) = 0 and u(1) = 1 exactly.
  - Every shape is monotonic for every t in [−1, 1].
  - The s-curve is symmetric: s(1 − x) = 1 − s(x).
  - The bezier's control point stays inside the unit square, so the curve
    never overshoots.
- **Other inputs.** A `curve` above 5 is refused by a reader (ADR-0159). A NaN
  tension reads as 0.

Golden values of u, to twelve places, for x = 1/4, 1/2 and 3/4. log at t is
exp at −t; the negative-tension rows of each shape reflect these through the
centre.

| shape | t | u(1/4) | u(1/2) | u(3/4) |
|---|---|---|---|---|
| exp | +1 | 0.004628041293 | 0.030653430032 | 0.177004945950 |
| exp | +½ | 0.044782800838 | 0.150979557211 | 0.402811752901 |
| exp | −1 | 0.822995054050 | 0.969346569968 | 0.995371958707 |
| s-curve | +1 | 0.015326715016 | 0.5 | 0.984673284984 |
| s-curve | +½ | 0.075489778606 | 0.5 | 0.924510221394 |
| s-curve | −1 | 0.484673284984 | 0.5 | 0.515326715016 |
| bezier | +1 | 0.017949192431 | 0.085786437627 | 0.25 |
| bezier | +½ | 0.104248688935 | 0.263932022500 | 0.517949192431 |
| bezier | −1 | 0.75 | 0.914213562373 | 0.982050807569 |

(exp at +1 and x = ½ is 1 / (1 + √1000); bezier at +1 is (1 − √(1 − x))².)

> **This `curve` enum is not the one in `tempo_map.curve`.** That column is a
> separate, smaller enum — `0` jump, `1` linear, `2` bezier — because a tempo
> ramp has no use for exponential or logarithmic shapes and a bezier tempo ramp
> is the common case. Two enums named `curve` in one format is a trap, so the
> difference is stated rather than left to be discovered.

**Resolution and rate (ADR-0054).** `value` is `f32`, so a 14-bit MPE+ controller loses nothing and neither would a 24-bit one; 7-bit and 14-bit are wire encodings and **MUST NOT** appear in a stored value. A reader **MUST NOT** reconstruct MPE member-channel allocation from `ANOT.channel`: that field records which channel a note arrived on, and allocating channels when playing *to* an MPE destination is an output-side decision made from the zone in force at that moment.

A writer **MAY** thin a captured stream and **MUST** record that it did. An exact capture and a thinned one are different documents, and a file that cannot distinguish them makes "we do not quantise" true of the bit depth and false of the data.

**This is first-class, not an MPE afterthought.** A Haken Continuum, a Roli, an
Osmose or a Seaboard produces continuous per-note pitch, pressure and timbre at
full control-rate resolution; Cubase VST Note Expression and Ableton MPE each
model part of this and neither is a superset. A format that treats per-note
expression as "MIDI channel tricks" throws away the performance. We store the
curves directly, decoupled from the 16-channel MPE transport that happened to
carry them.

#### 6.3.3 `AAUT` — automation point, v1, 32 bytes

```
off  size  type  field
  0     8  i64   time            ticks or ns per the lane's time_base
  8     8  f64   value           in the lane's declared value_domain
 16     4  f32   tension
 20     1  u8    curve           as §6.3.2, drawn by its formulas
 21     1  u8    flags           b0 selected, b1 locked
 22     2  u16   reserved
 24     8  u64   point_id        stable identity
```

A point's `curve` and `tension` shape the segment to the next point with
§6.3.2's formulas, the same for automation as for note expression.

**A musical lane's curves follow beats (since 3 December 2026).** Arrangement
segments in a musical lane use beat position for curve progress, including
across tempo changes and ramps. The reader places each point at its nearest
rendered sample and uses the beat positions of those samples for
interpolation. At a coincident sample the later point wins. Nanosecond lanes
retain sample-based interpolation.

Before this rule, progress was the share of samples elapsed. The two agree
wherever the tempo is constant across a segment, so only an existing segment
in a musical lane whose span holds a tempo change or any part of a tempo ramp
changes: it keeps its points and their values and plays a different shape
between them. A retained slice (§9.2's `automation_segment_ranges`) keeps the
`progress_begin` and `progress_end` an earlier splice or copy computed from
samples. Its interior still reads the source curve at
`progress_begin + x·(progress_end − progress_begin)`, but x is now the beat
progress between the slice's own two points. So a retained slice whose span
holds a tempo change or ramp plays a different shape, while one inside a
constant tempo plays as before, even when its source segment crossed a tempo
change. Either way it still meets its stored points at both ends. A value an
earlier splice stored at a cut in a segment that crossed a tempo change was
taken at sample progress. The two pieces still meet there, but they no longer
trace the curve the uncut segment now plays.

**A fader's lane uses the mixer scale and has a floor (since 3 December
2026).** A track's `volume` lane and a send's `gain_db` lane (§6.9), in
`real` dB, use the mixer's piecewise-linear meter scale:

| dB | +6 | 0 | −12 | −24 | −36 | −48 | −60 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Depth from the mixer scale's top | 0 | .06 | .28 | .50 | .71 | .87 | 1 |

Values above and below the scale map to its nearest end. The send lane shows
the part from 0 dB to the foot across its full height. The fader's bottom
stop is −70 dB. A point written at the stop stores silence (−150 dB, §6.9).

For the open part of a non-hold segment between different depths, a reader
**MUST** calculate the depth d(x) = d0 + (d1 − d0)·u(x, t) with §6.3.2's
curve, then convert that depth back to dB with the scale above. A rise from
the foot therefore leaves the bottom immediately. The interior approaches
−60 dB at that end, the scale's lowest mark. This shares the bottom height
with the −70 dB stop and stored silence. Both endpoints still play
their exact stored values. Holds, segments whose points share the same
depth, and other lanes use §6.3.2 directly, with one exception at the foot.
Between a point at or below −70 dB and a point in the quiet range above
−70 dB that shares its depth, a non-hold segment still interpolates from
−70 dB in place of the lower point. A trimmed segment (§9.2's
`automation_segment_ranges`) applies the rule to its `source_first` and
`source_last`.

Existing songs keep their points, curves, timing, and format version. No
stored value or range is rewritten when a song is opened or saved. Volume
and send points appear at the mixer's heights. Between points on different
depths, playback now follows the drawn curve on this scale. For example, a
linear segment from silence to 0 dB now plays about −25.71 dB halfway
through, where the earlier floor rule played −35 dB. Every segment still
plays its two stored values at its ends, so an untrimmed segment changes only
inside.

A trimmed Volume or send segment retained from an earlier splice or copy
(§9.2's `automation_segment_ranges`) can now step at a cut. The point at the
cut holds the value the rule then in force gave at the stored progress p
(`progress_begin` at the slice's start, `progress_end` at its end), with
f = `source_first` and l = `source_last`: under the floor rule,
f + (l − f)·u(p, t) after raising whichever of f and l is at or below
−70 dB to −70 dB when the other is above it; before the floor rule, the same
without the raise. Beside the cut the slice now plays, with df and dl the
depths of f and l: where df and dl differ, the level at depth
df + (dl − df)·u(p, t); where they are equal (both at or below −60 dB, or
both at or above +6 dB), f + (l − f)·u(p, t) with the floor rule's raise,
the same value the floor rule gave. Where the stored value and that level
differ, the level jumps by their difference: from the stored point to the
slice's first sample at its start, and from its last sample to the stored
point at its end. They agree, and the slice plays as before, when p is 0
or 1; when f and l lie between the same two adjacent marks of the scale,
where the scale is linear in dB; and, for a point the floor rule wrote, when
f and l share a depth. A point written before the floor rule where f and l
share a depth agrees too, unless exactly one of f and l is above −70 dB;
then the slice plays from the raised value. Example: an earlier splice cut an
exp segment (t = +1) from silence to 0 dB about nine tenths along, where
u = ½, and stored −70 + 70·½ = −35 dB at the cut (−150 + 150·½ = −75 dB
before the floor rule). The retained slice now plays depth
1 + (.06 − 1)·½ = .53 beside the cut, −25.71 dB, so the level steps 9.29 dB
there (49.29 dB from a −75 dB point). An exp segment (t = +1) from silence
to −65 dB, both at depth 1, cut at the same place stored −70 + 5·½ = −67.5 dB
under the floor rule and plays that beside the cut, with no step; before the
floor rule it stored −150 + 85·½ = −107.5 dB, so the level steps 40 dB to
the −67.5 dB the slice now plays. A cut in a linear segment
retains no range, so its stored point is an ordinary point. The two segments
beside it each follow the scale between their own points and meet there at a
corner, not a step: the same line from silence to 0 dB cut halfway keeps its
−35 dB point below the −25.71 dB the uncut line now plays there.

`automation_lanes.value_domain` declares whether `value` is `normalized`
(0.0–1.0, what a plugin API speaks), `real` (dB, Hz, ms — what a human reads), or
`enum`. Storing normalized values *only* is the common mistake: if the plugin is
missing or its mapping changes between versions, normalized automation becomes
meaningless, while `real` survives. Where both are knowable, writers SHOULD store
`real` and let the runtime map.

**A device lane** (`owner_kind = 'device'`, ADR-0165) names its parameter in
`param_ref` by the plug-in's numeric id (a VST3 `ParamID`, a CLAP id, or a
built-in's id) in canonical unsigned decimal: digits only, no sign, no leading
zero (`"0"` allowed), at most `4294967295`. Writers MUST write the canonical
form; a reader plays a numeric non-canonical ref (such as `"001"`) as its
numeric value and reports it. The reference runtime plays `normalized` device
lanes today. A `real` device lane is kept and reported until the plug-in's
mapping is available to the engine. The reserved device reference `enabled`
names the host Device Activator in the `enum` domain (0 Off, 1 On). This
reference belongs to the device row and has no native parameter ID. Playback
holds the latest state, defaults to `devices.enabled` without authored data,
and uses host bypass without changing the stored device row. A track lane's
`param_ref` is a strip parameter (§6.9).

### 6.4 Audio clips and warping

`audio_clips` references a `media_files` row and stores its read window as
`src_start_frames` / `src_len_frames` **in frames at the source file's own sample
rate** (§4.3).

Warping is `warp_mode` plus an `AWRP` blob of warp markers pairing source frames
with musical ticks. Both DAWs' models fit: Ableton's always-on warp with a marker
grid, and Cubase's AudioWarp with hitpoint-derived markers, are the same data
with different UI over it.

AWRP v1 records are 16 bytes: an i64 source_frame at offset 0 and an i64
tick at offset 8, both little-endian. Frames are relative to the audio source
window, at its file's sample rate; ticks are source musical coordinates, not
absolute project positions. Canonical prepared maps begin at frame/tick zero,
end at src_len_frames and strictly increase in both coordinates. Bar markers
are ordinary map points. Header bit 1 (nanoseconds) is invalid for this stream.
Readers stride by rec_size, retaining future record tails and stream trailer
bytes in the original BLOB; a producer that needs to rewrite unknown fields
must refuse rather than discard them.

**Clip Warp controls (SC-211, schema 1.30).** `clip_warp_settings` has
at most one row per `audio_clips.clip_id`. Deleting the clip deletes it.
An absent row or a NULL field uses the default. Beats defaults to Preserve
Transients, Back-and-Forth and Envelope 100. Tones uses 30 ms grains.
Texture starts at 65 ms, 25% fluctuation and seed zero. Complex Pro
defaults to Formants 100% and Envelope 128. Envelope is retained for
interchange without a rendering counterpart in R3. Switching modes leaves
all saved values intact. The column ranges are the table's CHECKs:
`preserve` 0 (transients), 1 (a bar), 2, 4, 8, 16 or 32; `loop_mode` 0 to 2;
`transient_envelope` 0 to 100; both grains 1 to 1000 ms; `fluctuation` and
`formants` 0 to 100; `envelope` 8 to 256; `seed` zero or more.

The essential project marker `org.adidaw.clip-warp/settings`, minimum
reader 1030, says that a reader which ignores these settings would play a
different sound. Every 1.30 song carries it: a new song from `schema.sql`,
an older song from the 1.30 step of its upgrade. Its row id is 0. No
allocator hands out 0: ADI's allocators take ids above 0, and SQLite gives
a row inserted with no id max(id)+1. A marker under 0 leaves max(id) as the
song had it, so every edit gets the id it got before 1.30, and no saved
inverse, replayed edit or copied row meets the marker. A marker below 0
would not do: in a table with no other row it becomes max(id), and the next
row would get -1029 where 1.28 gave 1. A writer MUST NOT write the marker
under any other id, with one exception: when an older song already holds
another row under id 0, the marker goes one below the lowest id. That row
keeps max(id) at 0 or above, so ids stay as they were. A history state saved
before 1.30 has no marker; restoring it into a 1.30 song keeps the marker
(§8.6). A reader below 1.30 that lacks the settings table is told its
name. A reader that has the table and reads it keeps editing the song
(§11).

**Clip beat origin (SC-210, schema 1.30).** `clip_beat_origins` holds at
most one row per `audio_clips.clip_id`, deleted with the clip. Its
`origin_ticks` is the source musical tick that reads 1.1.1, from 0 to 2^50.
No row means zero. Set 1.1.1 Here writes it and changes nothing else: the
AWRP map, the clip's placement, its start marker and its loop keep their
source coordinates, so a pickup before the new first bar stays addressable
at a bar below 1. Only the numbers the Clip View shows, and the grid that
Quantize uses, count from the origin. The row has no marker: a reader that
ignores it plays the same sound.

**Clip RAM mode (SC-219, schema 1.34).** An optional `clip_ram` row keyed
to `audio_clips.clip_id` requests resident playback. No row means streaming.
Delete, Undo, duplicate and split carry that row with the source. The migration
seeds the table from existing audio clips whose `clip_launch.ram_mode` is on.
Assigning an Arrangement clip to a slot copies its choice to the launch flag.
For a slotted clip, the Session launch flag controls playback. Changing it
also adds or removes the audio clip's RAM row in the same undo step, so a
copy back to Arrangement keeps that choice. No sample data is stored here.

**Project grooves (MI-05, reserved 1.36).** Each `groove_pool` row has
a positive ID, name, pattern length and Base in ticks. Its `data` holds
ANOT v1 notes in ascending onset order in the half-open pattern interval.
Quantize, Timing and Random range from 0 to 100 percent. Velocity ranges
from −100 to 100 percent. A row of `clip_grooves` assigns one pool ID to
a clip. Deleting either end removes the assignment. No row means None.
The optional singleton `groove_global` holds a percentage from 0 to 130
with an absent default of 100. It scales Timing, Random and Velocity
after straight Quantize. See `pending/grooves-1.36.sql`.

The Browser generates swing pairs from the Quantize odd division. The
percentage names the position of the second onset within the pair. Adding
one to a project stores the resulting notes, so playback is independent
of the Browser. Random offsets are repeatable for a given clip and voice.
Warp audition projects interior markers onto the same timing pattern,
adding missing Base divisions between sparse anchors. Only Commit stores
the moved map. Both source endpoints and the original sample stay fixed.

**Relative audio clip envelopes (SC-217, AU-06, reserved 1.35).**
`clip_modulation` stores one row per audio clip and lane, with an integer
identity and a cascading foreign key to `audio_clips`. Its `data` is an AAUT
v1 stream (§6.3.3) in clip-local musical ticks, sorted by time. Each point
has a distinct ID and an outgoing hold (0) or linear (1) curve. Tension,
flags and reserved bits are zero. An absent lane adds no modulation.

| Lane | Domain | Minimum | Maximum | Playback after automation |
|---|---|---:|---:|---|
| `gain` | `ratio` | 0 | 1 | Multiply the current linear gain |
| `transpose` | `semitones` | −48 | 48 | Add to clip pitch and clamp the sum to ±48 st |
| `sample_offset` | `sixteenths` | −8 | 8 | In Beats mode, positive reads ahead and negative reads behind |

Linked envelopes follow the clip's start and loop on the Warp beat map.
An unlinked envelope advances from `start_ticks` and holds at `end_ticks`
unless `loop_enabled` repeats the span from `loop_start_ticks` for
`loop_len_ticks`. Changing Warp or mode leaves the streams intact. With
Warp off the editor hides them and the player bypasses them. The separate
physical-frame gain curve in schema 1.24 keeps its own clock. The project marker
`org.adidaw.clip-modulation/envelopes` requires a reader at 1035 or later.

### 6.5 Session scenes, slots and clip launch settings (schema 1.25)

Through schema 1.24, clips are placed on the Arrangement timeline. ADR-0101 and
ADR-0117 restore the Session matrix in schema 1.25, the next minor after the
fade system (ADR-0272 d8, ADR-0278, ADR-0318 d12). The migration adds three
empty tables and keeps every existing clip in the Arrangement.

- `scenes` stores a stable ID and unique nonnegative ordinal for every scene. It
  stores the name, optional palette index, the authored tempo and time signature
  with separate enable flags, and the scene's follow settings.
- `clip_slots` addresses a cell by track and scene. An omitted row means an empty
  cell with a Stop button. A row can preserve an empty cell's Stop override or
  hold one audio or MIDI clip from its track. Each clip can occupy at most one
  cell. Deleting a scene deletes the clips it owns. Deleting a clip clears its
  cell and preserves the cell's Stop setting.
- `clip_launch` stores an optional settings row for a slotted clip. An omitted
  row defaults to Trigger, Global quantization, no Legato or velocity influence,
  disabled follow actions with Linked time, clip Fade off and RAM mode off.
  The launch-mode codes 0–3 represent Trigger, Gate, Toggle and Repeat. A clip's
  quantization uses Global at 0, followed by the Set codes from None through
  1/32. Follow settings use a stable scene ID for Jump and store the second
  action's chance in percent.

Slot membership is the clip's address. A slotted clip stays on its owning track,
uses a zero origin in its declared time domain, and has no take lane. Arrangement
readers exclude clips addressed by slots. Both clip and slot writes validate
those relationships. Deferred references allow history to restore the records
in table order and check referential integrity at commit.

Writing a slot with clip material records the essential project extension
`org.adidaw.session/clip_slots` with minimum reader `1025` (§9.1).

### 6.6 Devices, chains, racks and macros

A track's signal path is an ordered list of `devices`. A device MAY own nested
`device_chains` (Ableton Instrument/Audio-Effect/Drum Racks), each with key,
velocity and chain-select zones. `macros` and `macro_mappings` give the 8/16-macro
model with per-target range and curve.

A rack's `rack_kind` is `audio_effect`, `instrument`, `midi_effect` or `drum`.
When it is NULL, infer the kind from the contents. An instrument inside a
nested chain makes the enclosing rack an Instrument Rack. A reader skips
an unfamiliar kind and its children and names the rack (ADR-0253).

Modelling racks natively — rather than as "a plugin that happens to contain
plugins" — is what lets the AI agent reason about and build them.

### 6.7 Routing

A hardware MIDI output uses a track-to-`hw_out` main row with destination
`0`. Its `channel_map` is a CBOR map with `midiPort` set to the
direction-qualified Settings identifier and `midiChannel` set to 1–16.
The row receives the track's MIDI after its MIDI effects. The app sends it
while that port's Track switch is enabled. The audio output route remains
independent.

Since schema 1.28 (SC-406, ADR-0309 d6) the map may also hold an MPE zone
sent to that port: `mpeZone` is `lower` or `upper`, and `mpeMembers` is an
integer from 1 to 15. The two keys come as a pair. A row without them sends
on `midiChannel`. A reader refuses a row with only one of them, or with a
value out of range. The zone's manager and member channels follow from the
pair: the lower zone manages on channel 1 with members from 2, the upper
zone on 16 with members down from 15. The 1.28 step adds no object and
rewrites no row. Audio channel maps are untouched. A store below 1.28
reads only the conventional route.


Track hardware audio endpoints use physical channel references. External
inputs use `tracks.input_ref`. Since schema 1.31 the Audio To choice Ext.
Out (ADR-0288) uses `track_outputs.output_ref`. Both use `ext:mono:N` for
channel N or `ext:stereo:L` for L and L+1, with a positive decimal integer
in ASCII, no leading zeros and no suffix. L can be even. Channels start
at one. An unavailable reference stays stored and silent. A mono output
takes (L + R) x 0.5 on its one channel (ADR-0288 d5, SC-615). Main Out and
Cue Out use the same grammar from 1.31 and still read their old zero-based
pair indices (§8.4). Legacy audio routes from a track to `hw_out` remain
outside the playback plan.

**Audio From and Audio To (schema 1.31; SC-277, SC-331, SC-628; ADR-0288
d7 to d9, ADR-0292).** `track_inputs` holds at most one Audio From row per
receiving audio track. It names the source track and its tap: `pre_fx`
(before its effects), `post_fx` (after them), `post_mixer` (after its
mixer), or `plugin_output`, one output of a hosted instrument on the source
track. Only `plugin_output` sets `source_device_id`, the device instance,
and `output_index`, the VST3 audio output bus index or the CLAP output port
id, from 0 to 4294967294; the three track taps leave both NULL. A track
never takes its own audio. The receiver owns the row and deleting it
deletes the row. A source is a reference: deleting a source track removes
its listeners' rows in the same captured edit, and Undo puts them back, so
a copy of the source follows no ownership edge into other tracks. Deleting
the source device removes its routes the same way. The device sits on a
top-level chain of the source track; a reader reports a row whose device
does not. Moving the device off that track or into a rack chain clears the
route in the same edit. An output that is not
available stays stored and silent. The index `track_inputs_source` finds a
source's listeners.

`track_outputs` holds at most one Audio To mode per track: `sends_only` or
`ext_out`. No row means the track feeds its saved destination, or its
parent, or Main. Both modes bypass that destination and keep the sends,
the sidechain keys and hardware MIDI. Only `ext_out` has an `output_ref`,
in the grammar above. An offline render of Main leaves an Ext. Out track
out but keeps what its sends put into the returns. The earlier preview's
`no_output` mode is not in the format (ADR-0283 d11).

A frozen track's own Audio To is not in its frozen render, and neither is
an Audio From other than a plug-in output, because a frozen track monitors
no input. Both stay editable and keep the freeze. A plug-in output feed and
the Audio To of a child inside a frozen group are in the render.

When a frozen track hears another track's plug-in output, the source's
clips, devices, device automation and plug-in state are in the render. Its
fader, pan, split pan, mute, solo, lock, place in the track list and Audio
To are not, because the output leaves the plug-in before them. They stay
editable on the source and keep the freeze. Another track's Audio To counts
only where Normal would send its sound into the render. No render plays a
monitored Audio From other than a plug-in output, so only that one counts
on any track.

The essential project marker `org.adidaw.track-routing/audio_io`, minimum
reader 1031, says that a reader which ignores these tables would play a
different sound. Every 1.31 song carries it for the life of the schema, with
routes or without: a new song from `schema.sql`, an older song from the
1.31 step of its upgrade. Its row id is -1031. Every 1.31 song already holds
a row at id 0 (the 1.30 marker, or the row of another tool that sent the
1.30 marker below it, §6.4), so the marker leaves max(id) as it was and
every edit gets the id it got before 1.31. Should another row already hold
-1031, the marker goes one below the lowest id. A history state saved
before 1.31 has no marker; restoring it into a 1.31 song keeps the marker
(§8.6). A reader without the code that reads both tables is told the
marker's name, opens the song read-only and refuses playback and
rendering. A reader that has both tables and reads them keeps editing the
song (§11). The earlier preview's marker
was `org.adidaw.track-routing/audio_routes`; no released schema wrote it,
and a reader that meets it opens the song read-only.

The `routing` table connects tracks, sends, sidechains, and VCA control links. A row is
`(src_kind, src_id) → (dst_kind, dst_id)` with `kind ∈ {main, send, sidechain,
vca, cue}`, `gain`, `pan`, `pre_fader`, `enabled`.

Audio To selects one direct destination. The `sends_only` and `ext_out`
modes of `track_outputs` (schema 1.31) suppress any saved main route while
preserving sends and sidechains.

**The endpoint kinds are of two sorts, and a reader must treat them
differently:**

| Kind | `src_id` / `dst_id` is | A failed lookup means |
|---|---|---|
| `track`, `device` | a row id in that table | **corruption** — report it |
| `hw_in`, `hw_out` | a hardware port index on the current audio device | **normal** — the project opened on different hardware |

There is deliberately no `bus` kind: a bus here is a track whose `kind` is
`group`, `return` or `master` (§6.1). An earlier draft permitted `bus` and had no
table for it, which made a dangling reference expressible by construction —
see ADR-0029.

A polymorphic `(kind, id)` pair cannot carry a SQL `FOREIGN KEY`. That is the
price of one routing table rather than six, and it means these references are
**not** enforced by the database: a conforming writer MUST maintain them, and a
reader SHOULD verify them rather than assume.

### 6.8 Remarks (schema 1.2)

```sql
remarks(id, target_kind, target_id, param_id, author, actor_detail, text,
        created_utc, resolved)
```

A remark is a note anchored to a `track`, `clip` or `device`, and through
`param_id` to one parameter of a device (ADR-0131). It is project data: it
travels with the file, and every change is an op — `remark.add`, `remark.edit`,
`remark.resolve`, `remark.remove` (OPS.md §9.12) — so it undoes like any edit.

- `author ∈ {user, agent}` is who wrote the text, and the UI marks agent
  remarks distinctly (ADR-0131 d3). It is not `ops.actor`, which remains the
  record of who submitted the op.
- `created_utc` comes from the op payload. A writer MUST NOT stamp it from a
  clock inside the handler (OPS.md §7).
- `param_id` MUST be NULL unless `target_kind` is `device`.

`(target_kind, target_id)` is polymorphic like a routing endpoint (§6.7), so it
has no foreign key and nothing cascades. **Deleting a target leaves its remarks
in place**, and undoing the delete re-anchors them. A remark whose target is gone
is therefore a legal state, not corruption: a reader SHOULD report it as a
warning (`adi_tool check`: `remark.danglingTarget`) and MUST NOT delete it.

**Remark text is untrusted input.** A project is shared, so a remark may have
been written by anyone. The agent reads remarks as context and never executes
an action because a remark asked for it (ADR-0131 d5, AI-AGENT §7.3).

A 1.0 or 1.1 file has no `remarks` table. A 1.2 reader opening one MUST treat
that as "no remarks", not as an error.

### 6.9 The mixer strip

```sql
mixer_strip(track_id, volume_db, pan, pan_law, width, input_gain_db,
            phase_invert, delay_samples, vca_group_id)
```

One row per track, created with it (`track.create`). A track with no row
reads the defaults: 0 dB, centred, Live's pan law. The strip comes after the
track's devices, and whatever the track feeds takes the strip's output
(ADR-0163).

- **`volume_db`**: the fader. At or below -150 dB it is silence, and so is
  -inf.
- **`pan`**: -1 is hard left, +1 hard right. It is clamped to that range.
- **`pan_law`**: how a stereo channel is panned. A reader MUST treat any other
  value as 0 and SHOULD report it.

  | Value | Law | Centre | Hard side (near, far) |
  |---|---|---|---|
  | 0 | Live 12's Stereo Pan: constant power, unity at the centre | 0 dB | +3 dB, silent |
  | 1 | Equal power | -3 dB | 0 dB, silent |
  | 2 | Balance: the far channel falls linearly | 0 dB | 0 dB, silent |
  | 3 | Linear | -6 dB | 0 dB, silent |

  For laws 0 and 1, with θ = (pan + 1)·π/4: law 1 gives (cos θ, sin θ), and
  law 0 gives √2 times that.
- **Split Stereo Pan (1.11, ADR-0203 d9)** is an optional additive
  `mixer_pan_settings(track_id,mode,pan_left,pan_right)` row, keyed to the strip.
  Absence means `stereo`, -1, +1. `mode` is `stereo` or `split`; readers use
  stereo for an unknown future mode and SHOULD report it. Each position is
  -1..+1 and stays stored when dormant. The original pan is dormant in split.
  Split applies one mono panner per input: each can reach either output, and
  their contributions sum. Under Live's law these mono panners use constant
  power without the stereo law's sqrt(2) boost, so the initial hard-left /
  hard-right pair is exactly unity. Other selected laws retain their formulas.
  Fader/mute apply to all coefficients. Changes use the strip's five-ms ramp,
  including crossfeeds and precision handover; Post sends use the same matrix.
  Only the first stereo pair is panned; additional channels keep their existing
  fader-only behavior. Lanes `panLeft` / `panRight` are real -1..+1 values.
  Width and phase retain their separate Utility placement.
- **Mute and solo live on `tracks`** (`muted`, `soloed`, `solo_defeat`).
  - A muted track is silent.
  - While any track other than the master is soloed, a track is heard only if
    it is soloed, solo-defeated, or joined to a soloed track by main routes.
    Joined means in either direction: its group and the master (what a soloed
    track feeds), and a soloed group's children (what feeds it).
  - A sidechain keeps nothing audible.
- **`delay_samples`** (ADR-0172) is the track delay, in samples at the
  project's rate: positive plays the track late, negative plays it early.
  - **Units:** a reader running at another rate delays the same time, not
    the same count.
  - **The master's** delay is not played: nothing follows the master to delay
    it against.
  - **Range:** beyond one second either way it is played at one second.
    A reader SHOULD report either case.
  - **How ADI plays it:** as latency of the opposite sign, so delay
    compensation places the track (ADR-0058). A reader MAY play it another
    way that gives the same alignment.
- **`width`, `input_gain_db`, `phase_invert` and `vca_group_id`** are carried
  and not yet applied (ADR-0163 d6).
- **Automation** (ADR-0164). A lane with `owner_kind = 'track'` moves its
  strip's `param_ref`:
  - `volume`, in dB;
  - `pan`, from -1 to +1;
  - `mute`, where 0.5 or more is muted.

  Volume and pan lanes MUST be `real`, and a reader SHOULD report any
  other domain rather than guess a curve. A volume lane, and a send's
  `gain_db` lane, play a segment that leaves or reaches silence from the
  lane's −70 dB floor (§6.3.3). While a lane is not overridden
  (ADR-0162), it replaces the stored value; a mute lane joins `muted`
  and solo.
- **`group_summing`** (since 1.7, ADR-0173, ADR-0174): native analog summing
  on a group track.
  - **What it plays:** with `enabled` set, every track whose main output is
    the group plays through the flavour's channel half, after its own strip,
    and the group's sum plays through the buss half, before the group's
    devices.
  - **The flavour** is a key into the table of `src/adi/summing_flavors.cpp`:
    `console9`, `console.la`, `console.mc`, `console.md`, `purest3`, `pd`,
    `c5raw` or `atmosphere`, each an Airwindows channel/buss pair.
  - **Drive:** `drive_db` goes in before each channel half and comes off
    after the buss half.
  - **The level is matched:** a reader that plays summing SHOULD match its
    level to the plain sum at 1 kHz and a low level, so that turning summing
    on changes the colour, not the level.
  - **Refused rows:** a row on a track that is not a group, or with a key the
    reader does not know, is reported and not played.

### 6.10 Keys and tuning systems (schema 1.8)

`key_map` is the key over time: a root pitch class and a scale, `scale_mask`,
whose twelve bits are the twelve 12-TET pitch classes counted from the root.

Since 1.8 (ADR-0103, ADR-0117, ADR-0178), a key may be defined over a
**tuning system** instead:
- **`tuning_systems`:** an equal division (`edo`) or a Scala scale
  (`scala`), and `period_cents`, the interval at which its degrees repeat.
- **`tuning_degrees`:** the degrees of one period. Degree 0 is the unison, at
  0 cents; the others rise, each under the period, each with an optional
  name.
- **`key_map_tunings`:** a key's tuning. A key without a row is 12-TET.
- **`key_map_degrees`:** a tuned key's members, counted from its root.

The rules:
- **Degree 0 sounds the key's root** as 12-TET tunes that pitch class.
- **A key with a tuning uses its degrees.** A reader that knows tunings
  ignores its `scale_mask`; a 1.7 reader sees only the mask.
- **Notes are unchanged:** a MIDI key and `tuning_cents` (§6.3.1). The
  tuning decides which pitches an editor offers; a note on one carries its
  offset.
- **A reader MUST report, and not use,** a tuning whose cents do not rise
  with the degree or do not stay under the period, and a key degree its
  tuning lacks.
- **No op writes these tables yet.** They arrive with scale-aware editing,
  together with `key_map`'s own ops (ADR-0178 d4).

---

### Marker notes and prompts (schema 1.10, N25)

`markers` retains its original position/cycle fields and both time bases.
`marker_details(marker_id, note, prompt)` is an additive child table with a
cascading foreign key to the marker. A missing row means empty note/prompt.
Strings are literal UTF-8; prompt execution is outside the format and these ops.
Existing markers are not rewritten on upgrade. Frozen 1.9 plus this table gives
the current schema; read-only older files see the usual empty TEMP table.

The marker ops capture enough state for undo, including details and unknown
columns. In-place edits restore columns in place rather than deleting marker
rows and cascading children. Empty details rows are permitted; undo preserves
the difference between an absent row and an empty row. The text projection
inlines note/prompt (omitting empty values), including linear cycle lengths.
The window reads immutable `Snapshot::markers` by stable id. Positions/lengths
retain their optional tick/nanosecond columns; id order is not display order.
Every field participates in comparison/sharing, including literal note/prompt.

## 7. Layer 2 — plugin state

```
plugin_refs    identity of a plugin: format, uid, vendor, name, version, path hint
devices        an instance of a plugin_ref on a chain
state_blobs    opaque device state, keyed by BLAKE3 hash, stored once
plugin_state   (device_id, stream_role, state_hash, format_hint)
plugin_params  (device_id, param_id, name, normalized_value, display_string)
```

`stream_role` exists because plugin state is not always one stream:

| Format | Roles |
|---|---|
| VST3 | `component`, `controller` (two separate `IBStream`s) |
| CLAP | `state` |
| AU | `classinfo` (the fully-qualified property-list dict) |
| LV2 | `state`, plus `files` for its file-reference extension |
| VST2 | `chunk`, or `params` if the plugin is not chunk-capable |

ADI hosts only the first two of those; the rest are here because the format records plugins it cannot load, so that a device is preserved rather than dropped. See §7.4.

Writing all of these into one column and hoping is the standard way DAWs lose
people's synth patches. They get separate rows.

### 7.1 The missing-plugin rule

`plugin_params` mirrors the plugin's parameters by name and value: every
parameter an op has written. It is the entire reason the project is still
workable when the plugin is missing, and when the plugin loads it can be newer
than the chunk (ADR-0142), because a chunk is recorded when the plugin signals a
change, not only at save:

- A writer that records a `plugin_state` chunk **MUST**, in the same
  transaction, rewrite every `plugin_params` row of that device to the value the
  plugin reports after the chunk. No row is then older than the chunk.
- A reader that loads a device's `plugin_state` **SHOULD** then apply every
  `plugin_params` row whose value differs from what the loaded plugin reports: by
  the rule above, such a row is an edit made after the chunk. A row the plugin
  already agrees with is not sent again, so a plugin whose parameters derive
  from its chunk is not fought.

A reader that encounters a `device` whose plugin is unavailable **MUST**:

1. preserve `plugin_state` byte-for-byte;
2. keep the device in the chain as a bypassed placeholder, retaining its position,
   its routing and its automation lane bindings;
3. surface the missing plugin's identity to the user — vendor, name, version and
   the path it was last loaded from;
4. re-inject the preserved state verbatim if the plugin becomes available later.

It **MUST NOT** silently drop the device, and it MUST NOT renumber the chain.
Dropping a device silently rewires the signal path, and the user finds out at
mixdown.

### 7.2 Opaque state is stored once, by hash

`plugin_state` holds a **hash**, not bytes. The bytes live in `state_blobs`,
keyed by their BLAKE3 digest, and op payloads and inverses reference the same
hashes (ADR-0038).

A VST3 chunk is opaque and routinely large. Storing it inline in `plugin_state`
and again in every `ops.inverse` that reverts to it makes the undo log the
largest object in the file, growing with the number of edits rather than the
size of the project. Two streams of one plugin, two devices loaded from the same
preset, and twenty tweaks that end where they started all cost one blob.

Writers **MUST** insert the `state_blobs` row before, or in the same transaction
as, any row or op that references it. Readers **MUST** treat a `plugin_state`
row whose `state_hash` is absent as a corrupt project, not as an empty state:
loading a plugin with blank state silently discards a patch, which is the exact
failure §7.1 exists to prevent.

Orphaned blobs — referenced by no `plugin_state` row and no live op — MAY be
collected during op-log compaction (§8.3) or an explicit vacuum. A blob that no `plugin_state` row
holds counts toward the history's byte budget (§8.3), and compaction collects
each blob that only its pruned steps named (SC-170). They MUST NOT
be collected at any other time, because an op that is only reachable through an
undo branch is still live. The optional `device.loadState` payload hash
`undoLiveHash` and the inverse hash `liveHash` also keep their blob reachable.

### 7.3 What undo covers, and what it cannot

Parameter changes are captured exactly. A VST3 host is told about every
automatable parameter change through `beginEdit` / `performEdit` / `endEdit`, so
one user gesture becomes one `device.setParam` op with a before and an after —
small, symmetric and coalescable.

Opaque internal state is captured at **boundaries**: preset load, device insert
and remove, plugin editor close, project save, and whenever the plugin calls
`IComponentHandler2::setDirty`. There is no VST3 guarantee that a host is told
when a plugin's non-parameter state changes, and plenty of plugins never say.

> A conforming implementation **MUST NOT** claim that undo restores every
> third-party plugin change. It restores every parameter change exactly, and
> opaque state to the resolution of the boundaries above.

This is a limitation of the plugin APIs, not of this format, and stating it is
cheaper than a user discovering it with an hour of sound design at stake.

### 7.4 What ADI hosts, and what it only records

These are two different lists and conflating them loses data.

**Hosted by this implementation: VST3, CLAP, and supported canonical ADI
built-ins** (internal references, ADR-0104/ADR-0188). Internal UIDs are stable
org.adidaw.builtin.<device-slug> identities from builtinCatalog(); they do not
name a disk binary or a user patch. A build without the backend, an unknown UID,
or a listed unavailable device follows the same placeholder rule below.
Adding third-party formats takes an ADR (ADR-0041). In particular ADI does not
host **VST2**, **AU** or **AUv3**, and no build option turns that on.

**Recorded by the format: whatever was there.** `plugin_refs.format` admits
`vst3`, `vst2`, `clap`, `au`, `auv3`, `lv2`, `ladspa` and `internal`, and it
will keep admitting all of them. A reader that meets a `format` it cannot host
**MUST** apply §7.1 unchanged: preserve the state byte-for-byte, keep the device
in the chain as a bypassed placeholder, and surface what is missing. It **MUST
NOT** reject the file and **MUST NOT** drop the device.

This is what lets a converter from a macOS Logic or Live project produce a valid
`.adi`. If the format refused the string `au`, such a project could not be
represented at all, and the converter's only choices would be to fail or to
silently discard every device — which is the exact failure §7.1 exists to
prevent. Refusing to host a format costs us code we do not write; refusing to
*name* it costs a user their session.

A third-party implementation that does host AU is conforming, and a `.adi` it
writes is readable here. That is the point of specifying the format separately
from the application.

#### Built-in sample roles (ADR-0192 d4)

A canonical built-in may persist a declared sample slot as plugin_state role
sample:<id>. The content-addressed CBOR state is versioned independently of the
project schema: kind=adi.builtin.sample, version=1, uid, slot and empty. An
occupied Color Cab slot also keeps the original mediaHash, sourceRate,
source_f32le mono backup and derived rate/kernel/target. Original media remains
in the ordinary media pool. The derived profile plays without the original;
the backup permits off-thread regeneration at another engine rate. Unknown
fields and unsupported versions remain opaque state beside a placeholder.
The decoder rejects invalid state before publishing any live change. Empty
state represents an identity sample; absence remains distinct for undo.

### 7.5 The expression route (schema 1.4)

```sql
device_expression_routes(device_id, route)   -- route: note_expression | mpe_midi | plain
```

How a device receives per-note expression: VST3 note expression, MPE over MIDI,
or plain MIDI with poly aftertouch (ADR-0097, ADR-0134 d7). **No row is Auto**:
the route resolves from what the plugin declares. A row records the user's
choice, and a reader **MUST** play the device on that route whatever its own
defaults say, because the route changes what the plugin plays. A reader that
cannot deliver the recorded route keeps the row and reports it. Written only by
ops (ADR-0146). A file older than 1.4 has no routes: every device is Auto.

### 7.6 The plug-in panel (schema 1.5)

```sql
device_panels(device_id)                          -- a row: the panel is configured
device_panel_params(device_id, ord, param_id)     -- its parameters, in order
```

The parameters a device shows as sliders in its panel (ADR-0150, ADR-0154).
**No `device_panels` row is the default**: a reader shows every modifiable
parameter of a plug-in that declares 64 or fewer, and none of one that declares
more, with a prompt to configure it. A `device_panels` row means the user
configured the panel, and it shows exactly its `device_panel_params` rows in
`ord` order, even none. A reader keeps a configured parameter the plug-in no
longer declares, shows it as missing, and does not drop the row. A file older
than 1.5 has no panels: every device shows the default.

**Hosted X-Y assignments (SC-326, staged for 1.46).** The optional
`device_panel_axes` row belongs to the device. Its `x_param_id` and
`y_param_id` name different plug-in parameters by ID. NULL leaves that
axis unassigned. With neither axis assigned there is no row. Assigning
an axis on the default panel leaves that panel at its default. Choosing
a temporary parameter adds it to the configured list in the same edit.

---

## 8. Layer 3 — session state, and the op log

### 8.1 The op log

```sql
ops(seq, txn_id, parent_seq, ts_utc, actor, actor_detail,
    op_type, target_kind, target_id, payload, inverse, tags)
```

Every mutation to Layers 1, 2 and 4 **MUST** append an op row in the same
transaction that performs it (§3.5).

- `actor ∈ {user, agent, script, import, migration, remote}`. This column is the
  accountability record for the AI agent: *"what did it change, and when"* is a
  query, not a forensic exercise.
- `actor_detail` names the specific agent, model, script or importer.
- `txn_id` groups ops that must undo as one unit. An agent action, however many
  individual edits it makes, is one `txn_id` and therefore one Ctrl-Z.
- `inverse` holds the data needed to revert, so undo never has to replay from the
  beginning.
- `parent_seq` makes the history a **tree, not a stack** (§8.2).
- Since 1.6 each op also has a client and a Lamport clock, beside it in
  `op_clocks` (§8.8).

### 8.2 The undo tree

`op_branches(id, name, head_seq, created_utc, is_current)`. The current branch
is the row with `is_current = 1`, and exactly one row has it — enforced by a
partial unique index, not by convention.

It lives there rather than in `session_state` because `session_state` is an
untyped key-value store: a branch pointer held there has no foreign key, so
nothing stops it naming a deleted branch. See ADR-0026.

Undoing and then doing something new does not destroy the branch you left; it
forks. This gives "try the agent's arrangement, don't like it, go back, and still
be able to return to it" — which for an AI-assisted DAW is not a luxury, it is
the difference between the agent being usable and being frightening.

### 8.3 Compaction

Active undo is capped at **2,000 transactions or 1,000 decimal MB**, whichever
is reached first (ADR-0203 d13, superseding the old 10,000-op / 90-day policy).
A transaction is one step, however many op rows it contains. A project may lower
these budgets. `adi_meta` keys `history.undo.max_transactions`,
`history.undo.max_bytes`, `history.undo.collaboration` and
`history.undo.uploaded_through` hold the owner/sync policy; absent keys use the
default local budgets. The obsolete `oplog_max_entries`/`oplog_max_age_days` keys
remain readable extension metadata and do not control this implementation.

Compaction runs in an optional savepoint inside the same SQLite transaction as
a new journal commit, before its final caller hook. Recoverable retention failure
rolls back only that savepoint and returns `CommitResult::retentionWarning`; the
edit, clock rows, caller hook and applied-batch delivery continue. A final caller
hook may still reject the whole edit. Explicit compaction returns its own failure
result without modifying history. Fatal storage errors that prevent SQLite from
committing remain actual write failures. An owner that edits interactively (the
window's document) may defer it (SC-171): an edit that takes the history over a budget,
but by no more than a tenth, commits without compacting, and the owner compacts the same
way at a quiet moment between edits. Compaction can also be requested explicitly. It replaces
an oldest complete prefix with one replayable checkpoint, retaining the prefix's
last op as a root (`parent_seq`, `inverse` and `sel_before` NULL). The root is not
an undo step. Compaction triggers only above a hard budget, then targets 90% of
both limits (integer floor, at least one): 1,800 transactions and 900 decimal MB
at the defaults. Whole transactions are removed; upload acknowledgement or the
newest transaction can stop the pass before that low-water mark. The newest complete transaction is retained even when that one
transaction alone exceeds the byte budget. No partial transaction is pruned.

ADR-0213 requires named snapshots and dead ends to remain openable/revertible as
row-deduplicated stored states before compaction crosses their positions. The
schema 1.21 implementation stores every crossed named snapshot and branch head,
and every retained line's frontier, before pruning. A dead-end/redo tip without a
branch receives a system branch name before its bridge is discarded. Named and
origin snapshots remain openable and revertible independently of the active undo
window. Their old edit steps may compact; their stored state never blocks the
active budget. In
collaboration mode no seq after the contiguous upload acknowledgement may be
compacted; a missing acknowledgement protects the entire log. Protections can
leave the active history above its budget; the API reports `protectedHistory`.
Automatic daily snapshots are compactable: they never stop a pass, and their
metadata/daily reference is removed if its point is pruned. Legacy embedded-media
rows also protect the log until extraction, because the
current schema deliberately forbids reinserting their old embedded rows.

The byte budget counts retained non-ephemeral payload, inverse and selection
bytes, UTF-8 metadata bytes, and an 80-byte fixed allowance per op. It excludes
the checkpoint, media/content pools and SQLite page/WAL overhead; it is not a
limit on the whole project file. Ephemeral audit rows in a compacted prefix are
removed only within the same safe uploaded boundary. Metadata roots are excluded
from this accounting, including roots holding named snapshots or inactive branches.

Schema 1.19 adds `history_checkpoint(id, base_seq, state)`, one row with id 1.
The CBOR state envelope has format 1, the writer's schema major/minor, and typed
rows/column names for every project-state table covered by `digestProject`.
Integer, REAL, TEXT, BLOB (including empty BLOB) and NULL are distinct. UI state,
journal/audit metadata and locks are excluded. Checkpoint capture temporarily
rewinds to the boundary inside a savepoint, reads the state, then rolls back the
savepoint; the live project, head and UI remain unchanged. Checkpoint replacement,
root retapping, old-op/clock pruning and orphan audit cleanup commit together.
A recoverable checkpoint failure rolls back compaction, preserving the committed
edit and reporting the deferral. No partial checkpoint, hash object, root change
or pruning can escape the optional savepoint.

Schema 1.20 adds immutable `history_state_rows(hash,data)` and
`history_state_manifests(hash,data)`, plus `history_checkpoint_content(id,state_hash)`
linking the current checkpoint to its content manifest. Keys are lowercase BLAKE3
hashes of exact CBOR bytes. Rows retain the typed cell arrays; manifests carry
format/schema version, table names, columns and sorted row hashes, preserving
row multiplicity. Unchanged rows and repeated complete states are reused, and
reads validate every referenced hash. These tables are history metadata excluded
from the musical digest. The one format-1 whole-state image in `history_checkpoint`
remains available to older replay readers; historical content does not require
another whole-state copy per checkpoint.

Schema 1.21 adds `history_roots(seq,state_hash)` and
`history_origin_root(id,root_seq)`. A root is internal `history.root` metadata with
CBOR `{state_hash: Text}`, no parent, inverse or selection. It reuses a complete
old boundary's sequence or, for an original null origin, receives a synthetic
metadata sequence and migration attribution/clock. The latter can be newer than
its real edit descendants; only a root-parent edge may run backwards in numeric
sequence order. Existing snapshot and branch references name these roots. Roots
are structural metadata, never accepted journal submissions, and are hidden from
Undo/Redo, `recent` and timeline steps. Branch/Snapshot DTOs expose optional
`storedStateHash` for exact-root anchors. The current legacy checkpoint and its
content link follow the current line's root; other roots have only shared row
objects and manifests. Capture, normalization, verified restoration and all graph
changes occur under the same retention savepoint. No domain or UI change escapes
capture. Unreferenced old root records can be removed after references are moved;
content object collection is separate from this active-log budget.

Same-baseline Undo/Redo and navigation still apply the recorded real edits.
Cross-baseline branch/snapshot navigation defaults to refusal before mutation,
with `Result::sessionReloadRequired`. A caller that has stopped/fenced its Session
may pass `StoredRestore::SessionReloadPrepared`; the engine installs the verified
baseline and replays its retained ancestry atomically. It publishes one
`ReplayBaseReset` without invented op records. This invalidates pending ParamOps;
it does **not** instantiate or rehydrate plugins. The caller must reload the
Document/Session before resuming audio. Existing UI callers must adopt this
contract to open stored points. Target UI/session metadata is preserved. The
immutable `state_blobs` pool is merged and collision-checked across restores,
so a later branch's state hashes remain resolvable, as with ordinary Undo.

For replay, hold one read transaction on the source while copying its checkpoint
and retained log. `History::restoreReplayBase(source, emptyJournalTarget)`
installs the domain state atomically, preserving target UI metadata, and returns
`baseSeq` and `retainedSeqs`. Replay exactly those current-ancestry sequences in
returned order, excluding every metadata root, inactive branch and current redo
tail. Numeric `seq > baseSeq` is insufficient for independent roots and synthetic
origins. With no checkpoint, baseSeq is zero and the returned current ancestry
starts at the original root. Immutable plugin resources needed by retained steps
are copied as well. A nonempty
or read-only target, malformed data or incompatible schema is refused without
changing target state. `restoreStoredSnapshot(source, snapshotId, emptyTarget)`
opens an archived point from a writable or read-only source without moving its
head; its verified stored root needs no retained replay. A point still inside
the stepwise window is refused by that helper and uses ordinary copy/navigation.
Checkpoint bytes are content, never a new undo operation.

### 8.4 UI and session state

`ui_view` and `session_state` keep project-scoped view and performance state:
track heights, fold states, zoom, scroll offsets, selection, playhead, loop,
mixer layout, visible panels and the last-used tool. Floating and plug-in window
places belong in `ui_view`, with their monitor identity and the display's area
(ADR-0180 d3, d7). A restored rectangle alone is not a portable window place.

The main window's and Settings window's places are application-scoped, in the
App record `window.places`, not in the project: each entry carries
`{display, area, rect, fullScreen}` (ADR-0203 d11, ADR-0129 d3; WIN-02).
The schema's `window_state` table is reserved and currently has no writer; it is
not the home of these application window places. This describes their assigned
storage; WIN-02 owns the window's placement and display-change behavior.

Reserved `session_state` keys for Arrangement positions and saved performance controls:
`transport.metronome` is a JSON boolean; `transport.loop` is JSON
`{"on": bool, "start": ticks, "end": ticks}` with `0 <= start < end`.
The brace's `start` and `end` are the shared, undoable loop and punch positions
(ADR-0269 d9). `transport.loopEnabled` is a JSON boolean that saves the independent
Loop switch. When that key is absent, the reader uses `transport.loop.on` from
older files.
`transport.metronomeOptions` stores the Boolean `recordingOnly`, off by default.
Integer `rhythm` selects Auto (0, default), 1 Bar (1), 1/2 (2), 1/2T (3), 1/4 (4),
1/4T (5), 1/8 (6), 1/8T (7), 1/16 (8), or 1/16T (9). Without `rhythm`, the legacy
Boolean `eighthNotes` selects 1/8 when true and Auto otherwise. Writers keep `eighthNotes`
true for 1/8 so older readers retain that choice. Integer `sound` selects Classic
(0, default), Wood (1), or Click (2). Older projects that used Bell (2) now play Click. The click-only `levelDb` accepts
numbers from -70 to +12 dB, with a default of 0 dB for older projects.
`transport.countIn` is a JSON integer in `0,1,2,4` bars (`0` is None).
`transport.punch` is JSON `{"in": bool, "out": bool}`. Punch-In excludes audio
before the loop brace. Punch-Out ends a linear recording at the other edge.
With Loop active, the transport wraps at that edge and begins the next pass.
`transport.songStart` is a JSON nonnegative int64 tick; absence means the insert
marker/active selection supplies the default start. Clearing the override removes
its key. Count-In applies to recording starts only; it never shifts the saved
song point. Readers reject nonintegral, out-of-range and malformed values.
Absent keys mean click/loop and both punch markers off, no count-in/song-start override, and an initial
four-bar 4/4 window at zero.
Switches and the other performance controls use ephemeral transport ops that
update settings and audit rows in one transaction. Readers ignore malformed session
values and use defaults. `Snapshot::transport` exposes them without sharing mutable
driver state. The session converts loop tick bounds through the tempo map at its
sample rate.


`cue.controls` stores JSON performance controls: `cue` (mode, default false),
`sip` (Solo in Place, default true), `first` (even stereo-pair index 0..62,
default 0), `db` (Cue Volume -150..+6, default 0), `reference` (audition track id,
0 for none/default role), `reference_on` (default false), and `selected` (sorted,
unique positive Cue track ids, default empty). Missing/malformed values use
defaults. Cue selection is independent of a track's musical solo flag. These
commands are ephemeral and transport-scoped, saved atomically with audit rows,
excluded from undo and musical digests. `Snapshot::cue` exposes the settings.
Its `projectReferenceTrack` is derived from the optional native role column,
never serialized into this metadata. `referenceFromRole` distinguishes a zero
(default-role) preference from an explicit audition target, so changing the native
role still takes effect after a Cue Volume/output edit. Reference designation belongs to project
format N38; an explicit performance audition target is not a substitute role.

Since schema 1.31 (ADR-0291), `cue.controls` writes `output_ref` (Cue) and
`main_output_ref` (Main) as `ext:stereo:L` or `ext:mono:N`. Physical numbers
are one-based, 1 through 64, with stereo pairs starting on 1 through 63.
The existing `cue.setOutput` and `mixer.setMainOutput` operations each take
`output_ref`. Readers still accept the old zero-based stereo pair indices
`first` and `main_first` (both operations used `first`). Absent Main means 1/2.
These are saved performance controls in the existing session row. Where the
1.31 routing tables are absent (an older song opened read-only), writers
retain the old stereo indices and refuse `output_ref`.

The monitor identity matters: restoring a plugin window to `x=3200` on a machine
that no longer has a second monitor puts it offscreen. Readers MUST clamp
restored windows to the currently available display arrangement.

### 8.5 Controller maps

`controller_maps` holds project-scoped MIDI/OSC/HUI bindings — control surfaces,
Stream Deck actions, Continuum mappings — with takeover mode (jump / pickup /
scale) per binding. Project-scoped rather than global, because a template for
orchestral mockups and one for a club track want different mappings, and because
a project handed to a collaborator should arrive with its controller layout
intact.

### 8.6 History snapshots (schema 1.3)

```sql
history_snapshots(id, name, op_seq, branch_id, created_utc, auto)
```

A history snapshot is **a name on a point in the log** (ADR-0128). It copies
nothing. `op_seq` is the head when it was taken (NULL: the root, before any op),
and `branch_id` records the branch that was current then. `branch_id` is a
record, not a pointer: a later fork can leave that branch holding another line,
and `op_seq` is what a revert follows (ADR-0140). This is not the `snapshots`
table, which holds mixer snapshots and track versions (Layer 1, OPS.md §9.9).

- **Revert never discards.** It moves the head to the snapshot's point by
  rewinding to the common ancestor and replaying forward, in one transaction,
  on the same branch or across branches. Whatever the head's line held beyond
  that point MUST stay reachable. If no other branch holds its tip and redo from
  the snapshot's point does not lead there, the writer creates a branch for it,
  named `before revert to '<name>'`.
- **Metadata, not ops** (ADR-0128 d5). Taking, renaming and reverting append no
  op row and are not undoable. The replay digest does not cover the table.
- **The automatic name** is `<Project Name> <YYYY-MM-DD HH:MM>` in local time,
  "Untitled" for an unnamed project. The time and the local offset are supplied
  by the caller. A writer MUST NOT stamp `created_utc` from inside the history
  layer, so that tests and replays are exact.

ADR-0203 d13 adds the owner-driven daily automatic point: one local date per
changed day, refreshed after completed edits/undo/redo; unchanged opens create
nothing. `DailyHistorySnapshots` receives the caller's time and UTC offset and
persists its date marker in `adi_meta`. Renaming promotes automatic to named.
Persistent snapshots are capped at 10,000 locally / 100,000 in collaboration;
only oldest automatic points may be evicted. Named-only exhaustion blocks new
points. Eviction and publication are one transaction. Explicit user removal,
like rename, changes metadata without an op. There is no autosave timer.

A file older than 1.3 has no `history_snapshots` table; a 1.3 reader treats that
as "no snapshots".

A history state saved by an older minor lacks the markers that the song's
own minor writes. Restoring it, by any path, writes them again: from 1.30,
`org.adidaw.clip-warp/settings` at id 0 (§6.4); from 1.31,
`org.adidaw.track-routing/audio_io` at id -1031 (§6.7). No allocator hands
out either id and neither marker moves max(id), so the edits recorded
around that state still Undo and Redo, and a row inserted with no id gets
the id it got before. 1.33 and 1.34 write no marker, so they have none to put back.

### 8.7 Agent requests (schema 1.4)

```sql
agent_requests(txn_id, request, actor_detail, created_utc)
```

What the user asked the agent, beside the transaction it produced (AI-AGENT
§6.8, ADR-0146). A writer that commits an agent's changeset **MUST** write the
row in the same transaction as its ops, with `actor_detail` equal to theirs.
Log metadata, like the ops rows: not an op, never undone, not in the replay
digest. `created_utc` is supplied by the caller. A file older than 1.4 has no
requests recorded.

### 8.8 Op clients and clocks (schema 1.6)

```sql
op_clients(client_id, label, first_seen_utc)
op_clocks(seq, client_id, lamport)
```

Who wrote each op, and a Lamport clock to order it by, so that a future remote
session can merge two clients' logs (§12 item 6, ADR-0161).

- **A client is one open Store** of one application on one machine: 32
  lowercase hex characters, random, new each time a Store is opened. It is not
  a person. `ops.actor` and `actor_detail` still say user or agent. `label` is
  for display only.
- **A writer MUST add an `op_clocks` row in the same transaction as each op
  row.** It MUST register its client in `op_clients` first, in that transaction.
- **`lamport`** is one more than the greatest clock the writer has seen,
  counting every `op_clocks.lamport` in the file and every `ops.seq`. Ops within
  one transaction take consecutive clocks. A client that later receives another
  client's ops advances past their clocks before it writes again.
- **`(lamport, client_id)` is unique**, and it is the op's identity across
  clients. Ordering by it respects causality: an op written after another was
  seen has a greater clock.
- **An op with no `op_clocks` row predates 1.6.** It reads as client unknown,
  lamport = `seq`.
- **Log metadata.** Like the ops rows, these are not ops, are never undone, and
  are not in the replay digest.

---

## 9. Layer 4 — extensions

```sql
extensions(id, ns, key, scope_kind, scope_id, criticality, min_reader, data, mime)
```

- `ns` is a reverse-DNS namespace: `org.adidaw.experimental.foo`,
  `com.vendor.thing`. The `org.adidaw.` prefix is reserved for us.
- `scope_kind` / `scope_id` attach the row to any object — project, track, clip,
  device — so extensions are not forced to be project-global.
- `criticality ∈ {advisory, essential}`.

### 9.1 Rules

1. A reader **MUST** preserve extension rows it does not understand, byte for
   byte, across a load/save cycle.
2. A reader **MUST NOT** fail to open a project because of an unknown extension.
3. A reader that encounters an unknown `essential` extension **MUST** warn the
   user before render, export or bounce, naming the `ns` and `key`. It **SHOULD**
   warn on open. It **MUST NOT** silently produce audio that omits it.
4. `min_reader` lets a writer state the minimum schema version that can
   *interpret* the row, so a reader can tell "newer than me" from "foreign".

Rule 3 is the one that separates this from every "we'll just ignore what we don't
know" format. Silent degradation at render time is data loss with extra steps.

---

#### Auto Filter with two cutoffs (SC-480)

Auto Filter keeps its v1 and v2 slope and sidechain choices. The ten original
Type choices keep their ordinals, from LP (0) through Vowel (9). A reader
with SC-480 decodes a legacy normalized Type as `round(position * 9)`
before displaying it on the eleven-choice menu. A stored real ordinal
takes precedence. The last choice, Low + High (10), uses Frequency (id 3)
for High Cut and Low Cut (id 43, 20 Hz to 20 kHz, default 120 Hz) for the
other edge. Each has its own automation lane. Both receive the same LFO
and envelope movement in octaves. A full preset with id 43 uses the
eleven-choice Type scale. Older presets without it keep the ten choices.

The essential project extension `org.adidaw.builtin.auto-filter/low_high`
has no payload and `min_reader` zero. A song needs it while a filter uses
the new Type, a nondefault Low Cut, a Low Cut automation lane or a macro
mapping to Low Cut. Removing the final use removes the marker. Registering
an ordinary filter does not add it. The existing v2 `parameter_version`
marker has its own lifetime, tied to the plug-in reference (ADR-0287).
A v2 reader predating SC-480 understands that earlier marker alone.
Readers without SC-480 must refuse playback of a song marked `low_high`
under the same exception to rule 2 as ADR-0287 decision 4.

Each Type automation lane starts on the original ten-choice scale. Its
first Low + High value adds the essential extension
`org.adidaw.builtin.auto-filter/type_11` with `scope_kind=automation_lane`,
the lane ID as `scope_id`, no payload and `min_reader` zero. In the same edit,
convert the default, every Arrangement and clip point, and saved curve
endpoints to `round(position * 9) / 10`. Undo restores the original bytes.
A marked lane keeps the eleven choices until deletion, even if all its
Low + High points are replaced. Vowel is 1 on an unmarked lane and 0.9
on a marked lane. Copying a whole lane preserves its scale. Pasting
points converts them to the destination scale, expanding it first if
needed. A reader that does not know the extension must refuse playback.
The two essential extensions are independent. Neither changes the schema
minor or the device reference version.

### 9.2 Native editing metadata (schema 1.12, N17)

These two core tables are additive; schema 1.9 stays frozen. They carry
playback semantics, rather than foreign extension data.

The optional clip_playback_details row carries nullable in_tension and
out_tension in [-1,1]. NULL retains the original curve arithmetic; explicit
zero uses the shared continuous evaluator. No row and zero fade lengths
remain Create Fades on Clip Edges off.

Nullable content_offset_ns, loop_begin_ns, loop_end_ns and source_end_ns
pin unwarped source clocks independently of placement tempo. The loop is
[begin,end), never a duration rounded separately. Absent clocks retain the
legacy tick conversions. An explicit End limits nonlooped playback; the
immutable source window still bounds every read. Editing never changes
that source window merely to move or split a clip, preserving SRC phase.

Nullable in_begin_ns, in_end_ns, out_begin_ns, out_end_ns retain the original
fade domain on the unrolled source clock (before loop wrapping). Each pair
is absent together or has end > begin >= 0. Fade-in progress is
(unrolled position - begin)/(end - begin); fade-out uses
(end - one sample - unrolled position)/(end - begin). This preserves a fade
even when Split cuts through it. A fade handle edit clears that side's retained
domain and uses its new local length. Snapshots expose all clocks and tensions;
the projection includes explicit zero. Every field participates in sharing.

Since schema **1.13**, clip_warp_fade_domains carries the corresponding
in_begin_ticks/in_end_ticks/out_begin_ticks/out_end_ticks pairs for Warp audio.
They name the unrolled source musical clock, with the same nullable-pair and
nonnegative increasing constraints. They never reuse the nanosecond columns.
Playback projects them through the tempo integral at placement minus the
source content offset; a tempo edit therefore rebuilds their sample domains.
Split/copy retains both original pairs on every piece without creating an
internal edge fade, including inside a loop or an overlapping fade. A handle
edit clears only that side's musical pair; its inverse captures the complete
optional typed row. No row preserves local fade behavior. All four values
participate in snapshot sharing and the textual projection. Schema 1.12 is
frozen unchanged, and older read-only files receive an empty TEMP projection.

The automation_segment_ranges table identifies a native automation_data row
and its zero-based storage record ordinal, with the same nullable clip owner.
The unique (data_id,record_index) key carries progress_begin, progress_end in
[0,1], begin < end, and finite source_first, source_last. Interior evaluation
uses the outgoing record's original curve/tension at begin + x*(end-begin),
between the original source values (on a fader's lane, in §6.3.3's meter
depth). The stored endpoints remain authoritative
at x=0 and x=1. It does not refit a nonlinear curve after trimming it. Ordinals
also work for unassigned/zero point IDs. Copy remaps data/clip IDs; row edits
remap ordinals and capture inverses. Invalid ranges refuse the entire lane.
Direct blob replacement refuses data with retained ranges: replace the data
and its ranges in one captured edit. Clip envelope playback remains a later
engine item; preserving its bytes does not imply it is played.


## 10. Media

### 10.1 The pool

`media_files` is a content-addressed pool:

```
id, hash_blake3, orig_name, rel_path, abs_path_hint, sample_rate, channels,
frames, format, duration_ns, embedded, size_bytes, imported_utc, missing
```

`embedded` is always 0 from schema 1.1 (§10.5).

Content addressing by BLAKE3 gives us, from one column: deduplication (the same
sample dropped in twenty times is one file), integrity verification (detect a
truncated or replaced file *before* it renders as silence), and reliable relink
(find a moved file by content, not by guessing at names).

### 10.2 Resolution order

A reader resolving a media file **MUST** try, in order:

1. `rel_path` relative to the `.adi`;
2. registered project media folders (the project's `audio/` first);
3. `abs_path_hint`;
4. the user's configured search paths, matched by `hash_blake3`;
5. mark `missing = 1` and surface a relink prompt.

A reader of a schema 1.0 file that still holds embedded media **MAY** resolve
it from `media_blobs` first; a writer **MUST** extract it (§10.5).

Imports and relinks of external media retain `abs_path_hint` alongside `rel_path`
when both can be represented. A move of the `.adi` alone can then recover the
original sample while a move that includes the sample still uses the relative path.
A candidate with different content can be skipped while resolving a moved
external link if another candidate matches the stored hash. An unresolved hash
mismatch **MUST** be reported.

### 10.3 Referenced, always

Media is **referenced**, never copied into the database (ADR-0127). A 4-minute project that touches a
90 GB sample library must not become a 90 GB file.

### 10.4 Collect and Export

The database holds device state (`state_blobs`: plugin chunks, custom
wavetables, preset blobs) and event streams, and never a media file. To share or
archive a project, **Collect and Export** copies every referenced file into the
project's `audio/` folder, verifies each against `hash_blake3` (a mismatch stops
the export and names the file), rewrites its `rel_path`, and writes the `.adi`
and `audio/` into one ZIP64 archive, audio stored uncompressed. Extracted
anywhere, every relative path resolves (ADR-0127).

### 10.5 The retired embedding tables

Schema 1.0 could embed audio in `media_blobs`, flagged by `media_files.embedded`.
From 1.1 both are **retired**: kept in the DDL, empty, and locked by three
triggers that refuse an embedded flag and any blob chunk (ADR-0136). They are
not dropped because §11 promises that a 1.0 reader opens any 1.x file, and a
1.0 reader queries them. They are removed at schema 2.0. A 1.0 file that holds
embedded media is reported by `check` as an error (`media.embedded`) and must
be extracted before it is written again.

---

## 11. Compatibility rules

`user_version = schema_major × 1000 + schema_minor`.

| Situation | Required behaviour |
|---|---|
| `schema_major` > reader's | Open **read-only**. Offer Save As a copy. Never write. |
| `schema_minor` > reader's | Open read-write. Preserve unknown tables and columns. |
| Unknown table | Leave untouched. It survives because we never rewrite the file wholesale. |
| Unknown column | Leave untouched. Writers MUST use named-column `INSERT`/`UPDATE`, never positional. |
| Unknown extension | §9.1 |
| Unknown blob `rec_size` | §6.3 — stride by the header, preserve the tail |
| Unknown enum value | Treat as the documented default for that column and preserve the original on save |

**Writers MUST NOT use `SELECT *` or positional `INSERT`.** Both break silently
the moment a column is added, and "silently" is the operative word.

### 11.1 Upgrading an older minor (ADR-0144)

A minor normally only **adds** objects (tables, indexes, triggers). The explicit
1.9 default change below is its one exception. That is what makes an older file upgradable in place, and
`validate_schema.py` check 9 enforces it against the frozen schemas in
[`history/`](history/).

| Opening a file of our major with an older minor | Required behaviour |
|---|---|
| **for writing** | Upgrade it before anything else reads or writes it: in **one transaction**, create each later minor's objects in minor order, set `adi_meta.schema_minor`, and set `user_version` **last**. If any step fails, roll back everything: the file stays at its old version and the open fails with a clear error. |
| **read-only** | Never write. Every table the file lacks reads as **empty**. The reference implementation creates empty `TEMP` tables of the same names on its own connection, in one place (`Store::open`), so every reader is covered. |

Schema 1.11 adds only `mixer_pan_settings`; the frozen mixer_strip definition
is unchanged.

Schema 1.30 adds only `clip_beat_origins` and `clip_warp_settings`, both
empty, and writes one row: the essential project marker
`org.adidaw.clip-warp/settings` with minimum reader 1030, under id 0
(§6.4). The upgrade writes it outside the op log, so it must not take an id
that an older edit's Undo puts a row back under, nor change the id that
SQLite gives a row inserted with no id (max(id)+1). No
other row is written, and the Warp maps of existing clips are kept byte for
byte. An older ADI without the Warp code names the marker and refuses to
play or render a 1.30 song. ADI has not been released, so no build of that
kind is in anybody's hands.
1.29 stays empty (ADR-0318 d12).

Schema 1.31 adds only `track_inputs`, its index `track_inputs_source` and
`track_outputs`, all empty, and writes one row: the essential project
marker `org.adidaw.track-routing/audio_io` with minimum reader 1031, under
id -1031 (§6.7). The 1.30 marker at id 0 already keeps max(id) at 0 or
above, so the new row takes no id an older edit's Undo puts back and
changes no id SQLite gives a row inserted with no id. No route is written:
every track of an older song keeps its destination, its input and its
sends. An older ADI without the track-routing code names the marker and
refuses to play or render a 1.31 song. ADI has not been released, so no
build of that kind is in anybody's hands.

1.32 stays empty (ADR-0318 d12). SC-562's triplet table, staged under that
number, stays in `pending/` and takes a free number when it lands.

Schema 1.33 adds only `midi_clip_programs`, empty, and writes no row: no
clip of an older song gains a Bank, Sub-Bank or Program, so every clip
sends what it sent before. As staged, it has no marker. A build of 1.31
opens a 1.33 song under §11 for writing, with the sentence for a newer
format, and keeps every row; main's builds read the table and send the
selectors. A reader without the SC-56 code would play the clips without
their selectors. ADI has not been released, so no build of that kind is in
anybody's hands.

Schema 1.34 adds only `clip_ram`. It writes one row for each Session audio
clip whose `clip_launch.ram_mode` is on, so a copy of it to the Arrangement
keeps that choice; every other clip gets none and streams as before, and
the launch rows are not changed. What plays does not change: a Session clip
still launches by its launch row. As staged, it has no marker: a reader
without `clip_ram` streams the same sound from disk. A build of 1.33 opens
a 1.34 song under §11 for writing, with the sentence for a newer format,
and keeps every row, since main's builds read the table when a song has
it. ADI has not been released, so no older build that would drop the flag
is in anybody's hands.

Schema 1.14 adds only track_recording_options, keyed by track_id. It stores
record_enabled/record_grid, play_enabled/play_grid/play_forgiveness_ms and
keep_monitoring_latency. Missing rows use Rec-Q on at 1/16, Play-Q off at 1/16
with zero forgiveness, and Keep Monitoring Latency on (ADR-0132 d8/d10,
ADR-0133). Grid switches retain their selected grid when disabled. New-track
producers capture inherited app defaults explicitly, never during op replay.
Existing rows and native table definitions are unchanged; the 1.9 schema is
frozen under history/schema-1.9.sql.

Schema 1.15 adds return_send_taps, a nullable-by-absence return-owned Pre/Post
choice (ADR-0203 d3). Migration creates the empty table and preserves legacy
per-send taps, including mixed values. The native return command records a
choice even with no sends and normalizes all incoming taps as one undoable edit.
An explicit choice controls new incoming sends; legacy rows remain audible as
stored until the return is explicitly set. Readers expose the legacy mixed state.

Schema 1.9 changes `project.sample_rate`'s default from 48,000 to 44,100 Hz
(ADR-0203 d18). Its migration rebuilds only `project`, copying every stored value
and restoring its indexes/triggers in the same transaction. Existing rates are
not resampled or overwritten. A nonstandard column or incoming extension
foreign key that prevents a safe copy fails the migration and leaves the file
unchanged. This is the named exception to additive minor migrations; other
objects retain their previous definitions.

- Existing rows are never rewritten or dropped. A 1.0 file with embedded media
  is upgraded as it is; the 1.1 triggers refuse only **new** embedded writes, and
  extracting the old media is a separate, explicit operation (ADR-0127 d3).
- The objects are created from the current `schema.sql`'s own statements, so an
  upgraded file matches a fresh one, ignoring comments inside a `CREATE`
  (SQLite stores those verbatim). The 1.9 project rebuild is the exception.
- An editor saves a safety copy of the original before it upgrades. Where the
  disk takes no copy, or has no room for the upgrade, the file stays as it is
  and opens **read-only**, as above.
- A **newer** minor is never touched: no upgrade, no downgrade, no rewrite of
  `user_version`. A newer **major** opens read-only, as above.

Major version bumps are the expensive kind and we expect to make very few. The
mechanisms in §6.3 (blob tails), §9 (extensions) and the "unknown column"
rule exist specifically so that almost everything can be a minor bump.

---

## 12. What is deliberately not decided yet

Named here so they are visible gaps rather than accidental omissions:

1. ~~**Op payload encoding.**~~ **DECIDED** — CBOR (RFC 8949), encoded via
   `nlohmann/json`. Self-describing, so a newer version's op can still be
   inspected and preserved by an older reader; deterministic encoding is
   specified (§4.2), which matters because payloads reach content hashes and the
   text projection. See ADR-0016.
2. **The full op vocabulary.** Every op type, its payload and its inverse. This
   is a large document of its own and it gates the agent work.
3. **Score/notation data.** Cubase's score editor needs engraving information
   (enharmonic spelling, stem direction, beaming, layout) that is *not* derivable
   from MIDI. Reserved as Layer 1 tables, unspecified.
4. **Chord track and Expression Maps.** Both need native schema. Sketched in
   `key_map` and reserved; not specified.
5. **Video.** A video track kind exists; frame-rate/timecode/pull-up handling is
   not specified.
6. **Collaboration.** The op log is the right substrate for it, and since 1.6
   every op carries a client and a Lamport clock (§8.8). Still undecided, and
   not to be foreclosed:
   - **The conflict model.** Server-ordered, as Figma and Excel co-authoring
     are, or peer CRDT.
   - **Row identity when two clients create at once.** Ops already carry the
     ids they create (`clip.create` names its id), so client-partitioned ids
     need no schema change.
   - **Concurrent reordering.** The `ord` columns are integers; two clients
     inserting at one position need fractional or sequence ordering.
   - **Media and plug-in state** travel by BLAKE3 hash, as they already do on
     disk.
7. **Encryption / signing.** Out of scope. Note that SQLCipher exists if we ever
   want it, and that it changes the file header — so a `.adi` cannot be both
   encrypted and recognisable by `application_id`.

---

## 13. Reference

- Normative DDL: [`schema.sql`](schema.sql)
- Design rationale and rejected alternatives: [`RATIONALE.md`](RATIONALE.md)
- Decision log: [`../DECISIONS.md`](../DECISIONS.md)
- Feature scope this format must eventually carry: [`../FEATURES.md`](../FEATURES.md)
- Agent architecture built on the op log: [`../AI-AGENT.md`](../AI-AGENT.md)

Schema 1.17 adds frozen_renders: immutable whole-track dry/wet cache media,
format, causal fingerprint, installed identities and the original arm switch.
The original clips, parameters and state blobs remain intact. See ENGINE-FREEZE.md
and OPS.md for preparation, native validation and undo semantics.

Schema 1.18 adds frozen_groups: a cached group root and CBOR descendant
membership with pre-freeze arm switches. It adds no columns to schema 1.17.
See ENGINE-FREEZE.md for the inactive-child audio routing tradeoff.

### Device key taps (schema 1.22)

`routing_key_taps(routing_id,tap)` belongs to its `routing` row (delete cascades).
`tap` is `pre_fx`, `post_fx` or `post_mixer`; absent means Post Mixer. It is only
used for a sidechain from a track into a leaf device. Post Mixer follows the
source fader, pan, mute and solo; the two earlier taps do not. The key enters
that device's sidechain bus and never its channel's main junction. Device and
track removal capture the connection and tap together for one Undo. N-bus and
arbitrary key channel remapping are outside this first device-key contract.

### Individual send taps (schema 1.23)

`routing_send_taps(routing_id,tap)` belongs to its `routing` row (delete
cascades). `tap` is `pre_fx`, `post_fx` or `post_mixer` and is chosen for one
send (ADR-0245 d10). An absent row inherits the return's tap, or the row's
legacy `pre_fader` where the return has no explicit choice; the migration adds
only the empty table, so no existing send changes its sound. OPS.md
`routing.setSendTap` has the edit and its undo.

### Clip Volume and fades (schema 1.24)

`clip_volume_envelopes(clip_id,data)` belongs to an audio clip and is removed
with it. The BLOB holds a versioned CBOR record of level points in increasing
absolute, forward source-file frames. Placement, Warp, reverse, and trims
preserve those coordinates. An absent row gives unity gain. Authored volume
contributes to playback, Freeze, bounce, and export before track devices.

The first envelope creates the essential project extension
`org.adidaw.clip-volume/envelopes`. Its `min_reader` stays `0`, so a reader
that has the table keeps editing the song (§9.1). Deleting the last envelope
removes the marker. The triggers also cover replacement,
history replay, and clip deletion. Readers without envelope support warn
before rendering or exporting.

`clip_fade_shapes(clip_id,in_shape,out_shape)` stores an authored shape per
side. Null uses that side's existing fade law. An absent row uses the
existing laws on both sides. Deleting the clip removes its shape row. The
first authored shape creates `org.adidaw.clip-fade-shapes/shapes` as a
separate essential marker, also with `min_reader` `0`. It is removed when the
last shape row is deleted.

`auto_fade_settings` holds an optional project row at `id=0` with no track
owner and optional track rows with `id=track_id`. The primary key allows one
row per owner. Deleting a track removes its row. An absent track row inherits
the project. Without a project row, fade in, fade out, and crossfade are all
off. Policy rows also store the two positive lengths in milliseconds and the
gain law. Auto Fades alter Arrangement playback and every render (Export,
Freeze, Bounce) alike, and leave clips untouched. A frozen track's source
fingerprint holds the Auto Fades its audio clips play with when they fade
anything. Its baseline leaves them out, as it leaves clip volume out. So a
change to them, or a freeze made before renders had them, keeps the freeze
and marks it stale; offline renders refuse it until it is frozen again.

The three tables are additive. The 1.24 migration adds them empty to an
existing project, so no clip changes its sound, and a new project is created
with them. Auto Fades carry no marker: they change what is played and
rendered, never a stored clip, and a reader without them plays the clips as
stored. The fade system was staged for
1.29 and took 1.24 on 30 November 2026 (ADR-0278).
