# ADI

**ADI** stands for *Advanced DAW Infrastructure* (ADR-0190). It is an open-source digital audio workstation with an open, documented, reimplementable
project format. It takes Ableton Live as the base and adds the best of Cubase, Bitwig,
REAPER and Reason, and an AI agent that can only act through the same undoable operations
a human uses.

In one sentence (ADR-0275 d12): **a DAW whose entire project state is understandable and
editable by both humans and machines, without giving either one a hidden mutation path.**

**Status:** format specified, reference implementation building.
**15554 checks across 188 suites**, green on 7 ABIs. Nothing is frozen.
**Language:** C++ with JUCE (ADR-0014) · **Licence:** AGPLv3, all of it (ADR-0203 d25, the
director's ruling of 2026-10-12; it was GPLv3 under ADR-0015 until then)

A long-term project built step by step. The format came first because it is the
only part that is genuinely expensive to change later; the store, op log, undo
tree and integrity checker are built on it now.

---

## Why start with the file format

Because it is the only part that is genuinely expensive to change later.

Every other decision — language, UI toolkit, which features ship first — can be
revisited by rewriting code. A format decision propagates into every project file
a user ever saves, and a format migration is the kind of release that loses
people's trust. So the format gets designed against the **full** feature set
(see [`docs/FEATURES.md`](docs/FEATURES.md)) even though the software will
implement a fraction of it for years, and the schema reserves space for things we
will not build until v3.

The audit in FEATURES.md §12 produces the result that matters: the v1.0 schema is
sufficient for everything ranked P0 and P1, so the first release can be built
without a format migration hanging over it.

---

## The format in one paragraph

A `.adi` file is a SQLite 3 database. Saving is proportional to what changed, not
to project size, so autosave runs during playback without a CPU spike. Commits are
atomic, so a crash cannot leave a half-written project. Data written by a newer
version survives untouched in an older one, because the file is never rewritten
wholesale. The file holds not just the music but the whole session — window
positions, zoom, selection, controller maps — and a persistent, *branching* undo
history that survives a reboot. Every mutation to a project is a typed, attributed
operation appended to a log in the same transaction that performs it, which is
what makes undo persistent, scripting free, and an in-DAW AI agent safe rather
than frightening.

---

## What's here

| | |
|---|---|
| [`docs/format/SPEC.md`](docs/format/SPEC.md) | The `.adi` format specification, v0.1 draft. Written so a third party can implement a reader from it without reading our source. |
| [`docs/format/schema.sql`](docs/format/schema.sql) | Normative DDL. Executable, and verified on every change. |
| [`docs/format/RATIONALE.md`](docs/format/RATIONALE.md) | Why SQLite, what we rejected, and the three errors in the original proposal that must not come back. |
| [`docs/FEATURES.md`](docs/FEATURES.md) | Live as the base, plus the best of Cubase, Bitwig, REAPER and Reason, prioritised P0–P3, each row checked against the schema. |
| [`docs/AI-AGENT.md`](docs/AI-AGENT.md) | The agent's architecture, capability tiers and guardrails. |
| [`docs/UI-ARCHITECTURE.md`](docs/UI-ARCHITECTURE.md) | The Ableton-shaped shell, the component tree, and how the graph carries a hybrid track. |
| [`docs/OPS.md`](docs/OPS.md) | The op vocabulary: descriptor, scopes, engine impact, inverses, CBOR encoding, first tranche. |
| [`docs/DECISIONS.md`](docs/DECISIONS.md) | Decision log. Append-only. 318 entries. |
| [`docs/ROAD.md`](docs/ROAD.md) | The order of the work until ADI is out: eight steps, and what waits for what (ADR-0318). |
| [`docs/DEFERRED.md`](docs/DEFERRED.md) | Deferred work: every postponed item until it is done; the release gate (ADR-0239). |
| [`docs/LIVE-REFERENCE.md`](docs/LIVE-REFERENCE.md) | How Live 12 behaves: facts only, each measured in Live 12 or read in its manual. A ruling in `docs/DECIDED.md` wins over it. |
| [`docs/SETTINGS-CATALOGUE.md`](docs/SETTINGS-CATALOGUE.md) | Every setting the Settings Reference describes, generated from it by `tools/export_settings_catalogue.py`, for the settings registry to fill from. |
| [`docs/AWAITING.md`](docs/AWAITING.md) | Tests only the director's own hardware can run: AVX-512 on his i9 laptop, ASIO on his interface. |
| [`drivers/`](drivers/) | OS-level pieces that are their own programs: the ADI virtual audio device for Windows, built from Microsoft's MS-PL `sysvad` sample fetched at a pinned commit by `drivers/adi-virtual-audio/build.ps1` and `.github/workflows/driver-build.yml`; our own files there are MIT (ADR-0106, 0117 to 0120). Nothing in `src/` includes it. |
| [`docs/EXTERNAL-CODE.md`](docs/EXTERNAL-CODE.md) | The nine external repos we read or link against, and the licence boundary between them. Read before copying a line out of `reference/`. |
| [`tools/validate_schema.py`](tools/validate_schema.py) | Proves the DDL executes, FKs resolve, and UNIQUE indexes actually enforce uniqueness. |
| [`tools/validate_ops.py`](tools/validate_ops.py) | Checks the 164-op catalogue: unique names, inverses, scope rules, coalescing, and that the prose count matches the tables. |
| [`tools/fetch_external.sh`](tools/fetch_external.sh) | Clones/refreshes `third_party/` and `reference/`. Both gitignored, pinned by tag and commit. |
| [`tools/test_all.sh`](tools/test_all.sh) | Every test binary, both validators, and the spec-vs-binary layout check. Binaries are discovered, not listed. |
| [`tools/build.bat`](tools/build.bat) | Windows build. A `.bat` because `vcvars64` must run in the same shell. |
| [`tools/build-juce.bat`](tools/build-juce.bat) | Windows build of the JUCE tree: `adi_play`, `adi_vst3_probe`, the fixture VST3. |
| [`tools/make_demo_project.py`](tools/make_demo_project.py) | Fills an empty `.adi` with audio clips at chosen sample rates, and optionally a VST3, for listening tests and `adi_play --render`. |
| [`src/adi/`](src/adi/) | The reference implementation: `blob` (SPEC §6.3 layouts), `store` (the `.adi` itself), `ops` + `ops_catalog` (50 ops), `history` (branching undo), `digest` (the replay oracle), `check` (what SQLite cannot enforce), `textproj` (the canonical text projection), `engine/` (snapshot handoff, the audio graph, sub-block scheduling, the routing planner). |
| [`LICENSE`](LICENSE) | AGPLv3 (`AGPL-3.0-or-later`), all of ADI — ADR-0203 d25. Any open-source code may be used; only non-commercial-only and proprietary code are refused (`OPEN_SOURCE_POLICY.md` §4a). |

## The tool

```bash
adi_tool create <file>   # a new .adi
adi_tool info <file>     # what is in it
adi_tool ops             # every registered op, with scope and engine impact
adi_tool digest <file>   # canonical digest of the project tier (the replay oracle)
adi_tool check <file>    # verify what SQLite structurally cannot
adi_tool export <file>   # the canonical text projection, for git diff (ADR-0007)
```

## Verifying the schema

```bash
python adi_daw/tools/validate_schema.py
```

Requires nothing but a Python with `sqlite3` (i.e. any Python). It executes the
DDL into an in-memory database, checks container identity, resolves every foreign
key, catches UNIQUE indexes that don't enforce uniqueness because SQLite treats
NULLs as distinct, and inserts a minimal project with `foreign_keys=ON`.

Run it after any change to `schema.sql`. It has already caught two real bugs.

---

## Design commitments

These are the load-bearing ones. Full reasoning in
[`docs/DECISIONS.md`](docs/DECISIONS.md).

1. **The audio thread never touches SQLite.** The format is a persistence layer,
   not a runtime model. No I/O, no allocation, no locks in the audio callback —
   the DB loads into a heap model that publishes immutable snapshots by atomic
   pointer swap. (ADR-0010)
2. **Every mutation is a typed, attributed op.** This is what makes undo
   persistent and branching, scripting free, and the AI agent structurally
   incapable of doing anything a user couldn't undo with one keystroke. (ADR-0003)
3. **Arrangement first.** The timeline is the default screen and the first
   thing built; the *layout* follows Ableton — channels right, device chain
   along the bottom — while the arrangement and the editing depth behind it
   start from Live and add the best of Cubase, Bitwig, REAPER and Reason.
   Session View, cut by ADR-0037, returns docked in the main
   window Ableton-style and freely detachable, with a Cubase-style MixConsole
   toggle inside it, built **last**, after the arrangement is verified.
   (ADR-0101 and ADR-0117, superseding ADR-0037 in part)
4. **Per-note expression is first-class.** Continuum, Osmose, Seaboard and MPE
   performances are stored as real curves, decoupled from the 16-channel
   transport that carried them. Neither Ableton's nor Cubase's model is a
   superset; storing it as "MIDI channel tricks" loses the performance
   irreversibly. (SPEC §6.3.2)
5. **A missing plugin never silently drops a device.** State is preserved
   byte-for-byte, the device stays in the chain bypassed, parameters are mirrored
   in readable form. (ADR-0011)
6. **Unknown data is preserved — and unknown *essential* data warns before
   render.** Preservation alone protects the file but not the user. (ADR-0012)
7. **Interop is a converter, not a shared file.** Steinberg and Ableton are not
   going to open our format. `.dawproject`, MIDI, AAF and stems are import/export
   paths. Claiming otherwise would be naive. (RATIONALE §4)
8. **Write for portability first, target platforms later.** Everything shared —
   the store, the graph, the op log and undo, the Pd bridge, the CLAP host — is
   standard, portable C++. This is the agents' means to the director's end goal,
   **one installer with tiers** (base DAW · + tools · + ADI plug-ins · + local AI
   · + AI on another PC or server; ADR-0204 d2), on Windows first and on macOS
   and Linux immediately after (ADR-0203 d23). (ADR-0109)

---

## Roadmap

The order of the work from here is [`docs/ROAD.md`](docs/ROAD.md) (ADR-0318 d15); the table
below lists the build steps since the start.

Each step gates the next. No step starts before the previous one is written down.

| | Step | Status |
|---|---|---|
| **1** | Format spec, schema, feature scope, agent design | **done, draft** |
| **2** | Choose implementation language and licence | **done** — C++/JUCE, AGPLv3 (ADR-0203) |
| **3** | The op vocabulary: every op type, payload, inverse | **done** — 165 ops, `docs/OPS.md` |
| **4** | Reference reader/writer library + round-trip test corpus | **done** — store, ops, undo, digest, check |
| **5** | Audio engine skeleton: snapshot handoff, model, transport | **done** — headless, no JUCE (ADR-0036) |
| **6** | JUCE: audio device, the graph, VST3 hosting (ADR-0041), CLAP hosting (ADR-0075), the engine at 32 to 4096 samples (ADR-0042, ADR-0102), plugin parameter ops (ADR-0110) | **in progress** — the session runtime, both hosts, `adi_play`, plug-in parameter ops, automation playback, track delay and group summing are built and tested; **sends and return tracks must play before it closes** (ADR-0203 d3) |
| **7** | Minimal arrangement UI — the first thing you can make a track in | **in progress** — 7.1 merged (the seams, headless), 7.2 begun, no window yet (`docs/STEP-7-PLAN.md`); built purely as Live (ADR-0203 d5) |
| **8** | The agent, at Observe tier only | |
| **9** | Propose and Apply tiers, and the RPC boundary (ADR-0039) | |
| **10** | Visual patching devices — Pure Data via `libpd` (ADR-0035, ADR-0040) | **under way** — Pd runs inside the engine (ADR-0177, ADR-0197); fifteen of Live's audio effects, the two color-bass devices and the analyser are built as Pd devices; Live's MIDI effects, OneShot and Sampler are native; the wrapper's fixed delay is engineered out of the built-ins (ADR-0203 d4); the patch editor remains |
| **11** | The arrangement DAW complete and **verified side by side** against Live, Cubase and Bitwig (ADR-0108) | |
| **12** | The Session View and MixConsole window (F3) (ADR-0101) | **P2, no longer last** (ADR-0203 d10) |
| **13** | **ADiJ**, the DJ application on the same engine (ADR-0105, ADR-0133, ADR-0190). There is no separate live app: the Session view is inside ADI | |
| **14** | Linux desktop: ALSA/PipeWire, LV2, Wayland/X11, packaging (ADR-0109 phase 3) | **built immediately after the Windows version works, with the Mac version, and alongside it where easier** (ADR-0203 d23, the director's D-09) |
| **15** | **ADI Mobile**, iOS and Android: the same engine and `.adi` projects, three modes; built last, designed for now (ADR-0200) | requirements recorded |

From step 7 on, a step is finished when its parity checklists pass against the
live reference DAWs and Adi has signed the session — "verified", not "done"
(ADR-0108).

---

## Open questions

Named so they stay visible:

- **CBOR key-ID registry.** Op payloads use integer map keys; they need an
  actual assignment table and a rule for extending one. (OPS.md §10)
- **Contributor CLA** — keeps relicensing possible, deters the contributors a GPL
  project attracts. Much harder to add once there are contributors. (ADR-0015)
- **Repo home** — this lives in the `Adi` monorepo while it is design work, and
  should graduate to its own repository before the first public commit.
  (ADR-0013)
- Five format gaps that block specific P2/P3 features, listed in FEATURES.md §12.

---

## A note on scope

Taking one of the most mature pieces of software in the industry as the base, and
adding the best of four others and an AI agent, is an enormous amount of work —
Ableton and Cubase alone represent something on the order of a thousand
engineer-years between them. Nothing in this repository
pretends otherwise.

What makes it tractable is sequencing: the format is small enough to get right,
and getting it right is what allows everything after it to be built incrementally
without invalidating what users have already saved.
