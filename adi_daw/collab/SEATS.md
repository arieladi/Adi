# Who holds what

**Win keeps this file (ADR-0274 d4).** It says which session holds which job, on which chain, with
which log. Win changes it in the same turn as every prompt the director pastes into a session, and reads
it before handing out a job, so that a job is not given twice and a job nobody took is seen. A seat that
finds its own row wrong says so in its log under "For win".

First built on 29 November 2026 from the audit of that day and the seats' logs as published then. A
session is named as the director names it where his name for it is known; otherwise by its role. "Last
entry" is the newest date written in the session's own log. Where the record does not say which session
writes a log, the row says so: that mapping was recorded nowhere before this file, and it had already
slipped. The prompts named below are in `collab/prompts/2026-11-29-audit-corrections.md`; a prompt is in force only once the
director has pasted it.

Corrected on 30 November 2026, after the deep check of that day, from the branches and the logs on
origin: only what they prove. A chain is called landed when its head is part of main. A note dated
30 Nov in a row says what changed; the rest stands as written on 29 November and was not checked again.

Brought up again on the evening of 30 November, from the branches and logs on origin: a note marked
"30 Nov evening" says what changed, and three rows are new (the navigation session, the plug-in build
session, the Codex walk session). By the director's order of that day new features of ADI pause: what is
cooking is finished and landed, then his eight plug-ins are built (ADR-0278 d14).

States: **working** (a job in hand, log written in the last day or two) · **finished, waiting to land** (work
pushed, "PR requested" or held for the lead's landing) · **idle** (nothing in hand) · **no owner** (a chain
or job nobody continues).

## 0. State on 16 December 2026

Written by win on 16 December from the branches on origin and the seats' logs. Where this section and
the sections below differ, this one is the present state; the sections below stand as written on 29 and
30 November and are history. Since 9 December the order of work is: the director's plug-ins first (they
live in their own repository), then this repository's clean-up, then the Mix View, then the rest.
*[24 December: the order of the work is `docs/ROAD.md` (ADR-0318 d15).]* So the
seats below work the basics of `docs/SANITY-CHECK.md` and nothing new.

