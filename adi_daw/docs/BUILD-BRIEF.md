# The build brief: what is built, what the rulings change, and the order of work

**For whoever builds next**: the orchestrator and its agents, a new session, a returning one. Read
this first, then the three documents it points at. It is derived from the decision log (ADR-0001
to ADR-0203), `docs/FEATURES.md` and the roadmap in `README.md`; where it and they disagree, they
win and this file is corrected. Written by win on 2026-10-12, the day the director's review of
Master Reference v1.0 closed (ADR-0203). Dated statements of "built" and "not built" are read off
`main` at `cf20417` plus the two PRs of that day (`win/v1.0-rulings`, `win/v1.0-settings`).

## 0. The one-paragraph brief

ADI is an arrangement-first DAW in C++ with JUCE, AGPLv3, whose project is a SQLite file of
undoable ops (`.adi`), whose devices are Pure Data patches and native DSP, and whose parity base
is **Ableton Live**: Live's layout, gestures and defaults, with the best of Cubase, Bitwig, REAPER
and Reason, and a short list of things no DAW has (a built-in scope that compares any two tracks, the
Loudness Drive, projects that stay local with branching history, collaboration through the user's
own storage, an AI agent that works through the same ops). The format, the op vocabulary, the store,
the engine, both plug-in hosts, the Settings registry and most of Live's devices are built and
tested headless (the README's count, which win measures after each merge). The first window
exists, and the director's remarks R1 to R7 on build `add5102` (2 November) passed the
first-window gate. The next things, in order: make sends and returns play (closes step 6); the
first window, purely as Live (step 7); the P0 editing set; the P1 set; then the Mac and Linux
builds immediately, then P2. Since 5 November the order of work is the plan's milestones (§6.0).
*[24 December: the order of the work is `docs/ROAD.md` (ADR-0318 d15).]*

## 1. The documents, and which one wins

| Document | What it is | Wins over |
|---|---|---|
| `docs/DECISIONS.md` | the decision log, append-only; **ADR-0203** is the director's rulings of October 2026 and reaches everything | everything |
| `docs/review/v1.0-verdicts.md` | the director's verdicts in his words; evidence for ADR-0203 | ADR-0203's wording, where they differ |
| `docs/FEATURES.md` | the scope with priorities P0 to P3 and the format check per row | this file |
| `docs/format/SPEC.md`, `docs/OPS.md` | the file format and the op vocabulary | the code |
| `docs/STEP-7-PLAN.md`, `docs/UI-ARCHITECTURE.md` | the first window: build order, seams, tests, the parity gate | |
| `docs/SETTINGS.md`, `docs/SETTINGS-CATALOGUE.md` | every setting, generated from the registry | |
| `docs/AWAITING.md` | what only the director can measure or hear; rows 6 to 15 are the Live readings the rulings wait for | |
| `docs/ROAD.md` | the order of the work until ADI is out (ADR-0318) | every other page on the order of the work |
| `docs/LANES.md` | who builds what from 25 October: the win, engine and clones lanes, their queues, the director's gates (ADR-0207) | this file on the order of work |
| `collab/README.md` | the rules of work: roster, branches, claims, ADR reservations, the build, what "done" means | |
| `OPEN_SOURCE_POLICY.md` (repo root) | licensing, closed: §4a | |

The Master Reference document (Word, the director's) is outside the repository and is built from
these; it never contradicts them on purpose.

## 2. The rules every agent works under

1. **The standing rule (ADR-0203 d1).** Always the Ableton way unless Live lacks the ability, in
   which case ADI adds. Never do something Live does in a different way. Read Live's behaviour in
   the manual text (`reference/DOCS/_text/Ableton_live12/`, 61 chapter files) or measure it; never
   recall it from memory. Label every measurement with the Live version (the director's Mac has
   Live 11; Live 12 is coming to his PC).
2. **Additions are first-class (ADR-0203 d2).** An ability Live lacks is shown where a user looks
   for it, never hidden in Settings. Only the *default* of something Live already does stays Live's.
3. **The director's deviations stay (ADR-0203 d12):** import with no warp; renders placed with
   Warp off; Ctrl+S = Take Snapshot; tooltips on; MIDI record quantize 1/16; import and bounce
   prompt; function keys do functions; Create Fades on Clip Edges off. Never undo one because of
   rule 1. Confirm a new deviation with him by name.
4. **Ask the director only** for a yes and a priority on an addition, or when Live's way would undo
   something he directed. Everything else is decided: look it up.
5. **Licensing is closed (ADR-0203 d25; `OPEN_SOURCE_POLICY.md` §4a).** ADI is AGPLv3, all of it.
   Any open-source code may be used; keep notices, name the source, add the row to
   `docs/EXTERNAL-CODE.md`. Refuse only non-commercial-only and proprietary code (and GPL-2.0-only),
   silently, as "not usable". **Never raise licensing with the director.** Clones built from
   measurements are always welcome; the director's own clones join the suite when he hands them
   over and are never re-questioned (ADR-0204 d3).
6. **The parity gate (ADR-0108, STEP-7-PLAN §6).** From step 7 on, a piece is "verified", not
   "done", when its checklist has been run side by side against Live and the director signed the
   session. Every deviation is a defect unless he approved it (dated) or an ADR rejects it.
7. **No added delay anywhere (ADR-0203 d4).** If Live adds none, ADI adds none. A bypassed device
   keeps its delay in the compensation. The one exception is a plug-in sent to AudioGridder.
8. **The collab rules (`collab/README.md`):** never commit to `main`; branch per task with the
   agent's prefix; a worktree per task, never the main checkout; `git add` explicit paths only; ADR
   numbers only from the reservation table, through win; logs newest-first in the agent's own file;
   never edit the README's "N checks across M suites" line (win measures `main` after merges);
   never touch another agent's claim rows. The MSVC `/WX` build and `tools/test_all.sh` green are
   the bar; prove a new check can fail.
9. **Docs over code.** If the code disagrees with SPEC, OPS or an ADR, one of them is a bug; fix
   that one and say which. A decision is a new ADR, never an edit of an old one.

## 3. Toolchain and build

- **Windows first.** VS 2022 (MSVC 19.44), CMake 3.31, Ninja; JUCE 9.0.5 (ADR-0238; `third_party/JUCE`,
  AGPL); libpd; the VST3 and CLAP SDKs; the pinned externals of `docs/EXTERNAL-CODE.md`, fetched by
  `tools/fetch_external.sh`. Build: `adi_daw\tools\build.bat werror` (run with
  `NoDefaultCurrentDirectoryInExePath` unset); test: `bash adi_daw/tools/test_all.sh`. Keep paths
  short (JUCE). CI builds seven ABIs including macOS and Linux on every PR.
- **The Mac and Linux versions are built immediately after the Windows version works, and alongside
  it wherever that is easier (ADR-0203 d23).** Not "after the suite ships".
- Python 3 with `python-docx`, `pypdf`, `Pillow` for the document tools; a local LLM
  for mechanical edits only, never review.

## 4. What is built (read off `main`, 2026-10-12)

| Area | State | Where |
|---|---|---|
| The `.adi` format, schema 1.19, 62 tables; five layers; older files upgrade in place | built, validated by two schema checkers | `docs/format/`, `src/adi/store*.cpp`, `tools/validate_schema.py` |
| The op vocabulary: the op catalogue as measured at the merge (205 on main on 8 November, `tools/validate_ops.py`); undo, branches, snapshots, digests | built | `docs/OPS.md`, `src/adi/ops*.cpp`, `tools/validate_ops.py` |
| The store, the op log, history as a snapshot tree, text export, remarks (anchors only) | built | `src/adi/store*.cpp`, `history.cpp`, `textproj*.cpp` |
| The engine: graph, snapshot handoff, transport, delay compensation (8,192 samples headroom), suspension of silent nodes, track delay ±1 s, Live's pan law and three more, mixer automation and device automation playing, group analog summing (8 flavours), Auto Gain Stage | built, headless | `src/adi/engine/`, `docs/BENCHMARKS.md` |
| VST3 and CLAP hosting, plug-in parameter ops (one undo step per gesture), the plug-in panel contract, MPE routing (VST3), missing-plug-in placeholders, `adi_play` | built | `src/juce/` |
| The Pure Data tier: libpd inside the engine, top-level patches, `[adi.param]`, `[adi.transport]`, `[adi.array]`, `[adi.sample]`, MIDI into patches | the runtime, declarations, arrays and sample slots built and tested; no user-patch loader or parameter and state bridge yet; racks and their children are skipped (DEV-09, DEV-10, DEV-01) | `src/juce/pd_*`, `pd/` |
| Live's devices: 16 of Live's audio effects plus Chord Comb and Color Cab as canvases, with native cores for 17, tested on synthetic oracles and none yet against a Live 12 render (DEV-22); the MIDI effects (#207) and Sampler (#208) are to be ported; OneShot is a draft (#278); the analyser | built as stated, each with a synthetic test; the Live 12 renders wait for the measurement seat | `pd/devices/`, `src/adi/dsp/`, `src/adi/pd_builtins/` |
| The plug-in line: ADI RMSC, Smartelectronix ×11, ADI Airwindows (160 algorithms in 11 suites, auto gain). The ZL-based Dynamic EQ was retired on 2026-10-18 (ADR-0204 d1); the director's own clones (ADI-Q, ADI-L, ADI-Clip, ADI Still, ADI Prism: his clones, loaded as ordinary plug-ins; the ruling of 5 November), built from measurements | built as CLAP | `plugins/` |
| The Settings registry (App, Project, Device scopes), the catalogue, bundles, Safe Mode, the Find box's matching | built, no window | `src/adi/settings/`, `docs/SETTINGS.md` |
| The library index (`.adi-volume-id`), the decoding cache, relink by content hash | built | `src/adi/library/`, `src/adi/media/` |
| The control API, the one parameter feed, surface clients (Stream Deck first), MIDI 2.0/MIDI-CI/OSCQuery/CV/TUIO/Link protocol design | designed; the feed built | ADR-0181, ADR-0184, ADR-0185 |
| The Windows virtual audio device (sysvad-derived, MS-PL under `drivers/` only) | built in CI, unsigned | `drivers/` |
| Step 7, the first window: 7.1 the seams (headless) merged; 7.2 `AdiRootComponent` + `TransportBar` begun | the first window built; his remarks R1 to R7 received; the window lane continues (worklist of 5 November) | `docs/STEP-7-PLAN.md` |
| ADiJ (the DJ application), ADI Mobile | designed, not started | ADR-0105/0133/0191, ADR-0200 |

## 5. What the rulings change in code that is already built

Do these as their phase comes; each is a small ADR-cited PR with a test that can fail.

| Change | Ruling | Where |
|---|---|---|
| ~~ADI-Q and ADI-L built into every channel and group, present but off: device nodes not calculated while off, bit-transparent at unity, 5 ms ramps on switching, their delay added to compensation only once engaged; one window for all instances; EQ Match in ADI-Q; the DJ Filter on its cores; the per-channel ADI-L instances are the Loudness Drive's cascade~~ Withdrawn by the director on 5 November: no reserved slots and no separate built-in ADI-Q or ADI-L; his plug-ins load as ordinary plug-ins; their source becomes one unified built-in feature after his list | the record ADR of 5 November (P-6; amends ADR-0203 d14, ADR-0204 d1 and ADR-0209 d11) | — |
| Sends and returns play: the planner accepts send rows, compensates across them, allows the Live loop (a return's enabled send to a return or itself), refuses every other loop; Pre/Post per return; Enable Send; Solo in Place; the three tap points; sends into any track and a pan on a send (ADI's addition) | ADR-0203 d3 | `src/adi/engine/` (the planner), the `mixer.*` and routing ops in `src/adi/ops*.cpp` |
| A bypassed device is not calculated and keeps its delay as a plain delay line | d4 (amends ADR-0057 d6) | the graph's device node |
| The Pd adapter's fixed 64-sample block removed for the built-ins; user patches in 64-multiples run without it; remainders reported | d4 (ADR-0183 d12) | `src/juce/pd_*` |
| The master track summed (console flavours) beside groups; a Crosstalk model (P2) | d14 (amends ADR-0173 d4) | `group_summing`, the ops that refuse non-group tracks |
| Chase MIDI Notes as a switch (on); Reduced Latency When Monitoring; the recording threshold gated by its new switch (off) | d21 | the engine's chase and compensation paths; registry keys landed in `win/v1.0-settings` |
| Zoom around the selection by default; the device strip's minimum height is Live's (169 units, to be measured) | d7 | step 7 code, `lookfeel.zoomOnSelection` |
| History caps: 2000 steps or 1000 MB, compaction never past a named snapshot or a branch point; a daily snapshot; 10,000 snapshots | d13 | `src/adi/history.cpp` |
| Ctrl+S = Take Snapshot; Ctrl+Shift+S = Save As (a new file, carry on in it); Save a Copy; Collect All and Save; the ZIP export unchanged | d6, d13 | file commands (step 7) |
| `project.sampleRate` default 44.1 kHz | d18 | the next schema minor (`docs/format/`) |
| SPDX headers of ADI's own files to `AGPL-3.0-or-later`, leaving every third-party-provenance file alone | d25 | a mechanical PR; `docs/EXTERNAL-CODE.md` is the list to respect |
| Random MIDI effects: Live's behaviour by default, a "keep this result" switch that stores the seed | d7 | Random, Chord, Velocity devices |
| The learned-tone rule for Color Cab (keeps its tone when the reference file is missing) | d8 | `src/adi/dsp/colorcab.*` |
| `agent.asyncServices` = Built-in by default; the stem model in its own process | d8 | the agent's async services; `tools/` for the model download |

## 6. The order of work

Each phase ends with: `/WX` clean, `test_all.sh` green, CI green on 7 ABIs, the new checks proved
able to fail, the agent's log entry, and from step 7 on the parity checklist run against Live and
signed. win measures `main` and updates the README count after each merge.

### 6.0 The milestones (from 5 November)

**The order of work is `docs/PLAN.md` §2:** M0 green main and the records; M1 the window on what
the engine merged, his plug-ins as ordinary plug-ins; M2 the edit kernel and the gesture; M3 time,
media, MIDI in and safe files; M4 signal paths as Live, one meter, the Mix View's P1; M5 renders,
export, crash safety, DAWproject; M6 notes, pitch, takes, automation passes, warp; M7 the device
platform; Track C, the control core, on the director's timing (Q-C: now, on a seat of its own);
then P2 by priority. The phases below stay the scope map; where their order differs, the
milestones win. *[24 December: the order of the work is `docs/ROAD.md` (ADR-0318 d15).]*

### Phase A — close step 6: sends and returns play (P0)

0. Precision (ADR-0207 d2): Live's scheme by default — first the double summing at every mix point (ADR-0205 d6), `Graph::accumulate` and every other sum
   accumulate in double and convert once; the Fact Sheet's cancellation case as a test. The
   processing precision was ruled on 25 October (ADR-0207 d2): Live's scheme by default (32-bit
   processing, 64-bit summing), 64-bit end to end as the option on the Audio page; the sample type
   is templated through `AudioIo`/`NodeIo`, the nodes, the hosts and the Pd tier
   (`PD_FLOATSIZE=64`) so the switch is one graph; do the double summing first.

1. The planner: send rows planned, delay-compensated, the Live loop allowed, all other loops refused
   (test: a ring of two returns is refused; a return's self-send plays with measured latency).
2. Pre/Post per return; Enable Send / Enable All Sends; a new send fully down (until measured).
3. Solo in Place and the return rules; Solo/Cue, Cue Out, Cue Volume; the metronome to Cue Out.
4. Tap points Pre FX / Post FX / Post Mixer on sidechain and track-to-track routes.
5. ADI's sends into any track and a pan on a send; the converted-project test reversed to "plays".
6. A send tapped before the console colouring on summed groups.
7. The master summed (d14); Crosstalk is P2 and waits.

### Phase B — step 7, the first window, purely as Live (P0)

Follow `docs/STEP-7-PLAN.md` parts 7.2 to 7.6 with these rulings applied as they are met:
- keys: Tab switches views, F3 Session View, F7 offline processing, Ctrl+P the palette, Ctrl+I
  Live's inserts, Ctrl+S Take Snapshot, Ctrl+Shift+S Save As, Ctrl+Alt+F Create Fade;
- zoom around the selection; per-window interface zoom; the device strip's fixed minimum; it
  grows upward only; no touch-only paths (they wait for ADI Mobile);
- the Info View inside the Browser's column (ADR-0261 d17), tooltips on at 600 ms, remark marks; the
  agent under the Browser's AI label, shown when it can answer (ADR-0261 d1, d2); the Status Bar, where a failing plug-in and a failed rebuild are named;
- the mixer strip (7.6) with send knobs and return strips, Split Stereo Pan, the loudness meter on
  the master only, the small scope and spectrum in each strip (drawn only while visible), the
  summing dial and flavour menu on groups and the master;
- full right-click menus, hover states and modifiers as Live; the side swap optional, Live's sides
  the default; the Arrangement is the opening screen.

### Phase C — the P0 editing set

Time-range selection as Live; Live's fade handles (length and curve, one fade for all selected);
tempo detection from audio with warping (Warp on a clean import = Live's Auto-Warp, markers on
each bar); Insert Silence; clip loop windows; the note editor's five actions already built, then
quantize, transpose and controller lanes; Live's Collect All and Save; the import prompt (audio,
video) and the bounce prompt with "don't show this again".

### Phase D — the P1 set (the first release anyone would use)

In this order unless a dependency says otherwise:
1. Automation shapes, exactly Live's set; Live's Automation Arm; clip envelopes play; send levels
   automated like a fader.
2. Capture: MIDI as Live and the 30-second audio memory.
3. Scale Mode exactly as Live 12, with the note editor; tunings and a tuning per key change.
4. Multi-threaded graph processing (ADR-0102 d4).
5. The plug-in scanner out of process, always (R-17, D-03).
6. Stem separation built in: the 4-stem model in the installer, its own process; services for N
   stems; the model's licence under the two refusals.
7. The Loudness Drive as one automatable gain over the leaf tracks' input gain (ADR-0203 d14),
   engaging nothing: the cascade is whatever clippers and limiters the user places, his own
   plug-ins included; with export LUFS targeting (default no normalising) and the Export settings
   page.
7a. ~~ADI-Q and ADI-L, present but off on every channel and group, and the window that lists them
   all (ADR-0204 d1), once the director hands over the two clones; until then both slots exist and
   are empty.~~ Withdrawn on 5 November.
7b. The installer with tiers (ADR-0204 d2): base · + tools · + ADI plug-ins · + local AI · + AI on
7c. The export queue with stem jobs (ADR-0071, P1 by ADR-0205 d5): one pass renders the ticked
7d. NI Stems export (`.stem.mp4`) as a queue job, P1 (ADR-0205 d8); the Export page's Cubase + REAPER
7e. **Cancelled (ADR-0234).** ~~(phase F) The ArtCraft bridge (ADR-0206 d4)~~: a surface-class client of the control API paired like
   a surface, with a transport subscription on the API; Send to ADI through the OTIO/AAF converters (P2);
   Return to FilmCraft as an After Export action; ADI as transport master. P3 waits on storytold
   (`docs/INTEROP-ARTCRAFT.md` §8).
   parity set (ADR-0205 d9), the P1 part with the queue, the P2 part in phase F.
   sources; the `.adiviz` Visual Story Director rides on it at P2 (ADR-0205, `docs/EXPORT-VISUAL-STORY.md`).
   another machine; Windows first, the other two systems with Phase E.
8. Freeze (track; Freeze All Channels; Freeze Group with its warning), Bounce in Place, Bounce to
   New Track; renders placed with Warp off; freeze fingerprint.
9. Save As, Save a Copy; the history window as Live's Undo History plus branches and snapshots;
   the caps of d13; the daily snapshot.
10. Every requested file type imports and converts (AAC/M4A included); a file plays before its
    decoding finishes; the "analysed" folder; warp markers kept with a sample in the library.
11. Ableton Link (the SDK, GPL-2.0-or-later); Keep Monitoring Latency; the Delay Compensation and
    Reduced Latency switches; Track Delay's selector as Live's.
12. Live's remaining devices at P1 (the MIDI effects' parity checks, OneShot), the random "keep
    result" switch, Color Cab's learned-tone rule.
13. The Settings window with Live's ten tabs and order, ADI's pages after, the Export page, no New
    track page, the Find box with related words, Device-scoped marks.
14. AudioGridder with its fallback (the one delay exception).
15. System audio as a track input; the loopback channel.
16. The scope (ADR-0167) as an editor-style window, with the strip mini-views; the analyser's
    windows (ADR-0183), PerceptoMap ported directly now that licensing allows it.
17. Range commands (cut, copy, delete, silence); ripple edit; take lanes and comping; the hitpoint
    detector serving slicing, Audio Alignment (P2) and tempo detection.
18. Templates in the User Library; Collect and Export to ZIP (built) beside Collect All and Save.
19. **FilmCraft's base cancelled (ADR-0234); the integer time base and timecode stay (TM-IC-01).** The exact time-base converter (ADR-0206 d3): one pure component in the time library,
    `units_per_second` (FilmCraft's 254,016,000,000; samples for SoundCraft) ↔ frames, nanoseconds,
    musical ticks, with the range check; tests from `docs/INTEROP-ARTCRAFT.md` §3.
20. **Cancelled (ADR-0234).** ~~The schema reservation `external_sessions` + `external_links` (ADR-0206 d3)~~ as an additive minor
    of its own (ADR-0144), separate from the `project.sampleRate` default change.

### Phase E — Mac and Linux, immediately (ADR-0203 d23)

As soon as Phase B runs on Windows: CoreAudio and the macOS bundle (Gatekeeper, codesign); ALSA /
PipeWire, LV2 at P2, Wayland/X11, packaging. Wherever a piece is easier to build for all three at
once (the audio device layer, the installer), do it then, not later.

### Phase F — the P2 set

Session View (docked, detachable) with the crossfader and the launch settings; racks and macros as
adi_multimapper (curves, N:1 summing with a cap); external control surfaces (Stream Deck first) on
the one feed; remarks as Word's comments with a panel; collaboration through the user's bucket
(the op stream, 100,000-snapshot cap); the render matrix; Crosstalk; the DJ Filter device (after
reading rekordbox's options); Cubase's fade editor on double-click; step input, Humanize/Randomize,
Live 12's MIDI Tools; auto gain-match for any plug-in; the `.amxd` translator; the LAN audio node
(SonoBus); MIDI clock and timecode sync as Live; Save as Default Audio/MIDI Track; settings profiles
and the change log; the Scripts page with the Scripting API; the cloud backup command; the
sub-sample nudge with Audio Alignment; the ADI virtual audio device; VariAudio-class editing is P3.

### Phase G — P3 and ADI Mobile

The pattern editor; Expression Maps and the Logical Editor; ARA; chord track; video sync; Sound
Designer II; then ADiJ (step 13) and ADI Mobile (step 15, ADR-0200).

## 7. What is measured before a text calls it finished

`docs/AWAITING.md` rows 6 to 15: the device strip's height; nine send and return readings; Track
Delay's range; Shifter's latency; Auto Filter side by side (Live 12); plug-in failure and the
Configure-mode warning; automation after save and the curve's shape; Save As / Save a Copy; MIDI
file import and export; fresh-install defaults (fades, driver order, takeover, record quantize,
chase, the Settings tabs, the theme); the editing behaviours that follow Live once measured. A
registry default that says "once measured" changes on the reading, as an amendment, without asking.

## 8. Open points that are not blockers

- Live 12 on the director's PC (for the Live 12-only readings); his Mac has Live 11.
- The stem model's choice and licence (the two refusals apply; no question for the director).
- The schema minor that changes `project.sampleRate`'s default to 44.1 kHz.
- The mechanical SPDX header PR (d25).
- The README's test count after each merge (win's).
- `adi_changeset_tests`' preview bound, raised in `win/v1.0-settings`.
- The Vital fork's folder (`adi-vst/vital` → `adi-vital/vital`), outside this project.
- The director's macro device file, for matching D-06's summing exactly.
- The director's list of plug-ins to rework (the unified feature waits for it); his plug-ins are
  measurement-based and are never re-questioned (ADR-0204 d3).
- The Live 12 measurement seat (G-1): answered 5 November, the director himself from Sunday 9 November; the readings themselves are still to come.
- The plan's choices Q-A1 to Q-N2 (PLAN §6): Q-A1 to Q-E, Q-K and Q-GRID answered 5 November; the rest as their milestone comes.
- The per-scene chunk schema (File 2) of `docs/EXPORT-VISUAL-STORY.md`, to be supplied by the director.
- The AI companion (ADR-0205 d7): a direction with no priority until the director rules.
- A stem container CDJs read from USB: none exists; AWAITING row 17 (ADR-0205 d8).
- ArtCraft: FilmCraft's `--control 0` behaviour, whether `file.importAaf` can target an existing sequence, EffectCraft's command set (unverified; read when phase F starts); whether the director proposes `events.subscribe` upstream (ADR-0206 d5).
- `files.sampleEditorOpens` default → `inPlace` (Live's way; ADR-0206 d6) with the next registry PR, together with the `record.warpDetectTempoChanges` help fix.
- The registry help of `record.warpDetectTempoChanges` cites Live 12 manual 9.2.3; the sentence is
  in 9.2.1 (one-line fix with the next registry PR).

## 9. What the orchestrator must not do

Commit to `main`; use the main checkout for work; edit the README's
count line, another agent's log or claim rows; take an ADR number outside the reservation table;
change a licence or ask the director about one; publish anything under `AdiGuard/` or `adi-vst/`;
undo a listed deviation because Live differs; hide an addition in Settings; call a step "done" that
the director has not signed as verified; add delay anywhere Live has none; open a second control
server for any external application, or let the core know a Craft app exists (ADR-0206 d1); write a row
into `external_sessions` or `external_links` except through their ops (ADR-0206 d3); design the
unified built-in feature before the director's list; reserve a slot for his plug-ins; host his
VST3 inside a built-in device.
