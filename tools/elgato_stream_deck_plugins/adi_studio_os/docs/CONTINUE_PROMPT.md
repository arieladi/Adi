# Continue Studio OS — paste this into a new session

We are continuing **Studio OS**, my Elgato **Stream Deck + XL** master plugin.

**Repo:** `~/Documents/GitHub/Adi/tools/elgato_stream_deck_plugins/adi_studio_os`

Read first, in this order:

1. `docs/CONTINUE.md` — the full handoff: global rules, my protocols, the deploy
   sequence, and a field-notes section of traps that each cost real debugging time.
   Current as of **Batch 37**.
2. `docs/DECISIONS.md` — append-only ruling log and the source of truth, ~4,320 lines.
   **Batches 32–37 at the bottom are the most recent and supersede a lot above them.**
   The **TODO list is always the last section** — it is restated at the bottom on each
   batch rather than edited in place, so the newest one wins.
   It is append-only: correct a stale entry with a NEW entry that cites the old one by
   line number (`DECISIONS.md:2931`), never by editing it. Ten V-numbers are duplicated,
   so "see V55" is ambiguous four ways — always cite the line.
3. `docs/EQ8_MAPPING.md` — the EQ8 dial and touch map. **FROZEN.**

**Never `git push`.** Commit locally only, in the same turn as the work. Trailer:
`Co-Authored-By: Claude Opus 5 <noreply@anthropic.com>`
The AdiVST remote script lives in a **sibling** plugin folder — commit it separately.

## State

**1237 tests green across seven suites** — six JS
(`node scripts/test_{core,service,console,modules,viz,ableton}.mjs`) plus
`python3 scripts/test_bridge.py`.

**Batch 37 (V65) is DEPLOYED and running on the hardware**, on top of Batch 36's
`service v2.5.0` — `surface COMPLETE — 36/36 keys, 6/6 dials`. V65 is frontend-only:
no remote-script change, so it adds NO new Live restart of its own.

**⚠️ TWO WAYS THE SERVICE FAILS, AND ONE OF THEM IS SILENT (V66/V67).**

**Check BOTH before believing any report of "the surface is broken" — twice now that
has looked like a layout regression and been neither.**

1. **Service DOWN** → the whole OS surface greys out and the traffic lights VANISH
   (availability is probe-gated). `pgrep -f studioos.service`.
2. **Service UP but UNPERMITTED** → *everything looks perfectly healthy* — tiles lit,
   dials painted, `service online`, `surface COMPLETE` — and **not one OS key does
   anything.** macOS attributes Accessibility to the RESPONSIBLE PROCESS: a
   terminal-launched service inherits the terminal's grant, a **launchd**-launched one
   is its own responsible process and starts with none. Check:
   `grep "not allowed to send keystrokes" ~/Library/Logs/StudioOS/service.log`
   Fix: grant Accessibility to the binary the agent runs (System Settings > Privacy &
   Security > Accessibility). **This is the worse failure of the two** — it is
   indistinguishable from a working board.

`./scripts/install-service-agent.sh` now PROBES for #2 by asking the service to send a
real keystroke, and prints the exact binary to grant if it cannot. It never just says
"registered".

**RESIDUAL RISK, unruled:** the grant is pinned to
`…/com.elgato.StreamDeck/NodeJS/20.20.0/node`. An Elgato update that ships a new Node
silently re-breaks #2. The fix is an ad-hoc signed `StudioOSService.app` so
Accessibility lists a stable named entry — **Adi's call, not started.**

**⚠️ THE SERVICE IS SUPERVISED — never hand-start it (V66).**
`~/Library/LaunchAgents/com.adiariel.studioos.service.plist` is registered (`RunAtLoad` +
`KeepAlive`), so it starts at login and restarts if it dies. **Two outages came from it NOT
being supervised** — a reboot, then a `nohup` I started from my own shell that a session
teardown SIGTERM'd. `nohup` does nothing against a process-group SIGTERM: **a restart that
is not supervised is not a fix** — and a third outage came from supervising it without the
Accessibility grant, so **"running" is not "working" either.**

* register / re-register: `./scripts/install-service-agent.sh` (agent ONLY — it does not
  touch the profile, which is why `install-mac.sh` was never an option here)
* check: `./scripts/install-service-agent.sh --status` · undo: `--remove`

`deploy-mac.sh` step 4 is agent-aware and uses `launchctl kickstart -k`. **Never go back to
`pkill` + `nohup` there** — with `KeepAlive` that leaves two copies racing for port 9011.

