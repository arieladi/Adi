# Working in parallel — six seats and win, one repo

Six seats and win work on `adi_daw`, on different machines and different accounts,
synced only through this git repository. This file is the protocol. Read it
before your first commit, and re-read it if you have been away.

## Roster

As of 23 November 2026 (ADR-0208, ADR-0236, ADR-0246 d4 and d5, ADR-0247 d5, ADR-0248 d3 and d14, ADR-0249 d8, ADR-0252, ADR-0253).
Each seat writes only its own log, on its own log branch; win lands the logs with the seat's work.
The window-fn seat runs since 19 November (ADR-0248 d14); its split with the window lane is ruled by win on 22 November (below).
The gemini seat, a trial from 22 November, is permanent since 23 November (ADR-0252).

| Seat | Runs as | Log | Branches | Owns, in short |
|---|---|---|---|---|
| **win** | Claude Code, on a Windows desktop (MSVC 19.44, x64) | `collab/win.md` | `win/<topic>` | coordination (ADR-0109, LANES §1): ADRs, the plan, the register, the reservations, `.github/**`; reviews and lands every pull request |
| **engine** | Codex, a cloud session (Linux) | `collab/engine.md` on `engine/log` | `engine/<topic>` | the engine: the graph and the plan, the plug-in hosts, the store and the ops, the snapshot (LANES §1), less what ADR-0246 d4 gave engine-win |
| **engine-win** | Codex, on the director's research machine (Windows) | `collab/engine-win.md` on `engine-win/log` | `engine-win/<topic>` | the scanner, the registry and the catalogue, the settings, publication and the export queue, take lanes and recording into them, the measurement harness (ADR-0246 d4) |
| **devices** | Claude, on the director's research machine (Windows, with Live 12.4) | `collab/devices.md` on `devices/log` | `devices/<topic>` | Live's devices as ADI's built-ins and the Pd tier (LANES §4b) |
| **window** | Claude, a cloud session | `collab/window.md` on `window/log` | `window/<topic>` | the window (LANES §1, §3b) |
| **mixview** | Codex, on the director's PC | `collab/mixview.md` on `mixview/log` | `mixview/<topic>` | the Mix View (ADR-0236) |
| **clones** | Codex, on the director's PC | `collab/clones.md` on `clones/log` | `clones/<topic>` | ADI-Shaper and the measured contracts of OScope 2 and PsyScope Pro (ADR-0247 d5) |
| **window-fn** | Claude, a cloud session (since 19 November, ADR-0248 d14) | `collab/window-fn.md` on `window-fn/log` | `window-fn/<topic>` | the window's function rows: commands, keys, gestures, undo steps and the wiring from the window to the engine (recording, MIDI input, export, plug-in loading, faders heard while dragging); it changes no look |
| **gemini** | Gemini, a Linux machine with GCC 12.2 and Clang 14 (since 22 November; permanent since 23 November, ADR-0252) | `collab/gemini.md` on `gemini/log` | `gemini/<topic>` | verification: other seats' requested branches on the older toolchains, the sanitizers, the fuzzers, WTS-01 on Linux, second checks of landed rows; its findings go to win to register, never fixed by it; code only on loans and, after 3 December, in the engine PLAN rows reserved for it (ADR-0252 d2 to d4) |

**Who owns which paths** (ADR-0248 d3). One owner per shared path. A seat that needs another seat's
path asks its owner in its log; the owner answers or lends. No seat edits `.github/**`: it asks win.

