#!/usr/bin/env python3
"""Validate docs/format/schema.sql against a real SQLite engine.

Run from anywhere:  python adi_daw/tools/validate_schema.py

Checks, in order:
  1. The DDL executes cleanly into a fresh in-memory database.
  2. application_id and user_version survive as the spec says they must.
  3. Every declared foreign key resolves to a real table and column
     (SQLite resolves FKs lazily, so a typo stays invisible until runtime).
  4. No UNIQUE index has a nullable column in it -- in SQLite, NULLs are
     distinct, so such an index does not actually enforce uniqueness.
  5. foreign_keys=ON plus a smoke-test insert of a minimal project.
  5b. Every table is STRICT -- without it a TEXT value can sit in a REAL
     column and the C API coerces it silently on read (ADR-0029).
  5c. Every polymorphic reference kind in `routing` names a real table or a
     known-external endpoint; a FOREIGN KEY cannot constrain (kind, id).
  5d. Content addressing is enforced: a duplicate media hash is rejected
     and un-hashed rows still do not collide (ADR-0032).
  5e. Every clip is placed, on a track, in the domain it declares (ADR-0037).
  5f. Opaque device state references resolve (ADR-0038).
  5g. One grouping concept, and a track may hold audio and MIDI clips at
     once (ADR-0044, ADR-0045).
  5h. routing.origin defaults to 'user' so grouping cannot rewrite a
     hand-made connection (ADR-0044).
  5i. A remark names a known target kind and an author the UI can mark, has
     text, and carries a parameter only on a device (ADR-0131).
  5j. A history snapshot names a real op (or the root) on a real branch, has
     a name, and does not collide with the mixer `snapshots` table
  5k. A tuning's degree 0 is the unison, and a key's degrees need a key tuning
     that names a real tuning (ADR-0178)
     (ADR-0128, ADR-0140).
  6. The tick base really has the arithmetic properties SPEC 4.2 claims,
     because a specification should not assert what it can check.
  7. The counts README states are the counts that exist, and no ADR
     number is used twice (ADR-0028).
  8. The ADR reservation table in collab/README.md agrees with the log:
     no number written while still marked reserved, no burned number
     reused, no number claimed and never spent (ADR-0051).
  8b. docs/DECIDED.md, the index of decisions by subject, cites every entry
     from ADR-0274 on: an entry adds its line in the same change (ADR-0274 d2).
  9. Every older minor is frozen under docs/format/history/, each minor
     only ADDS objects except the 1.9 project-default rebuild, and migrating each frozen
     file yields this schema, ignoring order and comments (ADR-0144). The
     numbers ADR-0318 d12 leaves empty have no frozen file and are passed over.
  9b. Schema 1.25 adds only Session View's named objects over the frozen 1.24,
     and the current schema enforces Session clip ownership and keeps dormant
     scene settings (TM-SV-02, ADR-0318 d12).
  9c. Schema 1.24 adds only the fade tables and their marker triggers over the
     frozen 1.23, keeps their ownership rules, and stamps no minimum reader on
     its essential markers (min_reader stays 0, ADR-0278 d16), so a 1.23 build
     still deletes tracks and edits quickly in a 1.24 song; a build without the
     fade code is still refused by the essential marker the first curve or
     shape writes, which it does not know.
  9d. Schema 1.28 (SC-406, ADR-0309 d6) adds the MPE zone of a hardware MIDI
     output as optional keys of the existing routing.channel_map BLOB. It adds
     no object over the frozen 1.25, and its staged note in pending/ is gone.
  9i. Schema 1.30 (TM-WT-02) adds only clip_beat_origins (SC-210) and
     clip_warp_settings (SC-211) over the frozen 1.28, both STRICT, owned by
     their audio clip and empty in a new song, with the essential project
     marker org.adidaw.clip-warp/settings at minimum reader 1030, under id 0,
     which no allocator hands out and which leaves max(id) as it was. Its
     staged files in pending/ are gone.
  9j. Schema 1.31 (SC-277, SC-331, ADR-0288 d7 to d9, ADR-0292) adds only
     track_inputs, its source index and track_outputs over the frozen 1.30,
     both STRICT, owned by the receiving track, a source and a device only
     referenced, empty in a new song, with the essential project marker
     org.adidaw.track-routing/audio_io at minimum reader 1031, under id
     -1031, beside the 1.30 marker at 0, so max(id) stays as it was. Its
     staged files in pending/ are gone.
  9k. Schema 1.33 (SC-56, ADR-0299) adds only midi_clip_programs over the
     frozen 1.31, passing over the empty 1.32: STRICT, owned by its clip,
     each selector 1 to 128 or NULL and at least one set, empty in a new
     song, and no marker. Its staged file in pending/ is gone; the triplet
     table staged under the empty 1.32 stays staged (9f).
  9l. Schema 1.34 (SC-219) adds only clip_ram over the frozen 1.33: STRICT,
     one row per audio clip at most, owned by it and gone with it, never on
     a MIDI clip, empty in a new song, and no marker. Its staged file in
     pending/ is gone.
  9h. Check 9 itself fails when a used lower minor has no frozen file or an
     empty number has one, and passes over only the six empty numbers. It
     removes the highest used frozen minor, here and again one used number
     on. At 1.34 the highest used minor below is 1.33; one used number on
     is 1.35. The empty numbers are those the table
     of collab/RESERVATIONS.md marks "stays empty (ADR-0318 d12)", and
     kEmptySchemaMinors in src/adi/store.hpp, which the migration passes over.
"""

from __future__ import annotations

import pathlib
import re
import shutil
import sqlite3
import sys
import tempfile

SPEC_APPLICATION_ID = 1094994225  # 0x41444931 == 'ADI1'
SPEC_USER_VERSION = 1034   # schema 1.34 (a clip's RAM flag, SC-219); SPEC §3.1 and the DDL say the same
ADI_PPQ = 5765760  # SPEC 4.2

HERE = pathlib.Path(__file__).resolve().parent
SCHEMA = HERE.parent / "docs" / "format" / "schema.sql"


def fail(msg: str) -> None:
    print(f"  FAIL  {msg}")
    fail.count += 1  # type: ignore[attr-defined]


fail.count = 0  # type: ignore[attr-defined]


def ok(msg: str) -> None:
    print(f"  ok    {msg}")


def clip_migration_order(source: str) -> bool:
    # These rows are compiled out until their minors ship, so migrationSteps()
    # in the current store cannot exercise their order yet.
    steps = source.split("migrationSteps() {", 1)[-1].split("return released;", 1)[0]
    return re.findall(r"released\.push_back\(\{\s*(k(?:ClipModulation|Groove)SchemaUserVersion)", steps) == [
        "kClipModulationSchemaUserVersion", "kGrooveSchemaUserVersion"
    ]


# ADR-0318 d12: numbers that stay empty. An empty number has no frozen file,
# and check 9 passes over it. Check 9h compares this with collab/RESERVATIONS.md.
EMPTY_MINORS = {26, 27, 29, 32, 40, 49}


def frozen_minors(spec_minor: int) -> list[int]:
    """The lower minors that must each have a frozen schema file."""
    return [minor for minor in range(spec_minor) if minor not in EMPTY_MINORS]


def missing_frozen_file_caught(history: pathlib.Path, spec_minor: int, cur_objects, cur_rows) -> str | None:
    """Check 9h: remove the highest used frozen minor from a copy of history.

    Returns the name of the removed file when check 9 failed to report it, else
    None. The highest used minor is taken, not spec_minor - 1, which may be an
    empty number that never had a file.
    """
    last = frozen_minors(spec_minor)[-1]
    name = f"schema-1.{last}.sql"
    with tempfile.TemporaryDirectory() as scratch:
        missing = pathlib.Path(scratch) / "history"
        shutil.copytree(history, missing)
        (missing / name).unlink(missing_ok=True)
        found = history_problems(missing, spec_minor, cur_objects, cur_rows)
    return None if any(f"{name} is missing" in p for p in found) else name


def store_empty_minors(header: pathlib.Path) -> set[int] | None:
    """kEmptySchemaMinors in src/adi/store.hpp, the list the migration passes over."""
    match = re.search(r"kEmptySchemaMinors\s*\{([0-9,\s]*)\}", header.read_text(encoding="utf-8"))
    return None if match is None else {int(m) for m in re.findall(r"\d+", match.group(1))}


def reserved_empty_minors(reservations: pathlib.Path) -> set[int]:
    """The minors that the "Schema minors" table of RESERVATIONS.md marks as staying empty."""
    text = reservations.read_text(encoding="utf-8")
    section = text.split("## Schema minors", 1)[-1].split("\n## ", 1)[0]
    return {int(m) for m in re.findall(r"^\| 1\.(\d+) \|.*stays empty \(ADR-0318 d12\)", section, re.M)}


def normalise(sql: str) -> str:
    sql = re.sub(r"--[^\n]*", " ", sql or "")
    return " ".join(sql.split())


def objects(conn):
    return {(t_, n_, tb, normalise(s_)) for t_, n_, tb, s_ in
            conn.execute("SELECT type, name, tbl_name, sql FROM sqlite_master")}


def history_problems(history: pathlib.Path, spec_minor: int, cur_objects, cur_rows) -> list[str]:
    """Check 9: every used lower minor is frozen, only adds, and upgrades to this schema."""
    problems: list[str] = []
    for minor in sorted(EMPTY_MINORS):
        if (history / f"schema-1.{minor}.sql").exists():
            problems.append(f"history/schema-1.{minor}.sql exists, but 1.{minor} stays empty (ADR-0318 d12)")
    previous = None
    for minor in frozen_minors(spec_minor) + [spec_minor]:
        if minor < spec_minor:
            path = history / f"schema-1.{minor}.sql"
            if not path.exists():
                problems.append(f"docs/format/history/{path.name} is missing: freeze each minor's schema.sql "
                                f"before bumping, or 1.{minor} files cannot be tested")
                continue
            old = sqlite3.connect(":memory:")
            old.executescript(path.read_text(encoding="utf-8"))
            uv = old.execute("PRAGMA user_version").fetchone()[0]
            if uv != 1000 + minor:
                problems.append(f"{path.name} has user_version {uv}, not {1000 + minor}")
            objs = objects(old)
        else:
            old, objs = None, cur_objects
        if previous is not None:
            lost = sorted(n for _t, n, _b, _s in previous[1] - objs
                          if n not in {n2 for _t2, n2, _b2, _s2 in objs})
            changed = sorted(n for _t, n, _b, _s in previous[1] - objs
                             if n in {n2 for _t2, n2, _b2, _s2 in objs})
            if lost:
                problems.append(f"1.{minor} drops objects 1.{previous[0]} had: {lost} -- a minor may only add")
            # ADR-0203 d18 explicitly changes only project's sample-rate default
            # in 1.9. Every other DDL change remains forbidden.
            if minor == 9 and changed == ["project"]:
                before = next(o for o in previous[1] if o[1] == "project")
                after = next(o for o in objs if o[1] == "project")
                if before[:3] == after[:3] and before[3].replace(
                        "sample_rate INTEGER NOT NULL DEFAULT 48000",
                        "sample_rate INTEGER NOT NULL DEFAULT 44100") == after[3]:
                    changed = []
            if changed:
                problems.append(f"1.{minor} changes the DDL of {changed} -- a CREATE cannot migrate that")
        if old is not None:
            have = {n for (n,) in old.execute("SELECT name FROM sqlite_master")}
            try:
                for name, sql in cur_rows:
                    if name not in have:
                        old.execute(sql)
                # The same one-time rebuild as Store's 1.9 migration, with data
                # copied rather than replaced by the new-project default.
                old.execute("CREATE TEMP TABLE adi_project_upgrade AS SELECT * FROM project")
                old.execute("DROP TABLE project")
                old.execute(next(sql for name, sql in cur_rows if name == "project"))
                old.execute("INSERT INTO project SELECT * FROM temp.adi_project_upgrade")
                old.execute("DROP TABLE temp.adi_project_upgrade")
            except sqlite3.Error as exc:
                problems.append(f"upgrading a 1.{minor} file failed: {exc}")
            if objects(old) != cur_objects:
                diff = sorted(n for _t, n, _b, _s in objects(old) ^ cur_objects)
                problems.append(f"an upgraded 1.{minor} file differs from a fresh one: {diff}")
        previous = (minor, objs)
    return problems