**A DEAD SERVICE GREYS THE WHOLE OS SURFACE AND HIDES THE TRAFFIC LIGHTS**, because
availability is probe-gated, and nothing on the device says why. If Adi reports "everything
is dark and the red exit button is gone", check `pgrep -f studioos.service` FIRST — twice
now that has looked exactly like a layout regression and been a dead process.

**⚠️ ABLETON MUST STILL BE RESTARTED once.** V64 changed the remote script (handshake
validation, `song` as a property, transport listeners) and Live loads remote scripts
**at launch**. Until Adi restarts Live, those changes are inert. **V65 did not touch the
remote script** — every verb it uses is already deployed — so this is still the V64
restart and not a second one.

The surface, as of now:

* **Carousel:** `0 Numpad → 1 Divisions → 2 NAV OFF → 0` (V59 deleted the Calculator).
  **Never compare a state index to a literal** — ask `States.FULL` / `States.DELAY` /
  `States.isFullScreen()`. Two renumberings have already broken literals.
* **Ableton owns TWO screens** (V61): `ableton.hub` = Level 1, transport (Play/Stop/Loop)
  on row 0 and **four** mode folders (VST · MIDI · Device · _hole_ · Delay) on row 3;
  `ableton.vst` = Level 2, the VST grid unchanged. Strip ownership is `focus`
  (`none|vst|mix|os`) and **nav never touches it** — that is what keeps the VST key lit
  after BACK. Never compare `focus` to a literal outside `ableton.js`.
* **Device mode** (V65, superseding V62): **Mute/Solo/Arm are KEYS on row 2, cols 0–2**,
  and they exist only while Device mode owns the strip. The dials are
  `Scroll Y · Scroll X · Zoom · Apps` (1–4, **mirrored from `Root.osNavDial`**, never
  copied), Pan on 5, Volume on 6. **Tabs cannot fit** — dial 5 is Pan here; that is
  V57's trade, and a test asserts the absence.
