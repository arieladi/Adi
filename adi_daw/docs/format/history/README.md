# Frozen schemas

`schema-1.N.sql` is `docs/format/schema.sql` exactly as schema 1.N shipped,
byte for byte, taken from git history:

| File | Commit | Minor added |
|---|---|---|
| `schema-1.0.sql` | `225c6fc^` | the 1.0 baseline |
| `schema-1.1.sql` | `225c6fc` | embedded media locked by triggers (ADR-0136) |
| `schema-1.2.sql` | `74ac501` | remarks (ADR-0131) |
| `schema-1.3.sql` | `f593fd7` | history snapshots (ADR-0128, ADR-0140) |
| `schema-1.4.sql` | `9805616` | expression routes, agent requests (ADR-0146) |
| `schema-1.5.sql` | `42d0000` | the plug-in panel (ADR-0154) |
| `schema-1.6.sql` | `35ebce8` | op clients and clocks (ADR-0161) |
| `schema-1.7.sql` | `7585a9c` | group summing (ADR-0174) |
| `schema-1.9.sql` | `61eb28d` | 44.1 kHz project default (ADR-0203 d18); frozen before undo checkpoint |
| `schema-1.23.sql` | `056ac81b8` | individual send taps (ADR-0245 d10); frozen when 1.24 took the fade tables |
| `schema-1.24.sql` | `30e87b1ba` | the fade system's stored part (ADR-0272, ADR-0278); frozen when 1.25 took Session View's tables |
| `schema-1.25.sql` | `06fa088ae` | Session View's data (TM-SV-02, ADR-0318 d12); frozen when 1.28 took the MPE zone of a MIDI output |
| `schema-1.28.sql` | `78626b20f` | the MPE zone of a hardware MIDI output (SC-406, ADR-0309 d6); frozen when 1.30 took a clip's beat origin and Warp settings |
| `schema-1.30.sql` | `5840674ba` | a clip's beat origin and its own Warp settings (SC-210, SC-211, TM-WT-02); frozen when 1.31 took a track's Audio From and Audio To mode |
| `schema-1.31.sql` | `82368a866` | a track's Audio From and its Audio To mode (SC-277, SC-331, ADR-0288, ADR-0292); frozen when 1.33 took a MIDI clip's Bank, Sub-Bank and Program |
| `schema-1.33.sql` | `66a85303d` | a MIDI clip's Bank, Sub-Bank and Program (SC-56, ADR-0299); frozen when 1.34 took a clip's RAM flag |

They are test inputs, never edited. `tests/test_migrate.cpp` builds real 1.N
files from them and upgrades each one. `tools/validate_schema.py` check 9 proves
every minor was additive, and that the missing objects applied to each frozen file
give the current schema (ADR-0144).

**Bumping the minor:** first copy the current `schema.sql` here as
`schema-1.<old minor>.sql`, then add the new minor's objects to
`migrationSteps()` in `src/adi/store.cpp`. Check 9 fails until the copy exists.

The version lives in five places, changed together: `user_version` and
`adi_meta.schema_minor` in `schema.sql`, `kSchemaMinor`, `SPEC_USER_VERSION`
in `tools/validate_schema.py`, and SPEC §3.1.

**1.24 is the fade system** (ADR-0272, ADR-0278): Clip Volume, Auto Fades and
authored fade shapes. It was staged for 1.29 behind work that had not landed,
which left it switched off in every real project. On 30 November 2026 it took
the next number instead. `schema-1.23.sql` was frozen, the three staged
fragments moved from `../pending/` into `schema.sql`, and the 1.24 entry of
`migrationSteps()` creates the three tables and both pairs of marker triggers
in an existing project. Check 9 and `adi_migrate_tests` prove the migration
from every frozen minor. Check 9c proves that 1.24 only adds, that the rows
follow their owners, and that the markers leave `min_reader` at 0 as the fades
seat staged them, so a reader that has the tables keeps editing the song.

