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

**The empty numbers.** ADR-0318 d12 leaves 1.26, 1.27, 1.29, 1.32, 1.40 and
1.49 empty. An empty number has no frozen file here. Check 9 passes over the
list `EMPTY_MINORS` in `tools/validate_schema.py`, and check 9h proves that a
missing frozen file fails and that a file for an empty number is refused.
`migrationSteps()` and `testOrder` in `tests/test_migrate.cpp` still ask for
one step per number. The first step above an empty number (1.28) must teach
both to pass over the same list.
