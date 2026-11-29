# Corrections for the sessions, from the audit of 29 November 2026

Written by win after the audit the director ordered on 29 November (ADR-0274). Each block is one prompt,
as handed to the director to paste into the session named above it. Each is written for a session that
knows nothing of the audit. A prompt is in force only once he has pasted it; `collab/SEATS.md` says which
were. ADR-0273 and ADR-0274 are on the branch `win/adr-0273` until they land; every other entry named is
in `adi_daw/docs/DECISIONS.md` on main.

Prompts 1 and 2 go to the same session. Prompt 6a holds one choice of the director's, marked before its
block. Prompts 6a and 6b wait for his answer on the chains of new work, prompt 10 for his answer on the
button after an export, and the second point of prompt 8 for his answer on Shift (all asked on
29 November, ADR-0274 d18).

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

## 2. For "Handle basics recording queue": MIDI loop recording already exists; take that branch over

```text
On 29 November you were asked to build MIDI loop recording ("Today ADI refuses it"). It is already
built, on a branch no session owns: basics/midi-chain, log basics/midi-log. Please take that chain over
instead of building it again.

What is there (see basics/midi-log, rows marked "PR requested"):
- SC-27, MIDI part, at 705287f6: Arrangement Record with the Loop on no longer refuses an armed MIDI
  track; passes run on one clock; with Arrangement Overdub on every pass folds in and adds notes, erasing
  none; with Overdub off each pass goes to its own take lane.
- SC-27, expression, at a5454760: with Overdub off, a loop take keeps per-note expression (MPE) in each
  take lane and on the main lane.
- Also on the same chain: SC-236 (Legato to the selection end), SC-237 (Fold to Notes kept), SC-232
  (Chase MIDI Notes switch), SC-233 (Cut, Copy, Delete, Duplicate on a time selection).

The ruling is ADR-0272 d4: MIDI is recorded in a loop as Live does, each pass adding its notes.

What to do:
1. Merge current origin/main into basics/midi-chain and resolve conflicts with your take-lanes work
   (basics/takes-chain), so that audio and MIDI loop recording share one take-lane model.
2. Run the recording, document and take-lane suites, and check SC-27's MIDI part against Live 12's
   manual (loop recording, Overdub on and off). Fix what fails, one commit per fix.
3. From now on you own basics/midi-chain and write basics/midi-log; say so at the top of that log, and
   in your own log say that the MIDI loop job of 29 November is done on that chain, not rebuilt.
4. Say "PR requested" with the new head when it passes.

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
2. If you are the session that continues held/session-window-chain, strike question A from
   held/session-window-log in a new commit, with that citation, and add F3, Tab, the detached window and
   the MixConsole view to the log's list of what the picture must settle. If you are not, leave that log
   alone and say in your own log, under "For win", that its question A should be struck.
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

## 7. For "Complete ADI basics queue": the job of 29 November again, with a chain and a log

```text
On 29 November you were given "How ADI starts" and two flaky tests. That prompt named no chain and no
log, and nothing of the job shows anywhere yet. Please work it on:
- chain basics/start-chain, from origin/main;
- log basics/start-log (file collab/basics/start.md), newest entry first, "PR requested" per item.
If you already started it elsewhere, say where in the first line of that log and carry on there.