**1.25 is Session View's data** (TM-SV-02, ADR-0101 d2 and d4, ADR-0318 d12):
`scenes`, `clip_slots`, `clip_launch`, the scene index and five triggers. It
was first written in `76baa905f` on 29 November, when it had the number 1.24.
The tables are the same. `schema-1.24.sql` was frozen, the staged
`../schema-session-1.26.sql` moved into `schema.sql` and was removed, and the
1.25 entry of `migrationSteps()` creates the nine objects in an existing song.
The tables start empty, so every clip of an older song stays in the
Arrangement. The first occupied slot writes the essential marker
`org.adidaw.session/clip_slots` with minimum reader 1025, so a reader without
Session code is told what it cannot read. Main's 1.24 build is not such a
reader: it already knew the marker, so it opens a 1.25 song under SPEC §11
with the sentence for a newer format. Check 9b and `testSessionOwnership`
prove that 1.25 only adds its objects and keeps their ownership rules.

**1.28 is the MPE zone sent to a hardware MIDI output** (SC-406, ADR-0309
d6). It adds no object. A hardware MIDI output's `routing.channel_map` may
hold the optional pair `mpeZone` and `mpeMembers` (SPEC §6.7). The staged
note `../pending/midi-output-1.28.md` was removed. `schema-1.25.sql` was
frozen, and the 1.28 entry of `migrationSteps()` names no object, so an
older song only gets its new version stamp. Check 9d proves that 1.28 adds
nothing over 1.25. `adi_migrate_tests` proves that a 1.25 song with MIDI
outputs, Session data and fades opens unchanged, with a safety copy beside
it.

**1.30 is a clip's beat origin and its own Warp settings** (TM-WT-02,
SC-210, SC-211, ADR-0273 d14): `clip_beat_origins` and `clip_warp_settings`,
both keyed to the audio clip and deleted with it. They were staged in
`../pending/clip-beat-origin-1.30.sql` and `../pending/clip-warp-settings-1.30.sql`;
both files moved into `schema.sql` and were removed. `schema-1.28.sql` was
frozen, and the 1.30 entry of `migrationSteps()` creates the two empty
tables in an older song. As staged, it also writes the essential project
marker `org.adidaw.clip-warp/settings` with minimum reader 1030, which every
1.30 song carries. Its id is 0, which no allocator hands out. Written under
max(id)+1 it could take the id that the Undo of an older delete puts a row
back under. Written below 0 it would become max(id) in a table with no other
row, and SQLite would give the next row with no id -1029 where 1.28 gave 1,
so the Redo of an older edit would fail. Under 0 it leaves max(id) as it was.
If an older song already holds another row under id 0, the marker goes one
below the lowest id. No other row is written; the Warp maps of
existing clips stay byte for byte, so pickups keep their coordinates.
Restoring a history state saved before 1.30 writes the marker again, by the
same rule (`writeSchemaMarkers()`, shared with the step). A reader below 1.30
without the settings table is told the marker's name. Main's 1.28 build is
not such a reader: it reads both tables when a song has them, so it opens a
1.30 song under SPEC §11 with the sentence for a newer format. Check 9i
proves that 1.30 only adds its two tables over 1.28 and keeps their rules.
`adi_migrate_tests` proves that a 1.28 song with warped clips, an MPE
output, Session data and fades opens unchanged apart from that marker, with
a safety copy beside it.