def main() -> int:
    if not SCHEMA.exists():
        print(f"schema not found: {SCHEMA}")
        return 2

    ddl = SCHEMA.read_text(encoding="utf-8")
    db = sqlite3.connect(":memory:")

    # --- 1. it executes -----------------------------------------------------
    print("[1] execute DDL")
    try:
        db.executescript(ddl)
    except sqlite3.Error as exc:
        print(f"  FAIL  {type(exc).__name__}: {exc}")
        return 1
    ok(f"{SCHEMA.name} executed")

    tables = [
        r[0]
        for r in db.execute(
            "SELECT name FROM sqlite_master WHERE type='table' "
            "AND name NOT LIKE 'sqlite_%' ORDER BY name"
        )
    ]
    indexes = [
        r[0]
        for r in db.execute(
            "SELECT name FROM sqlite_master WHERE type='index' "
            "AND name NOT LIKE 'sqlite_%'"
        )
    ]
    ok(f"{len(tables)} tables, {len(indexes)} explicit indexes")

    # --- 2. container identity ---------------------------------------------
    print("[2] container identity")
    app_id = db.execute("PRAGMA application_id").fetchone()[0]
    user_v = db.execute("PRAGMA user_version").fetchone()[0]
    if app_id != SPEC_APPLICATION_ID:
        fail(f"application_id is {app_id}, spec says {SPEC_APPLICATION_ID}")
    else:
        ok(f"application_id = {app_id} (0x{app_id:08X} = 'ADI1')")
    if user_v != SPEC_USER_VERSION:
        fail(f"user_version is {user_v}, spec says {SPEC_USER_VERSION}")
    else:
        ok(f"user_version = {user_v}")

    # --- 3. foreign keys resolve -------------------------------------------
    print("[3] foreign keys resolve")
    bad = 0
    for t in tables:
        cols = {r[1].lower() for r in db.execute(f'PRAGMA table_info("{t}")')}
        del cols  # only needed per-target below
        for row in db.execute(f'PRAGMA foreign_key_list("{t}")'):
            target, from_col, to_col = row[2], row[3], row[4]
            if target not in tables:
                fail(f"{t}.{from_col} -> missing table {target}")
                bad += 1
                continue
            tcols = {r[1].lower() for r in db.execute(f'PRAGMA table_info("{target}")')}
            # to_col NULL means "the primary key"
            if to_col is not None and to_col.lower() not in tcols:
                fail(f"{t}.{from_col} -> {target}.{to_col} (no such column)")
                bad += 1
    if not bad:
        ok("every foreign key resolves to a real table and column")

    # --- 4. UNIQUE indexes must not contain nullable columns ---------------
    # In SQLite two NULLs are distinct, so a UNIQUE index over a nullable
    # column silently fails to enforce what it looks like it enforces.
    print("[4] UNIQUE indexes over nullable columns")
    leaky = 0
    for t in tables:
        nullable = {
            r[1].lower()
            for r in db.execute(f'PRAGMA table_info("{t}")')
            if r[3] == 0 and r[5] == 0  # notnull == 0 and not pk
        }
        for idx in db.execute(f'PRAGMA index_list("{t}")'):
            name, is_unique = idx[1], idx[2]
            if not is_unique or name.startswith("sqlite_"):
                continue
            for c in db.execute(f'PRAGMA index_info("{name}")'):
                col = c[2]
                if col is None:
                    continue  # expression column, e.g. IFNULL(x,-1) -- fine
                if col.lower() in nullable:
                    fail(
                        f"UNIQUE {name} on {t} includes nullable {col} "
                        f"-- NULLs are distinct, so this does not enforce uniqueness"
                    )
                    leaky += 1
    if not leaky:
        ok("no UNIQUE index relies on a nullable column")

    # --- 5. smoke test ------------------------------------------------------
    print("[5] smoke test: minimal project")
    try:
        db.execute("PRAGMA foreign_keys = ON")
        db.executescript(
            """
            INSERT INTO project(id, name) VALUES (1, 'Smoke Test');
            INSERT INTO tempo_map(pos_ticks, bpm) VALUES (0, 120.0);
            INSERT INTO time_signature_map(pos_ticks, numerator, denominator)
                 VALUES (0, 4, 4);
            INSERT INTO tracks(id, kind, name) VALUES (1, 'midi', 'Keys');
            INSERT INTO mixer_strip(track_id) VALUES (1);
            INSERT INTO clips(id, track_id, kind, name, time_base,
                              pos_ticks, length_ticks)
                 VALUES (1, 1, 'midi', 'Riff', 0, 0, 23063040);
            INSERT INTO event_streams(clip_id, stream_kind, data)
                 -- A real 16-byte ANOT header: 'ANOT', v1, rec_size 40,
                 -- count 0, flags SortedByTime. Previous fixtures here were 15
                 -- and 14 bytes -- too short for the header they claimed to be,
                 -- in a file whose job is catching exactly that.
                 VALUES (1, 'notes', X'414E4F54010028000000000001000000');
            INSERT INTO note_expression(clip_id, note_id, dimension, data)
                 VALUES (1, 1, 1, X'41455850010018000000000001000000');
            INSERT INTO ops(txn_id, ts_utc, actor, op_type, label)
                 VALUES (1, 0, 'user', 'clip.create', 'Create clip');
            INSERT INTO ops(txn_id, ts_utc, actor, actor_detail, op_type, label)
                 VALUES (2, 1, 'agent', 'adi-agent/claude-opus-5',
                         'note.quantize', 'Quantize Keys');
            """
        )
        db.commit()
    except sqlite3.Error as exc:
        fail(f"{type(exc).__name__}: {exc}")
    else:
        ok("minimal project inserted with foreign_keys=ON")

    # Confirm the accountability query actually works.
    agent_ops = db.execute(
        "SELECT COUNT(*) FROM ops WHERE actor = 'agent'"
    ).fetchone()[0]
    if agent_ops != 1:
        fail(f"agent-op accountability query returned {agent_ops}, expected 1")
    else:
        ok("agent-attributed ops are queryable (SPEC 8.1)")

    fk_violations = db.execute("PRAGMA foreign_key_check").fetchall()
    if fk_violations:
        fail(f"foreign_key_check reported {len(fk_violations)} violations")
    else:
        ok("foreign_key_check clean")

    # --- 5b. every table is STRICT -------------------------------------------
    # Without STRICT, SQLite's flexible typing lets a TEXT value live in a REAL
    # column and sqlite3_column_double() coerces it silently, so a reader
    # returns a number that is not what is stored. There are 23 REAL columns
    # here. Checked per table rather than by counting the keyword, because a
    # comment mentioning STRICT would satisfy a count. See ADR-0029.
    print("[5b] every table is STRICT")
    not_strict = []
    for t in tables:
        row = db.execute(
            "SELECT sql FROM sqlite_master WHERE type='table' AND name = ?", (t,)
        ).fetchone()
        table_sql = (row[0] or "") if row else ""
        tail = table_sql[table_sql.rfind(")") :].upper() if ")" in table_sql else ""
        if "STRICT" not in tail:
            not_strict.append(t)
    if not_strict:
        fail(f"tables without STRICT: {not_strict}")
    else:
        ok(f"all {len(tables)} tables are STRICT")

    # --- 5c. polymorphic reference kinds resolve -----------------------------
    # `routing` carries (kind, id) pairs, which a FOREIGN KEY cannot constrain.
    # That is the price of one routing table instead of six -- but it means a
    # CHECK can permit a kind whose target table does not exist, which is how
    # 'bus' became a dangling reference by construction (ADR-0029). Internal
    # kinds must name a real table; external ones are an explicit allow-list.
    print("[5c] polymorphic reference kinds resolve")
    EXTERNAL_KINDS = {"hw_in", "hw_out"}   # hardware port indices, not rows
    import re as _re

    dangling = []
    for col in ("src_kind", "dst_kind"):
        row = db.execute(
            "SELECT sql FROM sqlite_master WHERE type='table' AND name='routing'"
        ).fetchone()
        m = _re.search(col + r"[^,]*?CHECK\s*\(\s*" + col + r"\s+IN\s*\(([^)]*)\)",
                       row[0], _re.S | _re.I)
        if not m:
            fail(f"could not find the {col} CHECK in routing")
            continue
        kinds = [k.strip().strip("'\"") for k in m.group(1).split(",")]
        for k in kinds:
            if k in EXTERNAL_KINDS:
                continue
            target = k + "s" if not k.endswith("s") else k
            if target not in tables and k not in tables:
                dangling.append(f"routing.{col} permits '{k}' but no table '{target}' exists")
    if dangling:
        for d in dangling:
            fail(d)
    else:
        ok("every routing endpoint kind names a real table or a known external")

    # --- 5d. content addressing is actually enforced -------------------------
    # ADR-0005 says dedupe comes from hash_blake3. A non-unique index makes that
    # a comment: twenty rows could share one hash and relink-by-content would
    # have no single answer. ADR-0031.
    print("[5d] content addressing is enforced")
    try:
        db.execute("INSERT INTO media_files(id, hash_blake3) VALUES (100, 'deadbeef')")
        db.execute("INSERT INTO media_files(id, hash_blake3) VALUES (101, 'deadbeef')")
        fail("two media rows can share a hash -- dedupe is not enforced")
    except sqlite3.IntegrityError:
        ok("a duplicate media hash is rejected")
    # ...but rows with no hash yet must not collide with each other.
    try:
        db.execute("INSERT INTO media_files(id, hash_blake3) VALUES (102, '')")
        db.execute("INSERT INTO media_files(id, hash_blake3) VALUES (103, '')")
        ok("un-hashed rows do not collide (the index is partial)")
    except sqlite3.IntegrityError as exc:
        fail(f"un-hashed media rows collide: {exc}")

    # --- 5d2. ADR-0127/0136: media is never embedded -------------------------
    # The lock is three triggers. Without them the retired table and column
    # accept bytes again and nothing in the schema says otherwise.
    print("[5d2] media is never embedded")
    for label, sql in (
        ("inserting embedded media", "INSERT INTO media_files(id, hash_blake3, embedded) VALUES (110, 'emb', 1)"),
        ("marking media embedded", "UPDATE media_files SET embedded = 1 WHERE id = 100"),
        ("writing a blob chunk", "INSERT INTO media_blobs(media_id, chunk_index, data) VALUES (100, 0, X'00')"),
    ):
        try:
            db.execute(sql)
            fail(f"{label} is accepted -- the ADR-0136 lock is missing")
        except sqlite3.IntegrityError:
            ok(f"{label} is refused")

    # --- 5e. ADR-0037: every clip is placed, on a track ----------------------
    # These columns were nullable only because a clip owned by a clip_slot had
    # no timeline position. ADR-0037 removed clip_slots, so the nullability had
    # to go with it -- otherwise the schema still permits the state that the
    # removed feature was the only reason for.
    print("[5e] every clip is placed (ADR-0037)")
    db.execute("INSERT INTO tracks(id, kind, name) VALUES (900, 'audio', 'placement')")
    for sql, why in (
        ("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks) "
         "VALUES (900,900,'midi',0,NULL)", "a musical clip with no pos_ticks"),
        ("INSERT INTO clips(id,track_id,kind,time_base,pos_ns) "
         "VALUES (901,900,'midi',1,NULL)", "a linear clip with no pos_ns"),
        ("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks) "
         "VALUES (902,NULL,'midi',0,0)", "a clip on no track"),
    ):
        try:
            db.execute(sql)
            fail(f"{why} was accepted")
        except sqlite3.IntegrityError:
            ok(f"{why} is rejected")
    try:
        db.execute("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks) "
                   "VALUES (903,900,'midi',0,0)")
        db.execute("INSERT INTO clips(id,track_id,kind,time_base,pos_ns) "
                   "VALUES (904,900,'midi',1,0)")
        ok("a placed clip in either domain is accepted")
    except sqlite3.IntegrityError as exc:
        fail(f"a correctly placed clip was rejected: {exc}")

    # --- 5f. ADR-0038: opaque device state is content-addressed --------------
    # plugin_state holds a hash, not bytes, so an undo history that returns a
    # plugin to a state it already held costs nothing. That only holds if the
    # reference is real: a dangling state_hash is a device whose state is gone.
    print("[5f] device state references resolve (ADR-0038)")
    db.execute("INSERT INTO plugin_refs(id, format, uid) VALUES (900, 'vst3', 'x')")
    db.execute("INSERT INTO device_chains(id, track_id) VALUES (900, 900)")
    db.execute("INSERT INTO devices(id, chain_id, plugin_ref_id) VALUES (900, 900, 900)")
    try:
        db.execute("INSERT INTO plugin_state(device_id, stream_role, state_hash) "
                   "VALUES (900, 'component', 'nosuchhash')")
        fail("plugin_state accepted a hash with no state_blobs row")
    except sqlite3.IntegrityError:
        ok("a dangling state_hash is rejected")
    db.execute("INSERT INTO state_blobs(hash_blake3, data, size_bytes) "
               "VALUES ('abc123', X'00', 1)")
    db.execute("INSERT INTO plugin_state(device_id, stream_role, state_hash) "
               "VALUES (900, 'component', 'abc123')")
    db.execute("INSERT INTO plugin_state(device_id, stream_role, state_hash) "
               "VALUES (900, 'controller', 'abc123')")
    ok("two streams may share one blob -- that is the point of ADR-0038")

    # ADR-0057: both device-state tables are keyed on their natural key with no
    # surrogate id, which is what lets `device.setParam` and `device.loadState`
    # be UPSERTs that allocate nothing (ADR-0021 7.3). A surrogate reappearing
    # here would silently reintroduce the id allocation those ops exist without.
    for tbl, key in (("plugin_state", "(device_id, stream_role)"),
                     ("plugin_params", "(device_id, param_id)")):
        cols = [r[1] for r in db.execute(f"PRAGMA table_info({tbl})")]
        if "id" in cols:
            fail(f"{tbl} has a surrogate id again -- ADR-0057 removed it")
        else:
            ok(f"{tbl} has no surrogate id; it is keyed on {key}")
        pk = [r[1] for r in db.execute(f"PRAGMA table_info({tbl})") if r[5]]
        want = [c.strip() for c in key.strip("()").split(",")]
        if pk == want:
            ok(f"{tbl} primary key is {key}")
        else:
            fail(f"{tbl} primary key is {pk}, expected {want}")

    # The UPSERT the ops depend on: writing the same natural key twice REPLACES
    # rather than duplicating. Without the primary key this silently inserts a
    # second row and the parameter has two values.
    db.execute("INSERT INTO plugin_params(device_id, param_id, normalized_value) "
               "VALUES (900, 'cutoff', 0.25)")
    db.execute("INSERT INTO plugin_params(device_id, param_id, normalized_value) "
               "VALUES (900, 'cutoff', 0.75) "
               "ON CONFLICT(device_id, param_id) DO UPDATE SET "
               "normalized_value = excluded.normalized_value")
    rows = list(db.execute("SELECT normalized_value FROM plugin_params "
                           "WHERE device_id = 900 AND param_id = 'cutoff'"))
    if len(rows) == 1 and abs(rows[0][0] - 0.75) < 1e-12:
        ok("setting a parameter twice upserts rather than duplicating")
    else:
        fail(f"upsert on (device_id, param_id) produced {rows}")

    # --- 5g. ADR-0044/0045: one grouping concept, and hybrid tracks ---------
    print("[5g] grouping and hybrid tracks (ADR-0044, ADR-0045)")
    try:
        db.execute("INSERT INTO tracks(id, kind, name) VALUES (910, 'folder', 'f')")
        fail("'folder' is still a track kind -- ADR-0044 merged it into 'group'")
    except sqlite3.IntegrityError:
        ok("'folder' is no longer a track kind")

    # The hybrid rule is an ABSENCE of a constraint, which is exactly the kind
    # of rule that gets re-added by someone tidying up. Asserting it holds is
    # how that gets caught.
    db.execute("INSERT INTO tracks(id, kind, name) VALUES (911, 'audio', 'hybrid')")
    db.execute("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks) "
               "VALUES (910, 911, 'audio', 0, 0)")
    db.execute("INSERT INTO clips(id,track_id,kind,time_base,pos_ticks) "
               "VALUES (911, 911, 'midi', 0, 0)")
    ok("an 'audio' track holds an audio clip and a midi clip at once")

    # --- 5h. ADR-0044: routing.origin protects a hand-made connection -------
    print("[5h] routing.origin and device suspension opt-out")
    db.execute("INSERT INTO routing(id, src_kind, src_id, dst_kind, dst_id, kind) "
               "VALUES (910, 'track', 911, 'track', 911, 'send')")
    row = db.execute("SELECT origin FROM routing WHERE id = 910").fetchone()
    if row and row[0] == "user":
        ok("a routing row defaults to origin='user' -- grouping leaves it alone")
    else:
        fail(f"routing.origin defaulted to {row and row[0]!r}, not 'user'. "
             "An 'auto' default means automatic grouping may rewrite a "
             "connection nothing asked it to touch (ADR-0044)")
    try:
        db.execute("UPDATE routing SET origin = 'managed' WHERE id = 910")
        fail("routing.origin accepted a value outside ('auto','user')")
    except sqlite3.IntegrityError:
        ok("routing.origin admits only 'auto' and 'user'")

    try:
        db.execute("UPDATE devices SET always_process = 2 WHERE id = 900")
        fail("devices.always_process accepted a non-boolean")
    except sqlite3.IntegrityError:
        ok("devices.always_process is 0 or 1 (ADR-0043)")

    # --- 5i. ADR-0131: remarks -----------------------------------------------
    # author is what the UI marks, so a human can always tell who wrote what
    # (d3); a value outside user|agent is a remark nobody can attribute. A
    # parameter belongs to a device, so a parameter on a track's remark is a
    # pip drawn on nothing.
    print("[5i] remarks (ADR-0131)")
    try:
        db.execute("INSERT INTO remarks(id, target_kind, target_id, author, text, created_utc) "
                   "VALUES (920, 'track', 1, 'agent', 'check the low end', 0)")
        db.execute("INSERT INTO remarks(id, target_kind, target_id, param_id, author, text, "
                   "created_utc, resolved) VALUES (921, 'device', 900, 'cutoff', 'user', 'too bright', 0, 1)")
        ok("a track remark and a resolved device-parameter remark are accepted")
    except sqlite3.Error as exc:
        fail(f"a valid remark was refused: {exc}")
    for label, sql in (
        ("an author outside user|agent",
         "INSERT INTO remarks(id, target_kind, target_id, author, text, created_utc) "
         "VALUES (922, 'track', 1, 'remote', 'x', 0)"),
        ("a parameter on a non-device remark",
         "INSERT INTO remarks(id, target_kind, target_id, param_id, author, text, created_utc) "
         "VALUES (923, 'track', 1, 'cutoff', 'user', 'x', 0)"),
        ("an unknown target kind",
         "INSERT INTO remarks(id, target_kind, target_id, author, text, created_utc) "
         "VALUES (924, 'bus', 1, 'user', 'x', 0)"),
        ("empty text",
         "INSERT INTO remarks(id, target_kind, target_id, author, text, created_utc) "
         "VALUES (925, 'track', 1, 'user', '', 0)"),
        ("a missing target id",
         "INSERT INTO remarks(id, target_kind, author, text, created_utc) "
         "VALUES (926, 'track', 'user', 'x', 0)"),
        ("a non-boolean resolved",
         "UPDATE remarks SET resolved = 2 WHERE id = 920"),
    ):
        try:
            db.execute(sql)
            fail(f"remarks accepted {label}")
        except sqlite3.IntegrityError:
            ok(f"remarks refuse {label}")

    # --- 5j. ADR-0128/0140: history snapshots ---------------------------------
    # A snapshot is a name on a point in the log. A point that is not an op, or
    # a branch that does not exist, is a milestone the History window draws on
    # nothing -- and revert would follow it.
    print("[5j] history snapshots (ADR-0128, ADR-0140)")
    seq = db.execute("SELECT MAX(seq) FROM ops").fetchone()[0]
    try:
        db.execute("INSERT INTO history_snapshots(id, name, op_seq, branch_id, created_utc) "
                   "VALUES (930, 'Smoke Test 2026-09-24 12:34', ?, 1, 0)", (seq,))
        db.execute("INSERT INTO history_snapshots(id, name, op_seq, branch_id, created_utc, auto) "
                   "VALUES (931, 'the root', NULL, 1, 0, 1)")
        ok("a snapshot on an op and an automatic one on the root are accepted")
    except sqlite3.Error as exc:
        fail(f"a valid history snapshot was refused: {exc}")
    for label, sql in (
        ("a point that is not an op",
         "INSERT INTO history_snapshots(id, name, op_seq, branch_id, created_utc) "
         "VALUES (932, 'x', 999999, 1, 0)"),
        ("a branch that does not exist",
         "INSERT INTO history_snapshots(id, name, op_seq, branch_id, created_utc) "
         "VALUES (933, 'x', NULL, 99, 0)"),
        ("an empty name",
         "INSERT INTO history_snapshots(id, name, op_seq, branch_id, created_utc) "
         "VALUES (934, '', NULL, 1, 0)"),
        ("a non-boolean auto",
         "UPDATE history_snapshots SET auto = 2 WHERE id = 930"),
    ):
        try:
            db.execute(sql)
            fail(f"history_snapshots accepted {label}")
        except sqlite3.IntegrityError:
            ok(f"history_snapshots refuse {label}")
    cols = [r[1] for r in db.execute("PRAGMA table_info(snapshots)")]
    if "kind" in cols and "data" in cols:
        ok("the mixer `snapshots` table is unchanged, as a 1.2 reader expects (ADR-0140)")
    else:
        fail(f"`snapshots` lost its 1.2 shape: {cols}")

    # --- 5k. ADR-0178: tuning systems -----------------------------------------
    # A key over a tuning: Rast on C in 24-TET. What one row can hold, the DDL
    # holds; what spans rows is the op's to check, when the op exists.
    print("[5k] tuning systems (ADR-0178)")
    try:
        db.execute("INSERT INTO tuning_systems(id, name, source) VALUES (940, '24-TET', 'edo')")
        db.executemany("INSERT INTO tuning_degrees(tuning_id, degree, cents) VALUES (940, ?, ?)",
                       [(d, d * 50.0) for d in range(24)])
        db.execute("UPDATE tuning_degrees SET name = 'E half-flat' WHERE tuning_id = 940 AND degree = 7")
        db.execute("INSERT INTO key_map(id, pos_ticks, root) VALUES (940, 0, 0)")
        db.execute("INSERT INTO key_map(id, pos_ticks, root) VALUES (941, 480, 2)")  # untuned
        db.execute("INSERT INTO key_map_tunings(key_map_id, tuning_id) VALUES (940, 940)")
        db.executemany("INSERT INTO key_map_degrees(key_map_id, degree) VALUES (940, ?)",
                       [(d,) for d in (0, 4, 7, 10, 14, 18, 21)])
        ok("Rast on C in 24-TET: a tuning, its 24 degrees, a key over it with seven members")
    except sqlite3.Error as exc:
        fail(f"a valid tuning was refused: {exc}")
    for label, sql in (
        ("a source that is neither edo nor scala",
         "INSERT INTO tuning_systems(id, name, source) VALUES (941, 'x', 'midi')"),
        ("a period of zero cents",
         "INSERT INTO tuning_systems(id, name, source, period_cents) VALUES (942, 'x', 'edo', 0.0)"),
        ("a degree 0 that is not the unison",
         "INSERT INTO tuning_systems(id, name, source) VALUES (943, 'x', 'scala')"),
        ("negative cents",
         "INSERT INTO tuning_degrees(tuning_id, degree, cents) VALUES (940, 30, -1.0)"),
        ("a key member without a key tuning",
         "INSERT INTO key_map_degrees(key_map_id, degree) VALUES (999, 0)"),
        ("a key tuning naming no tuning",
         "INSERT INTO key_map_tunings(key_map_id, tuning_id) VALUES (941, 999)"),
    ):
        try:
            db.execute(sql)
            if label == "a degree 0 that is not the unison":
                db.execute("INSERT INTO tuning_degrees(tuning_id, degree, cents) VALUES (943, 0, 10.0)")
            fail(f"the tuning tables accepted {label}")
        except sqlite3.IntegrityError:
            ok(f"the tuning tables refuse {label}")
    db.execute("DELETE FROM key_map WHERE id = 940")
    left = db.execute("SELECT (SELECT COUNT(*) FROM key_map_tunings WHERE key_map_id = 940)"
                      " + (SELECT COUNT(*) FROM key_map_degrees WHERE key_map_id = 940)").fetchone()[0]
    if left == 0:
        ok("deleting the key takes its tuning reference and members with it; the tuning stays")
    else:
        fail(f"deleting a key left {left} tuning rows behind")
    if db.execute("SELECT COUNT(*) FROM tuning_degrees WHERE tuning_id = 940").fetchone()[0] != 24:
        fail("deleting a key touched its tuning's degrees")

    # --- 6. the tick base actually has the properties SPEC 4.2 claims --------
    # These are load-bearing claims in a specification, so they get checked
    # rather than asserted. An earlier draft claimed 960 PPQ could not express a
    # quintuplet, which is false -- 960/5 = 192.
    print("[6] ADI_PPQ properties (SPEC 4.2)")
    # fetchone() is None when check [5] failed to insert, and None[0] is a
    # TypeError that kills the run -- truncating this check and the summary, so
    # the tool stops reporting at exactly the moment it has something to report.
    row = db.execute("SELECT ppq FROM project WHERE id = 1").fetchone()
    ppq = row[0] if row else None
    if ppq is None:
        fail("no project row to read ppq from (check [5] did not insert)")
    elif ppq != ADI_PPQ:
        fail(f"project.ppq is {ppq}, spec says {ADI_PPQ}")
    if ADI_PPQ != 2**7 * 3**2 * 5 * 7 * 11 * 13:
        fail("ADI_PPQ factorisation in the spec is wrong")
    else:
        ok("ADI_PPQ = 2^7 x 3^2 x 5 x 7 x 11 x 13")

    inexact = [n for n in range(1, 17) if ADI_PPQ % n]
    if inexact:
        fail(f"tuplets not exactly representable: {inexact}")
    else:
        ok("every tuplet 1..16 is exactly representable")

    if ADI_PPQ % 32:
        fail("128th notes are not exactly representable")
    else:
        ok("128th notes and 128th triplets exact")

    unrepresentable = [p for p in (24, 48, 96, 192, 384, 480, 960) if ADI_PPQ % p]
    if unrepresentable:
        fail(f"interchange PPQs lost: {unrepresentable}")
    else:
        ok("MIDI interchange PPQs 24/48/96/192/384/480/960 all divide exactly")

    # The comparison the spec draws against Logic (960) and Cubase (480).
    for other in (960, 480):
        if other % 7 == 0:
            fail(f"spec claims {other} PPQ cannot express a septuplet, but it can")
    ok("the septuplet comparison against 960/480 PPQ holds")

    years = (2**63 / ADI_PPQ) / 2 / 60 / 60 / 24 / 365
    if years < 1000:
        fail(f"i64 tick range is only {years:.0f} years at 120 BPM")
    else:
        ok(f"i64 tick range = {years:,.0f} years at 120 BPM")

    # --- 7. the counts README states are the counts that exist ---------------
    # `validate_ops.py` has checked the op count since the prose said 152 and
    # the tables held 174. The same class of drift had gone unnoticed here: the
    # README said 38 tables through two schema changes, and 37 ADRs through
    # eleven. A number in prose that nothing checks is a number that is wrong.
    #
    # The table count left the README on 2026-11-03 (the director's ruling).
    # Checking it here had made every PR that adds a table red until win
    # re-typed the number, and parallel branches then conflicted on that one
    # line; six engine PRs in one day. The count lives in schema.sql and in
    # the Master Reference, which is generated from it. The ADR count stays:
    # ADR numbers are win's alone, so nothing races on it.
    print("[7] README's counts match reality")
    readme = (HERE.parent / "README.md").read_text(encoding="utf-8")
    decisions = (HERE.parent / "docs" / "DECISIONS.md").read_text(encoding="utf-8")

    real_tables = len(re.findall(r"^CREATE TABLE ", SCHEMA.read_text(encoding="utf-8"), re.M))
    m = re.search(r"verified on every change\.[^|\n]*?(\d+) tables", readme)
    if m:
        fail(f"README states a table count again ({m.group(1)}); the count is schema.sql's, "
             f"not the README's, since 2026-11-03 (it has {real_tables})")
    else:
        ok(f"README states no table count; schema.sql has {real_tables}")

    real_adrs = len(re.findall(r"^## ADR-", decisions, re.M))
    m = re.search(r"Decision log\. Append-only\. (\d+) entries", readme)
    if not m:
        fail("README no longer states an ADR count where this check looks")
    elif int(m.group(1)) != real_adrs:
        fail(f"README says {m.group(1)} ADRs, DECISIONS.md has {real_adrs}")
    else:
        ok(f"README and DECISIONS.md agree: {real_adrs} ADRs")

    # Numbers are never reused (ADR-0028), so a duplicate heading means two
    # branches landed the same number -- which has happened twice.
    nums = re.findall(r"^## (ADR-\d+R?) ", decisions, re.M)
    dupes = sorted({n for n in nums if nums.count(n) > 1})
    if dupes:
        fail(f"duplicate ADR numbers, and ADR-0028 says numbers are never reused: {dupes}")
    else:
        ok("no ADR number is used twice")

    # A `---` directly under a line of text is not a rule in Markdown: it makes
    # that line a heading. Three ADRs ended with their last sentence rendered
    # as a heading before this was checked (2026-09-24). Separators go after a
    # blank line.
    lines = decisions.split(chr(10))
    traps = [i + 1 for i in range(1, len(lines))
             if lines[i].strip() == "---" and lines[i - 1].strip() != ""]
    if traps:
        fail(f"DECISIONS.md has a '---' directly under text at line(s) {traps}: "
             f"Markdown renders the line above it as a heading; add a blank line")
    else:
        ok("every '---' in DECISIONS.md follows a blank line")

    # --- 8. the ADR reservation table is kept (ADR-0051) ---------------------
    # A process rule nothing checks is a process rule that decays, and this one
    # exists because three collisions got through a rule that was only advice.
    print("[8] ADR reservations are kept up to date (ADR-0051)")
    before_8 = fail.count  # type: ignore[attr-defined]
    collab = HERE.parent / "collab" / "README.md"
    if not collab.exists():
        fail("collab/README.md is missing; the reservation table lives there")
    else:
        text = collab.read_text(encoding="utf-8")
        used = set(re.findall(r"^## (ADR-\d+R?) ", decisions, re.M))
        rows = re.findall(
            r"^\|\s*(\d{4}(?:\s*[-–]\s*\d{4})?)\s*\|\s*(\w+)\s*\|[^|]*\|[^|]*\|"
            r"\s*(reserved|used|burned)\s*\|",
            text, re.M)
        if not rows:
            fail("no reservation rows parsed -- has the table shape changed?")
        for nums, agent, status in rows:
            lo, hi = int(nums[:4]), int(nums[-4:])
            for n in range(lo, hi + 1):
                name = f"ADR-{n:04d}"
                if status == "reserved" and name in used:
                    fail(f"{name} is in DECISIONS.md but its row still says "
                         f"'reserved' -- {agent} did not mark it used")
                elif status == "burned" and name in used:
                    fail(f"{name} is marked burned and yet exists -- a burned "
                         f"number is never reused (ADR-0051, ADR-0028)")
                elif status == "used" and name not in used:
                    fail(f"{name} is marked used but is not in DECISIONS.md")
        if fail.count == before_8:  # type: ignore[attr-defined]
            ok(f"{len(rows)} reservation row(s), all consistent with the log")

    # --- 8b. the index of decisions keeps up with the log (ADR-0274 d2) --------
    # docs/DECIDED.md lists every decision by subject, so that nobody asks the
    # director again about something he has ruled. An index that an entry may
    # skip decays like any rule nothing checks. The entries before ADR-0274 were
    # indexed by hand on 29 November 2026; from ADR-0274 on, an entry the index
    # does not cite fails here. It cannot tell whether the line is right, only
    # that one was written: the entry still wins over the index.
    print("[8b] docs/DECIDED.md cites every entry from ADR-0274 on (ADR-0274 d2)")
    decided = HERE.parent / "docs" / "DECIDED.md"
    if not decided.exists():
        fail("docs/DECIDED.md is missing; ADR-0274 d2 makes it the index of decisions")
    else:
        cited = set(re.findall(r"ADR-(\d{4})", decided.read_text(encoding="utf-8")))
        late = [n for n in re.findall(r"^## ADR-(\d{4})R? ", decisions, re.M) if int(n) >= 274]
        unindexed = sorted(n for n in late if n not in cited)
        if unindexed:
            fail("docs/DECIDED.md has no line citing "
                 + ", ".join("ADR-" + n for n in unindexed)
                 + ": an entry adds its line to the index in the same change (ADR-0274 d2)")
        else:
            ok(f"the index cites every entry from ADR-0274 on ({len(late)} so far)")

    # --- 9. older minors upgrade to this one (ADR-0144) ------------------------
    # Store::open upgrades an older 1.x file by creating, in order, the objects
    # each later minor added. That only works if every minor was additive: an
    # object whose DDL CHANGED cannot be migrated by a CREATE, and the upgraded
    # file would silently differ from a fresh one. Comments are ignored because
    # SQLite stores a CREATE verbatim and a migration never rewrites a table.
    print("[9] older minors upgrade to this schema (ADR-0144)")
    before_9 = fail.count  # type: ignore[attr-defined]
    history = SCHEMA.parent / "history"

    current = sqlite3.connect(":memory:")
    current.executescript(SCHEMA.read_text(encoding="utf-8"))
    cur_objects = objects(current)
    cur_rows = current.execute(
        "SELECT name, sql FROM sqlite_master WHERE sql IS NOT NULL ORDER BY rowid").fetchall()
    spec_minor = SPEC_USER_VERSION % 1000
    for problem in history_problems(history, spec_minor, cur_objects, cur_rows):
        fail(problem)
    if fail.count == before_9:  # type: ignore[attr-defined]
        skipped = sorted(m for m in EMPTY_MINORS if m < spec_minor)
        passed = f", passing over the empty {', '.join(f'1.{m}' for m in skipped)}" if skipped else ""
        ok(f"1.0 to 1.{frozen_minors(spec_minor)[-1]} are frozen and upgrade (including the 1.9 default rebuild) "
           f"to 1.{spec_minor}{passed}")

    print("[9h] check 9 refuses a missing frozen file and passes over only the empty numbers")
    before_9h = fail.count  # type: ignore[attr-defined]
    accepted = missing_frozen_file_caught(history, spec_minor, cur_objects, cur_rows)
    if accepted:
        fail(f"check 9 accepted a history without {accepted}")
    # The same proof one used number on, built from this history and the
    # current schema. At 1.34 the first proof removes 1.33; the second asks
    # for 1.34 at 1.35.
    next_minor = next(m for m in range(spec_minor + 1, 1000) if m not in EMPTY_MINORS)
    with tempfile.TemporaryDirectory() as scratch:
        ahead = pathlib.Path(scratch) / "ahead"
        shutil.copytree(history, ahead)
        shutil.copyfile(SCHEMA, ahead / f"schema-1.{spec_minor}.sql")
        accepted = missing_frozen_file_caught(ahead, next_minor, cur_objects, cur_rows)
        if accepted:
            fail(f"at 1.{next_minor}, check 9 would accept a history without {accepted}")
    with tempfile.TemporaryDirectory() as scratch:
        planted = pathlib.Path(scratch) / "planted"
        shutil.copytree(history, planted)
        empty = min(EMPTY_MINORS)
        shutil.copyfile(SCHEMA, planted / f"schema-1.{empty}.sql")
        if not any(f"schema-1.{empty}.sql" in p for p in
                   history_problems(planted, spec_minor, cur_objects, cur_rows)):
            fail(f"check 9 accepted a frozen file for the empty number 1.{empty}")
    if frozen_minors(28) != [m for m in range(28) if m not in (26, 27)]:
        fail("check 9 would ask a 1.28 schema for the empty 1.26 or 1.27, or skip a used number")
    reserved = reserved_empty_minors(HERE.parent / "collab" / "RESERVATIONS.md")
    if EMPTY_MINORS != reserved:
        fail(f"EMPTY_MINORS {sorted(EMPTY_MINORS)} differs from the rows of collab/RESERVATIONS.md "
             f"that stay empty (ADR-0318 d12): {sorted(reserved)}")
    in_store = store_empty_minors(HERE.parent / "src" / "adi" / "store.hpp")
    if EMPTY_MINORS != in_store:
        fail(f"EMPTY_MINORS {sorted(EMPTY_MINORS)} differs from kEmptySchemaMinors in src/adi/store.hpp: "
             f"{sorted(in_store) if in_store is not None else 'not found'}")
    if fail.count == before_9h:  # type: ignore[attr-defined]
        ok("a missing frozen file fails check 9, and only the six empty numbers are passed over")

    # Session View's data is schema 1.25 (ADR-0278, ADR-0318 d12). It only adds
    # its named objects over the frozen 1.24, and the current schema keeps its
    # ownership rules.
    print("[9b] Session 1.25 migration and ownership")
    before_9b = fail.count  # type: ignore[attr-defined]
    session_minor = 25
    try:
        with sqlite3.connect(":memory:") as before_session:
            before_session.executescript(
                (history / f"schema-1.{session_minor - 1}.sql").read_text(encoding="utf-8"))
            old_objects = objects(before_session)
        released = SCHEMA if spec_minor == session_minor else history / f"schema-1.{session_minor}.sql"
        with sqlite3.connect(":memory:") as first_session:
            first_session.executescript(released.read_text(encoding="utf-8"))
            session_objects = objects(first_session)
            if first_session.execute("PRAGMA user_version").fetchone()[0] != 1000 + session_minor:
                fail("the schema that releases Session View is not 1.25")
        wanted = {
            "scenes", "clip_slots", "clip_launch", "idx_clip_slots_scene",
            "clip_slots_validate_insert", "clip_slots_validate_update",
            "clips_validate_session_insert", "clips_validate_session_update",
            "scenes_delete_clips",
        }
        additions = {name for _type, name, _table, _sql in session_objects - old_objects
                     if not name.startswith("sqlite_")}
        if not old_objects <= session_objects or additions != wanted:
            fail("Session 1.25 must only add its named tables, index and triggers")
        if ({obj for obj in session_objects if obj[1] in wanted}
                != {obj for obj in cur_objects if obj[1] in wanted}):
            fail("a later minor changed the Session objects that 1.25 released")
        if SCHEMA.with_name("schema-session-1.26.sql").exists():
            fail("docs/format/schema-session-1.26.sql is back: since 1.25 schema.sql is its only home")
        for table in ("scenes", "clip_slots", "clip_launch"):
            table_info = current.execute(f"PRAGMA table_list({table})").fetchone()
            if table_info is None or table_info[5] != 1:
                fail(f"{table} is not STRICT")
            if current.execute(f"SELECT count(*) FROM {table}").fetchone()[0]:
                fail(f"the schema authors rows in {table}")

        current.executescript("""
            INSERT INTO tracks(id, kind) VALUES (1, 'midi'), (2, 'audio');
            INSERT INTO clips(id, track_id, kind, pos_ticks) VALUES (1, 1, 'midi', 0),
                (2, 1, 'audio', 1), (3, 1, 'midi', 0);
            INSERT INTO scenes(id, ord, tempo_bpm, signature_numerator,
                signature_denominator) VALUES (1, 0, 132.5, 7, 8), (2, 1, 120.0, 4, 4);
            INSERT INTO clip_slots(track_id, scene_id, clip_id) VALUES (1, 1, 1);
            INSERT INTO clip_slots(track_id, scene_id, has_stop) VALUES (2, 1, 0), (2, 2, 1);
            INSERT INTO clip_launch(clip_id, launch_quant, follow_a, follow_a_scene_id)
                VALUES (1, 14, 9, 2);
        """)

        def reject_session_edit(sql: str, explanation: str) -> None:
            try:
                with current:
                    current.execute(sql)
            except sqlite3.IntegrityError:
                return
            fail(explanation)

        reject_session_edit("INSERT INTO clip_slots VALUES(1, 2, 1, 1)",
                            "the same clip occupied two Session cells")
        reject_session_edit("INSERT INTO clip_slots VALUES(1, 2, 2, 1)",
                            "a nonzero arrangement clip entered Session")
        reject_session_edit("UPDATE clip_slots SET clip_id=3 WHERE track_id=2 AND scene_id=1",
                            "a slot accepted a clip owned by another track")
        reject_session_edit("UPDATE clips SET pos_ticks=1 WHERE id=1",
                            "a slotted clip gained an arrangement position")
        reject_session_edit("INSERT INTO clip_launch(clip_id) VALUES(3)",
                            "an arrangement clip kept Session launch settings")
        reject_session_edit("DELETE FROM scenes WHERE id=2",
                            "deleting a Jump target discarded its authored reference")
        dormant = current.execute("SELECT tempo_bpm, tempo_enabled, signature_numerator, "
                                  "signature_denominator, signature_enabled FROM scenes "
                                  "WHERE id=1").fetchone()
        if dormant != (132.5, 0, 7, 8, 0):
            fail("dormant scene tempo or signature was discarded")
        with current:
            current.execute("DELETE FROM scenes WHERE id=1")
        if (current.execute("SELECT count(*) FROM clips WHERE id=1").fetchone()[0]
                or current.execute("SELECT count(*) FROM clip_launch").fetchone()[0]
                or current.execute("PRAGMA foreign_key_check").fetchall()):
            fail("scene deletion left an orphan clip, launch setting or foreign key")
        if fail.count == before_9b:  # type: ignore[attr-defined]
            ok("1.25 only adds Session objects over 1.24, enforces ownership and keeps dormant settings")
    except (OSError, sqlite3.Error) as exc:
        fail(f"Session schema could not be validated: {exc}")

    print("[9c] fade schema 1.24: additive, owned, and marked for older readers")
    before_fades = fail.count  # type: ignore[attr-defined]
    fade_minor = 24
    fade_objects = {
        "auto_fade_settings", "clip_volume_envelopes", "clip_fade_shapes",
        "clip_volume_mark_essential", "clip_volume_unmark_essential",
        "clip_fade_shapes_mark_essential", "clip_fade_shapes_unmark_essential",
    }
    try:
        with sqlite3.connect(":memory:") as before_fade:
            before_fade.executescript(
                (history / f"schema-1.{fade_minor - 1}.sql").read_text(encoding="utf-8"))
            before_objects = objects(before_fade)
        # The schema as 1.24 released it: this file while 1.24 is current, its
        # frozen copy afterwards.
        released = SCHEMA if spec_minor == fade_minor else history / f"schema-1.{fade_minor}.sql"
        with sqlite3.connect(":memory:") as fades:
            fades.executescript(released.read_text(encoding="utf-8"))
            fades.execute("PRAGMA foreign_keys = ON")
            after_objects = objects(fades)
            if any(name in fade_objects for _type, name, _table, _sql in before_objects):
                fail("the schema before 1.24 already contains fade objects")
            added = {name for _type, name, _table, _sql in after_objects - before_objects
                     if not name.startswith("sqlite_")}
            if not before_objects <= after_objects or added != fade_objects:
                fail("schema 1.24 must only add the fade tables and their marker triggers")
            if ({obj for obj in after_objects if obj[1] in fade_objects}
                    != {obj for obj in cur_objects if obj[1] in fade_objects}):
                fail("a later minor changed the fade objects that 1.24 released")
            if fades.execute("PRAGMA user_version").fetchone()[0] != 1000 + fade_minor:
                fail("the schema that releases the fade tables is not 1.24")
            for table in ("auto_fade_settings", "clip_volume_envelopes", "clip_fade_shapes"):
                schema = fades.execute(f"PRAGMA table_list({table})").fetchone()
                if schema is None or schema[5] != 1:
                    fail(f"{table} is not STRICT")
                if fades.execute(f"SELECT count(*) FROM {table}").fetchone()[0]:
                    fail(f"the schema authors rows in {table}")

            fades.executescript("""
                INSERT INTO tracks(id,kind) VALUES (11,'audio'), (12,'audio');
                INSERT INTO clips(id,track_id,kind,pos_ticks) VALUES (21,11,'audio',0), (22,12,'audio',0);
                INSERT INTO auto_fade_settings VALUES
                    (0,NULL,0,1,0,5,5,'equalPower'), (11,11,1,0,1,2,7,'equalGain');
                INSERT INTO clip_volume_envelopes VALUES (21,X'00'), (22,X'00');
                INSERT INTO clip_fade_shapes VALUES (21,X'01',NULL), (22,NULL,X'01');
            """)

            def reject_fade_edit(sql: str, explanation: str) -> None:
                try:
                    with fades:
                        fades.execute(sql)
                except sqlite3.IntegrityError:
                    return
                fail(explanation)

            reject_fade_edit("INSERT INTO auto_fade_settings VALUES (12,NULL,0,0,0,5,5,'equalGain')",
                             "Auto Fades accepted a duplicate project policy identity")
            reject_fade_edit("INSERT INTO auto_fade_settings VALUES (12,11,0,0,0,5,5,'equalGain')",
                             "Auto Fades accepted another track's identity")
            reject_fade_edit("INSERT INTO auto_fade_settings VALUES (99,99,0,0,0,5,5,'equalGain')",
                             "Auto Fades accepted an absent track")
            reject_fade_edit("UPDATE auto_fade_settings SET in_milliseconds=1e999 WHERE id=0",
                             "Auto Fades accepted an infinite length")
            reject_fade_edit("UPDATE clip_fade_shapes SET in_shape=NULL WHERE clip_id=21",
                             "a fade shape row accepted two absent sides")
            reject_fade_edit("INSERT INTO clip_volume_envelopes VALUES (99,X'00')",
                             "Clip Volume accepted an absent clip")
            reject_fade_edit("INSERT INTO clip_fade_shapes VALUES (99,NULL,X'01')",
                             "a fade shape accepted an absent clip")

            def markers():
                return set(fades.execute("SELECT ns,key FROM extensions WHERE criticality='essential'"))

            volume_marker = ("org.adidaw.clip-volume", "envelopes")
            shape_marker = ("org.adidaw.clip-fade-shapes", "shapes")
            if markers() != {volume_marker, shape_marker}:
                fail("authored volume and shape rows did not create independent essential markers")
            # The markers leave min_reader at 0, as the fades seat staged them: a
            # reader that has the fade tables keeps editing the song, and a reader
            # without them still meets an essential marker it does not know.
            readers = {r[0] for r in fades.execute(
                "SELECT min_reader FROM extensions WHERE criticality='essential'")}
            if readers != {0}:
                fail(f"the fade markers name minimum reader(s) {sorted(readers)}, not 0")
            with fades:
                fades.execute("DELETE FROM tracks WHERE id=11")
            policies = fades.execute("SELECT id FROM auto_fade_settings ORDER BY id").fetchall()
            if policies != [(0,)] or markers() != {volume_marker, shape_marker}:
                fail("track deletion did not preserve the project policy and remaining clip markers")
            with fades:
                fades.execute("DELETE FROM clip_volume_envelopes WHERE clip_id=22")
            if markers() != {shape_marker}:
                fail("deleting the last volume envelope did not clear only its own marker")
            with fades:
                fades.execute("DELETE FROM tracks WHERE id=12")
            if markers() or fades.execute("PRAGMA foreign_key_check").fetchall():
                fail("deleting the last authored shape left an essential marker or orphaned data")
        if (SCHEMA.parent / "pending").is_dir() and list((SCHEMA.parent / "pending").glob("adr-0272-*.sql")):
            fail("docs/format/pending still holds fade SQL: since 1.24 schema.sql is its only home")
        if fail.count == before_fades:  # type: ignore[attr-defined]
            ok("fade tables are additive over 1.23, ownership cascades cleanly, and the markers name no minimum reader")
    except (OSError, sqlite3.Error) as exc:
        fail(f"fade schema could not be validated: {exc}")

    print("[9d] MIDI output MPE 1.28")
    before_mpe = fail.count  # type: ignore[attr-defined]
    mpe_minor = 28
    channel_map = next((column for column in current.execute("PRAGMA table_info(routing)")
                        if column[1] == "channel_map"), None)
    if channel_map is None or channel_map[2] != "BLOB":
        fail("MIDI MPE settings need the existing routing.channel_map BLOB")
    if spec_minor >= mpe_minor:
        if (SCHEMA.parent / "pending" / "midi-output-1.28.md").exists():
            fail("docs/format/pending/midi-output-1.28.md is back: since 1.28 SPEC 6.7 is its only home")
        try:
            below = max(m for m in frozen_minors(mpe_minor))
            with sqlite3.connect(":memory:") as before_mpe_db:
                before_mpe_db.executescript((history / f"schema-1.{below}.sql").read_text(encoding="utf-8"))
                before_objects = objects(before_mpe_db)
            released = SCHEMA if spec_minor == mpe_minor else history / f"schema-1.{mpe_minor}.sql"
            with sqlite3.connect(":memory:") as mpe_db:
                mpe_db.executescript(released.read_text(encoding="utf-8"))
                if objects(mpe_db) != before_objects:
                    fail(f"schema 1.28 must add no object over 1.{below}: its zone lives in channel_map")
                if mpe_db.execute("PRAGMA user_version").fetchone()[0] != 1000 + mpe_minor:
                    fail("the schema that releases the MIDI output MPE zone is not 1.28")
        except (OSError, sqlite3.Error) as exc:
            fail(f"MIDI output MPE schema could not be validated: {exc}")
    if fail.count == before_mpe:  # type: ignore[attr-defined]
        ok("1.28 keeps the MPE zone in the MIDI hardware route's channel_map, with no DDL or rewrite of older rows")

    print("[9i] clip beat origin and Warp settings 1.30")
    before_warp = fail.count  # type: ignore[attr-defined]
    warp_minor = 30
    if spec_minor >= warp_minor:
        for staged in ("clip-beat-origin-1.30.sql", "clip-warp-settings-1.30.sql"):
            if (SCHEMA.parent / "pending" / staged).exists():
                fail(f"docs/format/pending/{staged} is back: since 1.30 schema.sql is its only home")
        if frozen_minors(warp_minor)[-1] != 28:
            fail("1.30 must follow 1.28 and pass over the empty 1.29")
        try:
            with sqlite3.connect(":memory:") as before_warp_db:
                before_warp_db.executescript((history / "schema-1.28.sql").read_text(encoding="utf-8"))
                before_objects = objects(before_warp_db)
                before_markers = before_warp_db.execute("SELECT ns, key FROM extensions").fetchall()
            released = SCHEMA if spec_minor == warp_minor else history / f"schema-1.{warp_minor}.sql"
            with sqlite3.connect(":memory:") as warp:
                warp.executescript(released.read_text(encoding="utf-8"))
                warp.execute("PRAGMA foreign_keys = ON")
                after_objects = objects(warp)
                wanted = {"clip_beat_origins", "clip_warp_settings"}
                added = {name for _type, name, _table, _sql in after_objects - before_objects
                         if not name.startswith("sqlite_")}
                if not before_objects <= after_objects or added != wanted:
                    fail(f"schema 1.30 must only add {sorted(wanted)} over 1.28, not {sorted(added)}")
                if ({obj for obj in after_objects if obj[1] in wanted}
                        != {obj for obj in cur_objects if obj[1] in wanted}):
                    fail("a later minor changed the tables that 1.30 released")
                if warp.execute("PRAGMA user_version").fetchone()[0] != 1000 + warp_minor:
                    fail("the schema that releases the clip Warp settings is not 1.30")
                for table in sorted(wanted):
                    info = warp.execute(f"PRAGMA table_list({table})").fetchone()
                    if info is None or info[5] != 1:
                        fail(f"{table} is not STRICT")
                    if warp.execute(f"SELECT count(*) FROM {table}").fetchone()[0]:
                        fail(f"the schema authors rows in {table}")
                marker = warp.execute(
                    "SELECT id, criticality, min_reader, scope_kind, scope_id, data FROM extensions "
                    "WHERE ns='org.adidaw.clip-warp' AND key='settings'").fetchall()
                # Id 0: no allocator hands it out, and it leaves max(id) as it
                # was, so a row inserted with no id gets 1 in an otherwise empty
                # table, as in 1.28, and Undo and Redo across the upgrade work.
                if before_markers or marker != [(0, "essential", 1030, "project", None, None)]:
                    fail("a new 1.30 song must carry the essential marker clip-warp/settings at 1030 "
                         f"under id 0: {marker}")
                warp.execute("INSERT INTO extensions(ns, key) VALUES ('org.test', 'next')")
                if warp.execute("SELECT id FROM extensions WHERE ns='org.test'").fetchone() != (1,):
                    fail("in a new 1.30 song the first row inserted with no id must get id 1, as in 1.28")
                warp.execute("DELETE FROM extensions WHERE ns='org.test'")
                warp.executescript("""
                    INSERT INTO tracks(id, kind) VALUES (11, 'audio'), (12, 'midi');
                    INSERT INTO media_files(id, hash_blake3) VALUES (70, 'warp-settings');
                    INSERT INTO clips(id, track_id, kind, pos_ticks, length_ticks)
                        VALUES (21, 11, 'audio', 0, 5765760), (22, 11, 'audio', 0, 5765760),
                               (23, 12, 'midi', 0, 5765760);
                    INSERT INTO audio_clips(clip_id, media_id, src_start_frames, src_len_frames)
                        VALUES (21, 70, 0, 48000), (22, 70, 0, 48000);
                    INSERT INTO clip_beat_origins(clip_id, origin_ticks) VALUES (21, 1441440);
                    INSERT INTO clip_warp_settings(clip_id, preserve, loop_mode, transient_envelope)
                        VALUES (21, 8, 1, 40);
                    INSERT INTO clip_warp_settings(clip_id, formants, envelope) VALUES (22, 75, 200);
                """)

                def reject_warp_edit(sql: str, explanation: str) -> None:
                    try:
                        with warp:
                            warp.execute(sql)
                    except sqlite3.IntegrityError:
                        return
                    fail(explanation)

                for sql, why in (
                    ("INSERT INTO clip_beat_origins VALUES (23, 0)", "a MIDI clip took a beat origin"),
                    ("INSERT INTO clip_beat_origins VALUES (22, -1)", "a beat origin before the source"),
                    ("INSERT INTO clip_beat_origins VALUES (22, 1125899906842625)", "a beat origin past 2^50"),
                    ("INSERT INTO clip_beat_origins VALUES (22, 'x')", "a beat origin that is text"),
                    ("INSERT INTO clip_warp_settings(clip_id) VALUES (23)", "a MIDI clip took Warp settings"),
                    ("UPDATE clip_warp_settings SET preserve=3 WHERE clip_id=21", "Preserve 3"),
                    ("UPDATE clip_warp_settings SET loop_mode=3 WHERE clip_id=21", "Loop mode 3"),
                    ("UPDATE clip_warp_settings SET transient_envelope=101 WHERE clip_id=21", "Envelope 101"),
                    ("UPDATE clip_warp_settings SET tones_grain=0.5 WHERE clip_id=21", "a Tones grain under 1 ms"),
                    ("UPDATE clip_warp_settings SET texture_grain=1001 WHERE clip_id=21", "a Texture grain over 1 s"),
                    ("UPDATE clip_warp_settings SET fluctuation=-1 WHERE clip_id=21", "Flux under 0"),
                    ("UPDATE clip_warp_settings SET formants=100.5 WHERE clip_id=21", "Formants over 100"),
                    ("UPDATE clip_warp_settings SET envelope=7 WHERE clip_id=21", "a Complex Pro Envelope of 7"),
                    ("UPDATE clip_warp_settings SET seed=-1 WHERE clip_id=21", "a negative grain seed"),
                    ("UPDATE clip_warp_settings SET formants='x' WHERE clip_id=22", "Formants as text"),
                ):
                    reject_warp_edit(sql, f"1.30 accepted {why}")
                with warp:
                    warp.execute("DELETE FROM clips WHERE id=21")
                if (warp.execute("SELECT clip_id FROM clip_beat_origins").fetchall()
                        or warp.execute("SELECT clip_id FROM clip_warp_settings").fetchall() != [(22,)]
                        or warp.execute("PRAGMA foreign_key_check").fetchall()):
                    fail("deleting a clip must take its beat origin and Warp settings with it, and only its own")
        except (OSError, sqlite3.Error) as exc:
            fail(f"clip Warp settings schema could not be validated: {exc}")
    if fail.count == before_warp:  # type: ignore[attr-defined]
        ok("1.30 only adds a clip's beat origin and Warp settings over 1.28, owned by the clip, "
           "with the essential marker at 1030")

    print("[9j] track routing 1.31")
    before_routing = fail.count  # type: ignore[attr-defined]
    routing_minor = 31
    if spec_minor >= routing_minor:
        for staged in ("track-routing-1.31.sql", "track-routing-1.31.md"):
            if (SCHEMA.parent / "pending" / staged).exists():
                fail(f"docs/format/pending/{staged} is back: since 1.31 schema.sql is its only home")
        if frozen_minors(routing_minor)[-1] != 30:
            fail("1.31 must follow 1.30 directly")
        try:
            with sqlite3.connect(":memory:") as before_routing_db:
                before_routing_db.executescript((history / "schema-1.30.sql").read_text(encoding="utf-8"))
                before_objects = objects(before_routing_db)
                before_markers = before_routing_db.execute(
                    "SELECT id, ns, key FROM extensions ORDER BY id").fetchall()
            released = SCHEMA if spec_minor == routing_minor else history / f"schema-1.{routing_minor}.sql"
            staged_routing = sqlite3.connect(":memory:")
            try:
                staged_routing.executescript(released.read_text(encoding="utf-8"))
                staged_routing.execute("PRAGMA foreign_keys = ON")
                after_objects = objects(staged_routing)
                wanted = {"track_inputs", "track_inputs_source", "track_outputs"}
                added = {name for _type, name, _table, _sql in after_objects - before_objects
                         if not name.startswith("sqlite_")}
                if not before_objects <= after_objects or added != wanted:
                    fail(f"schema 1.31 must only add {sorted(wanted)} over 1.30, not {sorted(added)}")
                if ({obj for obj in after_objects if obj[1] in wanted}
                        != {obj for obj in cur_objects if obj[1] in wanted}):
                    fail("a later minor changed the objects that 1.31 released")
                if staged_routing.execute("PRAGMA user_version").fetchone()[0] != 1000 + routing_minor:
                    fail("the schema that releases track routing is not 1.31")
                for table in ("track_inputs", "track_outputs"):
                    info = staged_routing.execute(f"PRAGMA table_list({table})").fetchone()
                    if info is None or info[5] != 1:
                        fail(f"{table} is not STRICT")
                    if staged_routing.execute(f"SELECT count(*) FROM {table}").fetchone()[0]:
                        fail(f"the schema authors rows in {table}")
                marker_query = ("SELECT id, criticality, min_reader, scope_kind, scope_id, data FROM extensions "
                                "WHERE ns='org.adidaw.track-routing' AND key='audio_io'")
                # Id -1031: the 1.30 marker holds 0, so max(id) stays where it
                # was and a row inserted with no id still gets 1, as in 1.30.
                if (before_markers != [(0, "org.adidaw.clip-warp", "settings")] or
                        staged_routing.execute(marker_query.replace("audio_io", "audio_routes")).fetchall() or
                        staged_routing.execute(marker_query).fetchall()
                        != [(-1031, "essential", 1031, "project", None, None)]):
                    fail("a new 1.31 song must carry the essential marker track-routing/audio_io at 1031 "
                         f"under id -1031 beside the 1.30 marker: {staged_routing.execute(marker_query).fetchall()}")
                if staged_routing.execute("SELECT id FROM extensions WHERE ns='org.adidaw.clip-warp'").fetchall() != [(0,)]:
                    fail("1.31 moved the 1.30 marker away from id 0")
                staged_routing.execute("INSERT INTO extensions(ns, key) VALUES ('org.test', 'next')")
                if staged_routing.execute("SELECT id FROM extensions WHERE ns='org.test'").fetchone() != (1,):
                    fail("in a new 1.31 song the first row inserted with no id must get id 1, as in 1.30")
                staged_routing.execute("DELETE FROM extensions WHERE ns='org.test'")
                staged_routing.executescript("""
                    INSERT INTO tracks(id, kind) VALUES (1, 'audio'), (2, 'midi');
                    INSERT INTO track_inputs(track_id, source_track_id, tap) VALUES (1, 2, 'post_fx');
                    INSERT INTO track_outputs(track_id,mode) VALUES (1, 'sends_only');
                    INSERT INTO track_outputs(track_id,mode,output_ref) VALUES (2, 'ext_out', 'ext:mono:65');
                    UPDATE track_outputs SET output_ref='ext:stereo:4' WHERE track_id=2;
                """)
                try:
                    with staged_routing:
                        staged_routing.execute("DELETE FROM tracks WHERE id=2")
                except sqlite3.IntegrityError:
                    pass
                else:
                    fail("a source is a reference and must not own the listener's input row")
                staged_routing.executescript("""
                    DELETE FROM track_inputs WHERE source_track_id=2;
                    DELETE FROM tracks WHERE id=2;
                """)
                if (staged_routing.execute("SELECT * FROM track_inputs").fetchall() or
                        staged_routing.execute("SELECT * FROM track_outputs").fetchall() != [(1, "sends_only", None)] or
                        staged_routing.execute("PRAGMA foreign_key_check").fetchall()):
                    fail("the captured deletion must clear the source's listeners and own output mode")
                for sql in (
                    "INSERT INTO track_inputs(track_id, source_track_id, tap) VALUES (1, 1, 'pre_fx')",
                    "INSERT INTO track_inputs(track_id, source_track_id, tap) VALUES (1, 99, 'post_mixer')",
                    "UPDATE track_outputs SET mode='unknown' WHERE track_id=1",
                    "UPDATE track_outputs SET mode='no_output'",
                    "UPDATE track_outputs SET mode='ext_out'",
                    "UPDATE track_outputs SET output_ref='ext:mono:1'",
                    *("UPDATE track_outputs SET mode='ext_out', output_ref='" + ref + "'" for ref in
                      ("ext:mono:0", "ext:stereo:", "ext:mono:03", "ext:mono:3x", "hw:1", "ext:stereo:-1")),
                    "UPDATE track_outputs SET mode='ext_out', output_ref='ext:stereo:3'||char(0)||'x'",
                ):
                    try:
                        with staged_routing:
                            staged_routing.execute(sql)
                    except sqlite3.IntegrityError:
                        continue
                    fail(f"track routing accepted an invalid write: {sql}")
                staged_routing.executescript("""
                    INSERT INTO tracks(id, kind) VALUES (2, 'midi');
                    INSERT INTO plugin_refs(id, format, uid) VALUES (7, 'clap', 'multi');
                    INSERT INTO device_chains(id, track_id) VALUES (8, 2);
                    INSERT INTO devices(id, chain_id, plugin_ref_id) VALUES (9, 8, 7);
                    INSERT INTO track_inputs(track_id, source_track_id, tap, source_device_id, output_index)
                        VALUES (1, 2, 'plugin_output', 9, 37);
                """)
                for change in ("source_device_id=NULL", "output_index=NULL", "source_device_id=99",
                               "output_index=-1", "output_index=4294967295", "tap='post_fx'"):
                    try:
                        with staged_routing:
                            staged_routing.execute("UPDATE track_inputs SET " + change)
                    except sqlite3.IntegrityError:
                        continue
                    fail(f"the plug-in output route accepted {change}")
                staged_routing.execute("DELETE FROM devices WHERE id=9")
                if staged_routing.execute("SELECT 1 FROM track_inputs").fetchone():
                    fail("removing a plug-in must clear its output routes")
            finally:
                staged_routing.close()
        except (OSError, sqlite3.Error) as exc:
            fail(f"track routing schema could not be validated: {exc}")
    if fail.count == before_routing:  # type: ignore[attr-defined]
        ok("1.31 only adds Audio From and Audio To over 1.30, with non-owning sources, output_ref "
           "and the audio_io marker at 1031 under id -1031")

    print("[9k] MIDI clip programs 1.33")
    before_program = fail.count  # type: ignore[attr-defined]
    program_minor = 33
    if spec_minor >= program_minor:
        if (SCHEMA.parent / "pending" / "midi-clip-program-1.33.sql").exists():
            fail("docs/format/pending/midi-clip-program-1.33.sql is back: since 1.33 schema.sql is its only home")
        if frozen_minors(program_minor)[-1] != 31 or 32 not in EMPTY_MINORS:
            fail("1.33 must follow 1.31 directly, over the empty 1.32")
        try:
            with sqlite3.connect(":memory:") as before_program_db:
                before_program_db.executescript((history / "schema-1.31.sql").read_text(encoding="utf-8"))
                before_objects = objects(before_program_db)
                before_markers = before_program_db.execute(
                    "SELECT id, ns, key, criticality, min_reader FROM extensions ORDER BY id").fetchall()
            released = SCHEMA if spec_minor == program_minor else history / f"schema-1.{program_minor}.sql"
            program = sqlite3.connect(":memory:")
            try:
                program.executescript(released.read_text(encoding="utf-8"))
                program.execute("PRAGMA foreign_keys = ON")
                after_objects = objects(program)
                wanted = {"midi_clip_programs"}
                added = {name for _type, name, _table, _sql in after_objects - before_objects
                         if not name.startswith("sqlite_")}
                if not before_objects <= after_objects or added != wanted:
                    fail(f"schema 1.33 must only add {sorted(wanted)} over 1.31, not {sorted(added)}")
                if ({obj for obj in after_objects if obj[1] in wanted}
                        != {obj for obj in cur_objects if obj[1] in wanted}):
                    fail("a later minor changed the table that 1.33 released")
                if program.execute("PRAGMA user_version").fetchone()[0] != 1000 + program_minor:
                    fail("the schema that releases clip programs is not 1.33")
                info = program.execute("PRAGMA table_list(midi_clip_programs)").fetchone()
                if info is None or info[5] != 1:
                    fail("midi_clip_programs is not STRICT")
                if program.execute("SELECT count(*) FROM midi_clip_programs").fetchone()[0]:
                    fail("the schema authors rows in midi_clip_programs")
                # No marker, as staged: a clip without a row sends no selector,
                # as every clip of an older song did.
                if program.execute("SELECT id, ns, key, criticality, min_reader FROM extensions "
                                   "ORDER BY id").fetchall() != before_markers:
                    fail("1.33 writes no marker: a new song must carry exactly the markers of 1.31")
                program.executescript("""
                    INSERT INTO tracks(id, kind) VALUES (1, 'midi');
                    INSERT INTO clips(id, track_id, kind, pos_ticks, length_ticks)
                        VALUES (11, 1, 'midi', 0, 5765760), (12, 1, 'midi', 5765760, 5765760);
                    INSERT INTO midi_clip_programs(clip_id, bank, sub_bank, program) VALUES (11, 1, 128, 64);
                    INSERT INTO midi_clip_programs(clip_id, program) VALUES (12, 1);
                """)
                for sql in (
                    "INSERT INTO midi_clip_programs(clip_id) VALUES (13)",
                    "UPDATE midi_clip_programs SET bank=NULL, sub_bank=NULL, program=NULL WHERE clip_id=11",
                    "UPDATE midi_clip_programs SET bank=0 WHERE clip_id=11",
                    "UPDATE midi_clip_programs SET sub_bank=129 WHERE clip_id=11",
                    "UPDATE midi_clip_programs SET program=0 WHERE clip_id=12",
                    "UPDATE midi_clip_programs SET program='x' WHERE clip_id=12",
                    "INSERT INTO midi_clip_programs(clip_id, program) VALUES (99, 1)",
                ):
                    try:
                        with program:
                            program.execute(sql)
                    except sqlite3.IntegrityError:
                        continue
                    fail(f"midi_clip_programs accepted an invalid write: {sql}")
                with program:
                    program.execute("DELETE FROM clips WHERE id=11")
                if (program.execute("SELECT clip_id FROM midi_clip_programs").fetchall() != [(12,)]
                        or program.execute("PRAGMA foreign_key_check").fetchall()):
                    fail("deleting a clip must take its program row with it, and only its own")
            finally:
                program.close()
        except (OSError, sqlite3.Error) as exc:
            fail(f"MIDI clip program schema could not be validated: {exc}")
    if fail.count == before_program:  # type: ignore[attr-defined]
        ok("1.33 only adds a MIDI clip's Bank, Sub-Bank and Program over 1.31, owned by the clip, with no marker")

    print("[9l] clip RAM 1.34")
    before_ram = fail.count  # type: ignore[attr-defined]
    ram_minor = 34
    if spec_minor >= ram_minor:
        if (SCHEMA.parent / "pending" / "clip-ram-1.34.sql").exists():
            fail("docs/format/pending/clip-ram-1.34.sql is back: since 1.34 schema.sql is its only home")
        if frozen_minors(ram_minor)[-1] != 33:
            fail("1.34 must follow 1.33 directly")
        try:
            with sqlite3.connect(":memory:") as before_ram_db:
                before_ram_db.executescript((history / "schema-1.33.sql").read_text(encoding="utf-8"))
                before_objects = objects(before_ram_db)
                before_markers = before_ram_db.execute(
                    "SELECT id, ns, key, criticality, min_reader FROM extensions ORDER BY id").fetchall()
            released = SCHEMA if spec_minor == ram_minor else history / f"schema-1.{ram_minor}.sql"
            ram = sqlite3.connect(":memory:")
            try:
                ram.executescript(released.read_text(encoding="utf-8"))
                ram.execute("PRAGMA foreign_keys = ON")
                after_objects = objects(ram)
                wanted = {"clip_ram"}
                added = {name for _type, name, _table, _sql in after_objects - before_objects
                         if not name.startswith("sqlite_")}
                if not before_objects <= after_objects or added != wanted:
                    fail(f"schema 1.34 must only add {sorted(wanted)} over 1.33, not {sorted(added)}")
                if ({obj for obj in after_objects if obj[1] in wanted}
                        != {obj for obj in cur_objects if obj[1] in wanted}):
                    fail("a later minor changed the table that 1.34 released")
                if ram.execute("PRAGMA user_version").fetchone()[0] != 1000 + ram_minor:
                    fail("the schema that releases clip RAM is not 1.34")
                info = ram.execute("PRAGMA table_list(clip_ram)").fetchone()
                if info is None or info[5] != 1:
                    fail("clip_ram is not STRICT")
                if ram.execute("SELECT count(*) FROM clip_ram").fetchone()[0]:
                    fail("the schema authors rows in clip_ram")
                # No marker, as staged: a reader without the table streams the
                # same sound from disk.
                if ram.execute("SELECT id, ns, key, criticality, min_reader FROM extensions "
                               "ORDER BY id").fetchall() != before_markers:
                    fail("1.34 writes no marker: a new song must carry exactly the markers of 1.33")
                ram.executescript("""
                    INSERT INTO tracks(id, kind) VALUES (1, 'audio'), (2, 'midi');
                    INSERT INTO media_files(id, hash_blake3) VALUES (70, 'ram-check');
                    INSERT INTO clips(id, track_id, kind, pos_ticks, length_ticks)
                        VALUES (11, 1, 'audio', 0, 5765760), (12, 1, 'audio', 5765760, 5765760),
                               (13, 2, 'midi', 0, 5765760);
                    INSERT INTO audio_clips(clip_id, media_id, src_start_frames, src_len_frames)
                        VALUES (11, 70, 0, 48000), (12, 70, 0, 48000);
                    INSERT INTO clip_ram(clip_id) VALUES (11), (12);
                """)
                for sql in (
                    "INSERT INTO clip_ram(clip_id) VALUES (11)",
                    "INSERT INTO clip_ram(clip_id) VALUES (13)",
                    "INSERT INTO clip_ram(clip_id) VALUES (99)",
                    "INSERT INTO clip_ram(clip_id) VALUES ('x')",
                ):
                    try:
                        with ram:
                            ram.execute(sql)
                    except sqlite3.IntegrityError:
                        continue
                    fail(f"clip_ram accepted an invalid write: {sql}")
                with ram:
                    ram.execute("DELETE FROM clips WHERE id=11")
                if (ram.execute("SELECT clip_id FROM clip_ram").fetchall() != [(12,)]
                        or ram.execute("PRAGMA foreign_key_check").fetchall()):
                    fail("deleting a clip must take its RAM row with it, and only its own")
            finally:
                ram.close()
        except (OSError, sqlite3.Error) as exc:
            fail(f"clip RAM schema could not be validated: {exc}")
    if fail.count == before_ram:  # type: ignore[attr-defined]
        ok("1.34 only adds a clip's RAM flag over 1.33, owned by its audio clip, with no marker")

    print("[9f] reserved record quantize 1.32")
    # 1.32 stays empty (ADR-0318 d12), so the triplet table stays staged under
    # its old number past 1.32 until it lands under a free one (DF-E136).
    if spec_minor < 32 or (SCHEMA.parent / "pending" / "track-record-quantize-1.32.sql").exists():
        before_triplets = fail.count  # type: ignore[attr-defined]
        staged_triplets = sqlite3.connect(":memory:")
        try:
            staged_triplets.executescript(SCHEMA.read_text(encoding="utf-8"))
            before = objects(staged_triplets)
            markers_before = staged_triplets.execute("SELECT * FROM extensions").fetchall()
            ddl = SCHEMA.parent / "pending" / "track-record-quantize-1.32.sql"
            staged_triplets.executescript(ddl.read_text(encoding="utf-8"))
            after = objects(staged_triplets)
            if not before <= after or {row[1] for row in after - before} != {"track_record_quantize_triplets"}:
                fail("the reserved record quantize step must only add track_record_quantize_triplets")
            table_info = staged_triplets.execute("PRAGMA table_list(track_record_quantize_triplets)").fetchone()
            if table_info is None or table_info[5] != 1:
                fail("pending track_record_quantize_triplets is not STRICT")
            if staged_triplets.execute("PRAGMA user_version").fetchone()[0] != SPEC_USER_VERSION:
                fail("staged record quantize rewrote the production version")
            if staged_triplets.execute("SELECT * FROM extensions").fetchall() != markers_before:
                fail("1.32 has no marker: an older build degrades to the straight grid (ADR-0286 d7)")
            staged_triplets.executescript("""
                INSERT INTO tracks(id, kind) VALUES (1, 'midi'), (2, 'midi'), (3, 'midi');
                INSERT INTO track_recording_options(track_id, record_grid) VALUES (1, '1/8'), (2, '1/16');
                INSERT INTO track_record_quantize_triplets VALUES (1, '1/8+1/8T'), (2, '1/16T');
            """)
            for sql in (
                "INSERT INTO track_record_quantize_triplets VALUES (1, '1/16T')",
                "INSERT INTO track_record_quantize_triplets VALUES (3, '1/8T')",
                "UPDATE track_record_quantize_triplets SET grid='1/4' WHERE track_id=1",
                "UPDATE track_recording_options SET record_grid='1/8T' WHERE track_id=1",
            ):
                try:
                    with staged_triplets:
                        staged_triplets.execute(sql)
                except sqlite3.IntegrityError:
                    continue
                fail(f"reserved record quantize accepted an invalid write: {sql}")
            with staged_triplets:
                staged_triplets.execute("DELETE FROM track_recording_options WHERE track_id=1")
                staged_triplets.execute("DELETE FROM tracks WHERE id=2")
            if (staged_triplets.execute("SELECT * FROM track_record_quantize_triplets").fetchall() or
                    staged_triplets.execute("PRAGMA foreign_key_check").fetchall()):
                fail("deleting the options row or the track must remove its triplet row")
        except (OSError, sqlite3.Error) as exc:
            fail(f"reserved record quantize 1.32 could not be validated: {exc}")
        finally:
            staged_triplets.close()
        if fail.count == before_triplets:  # type: ignore[attr-defined]
            ok("1.32 is staged with one triplet row per options row, cascaded with it, and no marker")

    if spec_minor < 36:
        print("[9g] staged clip modulation and groove migrations")
        if not clip_migration_order((HERE.parent / "src/adi/store.cpp").read_text(encoding="utf-8")):
            fail("clip modulation 1.35 must precede grooves 1.36 in the migration table")
        else:
            ok("clip modulation 1.35 precedes grooves 1.36")
    print("[9g] reserved rack chain colour 1.42")
    if spec_minor < 42:
        colors = sqlite3.connect(":memory:")
        try:
            colors.executescript(SCHEMA.read_text(encoding="utf-8"))
            before = objects(colors)
            markers = colors.execute("SELECT * FROM extensions").fetchall()
            ddl = SCHEMA.parent / "pending" / "device-chain-color-1.42.sql"
            colors.executescript(ddl.read_text(encoding="utf-8"))
            after = objects(colors)
            if not before <= after or {row[1] for row in after - before} != {"device_chain_colors"}:
                fail("1.42 must only add device_chain_colors")
            table = colors.execute("PRAGMA table_list(device_chain_colors)").fetchone()
            if not table or table[5] != 1:
                fail("device_chain_colors must be STRICT")
            if (colors.execute("PRAGMA user_version").fetchone()[0] != SPEC_USER_VERSION or
                    colors.execute("SELECT * FROM extensions").fetchall() != markers):
                fail("staging a chain colour changed the version or a reader marker")
            colors.executescript("""
                INSERT INTO tracks(id,kind) VALUES(1,'audio');
                INSERT INTO device_chains(id,track_id) VALUES(1,1);
                INSERT INTO devices(id,chain_id,is_rack,rack_kind) VALUES(1,1,1,'audio_effect');
                INSERT INTO device_chains(id,parent_device_id) VALUES(2,1),(3,1);
                INSERT INTO device_chain_colors VALUES(2,0),(3,69);
            """)
            for sql in ("INSERT INTO device_chain_colors VALUES(2,1)",
                        "INSERT INTO device_chain_colors VALUES(4,1)",
                        "UPDATE device_chain_colors SET color=-1",
                        "UPDATE device_chain_colors SET color=70"):
                try:
                    colors.execute(sql)
                except sqlite3.IntegrityError:
                    continue
                fail(f"invalid chain colour accepted by {sql}")
            colors.execute("DELETE FROM devices WHERE id=1")
            if colors.execute("SELECT * FROM device_chain_colors").fetchall():
                fail("a chain colour survived the rack")
        except (sqlite3.Error, OSError) as exc:
            fail(f"could not validate the staged chain colour step: {exc}")
        finally:
            colors.close()

    n = fail.count  # type: ignore[attr-defined]
    print()
    print(f"{'FAILED' if n else 'PASS'} -- {n} problem(s)")
    return 1 if n else 0


if __name__ == "__main__":
    sys.exit(main())