* **The OS mode key and `FOCUS.OS` are GONE** (V65, Adi's instruction). `osDial` was
  not purged — it was renamed `osNav` and rehomed onto Device mode's dials 1–4.
  **Col 3 of the mode row is now an empty HOLE** and a test pins it: sliding Delay
  left would be moving a key. **Awaiting Adi's ruling — one line either way.**
* **The Volume readout goes through `fmtDb()`** (V65): Live's `vol_disp` carries the
  remote script's bisection residue (`-0.001`, `-0.501`), so the frontend rounds to
  one decimal — exact, because every reachable value is a multiple of 0.5 dB — and
  passes `"-inf dB"` through untouched.
* **Settings** (V64): `js/core/settings.js` is the **single writer** for global settings.
  Modules read/write namespaced keys; nothing else may call `setGlobalSettings`.

## THE AUDIT IS DONE — six reports are the master list

Do not re-audit. Read the relevant one before touching an area:

| Report | Covers |
|---|---|
| `docs/AUDIT.md` | the first purge menu (partly actioned by V60) |
| `docs/AUDIT_PHASE1.md` | backend, Python, installers, docs |
| `docs/AUDIT_DECISIONS.md` | DECISIONS.md itself — all 6 repairs now applied in Batch 36 |
| `docs/AUDIT_PHASE1B.md` | the Node service (the phantom-client leak — FIXED in V64) |
| `docs/AUDIT_PHASE2.md` | frontend and rendering |
| `docs/AUDIT_PHASE3.md` | Python and the remote script |
| `docs/AUDIT_PHASE4_FEATURES.md` | **the Feature Gap Report — what we forgot.** Read this one before proposing any new work. |

**Everything the audits found that Adi authorised was repaired in Batch 36 (V64).**
What is left is in the TODO section at the very bottom of `DECISIONS.md` — currently
the **Batch 37** one.

## HOW ADI WANTS AGENTS USED — a hard rule

**ONE agent per prompt, maximum. No fan-out.** Multi-agent fan-outs crashed the session
twice (nine of twelve agents died on a session limit). If a job is too big for one agent,
chunk it across prompts and wait for his go-ahead between chunks.

The single-agent pattern that worked best: give it ONE file or ONE area, tell it what is
already known so it goes deeper instead of re-deriving, and insist it **verify by
executing** rather than by grep. The best findings in this whole project came from agents
that built a harness and ran the real code — the never-written ring buffer, the half-open
socket, the wedged Live Set.

## Adi's protocols — these matter more than speed

* **Stop at every conflict and get his ruling before writing code.** State findings and
  conflicts as **plain text, never an interactive menu**, then wait. He replies with one
  unified instruction.
* **Never move keys or widen a module's footprint without his approval.** Adding to a
  genuinely blank cell is fine; rearranging is not.
* **Verify headlessly AND look at a render before deploying.** `SECTIONS=… node
  scripts/preview.mjs out.html`, then screenshot it. Never ask him to check something you
  could check yourself.
* **Chain the next briefing.** When you finish a piece, put the next one's Discovery
  briefing at the bottom of the same success message rather than asking "shall I
  continue?".

## FROZEN — do not write code for these

**EQ8's layout and Pro-Q 3's mapping.** Adi in Batch 36: *"the EQ8 control is terrible and
needs heavy optimization"* and *"My Pro-Q 3 pre-mapped parameter preset stopped working on
my end."* **Leave both layouts exactly as they are until he rules.** Both are on the TODO
list; see the notes there for what the actual first step is (for Pro-Q 3 it is running
V39's diagnostic, not writing code — the 34 roles are already wired, it is *name
resolution* that fails).

## ONE thing he is still owed

**Written instructions for routing Ableton's audio into BlackHole.** V64 added the input
picker and fixed the never-written ring buffer, so the software side is ready — the routing
instructions are not.

**THE ROOT HUB → METERS ROUTE IS NOT OWED. It has always existed** — `root.js:82`, row 0
col 3, `screen: 'viz.hub'`. Three docs claimed otherwise for batches, quoting Adi's *"there
is no button mapped to open the visualizer"*, and V66 corrected it: the tile has been there
since `961bab8` and is visible (greyed, because the service was down) in his own screenshot.
The reason he had never seen a visualizer run is the **ring buffer**, which V64 found had
never been written since the original port — not a missing key.

## Known state to not re-discover

* **Rekordbox has never been MIDI-learned.** *"It is currently just a UI placeholder."*
  The 36-key DJ surface controls nothing yet, by design. Not a defect to chase.
* **`test_service.mjs` flakes under sustained back-to-back full sweeps** — a `midi.ports`
  timeout cascades into six failures. 10/10 clean isolated. Pre-existing, environmental,
  ruled out as a product bug. Re-run on a quiet machine before believing it.
* **`install-windows.ps1` has never been run** and has six known first-run failures.
* **H-Delay and Valhalla are not installed here**, so those keys redden with "not
  installed" — that is V49 working, not a fault.

## The traps that will bite you if you skip the field notes

* **Nothing in the frontend may call `setTimeout`/`setInterval` — use `SOS.Timing`.** Page
  timers in this hidden WebView are clamped (500 ms measured at ~1190 ms; ~once a minute
  with the window closed). A test fails the build if any other file schedules anything.
  This does **not** apply to `service/` — Node timers there are fine.
* **`keystroke "<letter>"` is layout-dependent and this Mac runs a HEBREW layout.** Always
  send a `key code`. A test enforces it.
* **Deploy with `./scripts/deploy-mac.sh`.** It always restarts the service and also syncs
  the remote script into Live. The app binary is `MacOS/Stream Deck`, so the obvious
  `pgrep` patterns never match.
* **`osacompile` proves syntax, not behaviour. Run it.**
* **THREE hand-written field whitelists must agree**: `keySpec()` for keys, `zoneUriFor()`
  for dials, and `scripts/preview.mjs`, which mirrors both and has drifted twice. Check
  `lastZoneFree()` too.
* **NEVER string-match through `hashId()`.** Its join argument is a literal
  backslash-u-0001 escape and editing around it by text has mangled it three times. Edit
  that function **by line**, then verify the join byte-for-byte.
* **Glyphs outside the proven set render as tofu.** Drawn shapes (`js/core/icons.js`) have
  no font behind them and are the way around it.
* **A source-text assertion cannot tell code from a comment.** Two tests in this project
  passed for months by matching prose (`axFullScreenToggle()`, `AXFullScreen`). Assert
  behaviour through a real export instead; if you must match source, strip comments first.
* **Before deleting a dead symbol, read its neighbours.** V60 deleted `Ableton.setUrl` as
  dead — and it *was* dead, which was exactly why the PI's `abletonPort` field could never
  work. A dead symbol is sometimes the missing half of a live feature.
* **`xlink:href` costs the SIZE OF THE IMAGE**, not "40 bytes". Budget raster payloads at
  double.
* **Backgrounds are generated** — `python3 scripts/slice_backgrounds.py` after changing an
  image. Do not hand-edit `js/core/backgrounds.js`.