**1.31 is a track's Audio From and its Audio To mode** (SC-277, SC-331,
SC-628; ADR-0288 d7 to d9, ADR-0292): `track_inputs`, its index
`track_inputs_source` and `track_outputs`. They were staged in
`../pending/track-routing-1.31.sql` with the note
`../pending/track-routing-1.31.md`; the tables moved into `schema.sql`,
the note into SPEC §6.7, and both files were removed. `schema-1.30.sql`
was frozen, and the 1.31 entry of `migrationSteps()` creates the three
empty objects in an older song. As staged, it also writes the essential
project marker `org.adidaw.track-routing/audio_io` with minimum reader
1031, which every 1.31 song carries, routes or none. Its id is -1031. The
1.30 marker already holds id 0, or a row of another tool does, so the new
row leaves max(id) where it was: no older edit's Undo or Redo meets it,
and a row inserted with no id gets the id 1.30 gave. Should another row
hold -1031, the marker goes one below the lowest id. No other row is
written; every track keeps its destination, its input and its sends.
Restoring a history state saved before 1.31 writes the marker again
(`writeSchemaMarkers()`, shared with the step). Main Out and Cue Out
(ADR-0291) need no object of their own: they keep their choice in the
session row `cue.controls`, and take `ext:` references once the song has
the tables. A reader without the code for the tables is told the marker's
name and opens the song read-only. Main's builds are not such readers:
their playback gate is at 1036 and they already read both tables, so they
open a 1.31 song under SPEC §11 with the sentence for a newer format.
Check 9j proves that 1.31 only adds its objects over 1.30 and keeps their
rules. `adi_migrate_tests` proves that a 1.30 song with groups, returns,
sends, an MPE output, warped clips with their settings, Session data and
fades opens unchanged apart from that marker, with a safety copy beside
it.

**1.33 is a MIDI clip's Bank, Sub-Bank and Program** (SC-56, ADR-0299):
`midi_clip_programs`, one optional row per MIDI clip, deleted with it. It
was staged in `../pending/midi-clip-program-1.33.sql`; the table moved into
`schema.sql` and the file was removed. `schema-1.31.sql` was frozen, and the
1.33 entry of `migrationSteps()` creates the empty table in an older song,
passing over the empty 1.32. As staged, it has no marker and writes no row:
every clip of an older song keeps sending what it sent, which is no
selector. The triplet table of SC-562, staged under the empty 1.32, stays in
`../pending/` and is not released by passing that number
(`kRecordQuantizeTripletsReleased`, DF-E136). Main's builds read the table
when a song has it, so they open a 1.33 song under SPEC §11 with the
sentence for a newer format, and keep its rows. Check 9k proves that 1.33
only adds its table over 1.31 and keeps its rules. `adi_migrate_tests`
proves that a 1.31 song with MIDI clips in the Arrangement and a Session
slot, an MPE output, Audio From and Ext. Out, Warp settings and fades opens
unchanged, with a safety copy beside it.

**1.34 is a clip's RAM flag** (SC-219): `clip_ram`, one optional row per
audio clip, deleted with it. It was staged in `../pending/clip-ram-1.34.sql`;
the table moved into `schema.sql` and the file was removed.
`schema-1.33.sql` was frozen, and the 1.34 entry of `migrationSteps()`
creates the table in an older song. As staged, the step then copies the RAM
mode of each Session audio clip from `clip_launch.ram_mode` into it, and
writes nothing else: no Arrangement clip gains the flag, the launch rows are
not changed, and it has no marker, because a reader without the table
streams the same sound from disk. Main's builds read the table when a song
has it, so they open a 1.34 song under SPEC §11 with the sentence for a
newer format, and keep its rows. Check 9l proves that 1.34 only adds its
table over 1.33 and keeps its rules. `adi_migrate_tests` proves that a 1.33
song with a clip program, Session audio clips in and out of RAM, a MIDI
slot with RAM mode, Audio From, Warp settings and fades opens unchanged
apart from the copied flag, with a safety copy beside it.

**The empty numbers.** ADR-0318 d12 leaves 1.26, 1.27, 1.29, 1.32, 1.40 and
1.49 empty. An empty number has no frozen file here and no step in
`migrationSteps()`. The list is `EMPTY_MINORS` in `tools/validate_schema.py`
and `kEmptySchemaMinors` in `src/adi/store.hpp`. Check 9 passes over it, and
so do the contiguity check of `migrateSchema()` and `testOrder` in
`tests/test_migrate.cpp`. A file that claims an empty number is refused,
because no ADI wrote it. Check 9h proves that a missing frozen file fails,
that a file for an empty number is refused, and that the two lists and the
table of `collab/RESERVATIONS.md` agree. `testEmptyMinors` proves the same
for the C++ list.