The rulings (ADR-0273 d11, d12; on branch win/adr-0273 until it lands):
1. No onboarding of any kind: no welcome screen, tour, first-session tips or tutorial text. Learning
   material is for whoever looks for it. This answers register row SC-163 ("something on first launch
   shows where to begin"): write in your log that SC-163 is closed by ADR-0273 d11 and builds nothing.
2. ADI opens a new song from the user's default template; out of the box that is Live's layout.
3. A fresh MIDI track is silent until it has an instrument (as ADR-0258 d17; already built, keep it).
4. A first launch never waits on setup: an output is chosen at the device's own rate with a safe buffer,
   the plug-in scan runs behind, the microphone is asked for at the first recording, and a failure is
   said in plain words with one thing to do.
Each with a headless test first.

The two flaky tests: SC-313's window test, and adi_agent_log_tests' three checks of competing child
writers, which fail under whole-machine load and pass alone. Make each deterministic (a fair lock or an
explicit wait, not a longer timeout), and prove it by running the suite many times under load.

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
2. Shift is not confirmed (ADR-0273 d21). He answered that Shift always means graded by the clips' place
   in time, then asked "what we decided in the end?" and gave no letter after the explanation. Build the
   plain drag (the same fade on every selected clip), the right-click ready fades and Set Fades first.
   Build graded Shift behind one function so it can be changed in one place, and do not land it before
   win says the director confirmed it.
3. Some rules in your prompt were the lead's readings of his panel, not his letters (ADR-0273 d20): the
   count of clips shown while dragging with Escape to cancel, the message where no audio lies beyond an
   edge, and the badge on a clip with an edited curve. Build them, but keep each separable, and mark them
   "reading, his to strike" in your log.

Write in your log that you read these, then carry on.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 9. For the Ableton session (the Claude session with Live 12 open): three readings nobody holds

```text
Three readings in Live 12 were asked for by seats and handed back; nobody holds them. Please take all
three, in this order, and write the results in basics/live-readings-log as a new dated section, in the
record format of ADR-0220. Never drive ADI on the director's desktop; only Live.

1. R47: are Mute, Solo and Arm Undo steps in Live 12 (ADR-0269 d13)? The tracks seat wrote the exact
   steps in basics/tracks-log; follow them. Arm is already ruled (never an Undo step, ADR-0272 d6), so
   the reading settles Mute and Solo.
2. Live's right-click menus, thirty places (SC-478). The prompt is
   collab/prompts/2026-11-28-live-readings-menus.md on main.
3. The Warp comparison's Live side (ADR-0273 d14): the stretcher seat prepared ADI's renders and needs
   the same files rendered by Live 12, mode by mode, Re-Pitch first. Its log (seats/stretcher-log, "Still
   unbuilt", first line) and the benchmark it names say which files and settings.

Say in the log which of the three are done, and hand each result to the seat named (tracks log for R47,
the register row SC-478, the stretcher seat for the renders). One push per finished reading.
```

## 10. For the Claude window seat (the Export page): "Show in folder" is not confirmed

```text
One note on the Export page you are building (basics/export-page-chain). "One Show in folder, in the
Status Bar's line" is the lead's reading of the director's words, not confirmed (ADR-0273 d21). His
words were: "if there is shown in browser i think we then don't need the shown in folder no need twice
the same". He may have meant showing the exported file in ADI's own Browser. He was asked and has not
answered that point.

Keep the one button in the Status Bar as you built it, but put its action behind one function so that it
can become "Show in Browser" without touching the page. Write in your log, under "For the director", the
one question: "After an export, should the button show the file in the system's folder, or in ADI's
Browser?". Everything else in sheet 1 and sheet 2 stands (ADR-0273 d10).

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

## 11. For the session that holds the review of Undo (basics/review-undo-chain): question F1 is ruled

```text
Your log (basics/review-undo-log, "For the director", item 1) asks him "F1 keep" or "F1 loop is an Undo
step", and recommends keeping the loop brace outside Undo. Do not put this to him: it was ruled on 28
November, the other way. ADR-0269 d9: the loop's and the punch's positions, and the locators, are
undoable; switching the loop or the punch on and off stays outside Undo, like Play. ADR-0269 d10
answers the fault you found (a time edit read the loop, the switch changed it with no step, Undo refused
for good): no undoable operation may read a value outside the journal, and every operation declares
what it reads (ADR-0272 d5). The loop positions are being made undoable on basics/tracks-chain; the
declared reads are another session's job, starting from the failing tests on your chain.

What to do: strike item 1 under "For the director" in a new commit, with that citation; if your chain
holds code that keeps the brace outside Undo, mark it in the log as to be replaced by the tracks chain's
work, and do not land it on its own. Item 2 (Arm and Solo, SC-280): Arm is ruled by ADR-0272 d6 (never
an Undo step; Freeze un-arms inside its own step); Solo and Mute wait for a reading in Live 12. Say so
under item 2.

Must also build with MSVC, warnings as errors: no local that hides another local or a parameter; no variable named small, near, far, min or max. One push per finished item.
```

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
