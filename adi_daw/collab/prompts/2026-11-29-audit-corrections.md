# Corrections for the sessions, from the audit of 29 November 2026

Written by win after the audit the director ordered on 29 November (ADR-0274). Each block is one prompt,
as handed to the director to paste into the session named above it. Each is written for a session that
knows nothing of the audit. A prompt is in force only once he has pasted it; `collab/SEATS.md` says which
were. ADR-0273 and ADR-0274 are on the branch `win/adr-0273` until they land; every other entry named is
in `adi_daw/docs/DECISIONS.md` on main.

Prompts 1 and 2 go to the same session. The director answered the audit's choices the same evening (ADR-0275, ADR-0276): prompts 6a, 6b, 8 and 10
are written to his answers and wait for nothing. Prompt 6a keeps one choice of his, marked before
its block. Prompt 15 waits for the stack `land/basics-1129d` to be on main.

---

## 1. For "Handle basics recording queue": the take-lanes chain builds two overturned rules

```text
Two rules on your take-lanes chain (basics/takes-chain, log basics/takes-log) were overturned on
29 November. Please correct the chain before it is landed.

1. No automatic fades at a comp's edges. Your CT-05 row says "Explicit edits and the initial loop comp use
   4 ms fades at new edges". The director ruled the opposite, and called it "extremely important":
   nothing fades by itself; a comp's edges have no fade until the user makes one (ADR-0272 d1, which
   amends ADR-0269 d4 and goes back to ADR-0247 d1; ADR-0273 d5). The short fade on every cut is now an
   explicit command, "Smooth Comp Edges", one step of Undo, a real crossfade where the audio allows. That
   command belongs to the fade system, which another session builds on basics/tracks-chain: do not build
   it on your chain. What to do: remove the default 4 ms fades from comp edits and from the initial loop
   comp; keep authored fades at untouched edges as they are; change the tests that check the 4 ms
   lengths so they check that no fade is made; strike the "default short fades at outside edges and
   seams" point from your log's "What the window sheet must settle" list.

2. MIDI loop recording is no longer "today's behaviour". Your CT-03 row says "ADR-0269 d4 keeps today's
   MIDI pass behavior". ADR-0272 d4 amends that: MIDI is recorded in a loop as Live does, each pass adding
   its notes. CT-03 must follow the new rule. The MIDI side is already built on another branch: see the
   next prompt, which hands it to you.

Write in your own log, under the CT-03 and CT-05 rows, what changed and why, citing ADR-0272 d1, d4 and
ADR-0273 d5. Then say "PR requested" again with the new head.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 2. For "Handle basics recording queue": MIDI loop recording was built twice; make it one

```text
Today you built MIDI loop recording on basics/recording-chain (6e9e6c87d, "SC-27 CT-03 Add Arrangement
MIDI loop passes to one clip"). It had been built the night before on a branch no session owns:
basics/midi-chain, log basics/midi-log. Nobody told you. The two must become one before either lands.

What is on basics/midi-chain (rows marked "PR requested" in basics/midi-log):
- SC-27, MIDI part, at 705287f6 and 7b3bec60: Arrangement Record with the Loop on records armed MIDI
  tracks; with Arrangement Overdub ON every pass folds in and adds notes; with Overdub OFF each pass goes
  to its own take lane.
- SC-27, expression, at a5454760: with Overdub off, a loop take keeps per-note expression in each take
  lane and on the main lane.
- Four items that are not loop recording: SC-236 (Legato to the selection end), SC-237 (Fold to Notes
  kept), SC-232 (Chase MIDI Notes switch), SC-233 (Cut, Copy, Delete, Duplicate on a time selection).

The difference between the two: yours adds notes into the clip with either Overdub position; the other
uses take lanes when Overdub is off. The ruling is ADR-0272 d4: "MIDI is recorded in a loop as Live does.
Each pass adds its notes into the clip." What Live 12 does with Overdub off is being read in Live (the
Ableton session). Until that reading comes, yours stands as built.