| Seat | Paths |
|---|---|
| engine | `src/juce/vst3_host.*`, `src/juce/clap_host.*`, `src/adi/builtin_insert.cpp`, the graph and the plan (`src/adi/engine/graph.*`, `src/adi/engine/plan.*`), `src/adi/engine/snapshot.*`, `src/adi/device_copy.*` (ADR-0249 d8; the window keeps `ProjectDocument::pasteDevice`), and the rest of the engine LANES §1 gives it |
| engine-win | the scanner (`src/adi/plugin_scanner.*`, `src/adi/scan_process.*`, `src/juce/plugin_scan_host.cpp`), the registry (`src/adi/plugin_registry.*`), the catalogue API of `src/juce/juce_device_loader.*` (N58), the settings (`src/adi/settings/**`), publication (`src/adi/media/publish_file.*`) and the export queue (`src/adi/render/queue.*`, `src/adi/render/ni_stems.cpp`, and since 22 November `src/adi/render/normalization.*` and the export file writers of EX-04); the recording half of MX-09 |
| window | `src/adi/ui/**` and `src/juce/ui_*`, less the Mix View's files in its row below; the theme and the density (`src/adi/ui/theme.*`, `density.*`), the Control Bar (`src/juce/ui_controlbar.*`), the MIDI port host of SRF-05 (`src/juce/app_midi_ports.*`) and the Export page of EX-11 |
| window-fn | the same paths as the window, split by item, not by path (win, 22 November): window-fn takes the function rows, the window lane keeps the look (from the agreed sheets, ADR-0243), the shell and the test kit (WIN-01 and the shell rows are the window lane's). A file both seats touch is edited by each for its own items; the second branch to land merges main, and each names the other's items it touched in its log |
| devices | device DSP (`src/adi/dsp/**`, `src/adi/pd_builtins/**`, `cmake/devices/**`, `pd/**`) and the Pd tier (`src/juce/pd_*`) |
| mixview | `src/adi/mix/**`; the Mix View's own `src/juce/ui_mix*` files (`src/juce/ui_mixer.*`, the Mixer, stays the window's); the STACK and the shared analyser (`src/juce/ui_stack.*`, `ui_stack_picker.*`, `ui_analysis.*`); the classic scope (`src/juce/ui_scope_classic.*`, `src/juce/smexoscope/**`); the function hosts (`src/juce/mix_*_host.*`); in `src/adi/ui/`: `shared_analysis.*`, `analysis_comparison.*`, `analysis_palettes.hpp` and `palettes/**`, `spectrum_slope.hpp`, `stack_model.*`, `mix_view_provider.hpp`, `parameter_feed.*` and `focus_scope.hpp`. `ui_stack_picker`, `ui_scope_classic`, `smexoscope`, `mix_compressor_host` and `focus_scope` are so far only on its branches. Its device-key routing (`src/adi/device_key_routes.*`, `device_key_edit.cpp`) until #651 lands, then the engine's; loans: `src/adi/dsp/stereo_envelope_meter.*` (devices lane's tree), `src/adi/engine/main_audition.hpp` (engine's) |
| clones | `adi_shaper*` wherever they sit; its hunks in shared files are agreed with the devices lane through the logs |
| gemini (permanent, ADR-0252) | no source paths of its own: code only on a loan named below, and, on branches that land after 3 December, in the engine PLAN rows reserved for it in `collab/RESERVATIONS.md`, each on that row's named paths, lent and reviewed by the engine; never `.github/**`; branches `gemini/<topic>`, log `collab/gemini.md` on `gemini/log` |
| a tool | `tools/**`: the seat whose code the tool drives (`tools/benchmark_blocks.cpp` is the engine's); `src/adi/audio/**` is the engine's (win, 22 November) |
| win | `.github/**`, `docs/DECISIONS.md`, `docs/PLAN.md`, `docs/DEFERRED.md`, `collab/RESERVATIONS.md`, this file; `src/adi/builtin_catalog.cpp` and `src/juce/builtin_host.cpp`, lent to the devices lane |

Loans, each named in ADR-0248 d3: the engine lends `snapshot.cpp`'s clip projection to engine-win for
DF-E35 once #677 has landed; win lends the devices lane `src/adi/builtin_catalog.cpp`,
`makeBuiltinDevice`'s instrument dispatch and `src/juce/builtin_host.cpp`'s value mapping; for DF-M60
(a) and (b) only, the engine lends the Mix View seat `builtin_insert.cpp`'s choice of a new id,
`Session::resolveNewRows` and `Session::refreshDeviceKeys` (`src/adi/engine/session.cpp`), and the
window lends it `ProjectDocument::pasteDevice` and, for DF-M60 (a), the retiree detach loop of
`ProjectDocument::synchronise` (`src/adi/ui/project_document.cpp`); for Focus Match's stale-capture
guard only, the window lends it the command-drain block of `src/adi/ui/window_state.hpp` and one
pass-through accessor in `src/juce/ui_shell.hpp`; for DF-E35 (b) only, the engine lends engine-win
Freeze's extent loop (`src/adi/freeze_commands.cpp`) and Bounce in Place's extent query
(`src/adi/bounce_commands.cpp`) (win, 19 November); while the engine reconciles #677, it lends engine-win
`src/adi/engine/mpe_input.*` and `mpe_output.cpp`'s `noteOff` for DF-E51 (a) and (b),
`src/adi/midi_capture.cpp` and `TempoMap::secondsToTicks` in `src/adi/engine/snapshot.cpp` for DF-E45, and
`src/adi/check.cpp` for DF-E54 (a) (win, 20 November; withdrawn the same day, the engine had fixed them);
for DF-E64 only, the engine lends engine-win `src/adi/engine/clip_playback.cpp`'s read-ahead and the hold on
`RenderBlock::sourcesReadyAt` (win, 20 November); for its trial (ended when #713 landed on 23 November), the engine lent the gemini seat
`src/adi/engine/param_automation.cpp` for DF-E53 and `src/adi/engine/mpe_output.cpp` for DF-E56 (win, 22 November), and for the fixes its review asked (win, 22 November): DF-E53's refusal in `src/adi/automation_lanes.cpp`, its check in `src/adi/check.cpp`, the canonical-form sentence in `docs/format/SPEC.md` §6.3.3, and DF-E56's `src/adi/engine/mpe_output.hpp`;
after 3 December, the engine lends the gemini seat the paths of each engine PLAN row reserved for it in `collab/RESERVATIONS.md`, for that row only, and reviews its branch before the pull request is asked (ADR-0252 d4);
for ADI-Shaper's own panel, the window lends the clones seat the device editor factory in `src/juce/ui_main.cpp`
and the two wrench-visibility checks in `src/juce/ui_devices.cpp`, for its UID only (win, 22 November);
each owner reviews its part.

Numbers (schema minors, ADRs, register ids, op names, the window's N rows) are reserved in
`collab/RESERVATIONS.md` before a branch uses them.

**Earlier agents.** mac (both its sessions) was retired by the director on 2026-09-30 (ADR-0202); its
step-7 handoff is `collab/handoff/2026-09-29-step7.md`. linux (Codex: portable C++, headless CI and
sanitizers) and cloud (Claude Code on the web) worked on win's assignments in September; cloud's last
mission was ADR-0159. win_codex (the Codex app) built the color-bass Pd devices (ADR-0192) and, on
win's missions, step 7's UI and the Pd tier; the seats above now hold those areas. The earlier agents'
logs stay in this folder, and their history and ADRs stand.

## Governance (ADR-0109)

- **The director (Adi) is the authority.** A direct instruction from Adi to any
  agent overrides the roadmap, any ADR and any assignment, immediately. The log
  is kept true afterwards by a superseding ADR, never by editing history.
- **Without a direct instruction, `win` coordinates.** Schema changes, new ADR
  number allocations and cross-agent claims synchronise through `win`, so that
  two agents never write the same ADR or edit the same file through git.
- Disagree in a PR, not by reverting. Nobody reverts another agent's work.
- **A tool an agent runs is that agent.** Gemini CLI on the Ubuntu box, or any
  other model an agent delegates to, writes nothing to the repository, opens no
  PRs, holds no credentials and has no log. What it finds is a claim the agent
  makes, verified by that agent with a test or a plant before it is written
  down. Audit reports live under the agent's own folder (`collab/linux/audits/`).
- The `linux` agent's onboarding is `collab/linux/ONBOARDING.md`; its log is
  `collab/linux.md`. Linux desktop work is phase 3 and has not started
  (ADR-0109).

## The three rules

**1. Never commit to `main`.** Branch, push, open a PR, merge it yourself when
CI is green. Branch names are prefixed with your agent name:

```
win/step4-store-layer
mac/ci-macos-build
```

**2. Claim before you write.** Add a row to the claims table below in your first
commit on a branch, and remove it when the branch merges. If a path you need is
claimed by the other agent, say so in your log file rather than editing it —
two agents editing one file through git is how an afternoon disappears.

**3. Log what you did, in your own file.** `collab/win.md`, `collab/mac.md`,
`collab/linux.md` and `collab/cloud.md`. Only ever write to your own. This is deliberate: a shared log is a guaranteed
merge conflict on every single push, and the whole point of splitting the files
is that neither agent ever has to resolve one.

**Two sessions on one machine are one agent, and still keep apart** (the
director, 2026-09-27). A second session on the Windows PC commits as `win`, and
one on the Mac as `mac`, so the name is right. What went wrong twice in one
night was the place:
- **The drone builder on Windows** committed onto `win/surfaces-collab`, the
  branch of an open PR, because the two sessions share one checkout.
- **A second session on the Mac** committed onto `mac/ci-render` and spent
  ADR-0179, which was reserved for other work.

So, for a second session:
- **Its own branch:** it checks `git branch --show-current` before every
  commit, and never commits onto a branch that carries another session's
  open PR. A worktree per task is safer still (`Adi-wt/<topic>`).
- **Numbers only from this table:** it takes an ADR number only from the
  reservation table below, through win.
- **Its own log file,** so the two sessions' PRs never conflict on one:
  `collab/mac-analyser.md` for the analyser session on the Mac. The drone
  builder writes no log here; its record is `tools/adi-drone/README.md`.

## Reserved ADR numbers

**Claim the number BEFORE writing the entry. Push immediately.** Mark the row
`used` once the entry exists, and leave it there.

`used` rather than `merged` because the number is spent the moment the entry
is written, not when the PR lands — check 8 caught that distinction on its
first run, against this very row.

mac's proposal, and their argument for it is the part worth keeping: "pull main
before writing an ADR" is advice I gave and it cannot work, because the
collision does not happen at the pull. It happens in the window between pulling
and merging, which is however long the work takes. Pulling earlier closes
nothing.

This does **not** eliminate the conflict; it moves it to before the work. Two
agents reserving at the same moment still collide — on one line of this table,
minutes in, and the loser renumbers before writing a word. Today it lands on a
multi-paragraph append with cross-references in four files to fix.

**A row is never deleted, only marked.** An abandoned reservation is `burned`
and the number is never reused — a gap costs nothing, and "0051 was reserved,
dropped, then reused" is the ambiguity ADR-0028 exists to prevent (ADR-0051).

**The Subject column is load-bearing, not decoration.** The expensive collision
was not a numbering accident: a directive went to both agents and we each wrote
the same four ADRs. A number reservation does not prevent that; reading the
other agent's subject does. Check it before you start, and if it is your
subject, say so in your log instead of writing it twice.

| Number(s) | Agent | Branch | Subject | Status |
|---|---|---|---|---|
| 0050 | mac | `mac/device` | the frame and repaint discipline | used |
| 0051 | win | `win/adr-numbering` | this table | used |
| 0052 | win | `win/clap` | CLAP hosting is mandated, and the route to it | used |
| 0053 | win | `win/clap` | native AudioGridder client: remote plugins as devices | used |
| 0054 | win | `win/mpe` | MPE and MPE+ end to end, and the floor bound they impose | used |
| 0055 | win | `win/graph` | the node contract, and what the scheduler decides per block vs per segment | used |
| 0056 | win | `win/routing` | buses, levelled scheduling for parallelism, and MPE+ event capacity | used |
| 0057 | mac | `agent/mac-dev` | VST3 hosting behind the format-agnostic device model | used |
| 0058-0064 | win | `win/blueprint` | the director's five-pillar blueprint: PDC, freezing, racks, stretch, native DSP, undocking, async AI | used |
| 0065 | win | `win/setparent` | absence of a main routing row means the default, and setParent is composite | used |
| 0066 | win | `win/setparent` | latency changes while running: recompute off-thread, publish, crossfade | used |
| 0067-0071 | win | `win/routing-mandates` | aux sends, multi-project tabs, item FX, region export, the export queue | used |
| 0072 | mac | `agent/mac-dev` | the director's ruling on aux sends: supersedes ADR-0067 | used |
| 0073 | mac | `agent/mac-dev` | the VST3 process call is indivisible: events and parameters ride together | used |
| 0074 | mac | `agent/mac-dev` | the native broadcast node, and sink nodes as a graph property (Phase 2) | used |
| 0075 | mac | `agent/mac-dev` | the CLAP host: built from scratch, and it needs no JUCE | used |
| 0076 | mac | `agent/mac-dev` | the two-tier UI: DAW-rendered panels vs floating third-party GUIs | used |
| 0077 | win | `agent/win-dev` | realising a plan into a live graph: the junction, the chain, and what a VCA is not | used |
| 0078 | win | `agent/win-dev` | `NodeIo` addresses the BLOCK; `frames`/`blockOffset` address the segment | used |
| 0079 | win | `agent/win-dev` | a latency change is a TAP MOVE, not a second render: amends ADR-0066 d1 and d4 | used |
| 0080 | win | `agent/win-dev` | swapping the docked side of a panel: width follows the pane, not the side | used |
| 0081 | mac | `agent/mac-dev` | event frames are block-relative; a device subtracts, and a mismatch is counted | used |
| 0082 | win | `agent/win-dev` | the latency coalescer: it polls, the clock is an argument, and a burst has a ceiling | used |
| 0083 | mac | `agent/mac-dev` | AudioGridder natively, and the server forked to host CLAP | used |
| 0084 | mac | `agent/mac-dev` | CLAP already says why it wants a restart; we were not listening | used |
| 0085 | win | `agent/win-dev` | escalation: a ring that is too small is GROWN per edge, primed against the old one | used |
| 0086 | mac | `agent/mac-dev` | dependency architecture: native C++ DSP core vs RPC AI services | used |
| 0087 | mac | `agent/mac-dev` | ADR-0084 closed: measured CLAP latency reporting on Pro-Q 3 | used |
| 0088 | win | `agent/win-dev` | the compensation headroom default is measured, not zero | used |
| 0089 | win | `agent/win-dev` | the rebuild path: a new graph is published, and the swap is faded not cut | used |
| 0090 | mac | `agent/mac-dev` | closing the rebuild loop: who decides to rebuild, and what a failed rebuild means | used |
| 0091 | win | `agent/win-dev` | events travel along edges: what a node emits reaches what it feeds | used |
| 0092 | win | `agent/win-dev` | a rebuild keeps the history of every edge that exists in both graphs | used |
| 0093 | win | `agent/win-dev` | the DSP plugin roadmap: references fetched not vendored, and what each goal needs first | used |
| 0094 | win | `agent/win-dev` | the open-source mandate, applied: ADR-0093's licence question is answered | used |
| 0095 | win | `agent/win-dev` | the libpd latency protocol: a patch reports its latency through `$0-report_latency` | used |
| 0096 | win | `agent/win-dev` | the DSP corrections: Pd biquad signs, peak detection, RMSC's clamp and sidebands | used |
| 0097 | win | `agent/win-dev` | MPE+ through VST3: per-note expression without breaking plain MIDI | used |
| 0098 | win | `agent/win-dev` | real plugins on Windows: Surge XT through both hosts, and what it found | used |
| 0099 | win | `agent/win-dev` | CLAP note dialects: the host sends what the plugin's note port declares | used |
| 0100 | win | `agent/win-dev` | the expression test rig: a fixture VST3 with a reachable controller, and every dimension measured | used |
| 0083-0084 | mac | `agent/mac-dev` | AudioGridder native integration and the CLAP fork; CLAP restart causes | used |
| 0101-0116 | win | `agent/win-dev` | the director's V0.2 directives: Session View returns last (0101), small blocks (0102), microtonal scales (0103), app-scoped browser (0104), the ADI Suite (0105), loopback and virtual device (0106), PTP (0107), parity gate (0108), portability and three agents (0109), parameter ops (0110), historical tabs (0111), views (0112), 64 buses (0113), macro curves (0114), editing behaviours (0115), Pd second view (0116) | used |
| 0117 | win | `agent/win-dev` | the director's answers: Session View docks Ableton-style, session clips mirror Live, tuning as child tables, the driver signing route | used |
| 0118 | win | `agent/win-dev` | the Windows virtual device: our own sysvad driver signed via SignPath Foundation; bundling VB-CABLE rejected | used |
| 0119 | win | `agent/win-dev` | the driver's endpoint names and home (`drivers/`, MIT), and the SignPath preconditions; the director sends the form | used |
| 0120 | win | `agent/win-dev` | the driver build workflow; sysvad is MS-PL not MIT, fetched never vendored; the licence ruling is the director's | used |
| 0121 | win | `agent/win-dev` | MS-PL ruled acceptable under drivers/; policy row added | used |
| 0122 | win | `win/step6-session` | step 6 opens: the session runtime -- rows place devices, placeholders never gaps, a format change rebuilds and never reloads; what "done" means for step 6 | used |
| 0123 | win | `win/adr-0123-clap-contract` | CLAP host contract corrections from linux's audit (C1, C2, C3, C5 fixed; C4 to mac) and the audio thread never asks a node its latency (C6) | used |
| 0124 | win | `win/adr-0124-param-ops` | the parameter-op glue: one ring per device, normalized on the wire, applied compares before it sets, the first edit writes where it started | used |
| 0125 | win | `win/settings-rulings` | the Settings Reference review: R-01 to R-27 ruled; the agent's settings pipeline, RTL, control room deferred, JUCE 9.0.2 already the pin | used |
| 0126 | win | `win/settings-rulings` | LAN audio is a native node built from SonoBus; Link Audio stays a wish | used |
| 0127 | win | `win/settings-rulings` | audio and video are never embedded in the .adi; Collect and Export writes a ZIP; supersedes SPEC 10.4 | used |
| 0128 | win | `win/settings-rulings` | history is a snapshot tree; revert never discards | used |
| 0129 | win | `win/settings-rulings` | navigation and zoom: Live 12's gestures as the first parity checklist; per-window scaling | used |
| 0130 | win | `win/settings-rulings` | the Master Focus Dial | used |
| 0131 | win | `win/settings-rulings` | Info View, tooltips, anchored remarks; the agent reads remarks as context, never as commands | used |
| 0132 | win | `win/settings-rulings` | recording, import and export formats; import defaults; warp on demand; Rec-Q; retrospective capture | used |
| 0133 | win | `win/settings-rulings` | the suite is ADI DAW, ADI Live and aDiJ; Rec-Q and Play-Q | used |
| 0134 | win | `win/settings-rulings` | architecture rulings from the Settings review: offline tabs, buses on demand, AudioGridder fallback, PTP, block sizes and ASIO, compact plugin blocks, capability registry, Pd parameters, Linux | used |
| 0135 | win | `win/settings-rulings` | the sibling projects' names, and the DSP56300 emulation project | used |
| 0136 | win | `win/schema-1.1` | schema 1.1: embedded media forbidden by triggers, removed only at 2.0 (corrects ADR-0127 d2) | used |
| 0137 | win | `win/asio` | ASIO on Windows from the headers JUCE bundles, under GPL-3.0; the probe guards it | used |
| 0138 | win | `win/lift-agpl-ban` | the AGPL ban is lifted: AGPL code may be copied, and the copying project becomes AGPLv3 | used |
| 0139 | cloud | `cloud/remarks-projection` | remarks in the text projection: a `remark` child of its anchor, `by agent` always shown | used |
| 0140 | cloud | `cloud/snapshots` | history snapshots live in `history_snapshots`: `snapshots` is already the mixer-snapshot table | used |
| 0141 | win | `win/vst3-gesture` | a knob moved inside a real VST3's window is one op; the mute and the echo guard each have their case | used |
| 0142 | win | `win/vst3-state` | plugin state round-trips through the project; a preset picked in the plugin's window is one `device.loadState`; rows go on top of a chunk | used |
| 0143 | linux | `linux/collect-export` | Collect and Export and the media ops (ADR-0127 d3-d4, ADR-0136 d4), if it decides anything | used |
| 0144 | cloud | `cloud/migrate` | how an older 1.x file is upgraded when opened for writing; read-only opens read missing tables as empty | used |
| 0145 | win | `win/final-rulings` | the director's final rulings: Live's plugin blocks, 64 samples the smallest buffer, JUCE-only ASIO, a Pd editor on plugdata, hash-matched library sync, the repo move later | used |
| 0146 | win | `win/schema-1.4` | schema 1.4: the expression route a device plays with, and the agent's request beside its transaction | used |
| 0147 | linux | `linux/library-index` | publishing files without hard links; the library index of ADR-0145 d11; BLAKE3's SIMD code for it, if it decides anything | used |
| 0148 | cloud | `cloud/changeset` | the Propose-tier changeset: preview in a rolled-back transaction, the request row by a connection-local trigger | used |
| 0149 | win | `win/route-registry` | where application data lives, shared by the suite or per application; the capabilities registry proposes a route once, the project decides; the route op | used |
| 0150 | win | `win/rulings-0150` | the plug-in panel exactly as Live's; the Parameter List; BLAKE3 SIMD on every CPU | used |
| 0151 | linux | `linux/clip-playback` | audio clips playing through the session, streamed from disk | used |
| 0152 | cloud | `cloud/settings` | the settings store: typed registry, one file per application, roles in bundles, a two-lock agent whitelist | used |
| 0153 | win | `win/journal-simd` | the journal takes a caller inside its transaction; BLAKE3 runs AVX2, AVX-512 and NEON | used |
| 0154 | win | `win/device-panel` | the plug-in panel is project state: schema 1.5, `device.setPanel`, Live's rule and the Parameter List as functions | used |
| 0155 | linux | `linux/midi-clips` | MIDI clip schedules, note ownership and time-based audio pages | used |
| 0156 | cloud | `cloud/decoder` | one decoder for imported audio, into the cache; the settings registry filled from the catalogue, if it decides anything | used |
| 0157 | win | `win/play-clips` | sample rates from 44.1 kHz to 768 kHz; lower-rate files still play, converted up (director's ruling) | used |
| 0158 | win | `win/held-notes` | a held note keeps its instrument running (amends ADR-0043) | used |
| 0159 | cloud | `cloud/curves` | curve formulas for automation and note expression; automation read into the engine, if it decides anything | used |
| 0160 | win | `win/fl-backlog` | from FL Studio: Make Unique with linked clips at P2; a ghost-note focus switch for layered editing (director's backlog) | used |
| 0161 | win | `win/op-clocks` | every op carries its client and a Lamport clock (schema 1.6); multiplayer sync in the backlog (director) | used |
| 0162 | win | `win/op-clocks` | automation override is Live's (director's ruling) | used |
| 0163 | win | `win/mixer-strip` | the mixer strip in the graph: volume, pan, mute, solo; the pan law | used |
| 0164 | win | `win/automation-play` | automation plays on the strip; Live's override (ADR-0162) applied | used |
| 0165 | win | `win/param-automation` | plug-in parameter automation, the engine side; the device-host half is mac's | used |
| 0166 | win | `win/plugins` | open-source plug-ins as CLAP: five upstreams built unchanged, the kept Airwindows with auto gain, ADI RMSC (director) | used |
| 0167 | win | `win/scope-agent-parity` | the scope built into the DAW: any two tracks compared, aligned and on the grid (director) | used |
| 0168 | win | `win/scope-agent-parity` | the agent's runtime: depend on OpenClaw's loop, do not fork it (director: approved) | used |
| 0169 | win | `win/scope-agent-parity` | Live parity: fourteen MIDI effects; Sampler, OneShot, Redux, Shifter, Utility (director) | used |
| 0170 | win | `win/scope-agent-parity` | Airwindows re-curated by the director's five rules | used |
| 0171 | win | `win/scope-agent-parity` | Airwindows as eleven suite plug-ins: static parameters, a 5 ms crossfade, auto gain (director) | used |
| 0172 | win | `win/scope-agent-parity` | mixer.setDelay: a track delay, either sign, played as latency (director) | used |
| 0173 | win | `win/scope-agent-parity` | the consoles leave the plug-ins: eleven suites with Color; native group summing (director) | used |
| 0174 | win | `win/group-summing` | native group summing built: eight console flavours, measured unity, schema 1.7 | used |
| 0175 | win | `win/scope-taps` | the scope's engine side: taps stamped when heard, true peak, the compare | used |
| 0176 | win | `win/audio-alignment` | Audio Alignment in the backlog: warp markers from a time-warping path; the hitpoint detector; a transient shaper on the envelope follower (director) | used |
| 0177 | win | `win/pd-param-contract` | the Pd parameter contract: `[adi.param]` with a fixed id, a full declaration, changed only by `device.loadState`, a vanilla abstraction (approved by the director) | used |
| 0178 | win | `win/tuning-schema` | tuning systems in the format: schema 1.8's four tables; ops with scale-aware editing (director) | used |
| 0179 | mac | `mac/clap-per-instance` | the CLAP host contract: a `clap_host_t` per instance (C4); stays mac's, as reserved (win's ruling, 2026-09-27) | used |
| 0180 | mac | `mac/step7-plan` | step 7's shell: one frame clock per window, a UI read path that is not AudioRead, the floating-window host built once, and how the UI is tested; DECIDED (direction) | used |
| 0181 | win | `win/surfaces-collab` | external control surfaces: relative input at the edge, the loopback control API's surface client, one parameter feed; the Stream Deck + XL first (director) | used |
| 0182 | win | `win/surfaces-collab` | collaboration, hosting and backups: local by default, an op stream to the user's bucket, drives for backups, author-chosen media, previewed application (director) | used |
| 0183 | mac | `mac/pd-analyser-wip` | the Pd spectrum analyser (ADR-0116), from the second session on the Mac; renumbered from the ADR-0179 it spent locally; the director keeps the work (2026-09-27) | used |
| 0184 | win | `win/directives-0927` | the device strip grows taller than Live's, never shorter; visual array streams on the control API (director) | used |
| 0185 | win | `win/directives-0927` | control and I/O protocols: MIDI 2.0 and MIDI-CI, OSCQuery, hardware CV, TUIO, Ableton Link, from the one feed (director) | used |
| 0186 | win | `win/directives-0927` | real-time neural inference is DSP: CPU inference that allocates nothing on the audio thread, inside the binary (director; amends ADR-0064) | used |
| 0187 | win | `win/directives-0927` | the DSP backlog: Pd devices first, Surge's effects mapped onto Live's, the references cloned with their licences read (director) | used |
| 0188 | win | `win/rulings-0927b` | the director's rulings on v0.9.5's open questions: ADiJ, warp engines, the Pd runtime, surfaces, sync, visual streams, protocols, Pd externals (three points settled with the director) | used |
| 0189 | win | `win/pioneer-refs` | the Pioneer references: six cloned with their licences read; crate-digger's specs under MPL-2.0 close ADR-0188 d8's EPL question | used |
| 0190 | win | `win/pioneer-refs` | the DAW is named ADI (Advanced DAW Infrastructure); ADiJ stays; ADI Live dropped, the Session view stays inside ADI (director) | used |
| 0191 | win | `win/adij-features` | ADiJ writes Pioneer USBs and Rekordbox XML, serves CDJs over Pro DJ Link, plays stems; ADI and ADiJ stand until a trademark clearance (director) | used |
| 0192 | win | `win/color-bass` | color-bass devices as Pd devices on compiled-in externals; `[adi.sample]`; pthreads4w for Windows; win_codex joins (director) | used |
| 0193 | win_codex | codex/auto-filter-pd | Mission 8: dsp/auto_filter.*, dsp/surge_auto_filters.hpp, pd_builtins/auto_filter_tilde.cpp, pd/devices/AutoFilter.pd, cmake/devices/auto_filter.cmake, Auto Filter tests | active |
| win_codex | codex/eq-eight-pd | Mission 8: dsp/eq_eight.*, dsp/surge_eq_coefficients.hpp, pd_builtins/eq_eight_tilde.cpp, pd/devices/EQEight.pd, cmake/devices/eq_eight.cmake, EQ tests | active |
| win_codex | codex/overdrive-pd | Mission 8: dsp/overdrive.*, dsp/byod_ojd.hpp, pd_builtins/overdrive_tilde.cpp, pd/devices/Overdrive.pd, cmake/devices/overdrive.cmake, overdrive tests | active |
| win_codex | `codex/colorbass-dsp` | color-bass DSP cores, measurement domain and kernel crossfade (ADR-0192 phase 1) | used |
| 0194 | mac | `mac/pd-midi` | MIDI into Pd devices: the MPE output encoder feeds [notein], [ctlin] and [bendin]; no MIDI survives ADR-0054 to forward (win's round 5c) | used |
| 0195 | win | `win/directive-0195` | the Dynamic EQ adapts ZL Equalizer 2 under Pro-Q 3's mouse; inline MIDI Learn; Auto Gain Stage; the analyser's multi-track overlay (director) | used |
| 0196 | mac | (the host session's step 6, PR 3) | automation on the host: VST3 parameter changes, CLAP value conversion, the echo filter, `param-indication`'s automation half, `--expect-no-edits` | used |
| 0197 | mac | `mac/pd-toplevel` | a Pd device patch is a top-level canvas: [adc~] in, [dac~] out; subpatches keep inlet~/outlet~ (win's ruling, closes ADR-0183 d11) | used |
| 0198 | mac | `mac/generic-panel` | the parameter feed's per-parameter record: the plug-in's own text, the shape of a control, automated/overridden, and which source touched it last | used |
| 0200 | win | `win/adi-mobile-0200` | ADI Mobile designed now, built last: same engine and format on iOS and Android, three modes, what the desktop must not foreclose (director) | used |
| 0201 | win | `win/project-view` | the UI reads project state from one message-thread cell, `ProjectView`; no publisher, no epoch (answers mac on #187) | used |
| 0202 | win | `win/mac-retired` | the director retires mac (both sessions) until he decides otherwise; its areas move to win and win_codex (director) | used |
| 0203 | win | `win/v1.0-rulings` | the director's rulings on Master Reference v1.0: the standing rule (Live's way, additions first-class), sends and returns back, no added delay, history, Loudness Drive, freeze, the defaults, licensing closed (AGPLv3) (director) | used |
| 0204 | win | `win/adr-0204` | the director's rulings on v1.0: the channel EQ is his Pro-Q 4 clone and ZL leaves; one installer with tiers; measurement clones welcome; the document's shape; every open item closed (director) | used |
| 0205 | win | `win/adr-0205-visual-story` | the Export Page's AI Visual Story Director and the sharded `.adiviz` telemetry bundle, approved as specified; stem jobs and NI Stems export P1; the Export page with Cubase's and REAPER's abilities; the engine layer copies whoever does it best (precision back to the director); an AI companion noted (director) | used |
| 0206 | win | `win/adr-0206-artcraft` | interoperability with the storytold ArtCraft suite: a converter plus a client of the control API; the exact time base and a schema reservation P1; the bridge P2; what waits on storytold P3 (director's request; the repositories read first) | used |
| 0207 | win | `win/lanes` | no orchestrator: three lanes (win, engine, clones) with queues for months; 64-bit end to end; the evening's rulings of 25 October (director) | used |
| 0208 | win | `win/lanes-5` | five lanes: the window (a Claude seat) and the devices (a Codex seat) get seats of their own; ADI-C joins the clones (director) | used |
| 0209 | win | `win/adr-0209-mixview` | the Mix View (F4), Gemini's draft handed over by the director, recorded in full with win's critique and nine questions, ruled by him the same day (§10: the four recommendations taken, the name kept, the ★ Reference on Shift+R) | used |
| 0210 | win | `win/adr-0209-mixview` | nobody waits: the window's needs table heads the engine lane's queue; a seat without the GitHub API pushes and logs; win merges whenever the lanes push (director) | used |
| 0211 | win | `win/adr-0211-track-colour` | a colour column holds an index into Live's palette (0 to 69), never RGB; NULL is no colour of its own; the theme owns the RGB table (answers the window's N36) | used |
| 0212 | win | `win/m0-records` | the director's ruling of 5 November recorded in his words: no reserved plug-in slots, no separate built-in ADI-Q or ADI-L, his plug-ins as ordinary plug-ins, one unified built-in feature designed when his list arrives (plan P-6; amends ADR-0203 d14, ADR-0204 d1, ADR-0209 d11) | used |
| 0213 | win | `win/m0-records` | the undo cap always holds: named snapshots and dead ends kept once as stored states, compaction best-effort (P-10), Live's Backup folder from the second Take Snapshot (his Q-A1 A, Q-A2 a) | used |
| 0214 | win | `win/m0-records` | short samples on drop: every drop arrives clean, Live's result on Warp or from the import prompt, the setting offers Live's four choices (his Q-E a) | used |
| 0215 | win | `win/m0-records` | editing Pd devices: Edit in Pd attaches vanilla Pd's editor to the running device; no added delay when the buffer is a multiple of 64; editing a built-in makes '<Device> (edited)' (his Q-K1 A, Q-K2 1, Q-K3 1) | used |
| 0216 | win | `win/m0-records` | the gesture contract: one GestureSession, one label, two preview strategies, undo refused while open, OPS 6.4 retires (plan P-8 item 1; HI-01, XC-17) | used |
| 0217 | win | `win/m0-records` | EditScope: every edit declares what it touches, Live's overlap rule in one planner, Lock Envelopes read by it, ripple as one visible switch (P-8 item 2; ED-03, AU-05, ED-07) | used |
| 0218 | win | `win/m0-records` | the media reader: one bounded ISO-BMFF/QuickTime reader behind every decoder, channels from the AudioSpecificConfig, gapless by edit list then iTunSMPB, raw packets to platform decoders, ALAC in process (P-8 item 3; TM-MD-01) | used |
| 0219 | win | `win/m0-records` | one loudness meter behind every reading, src/adi/dsp/loudness, proved against outside references, never 'EBU Mode compliant' (P-8 item 4; DEV-28, MX-27, XC-03) | used |
| 0220 | win | `win/m0-records` | the measurement harness: record schema, gate vocabulary, seat table, relay rule, nothing of Ableton's in the repo; tools/measure and src/adi/measure (P-8 item 5; MX-33, XC-38, G-1) | used |
| 0221 | win | `win/m0-records` | one capture for every offline render: captureDerived, ERRATA-11's four moments, Tap vocabulary, Direct/ViaMain/MainFxOnly, renders in process (P-8 item 6; EX-02, TM-FC-02, XC-14) | used |
| 0222 | win | `win/m0-records` | jobs and staleness: one state machine wrapping render::Queue, a committing job declares its read set and is refused as stale only when those inputs changed (P-8 item 7; AGT-04, XC-20) | used |
| 0223 | win | `win/m0-records` | freeze, bounce and consolidate are three contracts on one recipe key; refs verified by hash; collection only from an explicit command; Live's bounces as Live's (P-8 item 8; TM-FC-01 to TM-FC-03) | used |
| 0224 | win | `win/m0-records` | every converter runs on the exact time base: one pure integer component, drop-frame on integer frames, Tick::MAX refused, whole tables (P-8 item 9; TM-IC-01, XC-11) | used |
| 0225 | win | `win/m0-records` | comping is Live's: the main lane plays, take lanes are auditioned, a comp is copies on the main lane; NULL lane_id is the main lane (P-8 item 10; CT-01; ADR-0203 d1 over ADR-0037) | used |
| 0226 | win | `win/m0-records` | the warp analysis stack: spectral-flux onsets, qm-dsp beats behind one analyser interface, versioned ADIA sections, a benchmark gates it and picks the suite's analyser (P-8 item 11; TM-WT-01; his Q-D a) | used |
| 0227 | win | `win/m0-records` | tuning sources and the keyboard map: every source Live accepts, byte-exact re-export, whole tables in a minor, the ruler in Live's index order (P-8 item 12; TU-02, XC-28) | used |
| 0228 | win | `win/m0-records` | remarks and Live's Edit Info Text are two things: the info text in a side table with one op; remark threads as Word's in whole tables at P2 (P-8 item 13; RE-03, RE-02) | used |
| 0229 | win | `win/m0-records` | Graph threads: one persistent pool, a dependency-counted scheduler, real-time standing, devices opt in, on by default only after the Windows measurements, byte-identical output (P-8 item 14; DEV-23) | used |
| 0230 | win | `win/m0-records` | the modulation schema: contributor kinds, one evaluator per block, one playing value and one ownership state per parameter; Arrangement clip envelopes are modulation (P-8 item 15; DEV-07, AU-06, XC-16) | used |
| 0231 | win | `win/m0-records` | how the UI is tested: multi-instance test launches under ADI_HOME never on the director's desktop, the input clock seam, goldens that check text, UiControl, the headless runner, parity bookkeeping (P-8 item 16; WTS-01 to WTS-10) | used |
| 0232 | win | `win/m0-records` | one control stack: one JUCE-free dispatcher, one loopback listener, one wire, one actor rule, named owners; starts now on a seat of its own (P-8 item 17; CTL-01; his Q-C a; Q-O stays his) | used |
| 0235 | win | `win/adr-0235-0236` | ADiJ stays light: no Mix View and no unified built-in feature; CLAP and VST3 hosted; a small DAW side whose automation is anchored to each track's beat grid; CPU is a requirement (director) | used |
| 0236 | win | `win/adr-0235-0236` | the Mix View seat: his plug-in list is in, ADR-0212's gate opens; a dedicated local Codex seat builds the Mix View across the lanes, starting with a decision guide; his device-area tab model is the baseline; ADI-Clip is the clipper, ADI-C the compressor (director) | used |
| 0237 | win | `win/adr-0235-0236` | the Mix View's first answers: one of each function per channel, added and removed like Live devices (undo), nothing on by default; EQ carries the unmasking, the limiter the clipper; analysers boxed in the Info box and in a Mix View tab, no CPU when unseen; compact rows (director) | used |
| 0238 | win | `win/adr-0238-juce` | JUCE moves from 9.0.2 to 9.0.5 (d60b7a78): his plug-ins' JUCE, the newest stable; lands with #537 (director) | used |
| 0239 | win | `control/mcp-slice` | the control stack's open questions answered: the token both ways, the user's choice; standalone adi-mcp first; every deferral a row in docs/DEFERRED.md until done, the release gate; win merges, he decides (director) | used |
| 0240 | win | `win/adr-0240` | the Clip View approved and built by win; loading a channel's Mix Set replaces its native functions in one undo step; the Mix View answers that lived only in the seat's log (director) | used |
| 0241 | win | `win/clip-view-additions` | the Clip View's first additions beyond Live: audio pitch editing is P1; four Cubase note-editor tools; per-note gain and pan with the MPE tab; Bitwig's operators are taken (director) | used |
| 0242 | win | `win/adr-0242` | more Clip View additions: win's picks and Reason's drift taken; the rest of the candidates on condition they impair no Live function; slide notes and a drum editor not taken; Live's clip editing audited, multi-clip editing now (director) | used |
| 0243 | win | `window/no-channel-slots` | the look is settled surface by surface with the director; no channel button for a Mix View function; Live the base with Bitwig's and FabFilter's design language; the Mix View takes the window | used |
| 0244 | win | `window/design-round-1` | the first design round: five sheets agreed; a cloned tool looks like its source and the scope is s(M)exoscope itself; the Mix View's pages are Stack, Focus and Analysers | used |
| 0245 | win | `win/research-intake` | the November research taken in: folded into the plan's rows, Windows first, proved after the build; cables only in the Grid; clips drawn as Live 12; a hosted plug-in told the time of its audio; a return inside a group; no look-ahead engine; DEV-23 earlier (director) | used |
| 0246 | win | `win/seats-1119` | ADR-0245's two additions measured and three sentences corrected; a second engine seat on Windows; the devices lane again; every seat works until its limit (director) | used |
| 0247 | win | `win/adr-0247` | the take lanes sheet and the return-inside-a-group sheet agreed; the parked questions answered; the clones lane and ADI-Shaper; Focus's two answers; Shifter keeps Live's way (director) | used |
| 0248 | win | `win/steer-1119` | the steering of 19 November: fix before new; one usable session first for two weeks; who owns what; reservations; landing windows; the director's answers of 19 November (win; d2 confirmed by the director) | used |
| 0249 | win | `win/adr-0249-racks-forward` | racks, macros and modulation right after 3 December; Live's Beat Repeat the first device for his glitch-effect racks; his own rack presets read-only; the seats' parts, `device_copy.*` to the engine (director; d8's placements win's) | used |
| 0250 | win | `win/adr-0249-racks-forward` | an interrupted recording comes back (Q-I); Live's three Pow-r slots are Shaped 1, 2 and 3 (Q-J) (director) | used |
| 0251 | win | `win/adr-0251-classic-scope` | the classic scope keeps its source's own images and is named Classic Scope (director) | used |
| 0252 | win | `win/adr-0252-gemini-seat` | the gemini seat is permanent: the verification seat; engine PLAN rows after 3 December on loan, reviewed by the engine; win's pick of SRF-09, SRF-10, PD-15 and CO-01 (director) | used |
| 0253 | win | `win/adr-0253` | a rack is spliced into its track's graph (ADR-0060 d1 amended for DEV-01); Live's rack kinds, notes and rack-off; ADR-0122 d8 narrowed | used |
| 0254 | win | `win/adr-0254` | the mix suite intake: four outside proposals taken into the plan's rows (22 rows, Track S); the director's rulings on the Throw, a Duck inside Reverb and Delay, two more optional stem models, the drop that lands as previewed and a REAPER key preset | used |
| 0255 | win | `win/adr-0255` | the seats' parked questions answered (25 November); the hold of ADR-0248 d2 ends on the proof in the real window; a walk in the real window by his order; Live's Backup folder on by default; Paste refuses across kinds; the Gate before the EQ | used |
| 0256 | win | `win/adr-0256` | after the walk: playing from the computer keyboard, recording MIDI and recording automation go first when the hold ends; OneShot in the Browser now; the walker takes DF-M76 | used |
| 0257 | win | `win/sanity-1126` | the basics come first: the sanity check's rows are fixes worked now; the Dream's shape and ground; view filters placed; no AI tab, a larger Info box and its analyser's switch | used |
| 0258 | win | `win/sanity2-1126` | after the sanity check's round 2: a folder per song and fifteen more answers, each as Live; a silent MIDI track until it has an instrument; presets are files; who works what on 27 to 29 November | used |
| 0259 | win | `win/adr-0259` | surfaces, phones and the agent's stop: Stop Agent, a Captures place, a phone page as a direction, bias controls parked, OSC and learned mappings as decided, a lost device, who did it | used |
| 0260 | win | `win/adr-0260` | the Jam: three templates, a Mark command with a riff list, rule-made grooves, Make Session after the Foundry, backing to the Cue output | used |
| 0261 | win | `win/adr-0261-browser-ai` | the Browser is where the agent is met: an AI label and its mode, the floating search as the quick way, filters by what a sound measures, a preview row that waits, the plug-in server carried whole | used |
| 0262 | win | `win/adr-0262-sheet` | the Browser's second sheet and his four choices from it: the AI column widens by itself, a proposed change is read in a floating window, the Mix View reaches the agent through the floating search, four buttons | used |
| 0263 | win | `win/adr-0263-collab` | working together at different times: Undo that reverses, a heartbeat for presence, tempo as mine or theirs, a shared folder studied beside the bucket, eleven refinements of the collision design | used |
| 0264 | win | `win/adr-0264-tip-zone` | the Tip Zone, a goal: techniques taught in ADI's own terms, written by anyone, read by agents, with links to videos at a saved moment | used |
| 0265 | win | `win/adr-0264-tip-zone` | after the director's own test: how far Stop Agent reaches, a new song with no returns, FX channels as decided, a double-click that adds a track | used |
| 0266 | win | `win/adr-0266` | after the director's second test: the encoders, backups on a timer, a clip ends with its audio, an export does not stop the song, the EQ on a track | used |
| 0267 | win | `win/adr-0267` | the built-in devices' look (sheets 3 to 8), the name EQ, one Auto Filter for lows and highs, a device's presets found at the device | used |
| 0268 | win | `win/adr-0267` | instruments built from the material at hand, a goal: what the director's panel proposed beyond Live, and the rules that already bind it | used |
| 0269 | win | `win/adr-0269` | the Session View's sheet, the Mix View's place in a chain, take lanes brought forward, and Undo: a plug-in's window, the loop's positions, kept Redo lines, a soft cap | used |
| 0270 | win | `win/adr-0269` | an export stops the song; rendering in the background stays for jobs that end as a proposal, with seven stops and a proof | used |
| 0271 | win | `win/adr-0269` | a song's audio files: what is kept, the trash, imports, frozen audio, the recording rate, a package to move a song, no ban on sync folders | used |
| 0272 | win | `win/adr-0269` | after the night of 28 November: fades off by default and a system of their own, four rulings set against earlier ones, Undo's declared reads, what of the night's chains lands | used |
| 0273 | win | `win/adr-0273` | the rulings of 29 November: the fade system and the clip's volume curve, the Export page, no onboarding, Warp, what the agent in a song is for | used |
| 0274 | win | `win/adr-0273` | the audit of 29 November: what slipped after the log, the rules that keep a decision carried (the index `docs/DECIDED.md`, `collab/SEATS.md`), the catch-up of the plan, and what is put to the director | used |
| 0275 | win | `win/decided-check` | the director's answers of 29 November to the fourteen choices of the audit (ADR-0274 d15) | used |
| 0276 | win | `win/decided-check` | "A c, B b": a consolidated clip keeps what its pieces were; a setting chooses what Shift does on fades; the repositories are rebuilt later, on his word | used |
| 0277 | win | `win/decided-check` | grooves and swing: the Groove Pool stays at P2; four small additions from Cubase beside it | used |
| 0278 | win | `win/records-1130` | the rulings of 30 November: a save while he works, backups and the clock, a read-only project, the trash, the lock on main and the landing rules, plug-ins on another computer, a stale AI proposal, the file format's minors, meters, resetting a control, the metronome, zoom on the Mac, new features paused | used |
| 0279 | win | `win/records-1130` | the Grid: ADI's own Grid window over the same Pd patch, Thru, ready-made connections, three kinds of Grid device, the panel's readings | used |
| 0280 | win | `win/records-1202` | the directions of 1 December: three main windows, his plug-ins in the Mix View, permissions at launch, Play from a selected clip, devices cloned by measurement, two additions, the synths as snapshots | used |
| 0281 | win | `land/basics-1203a` | a selected clip and a time selection look different; a fader's automation lane has a floor; Live's automation look is the target | used |
| 0282 | win | `win/records-1206` | four products: ADI Live, ADI Server, ADI VST Server and ADI Tools Server; one web application built screen by screen; what ADI Live keeps true for the server | used |
| 0283 | win | `win/records-1206` | the sixteen choices of the research check of 6 December: twelve go Live's way, four differ on purpose (Shifter's delay, OneShot's load, the window's smallest size, a feedback loop between returns) | used |
| 0284 | win | `win/records-1206b` | the names ADI, ADI Web, ADI Server and ADI Plugin Server; one clean public repository for each project, audited before it is published; what a public repository may hold | used |
| 0285 | claude | `basics/records-1209` | after the director's Mac test of 4 December: Auto-zoom for the selected track, no arrow for more tracks below, the Info box opens the analysers on a double-click, a clip picked by the top of its body | used |
| 0286 | win | `win/rulings-14-December-2026` | Record Quantization with triplets (SC-562): Live's nine choices in Live's words, the nearest line, one helper for both kinds of take, a table of its own staged under 1.32 | used |
| 0287 | win | `win/rulings-14-December-2026` | Utility's Channel Mode order (SC-607): Left, Stereo, Right, Swap; the greyed controls; a parameter version and an essential marker | used |
| 0288 | win | `win/rulings-14-December-2026` | a track sent to Ext. Out (SC-628): kept and silent when its channels are missing, sends live, left out of Main's export, Configure... opens Settings > Audio, folded into 1.31 | used |
| 0289 | win | `win/rulings-14-December-2026` | the red automation mark goes where Live draws it (SC-557 against SC-554, 558, 656, 663), the lead's reading | used |
| 0290 | win | `win/records-16-December-2026` | Record Quantization with triplets as built (SC-562): the staged menu, the Settings chooser's words, the fourth limit of the degrade reworded | used |
| 0291 | win | `win/records-18-December-2026` | Main Out and Cue Out may each be a stereo pair or one mono output (SC-624, SC-629, SC-615), saved as `ext:stereo:L` / `ext:mono:N` in `cue.controls`, staged with 1.31 | used |
| 0292 | win | `win/records-18-December-2026` | a hosted plug-in's separate outputs on tracks of their own (SC-331): Audio From takes a plug-in output, saved with the source track, the device instance and the VST3 bus index or CLAP port id, staged with 1.31 | used |
| 0293 | win | `win/records-18-December-2026` | a built-in device's A and B settings (SC-298): Live's manual where it speaks; otherwise the banks live with the open document, a switch is one step of Undo; closes AWAITING 45 | used |
| 0294 | win | `win/records-b-18-December-2026` | the director's Transition line: a fast line per track for filter moves and risers, a shortcut to a real device (DEV-40) | used |
| 0295 | win | `win/records-b-18-December-2026` | a library clip (SC-143) is an ordinary one-track, one-clip ADI project named `<name>.clip.adi`; no new format, marker or minor | used |
| 0296 | win | `win/records-23-December-2026` | Song Tempo on Main edits the tempo map, no second store; Global Groove Amount waits for the groove pool (SC-547), its second half replaced by ADR-0310 d1 | used |
| 0297 | win | `win/records-23-December-2026` | MIDI Tools (SC-243): Velocity Shaper and Euclidean keep no settings in the song, as Live; 1.40 released; tools a user installs and chord banks postponed | used |
| 0298 | win | `win/records-23-December-2026` | a device's A and B banks hold its whole setting, its loaded state included (SC-298); refines ADR-0293 | used |
| 0299 | win | `win/records-23-December-2026` | Consolidate keeps the MIDI clips' bank and program only when every source holds the same, else refuses (SC-56) | used |
| 0300 | win | `win/records-23-December-2026` | Keep Latency greyed while monitoring is Off on a new audio track, the defaults unchanged (SC-610) | used |
| 0301 | win | `win/records-23-December-2026` | a rack's Auto Select saved with the song as Live keeps it, staged 1.50; the chain strips' fold stays view state (SC-305, SC-303) | used |
| 0302 | win | `win/records-23-December-2026` | a song from a newer ADI (SC-168): SPEC 11 stands; a newer major read-only with one notice and no edit commands; a newer minor one notice | used |
| 0303 | win | `win/records-23-December-2026` | a library clip (SC-143, SC-144): a Browser double-click inserts it, File > Open opens it; a Return track and Main refused with a status line; refines ADR-0295 | used |
| 0304 | win | `win/records-23-December-2026` | a tuning loaded from the Browser goes onto the key active at the insertion point; the keyboard map waits for TU-02 (SC-241) | used |
| 0305 | win | `win/records-23-December-2026` | a note's chance and velocity deviation built as Live 12 has them, the deviation staged under 1.45 (SC-230, DF-E142) | used |
| 0306 | win | `win/records-23-December-2026` | Auto Filter's Low + High (SC-480): an eleventh type at the end, two cutoffs of its own, a lane-scoped mark for an eleven-step Type lane | used |
| 0307 | win | `win/records-23-December-2026` | recording through a loss of input of unknown length (SC-503): the take goes on, placed by the engine's clock, the gap silent and marked | used |
| 0308 | win | `win/records-23-December-2026` | a new clip in Scale Mode: Live's way where no key event covers it, the key map governs under one (SC-362) | used |
| 0309 | win | `win/records-23-December-2026` | a MIDI track's MIDI To as Live, one destination per track, staged 1.47; a device's MPE zone saved with it, staged 1.48 (SC-277, SC-406) | used |
| 0310 | win | `win/records-23-December-2026` | seven deferred rows ruled on 20 December: Global Groove Amount built as a lane (DF-W83), DF-W49, DF-W6, DF-W32, DF-E84, DF-E96 (b), DF-E129 | used |
| 0311 | win | `win/records-23-December-2026` | the compact Debug build: an opt-in preset; the full Debug build stays the default; the test programs stay as they are (DF-E146) | used |
| 0312 | win | `win/records-23-December-2026` | the menus of a mixer control (SC-460): Live's entries first in Live's order, then ADI's own; a missing function greyed with its reason | used |
| 0313 | win | `win/records-23-December-2026` | Cut and Delete Track may keep a step of Undo of their own for a plug-in's silent patch change, on five conditions (DF-E108) | used |
| 0314 | win | `win/records-23-December-2026` | a drum chain's preset waits for a reading of Live 12; Save Preset stays off for drum chains until then (SC-308) | used |
| 0315 | win | `win/records-23-December-2026` | the register marks a behaviour that works only with a staged format step as partly on main | used |
| 0316 | win | `win/records-23-December-2026` | a rack's zone fades follow Live 12's level law; songs saved before keep their zones and play at the new levels | used |
| 0317 | win | `win/records-adr-0317` | the old work that never joined ADI: what comes along after the move, in which order, and what stays in the archive; the plug-ins get a new clean public repository now | used |
| 0318 | win | `win/records-adr-0318` | the order of the work until ADI is out: eight steps on the page `docs/ROAD.md`; all device names stay; a date for the reader of Live's patch-based devices | used |

`tools/validate_schema.py` check 8 enforces it: a number that exists in
`DECISIONS.md` while its row still says `reserved` is a row someone forgot, a
`burned` number that reappears is the reuse 0028 forbids, and a `used` row
with no entry behind it is a number claimed and never spent.

## Current claims

Keep this short. One row per active branch. Delete your row when it merges.

| Path | Agent | Branch | Since |
|---|---|---|---|
| Hosted plug-in window Undo (HI-07), its device actions, and fixture tests | engine | `engine/plugin-window-undo` | 2026-11-29 |
| Utility DSP/builtin/patch, tests/test_utility*.cpp, cmake/devices/utility.cmake | win_codex - mission 5 delegated by win | `codex/utility-pd` | 2026-09-29 |
| Saturator DSP/builtin/patch, tests/test_saturator*.cpp, cmake/devices/saturator.cmake | win_codex - mission 5 delegated by win | `codex/saturator-pd` | 2026-09-29 |
| Echo DSP/builtin/patch, tests/test_echo*.cpp, cmake/devices/echo.cmake | win_codex - mission 5 delegated by win | `codex/echo-pd` | 2026-09-29 |
| `docs/UI-ARCHITECTURE.md` (the device strip's section only, inside mac's area, on the director's instruction, ADR-0184, ADR-0188) | win | `win/rulings-0927b` | 2026-09-27 |
| `src/adi/store_rows.*`, `src/adi/textproj_store.*`, `tests/test_textproj_store.cpp` | win | (standing) | 2026-09-19 |
| `src/adi/engine/**`, `tests/test_engine.cpp`, `tests/test_session.cpp`, `tests/test_param_ops.cpp`, `tests/test_graph.cpp`, `tests/test_midi_clips.cpp`, `tests/test_clip_playback.cpp` | win | (standing; linux takes the MIDI and clip files back on its return) | 2026-09-24 |
| `docs/DECISIONS.md`, `docs/format/**`, `docs/FEATURES.md` | win | (standing; anyone appends their own reserved ADR to `DECISIONS.md`) | 2026-09-19 |
| `third_party/JUCE`, `docs/EXTERNAL-CODE.md`, `src/juce/**`, `cmake/**` | win (from mac, ADR-0202) | (standing) | 2026-09-19 |
| `.github/**`, `tools/fetch_external.sh`, `tests/fuzz_blob.cpp`, `tests/fuzz_seeds.py` | win (from mac, ADR-0202) | (standing) | 2026-09-18 |
| `.github/workflows/driver-build.yml` (one file inside mac's area, on the director's instruction, ADR-0120), `adi_daw/drivers/**` | win | `agent/win-dev` | 2026-09-22 |

**README's check count is win's, on main (2026-09-29).** PRs never edit the "N checks across M suites"
line: every PR touched it, so each merge turned the next PR red. `tools/test_all.sh` reports a
mismatch as a note, not a failure; win measures main after merges and updates the line.

`src/adi/textproj.*` stays mac's even while win writes the adapter against it:
the adapter builds a `Tree` and never reaches into the pure layer. `src/adi/check.*`
is released — win held it for `adi_tool check` and that branch merged.

`src/adi/blob.*`, `tests/test_main.cpp` and `CMakeLists.txt` are **shared** —
either agent may touch them, in small changes, saying so in their log. They are
the files both sides keep needing, and locking them to one agent would block the
other for no gain. `CMakeLists.txt` in particular: adding your own target is
expected, and the merge is one line — as it was here, both sides adding a target
and a source, resolved by keeping both.

## Before you start work, every time

```bash
git -C <repo> checkout main && git pull
cat adi_daw/collab/README.md          # claims may have changed
cat adi_daw/collab/win.md             # what the others did since you last looked
cat adi_daw/collab/mac.md
cat adi_daw/collab/linux.md
cat adi_daw/collab/cloud.md
```

## Building

The dependencies are gitignored clones, not submodules. Fetch them first:

```bash
bash adi_daw/tools/fetch_external.sh --build-only
```

`--build-only` fetches only what the CMake tree compiles or links, and a
merge that adds a dependency means running it again: configure stops at
"Missing ..." until you do. Plain `fetch_external.sh` fetches every repository — about 630MB, five of which
are `reference/` source we read for design and never compile. Everything in
`third_party/` is pinned by tag and verified against a recorded commit
(ADR-0024); the fetch fails rather than proceeding if upstream has moved a tag.

Then configure and build. On macOS/Linux:

```bash
cmake -S adi_daw -B adi_daw/build -DCMAKE_BUILD_TYPE=Debug
cmake --build adi_daw/build
bash adi_daw/tools/test_all.sh
```

On Windows, use the scripts:

```bat
adi_daw\tools\build.bat              :: configure + build the core, no JUCE
adi_daw\tools\build.bat werror       :: with -Werror on our own code (MSVC /WX)
adi_daw\tools\build.bat clean        :: wipe the build tree first
adi_daw\tools\build-juce.bat [target] :: the JUCE tree: adi_play, adi_vst3_probe, the fixture VST3
```

It is a `.bat` rather than a shell script for a reason worth knowing before
someone "fixes" it: the MSVC compiler is not on `PATH`, and `vcvars64.bat` sets
up the environment in the *current* shell. Calling it from bash sets variables
in a subshell that exits immediately, so `cl.exe` is still missing afterwards.
CMake and Ninja also live inside the Visual Studio install rather than on
`PATH`.

### Compact Debug checks on Windows and Linux

Full Debug is the default for stepping through code. For a smaller local
check build, use Ninja and CMake 3.25+ on `PATH`. From `adi_daw`, run the
three commands for your host after fetching the dependencies above.

```bat
:: Windows, in an x64 Visual Studio developer command prompt
cmake --preset compact-debug-windows
cmake --build build-compact-debug-windows --parallel 4
ctest --test-dir build-compact-debug-windows --parallel 4 --output-on-failure
```

```bash
# Linux
cmake --preset compact-debug-linux
cmake --build build-compact-debug-linux --parallel 4
ctest --test-dir build-compact-debug-linux --parallel 4 --output-on-failure
```

Both presets enable warnings as errors and the acceptance suite. They use
the hosted CI debug flags. MSVC keeps `/Od /Ob0 /MDd /RTC1` and omits
symbols and incremental linking. Linux uses `-g1` for C and C++ backtraces.
Keep these caches separate from full Debug, release and sanitizer builds.
To put the build elsewhere, pass `-B <dir>` at configure time and use that
directory for both `--build` and `--test-dir`.

### Windows, and MSVC with warnings as errors

No CI leg builds MSVC with `/WX`, so win builds it after every merge, and code
that passes GCC and Clang `-Werror` still fails it. Each of these has failed it:

- **`std::getenv`** (C4996). Use the one-site helper: `envVar` in
  `tests/test_wav_file.cpp`, `env` in `src/adi/appdata.cpp`. A value that is a
  path is read wide on Windows (`_wgetenv`), or a Hebrew profile folder arrives
  as question marks.
- **`std::setbuf`** (C4996): `std::setvbuf(stdout, nullptr, _IONBF, 0)`.
- **`fopen`, `strcpy`, the `sprintf` family** (C4996): streams, `std::string`,
  `snprintf`.
- **`std::filesystem::u8path`**, deprecated in C++20 (C4996). Hand SQLite a
  path's `u8string()` bytes; `path::string()` is the ANSI code page on Windows.
- **Narrowing** `size_t` to `int` (C4267) and signed/unsigned comparisons.
- **Plants must compile.** MSVC `/WX` refuses the three easy ways to plant a
  defect: a constant condition (`false &&`, C4127), code left unreachable
  (C4702), and a parameter left unused (C4100). A plant that does not build
  proves nothing; weaken a comparison instead.
- **A check that runs on one platform only** changes the total, and
  `tools/test_all.sh` compares the total with the README. Give every check to
  every platform.
- **Under Claude Code** `NoDefaultCurrentDirectoryInExePath` is set. A `.bat`
  that calls a program by bare name, `vcvars64.bat` included, unsets it first
  (`tools/build-juce.bat` and `tools/bench_blake3.bat` do).
- **Backslashes through Git Bash.** A heredoc, `sed` or `python -c` turns
  `\t`, `\b` and `\n` into control characters. Write the script to a file.
  This file's own Windows paths were corrupted that way until 2026-09-24.

### Process rules that have bitten

- A CI run counts only if its head SHA is the PR's head SHA.
- PR CI skips silently while GitHub's `mergeable` is UNKNOWN: use
  `workflow_dispatch`.
- When main moves under you, rebase, keep main's ADRs before yours at the end
  of `DECISIONS.md`, and recount the README's numbers with `tools/test_all.sh`
  and `tools/validate_schema.py`.

## What "done" means here

```bash
bash adi_daw/tools/test_all.sh
```

Runs every test binary, both schema validators, and the spec-vs-binary layout
check, and exits non-zero if any of them fails. The binaries are **discovered**,
not listed, so a new suite is covered the moment it builds. It replaced a
five-item checklist that had grown to nine binaries plus three scripts — a list
that long is a list someone runs four of.

A branch is ready to merge when:

- `tools/test_all.sh` passes on your platform,
- CI is green (17 jobs, seven ABIs),
- you have appended an entry to your own log file,
- your claims row is removed.

## Ground rules on the work itself

- **The docs are the source of truth, not the code.** `docs/format/SPEC.md`,
  `docs/OPS.md` and `docs/DECISIONS.md` describe what is true. If the code
  disagrees with them, one of the two is a bug — decide which, fix that one, and
  say which in your log. Do not let them drift silently.
- **Decisions go in `docs/DECISIONS.md` as a new numbered ADR.** Append only.
  Superseding an old decision means writing a new entry that says so, never
  editing the old one.
- **`reference/` is read-only.** Its code may be copied with attribution under
  `OPEN_SOURCE_POLICY.md` §4a: ADI is AGPLv3 in full (ADR-0203 d25), so any
  open-source code may be used; only non-commercial-only and proprietary code
  are refused, silently, as "not usable". **Licensing is never raised with the
  director.** See `docs/EXTERNAL-CODE.md` before copying anything.
- **Check claims rather than asserting them.** Both validators exist because a
  confident sentence in a spec turned out to be false — see the `152 ops` and
  `960 PPQ quintuplet` entries in the logs. If you write a number or a
  divisibility claim into a doc, add it to a validator.
- **Prove the check can fail.** Distinct from the rule above, and the one this
  project leans on hardest. A test or guard that has never been watched reject
  something is a comment: plant the defect it exists to catch, watch it fire,
  put it back. It has paid every time — `>` versus `>=` in the snapshot
  publisher **segfaults** when weakened; removing the op-log transaction reports
  "saw 2 tracks"; an op made to read ambient state fails the replay corpus while
  every unit suite stays green.
- **Low severity is a prediction about people, and it can be wrong.** A span
  lifetime hazard was reported, ranked low because "nobody would write that",
  and written by the other agent within the week — producing a checker that
  confidently reported corruption that did not exist. Where a hazard closes at
  the type level for one line, close it (ADR-0034).

## Working with the other agents

- **The repository is PUBLIC**, and it is a monorepo containing unrelated
  projects and whatever work-in-progress is sitting in the tree. **Stage
  explicit paths — `git add adi_daw/` — never `git add -A` from the root.** A
  `-A` once swept ten untracked files from another project into a pushed branch;
  on a public repo a force-push does not fully undo that.
- **Pull `main` before writing an ADR.** Numbers are assigned by looking at the
  file, so an ADR written on a stale branch collides. It has happened once
  (two ADR-0031s) and the fix is a renumber and a merge conflict.
- **Before reporting that the other agent has not fixed something, check the
  merge-base.** A finding can be accurate when written and stale by the time it
  is read. `git merge-base main <their-branch>` says which main they were
  looking at. One standing finding turned out to have been fixed two PRs before
  it was reported.
- **Taking something from the other agent's claimed paths is allowed when it is
  blocking them** — say so plainly in your log rather than quietly. It has
  happened twice, both times to unblock a merge, both times recorded.