| Session | Tool | Present job | Branch | Log | State |
|---|---|---|---|---|---|
| win, the lead | Claude | Keeps the record and lands every reviewed branch: #909, #910 and #912 to #915 went in on 15 and 16 December; #911 waits for a second look | `land/*`, `win/records-*` | `collab/win.md`, `collab/win/RERUNS.md` | working |
| SC-479 Export Safety Review | Gemini | Reviews every finished branch before it lands (two rounds at most). Eight wait. Second looks: `codex/sc-auto-menus` `9ac635344`, `codex/sc-auto-lanes-fixes` `b906dd14a`, `gemini/df-e121` `0322c1d9d`, `codex/sc-midi-envelopes` `13ca36426`. First looks: `codex/sc-auto-mark` `cd66cba7b`, `codex/sc-607` `2d23c9447`, `codex/df-e130` `d41d0561f`, `codex/sc-674` `58b445a6c` | none | `gemini/log` (`collab/gemini.md`) | waits for its weekly limit, back on the evening of 16 December |
| Open Source Project Inspection Report | Gemini | Builder. DF-E121 fixed again at `0322c1d9d` after a real Windows failure on #911; SC-675's pitch test is on main (#914); its automation recording is on main (#912) | `gemini/df-e121` | `gemini/log` | waits for its weekly limit, as above |
| Update automation mark and Channel Mode | Codex | The register check: which rows of `docs/SANITY-CHECK.md` are on main, with the evidence, then the marks (given 16 December). Before it: the automation mark batch, SC-607, the four review faults of the MIDI envelopes, DF-E130 | `codex/sc-register-check` | `basics/finish-log` | given 16 December |
| Fix automation lane editing faults | Codex | The checks that fail by chance, DF-E132 to DF-E135 (given 16 December). Before it: three review faults of the automation lanes, SC-674 | `codex/chance-failures` | `basics/finish-log` | given 16 December |
| the Claude cloud session that built SC-562 | Claude | SC-537 (#913) and SC-562 (#915, switched off, DF-E136) are on main; its automation lanes went to the session above for their review faults | none | `basics/sc-research-log` | at its weekly limit until 19 December |
| the Codex session that built the device cards | Codex | The device cards are on main (#910); the mixer and device automation menus wait for a second look (`codex/sc-auto-menus`); the MIDI envelopes went to a session above for their review faults | none | `basics/finish-log` | at its weekly limit |

## 1. Sessions and chains

| Session | Tool | Present job | Chain | Log | Last entry | State |
|---|---|---|---|---|---|---|
| win, the lead | Claude | Keeps the record; ADR-0273 and ADR-0274 written on its branch, to land; lands the waiting chains one stack at a time (ADR-0258 d20), the basics first; the plan brought up to the decisions (29 Nov) *[30 Nov evening: the decisions of the day are ADR-0278 and ADR-0279, with the director's test on the Mac and the Codex walk registered (SC-487 to SC-507), on `win/records-1130`. Landed that day: #857 and #858. Main's own run at #858 failed the strict macOS leg (DF-C11) and passed on its third attempt.]* | lands `held/engine-win-chain`, `held/devices-chain`, `basics/review-undo-chain`, `basics/review-recording-chain`, `basics/review-saving-chain` | `win.md` | 30 Nov | working |
| Edit Adi | Codex | The fade system and the clip's volume curve, engine side (ADR-0272 d1, ADR-0273 d1 to d9); its Undo items (loop positions, kept Redo, the soft cap) landed in #850; its schema minor (1.29) and two op names were reserved on 29 Nov *[30 Nov evening: the fade system's tables went to win's `basics/fades-format-on`, at minor 1.24 (ADR-0278 d9). On 30 Nov its log (`basics/tracks-log`) asks win to land three branches of Undo fixes, each "landing requested": `basics/undo-proofs-chain` (7 commits not on main), `basics/undo-budget-performance` (2) and `basics/undo-audit-fixes` (28). The director said that evening that a session worked for about three hours and that he pressed its button to push; which branch that push was is not shown by the branches beyond these.]* | `basics/tracks-chain` | `basics/tracks-log` | 30 Nov | finished, waiting to land |
| Handle basics recording queue | Codex | Take lanes CT-01 to CT-05 (on main with #855, 30 Nov note); gaps written into a take (29 Nov); given MIDI loop recording on 29 Nov without being told it was already built, and built it a second time that day on `basics/recording-chain` (`6e9e6c87d`, on main with #853) | `basics/takes-chain`, `basics/recording-chain` | `basics/takes-log`, `basics/recording-log` | 29 Nov | working; the takes chain still builds an overturned rule (prompt 1) *[30 Nov: no longer so by its own log. `basics/takes-log`, "CT-05 under the 29 November rulings": the 4 ms default is taken out of comp edits and the tests ask for no fade at a new edge. The chain landed after that, in #855. Not read again in the code.]* |
| Fix ADI speed queue | Codex | Export safety: background jobs, the seven stops and the follow-ups to #849 (ADR-0270) *[30 Nov evening: ADR-0043's idle suspension, fixed on `basics/idle-suspension-chain` (`dccc47689`, one commit on main at `b93e940e8`), "PR requested"; its measurements and the other DAWs' rules are in `basics/export-safety-log` (30 Nov). Full checks passed on Linux and on Windows MSVC with warnings as errors. `basics/export-safety-chain` (26 commits not on main) also waits.]* | `basics/export-safety-chain` (earlier `basics/speed-chain`) | `basics/export-safety-log`, `basics/speed-log` | 30 Nov | finished, waiting to land |
| Complete ADI basics queue | not recorded | Given "How ADI starts" (ADR-0273 d11, d12) and two flaky tests (SC-313, the agent log's lock) on 29 Nov; the prompt named no chain and no log. The work was done the same day on three branches, found by win's hourly check after the audit had called it "no trace" | `basics/first-launch-policy`, `basics/sc-313-deterministic-topmost`, `control/agent-log-fair-lock` (one commit each) | `basics/start-log` (written on 29 Nov, after prompt 7) | 29 Nov | finished (30 Nov: landed in #854, #855 and #856; the SC-313 branch's one later commit is a merge of main) |
| Build a PD ShaperBox 3 | Codex | ADI-Shaper's breadth (ADR-0272 d9): notes and a stereo key routed to every stage, the cyclic Pitch stage, the curve editor joined. The 29 Nov entries of `clones/log` match this job; that this session writes them is inferred, not recorded | `clones/shaper-routed-chain-1129`, `clones/shaper-pitch-editor-1129`, `clones/shaper-editor-chain-1129` | `clones/log` | 29 Nov | finished, waiting to land (three items "PR requested") |
| Work device parity lists prompt | Codex | OneShot and Sampler up to Live's Simpler and Sampler: re-score, then build (ADR-0272 d9) | `basics/oneshot-chain`, `basics/sampler-chain`, `basics/oneshot-sampler-chain` | `basics/parity-log`; `basics/oneshot-log`, `basics/sampler-log` | 29 Nov | working |
| Follow ADI agent chain | Codex | The Foundry, step D1 (ADR-0257 d7 to d10), since 29 Nov; asks the lead for the Foundry's plan row and command ids. Stood down from the agent work on 28 Nov | not yet named in its log | `basics/foundry-log` | 29 Nov | working (no item yet) |
| server seat | Codex | Stood down on 28 Nov; given nothing since. Its work continues on the lead's held chain | `seats/server-chain` | `seats/server-log` | 28 Nov | idle |
| Session View (session engine seat) | Codex | Session View's storage at the next schema minor, 1.24 (ADR-0272 d8) *[30 Nov evening: its minor is now 1.25, after the fade system's 1.24 (ADR-0278 d9); its chain still numbers it 1.24 and renumbers when it comes up to main.]* | `seats/session-chain` | `seats/session-log` | 29 Nov | working |
| stretcher seat | Codex | The Warp rulings of 29 Nov (ADR-0273 d13, d14) and ADI's side of the comparison with Live | `seats/stretcher-chain` | `seats/stretcher-log` | 29 Nov | working; the Live side has no owner |
| pitch seat | Codex | Audio pitch editing engine; last asked for a retest. Was offered as a fallback for ADR-0269 d8 on 28 Nov, very probably never pasted | `seats/pitch-chain` | `seats/pitch-log` | 28 Nov | idle |
| library seat | Codex | Library engine rows; its Windows fix landed in #846. 30 Nov: not idle. Its log of 29 Nov holds the audio-files queue (ADR-0271: PD-17, PD-18, PD-16, HI-05, TM-FC-03 and TM-FC-06, PD-02) on `seats/audio-files-chain`, 22 commits not on main, ten items "PR requested", and three points for the director (`docs/AWAITING.md` row 44) | `seats/library-chain`, `seats/audio-files-chain` | `seats/library-log` | 29 Nov | finished, waiting to land (30 Nov note) |
| Adi Engine Lane | Codex | Given ADR-0269 d8 (28 Nov) and the declared reads (29 Nov); its workspace failed on 28 Nov and neither job shows in any log *[30 Nov evening: its workspace is dead since 28 Nov and has not come back; nothing is given to it. HI-07 was built by another session and is on main (#856); Undo's declared reads have no seat (DF-E109).]* | `engine/*` | `engine/log` | 22 Nov | no workspace (dead) |
| The Claude window seat | Claude | The Export page from its three agreed sheets: sheet 1 whole, then sheet 2 without the command line | `basics/export-page-chain` | `basics/export-page-log` (lane log `window/log`, last 25 Nov) | 29 Nov | working |
| window-fn seat | Claude | Window commands, keys and wiring; last worked the lead's list of 25 Nov; its unlanded work is gathered on `held/window-chain` | `window-fn/*` | `window-fn/log` | 25 Nov | idle |
| Mix View seat | Codex | The Mix View functions (ADR-0236, ADR-0237); its unlanded work is gathered on `held/mixview-chain`. 30 Nov: not idle. Its log of 29 Nov says it published its November branches (prompt 13) and asks for review of the presets of DF-M23 on `mixview/presets-chain` (`f73ddc8e1`, 10 commits not on main, "PR requested") | `mixview/*`, `mixview/presets-chain` | `mixview/log` | 29 Nov | finished, waiting to land (30 Nov note) |
| devices lane | Codex | Live's devices; its finished work (25 Live effects) is gathered on `held/devices-chain` for the lead to land | `devices/*` | `devices/log` | 25 Nov | idle |
| engine-win seat | not recorded | Its gathered work lands after one full check (ADR-0272 d9, his "I a") | `held/engine-win-chain` | `engine-win/log` (its own entries not in the published copy) | not found | finished, waiting to land (by the lead) |
| Fix built-in device panels | not recorded | SC-484 and SC-485 | `basics/device-chain` | `basics/device-log` | 29 Nov | finished (30 Nov: landed in #855) |
| Implement ADI basics look queue | not recorded | The director's test queues of 27 and 28 Nov | `basics/test-chain` | `basics/test-log`, `basics/look-log` | 28 Nov | finished (landed in #830 and #846) |
| integrator | Codex | Landing bundles integrate-1 to integrate-4 | `basics/integrate-4` | `basics/integrate-log` | 28 Nov | finished (landed in #846) |
| Windows checker | not recorded | Builds each moved chain with MSVC, warnings as errors, before the lead's landing check | `wincheck/<branch>` | `basics/wincheck-log` | 28 Nov | working (standing) |
| libc++ checker | not recorded | Builds each moved chain with Clang and libc++ | `libcxx/<branch>` | `basics/libcxx-log` | 29 Nov | working (standing) |
| Mac session | not recorded | macOS builds for the director's own tests; no build was asked for the evening of 29 Nov *[30 Nov evening: it built main at `787c4ebe3` for the director's test of 30 Nov (`basics/mac-log`); a prompt for the VST3 instrument that shows "Audio processing disabled" on the Mac (SC-489) names `basics/mac-vst3`, which is not on origin yet; the scan refusal on the Mac (SC-488) is its to check.]* | none | `basics/mac-log` | 30 Nov | working |
| navigation session | Codex | The director's test on the Mac of 30 Nov and the comparison of navigation with Live: Control and the wheel, pinch, wheel steps, the ruler, Follow, `+` and `-`, locators, the click that selects too fast (SC-439), the selection's look, Delete selecting the next track, the shared value controls, the metronome, the moved selection, the scale chooser, the note rows, the spectrogram's readout (SC-487 to SC-501) | `basics/navigation-chain` (head `ec45f9416`, 24 commits not on main) | `basics/navigation-log` | 30 Nov | finished, waiting to land ("PR requested"; its "For win" asks for Mac checks and readings in Live, DF-W75) |
| plug-in build session | Codex | The director's eight stand-alone plug-ins as VST3 and CLAP, from their sheets (ADR-0278 d14): ADI-Q, ADI-L, ADI-Clip, ADI-Still, ADI-C, ADI-DS, ADI-G, ADI-View with ADI-View Send. It works in his private plug-ins repository and adds nothing here (section 4) *[14 Dec: that repository is public since 6 December, a clean one of its own (ADR-0284 d2, d3, d8); what does not yet pass ADR-0284 d4 stays in the old one until it does (DF-R14).]* | in the private repository | in the private repository | 30 Nov | working (building on the evening of 30 Nov) |
| the Codex walk session | Codex | The real-window walk on Windows 11 of 30 Nov, main at `b93e940e8`, eight steps: recording failed (SC-502, SC-503), comping, fades, saving and reopening, the Browser and mixed Undo passed, the devices failed (SC-504, SC-505), export could not be finished (SC-506, SC-507) | none (a log only) | `basics/codex-walk-log` (`collab/basics/codex-walk.md`) | 30 Nov | finished (its log is not on main; its first lines name the machine and a folder on it, and are rewritten before it lands) |
| Gemini | Gemini | Permanent verification seat (ADR-0252): reviews before landing; its review of #849 (29 Nov) reached the lead but is not on its log | `gemini/*` | `gemini/log` | 28 Nov | working |
| The Ableton session | Claude | Readings in Live 12. 30 Nov: it took the four owed readings in hand on 29 Nov. R47 is in its log (Mute is a step of Undo, Solo and Arm are not); the right-click menus (SC-478), the Live side of the Warp comparison and MIDI loop recording are not in its log yet | none | `basics/live-readings-log` | 29 Nov | working |
| Browser session | not recorded | The Browser queue; its first queue landed in #830, later rounds on 28 Nov | `basics/browser-chain` | `basics/browser-log` | 29 Nov | idle (30 Nov: its chain landed in #855) |
| (session not recorded) | not recorded | Automation queue: nothing left to build without the director's answers | `basics/automation-chain` | `basics/automation-log` | 28 Nov | finished (30 Nov: landed in #853) |
| (session not recorded) | not recorded | Clips queue: nothing left to build without the director's answers | `basics/clips-chain` | `basics/clips-log` | 28 Nov | finished (30 Nov: nothing waits, every commit of its chain is on main) |
| (session not recorded) | not recorded | Arrangement edit queue (its items reached main through #822) | `basics/edit-*` | `basics/edit-log` | 28 Nov | idle |
| (session not recorded) | not recorded | Routing queue | `basics/routing-*` | `basics/routing-log` | 28 Nov | idle |
| (session not recorded) | not recorded | Safety queue | `basics/safety-*` | `basics/safety-log` | 28 Nov | idle |
| (session not recorded) | not recorded | Plug-ins queue, on a Windows walker | `basics/plugins-chain` | `basics/plugins-log` | 29 Nov | idle (30 Nov: its chain landed in #855) |
| (session not recorded) | not recorded | Analysers queue | `basics/analysers-chain` | `basics/analysers-log` | 27 Nov | idle |
| (session not recorded) | not recorded | Export queue of 28 Nov, overturned by ADR-0270 and ADR-0272 ("not pursued") | `basics/export-chain` | `basics/export-log` | 28 Nov | idle (closed) |
| (the lead's 28 Nov stream) | Claude | ADI-Shaper's earlier branches, gathered; ADI-Shaper takes the clones seat's curve editor and then the pitch stage (ADR-0272 d9); new work went to the clones branches above | `basics/shaper-chain` | `basics/shaper-log` | 28 Nov | finished, waiting to land |
| Real-window script seat | not recorded | The real-window script (ADR-0257 d11; prompt 16): the nine-step walk as a script that drives the window, "PR requested" on 29 Nov | `seats/uiscript-chain` | `seats/uiscript-log` | 29 Nov | finished, waiting to land (row added 30 Nov) |
| (session not recorded) | not recorded | HI-07, Undo of a hosted plug-in's own window (ADR-0269 d8) | `engine/plugin-window-undo` | `engine/plugin-window-undo-log` | 29 Nov | finished (landed in #856; row added 30 Nov) |
| none | — | MIDI: loop recording (SC-27, MIDI part), Legato, Fold, Chase MIDI Notes, Edit on a time selection, all "PR requested". 30 Nov: the chain's head `a5454760b` does not compile with MSVC (the Windows checker's log of 28 Nov); loop recording reached main by its second build (#853) | `basics/midi-chain` | `basics/midi-log` | 28 Nov | no owner |
| none | — | Project: projects under Documents (SC-100), Restore Defaults asks first (SC-162) | `basics/project-chain` | `basics/project-log` | 28 Nov | landed (30 Nov: in #853) |
| none | — | Session View, the window side (held); its log's question on F3, already ruled, was struck by win on 29 Nov | `held/session-window-chain` | `held/session-window-log` | 28 Nov | no owner |
| none | — | The AI side: proposal cards, the AI label, agent tools (held); items 8 and 9 still need their window check | `held/agent-chain` | `held/agent-log` | 28 Nov | no owner |
| none | — | Plug-ins on another computer (DEV-27, held); round 2's check pending | `held/server-chain` | `held/server-log` | 28 Nov | no owner |
| none | — | Track S, wave S2 (the Throw, Duck, preview through the track), held | `held/suite-s2-chain` | `held/suite-s2-log` | 28 Nov | no owner |
| none | — | The engine seat's unlanded work, gathered; lands in win's stacks behind the basics (ADR-0258 d20) | `held/engine-chain` | `held/held-engine-log` | 28 Nov | no owner |
| none | — | The Mix View seat's unlanded work, gathered; lands in win's stacks behind the basics (ADR-0258 d20). It was gathered from the published branches only: about seventy of the seat's local branches of 16 to 22 Nov were never published (prompt 13) | `held/mixview-chain` | `held/held-mixview-log` | 28 Nov | no owner |
| none | — | The window lane's unlanded work, gathered; lands in win's stacks behind the basics (ADR-0258 d20) | `held/window-chain` | `held/held-window-log` | 28 Nov | no owner |

## 2. Jobs with no owner, and chains nobody continues

| Job or chain | What it is | What should happen |
|---|---|---|
| Undo of a hosted plug-in's own window (ADR-0269 d8) | Pasted to the Adi Engine Lane on 28 Nov when its workspace failed; the fallback to the pitch seat was very probably never pasted. No log, plan or register row carries it | Name one seat for it, and add a register row so it cannot drop again (prompt 4) *[30 Nov: built as HI-07 on `engine/plugin-window-undo` by a session that logs on `engine/plugin-window-undo-log`, and on main with #856.]* |
| Undo's declared reads (ADR-0272 d5, ADR-0269 d10) | Pasted on 29 Nov; the director's reply named a "device lane"; no log shows it. The failing tests are on `basics/review-undo-chain` | Ask the likely session whether it holds the job; name the branch in the prompt; add a register row (prompt 5) *[30 Nov: the register row is DF-E109. No seat has confirmed that it holds the job.]* |
| MIDI loop recording (ADR-0272 d4) | Built twice: on `basics/midi-chain` on 28 Nov ("PR requested", not on main), and on `basics/recording-chain` on 29 Nov by the recording queue, which was not told. The two differ when Overdub is off: the first puts each pass on its own take lane, the second adds into the clip | The recording session merges the two into one and keeps the other chain's four MIDI items (prompt 2); a reading in Live 12 settles the Overdub-off case (prompt 9) *[30 Nov: the second build is on main (#853). The first, with the chain's four other items, is not.]* |
| How ADI starts, and two flaky tests (ADR-0273 d11, d12; SC-313; the agent log's lock) | Pasted on 29 Nov to "Complete ADI basics queue" with no chain or log named. Done on three branches with no log, so the audit could not see it | The session writes its log and says what is proved (prompt 7); win lands the three branches in the next stack; SC-163 is closed by ADR-0273 d11 *[30 Nov: the log is written (`basics/start-log`) and the three branches are on main (#854, #855, #856).]* |
| Live's right-click menus, thirty places (SC-478) | A reading in Live 12, meant for the Ableton session; no confirmation | One prompt to the Ableton session with all three readings, or rows in AWAITING (prompt 9) |
| Are Mute and Solo Undo steps in Live 12 (R47, ADR-0269 d13) | The tracks seat wrote the steps and handed it back | As above *[30 Nov: read on 29 Nov (`basics/live-readings-log`): Mute is a step, Solo and Arm are not. Solo differs from ADR-0269 d13; the ruling is the director's (`docs/AWAITING.md` row 36).]* |
| The Warp comparison's Live side (ADR-0273 d14) | The stretcher seat prepared ADI's renders and needs Live 12's; nobody is named to make them | As above |
| The real-window script (ADR-0257 d11; SC-P5; WTS-05, WTS-06, CTL-09) | Was to start on a seat of its own the day the hold ended (26 Nov); never started; nothing of it is on main | A new session, "Real-window script", on `seats/uiscript-chain` with `seats/uiscript-log` (prompt 16) *[30 Nov: started on 29 Nov; the chain has 17 commits and "PR requested" in its log. Not on main.]* |
| `held/agent-chain` | Published by the lead's own session on 28 Nov; the Codex seat that owned the agent work was stood down for it and has since been given the Foundry | Hand it back to "Follow ADI agent chain", or name another seat; the director chooses whether it comes before or after Foundry D1 (prompt 6a) |
| `held/server-chain` | Published by the lead's own session on 28 Nov; the Codex server seat was stood down for it and given nothing since | Hand it back to the server seat (prompt 6b) |
| `held/session-window-chain` | The Session View window, held; its log asked the director whether F3 opens the Session View, which is ruled; win struck the question on 29 Nov | It lands behind the basics after a full check (ADR-0275 d13); a window seat is named for what it still lacks, after the sheet is redrawn |
| `basics/midi-chain` | See MIDI loop recording above | Taken over by the recording session (prompt 2) *[30 Nov: no log shows the takeover of its four other items (Legato, Fold, Chase MIDI Notes, edits on a time selection); the chain's head does not compile with MSVC.]* |
| `basics/project-chain` | SC-100 (Documents) and SC-162, proved on Windows, not landed | Put it in the lead's next landing stack, or name a session *[30 Nov: on main with #853.]* |
| `held/suite-s2-chain` | Track S, wave S2, built ahead of its wave | Lands behind the basics after a full check (ADR-0275 d13); win's landing |
| `held/engine-chain`, `held/mixview-chain`, `held/window-chain` | The three seats' branches that waited for the hold's end, gathered on 28 Nov. ADR-0258 d20 says such branches land in win's stacks, a basics branch ahead of them; win had held them back on 28 Nov as a caution of its own | Win lands them one at a time, each after a full check. The director answered on 29 Nov that all seven gathered chains land, the four of new work included (ADR-0275 d13) |
| `basics/automation-chain`, `basics/clips-chain` | Nothing left to build without answers. The clips queue waited on format reservations: TM-WT-02's minor is reserved (1.30); the others are listed in `collab/RESERVATIONS.md`. Both logs hold readings owed in Live and a few small questions | Not orphans: the readings go to the Ableton session, the questions to the director in win's next round |

## 3. Chains that no longer fit main

Read on 29 November, when win built the stack `land/basics-1129d` (the recording, project and automation
chains and the export-safety follow-ups, which fit together).

| Chain | Collides with | Who brings it up to main |
|---|---|---|
| `basics/device-chain`, `basics/browser-chain`, `basics/plugins-chain`, `basics/test-chain-2` | main, in the window's shared files (`ui_shell`, `ui_main`, `project_document`, the keymap fixtures) | the integrator (prompt 14) *[30 Nov: `basics/device-chain`, `basics/browser-chain` and `basics/plugins-chain` are on main with #855. `basics/test-chain-2` is not: three commits, SC-447 and SC-450.]* |
| `basics/export-page-chain` | the export-safety follow-ups, in eleven places of the Export page's code | the Claude window seat, after `land/basics-1129d` is on main (prompt 15) |
| `basics/takes-chain` | not checked: it is corrected first (prompt 1) | the recording session *[30 Nov: corrected by its log, and on main with #855.]* |

## 4. Outside this repository

| What | Where | Since |
|---|---|---|
| The source of the director's own plug-ins (the suite's EQ, limiter, clipper and spectral suppressor, and one synthesizer on hold) | a private repository of its own (ADR-0275 d14). The sessions that build those plug-ins commit and push there; nothing of it is added to this repository *[14 Dec: that repository is public since 6 December, a clean one of its own (ADR-0284 d2, d3, d8); what does not yet pass ADR-0284 d4 stays in the old one until it does (DF-R14).]* | 29 November 2026 |
| The sheets of his eight stand-alone plug-ins (ADI-Q, ADI-L, ADI-Clip, ADI-Still, ADI-C, ADI-DS, ADI-G, ADI-View with ADI-View Send), and the session that builds them as VST3 and CLAP (ADR-0278 d14, d15) | the same private repository *[14 Dec: that repository is public since 6 December, a clean one of its own (ADR-0284 d2, d3, d8); what does not yet pass ADR-0284 d4 stays in the old one until it does (DF-R14).]* | 30 November 2026 |

## 5. Prompts handed out

| When | What | State |
|---|---|---|
| 29 November 2026, evening | Prompts 1 to 10, 12 to 14 and 16 to 18 of `collab/prompts/2026-11-29-audit-corrections.md` | Pasted by the director into the sessions named in each, the same evening (the Mix View seat's last, once its session was found; the four readings in Live to the session on the machine that has Live). The rows above describe the state before; each session's own log says what it did with its prompt |
| 29 November 2026, evening | Prompt 15 (the Export page merges the export-safety follow-ups) | Waits for `land/basics-1129d` (#853) to be on main *[30 Nov: #853 is on main since 29 Nov. Whether the prompt was pasted since is not recorded.]* |
| 30 November 2026 | The director's test on the Mac, to the navigation session with the comparison's faults; the VST3 instrument on the Mac, to the Mac session | Pasted by the director. The navigation session finished the same evening (`basics/navigation-log`, "PR requested"); the Mac session's branch is not on origin yet |
| 30 November 2026 | The Windows real-window walk, to the Codex walk session | Done the same evening (`basics/codex-walk-log`) |