What to do:
1. Merge basics/midi-chain into basics/recording-chain. Where its SC-27 commits and your CT-03 collide,
   keep yours, and bring over its tests for per-note expression and for held notes where they pass
   against your code. Keep its four other items whole.
2. Put the Overdub-off behaviour behind one named place in the code, so the Live reading can change it
   in one commit.
3. Run the recording, document, take-lane and MIDI editing suites. One commit per fix.
4. From now on you own basics/midi-chain's items: say so at the top of basics/midi-log, and in your own
   log say which of its commits you took and which you left, with the reason.
5. Say "PR requested" with the new head when it passes.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 3. For "Session View" (the session engine seat), and whoever takes the Session View window chain

```text
The log of the held chain for the Session View window (held/session-window-log) asks the director:
"A. F3 beside Tab for the Session View ... Reply 'A yes' or 'A Tab only'". Do not put this to him. It
is ruled, three times:

- ADR-0101 d1: the Session View is summoned with F3.
- ADR-0117 section 1: the Session View docks in the main window as Live's and detaches freely; F3 stays.
- ADR-0203 d6: function keys do functions (a deliberate break from Live); F3 shows the Session View.
- ADR-0273 d23 says it again: the Session View takes the centre of the main window in place of the
  Arrangement, switched as Live switches (Tab, and the switch at the top right, ADR-0269 d2); it
  detaches freely into a window of its own; F3 shows it; and the Cubase-style MixConsole view inside it,
  with its button, stands (ADR-0101 d3). The sheet proposals/session-1 left out F3, the detaching and the
  MixConsole view, and is being redrawn with them.

What to do:
1. In your own log, record that question A is answered by ADR-0101 d1, ADR-0117 section 1, ADR-0203 d6
   and ADR-0273 d23, so that nobody asks it again.
2. Win struck question A in held/session-window-log itself on 29 November (f8043088d); that log was
   written by one of win's own sessions. Leave it alone.
3. Nothing else changes in your storage work (schema minor 1.24, ADR-0272 d8).

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 4. For the pitch seat: Undo and a hosted plug-in's own window has no owner

The pitch seat has been idle since 28 November. If you prefer, paste this to the library seat instead.

```text
A new job for you, ruled on 28 November and held by no session since: Undo and a hosted plug-in's own
window (ADR-0269 d8, the director's "Q a"). It was given to another session whose workspace failed, and
no log carries it.

The rule, from ADR-0269 d8:
- A move of a parameter the host can see is one Undo step (this already works: ADR-0110, ADR-0141).
- Whatever else is done inside the plug-in's own window becomes ONE step when the window closes, with the
  state before it taken when the window opens.
- Opening and closing a window with nothing changed makes no step.
- Saving while a window is open writes the plug-in's present state.
- Ctrl+Z inside the window is the plug-in's own.
- Undo in the project while a window is open first makes that window's step, then undoes.
ADR-0272 d10 depends on it: copying a plug-in after a change in its own window adds a step today though
Copy changes nothing; this job removes that extra step. Read the review of Undo (basics/review-undo-log,
"Suspected, not proved", item 1) and the test hotSwapLiveState in tests/test_ui_document.cpp before you
change anything: a Hot-Swap must still be undone in one step with the plug-in's latest state.

How:
1. Cut a chain from origin/main: engine/plugin-window-undo, with its log on engine/plugin-window-undo-log
   (or in your own log, if you prefer one log).
2. First a failing headless test for each point above, with the fixture VST3 that has a real state
   (tests/fixtures), then the fix. The capture lives around engine/param_ops.cpp (snapshotAll) and
   ProjectDocument's device actions.
3. Ask win, under "For win" in your log, for a register row for ADR-0269 d8 so it cannot drop again.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 5. For "Adi Engine Lane": the declared reads of Undo; first say whether you hold this job

```text
Before anything else, please answer one question in your log (engine/log): did you receive and start the
job "the declared reads of Undo" (ADR-0272 d5, ADR-0269 d10), pasted on 29 November? Answer yes or no,
with the branch and head if yes. Your workspace had failed the evening before, and no log shows the job.

If yes: carry on, and add a "PR requested" line with your head when an item is done.

If no, it is yours now. The rule (ADR-0269 d10, ADR-0272 d5, "built now"): no undoable operation reads a
value outside the journal. Every undoable operation declares the tables it reads and the tables it
changes, and a net in the database refuses a read that was not declared, so a test fails when an
operation reads something it did not state. The lead's sessions read all 141 undoable operations and
found one that reads outside the journal: the time edits reading the loop (the fault the review found
on 28 November: a time edit read the loop, the Loop switch changed it with no step, and Undo refused for
good). Tests that fail on purpose until this is built stay out of the main run (ADR-0272 d5).

Where to start: those failing tests are published on basics/review-undo-chain (from the review of Undo,
log basics/review-undo-log). Cut your chain from origin/main, engine/undo-declared-reads, take the
failing tests from basics/review-undo-chain into it, then build the declarations and the net until they
pass, one item per commit. Note that ADR-0269 d9 makes the loop's and the punch's positions and the
locators undoable (that part is being built on basics/tracks-chain); the loop switch itself stays
outside Undo. Ask win, under "For win" in your log, for a register row for the declared reads.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 6a. For "Follow ADI agent chain": the agent chain comes back to you

A choice for the director before pasting: as written, the Foundry (D1) stays this seat's first job and
the agent chain follows it. If you want the agent chain first, change the sentence marked [ORDER].

```text
On 28 November you were told to stay idle because the lead's own sessions were continuing the agent
work. Those sessions have ended. The chain they published is now yours again:
- chain held/agent-chain, log held/agent-log (both on origin). Read the log first.
- It continues your own control/agent-chain (items 1 to 11, landed in #838) and its AGT-05 handoff.
- Win lands it, behind the basics: no pull request from you; say "Ready for landing" in the log when an
  item is proved.

[ORDER] Keep the Foundry (D1) as your first job; take this chain up when D1's current item is pushed.

Where it stands (from held/agent-log): items 1 to 7 are done and proved (proposal cards and their
freshness, the Undo step named from the request, Stop Agent's reach checked, an agent's work on tracks,
clips, notes, automation and devices through the tools). Items 8 and 9 (the AI label and the cards in
the Browser, and the window feeding them) are written but their window ("ui") check is owed. Then the
log's "Next, in this order": prove items 8 and 9; choosing AI widens the column (ADR-0262 d1); Open list
as the floating window (ADR-0262 d2); then the rest it lists. The look follows the agreed sheet only
(ADR-0262, collab/window/design/proposals/browser-2.png).

Two rulings of 29 November apply (ADR-0273 d16, d17): each accepted proposal is its own step of Undo,
also when one request became several proposals; learning the user's taste is off until switched on.
Merge origin/main into the chain before each push. Write the agent chain's entries in held/agent-log,
the Foundry's in basics/foundry-log.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 6b. For the server seat: the remote plug-in chain comes back to you

```text
On 28 November you were told to stay idle because the lead's own sessions were continuing your work on
plug-ins hosted on another computer (DEV-27). Those sessions have ended. The chain they published is now
yours:
- chain held/server-chain, log held/server-log (both on origin). Read the log first. It continues your
  own seats/server-chain and seats/server-log.
- Win lands it, behind the basics: no pull request from you; say "Ready for landing" in the log when an
  item is proved.

Where it stands (from held/server-log): round 1 is done (the chain made, the admission fixture fixed,
the hosting lease from the consent ledger, no socket on the audio thread). Round 2 added the app's
hosting owner and the pairing store; its full check is still pending. Continue from the log's "The
gate, where it stands" and its next steps, in that order. The gate: a plug-in hosted by a server plays
as a device through ADI's player; a project with such a device, opened without the server, loads the
plug-in locally; never a socket on the audio thread; an offline render waits for the server and fails
by name.

The rulings: ADR-0053 and ADR-0083 (remote plug-ins appear beside local ones, no wrapper plug-in),
ADR-0261 d20 (the integration is carried whole; M7 closes on a remote device), d21 (the grant is in the
consent ledger), d23 (a failed capture never holds a save). Merge origin/main into the chain before
each push. From now on write held/server-log; add one line at the top of seats/server-log pointing to it.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 7. For "Complete ADI basics queue": your three branches of 29 November have no log

```text
On 29 November you were given "How ADI starts" and two flaky tests. You did the work, on three branches,
but the prompt named no chain and no log, so nothing says what each branch does, how it was proved, or
that it is ready. An audit the same day could not find the job at all. The branches:
- basics/first-launch-policy (d21c780da, "Open the default song directly and defer microphone access
  until Record");
- basics/sc-313-deterministic-topmost (6071c9346, "Make SC-313 native window test independent of
  activation");
- control/agent-log-fair-lock (a7779d361, "Queue Windows agent log writers on the native file lock").

Please:
1. Write the log: branch basics/start-log, file adi_daw/collab/basics/start.md, newest entry first. For
   each branch: what changed, which files and whose area they are, how it was proved (which suites, on
   which system, how many runs for the two flaky tests), and "PR requested" with the head when it is
   ready. Add a "For win" part for anything you need reserved, and a "For the director" part only for a
   real choice of his, after you have looked for it in adi_daw/docs/DECIDED.md.
2. Check the first-launch branch against the ruling it builds (ADR-0273 d11, d12, on branch
   win/adr-0273 until it lands): no onboarding of any kind; a new song opens from the user's default
   template, out of the box Live's layout; a fresh MIDI track is silent until it has an instrument; a
   first launch never waits on setup (an output at the device's own rate with a safe buffer, the plug-in
   scan behind, the microphone asked for at the first recording, a failure said in plain words with one
   thing to do). Say in the log which of these the branch does and which are still to build. Register
   row SC-163 ("something on first launch shows where to begin") is closed by ADR-0273 d11 and builds
   nothing: say so.
3. The two flaky tests must be deterministic, not slower: say in the log how many times each suite ran
   under whole-machine load after your change, and the result.
4. Merge origin/main into each branch before you say "PR requested" (never rebase).

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 8. For "Edit Adi": what is and is not confirmed in the fade rulings

```text
Three notes on the fade system and the clip's volume curve you are building on basics/tracks-chain.
The rulings are ADR-0273 d1 to d9 (on branch win/adr-0273 until it lands); read that entry, not the old
fade sheets.

1. The fade sheets on main (collab/window/design/proposals/fades-1, fades-2) still show three rules the
   director overturned: a Ctrl key that moves one clip's fade alone (there is none, d3), a switch between
   "applied while playing" and "written into the audio" (a fade is always applied while playing; writing
   is a separate command that keeps the original, d4), and a setting that changes what Shift does. The
   redrawn sheets come with #850. Follow ADR-0273.
2. Shift is settled (ADR-0276 d2, his answer of 29 November): a plain drag gives every selected clip
   the same fade. What Shift does is a setting. Out of the box it means graded by the clips' place in
   time; the setting can give Shift one of the other relations instead (the same share of each clip,
   to the pointer, to the next clip). All relations stay in the menu whatever the setting says. Ask
   win, under "For win" in your log, for the setting's name before you add it to the registry.
3. Some rules in your prompt were the lead's readings of his panel, not his letters (ADR-0273 d20): the
   count of clips shown while dragging with Escape to cancel, the message where no audio lies beyond an
   edge, and the badge on a clip with an edited curve. Build them, but keep each separable, and mark them
   "reading, his to strike" in your log.

Write in your log that you read these, then carry on.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 9. For the Ableton session (the Claude session with Live 12 open): four readings nobody holds

```text
Four readings in Live 12 are owed and nobody holds them. Please take all
four, in this order, and write the results in basics/live-readings-log as a new dated section, in the
record format of ADR-0220. Never drive ADI on the director's desktop; only Live.

1. R47: are Mute, Solo and Arm Undo steps in Live 12 (ADR-0269 d13)? The tracks seat wrote the exact
   steps in basics/tracks-log; follow them. Arm is already ruled (never an Undo step, ADR-0272 d6), so
   the reading settles Mute and Solo.
2. Live's right-click menus, thirty places (SC-478). The prompt is
   collab/prompts/2026-11-28-live-readings-menus.md on main.
3. The Warp comparison's Live side (ADR-0273 d14): the stretcher seat prepared ADI's renders and needs
   the same files rendered by Live 12, mode by mode, Re-Pitch first. Its log (seats/stretcher-log, "Still
   unbuilt", first line) and the benchmark it names say which files and settings.
4. MIDI loop recording in the Arrangement (ADR-0272 d4). Loop on, one MIDI track armed, record three
   passes, playing different notes in each. Do it twice: with MIDI Arrangement Overdub on, and with it
   off. For each: are all passes' notes in one clip, or is each pass in its own take lane, and what
   plays after Stop? Two sessions built this differently; the result goes to the recording session
   (basics/recording-log).

Say in the log which of the four are done, and hand each result to the seat named (tracks log for R47,
the register row SC-478, the stretcher seat for the renders). One push per finished reading.
```

## 10. For the Claude window seat (the Export page): the button after an export shows the file in ADI's Browser

```text
One change on the Export page you are building (basics/export-page-chain). The director answered on
29 November (ADR-0275 d3, which amends ADR-0273 d10): after an export, the one button shows the file in
ADI's own Browser. There is no "Show in folder" button. His words of 28 November read that way from the
start: "if there is shown in browser i think we then don't need the shown in folder no need twice the
same".

What to do: the button in the Status Bar's line becomes "Show in Browser". It opens ADI's Browser at the
exported file's folder with the file selected (several files: the folder, with the first selected). The
Done state's note on the page says the same. The system's folder is reached from the Browser's own
right-click, as Live's Browser offers it; if ADI's Browser lacks that command, say so in your log under
"For win" and do not build it here. Everything else in sheets 1 and 2 stands.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 11. Done by win, nothing to paste: the review of Undo's question F1

The log `basics/review-undo-log` asked the director whether the loop is an Undo step. It was ruled on
28 November (ADR-0269 d9). That log was written by one of win's own sessions, which has ended, so win
struck the question itself on 29 November (6cb48b022) and noted that Arm is ruled (ADR-0272 d6) and
that Mute and Solo wait for the reading of Live 12.

## 12. For Gemini: one review is missing from your log

```text
Your review of #849 (29 November, the export safety work: an export stops the song and blocks editing,
ADR-0270) reached the lead but is not on gemini/log; the export safety seat found the log ending at the
28 November entry. Please add that review to gemini/log as its own dated entry, with the findings as you
gave them and which of them the export seat has since answered (basics/export-safety-log, 29 November,
items 1 to 3). Then, as a standing step, put every review on the log the same day you give it.
```

## 13. For the Mix View seat: work of yours that exists only on this PC

```text
An audit of 29 November found that about seventy of your local branches (mixview/*, dated 16 to 22
November) hold commits that GitHub does not have. Most are the same work under another name, but a part
matches nothing on GitHub: the presets for one function and for a channel's whole set
(mixview/native-presets-20261116: mix_presets, mix_preset_file, mix_preset_runtime and their tests), the
gate host and the de-esser host (mix_gate_host, mix_deesser_host), the serial Carve in the native EQ,
the device and function picker at the end of a STACK row, and others on the stacks of 18 and 19 November
(native-limiter-card, stack-paired-eq, paired-eq-gesture, native-limiter-broker,
integration-analyzers-dynamics). The survey that gathered your work into held/mixview-chain read only
origin/mixview/*, so it never saw them. One disk failure would lose them.

Please:
1. List your local branches that hold commits no remote has:
   git for-each-ref --format="%(refname:short)" refs/heads/mixview
   and for each one: git rev-list --count <branch> --not --remotes
2. Push every one that has such commits, as it is, with its own name. No pull request, no rebase, no
   force. Push in small groups (about five branches in one push), with a minute between groups, so the
   account sees no burst. A push of a branch starts no CI.
3. If you want one of them to stay local, do not push it, and say which and why in your log.
4. Also look at: git stash list (one stash is yours: "Mix View paired EQ controls 19 November"), and the
   refs under refs/keep/1129/ that win made today for work folders whose commits were on no branch
   (mix-*, limiter-*, focus-*, visu-*, mixview-final-review-1120). For each, say in your log whether it is
   carried by a pushed branch, should be pushed, or can go.
5. Write in your log (mixview/log), under "For win": which of the unpublished work a user could reach
   if it were landed (presets, gate, de-esser), so that the rows DF-M23 and DF-M28 of docs/DEFERRED.md
   can say what exists. Today they say "Nothing a user can reach exists yet" and "cores no user can
   load".

Nothing else changes in your work. Do not clean or remove any work folder until step 4 is written.
```

## 14. For "Integrate ADI basics chains" (the integrator): four finished chains that no longer fit main

```text
Four basics chains are finished, proved and marked "PR requested", but main has moved under them (the
stacks #846 to #850 and the one win is landing now), and each now collides with main. Nobody owns them.
Please bring each one up to main, one chain at a time, in this order:

1. basics/device-chain (SC-484, SC-485; log basics/device-log). Collides in project_document.cpp/.hpp,
   ui_devices.cpp, ui_shell.cpp and test_ui_shell.cpp.
2. basics/browser-chain (SC-138, SC-139, SC-142, SC-145, SC-146, SC-147; log basics/browser-log).
   Collides in ui_shell.cpp/.hpp, test_ui_shell.cpp and the three keymap fixtures.
3. basics/plugins-chain (SC-329; log basics/plugins-log). Collides in ui_main.cpp.
4. basics/test-chain-2 (SC-447, SC-450; log basics/test-log). Collides in project_document.cpp,
   device_bridge.hpp, device_core.cpp/.hpp, ui_main.cpp, ui_shell.hpp, test_audio_recording.cpp and
   test_ui_shell.cpp.

For each: merge origin/main into the chain (never rebase, never force-push); resolve so that both sides'
behaviour and both sides' tests stay; read the chain's own log first, so you know what each item must
still do; run the suites the log names, then the whole headless run. Write what you resolved, file by
file, in basics/integrate-log, and add one line to the chain's own log. Say "PR requested" with the new
head. If a collision cannot be resolved without choosing between two behaviours, do not choose: write
the two in basics/integrate-log under "For win" and go on to the next chain.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished chain.
```

## 15. For the Claude window seat (the Export page): the export-safety follow-ups land first; merge them

```text
Your chain (basics/export-page-chain, sheet 1 at c99f49a94) and the export-safety follow-ups
(basics/export-safety-chain: 2b99a171c "Close the remaining edit and save doors during Export",
e446bcd2a "Name real-time tracks and plug-in restore failures before rendering", e727360df "Settle
Export delivery only after cancellation and rollback checks") both changed the Export page's code, and
they collide in eleven places: export_choices.hpp (1), ui_export.cpp (2), ui_export.hpp (2) and
ui_main.cpp (6). Win lands the safety follow-ups first, in the stack land/basics-1129d, because your
page is the larger rewrite and you know it.

When that stack is on main (win's log says so, and origin/main contains e727360df):
1. Merge origin/main into basics/export-page-chain. Never rebase.
2. Keep your page as sheet 1 draws it. Carry the safety work into it: the admission check that the page
   is given (AdmissionCheck, exportRefusals taking the admission's message, exportAdmissionError in
   ui_main.cpp), the refusal that names a real-time track or a plug-in that cannot be restored before
   the render starts, the doors closed to edits and saves while an export runs, and delivery settled
   only after the cancellation and rollback checks. Read basics/export-safety-log, items 1 to 3, for
   what each must still do, and keep its tests passing beside yours.
3. Run your page's suites and the export-safety suites. Say "PR requested" with the new head.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 16. For a NEW session (name it "Real-window script"): the repeatable test of the real window

The director ruled on 26 November that this starts the day the hold ends, on a seat of its own
(ADR-0257 d11). The hold ended that day. No session was ever opened for it. Open a new one and paste this.

```text
You are a new seat on ADI (repository arieladi/Adi, folder adi_daw). Read adi_daw/collab/README.md first
(the rules for seats), then adi_daw/collab/SEATS.md (who holds what). Your job was ruled on 26 November
and nobody has held it since: the repeatable script of the real window (ADR-0257 d11: "WTS-05, WTS-06
and CTL-09, on a seat of their own"). Nothing of it is on main: there is no src/juce/ui_control.* and no
adi_ui_script.

Why it matters: every fault the director found in his own tests on 27 and 28 November was a thing the
headless tests passed and the real window did not do. A script that drives the window the way a hand
does, and can be run again after every change, is what catches those before he does.

What to build, in this order. Read each row and its card in adi_daw/docs/PLAN.md before you start it;
the cards say what is in, what is out, and the acceptance tests by name.
1. WTS-05, UiControl: one description of the window, in process first. Input goes only through the
   peer's handlers (click, drag, move, scroll, key, text, drop), never by calling mouseDown directly.
   Stable ids, frames and screenshots, replies after the input applied and one frame run.
2. WTS-06, the headless script runner: adi_ui_script runs a script file over the fake peer with no
   display and no audio device, with its own ADI_HOME under its output folder; it writes pictures and a
   transcript and exits 1 on a failed expectation. The window's CI workflow runs it.
3. CTL-09, the app host and the Clients page, so the same description can later be driven from outside
   the process. Read ADR-0239 and the rows DF-C1 to DF-C3 of docs/DEFERRED.md first: consent comes before
   any client outside the process reads a project.

Then, as the first script, the nine steps of the one usable session (ADR-0248 d2), as the two walk
sessions walked them in the real window (ADR-0255 d1, d2; their reports are in adi_daw/collab/walk/).
Each step is an expectation in the script.

Rules that bind you:
- Never drive the app on the director's desktop. Your tests run headless, or on a hidden desktop, with
  their own ADI_HOME.
- Chain seats/uiscript-chain, cut from origin/main. Log on seats/uiscript-log (file
  adi_daw/collab/seats/uiscript.md): newest entry first; what you built, how it was proved, "PR
  requested" per item with its head; a "For win" part for reservations (an op name, a command id, a
  schema minor) and a "For the director" part for a real choice of his, which you first search for in
  adi_daw/docs/DECIDED.md and the entries it names.
- A look is never changed by you: where the script shows the window differs from an agreed sheet, say
  so in the log.
- Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no
  variable named small, near, far, min or max. One push per finished item. No pull request: win lands
  your chain.
```

## 17. For the library seat: a song's audio files, the rulings of 28 November that nobody builds

```text
A new job for you. On 28 November the director ruled how ADI keeps a song's audio files (ADR-0271, with
ADR-0272 d2 and d3). The audit of 29 November found that no session builds any of it, and that main still
does not copy an imported file into the song. You hold the media and library engine, so it is yours.

Read first, in this order: ADR-0271 whole and ADR-0272 d2, d3 in adi_daw/docs/DECISIONS.md; the plan rows
PD-16, PD-17, PD-18, PD-02, TM-FC-03, TM-FC-06 and HI-05 with their cards in adi_daw/docs/PLAN.md; and
adi_daw/docs/review/night-2026-11-28/audio-files-gap-list.md, which sets each rule against the code with
file and line. These are on main once pull request 853 has merged; until then read them on the branch
land/basics-1129d.

Build, one item per commit, each with a failing test first:
1. Imports are copied into the song's folder by default, with an explicit "use in place"; a file used in
   place is named in every check before a song is moved. The setting files.copyImportedMedia keeps
   "never" as a choice; its default changes (PD-17; ADR-0271 d2, ADR-0272 d2).
2. One copy of a file for each song, by its hash; a hash is pending or verified, and only a verified one
   finds a moved file; a match by name and size may be offered and is never applied by itself (PD-18;
   ADR-0271 d3, d11).
3. A file the song no longer refers to goes to a trash folder inside the song, its size shown, and is
   removed only when the user empties it; a purge by age exists as a setting, off by default (PD-16;
   ADR-0271 d1, d8).
4. One rule for Undo and for removing files: a file is kept while the present state, a snapshot, a
   reachable branch of the history or a running job refers to it (HI-05; ADR-0271 d8, d9).
5. Frozen and bounced audio are kept files, never evicted; only what can always be made again may be
   evicted (TM-FC-06; ADR-0271 d4).
The song package that carries what Undo needs (PD-02; ADR-0271 d6, ADR-0272 d3) comes after these.

Chain seats/library-chain as before, or a new chain seats/audio-files-chain if that is cleaner; say which
at the top of seats/library-log. "PR requested" per item with its head. A setting's name, an op name or a
schema minor is asked for under "For win" before you use it. A real choice of the director's goes under
"For the director" only after you have looked for it in adi_daw/docs/DECIDED.md and the entries it names.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 18. For "Fix built-in device panels": the built-in devices' panels from the agreed sheets, and the name EQ

```text
A new job for you. On 28 November the director agreed the look of the built-in devices' panels and said
"agreed, draw the rest of the devices" (ADR-0267 d1 to d4). The sheets are drawn. Nobody builds the
panels from them, and the code still calls the equaliser "EQ Eight" though he renamed it EQ.

Read first: ADR-0267 whole, and ADR-0243 (a look is built only from an agreed sheet) in
adi_daw/docs/DECISIONS.md; the plan row DEV-36 and its card in adi_daw/docs/PLAN.md; the sheets
devices-3 to devices-8 under adi_daw/collab/window/design/proposals (the third sheet is the agreed look;
sheets 2 and 3 reach main with pull request 853, until then they are on the branch land/basics-1129d).
If a sheet you need is not there, say which in your log under "For win" and go on with the others.

Build, one device per commit, each checked against its sheet with a picture of the built panel beside
the sheet in your log:
1. The name: the device is EQ everywhere a user sees it (ADR-0267 d4). Saved songs that say the old name
   still open; say in the log how.
2. The panels, in the sheets' order: EQ and Utility first (sheet 4), then the others of sheets 4 to 8.
   What the look is: a card shows the controls one reaches for, an arrow opens the whole device, the
   main control is large with its value inside, the signal is drawn behind a curve, every card has its
   meter. Every control that exists today stays reachable (ADR-0267 d3). Change no sound.
3. Not yours yet: the floating preset list at the device (ADR-0267 d7), whose sheet is still owed; and
   OneShot's Slice mode and the three opened device views, which are not drawn.

Chain basics/device-panels-chain from origin/main; log basics/device-panels-log (file
adi_daw/collab/basics/device-panels.md), newest entry first, "PR requested" per device with its head.
Your earlier chain basics/device-chain (SC-484, SC-485) no longer fits main; another session brings it
up, so do not build on it.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```
