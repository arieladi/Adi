# What is decided in ADI

This file is an index of the decisions recorded in `docs/DECISIONS.md`, sorted by subject. It holds one
line per decision: what is decided, the entry and decision number that record it, and what carries it
forward today. It does not replace the entries. Where an entry and this file disagree, the entry wins and
this file is corrected.

**The rule (ADR-0274 d1, d2).** Before anyone says a subject is open, or asks the director about it, they
look here and in the entries named; a new decision adds its line here in the same change. Win keeps the
file. A seat that finds a line wrong says so in its log under "For win".

**How far to trust it.** It was written on 29 November 2026, in the audit the director ordered, from every
entry up to ADR-0273. One reader wrote each line and a second checked it against the entry's own text;
the second reading corrected 67 of 545 lines and added 39. So a line is a pointer: open the entry before
quoting it or building from it.

How to read a line:

- Where a later entry changed an earlier one, the line says only what stands now and names both.
- **State** is one of: *built* (in the code on main); *in work* (a seat or an open chain is building it);
  *planned* (a row of `docs/PLAN.md` or of `docs/SANITY-CHECK.md` carries it, named in brackets);
  *deferred* (a row of `docs/DEFERRED.md` carries it); *decided, nothing carries it yet* (only the entry
  holds it: these are the lines to act on). A refusal is marked *decided (a refusal)*: nothing is built
  for it, and nothing should be.
- `docs/FEATURES.md` lists priorities but is not counted as a carrier.
- States were read on 29 November 2026 against main, the seats' logs and the three registers, before the
  plan was brought up to the entries that day. A state goes out of date as work lands; the weekly audit
  (ADR-0274 d6) reads them again. *to be read* marks a line the second reading added, whose state nobody
  has looked up yet.
- Within a subject, the things a user meets first come first.

---

## AI agent

- ADI is whole without any AI: offline, the AI features grey out and recording, hosting, processing and saving are untouched; with no agent set up, a control whose only job is the agent is not shown at all. ADR-0064 d5 as narrowed by ADR-0261 d3, ADR-0086. State: built.
- AI work never runs on the audio thread or the message thread; it runs on a worker or behind the remote boundary, and an AI crash never stops playback. ADR-0064 d1, ADR-0086. State: planned (AGT-04).
- What the agent in a song is for, in this order: finding why something is not heard; ordering a session and repeating a setup across tracks; finding sounds in the Browser and hearing them in place; setting up exports; cleaning takes and showing where a mix clashes, with the evidence. ADR-0273 d15. State: planned (AGT-05).
- Every proposal says what it looked at (the project's data, a measurement of the audio, or listening); it never claims to have heard what it only measured, gives no invented confidence, and turns a wide request into a few small proposals. ADR-0273 d15. State: planned (AGT-05).
- The agent refuses to finish, mix or master a song as one action, to make edits nobody asked for, to work on by itself, and to watch sessions unasked. ADR-0273 d18. State: decided (a refusal).
- Making new material (templates, samples, packs, songs) belongs to the Dream, not to the agent in a song. ADR-0273 d19, ADR-0257 d7. State: see "The Dream and the Foundry".
- The one sentence that says what the agent is, as offered from his panel: "a project-literate, reversible operator that handles tedious work and offers small, audible choices while leaving musical judgment with the producer". ADR-0275 d11 (answers ADR-0273 d22). State: planned (AGT-05, the AI mode's words); DF-C10 closed.
- The agent acts only through the same undoable, attributed operations a user makes; every result arrives as operations, with no side door into the project. ADR-0003 d1, ADR-0064 d2. State: built (the changeset and control core); the rest planned (AGT-01, AGT-09, AGT-12).
- At the Propose tier (the default) the agent queues its changes and nothing reaches the project until the user presses Apply. ADR-0145 d9, ADR-0156 d15. State: built.
- Each accepted proposal is its own step of Undo, also when one request became several proposals. ADR-0261 d7 as amended by ADR-0273 d16. State: planned (AGT-05, AGT-12).
- An applied change is previewed in a rolled-back transaction, and a stale proposal is refused, never rebased. ADR-0148 d1, d4. State: built.
- A proposal whose song has moved on loses its Apply, and "Ask again" takes its place; what the AI proposed is kept as a separate version of the song, a branch of its history, that can be opened later with or without a network; how far history branches already reach is looked up before it is built. ADR-0278 d8 (adds to ADR-0261 d7; AWAITING row 42 closed). State: in work (`held/agent-chain`, the card); planned (AGT-05, the kept version).
- A proposal waits as a card in the conversation, its full list of changes opening in a floating window; whether a changeset can be applied in part, operation by operation, is still open. ADR-0148 (open items), ADR-0262 d2, ADR-0261 d7. State: planned (AGT-01, AGT-05).
- Stop Agent is one command that rejects what waits, cancels the agent's jobs and makes the agent read-only until re-armed; it stops ADI's own agent and any outside program that writes through agent changesets, while ordinary scripts, surfaces and a render or export the user started keep running. ADR-0259 d1, ADR-0265 d1, d2. State: built.
- A marker can hold a note and a prompt; the prompt runs only on the user's action, and its result always waits for review. ADR-0115 d3 as amended by ADR-0261 d8. State: in work (agent chain; DF-C9); planned (AGT-05).
- A remark is context for the agent, never a command. ADR-0131 d5. State: planned (AGT-09).
- The agent's write scope can be locked to chosen tracks or a time range. ADR-0254 d18. State: planned (AGT-12).
- The agent may make up to 6,000 operations a minute and per request; the count is shown first and the whole is one Undo. ADR-0203 d20. State: planned (AGT-01).
- Agent transport actions (play, stop, seek, the loop and punch switches) are not undoable, because they change nothing saved; they stay in the audit log. The loop's and the punch's positions and the locators are undoable. ADR-0027 d1, ADR-0269 d9. State: built.
- The agent may change interface settings only, through its own logged pipeline and a whitelist, without Undo. ADR-0125 d1 to d3, ADR-0152 d4. State: built.
- The agent may be a cloud model sending operations over a local connection with a token; consent per project and caps on a remote caller come before that tier ships. ADR-0039 d1 to d6 and open items. State: built (connection and permissions); planned (AGT-03, AGT-01).
- One control stack serves agents, surfaces and scripts; the director's request for MCP is that stack, with a headless `adi-mcp` that never writes the file and ships first. ADR-0232, ADR-0233, ADR-0239 d2. State: built.
- The session token is shown in ADI or kept in a file only its owner can read, the user's choice; the standalone adi-mcp ships first, and the connections into a running ADI wait for the consent ledger. ADR-0239 d1, d2 (answers ADR-0232 d8 and ADR-0233 d7, confirms ADR-0233 d8, amends ADR-0039 d4). State: deferred (DF-C1, DF-C2).
- The agent itself is a small sidecar process with a few tools, not a fork of a large agent framework. ADR-0168 d1. State: built.
- A background job's result is a proposal, heard before it is applied; Freeze and the bounces, which the user asked for, are applied when ready as one Undo step, and not at all if the track changed meanwhile. ADR-0270 d3, d6. State: in work (export safety chain).
- Learning the user's taste is off until switched on; it is plain statistics, not a model, learned from what is accepted, rejected and changed afterwards; it stays on the machine in one readable file and can be read, corrected and erased. ADR-0254 d7 as amended by ADR-0273 d17 (rules ADR-0205 d7). State: planned (AGT-11).
- The agent can put tracks into a view group on request; such view operations change only what the window shows, need no changeset and make no Undo step, are allowed from the Propose tier up, are logged, and one command clears them. ADR-0112 d3 as amended by ADR-0257 d6. State: planned (AGT-13).
- A sentence can fill the export page or queue, but only the user presses Render. ADR-0071 d3, ADR-0127 d6, ADR-0205 d9. State: planned (EX-09).
- The story director for `.adiviz` exports is the agent at Propose: it writes the manifest and scripts, and the user renders. ADR-0205 d3. State: planned (EX-12).
- The AI Mix Radar flags masking and overs and offers a fix as one Undo. ADR-0209 §6. State: planned (MX-21).
- Destructive AI processing works on a copy: the clip is pointed at new audio and the original survives. ADR-0064 d3. State: built (the media pool); the features planned with each workflow.
- What leaves the machine is named, per project, and off by default. ADR-0064 d6. State: planned (AGT-03).
- No Python and no model weights ship with ADI, except the built-in stem separation model. ADR-0064 d4 as amended by ADR-0203 d8. State: planned (AGT-10).

**The director's list of AI workflows (ADR-0064; priorities as listed in FEATURES).** The list is a
backlog; ADR-0064's six rules above apply to every item.

- Stem splitting, built in and offline, on the CPU, with optional drum-kit and voice models. ADR-0064, ADR-0203 d8, ADR-0254 d11. State: planned (AGT-10).
- Audio to MIDI (P1), kept apart from Live's Convert commands. ADR-0064. State: deferred (DF-E99).
- Sample tagging: BPM, key and searchable tags in the Browser (P1). ADR-0064. State: planned in part (TM-MD-04, TM-MD-07).
- Reference matching that produces an EQ curve, not a rendered file (P2). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Vocal chopping at word starts from speech timestamps (P2). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Drum humanisation as timing and velocity edits to existing notes (P2). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- De-reverberation into new audio, the original kept (P2). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Super-resolution of audio into new audio (P2). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Timbre transfer (P3). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Neural morphing between sounds (P3). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Text to audio on a new clip (P3). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Infilling and looping over an erased range (P3). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Pitch-tracking synthesis: notes and expression from humming (P3). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Speech generation (P3). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- A search of video subtitles that imports audio the user may use (P3, held for a separate check before any work). ADR-0064. State: planned (PLAN §2, the table of P2 and P3 rulings).
- The agent may not write a marker's prompt (marker.setPrompt joins the operations it may not emit). ADR-0261 d8. State: built.

## The Dream and the Foundry

- The Dream: sessions the user starts and leaves running, overnight if he likes, that make templates, samples, packs and songs of editable parts, which he wakes to, opens, plays and changes. ADR-0257 d7, ADR-0273 d19, `docs/DREAM-INTAKE.md`. State: in work (the Foundry, D1).
- The Dream always works in a copy of the project, never in the original; the user pastes back what he likes. ADR-0257 d7. State: in work (D1); planned (DRM-01, DRM-02).
- Symbolic first: notes, instruments, settings and automation, one part per track, with ADI's own instruments. ADR-0257 d7. State: planned (DRM-02).
- The phases: the Foundry (D1, no AI model), then the small Dream (D2), then scale (D3); a phase opens only when the one before it has been heard; D4 is a direction, not a plan. ADR-0257 d7. State: in work (D1).
- The Foundry: a session walks one of the suite's synthesizers through its exposed parameters by seeded rules, renders each result offline as a one-shot with its recipe beside it, makes a template that holds the kit, and the Browser lists what it made. First target: twelve one-shots and one template. ADR-0257 d7, DREAM-INTAKE §4 D1. State: in work (Foundry log); planned (DRM-01).
- The small Dream: a plan first (tempo, key, form, a role per track); parts built as notes, instruments, settings and automation; each chunk one changeset and one Undo step with a named snapshot after it; a budget for the run, a stop, and a journal of what was tried. First target: an eight-bar loop with twelve parts. ADR-0257 d7, DREAM-INTAKE §4 D2. State: planned (DRM-02).
- Scale: hundreds of parts, folded into groups by role; parts frozen as the run goes, each showing whether it is live, frozen with its recipe, or audio only; parts ranked by what the mix loses without them; several directions in one night, each its own copy; templates with inputs. ADR-0257 d7, DREAM-INTAKE §4 D3; ADR-0273 d19 strikes ADR-0268's sentence that this idea had no entry. State: planned (DRM-03).
- The Dream's ground moves up, right after the basics: paste between projects, the agent's process, the consent ledger and background jobs, with a plan track of its own. ADR-0257 d8. State: planned (PD-15, AGT-03, AGT-04, AGT-06).
- One consent at the start of a session; the session writes its files into its own folder; a discarded session goes to the Recycle Bin with its files. ADR-0257 d9. State: in work (Foundry).
- No neural audio generation in D1 to D3; decided again after the twelve-part test is heard. ADR-0257 d10. State: decided (a refusal, for now).
- Make Session is the Foundry's second use. ADR-0260 d4. State: deferred (DF-W60).
- The Tip Zone is a goal: techniques taught in ADI's own terms with an example made in ADI, written by anyone as files, read by agents, with videos as "see also" at a saved moment. ADR-0264 d1 to d6. State: deferred (DF-W62).

## Undo and history

- The whole project has one history, as Live's. ADR-0269 d7. State: built.
- Undo survives closing and reopening the project, and the history is a tree, not a stack. ADR-0003 d1. State: built.
- Undo and Redo move along the history; after a new edit the old line is kept as a branch, and a branch can be switched to. ADR-0030 d1 to d3, ADR-0140 d3. State: built.
- A Redo line left behind by a new edit is kept and can be restored. ADR-0269 d11. State: in work (tracks chain).
- A drag is heard while it moves and lands as one Undo step; Escape writes nothing. ADR-0216. State: built.
- Undoing a delete puts the earlier selection back, but the selection never changes what an edit does. ADR-0021 d1. State: built.
- A knob moved inside a plug-in's own window is one Undo step, and so is a preset picked there. ADR-0110 d1 to d4, ADR-0141 d2, ADR-0142 d2. State: built.
- Other changes in a plug-in's own window become one Undo step when the window closes; opening and closing with no change makes no step; a project Undo with the window open first commits that window's step. ADR-0269 d8. State: planned (HI-07).
- Copying a plug-in after a change in its own window adds a step of Undo, and that is left as it is until the window step exists. ADR-0272 d10. State: built.
- Every plug-in parameter change is undone exactly; a plug-in's opaque state is undone to its capture points. ADR-0038 d1, d2. State: built.
- The loop's and the punch's positions, and the locators, are undoable. ADR-0269 d9. State: in work (tracks chain); SC-280 still says the opposite and is to be rewritten.
- A click on Arm is never an Undo step; freezing an armed track un-arms it inside the Freeze step. ADR-0272 d6 (replaces ADR-0269 d13 for Arm). State: in work (the Freeze part, export safety chain); planned (HI-11) for the Arm click.
- Mute and Solo are Undo steps by win's reading, still to be confirmed against Live itself. ADR-0269 d13 (its Arm half replaced by ADR-0272 d6). State: planned (HI-11, with reading R47).
- Every undoable operation declares what it reads and writes, and a net in the database refuses an undeclared read; built now. ADR-0269 d10, ADR-0272 d5. State: planned (HI-10); its failing tests are on `basics/review-undo-chain`.
- Snapshots name points in the history; reverting to one loses nothing; snapshots can be renamed and get a default name; Take Snapshot makes one. ADR-0128 d1 to d5, ADR-0140 d1 to d5. State: built; the History window's snapshot commands planned (SC-156, HI-04).
- The history tree draws milestones and folds runs of steps into a count. ADR-0128 d6. State: planned (HI-03).
- A daily automatic snapshot. ADR-0140 (open item), ADR-0203 d13. State: planned (PD-03).
- Undo holds 2,000 steps or 1,000 MB; the cap is soft for named snapshots and reachable branches, which are kept as stored states, and the user chooses what goes. ADR-0203 d13, ADR-0213 d1, ADR-0269 d12. State: planned (HI-02); PLAN's question Q-A1 still reads as open and is answered by ADR-0269 d12.
- Audio does not count toward the Undo cap. ADR-0271 d9. State: planned (HI-05).
- Compaction keeps the stored states of snapshots and dead ends, not their step-by-step Undo, and is best-effort. ADR-0140 d5 as amended by ADR-0213 d1, ADR-0213 d3. State: built (best effort); planned (HI-02).
- Any point of the history tree opens as a silent read-only tab to copy from. ADR-0111 d1 to d4. State: planned (HI-04, PD-15).
- Views of the one history filtered by a track or by the mixer may be added; a second Undo with its own Ctrl+Z is not. ADR-0269 d7. State: planned (HI-06).
- With a plug-in's own window open, Ctrl+Z inside the window is the plug-in's own, and saving writes the plug-in's present state. ADR-0269 d8. State: planned (HI-07).
- Cut and Delete Track may keep a separate step of Undo for a plug-in's real, silent patch change: only for the removed tracks and what they hold, none when nothing changed, a plain label naming the device, the two steps keeping their order on Undo and on Redo, refused when the state cannot be had. ADR-0313 d1. State: on main (#1004; DF-E108).

## Export and render

- An export stops the song and blocks editing, as Live does. ADR-0270 d1 (replaces ADR-0266 d4). State: built.
- An export never writes a wrong file silently; a device that cannot render is named. ADR-0270 d2. State: built.
- The Export page as drawn on its three agreed sheets: after an export one button shows the file in ADI's Browser, and there is no "Show in folder" button; the advanced side with many sources, parts and formats in one run, a naming pattern, presets, and a command line that only fills the page. ADR-0273 d10 as amended by ADR-0275 d3. State: in work (export page chain); planned (EX-13). Main's button still opens the system's folder.
- The Export page also carries a queue of several setups, what is written into each file (title, artist, ISRC and the like), and an album cut whose tracks play on with no gap. ADR-0273 d10, ADR-0071 d1. State: in work (sheet 3 waits for the engine); planned (EX-01, EX-08, EX-12).
- An album made of several songs, each its own project, on one album timeline: a later addition at P2, a sheet first. ADR-0275 d10 (answers ADR-0273 d22). State: planned (PLAN Â§2, the table of P2 and P3 rulings); DF-W68 closed.
- Export is a queue of jobs (source, range, routing, format, name template), with name wildcards filled at render time. ADR-0071 d1, d5. State: built (the queue); planned (EX-01, EX-02, EX-07, EX-09).
- The Export page carries Cubase's and REAPER's export abilities on one page, with the queue as the model. ADR-0205 d9. State: planned (EX-04 to EX-12).
- Export writes 16- and 24-bit PCM and 32- and 64-bit float. ADR-0132 d5. State: planned (EX-04).
- FLAC and MP3 export. ADR-0266 d1. State: planned (SC-398).
- Export as Ogg and Opus is left out; reading such files is another matter. ADR-0317 d7 (ADR-0132 d3 stands). State: built (nothing to build).
- The better export (several files from one export, tails, mono, loops, shaped dither, an export through Main's effects) is the third piece of the old work after the move. ADR-0317 d2. State: planned (EX-02 to EX-09, EX-12).
- Normalising is an option, never a default. ADR-0205 d8. State: built.
- Dither: three shaped settings fill Live's three noise-shaping slots. ADR-0250 d2. State: planned (EX-06, with the better export; the Export page shows the three and refuses them).
- Loudness targeting on export keeps a 0 dB peak; a render matrix comes at P2. ADR-0203 d14. State: planned (EX-05, EX-12).
- Stem export jobs on the queue are P1. ADR-0205 d5. State: planned (EX-02).
- Export routes are Direct, Through Main or Main effects only; Render as Loop; tails kept. ADR-0221. State: planned (EX-02, EX-03).
- Region export cuts at the exact sample with no zero-crossing snap; the region files joined equal the single render bit for bit; a tail that crosses a region edge goes into the next file. ADR-0070 d1, d2, d4. State: planned (EX-03, EX-12).
- Data this version does not understand is kept, and data marked essential raises a warning before render or export. ADR-0012 d1. State: built.
- A song with a missing plug-in still exports, or says which device stops it: a plug-in that cannot be loaded for the export is named before it starts, and a device whose state cannot be read keeps its stored state and is named. ADR-0270 d2, ADR-0261 d23, ADR-0011. State: planned (SC-395).
- A Visual Story Director on the Export page writes an `.adiviz` telemetry bundle beside the stems, at P2. ADR-0205 d1, d4. State: planned (EX-12).
- The per-scene `.adiviz` file ("File 2") is to be supplied by the director. ADR-0205 d1. State: deferred (AWAITING row 30).
- Tracks and whole groups freeze; their state is parked; a stale freeze is detected. ADR-0059 d1 to d5. State: built.
- Freeze All Channels and Freeze Group; renders are placed with Warp off; Bounce in Place and Bounce to New Track. ADR-0203 d16. State: built (track freeze, Freeze Group); planned (TM-FC-01 to TM-FC-04).
- Freeze, Bounce and Consolidate work as Live's and are reused by a recipe key. ADR-0223. State: planned (TM-FC-01 to TM-FC-03, ED-06).
- A consolidated clip keeps what its pieces were: warped pieces give a warped clip, which follows a later tempo change as Live's does; unwarped pieces give a clip with Warp off, exactly the samples heard; win's reading for a mix, his to strike: if any piece was warped the new clip is warped. Every other render keeps Warp off. ADR-0276 d1 (replaces ADR-0275 d1; answers PLAN Q-H; ADR-0223 d2). State: planned (TM-FC-02, ED-06).
- Freeze and bounces may run while the song plays, under seven stops and a proof. ADR-0270 d4 to d6. State: in work (export safety chain).
- Whether a frozen channel whose processing listened to another channel is marked stale when that other channel changes is owed as a row of its own and is not decided. ADR-0269 d3. State: planned (TM-FC-07); deferred (DF-E96).
- Cubase-style offline processing on a clip (F7): a chain rendered onto the clip, re-editable, the original file untouched. ADR-0069 d1 to d5. State: planned (P-4; held in TM-FC-03 until a clip can own a chain).
- An export is written under a temporary name and takes its real name only when it is whole. ADR-0271 d12. State: planned (TM-FC-03 for renders).
- While an export runs no edit, Save As, recording, Freeze, Bounce or second export can start; Cancel leaves no partial file and puts back a file that was moved aside; at the end the Status Bar names the file. ADR-0270 d1. State: built in part (edits refused, Cancel's rollback, the Status Bar's name, SC-470); in work (export safety chain) for the doors still open.
- If a track changed while it was frozen or bounced in the background, nothing is applied and the user is told; a playing track switches to its frozen sound only at a point where nothing of it is heard. ADR-0270 d6. State: in work (export safety chain).
- The export engine loads its own copies of the plug-ins, so a large sampler is in memory twice while it runs; releasing the playing engine's plug-ins is not built now. ADR-0270 d7. State: built.
- The Export page keeps the behaviour its sheets give, and DF-W49 closes on it. ADR-0310 d2. State: decided (DF-W49 closed).
- A frozen track gone stale is marked as its sheet draws it, or by a word on its label where the sheet has none. ADR-0310 d6. State: built (#996, DF-E96 (b)); DF-E96 (a) stays deferred.

## Fades and clip envelopes

- Nothing fades by itself: a comp's edges have no fade until the user makes one. ADR-0272 d1, ADR-0273 d5 (replace ADR-0269 d4's default comp-edge fades). State: in work (tracks chain); the take-lanes chain still adds 4 ms fades and is to be corrected.
- Live's fade handles on clips at P0; the fade system sits beside take lanes. ADR-0203 d7, ADR-0272 d1. State: planned (ED-10); in work (tracks chain).
- Two ways in, both kept: by hand (drag a fade on one of several selected clips and all take it), and by choice (a right-click on the selection gives ready fades, and "Set Fades" gives the numbers). ADR-0273 d1. State: in work (tracks chain).
- A plain drag gives every selected clip the same fade; a setting chooses what Shift does, graded by the clips' place in time out of the box (clips that start together get the same), or one of the other relations (the same share of each clip, to the pointer, to the next clip); every relation stays in the menu whatever the setting says. ADR-0276 d2 with ADR-0273 d2 (replaces ADR-0275 d2). State: in work (tracks chain); planned (ED-11).
- Alt bends a fade's curve as on an automation line; there is no key for moving one clip's fade alone; in the fade editor a curve takes any number of points. ADR-0273 d3. State: in work (the sheets on main still show the older rules).
- A fade is always applied while playing; writing fades into a new audio file is a separate command that keeps the original. ADR-0273 d4. State: in work.
- Smooth Comp Edges: one command puts a short fade on every cut of a comp, a real crossfade where the audio allows, in one step of Undo. ADR-0273 d5. State: in work.
- Auto Fades as Cubase's, off by default: three switches (fade in, fade out, crossfade), for the song or one track, applied in playback and never stored on a clip; a punch while recording has its own short crossfade. ADR-0273 d6. A track's box has a "Use the song's Auto Fades" button that returns the track to the song's setting, as Cubase's "Use Project Settings" (his "1a", 2 December; recorded in the next entry). State: in work.
- Crossfades are never longer than the overlap, never made silently where clips only touch or stand apart, with one choice between equal power and equal gain; fade-in and fade-out lengths can be linked; separate commands remove a fade in or a fade out; fades can be copied and pasted, and the last fade repeated. ADR-0273 d7. State: in work.
- Cubase's fade editor opens on a double-click. ADR-0203 d7, ADR-0272 d1. State: in work; deferred (DF-W63).
- Every audio clip carries a volume curve as Cubase's event volume curve, drawn on the clip in the Arrangement, with the waveform redrawn as it will sound. ADR-0115 d1, ADR-0273 d8. State: in work (tracks chain); PLAN AU-07 still places it at M6 and is moved up by ADR-0273.
- The clip's curve sits after the clip's warp and before the track's devices; it reaches +12 dB; it takes any number of points with a bend that never overshoots; the clip's plain gain stays a separate number; above 0 dB is drawn as overshoot, not clipping. ADR-0273 d9. State: in work.
- Fades are a ramp over the curve with their own handles, so shaping the curve never moves a fade; a split keeps each part's share with a point at the cut; trimming hides points and brings them back; warp stretches the line with the audio; a copy lays the line from the clip's start or fits it on request; a selection snaps from one detected hit to the next. ADR-0273 d9. State: in work.
- A frozen track whose clip curve changes is marked stale. ADR-0273 d9. State: in work.
- The clip's volume curve is shown by a small button on the clip and by a key; clips in Session View have the curve too; its look is settled from its sheet. ADR-0275 d4 (answers ADR-0273 d22). State: planned (AU-07); DF-W67 closed.
- Lock Envelopes as Live's, off by default. ADR-0217 d3. State: planned (AU-05).
- The fade system's stored part (the clip's volume curve, Auto Fades, authored fade shapes) is minor 1.24 of the file format, the next number, so that its edits work in every real song; it was reserved as 1.29 until 30 November. ADR-0278 d9 (win's ruling under `collab/RESERVATIONS.md`, his to strike). State: in work (`basics/fades-format-on`).
- The fade system's marker triggers carry no minimum-reader stamp, so a 1.23 build still deletes tracks and edits quickly in a 1.24 song; the essential marker still refuses a build without the fade code. ADR-0278 d16. State: in work (land/basics-1201a).
- An idle hosted plug-in sleeps only after its output has been silent for 30 seconds; its open window, and an instrument on a selected or armed track, keep it awake; the first block wakes it. ADR-0278 d17 (amends ADR-0043 d2). State: in work (land/basics-1201a).

## Warp and stretch

- Warp is off by default: a file brought in from outside ADI lands unwarped, even with the Browser's sync on; ADI still analyses it behind (tempo, key, transients). ADR-0273 d13, ADR-0132 d6, ADR-0203 d12. State: in work (stretcher seat).
- A file dragged from ADI's Browser with the Browser's sync on lands as it was heard; with sync off, unwarped. ADR-0273 d13, ADR-0254 d17, ADR-0261 d16. State: planned (TM-MD-06).
- Switching Warp on for a clip brings it to the song's tempo and pitch at once. ADR-0273 d13. State: in work.
- Every drop arrives clean whatever its length, except a drop from ADI's Browser with its Sync on, which lands as heard; Live's short-sample result comes when Warp is switched on. ADR-0214 d1, d2, narrowed by ADR-0254 d17. State: built (d1); planned (TM-WT-05).
- Loop/Warp Short Samples offers Live's four choices. ADR-0214 d3. State: built.
- The warp modes are Live's six, by Live's names, each with one line saying what it is for. ADR-0273 d14. State: in work.
- The stretcher's last round of work, with which stretched clips follow tempo changes while they play, comes over with the five pieces of the old work, in step 5 of `docs/ROAD.md`, not with Session View's saving part (the lead's reading, his to strike); long clips in Complex still have trouble at tempo changes. ADR-0317 d5 as amended by ADR-0318 d1. State: planned (TM-WT-04).
- Switching Warp on gives the mode of the Default Warp Mode setting, Beats out of the box, as Live; no mode is picked by analysis. ADR-0273 d14. State: in work.
- Beats keeps Live's three ways of filling after a hit and gains a fourth: the hit's own tail carried on. ADR-0273 d14. State: in work.
- Re-Pitch gains a labelled variant that holds the song's key. ADR-0273 d14. State: in work.
- Formants are offered only where a mode shifts pitch; transpose, key and the Pitch Editor's changes are one pitch pass. ADR-0273 d14. State: in work.
- ADI's modes are compared with Live's by measurement and by ear, Re-Pitch first. ADR-0273 d14. State: in work (ADI side); the renders from Live have no owner.
- Each warp mode has a named engine; Re-Pitch runs on a resampler. ADR-0188 d2. State: built (offline); planned (TM-WT-03, TM-WT-04) for real time.
- A built-in open time-stretch engine (Rubber Band) does warping and pitch shifting; no proprietary engines. ADR-0061 d1. State: built.
- A second engine (Bungee) gives scrubbing, varispeed, tape stop and playing backwards through zero. ADR-0061 d1. State: planned (TM-WT-11).
- Warp markers are detected as Live's Auto-Warp, with one onset and beat analyser chosen by a benchmark. ADR-0132 d7, ADR-0226. State: planned (TM-WT-01).
- Audio Alignment as Cubase's, on warp markers, at P2. ADR-0176 d1 to d7. State: planned (TM-WT-08).

## Audio files

- Each song has its own folder; recordings go under Samples/Recorded. ADR-0258 d1, d2. State: built.
- An imported file is copied into the song by default, with "use in place" as the choice. ADR-0271 d2, confirmed by ADR-0272 d2. State: planned (PD-17); main still defaults to "never".
- One copy of each file per song, found by its content; frozen and bounced audio are kept files. ADR-0271 d3, d4. State: planned (PD-18, TM-FC-06).
- Audio and video are referenced, never embedded in the project file; the same file dropped twenty times is one file. ADR-0005 d1, ADR-0127 d1, d2, ADR-0136 d1. State: built.
- A file moved to the trash leaves only when the user empties the trash; a purge by age exists as a setting, off by default. ADR-0271 d1. State: planned (PD-16).
- The trash inside a song is a hidden folder named `.adi-trash`; ADI's own window for it is still to be built; the lead's reading, his to strike: on Windows ADI also sets the hidden mark. ADR-0317 d14 (names ADR-0271 d8's folder). State: planned (PD-16).
- Redo goes on when a sound file was changed outside ADI: the song is as it was, and the changed file is shown as missing. ADR-0317 d13 (completes ADR-0271 d11). State: planned (HI-05).
- There is no "Create Analysis Files" switch: analysis files are always kept in ADI's own folder, never beside the samples. ADR-0317 d12, ADR-0125 R-16, ADR-0203 d18. State: built.
- The song's audio files (sounds copied into the song, its trash, the check of a packed song) are the first piece of the old work after the move; the samples copied into their song, with the choice to leave them, come earlier, in the groundwork and before the move. ADR-0317 d2, ADR-0318 d3. State: planned (PD-02, PD-16 to PD-18, HI-05, TM-FC-03, TM-FC-06).
- One rule for Undo and for removing files: a file is kept while the present state, a snapshot or a reachable branch needs it. ADR-0271 d8. State: planned (HI-05, PD-16).
- A timed backup keeps the audio it refers to out of the song's trash until that backup itself expires. ADR-0278 d3 (adds to ADR-0271 d8; AWAITING row 44, point 1). State: planned (PD-16; the audio-files queue); SC-157.
- A background job holds the files it reads for as long as it runs. ADR-0271 d10. State: in work (export safety chain).
- A song moves as a package that carries the files Undo needs. ADR-0271 d6, ADR-0272 d3. State: planned (PD-02).
- A moved file is found again by its content, not by guessing its name: only a verified hash finds it, and a match by name and size may be offered but is never applied by itself. ADR-0005 d1, ADR-0271 d11. State: planned (TM-MD-03).
- A sample changed outside ADI plays its new content, with a notice. ADR-0258 d13. State: planned (TM-MD-03).
- Every common format imports through one decoder into a cache keyed by content; FLAC, AIFF, MP3 and Ogg decode today. ADR-0132 d3, d4, ADR-0156 d1. State: built (the five formats); planned (TM-MD-01, TM-MD-05).
- Other formats come through FFmpeg, and the cache gets a Cleanup button. ADR-0156 (open items). State: planned (TM-MD-01, TM-MD-02, TM-MD-05).
- MP4, M4A, MOV and ALAC import gaplessly, and play before decoding finishes; AAC decodes. ADR-0218, ADR-0191 d4. State: planned (TM-MD-01, TM-MD-02).
- Every requested file type is P1; one analysed folder; a 20 GB cache; 44.1 kHz is the default rate. ADR-0203 d18. State: built (defaults); planned (TM-MD-01 to TM-MD-05).
- Project and device rates run from 44.1 to 768 kHz; lower-rate files are converted up; clips play from disk at any rate, converted off the audio thread. ADR-0157 d1, ADR-0151 d7. State: built.
- High rates are checked on the director's own interface. ADR-0157 d4. State: deferred (AWAITING row 4).
- Live's external sample editor opens the file in place by default; editing a copy is ADI's option. ADR-0206 d6. State: built.
- Live's video clips and Video Window at P2. ADR-0207 d3, which stands (ADR-0275 d7), first placed in ADR-0206 d4, whose bridge ADR-0234 d1 cancelled (ADR-0234 kept only ADR-0206 d6). State: planned (PLAN Â§2, the table of P2 and P3 rulings).
- Frozen and bounced audio are never evicted; a frozen track plays where its plug-in is missing; a render's recipe key is no licence to delete one; only what can always be made again (decoded audio, analysis, overviews) may be evicted. ADR-0271 d4. State: planned (TM-FC-06).

## Recording and takes

- Playing from the computer keyboard, MIDI recording and automation recording come first. ADR-0256 d1. State: built.
- Recordings are 32-bit float WAV, turned RF64 past 4 GiB, with bext and iXML. ADR-0132 d1, d2. State: built.
- A take is recorded at the device's rate. ADR-0271 d5. State: planned (CT-09).
- A take shows its waveform as it records. ADR-0257 d3. State: built.
- Before recording ADI checks free space; a gap is written into the take rather than lost. ADR-0271 d13. State: in work (recording chain).
- An interrupted recording comes back at the next launch. ADR-0250 d1. State: built (SC-250, #859: audio takes; SC-680: MIDI takes, alone or beside audio, persisted to the take's recovery folder and recovered as one Undo step).
- A recorded take follows the tempo. ADR-0258 d11. State: planned (SC-248).
- MIDI is recorded in a loop as Live does, each pass adding notes. ADR-0272 d4. State: in work (built on `basics/midi-chain`, not yet landed).
- Take lanes as Live 12's: the main lane on top, a lane per take, Insert Take Lane both ways; one main lane plays and comps are copies. ADR-0225, ADR-0247 d1. State: in work (takes chain).
- Take lanes come right after the basics, with swipe comping on day one. ADR-0258 d14, ADR-0269 d4. State: in work (takes chain); PLAN still shows CT-01 to CT-05 at M6.
- Marks of keep, maybe and skip on takes wait for the instruments-from-material goal. ADR-0269 d6. State: deferred (DF-W69).
- A Rec-Q switch on each MIDI track; quantizing is its own Undo step. ADR-0132 d8. State: planned (SC-227).
- Record Quantization offers Live's nine choices, with the 1/8 and 1/16 triplets and "with triplets", in Rec-Q and the Settings default (still 1/16); the menu in Live's words, the track header in its short labels; a "with triplets" choice moves a note to the nearest straight or triplet line its take allows, a tie to the later line, through one helper for linear takes and loop passes; the triplet part is a table of its own staged under 1.32, and an older build records on the straight grid; the table takes its number when it lands (ADR-0318 d12). ADR-0286 d1 to d8 (the format is the lead's call, his to strike); while the step is staged the menu and the Settings chooser hide the triplet choices, Settings shows the menu's words, and the fourth limit of the degrade is reworded: ADR-0290 d1 to d5. State: on main, switched off (#915); the switch-on waits for its format step (ADR-0290 d6, DF-E136).
- Capture: MIDI is always listening; audio keeps a ring per armed or monitored input, 30 seconds by default and up to 600 by its setting. ADR-0132 d9, ADR-0125 R-19, ADR-0254 d15. State: built (MIDI capture); planned (CT-06).
- Keep Monitoring Latency in recorded audio, as Live. ADR-0132 d10. State: planned (MX-09).
- A delay-compensation threshold when recording, off by default as Live, 10 ms when on; with it, Live's Reduced Latency When Monitoring. ADR-0125 R-12, ADR-0203 d4, d21. State: planned (SC-08).
- System audio (the desktop, or one application) is an input on any track, with no third-party cable. ADR-0106 d1, d2. State: planned (MX-17); deferred (DF-E84).
- Recording from a physical input is not yet proved. ADR-0256 d4. State: deferred (DF-W46).
- The Jam: three templates, a Mark command with a riff list, rule-made grooves, Cue backing. ADR-0260 d1 to d5. State: deferred (DF-W60).
- Day one of take lanes: every pass of an audio loop recording is kept as its own aligned lane; one click makes a whole pass the take; a range dragged or swiped on a lane goes into the comp; a lane and the comp can each be heard alone; the choice of takes is saved in the project and is not in Undo; a take a lane refers to counts as used media. ADR-0269 d4 (its comp-edge fades replaced by ADR-0272 d1, its MIDI clause by ADR-0272 d4). State: planned (CT-02); in work (takes chain).
- Renders are at the project's rate; a take converts for playback and in renders; samples that clipped at the input are marked. ADR-0271 d5. State: planned (CT-09).
- A take never loses audio silently. ADR-0266 d6. State: built in part (SC-254, #807); planned (CT-09).
- ADI never silently discards committed audio, says what it could not recover, and states the longest loss after a crash as a number. ADR-0271 d14. State: planned in part (PD-06, CT-09); deferred (DF-E100) for the longest loss stated as a number.
- On a new audio track Keep Latency is greyed while monitoring is Off and lights at Auto or In; both kinds of track start with it on, as Live 12. ADR-0300 d1, d2. State: built (#947).
- A take goes on through a loss of input of unknown length: in the same clip, placed at the engine's position by the callbacks' frames, the lost span silent and shown with ADR-0271 d13's gap mark; it stops only when the driver reports the device gone or the stream stopped. ADR-0307 d1 to d6. State: built (#970).
- The Loopback input's setting is hidden in Settings until it is wired, and the row stays the engine's. ADR-0310 d5. State: deferred (DF-E84); the hiding is built (#985).

## Editing and arrangement

- The research check's sixteen choices: Live's way for deleting a range of automation, audio dropped on an empty MIDI track, a plug-in's saved default, the Undo History's place and its labels, Rectangular dither's width, Export's starting dither, Flatten, Create Fades on Clip Edges when switched on, take lane names, the No Output entry and new track colours; different on purpose: Shifter reports its delay, a long sample loads into OneShot looped but unwarped, the window never grows past the screen, and a feedback loop between returns is allowed one block late. ADR-0283 d1 to d16 (amends ADR-0217 d3, ADR-0268 d2, ADR-0247 d9, ADR-0211 d2). State: planned (SC-521, SC-525, SC-533 to SC-535, SC-537, SC-545, SC-564, SC-567, SC-603, SC-609, SC-619, SC-628, SC-649, SC-655, SC-662).

- A clip selected as a clip is its own colour, brighter, with a thin bright outline (sheet fades-1); a time selection over a clip keeps the selection colour behind its contents. ADR-0281 d1 (his answer). State: built.

- A clip is picked as a clip, and dragged, by its title bar or the top of its body: the taller of the bar and about 18 % of the clip (his "15-20% of the top"), always leaving room below for a time selection; in Automation Mode and on a clip showing its volume curve, only the bar. ADR-0285 d4 (adds to ADR-0280 d6, ADR-0281 d1). State: built (#870, #874).

- After a clip is selected Play starts as Live's does: a clip picked as a whole (by its title bar or the top of its body) plays from its start; a click lower in the clip starts there. ADR-0280 d6, ADR-0285 d4. State: built (#870, #874; SC-508).

- Clips are drawn as Live 12 draws them. ADR-0245 d7. State: built.
- A click in a clip's body places the insert marker, below the top of the body that picks the clip. ADR-0258 d12 as narrowed by ADR-0285 d4. State: built.
- Moving or pasting a clip over another replaces the covered material, as Live. ADR-0217 d1. State: built.
- Delete Overlaps: with it off, a clip moved onto another keeps the overlap. ADR-0255 d9. State: deferred (DF-E17).
- Paste refuses a MIDI clip on an audio track and an audio clip on a MIDI track, as Live. ADR-0255 d7. State: built.
- One track holding audio and MIDI clips together (the Bitwig model) is a later addition at P2; until it is built a track behaves as Live's and Paste refuses across kinds; ADR-0045 d1 stands as the rule of the stored format. ADR-0275 d6, ADR-0045 d1, ADR-0255 d7 (c). State: planned (PLAN Â§2, the table of P2 and P3 rulings).
- Loop as Live's; Ctrl/Cmd+L takes the selection. ADR-0265 d6. State: built.
- A double-click under the tracks adds a track, asking the kind once. ADR-0265 d5. State: deferred (DF-W64).
- A clip that does not loop stops at the end of its audio. ADR-0266 d3. State: planned (SC-476).
- Slip the audio inside a clip without moving its edges, with Live's modifier (Ctrl+Shift-drag; Shift+Option on macOS), unwarped audio included. ADR-0115 d2 as amended by ADR-0217. State: planned (ED-05).
- Ripple editing is one visible switch: Off, Per track, All tracks. ADR-0217 d4. State: planned (ED-07).
- Live 12's navigation and zoom gestures are the checklist. ADR-0129. State: planned (ED rows); pinch zoom in the Note Editor planned (SC-451).
- Auto-zoom, as Bitwig 6: Shift+Z, or the button beside H and W, draws the selected track or automation lane at the zoom size and every other at its own height; resizing it sets the size for the next; kept with the window, no step of Undo; a switch he turns on, so ADR-0280 d4's "no automatic zoom" is not crossed (the seat's reading). It replaces Use Large Track Height, his button of 28 October. ADR-0285 d1. State: built (#870, #874).
- No arrow over the lanes when more tracks lie below; the scroll bar shows it, as in Live. ADR-0285 d2 (replaces SC-91's sign). State: built (#870).
- On macOS, Control and the scroll wheel zoom time at the pointer, like a pinch; Cmd and the wheel keep Live's zoom around the selection. ADR-0278 d13 (adds to ADR-0203 d7). State: in work (`basics/navigation-chain`; SC-490); a reading in Live owed (DF-W75).
- Resetting a control is Live's: Delete or a double-click; Shift while dragging is a fixed finer resolution; a value is typed in the control's units; his addition: Ctrl+click on Windows and Cmd+click on macOS also reset, and on a Mac Ctrl+click stays the context menu. It holds for every value control. ADR-0278 d11. State: in work (`basics/navigation-chain`; SC-82, SC-289, SC-496).
- The Overview gets edge handles, an addition built after parity. ADR-0129 d2. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Linked clips at P2, shipped together with Make Unique and Select all similar. ADR-0160 d1, d2. State: planned (ED-14).
- View filters with View Selected, a banner and Clear Filter; a filter may match clips; named filters work on the timeline and the mixer. ADR-0112 d2, ADR-0257 d4, d5. State: planned (WIN-12).
- The Throw writes an effect's opening over a time range. It opens at once and closes softly, up to 0 dB on a send and 100 % on a mix; the lead's reading, his to strike: 20 ms on a send, 250 ms on a mix. ADR-0254 d3, ADR-0317 d9. State: planned (after the move; AU-10).
- Live's Edit Info Text, separate from remarks. ADR-0228. State: planned (RE-03).
- MIDI Learn on an automation lane's header, at P2. ADR-0195 d3. State: planned (AU-09).
- Cubase's editing switches as settings. ADR-0125 R-21. State: planned (SC-08).
- Modifier presets for Live, Cubase and Bitwig. ADR-0125 R-22. State: planned (SC-08).
- The agent's view operations change what the window shows, not the project: no changeset and no undo step; allowed from the Propose tier, logged, the banner names who set the filter, and one command clears it. ADR-0257 d6, ADR-0112 d3. State: planned (AGT-13).

## MIDI and notes

- Grooves and swing on clips are Live's Groove Pool: a pool in the song, a groove heard while it is on the clip, Commit Groove, a groove taken from a clip, one global amount, Live's groove files; it stays at P2 by the director's word. ADR-0277 d1, d2, ADR-0203 d7. State: planned (MI-05; SC-228, SC-240).
- Beside the Groove Pool, later: a limit on how far a groove moves a note, a safe range near the grid, a timed stretch of selected notes with a speed-up or slow-down, and Strum. ADR-0277 d3. State: planned (MI-05 for the two groove settings); deferred (DF-W15 for the two note tools).
- A MIDI track with no instrument is silent, as Live. ADR-0258 d17, ADR-0273 d12. State: built.
- Every tuplet from 2 to 16 and every 128th note is stored exactly. ADR-0004 d1. State: built.
- MPE and MPE+ at full resolution, end to end. ADR-0054 d1, d2. State: built.
- A thinned expression recording says that it was thinned. ADR-0054 d3. State: planned (AU-03).
- MIDI clips play instruments with sustained notes chased and released at every loop, locate and edit; chasing is the Chase MIDI Notes switch, on by default. ADR-0155 d3, ADR-0203 d21. State: built.
- Stored note expression, probability and ties are to play; until then such a clip is reported as a problem, probability plays at 100 % and ties as separate notes. ADR-0155 d4, ADR-0241 d3, d4. State: planned (MI-08, MI-09).
- Per-note gain and pan curves, edited in the MPE tab. ADR-0241 d3. State: deferred (DF-W12).
- Bitwig's repeats, occurrence and recurrence are taken as note properties, at P2. ADR-0241 d4. State: deferred (DF-W14); PLAN MI-07 and MI-09 still reject them and are to be reworded.
- Live's MIDI Tools (Transform and Generate). ADR-0169 d7 as closed by ADR-0203 d7. State: planned (MI-07).
- Chase controllers, pitch bend and program change, with a Chase MIDI Notes switch, on by default. ADR-0125 R-15, ADR-0203 d21. State: planned (SC-232).
- Play-Q holds live notes to the next grid line, with late forgiveness and an amber header. ADR-0133 d4. State: planned (SC-227).
- Several tracks' waveforms and notes shown together in one editor, opt-in; editing several clips together is built now, not later. ADR-0047 d2, ADR-0242 d5. State: planned (MI-03).
- Scale-aware editing covers every scale, Arabic and microtonal included, over a tuning system stored in four tables. ADR-0103 d1, ADR-0178. State: built.
- Scale Mode and tunings at P1. ADR-0203 d7. State: planned (TU-01, MI-06).
- The note editor draws the tuning's own degrees and names notes in the tuning. ADR-0103 d2. State: planned (TU-03, MI-06).
- A microtonal note plays as per-note pitch, or through MTS or bend for plug-ins without it. ADR-0103 d3. State: planned (TU-04).
- ADI ships Live's modes, the standard maqamat as Scala files, 24-TET and 53-TET. ADR-0103 d4. State: planned (TU-01).
- Every tuning source Live accepts is accepted and re-exported byte for byte. ADR-0227. State: planned (TU-01 to TU-03).
- No standard notation or score editor. ADR-0103 d5. State: decided (a refusal).
- Step input exactly Live's, Humanize and Randomize as Live's two controls, and MIDI file import and export exactly Live's with no options box, all at P2; 128 held notes per track. ADR-0203 d7. State: built (the 128 held notes per track); planned (MI-03, MI-05, TM-IC-02).
- Velocity Shaper and Euclidean are built and keep no settings in the song, as Live 12, whose tools' settings are shared and lost on a restart (schema minor 1.40 released); tools a user installs and the user's own chord banks are postponed, their format a question for the director. ADR-0297 d1 to d3. State: built (#950, #986); deferred (DF-E144) for user tools and chord banks.
- Consolidate keeps the MIDI clips' Bank, Sub-Bank and Program when every source holds the same values, and is refused when they differ. ADR-0299 d1, d2. State: built (#944), staged under 1.33. *[2 January 2027: step 1.33 is switched on, on `claude-work/schema-1.33-midi-program`.]*
- A tuning loaded from the Browser goes onto the key active at the insertion point; the keyboard map waits for TU-02, with no schema minor. ADR-0304 d1, d2. State: on main (#1004; SC-241); a file with a keyboard map or a shifted reference is refused until TU-02.
- A note's chance and its velocity deviation are built as Live 12 has them, the Chance lane and the velocity range included; the deviation sits in a side table staged under 1.45. ADR-0305 d1, d2 (the lead's call under ADR-0203 d1, where DF-E142 had waited for the director). State: chance and its lane on main (#1004; SC-230); velocity deviation and the note groups on main but staged under 1.45, not yet in ordinary songs (DF-E154).
- With Scale Mode on, a new clip takes the Control Bar's scale where no key event covers it, as Live 12; under a key event the key map governs, and the clip gets no local scale and keeps its tuning; nothing visible changes. ADR-0308 d1 to d3. State: built (#973), staged under 1.39; what the Control Bar shows over a key event is deferred (DF-W84).

## Clip View

- The Clip View and its note editor are Live 12's, in ADI's look, as pictured. ADR-0240 d1, d2. State: built.
- Several clips edited together, each in its own colour. ADR-0242 d5. State: built.
- Clicking a background note switches editing to its clip; FL Studio's gesture is an optional preset. ADR-0160 d3. State: planned (MI-03).
- Pitch editing of audio is P1, after warp markers, with Reason's drift and transition. ADR-0241 d1, ADR-0242 d2. State: deferred (DF-W13); its plan card is still owed.
- Four of Cubase's note tools: line tools, chord editing, trim and lengths, selection handles. ADR-0241 d2. State: deferred (DF-W11).
- The lead's picks from the candidate list are taken (note colours, a quantize panel and more); the rest are taken if none impairs a Live function. ADR-0242 d1, d4. State: deferred (DF-W15, DF-W16).
- No slide notes and no drum-map editor; Live's drum editing stays. ADR-0242 d3. State: decided (a refusal).
- The note editor undocks into a window of its own for a second screen. ADR-0063. State: planned (WIN-13).

## Session View

- Three main views, each a window of its own: LIVE (Session View), ARRANGEMENT and MIX VIEW, with the same three cards at the top of all three, LIVE to the left of ARRANGEMENT; inside LIVE a card switches to the Cubase-style full mixer, and LIVE remembers the last one shown. Replaces ADR-0269 d2 (the two-button switch at the top right of the tracks) and the part of ADR-0273 d23 and ADR-0203 d6 that put Session View in the centre of the main window; win's reading, his to strike: Tab and F3 keep their jobs from ADR-0203 d6 and move between the LIVE and ARRANGEMENT windows. ADR-0280 d1. State: deferred (DF-W76), after the plug-ins and the Mix View (ADR-0280 d2).

- Session View is back, inside ADI, as the LIVE window of the line above; F3 shows it and Tab switches between it and the Arrangement, as Live's Tab does. ADR-0101 d1, ADR-0117 §1, ADR-0203 d6, d10, ADR-0273 d23 (replace ADR-0037's removal), amended by ADR-0280 d1. State: deferred (DF-W76) for the window; planned (TM-SV-05, whose text still puts it in the centre of the main window); in work (session window chain, held).
- A Cubase-style MixConsole view sits inside the Session View; a card inside LIVE switches to it, and LIVE remembers which of the two was shown last. ADR-0101 d3, ADR-0117 §1, ADR-0273 d23, ADR-0280 d1 (a card in place of its button). State: deferred (DF-W76); planned (TM-SV-05; its priority reads P3 in the plan and P2 elsewhere).
- Its sheet is agreed for now; win redraws it as the LIVE window's sheet, with F3 and the MixConsole view, before the LIVE window is built. ADR-0269 d1, ADR-0273 d23, ADR-0280 d1, d2. State: deferred (DF-W76).
- Session clips mirror Live's scenes, slots and launch settings. ADR-0101 d2, ADR-0117 §2. State: in work (session seat).
- Session View's saving part takes the next step of the stored format, minor 1.25, after the fade system's 1.24; it comes before its window and before ADI's move, on a branch of its own, fitted to the main of the day. ADR-0272 d8, ADR-0278 d9, ADR-0317 d2, ADR-0318 d3, d12. State: planned (TM-SV-02); deferred (DF-E154); the seat's chain still numbers it 1.24 and renumbers when it comes up to main.
- Session View is the fifth piece of the old work after the move, except its saving part (the line above); its window is drawn again as the LIVE window. ADR-0317 d2 (amends ADR-0272 d8), ADR-0318 d12, ADR-0280 d1. State: planned (TM-SV-02 to TM-SV-05); deferred (DF-W76).
- Session View is P2, with the crossfader. ADR-0203 d10. State: planned (TM-SV-01 to TM-SV-05, MX-15); the seats are already on it.
- There is no separate performance application; the Session View stays inside ADI. ADR-0190 d1, d2 (replaces ADR-0105 d3). State: built.

## Browser

- A preview of a MIDI file from the Browser is heard through Cue Out; the switch that plays the preview through the selected track stands beside it. ADR-0317 d9, ADR-0254 d16. State: planned (MX-40).
- A library clip (a clip dragged into the Browser to keep) is an ordinary ADI project holding one track with one clip, its settings, envelopes, the track's devices and its media, named `<name>.clip.adi`; no new field, marker, format or minor; it opens as a project; dropped on a track it brings the clip and its devices as Live's Live Clip; its media travels in its own folder; a double-click in the Browser inserts it and File > Open opens it as a project; a Return track and Main are refused with a status line. ADR-0295 d1 to d5, ADR-0303 d1 to d3. State: built (#960, #961).
- The sample library is app-wide and searchable with no project open. ADR-0104 d1. State: built.
- Samples audition with no project open. ADR-0104 d2. State: deferred (DF-E82).
- With no project open, actions that need one are greyed with the reason shown. ADR-0104 d4. State: planned (WIN-06).
- There is no AI tab and no second box for prompts in the Browser: its search bar asks the agent while the AI label is chosen and searches under every other label; a marker's prompt, the Export page's sentence and Settings' Find still send through the same agent. ADR-0257 d12, ADR-0261 d1, d9. State: built.
- AI is a label at the foot of Categories that turns the Browser into AI mode, shown only while an agent can answer. ADR-0261 d1. State: deferred (DF-W61); in work (agent chain, held).
- Choosing AI widens the column; a proposed change is read in a floating window; the Mix View calls the agent through the floating search. ADR-0262 d1 to d3. State: deferred (DF-W61).
- The floating search opens on Ctrl/Cmd+P with four buttons, Samples first, and no prefixes; it is the quick way, the Browser the deep one. ADR-0104 d3 as amended by ADR-0203 d6, ADR-0261 d5, ADR-0262 d4. State: deferred (DF-W61); planned (WIN-06).
- The Browser filters by what a sound measures, in one filter panel. ADR-0261 d10. State: deferred (DF-R3).
- The preview row is hidden until it is needed; one preview player. ADR-0261 d13, d14. State: built (d13); planned (SC-123).
- Preview through the selected track is a switch, off by default. ADR-0254 d16. State: in work (suite S2 chain; MX-40).
- The Info box is part of the Browser's column. ADR-0261 d17. State: built.
- Tags, BPM and ratings travel by file content and survive a drive moving between systems. ADR-0145 d11. State: built.
- Library tags, ratings and collections export and import as JSON, keyed by each file's content hash. ADR-0134 d11, ADR-0145 d11. State: built in the library index for tags and ratings (`library/index.cpp` exportJson and importJson, keyed by the BLAKE3 hash; `test_library.cpp`); the index holds no collections, and no command in the window reaches it.
- ADI ships a small set of its own sounds. ADR-0258 d10. State: built.
- A device's presets are found at the device, in a floating list, with a button to the Browser. ADR-0267 d7. State: planned (DEV-36).
- A device preset is a file in the User Library. ADR-0258 d18. State: built.
- Nothing is sent by a slip: only Enter sends, and only while the bar asks; each mode keeps its own text; Ctrl+F lands in search under All; the remembered label is never AI; Hot-Swap returns the bar to search; no search calls a model. ADR-0261 d4. State: deferred (DF-R3).
- One search: one query service over the one index for the Browser and the floating search, every word matched on its own as Live; a sample's row shows length, tempo and key. ADR-0261 d12. State: planned (TM-MD-10).
- One classifier answers "loop or one-shot", read by the filter, by Warp and by the preview's looping. ADR-0261 d11. State: planned (TM-MD-10).
- A label is hidden until its feature is built; AI is the last entry of Categories; ADI's starter sounds list under Drums and Samples, and Sounds holds presets. ADR-0261 d18 (corrects ADR-0258 d10). State: built (SC-127, SC-128, #830); planned (TM-MD-10).
- Similarity Search and Similar Sample Swapping are Live 12's, built on measured descriptors with no model; Fits is one more scorer on the same index. ADR-0254 d12. State: planned (TM-MD-07, TM-MD-08).

## Effects

- Every Live device ADI carries is measured against Live and cloned as his plug-ins were; every generic grid of dials gets a sheet; it starts in the groundwork, with Shifter and Redux first. ADR-0280 d7, ADR-0318 d3. State: deferred (DF-E119); planned (SC-509 to SC-512).
- The EQ's slope from a small button with a menu of slope pictures; Color Cab's impulses from a Browser generator and the library. ADR-0280 d8. State: deferred (DF-W78, DF-E118).

- The EQ on a track is Live's EQ Eight, laid out as Live's; the director's own EQ comes through the Mix View. ADR-0266 d5. State: planned (SC-454, SC-455).
- The EQ device is named EQ. ADR-0267 d4. State: planned (DEV-36).
- Live's effects as native devices: twenty-five first versions come in as the fourth piece of the old work after the move, and each is then compared with Live. ADR-0255 d4, ADR-0272 d9, ADR-0317 d2, ADR-0280 d7. State: planned (DEV-22, DF-E119).
- Names of devices: every name stays as it stands in ADI today. Live's devices keep Live's names, the few special ones too, and the two names he chose himself, OneShot and EQ, stay as well; no list of new names is made. ADR-0318 d7 (withdraws ADR-0317 d6; ADR-0249 d11 stands in full; answers ADR-0284 d5 on device names; ADR-0093 d4 and ADR-0169 d5 do not reach these names). State: built.
- The reader for Live's patch-based devices (the patch-device reader) opens simple devices, not locked ones: work on it begins on 3 May 2027 at the latest, the goal is a first version by 30 June 2027, and until then it waits in the archive. ADR-0318 d10 (amends ADR-0317 d16). State: deferred (DF-E156); planned (DEV-16).
- Beat Repeat is the first device for the director's glitch racks. ADR-0249 d7. State: planned (DEV-22).
- All fourteen of Live's MIDI effects as native devices; their randomness varies by default, with a switch to repeat it. ADR-0169 d1 as amended by ADR-0203 d7 (replaces ADR-0169 d3). State: planned (DEV-19).
- Reverb and Delay gain a Duck control, off by default: a small group at the right edge of the device, after Dry/Wet. ADR-0254 d6, ADR-0317 d9. State: planned (after the move; DEV-33).
- Multiband Dynamics keeps its strip for dragging band edges. ADR-0267 d5. State: planned (SC-455).
- One Auto Filter cuts lows and highs at once (Low + High). ADR-0267 d6. State: planned (SC-480).
- Every track can carry one Transition line, owned by the track, for filter moves and risers: the first point drawn puts a visible Transition device at the end of the chain, movable anywhere; zero in the middle does nothing and takes the device out of the path bit for bit; the default is a DJ filter on SC-480's low and high cutoffs; the device is a rack of ADI's devices and hosted plug-ins with a mapping's own range and side, a riser being a preset; first the DJ filter alone; named Transition; a user default can be saved; where it is drawn, tails at zero, its look and Session clips are not decided. ADR-0294 d1 to d10. State: planned (DEV-40), waiting while new features pause.
- Redux and Shifter are in ADI; each is to be measured against Live and matched to it, sound and behaviour first. Today Redux does not act as Live's, and Shifter's range does not work well. ADR-0169 d4, d5; ADR-0280 d7 (widens the parity lists of ADR-0267 to every device); his note with ADR-0283 d13. State: built (the two devices); deferred (DF-E119) and planned (SC-511, SC-512) for the measuring and matching.
- Shifter reports its Pitch mode's half-Window delay, so compensation lines the track up, and changing Window changes the track's delay; Live's Shifter reports none, and that is not copied. ADR-0247 d9 as replaced by ADR-0283 d13. State: planned (SC-603).
- Pd devices first, starting with Shifter, Redux, Delay and Reverb. ADR-0187 d1, ADR-0188 d8. State: built.
- The vocoder is Live's one Vocoder and the frequency shifter is a mode of Shifter, both native devices. ADR-0062, ADR-0169 d4, ADR-0203 d8. State: built.
- A native grid-locked volume shaper. ADR-0062. State: planned (DEV-31).
- Polarity is in Utility, as Live's; the sub-sample fine nudge is an addition at P2, outside Utility, arriving with Audio Alignment. ADR-0062 d5, ADR-0169 d4, ADR-0203 d4, d8. State: built (polarity); planned (TM-WT-08) for the nudge.
- Utility's Channel Mode runs Left, Stereo, Right, Swap, as Live's, with the switch points unchanged; in Left and Right, Width and Mid/Side are greyed and keep their values, with Mono, Bass Mono and the unused phase button; a song's old Utility ref keeps the old order, and a new ref writes an essential marker so older builds refuse the song rather than play it wrongly; one marker rule for every built-in parameter version is owed. ADR-0287 d1 to d7 (amends ADR-0169's Utility row; the format is the lead's call, his to strike). State: planned (SC-607); deferred (DF-E129, DF-E130, DF-E131).
- A built-in device's A and B settings follow Live 12's manual where it speaks (they start equal; copying and presets take the selected one; none on Racks, Max devices or plug-ins; a switch suspends the device's automation); otherwise the two banks live with the open document and are not saved, a switch is one step of Undo that restores the earlier selection, and a reopened song has the saved settings as A and a copy as B; a bank holds the device's whole setting, the state it has loaded included. ADR-0293 d1 to d4, ADR-0298 d1. State: built (#945).
- The limiter detects sample peak and never exceeds its ceiling; the EQ's signs and RMSC's clamp are fixed. ADR-0096 d2 to d4. State: built.
- The limiter's auto-release is not built: ADR-0096 records it only as a gap of the original goal; Live's Limiter comes as a DEV-22 device. ADR-0096, ADR-0249 d7. State: planned (DEV-22).
- A simple DJ Filter device, a clone of a DJ controller's filter knob, beside Auto Filter; its curves come from Mixxx's filter, and it shares the EQ's filter cores and is a pure bypass at centre. ADR-0187 d3, ADR-0188 d8, ADR-0203 d8, ADR-0204 d1. State: planned (DEV-22).
- Chord Comb and Color Cab are built-in Pd devices on compiled-in cores. ADR-0192 d1 to d4. State: built.
- Chord Comb's MIDI mode is built with the devices, at P2. ADR-0204 d5 (closes ADR-0192 d2). State: deferred (DF-W66).
- Devices with no signal reaching them are suspended, and plug-in tails are respected; each device has an "always process" switch. ADR-0043 d1 to d4. State: built.
- A view showing which devices are suspended. ADR-0043 d4. State: planned (PLAN §2, the table of P2 and P3 rulings).
- A device may declare that it can stop processing while its window is hidden. ADR-0040 d2. State: deferred (DF-E101).
- Open-source effect collections ship as CLAP builds of their unchanged upstream code; ZL Equalizer has since left the project. ADR-0166 d1, d2, ADR-0204 d1. State: built.
- Auto gain on level-changing effects; host-side auto gain for any plug-in later. ADR-0166 d8. State: planned (MX-39).
- ADI RMSC, a ring-mod sidechain ducker with its scope. ADR-0166 d9. State: built.
- A native transient shaper on the envelope follower, at P2. ADR-0176 d4. State: planned (PLAN §2, the table of P2 and P3 rulings).
- An OTT-style multiband is cloned in behaviour, and a drum-rack tab with beatbox-to-MIDI comes at P3. ADR-0187 d3. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Real-time neural processing may run inside the program; a guitar suite comes next year. ADR-0186 d1 to d6. State: planned (PLAN §2, the table of P2 and P3 rulings) for the guitar suite.
- Devices spread over the processor's cores; on by default at buffers of 1,024 samples and above, and off below until the 256-sample tail closes, with no further measurement gating it. ADR-0229 d6, ADR-0245 d13, ADR-0248 d6. State: planned (DEV-23).
- Auto Filter has a Low + High type, the eleventh, at the end of its list, with a low and a high cutoff of their own that modulation moves together; an older build refuses a song only when the type is in use; a Type lane that uses it carries a mark of its own and an eleven-step scale, with no schema minor; a preset of this build read one step off by an older build is not a blocker. ADR-0306 d1 to d6. State: built (#996).
- An insert into a song whose version 1 Utility ref has no devices upgrades that ref to version 2 in the same step. ADR-0310 d7. State: built (#979, DF-E129).

## Instruments

- The director's instruments are step 6 of `docs/ROAD.md`, and nothing else waits for them. First ADI-Vital and ADI-Surge: one fixed copy of each, taken once and owned by ADI, never synced upstream, changed and added to as we see fit, with every control open, also what the originals hide, so that ADI's agents can use them fully; no AI sits inside a plug-in, it comes from ADI; a monthly bot checks and reports. Then his own subtractive synthesizer, and perhaps later ADI Prism, his wavetable synthesizer. They get a clean place of their own, not ADI's new repository. ADR-0280 d9 as amended by ADR-0318 d6; ADR-0204 d1. State: deferred (DF-E120).

- OneShot (Live's Simpler under ADI's name), Sampler and Utility, as Live's. ADR-0169 d4, d5. State: built.
- OneShot and Sampler must be at least as good as Live's Simpler and Sampler. ADR-0272 d9. The full versions (OneShot from 41 controls to 83, Sampler with zones) are the second piece of the old work after the move. ADR-0317 d2. State: planned (SC-482, SC-483, DF-R8).
- ADI-Shaper, OneShot and Sampler are measured feature by feature against their models before more is drawn or built. ADR-0267 d8. State: planned (SC-481 to SC-483).
- OneShot is listed in the Browser's Instruments. ADR-0256 d2. State: built.
- An instrument holding a note never sleeps. ADR-0158 d1. State: built.
- MPE+ reaches VST3 instruments by three routes chosen per plug-in, and plain-MIDI plug-ins never get the controller's channel. ADR-0097 d1 to d3. State: built.
- The expression route a plug-in plays with is saved in the project; the machine's registry only proposes it. ADR-0098 §5, ADR-0134 d7, ADR-0149 d3. State: built.
- CLAP instruments get notes in the dialect their note port declares. ADR-0099. State: built.
- Pressure and timbre are tested by ear, with a fixture plug-in in CI. ADR-0100. State: built.
- A sample dropped on a MIDI track becomes an instrument; instruments built from the material at hand are a goal. ADR-0268 d1 to d3. State: planned (SC-474, SC-483, DEV-34) for the first steps; deferred (DF-W69) for the goal.
- One command on an audio clip makes a OneShot from it in one undo step, as Live's own gesture. ADR-0254 d20. State: planned (DEV-34).

## Racks and modulation

- Racks are Live's Racks, spliced into the track's graph. ADR-0249 d1, ADR-0253 d1 (narrows ADR-0060 d1). State: in work (rack branch).
- Racks with macros, as Live's. ADR-0060 as narrowed by ADR-0253. State: planned (DEV-01, DEV-06).
- Racks, macros and modulation belong to step 5 of `docs/ROAD.md` (the lead's reading, his to strike); their place beside the five pieces of the old work is not decided. Before 24 December they were the engine's first rows once its own list was done, behind the basics of the sanity check. ADR-0249 d3 as amended by ADR-0318 d1; ADR-0255 d1, ADR-0257 d1, ADR-0258 d20. State: planned (step R).
- The director's own Live rack presets load read-only, with a report of what was lost. ADR-0249 d2. State: planned (DEV-32).
- The Drum Rack moves up to the racks' step. ADR-0258 d15. State: planned (SC-295); PLAN still shows DEV-04 at P2.
- Macros replicate the director's multimapper device: several sources summed onto one target with a cap. ADR-0203 d15. State: planned (DEV-06).
- The rack macro tables and modulation take their numbers of the file format when they land: the lowest number above the highest one then used. The numbers kept for them before, 1.29 and 1.26, stay empty. ADR-0278 d9 as amended by ADR-0318 d12 (the lead's ruling, his to strike). State: planned (DEV-06, DEV-07; `collab/RESERVATIONS.md`).
- Macros have multi-point curves, several mappings on one target, enables and cross-track targets. ADR-0114 d1 to d5. State: planned (DEV-06, DEV-07).
- Host-side LFOs and envelopes modulate any plug-in parameter, Bitwig-style. ADR-0046. State: planned (DEV-07).
- Modulation beyond Live's comes as an item-by-item list for the director. ADR-0249 d5. State: deferred (DF-E42).
- One modulation evaluator; Arrangement clip envelopes modulate; the director's multimapper file is the test oracle. ADR-0230. State: planned (DEV-06, DEV-07, AU-06).
- A native audio-rate envelope follower as a modulator. ADR-0062 d4. State: planned (DEV-07).
- A native multiband splitter whose bands each host their own plug-ins. ADR-0062 d2, d3. State: planned (DEV-37).
- Touching an automated control overrides its lane until Re-Enable, as Live. ADR-0162 d1. State: built.
- The window shows Re-Enable Automation and the per-parameter re-enable. ADR-0162 d2. State: planned (AU-04).
- Volume, pan and mute automation plays, and a plug-in's parameters follow their lanes. ADR-0164 d1, ADR-0165 d1. State: built.
- Live's rack behaviour: chains run in parallel and are summed; an Instrument Rack has no audio input and consumes notes; notes pass a rack once; a rack switched off stops its children and keeps its delay; Drum Racks and MIDI Effect Racks stay skipped and named until DEV-04 and their merge. ADR-0253 d5 to d7. State: in work (rack branch); planned (DEV-01); deferred (DF-E74) for the MIDI Effect Rack's merge.
- A Mid/Side rack made by one command, after racks play. ADR-0254 d23. State: planned (DEV-35).
- A rack's Auto Select is saved per rack with the song, as Live 12 keeps it with the Set, staged under 1.50; a switch alone is not an edit of the song; a Duplicate straight after a switch carries the switch last held (DF-W89); the fold of the chain strips in the mixer stays view state. ADR-0301 d1 to d4 (d1 replaces the view state ruled on 19 December). State: on main (#959, #1004; SC-305); saving the switch in the song waits for the staged 1.50, and until then it is kept in the window state (DF-E154).
- A drum chain's preset, with its Receive, Play, choke group and returns, is a later job built to a reading of Live 12; until then Save Preset is off for drum chains. ADR-0314 d1, d2. State: built for d2 (#994); decided, nothing carries d1 yet.
- A rack's zone fades follow Live 12's level law, key and velocity fades straight and the chain selector's fade equal power; a song saved before keeps its zones and plays at the new levels. ADR-0316 d1, d2. State: built (#996).

## Pd and modular

- A visual patching tier on vanilla Pd ships with ADI, free. ADR-0035. State: built.
- A Pd parameter is declared with a fixed id and its declared set changes only by an operation; edits in Pd's editor are heard at once and Save writes that operation; it gives native controls. ADR-0177 d1 to d6, ADR-0134 d8, ADR-0215 d1. State: built.
- A range change keeps the real value; a transport object gives bar, beat and ticks. ADR-0188 d3. State: built.
- A Pd patch reports its exact latency and ADI compensates it like any plug-in. ADR-0095. State: built.
- MIDI reaches Pd devices. ADR-0194. State: built.
- Pd externals are compiled in; nothing loads from disk. ADR-0188 d8. State: built.
- Edit in Pd opens vanilla Pd's own editor on the running device, and edits are heard at once; for the Grid it stays as the expert's back door beside ADI's own Grid window (ADR-0279 d1). ADR-0215 d1 (replaces ADR-0145 d8's editor inside ADI, which ADR-0279 reopens for the Grid only). State: planned (DEV-11); PLAN still lists the answered questions Q-K1 to Q-K3 as open.
- A user patch adds no delay when the buffer is a multiple of 64, and one reported block otherwise. ADR-0215 d2. State: planned (DEV-13).
- Editing a built-in device makes a copy named "<Device> (edited)". ADR-0215 d3. State: planned (DEV-12).
- The agent never edits patch text; it proposes, and the user approves in Pd's editor; in the Grid it makes the same edits as the user, through the Grid window's operations. ADR-0035 (open item), ADR-0145 d8, ADR-0215 d4, ADR-0279 d1. State: planned (DEV-10, DEV-11).
- A Pd device, such as the analyser, may open a second, big floating view. ADR-0116 d1 to d4. State: planned (MX-12).
- The device contract is shaped for porting Max for Live devices; a translator, an addition at P2, converts simple devices automatically and hands the others to an AI with a prompt, then checks them. ADR-0040, ADR-0203 d8. State: planned (DEV-16).
- Cables appear only in the Grid, never in the Device View or the Mix View. ADR-0245 d5. State: planned (DEV-15).
- The Grid has its own window inside ADI: a palette of modules, typed cables, each module's help and probes on cables; every cable drawn is one step of Undo; an agent can make the same edits through the same operations; underneath it writes the same Pd patch the device runs, one graph and no copy; Pd's own editor stays as the expert's back door. ADR-0279 d1 ("G = A"; reopens ADR-0215 d1 and ADR-0145 d8 for the Grid only). State: planned (DEV-38, DEV-15); deferred (DF-W73, the first drawing).
- Every Grid device has Thru switches for notes, controller messages and audio; a module's toggle joins it to the note's gate, the note's pitch or the device's phase with no cable; a Grid device is one of three kinds: notes, instrument, effect. ADR-0279 d2 to d4. State: planned (DEV-15, DEV-38).
- Win's readings from an outside panel, his to strike: the patch's author chooses the device's face; one voice is drawn and the host makes the polyphony, with per-voice inputs; each module declares what keeps a voice alive; a cable between types is allowed with a warning and only an impossible one is refused; feedback needs a delay of at least one block, as in Bitwig's Grid, with native kernels for tight loops; every modulation source states its rate; one versioned module description drives the window, the engine, the help and the agent; native kernels only where measured. ADR-0279 d5. State: planned (DEV-15, DEV-14); deferred (DF-E115, the trial of the two voice designs).

## Mix View

- His plug-ins look in the Mix View exactly as their own VST3 and CLAP builds look, in modular sizes; a sleek simplified panel in the device area; the full built-in window from either; it opens at full size at once and nothing grows, moves or resizes under the pointer (withdraws the lens of ADR-0244 d11; amends ADR-0243 d5). ADR-0280 d3, d4. State: deferred (DF-W77), until every plug-in the Mix View uses is finished (ADR-0318 d9).
- The Mix View starts when every plug-in it uses is finished, and nothing of it before that, not even pictures; repairs of what is on main go on. ADR-0318 d9 (ADR-0280 d2, d3). State: deferred (DF-W77, DF-M83).

- F4 opens and closes the Mix View; Ctrl+R stays Rename; the Reference is [REF] and Shift+R, tap to latch, hold to audition. ADR-0209 d9. State: built.
- The Mix View is built into ADI from the source of the director's own plug-ins and never hosts their VST3; a dedicated seat builds it. ADR-0236 d1, d3 (replaces ADR-0212 d4). State: planned (step 4 of `docs/ROAD.md`, ADR-0318 d9); what is on main stays. PLAN still says it waits for his list and is to be corrected.
- One of each function per channel; a second EQ is an ordinary plug-in. ADR-0237 d1. State: built.
- The functions stay ordinary devices, each a movable tab in the track's device area, placed by default at the end of the chain in the order Gate, EQ, Compressor, De-esser, Clip/Limiter. ADR-0236 d2, ADR-0255 d3, ADR-0272 d7. State: built.
- The Mix View's processing sits after the track's devices and before the fader, movable, with no hidden chain. ADR-0269 d3, ADR-0272 d7. State: built.
- The default order of functions is Gate, EQ, Compressor, De-esser, Clip/Limiter. ADR-0255 d3. State: deferred (DF-M28).
- The EQ carries the unmasking; the limiter carries the clipper. ADR-0237 d2. State: built (EQ, limiter); planned (the unmasking, DF-M11: step 4 of `docs/ROAD.md`, ADR-0318 d9).
- A compressor, a de-esser and a gate, each with its own design. ADR-0237 d2. State: deferred (DF-M28).
- Functions are added and removed like Live devices; nothing is on by default; Undo brings one back. ADR-0237 d3. State: built.
- Presets for one function and for a channel's whole set; loading a channel's set replaces its functions as one Undo step. ADR-0237 d4, ADR-0240 d3. State: deferred (DF-M23).
- The Mix View exists for broad changes across all channels at once. ADR-0237 d1. State: planned (MX-50); deferred (DF-M81).
- One Mix View change on many selected channels is relative: each channel moves by the same amount, so the balance is kept; win's reading, his to strike: a value typed in sets that value on every selected channel. ADR-0275 d5 (closes ADR-0240 d4's open point). State: planned (MX-50); DF-M81 closed.
- Hovering a tab shows its information, latency included, in the Info box. ADR-0237 d7. State: planned (MX-47); deferred (DF-M80).
- A Mix View row shows the track's devices folded, with name and on/off. ADR-0237 d8. State: built.
- No channel strip carries a button for a Mix View function. ADR-0243 d2. State: built.
- The Mix View takes the whole window, with no Browser or Device View; only for the agent does the Browser's column slide in over it. ADR-0243 d4, ADR-0244 d10, ADR-0262 d3. State: deferred (DF-M47, DF-M49).
- Its tool panels look like Pro-Q's instance list, the limiter like ADI-L. ADR-0243 d5. State: deferred (DF-M48).
- STACK shows each track's own devices in an instance view, with a slider for how many rows fit; no row grows, moves or resizes under the pointer: ADR-0280 d4 withdraws the lens of ADR-0244 d11 (and, read so, ADR-0212 d2's fisheye, since nothing grows). ADR-0212 d2, ADR-0244 d11, ADR-0280 d4. State: built (STACK, the slider); deferred (DF-M50, DF-W77) for taking the lens out: main's STACK still enlarges the row under the pointer, its Auto Zoom on by default.
- Every chain ends with a "+"; a plug-in is a chip that opens its editor; "Sounding now" is a snapshot filter. ADR-0244 d13 to d15. State: built.
- Focus works on two or more channels with one main, and solos lead into it; Hear What Is Removed and Align Apply as the seat recommended. ADR-0244 d17, ADR-0248 d14, ADR-0247 d8. State: deferred (DF-M54).
- Listening-only tools (the Limiter's Audition, the Clip's Delta and band Solo, and Hear Difference) are never saved or rendered. The lead chose the first three in ADR-0272 d7 and informed the director. Gain Compensation changes the signal level and is saved and rendered. ADR-0269 d3, ADR-0272 d7, ADR-0273 d21. State: built.
- P1 is the shell, STACK and the ★ Reference track; the shell takes the whole window, and no docked or detached form is built until the Window's sheets are agreed. ADR-0209 d11, ADR-0243 d4, ADR-0255 d3. State: built (shell, STACK); planned (MX-29) for the Reference.
- Alt+hold auditions a spot of the reference, and its loudness is matched automatically. ADR-0209 §4. State: planned (MX-29).
- ★ Kick, ★ Bass and ★ Vocal roles and the navigator come at P2; the CASCADE tab, like the other early tabs, now lives inside the pages Stack, Focus and Analysers. ADR-0209 d11, ADR-0244 d10. State: planned (MX-31).
- The kick-to-bass hierarchy ships as a bundled template; Live's default Set stays the default. ADR-0209 d10. State: planned (PD-14, MX-31).
- Quick Kick Sidechain wires the ★ Kick into a target, Pre FX by default. ADR-0209 §3, d11. State: planned (MX-20).
- A band dragged from one channel's EQ onto another on the Stack makes a copy or an inverted copy, ADR-0209 §3's gesture re-homed after the slots went. ADR-0209 §3, Q9, ADR-0254 d23. State: planned (MX-37).
- A one-click Kick and Bass Lab split screen. ADR-0209 §5, Q9. State: planned (MX-31).
- The Reference gets a four-stem split and phone translation, at P2. ADR-0209 §4. State: planned (MX-29).
- The view filter has a Link to Arrangement switch and a searchable track minimap. ADR-0209 §2. State: deferred (DF-M82); besides the entry, only `docs/UI-ARCHITECTURE.md` holds it.
- A soundstage page: pan across, level up. ADR-0254 d5. State: planned (MX-41).
- The Mix View and its analysers use no CPU when not visible. ADR-0237 d6. State: built (in part).
- EQ additions: a sketch fitted with bands, and a band that follows MIDI notes; a band following the pitch of audio waits for a pitch detector; bands on transients or sustain only are deferred. ADR-0254 d9. State: planned (MX-42); deferred (DF-M72, DF-M71).
- Hear Difference on any device extends Hear What Is Removed; Match Output Gain commits auto gain-match for any plug-in. Both sit in the device's menu; the title bar shows Match's number now and gets Hear Difference once its look is agreed. ADR-0254 d23, ADR-0317 d9. State: planned (MX-38, MX-39).
- The Mix View seat's answers: the Enhanced Spectrogram's first version (peak cells, time reassignment), a Scope trigger and up to eight Scope layers, Focus Match Apply writing new bands into the EQ's free slots in one undo step, and no external key. ADR-0255 d3 (a) to (g). State: planned (MX-21, MX-13); deferred (DF-M3).
- The rows show channels that have Mix View tools by default; Clip and Limiter have their own switches, Clip first; EQ, Carve and Focus are separate pages in that order; a suggestion changes nothing until applied. ADR-0240 d4. State: built in part (the rows' default; EQ, Carve and Focus in that order).
- The Mix View's Align keeps its name; Live's Align Delay stays its own device. ADR-0269 d5. State: built.
- The `tracks.role` column stays with the Mix View's work, and no schema minor is taken for it now. ADR-0310 d3. State: deferred (DF-W6).

## Mixer and routing

- A Volume or send automation lane has a floor: a line from its bottom point is straight and heard as drawn; breakpoints are Live's round dots; Live's automation look is the target. ADR-0281 d2 to d4 (the lead's ruling, his to strike). State: built (d2, d3); planned (SC-513 to SC-519).
- The red automation mark is Live's and goes where Live draws it: top left of a knob's ring square, top left corner of buttons, boxes, choosers and numbers, on the tip of the Session mixer's volume handle; SC-557's keeping of the sheet's upper right is struck. ADR-0289 d1 to d4 (the lead's reading under ADR-0281 d4, his to strike). State: planned (SC-554, SC-557, SC-558, SC-656, SC-663, one batch).

- Every track has volume, pan, mute and solo, with Live's pan law by default and 5 ms ramps. ADR-0163 d1 to d4. State: built; the readings against Live deferred (AWAITING row 5).
- A group is a folder and a bus at once, routed automatically, and the user can override it. ADR-0044 d1 to d4, ADR-0065. State: built.
- Returns and sends as Live's; ADI adds sends into any track and a pan on a send. ADR-0203 d3 (replaces ADR-0067 and ADR-0072). State: built (taps); planned (MX-05 to MX-08).
- A track on Ext. Out: a stored channel the device lacks is kept, greyed and silent, not remapped, its meter blue; its sends still feed the returns; an export of Main leaves it out and is not refused; Configure... opens Settings > Audio; grouping keeps it; a mono out is (left + right) x 0.5 to one channel; the first pick starts on the first enabled stereo pair; stored in schema 1.31 with the marker renamed `audio_io`, mono refs refused until SC-615. ADR-0288 d1 to d10, carrying ADR-0283 d11 (No Output removed). State: planned (SC-628; SC-615 for mono).
- Main Out and Cue Out may each be a stereo pair or one mono output, a mono out taking (L + R) x 0.5 on its channel; saved in `cue.controls` as `ext:stereo:L` or `ext:mono:N` and staged with 1.31, old songs' zero-based pair indices still read; with one open channel of Main's pair that channel gets the half-sum now. ADR-0291 d1 to d5. State: built (#939); the mono choices come on with 1.31 (SC-624, SC-629, SC-615).
- A hosted plug-in's separate outputs go to tracks of their own: Audio From takes a plug-in output, saved with the source track, the device instance and the VST3 bus index or CLAP port id; deleting the source track or the device clears it, and Undo brings it back; staged with 1.31. ADR-0292 d1 to d4. State: in work (SC-331, `codex/plugin-outputs` in review).
- A return may live inside a group, summed before the group's devices. ADR-0245 d9, ADR-0265 d4. State: built.
- A send may tap Pre FX, Post FX or Post Mixer. ADR-0245 d10. State: built.
- A new song has no return tracks. ADR-0265 d3. State: built.
- Routing is set from Live's menus; no cables or matrix. ADR-0113 d2. State: built.
- A read-only "who feeds whom" overview, for the user and the agent. ADR-0113 d3. State: planned (PLAN §2, the table of P2 and P3 rulings).
- Up to 64 buses per node, allocated on demand. ADR-0113 d1, ADR-0134 d2. State: planned (MX-16).
- Delay compensation keeps phase aligned across tracks, groups and sidechains. ADR-0058 d1 to d5. State: built.
- No added delay anywhere; a switched-off device keeps its delay; Track Delay in milliseconds; a Delay Compensation switch. ADR-0203 d4. State: built (bypass); planned (MX-04, MX-09, DEV-13).
- A track delay of either sign, placed by delay compensation. ADR-0172 d1 to d4. State: built.
- A plug-in changing its latency never stops or clicks the engine. ADR-0066 d1 to d6, ADR-0079. State: built.
- Automation and MIDI are sample-accurate inside a large block. ADR-0042 d2, d4. State: built.
- Live's precision by default (32-bit processing, 64-bit summing), with a 32/64 switch on the Audio page. ADR-0207 d2. State: built.
- Native console summing on groups and on Main: on or off, eight flavours, drive, level-matched. ADR-0173, ADR-0174, ADR-0203 d14. State: built; the controls in the group header planned (MX-11).
- A Crosstalk option for summing, at P2. ADR-0203 d14. State: planned (PLAN §2, the table of P2 and P3 rulings).
- The Loudness Drive is one gain over every leaf track's input gain, so the mix is heard and exported at any loudness without changing its balance; it engages nothing on the channels; no VCA faders. ADR-0203 d14, as narrowed by ADR-0212 d1. State: planned (DEV-30).
- Auto Gain Stage is one offline command and one Undo, to −18 dBFS RMS. ADR-0195 d4. State: built.
- Monitoring as Live's; Split Stereo Pan; MIDI sync as Live's; no Tempo Follower. ADR-0203 d9. State: planned (MX-02, MX-08, TM-LS-03).
- Output roles: speakers, and headphones or cue. ADR-0125 R-11. State: planned (MX-08).
- No control room in the first cycle; it comes in version 2. ADR-0125 d5. State: planned (MX-18).
- Main or any bus can feed ADI's own virtual audio device, for calls and streaming; it is ADI's own driver, named "ADI Stream Output/Input", and no third-party cable is ever bundled. ADR-0106 d3, d4, ADR-0118 d1, d3, ADR-0190 d3 (the device is ADR-0074's sink node; ADR-0190 d3 renames ADR-0119's endpoints). State: built (unsigned driver package); planned (MX-17).
- Below a measured block size the graph runs on one thread; hosted plug-ins may run on graph workers from 1,024 samples. ADR-0102 d4, ADR-0245 d13, ADR-0248 d6. State: built (workers); planned (DEV-23).
- Solo is exactly Live's: Solo in Place, Exclusive Solo, the Solo/Cue switch, Cue Out and Cue Volume, with the metronome on Cue Out; REAPER's and Cubase's solo extras are options that start off. ADR-0203 d3, d11. State: built in part; planned (MX-07, MX-08).
- The metronome's click is 12 dB louder than before (0.2 to 0.8), with a Metronome level of its own for the click only, from silence to +12 dB; Cue Volume keeps Live's range and still scales cueing and preview; past full scale a soft ceiling with a longer decay at the top lets the whole +12 dB be heard. ADR-0278 d12. State: in work (`basics/navigation-chain`; SC-494, SC-495).
- A return's own sends are off until Enable Send; a return may then feed another return, or itself for feedback; every other routing loop is refused. ADR-0203 d3. State: built; planned (MX-05) for the window.
- When recording, the threshold that bypasses slow plug-ins on armed tracks starts off, as Live; Live's Reduced Latency When Monitoring is added, off by default. ADR-0203 d4, d21. State: built (both settings, off by default); planned (MX-09).
- A return inside a group: Insert Return Track in Group or a drag puts it there; its letters start with the group's initial; every track in the group, at any depth, has its send; one click on a mixed Pre/Post switch sets every send to Post. ADR-0247 d2, ADR-0246 d2, ADR-0248 d6. State: built (DF-W33, #733).
- On the Main track Song Tempo edits the song's own tempo map, with no second store; Global Groove Amount is a lane from 0 to 130 %, read at a note's original tick, with no schema minor. ADR-0296 d1, ADR-0310 d1 (which replaces ADR-0296 d2's greyed entry). State: built for Song Tempo (#967); in work for Global Groove Amount (DF-W83, `codex/groove-lane`, not on main).
- A MIDI track has one MIDI To, as Live 12: a hardware port or another track with a channel; inserting an instrument clears it in the same step, and its commands are refused on a track holding an instrument; a device's MPE zone (lower or upper, 1 to 15 member channels) is saved in the song and carried by presets and copies; staged under 1.47 and 1.48; MIDI From's taps stay with MX-25. ADR-0309 d1 to d6. State: on main (#1004; SC-277, SC-404, SC-406): the hardware port, the clearing and the refusal work in every song; MIDI To another track waits for the staged 1.47 and a device's MPE zone for the staged 1.48 (DF-E154).
- A mixer control's right-click menu holds Live 12's entries first, in Live's order, then ADI's three choices of a send's tap and Copy Parameter Name; an entry whose function is missing is greyed with its reason. ADR-0312 d1 to d3. State: built (#984).

## Analysers and meters

- The Info box's analyser has its own four-way switch, spectrogram by default. ADR-0244 d7, ADR-0257 d12. State: built.
- A double-click on the Info box opens the analysers, never a single click; a single click starts the box's picture again (the building seat's reading, his to strike). ADR-0244 d7 as amended by ADR-0285 d3 (and SC-466's click). State: built (#870, #874); the analysers' own window planned (SC-466).
- Analysers run on Main mostly, boxed in the Info box and on the Mix View's Analysers page, never as device-area tabs. ADR-0237 d5, ADR-0244 d7, d18. State: built.
- The Analysers page shows all analysers, and one page each. ADR-0244 d18. State: built.
- An analyser window follows the current channel and leads to the Mix View on that channel. ADR-0237 d9. State: built (in part); deferred (DF-M25).
- Whether separate standalone analyser applications are also wanted is open with the director. ADR-0237 d9. State: planned (MX-49).
- The analyser is a Pd device with a big window, an EXO tab and a spectrogram, recreated from the director's own spectrum meter. ADR-0040, ADR-0183 d1 to d8. State: built.
- The Mix View's analysers are built from ADI's own analyser and Scope, not as new plug-ins; the old tabs (OVERVIEW, SCOPE & PHASE, SPECTROGRAM) now live in the pages Stack, Focus and Analysers, each analyser looking like its source. ADR-0209 d12, ADR-0244 d4, d10, d18. State: built.
- The scope is s(M)exoscope itself, keeping its images, named Classic Scope. ADR-0244 d5, ADR-0251 d1, d2. State: built.
- The spectrum has three looks: SPAN's, BluPrint's and Live's Spectrum. ADR-0244 d6. State: deferred (DF-M55).
- The filled Spectrum stays as it is; the lines (level, average, peaks, and a line kept to compare) get a page of their own, from a picture the director sees first; the picture waits until the Mix View starts. ADR-0317 d8, ADR-0318 d9 (ADR-0244 d18 stands). State: deferred (DF-M83).
- The meter at the right reads and looks as bx_meter. ADR-0244 d16. State: deferred (DF-M53).
- BluPrint's matcher and tonal-balance guides on the analyser, at P2. ADR-0209 d11, d12. State: deferred (DF-M55).
- One loudness meter behind every LUFS reading; LUFS on Main only. ADR-0219, ADR-0203 d14. State: built.
- A small scope and spectrum in every strip. ADR-0203 d14. State: planned (MX-10, MX-12).
- Scope taps are stamped by when they are heard, with true peak, correlation and best offset. ADR-0175 d1 to d6. State: built.
- A built-in Scope compares any two tracks as heard, with overlay, difference and a one-click delay fix. ADR-0167 d2, ADR-0175. State: planned (MX-13).
- A Scope device for a chain, with freeze, zoom, a cursor readout and a frozen buffer dragged out as a WAV. ADR-0167 d1, d6. State: planned (MX-13).
- The analyser overlays ticked tracks' spectra with masking highlighted. ADR-0195 d5. State: planned (MX-21).
- Four mix-health measures join the Mix Radar: DC and rumble, low end and more. ADR-0254 d8. State: planned (MX-21).
- Meters as ruled in the Settings review. ADR-0125 R-10. State: planned (MX-01, MX-10).
- A performance panel that shows load. ADR-0125 R-24. State: planned (DEV-24, MX-28).
- The mixer strip's held peak is read through one owner per strip, with no change to the look. ADR-0310 d4. State: built (#996, DF-W32).

## Plug-in hosting

- ADI hosts VST3 and CLAP, level with each other; never AU, AUv3 or VST2. ADR-0041 d1 to d3, ADR-0052 d1. State: built.
- VST3 is hosted behind one device contract; CLAP by ADI's own host code. ADR-0057 d1, ADR-0075. State: built.
- CLAP plug-ins in vendor sub-folders are found. ADR-0098 §1. State: built.
- CLAP is preferred when a plug-in exists in both formats. ADR-0125 R-18. State: planned (SC-08).
- Plug-ins run in the program's process; only the scanner runs out of process, with quarantine. ADR-0203 d8, ADR-0125 R-17 (narrow ADR-0047 d3). State: planned (DEV-25).
- Third-party plug-in windows float and never sit inside the device rack. ADR-0076. State: built.
- A plug-in shows Live's panel: with 64 parameters or fewer all show; with more it opens empty with Configure. ADR-0145 d1, ADR-0150 d1 (replace ADR-0076's macros-only and ADR-0134 d6). State: built.
- Configure, temporary entries, the X-Y field, drag to reorder and a warning before removing an automated parameter, as Live. ADR-0150 d2. State: built (Configure); planned (SC-326).
- A searchable Parameter List of every parameter a plug-in declares. ADR-0150 d3. State: built.
- A missing plug-in never drops its device: it stays as a placeholder with its state, place, routing and name. ADR-0011 d1. State: built.
- After a plug-in crash, ADI offers to open the project with plug-ins held off. ADR-0258 d16. State: built.
- A plug-in that cannot answer never holds a save, an export or quitting. ADR-0261 d23. State: built.
- A plug-in's window reopens on a screen that exists. ADR-0261 d25. State: in work (device chain).
- ADI builds the whole VST3 process call itself, with the audio, the events and the parameter changes; JUCE keeps scanning, loading, bus layout and state. ADR-0073. State: built; planned (SC-314) for the automation feed.
- A hosted plug-in is told the transport at the time of the audio it receives. ADR-0245 d8. State: built.
- No look-ahead engine. ADR-0245 d12. State: decided (a refusal).
- Plug-in windows are not scaled by ADI, except by one per-plug-in override. ADR-0129 d4 as amended by ADR-0203 d6. State: planned (WIN rows).
- The director's own VST3 and CLAP builds load in ADI as ordinary plug-ins. ADR-0212 d2. State: planned (DEV-26).
- Plug-ins on another computer appear as ordinary devices beside local ones in the Browser, with no wrapper plug-in; the server is extended to host CLAP; the integration is carried whole and it comes after ADI is out (ADR-0318 d1). ADR-0053, ADR-0083 d1, d2, ADR-0261 d20. State: planned (DEV-27; the server chain is held and no seat continues it); deferred (DF-E92) for the spike.
- ADI's own server is the only path the remote work continues on; nothing is bent to the stock AudioGridder server's protocol. A short study first says what keeping both would cost, what the stock server's VST2 hosting means, and whether a labelled compatibility connection could sit beside ADI's own without touching its fast path; he decides after it. ADR-0278 d7 (answers AWAITING row 43, choice A). State: deferred (DF-E116).
- Remote plug-in servers are found by mDNS, with discovery off until the user switches it on; their catalogues are kept per application; a lost server falls back to the local plug-in, then a placeholder, with Remap Remote Host. ADR-0134 d3, ADR-0145 d6, ADR-0261 d21. State: planned (DEV-27).
- Using a remote server is a grant recorded in the consent ledger, and a failed capture never holds a save. ADR-0053 as extended by ADR-0261 d21, d23. State: planned (DEV-27; the server chain is held).
- The player without a window, used for tests, may give the permission for another computer by itself, for one run at a time, never for good and never in the ledger. ADR-0317 d17 (beside ADR-0261 d21). State: planned (DEV-27, DF-E92).
- Precise network time stamps for remote processing are measured before they are promised, and listen only to time sources the user allows. ADR-0107 d1 to d5, ADR-0134 d4, ADR-0145 d7. State: deferred (DF-E92).
- A plug-in's identity never carries a path: a VST3 is its class ID with its format, a CLAP its id, so a plug-in on a server is the same device as the local one. ADR-0261 d22, ADR-0248 d7. State: built (a plug-in is keyed by its format and id); planned (DEV-27) for a server's plug-in.
- A song stores a VST3's own full identity before the director tests with real songs, so that a renamed or updated plug-in is still found. ADR-0318 d13 (the lead's ruling, his to strike; beside ADR-0248 d7). State: deferred (DF-E25 (c)); planned (DEV-25).
- A plug-in that refuses to start passes its sound through and is named on the device and in the Status Bar; a failed graph rebuild keeps the old sound playing and names the cause. ADR-0203 d8. State: built in part (the naming at open and on the device, SC-89, SC-151); deferred (DF-E102) for the proof of the pass-through and of the kept graph.
- Delete inside a plug-in's own window stays as Live's. ADR-0261 d24. State: decided (keeps Live's behaviour; nothing new to build); SC-323's run checks Delete in a plug-in's window.

## Suite plug-ins

- The director's own plug-ins, built from measurements under his names, join the suite, and plug-ins built from measurements are always welcome. ADR-0204 d1 named ADI-Q, ADI-L, ADI Still and ADI Prism; the ones built now are the eight of ADR-0278 d14, and ADI Prism, his wavetable synthesizer, comes perhaps later, with his instruments (ADR-0318 d6). ADR-0204 d1, d3, ADR-0278 d14. State: planned (DEV-26); deferred (DF-E120) for ADI Prism.
- No reserved slots and no separate built-in ADI-Q or ADI-L on every channel. ADR-0212 d1 (replaces ADR-0204 d1's channel slots). State: deferred (DF-M26, removing the leftover code).
- ADI-Clip is the clipper and ADI-C the compressor. ADR-0236 d5 (replaces ADR-0208 d2). State: built.
- ADI Still stays an ordinary plug-in. ADR-0240 d4 (settles ADR-0237 d2). State: planned (DEV-26).
- ADI-Shaper, a Pd multiband shaper measured against its reference, with a stage named "Sweep". ADR-0247 d5, d7, ADR-0248 d11. State: built.
- ADI-Shaper is first measured against its model, feature by feature. From the old work it takes only ADI's own parts: the drawing of curves, starting with the note, the order of the stages. Every stage that rests on measured numbers, the pitch stage among them, is built again under the rules for public repositories. It comes in a later phase, after step 5 of `docs/ROAD.md`, and nothing of it is built before. When ADI moves, today's version stays behind until it has been built again (the lead's ruling, his to strike). ADR-0267 d8, ADR-0317 d3 (narrows ADR-0272 d9), ADR-0318 d8, ADR-0284 d4, d6. State: planned (DEV-31, SC-481); deferred (DF-R14) for today's version.
- ADI-Shaper's face is the agreed card with a button that opens the large curve editor, from a picture the director sees first, in that same later phase. ADR-0317 d4, ADR-0318 d8. State: deferred (DF-W87).
- Other products' behaviour may be cloned; their names never ship, except the names of Live's devices, which ADI keeps (ADR-0318 d7). ADR-0093 d4. State: built.
- After what is cooking lands, his eight stand-alone plug-ins are built as VST3 and CLAP from their sheets in the plug-ins' own public repository, which is made anew and clean now (ADR-0317 d18), the gate and the clipper first and the others one by one as each clean build passes: ADI-Q, ADI-L, ADI-Clip, ADI-Still, ADI-C, ADI-DS, ADI-G, and ADI-View with ADI-View Send. Rebuilding the repositories no longer waits for them; it runs beside them. ADR-0278 d14 as amended by ADR-0284 d2, d8 and ADR-0317 d18. State: in work (a session in the plug-ins' repository).
- What the director finds when he tests is his own requirement: it goes into the rebuilt plug-ins as behaviour in plain words and is checked before every build he gets. ADR-0318 d11 (the lead's ruling, his to strike). State: in work (a standing rule; the lead writes it into the plug-ins' own repository).
- ADI-Clip and ADI-DS are approved by the director's ear: from here on their sound changes only when he asks for it, and repairs keep every sample the same. ADR-0318 d16. State: in work (a standing rule in the plug-ins' own repository).
- The window of every plug-in of his: text in dials, boxes and menus is big enough to read at a glance; menus use the same words as the controls and show the state with a mark; a band of the equaliser is static, dynamic or spectral, one of the three; something switched on does something at once; a knob follows the pull from any place, with no dead spots between the parts one can take. ADR-0318 d17 (beside ADR-0244 d4 and ADR-0280 d4). State: in work (the plug-ins' own repository).
- Every plug-in shall need less of the processor than its model: a goal beside the sound, never at its cost, so a change that saves time changes no sample. ADR-0318 d18 (goes further than ADR-0284 d6). State: in work (the plug-ins' own repository).
- ADI-View's own rules are recorded with its sheet in the plug-ins' repository, not here; that repository is made anew and clean (ADR-0317 d18), and a sheet that does not yet pass ADR-0284 d4 stays in the old one until it does. Nothing in them changes ADI, whose Mix View Reference is a track of its own, not a side-chain. ADR-0278 d15, ADR-0284 d2, d3. State: planned (the plug-ins' repository's sheets).
- The Airwindows keep list follows the director's five rules: 160 of 524. ADR-0170 rules 1 to 5. State: built.
- Airwindows ships as eleven suites, the algorithm chosen inside, with a 5 ms crossfade and auto gain; the Consoles suite left for the mixer and the colour algorithms became the eleventh suite. ADR-0171 d1 to d5, ADR-0173 d1. State: built.
- The eleven suites get a custom interface instead of host sliders. ADR-0171 d6; the seat that was to draw it was retired (ADR-0202). State: deferred (DF-W70).

## Look and design

- The old drawings of the mixer, the Clip View and the menus are dropped; new ones are made from today's window and shown to the director, and until he agrees one today's look stays. ADR-0317 d11 (ADR-0243 d1 stands). State: deferred (DF-W20).
- The look is settled one surface at a time, from a picture the director agrees, before anything of it is built. ADR-0243 d1. State: in work (DF-W20).
- Live stays the base, read as Live and Bitwig together, with FabFilter's language for the mixing tools. ADR-0243 d3. State: deferred (DF-W24).
- Five sheets are agreed (language, Arrangement, Stack, Focus, Analysers) and are the look to build from. ADR-0244 d1. State: built (the sheets).
- Buttons in rounded groups, one ring knob everywhere, a dark default, many themes, Compact and Open density. ADR-0244 d2. State: deferred (DF-W24).
- No device is a box of dials; every panel has a display. ADR-0244 d3. State: planned (SC-455).
- The built-in devices' look is the third devices sheet, and the following sheets follow it; those sheets land with ADR-0273. ADR-0267 d1, ADR-0273 d25. State: planned (SC-455, whose state still reads "not agreed").
- A meter on a plug-in or a device is the director's choice, device by device, from its sheet: ADR-0267 d1's "every card has its meter" described a picture he agreed and was not his rule. ADR-0278 d10 (corrects a line of ADR-0267 d1). State: planned (DEV-36).
- Every control a device has stays; the card opens to all of them. ADR-0267 d2. State: planned (SC-455).
- Still to draw: OneShot's Slice mode and three opened device views. ADR-0267 d3. State: deferred (DF-W71).
- A cloned tool looks like its source, drawn by ADI; the one exception is the Classic Scope, which keeps its source's own images. ADR-0244 d4, ADR-0245 d6, ADR-0251 d1. State: deferred (DF-M55).
- A colour is an index into Live's 70-colour palette; the theme turns it into RGB. ADR-0211 d1. State: built.
- The desktop is built purely as Live's; touch paths wait for the mobile version. ADR-0203 d5. State: planned.
- Every window keeps its own interface zoom, and zoom works exactly as Live's. ADR-0129 d3, ADR-0203 d6, d7 (replace ADR-0112 d4 and ADR-0145 d2). State: built (per-window zoom); planned.
- Three view states (global, group focus, detail zoom) were ruled; whether they are now Live's zoom gestures or an addition is not yet said. ADR-0047 d1, ADR-0112 d1. State: planned (WIN-12).
- No Inspector panel; its job falls to the timeline, mixer and device chain, reachable by keyboard. ADR-0047 d4. State: planned (WIN-04).
- The Browser and mixer sides can be swapped; each panel keeps its width; a swap that cannot fit is refused with a message. ADR-0080 d1 to d4. State: built.
- The mixer and device strips collapse like the Browser. ADR-0112 d5. State: built (mixer).
- The device strip can be dragged taller than Live's, never shorter. ADR-0184 d1 to d3. State: built.
- An instant Info View and delayed tooltips; the Info box is the one place for its text, and no tooltip repeats it. ADR-0131 d1, ADR-0265 d7 (narrows ADR-0203's tooltips). State: built.
- Deleting a device closes its floating window; Undo brings back the device, not the window. ADR-0180 d7. State: built.
- The mixer undocks into a window of its own for a second screen. ADR-0063. State: planned (MX-14, WIN-08).

## First launch and settings

- No onboarding of any kind: no welcome screen, tour, first-session tips or tutorial text; learning material is for whoever looks for it. ADR-0273 d11. State: planned (WIN-14); register row SC-163 still asks for the opposite and is to be closed.
- ADI opens a new song from the user's default template; out of the box that is Live's layout. ADR-0273 d12. State: planned (WIN-14, PD-14).
- A first launch never waits on setup: an output is chosen at the device's own rate with a safe buffer, the plug-in scan runs behind, and a failure is said in plain words with one thing to do. ADR-0273 d12. ADI asks at launch for every permission it needs (on macOS the microphone, the local network and the Documents folder), replacing d12's microphone at the first recording. ADR-0280 d5. State: built (#862). State: planned (WIN-14).
- A User Library exists from the first launch. ADR-0258 d6. State: planned (SC-135).
- Help opens Live 12's manual until ADI has its own. ADR-0255 d8. State: built; ADI's manual deferred (DF-W45).
- One Settings window with Live's ten tabs in Live's order, Find, scope badges, presets and bundles. ADR-0125 R-01 to R-05, ADR-0203 d11. State: built.
- The Settings Find box also matches related words, and the AI can help find a setting. ADR-0203 d11. State: planned (PD-11).
- Settings bundles are a ZIP of their own; each application keeps its own settings file. ADR-0127 d5, ADR-0152 d4, ADR-0203 d22. State: built.
- The ruled defaults: buffer 512, chase on, takeover Pick-Up, middle C named C3. ADR-0203 d21. State: built.
- Buffer sizes run from 64 to 4096, chosen by hand, and ADI shows the size the driver granted. ADR-0049 d1 to d3, ADR-0145 d5 (replace ADR-0042 d1, ADR-0102 d1). State: built.
- The block size can change during a session without reloading the project. ADR-0042 d5. State: built.
- When the project and the hardware rates differ, a bar offers Switch Hardware or Resample Temporarily, with "Don't ask me again". ADR-0134 d9, ADR-0145 d3. State: planned (MX-51).
- Function keys do functions; the palette is on Ctrl/Cmd+P; Ctrl/Cmd+S takes a snapshot, except the first on an unnamed song, which asks its name and place; Save As is a true Save As. ADR-0203 d6, ADR-0258 d3. State: planned (WIN-01, WIN-06, PD-01 to PD-03).
- Command shortcuts belong to the application; Key Map assignments belong to the project. ADR-0180 d6. State: built.
- A shortcut editor for keys and MIDI, with import and export. ADR-0125 R-25. State: planned (WIN-04, WIN-05).
- Knob drag modes, with Live's vertical drag the default. ADR-0125 R-09. State: planned (SC-08).
- Hebrew and right-to-left text from day one; the timeline stays left to right. ADR-0125 R-08, d4. State: planned (WIN-05).
- Privacy is opt-in and off by default; crash reports are off by default. ADR-0125 R-20, ADR-0203 d20. State: built (crash default); planned (XC-40).
- Safe Mode: default settings, no third-party plug-ins, devices as placeholders. ADR-0125 R-06. State: built in part (SC-320, #808: after a plug-in crash a project opens with plug-ins held off); deferred (DF-E103) for the rest.
- Import and bounce ask by default (the director's deviation); a pick loaded by Enter from ADI's own lists uses the answers given last and asks nothing. ADR-0203 d11, d12, ADR-0261 d16. State: planned.
- Linux settings stay short: backend (ALSA, PipeWire or JACK), JACK transport sync, CLAP and LV2 folders. ADR-0145 d4, ADR-0134 d10. State: built (settings); planned (SC-393) for the backends.
- Settings changes are logged by default, with a switch; settings can be saved and loaded as named profiles; a Scripts page comes at P2. ADR-0203 d11. State: built (the change log and its switch, `settings.logChanges`, `settings/store.*`); planned (PD-11, the named profiles; CTL-09 names the Scripts page).

## Project and saving

- The project is a database that saves every change as it happens: no save-on-timer and no lost work beyond one gesture. ADR-0001 d1, ADR-0203 d13. State: built (SC-680 adds crash recovery for live MIDI takes as well as audio).
- ADI projects use the `.adi` extension. ADR-0002 d1. State: built.
- Every change is written with its op in one transaction, so a crash loses at most the gesture in progress. ADR-0003, ADR-0047 §3. State: built (data side; SC-250 and SC-680 recover interrupted audio and MIDI takes).
- The first Ctrl/Cmd+S asks for a name and a place; the Untitled work is taken along. ADR-0258 d3, d4. State: planned (SC-149, SC-152).
- Projects live under the user's documents by default, once the engine keeps an open project whole in a synced folder; PD-08 lands before the default folder moves. ADR-0258 d7. State: planned (SC-100, SC-159); in work (project chain, no seat continues it).
- A song may sit in a synced folder or on a network drive; ADI refuses nothing there and warns only on a real fault. ADR-0271 d7, ADR-0273 d24 (amend ADR-0182, ADR-0263 d4 and PLAN PD-08 as far as they forbid it). State: planned (PD-08).
- Live's Backup folder: ten copies, on by default, from the second Take Snapshot. ADR-0213 d4, ADR-0255 d6. State: built.
- The ten backups are ordered by the project's own count of edits, stored in each copy, and by time second, so a clock set back never sends the newest copy to the Recycle Bin. ADR-0278 d2 (amends ADR-0213 d4's order by time). State: in work (`basics/review-saving-chain`, `6deecc8fa`, not on main); SC-157.
- Timed backups at open and every ten minutes. ADR-0266 d2. State: built (SC-157 still reads otherwise).
- A save made while the user keeps working copies again, up to twice more, and succeeds with what was done. ADR-0278 d1. State: in work (`basics/review-saving-chain`; SC-149; DF-E105).
- A write-protected project opens read-only, as Live opens a locked Set, saying: "This project's file is write-protected, so it opened read-only. Use Save As to keep your changes." ADR-0278 d4. State: in work (`basics/review-saving-chain`; SC-167).
- Back up the project to the cloud as a manual ZIP into a sync folder, at P2. ADR-0203 d13. State: planned (PD-08).
- A copy sent to someone leaves the history out. ADR-0258 d8. State: built.
- An older project is copied before it is upgraded, and ADI says so; older files are upgraded in place when opened for writing. ADR-0258 d9, ADR-0144 d1. State: built.
- Collect and Export writes the project and its media into one ZIP, verified by hash, never overwriting. ADR-0127 d3, d4, ADR-0143 d2 (replace ADR-0005's embedding). State: built.
- A project checker reports damage read-only and never repairs by guessing. ADR-0033 d1. State: built; planned (PD-13).
- Several projects open as tabs, with copy and paste between them as one Undo; leaving a tab tears its engine down and it rebuilds on return. ADR-0068 d1 to d5, ADR-0134 d1. State: planned (PD-15).
- New tracks start from Save as Default Audio Track and Save as Default MIDI Track, as Live. ADR-0203 d11 (replaces the New track page of ADR-0156 d16 and ADR-0125 R-26). State: planned (PD-14).
- Collect All and Save is Live's plain command; the ZIP export stays beside it in the File menu as ADI's extra, with no key; Save a Copy writes a copy and stays in the current file. ADR-0203 d6. State: built; planned (PD-01, PD-02).
- Collected samples keep their own names, with a short suffix when two clash. ADR-0258 d5. State: built.
- A project on a network share is opened by one computer at a time, with an exclusive lock. ADR-0248 d7. State: planned (PD-05).
- A song of a newer minor opens for writing with one notice and keeps what this build does not know (SPEC §11); a song of a newer major opens read-only with one notice and no edit commands. ADR-0302 d1 to d3. State: built (#946).
- One control more or fewer never makes a plug-in of ADI's own, or one of its own devices, refuse a song: a control missing from the song takes its default, and one that is not known is passed over. The essential markers stand for what an older ADI would lose or play wrong; there it still refuses, with a clear message. ADR-0318 d14 (the lead's ruling, his to strike; ADR-0278 d16, ADR-0287 d4, d7 and ADR-0306 d4, d5 stand). State: deferred (DF-E157).
- The format of a saved song goes on step by step, without waiting for a window that shows a step: 1.25 is next. The numbers 1.26, 1.27, 1.29, 1.32, 1.40 and 1.49 stay empty and are passed over; what still has to be built takes its number when it lands, the lowest above the highest one then used; finished steps that wait on their branches keep theirs. ADR-0318 d12 (the lead's ruling, his to strike; answers ADR-0315's open point; amends ADR-0286 d6). State: deferred (DF-E154).

## Collaboration

- Every operation records its client and a clock, so that internet collaboration stays possible. ADR-0161 d1. State: built.
- Collaboration is asynchronous, as with shared documents: local by default; operations go to the owner's own storage; media is chosen by the author. ADR-0182 d1 to d4, ADR-0263. State: planned (CO-01).
- Incoming changes are previewed and applied on demand; collisions keep both; continuous data keeps both as ghost lanes with Combine. ADR-0182 d5, d9, ADR-0263 d7. State: planned (CO-01 to CO-04).
- Undo after sharing sends a reversal. ADR-0263 d1, ADR-0188 d5. State: planned (CO-02).
- Presence says where each person is, on a heartbeat. ADR-0263 d2. State: planned (CO-04).
- Tempo is mine or theirs, never a blend. ADR-0263 d3. State: planned (CO-03).
- One song, one storage, the owner's; ADI holds nobody's data and runs no service of its own for it. ADR-0263 d8. State: planned (CO-05).
- Everything shared is locked with a project key before it leaves the computer. ADR-0263 d9. State: planned (CO-05).
- An optional helper in the owner's own account, built late. ADR-0263 d10. State: planned.
- Each person has their own agent, with consent per collaborator. ADR-0263 d11. State: planned (CO rows; the AGT rows are not yet reworded).
- Remarks are anchored to tracks, clips, devices and parameters, and an agent's remarks are marked. ADR-0131 d2 to d4. State: built; the window's marks planned (RE-01).
- Remarks come in with the plain text box, and the box gets its final look later: one exception to "the picture first". ADR-0317 d10 (exception to ADR-0243 d1, DF-W3). State: planned (after the move; RE-01).
- The first core for working together on one song comes in asleep, beside the five pieces of the old work, in step 5 of `docs/ROAD.md` (the lead's reading, his to strike). ADR-0317 d15 as amended by ADR-0318 d1. State: deferred (DF-E155).
- Remarks work as a word processor's comments, with threads. ADR-0203 d17, ADR-0228. State: planned (RE-02).
- A LAN audio node streams audio between computers, at P2. ADR-0126, ADR-0203 d19. State: planned (TM-LS-04).
- Rights are what the storage enforces: ADI shows no role it cannot keep; comment-only is a place the person may write remarks to and nothing else; a collaborator's batch is applied, rejected or put off whole. ADR-0263 d5, d6. State: planned (CO-01, CO-03).

## Products and servers

- ADI is four products: ADI (the desktop application, complete on its own), ADI Server (the whole engine and its tools on Linux with no window, used through the web application, ADI Web), ADI Plugin Server and ADI Tools. No product is named "ADI Live": ADR-0200 d4 stands again. ADR-0282 d1 to d3, with the names of ADR-0284 d1. State: deferred (DF-C14).
- ADI Plugin Server is the plug-in server of ADR-0053 under its name: ADI's own, VST3 and CLAP only, its plug-ins in the Browser beside local ones, used by ADI and by ADI Server alike. ADR-0282 d4, ADR-0278 d7. State: planned (DEV-27); deferred (DF-E92, DF-E116).
- ADI Tools holds the agent's local option, stem separation and other heavy helpers, installed inside ADI or on another machine. What it does inside ADI itself, stem separation first, belongs to step 5 of `docs/ROAD.md` (the lead's reading, his to strike); on another machine it comes after ADI is out. ADR-0282 d5, ADR-0318 d1. State: planned (AGT-10).
- One web application, ADI Web, serves ADI (remote control) and ADI Server (the whole work). Its screens are built for the browser one at a time on the one control stack; it is never a copy of the desktop window, and the window is not sent as video. ADR-0282 d6, d14. State: deferred (DF-C14).
- The web application's order: open, play, hear and analysers; mixing; recording placed by time stamps; an instrument in the browser and capture on a phone; the editing screens last. ADR-0282 d7. State: deferred (DF-C14).
- A server's instrument played live from a browser is heard late, so while the user plays the instrument runs in the browser and the notes are recorded with exact times; the lag is measured before a figure is promised. ADR-0282 d8. State: deferred (DF-C14).
- The audio engine never waits for a network client. ADI's web door is a helper process, off until switched on and paired; ADI itself still listens only on its own computer; the trust trial comes before any page. ADR-0282 d9 (ADR-0039 d4 and ADR-0232 d1 stand; ADR-0259 d3). State: deferred (DF-C14, DF-C8).
- Work across copies of ADI and ADI Servers is the asynchronous collaboration already ruled, with an ADI Server as a participant that is always on; a server on a cloud machine is its owner's own copy, and ADI runs no service. ADR-0282 d10, d11 (the lead's readings, his to strike). State: planned (CO-01).
- The three servers come after ADI is out; ADR-0282 d12's order among them stays: ADI Plugin Server, then ADI Server with its web application, then ADI Tools with the agent's work. What ADI Tools does inside ADI itself, stem separation first, belongs to step 5 and is not put back (the lead's reading, his to strike). ADR-0282 d12 as amended by ADR-0318 d1. State: planned (PLAN §2, the table of later rulings).
- From today ADI keeps four things true for the server: an engine that runs with no window and no audio device on Linux; one write path and one feed for everything a screen shows; one analyser core free of JUCE; DSP apart from any window. ADR-0282 d13. State: deferred (DF-E122).

## Repositories and publication

- Each project has one public repository of its own: the DAW, the audio plug-ins, the synthesizers, the tools and the website. Each starts from a snapshot with a new history; the old repositories stay as they are until the new ones are proven, and then the director deletes them himself. ADR-0284 d2 (amends ADR-0276 d3: he asked on 6 December). State: in work (win; DF-R1).
- ADI moves first, with the main version of the day and the work the seats are finishing; the old work comes in afterwards from the private archive, piece by piece, fitted by hand and held to the rules for public repositories. The move is step 2 of `docs/ROAD.md` and begins only when the director has said he is sure that nothing is lost; the preparation (lists, inventory, a private trial copy) may go on. Two parts of the old work come in before it: the samples copied into their song and Session View's saving part (the lead's ruling, his to strike). ADR-0317 d1 as amended by ADR-0318 d1, d3. State: planned (DF-R1, DF-R17).
- The order of the first five pieces: the song's audio files; OneShot and Sampler; the better export; the Live-style effects; Session View. "Songs that never lose a sound come before new sounds." The lead's reading, his to strike: they come behind the Mix View, in step 5 of `docs/ROAD.md`, except what the groundwork takes earlier: the samples copied into their song and Session View's saving part. ADR-0317 d2, ADR-0318 d1, d3, d12. State: planned (PLAN, "The old work, after the move").
- The plug-ins get a new clean public repository now: the gate and the clipper first, the others one by one as each clean build passes; the director deletes the old one himself. ADR-0317 d18 (carries out ADR-0284 d2, d3). State: in work (DF-R14).
- A new repository is audited before it is published, once: snapshot, word guard, a reading of the whole snapshot, the fixes, then publication. What does not pass stays behind until it does, and every later change is held to the same rule. ADR-0284 d3. State: in work (win; DF-R14).
- A public repository of ADI holds ADI's own work and usable open-source code with its notices; plain statements of compatibility, never the word "clone"; no other maker's artwork, fonts, presets, samples, manual text or screenshots; sound numbers found from the outside, each with its fit script; nothing about how a reference was studied; no personal data; no seat logs or prompts; a not-affiliated line in each README. ADR-0284 d4. State: in work (the word guard; DF-R14).
- In the DAW's texts another maker's product name stays only as a plain statement of compatibility; manual quotations in comments and texts in the window that name another product are reworded; the names of Live's devices stay (ADR-0318 d7). ADR-0284 d5. State: in work (DF-R1).
- The seat that measures a reference does not build: it hands over tests and recordings, and the building seat works from those, the public manual and ADI's own code; the director approves by ear; the goal is the same sound at the same or lower processor cost, and since 24 December at a lower one (ADR-0318 d18). ADR-0284 d6. State: in work (DF-R14).
- The old personal site is dropped; a site for ADI comes later, with the projects, how to contribute and a link for support. ADR-0284 d7. State: deferred (DF-R15).

## Surfaces and hardware

- Windows builds offer ASIO; whether ASIO is listed first follows Live, once read. ADR-0137 d1 and open item. State: built; deferred (AWAITING row 14).
- One encoder controls whatever is under the mouse or last touched, with lock, a display and fine mode. ADR-0130. State: planned (SRF-06).
- Encoders send ticks resolved to absolute edits; one control API; one parameter feed; the Stream Deck + XL first. ADR-0181 d1 to d5, ADR-0254 d13. State: planned (CTL-06, SRF-04, SRF-07, SRF-13, SRF-14).
- Encoder acceleration; following the selection with a Pin key; the last touched wins. ADR-0188 d4. State: planned (SRF-04, SRF-08).
- The Stream Deck follows the hovered channel, with a Reference key and a Kick sidechain dial. ADR-0209 §7. State: planned (SRF-13).
- A hardware controller can map a macro. ADR-0060 d5. State: built.
- Controller extensions are added automatically. ADR-0125 R-14. State: planned (SRF-08).
- Engine visual arrays stream to surfaces on request. ADR-0184 d4. State: planned (CTL-07).
- MIDI 2.0 input at P2, MIDI-CI at P3, OSCQuery at P2 (off by default), TUIO at P3. ADR-0185 d2 to d4, d6, ADR-0188 d7. State: planned (SRF-05, SRF-10, SRF-11, SRF-12, SRF-16).
- Hardware CV/Gate moves to version 2. ADR-0185 d5, ADR-0188 d7. State: decided (out of this version).
- A phone page is a direction only, after a trust trial. ADR-0259 d3. State: deferred (DF-C8).
- OSC is off by default, with its trust boundary written, and writes as a remote actor. ADR-0259 d5, d7. State: deferred (DF-C8).
- Finished parts that nothing uses yet come in asleep, beside the five pieces of the old work, in step 5 of `docs/ROAD.md` (the lead's reading, his to strike): control over the network (OSC), motor-fader controllers, following another machine's clock, exchange with video programs, the core for working together. No menu, setting or connection reaches them; three get one more look or a small repair first. ADR-0317 d15 as amended by ADR-0318 d1. State: deferred (DF-E155).
- A lost controller cancels its gesture and ends a recording pass. ADR-0259 d6. State: deferred (DF-C8).
- A learned MIDI mapping stays in the project, as Live keeps it in the Set; surface profiles stay per user. ADR-0259 d5. State: planned (SRF-17).

## Interchange

- A readable text export of the project exists for diffing and review; whether it can also be imported was left open. ADR-0007 d1. State: built (export); deferred (DF-R9) for the import question.
- DAWproject import and export. ADR-0127 d7. State: planned (TM-IC-03).
- NI Stems files export and import at P1; a stems file imports as a group. ADR-0205 d8, ADR-0191 d4. State: planned (TM-IC-05, EX-10).
- Every converter runs on one exact integer time base with SMPTE drop-frame. ADR-0224. State: planned (TM-IC-01).
- AAF, OTIO and timecode are written from their specifications; the planned bridge to a separate video suite is cancelled. ADR-0234 d1, d2 (replaces ADR-0206 d1 to d5 and withdraws ADR-0207's FilmCraft item; ADR-0207 d3, video at P2, stands, ADR-0275 d7). State: planned (IC-03; several plan cards still describe the cancelled bridge).
- Ableton Link is first-class, at P1. ADR-0185 d7. State: planned (TM-LS-01).
- Link Audio is reopened at P2, beside the LAN audio node, which stays as ADI's addition; it is built after Link lands on its pinned version. ADR-0275 d8 (answers PLAN Q-F1; amends ADR-0204 d5 and ADR-0126). State: planned (TM-LS-02, TM-LS-04).
- Link works when ADI runs on Windows' own audio system as well as on ASIO; each driver is offered only after it passes the timing test, and DirectSound stays off, as Live's. ADR-0275 d9 (answers PLAN Q-F2). State: planned (TM-LS-01).
- A REAPER key preset, at low priority after WIN-05. ADR-0254 d21. State: planned (WIN-11).

## Process and seats

- Before a subject is called open, briefed to the panel or put to the director, the record is searched and what was found is named; a seat does the same before it writes a question for him. ADR-0274 d1. State: in work (a standing rule).
- `docs/DECIDED.md` is the index of decisions by subject; an entry that adds a decision adds its line in the same change, and a validator check will refuse one that adds none. ADR-0274 d2. State: built (the index); deferred (DF-R5, the check).
- A decision is not finished until a plan row, a register row or a seat's chain carries it; entries end with "Carried by", and an entry that moves a plan row changes the row in the same change. ADR-0274 d3. State: in work (a standing rule).
- `collab/SEATS.md` says which session holds which job, chain and log; win changes it with every prompt handed out, and a prompt that gives a job names its chain and its log. ADR-0274 d4. State: built.
- A document an entry points at is committed with the entry. ADR-0274 d5. State: in work (a standing rule).
- A small audit each week reads the week's entries against the plan, the registers and `collab/SEATS.md`. ADR-0274 d6. State: in work (win; the director may say no).
- No second copy of the repository or of the lead's machine is made until the director says; later, to his own cloud storage. ADR-0274 d14. State: deferred (DF-R4).
- All seven chains gathered on 28 November come in after ADI's move to its clean repository, piece by piece and fitted by hand, not merged: the engine seat's, the Mix View seat's and the window lane's gathered work, Session View's window, the agent's cards, the plug-in server and the suite's second wave; the agent's and the server's chains go back to their seats. What the groundwork needs of them comes in before the move (the lead's ruling, his to strike); the Mix View's gathered work waits for step 4 of `docs/ROAD.md`, and the plug-in server until ADI is out. ADR-0275 d13 as amended by ADR-0317 d1, d2 and ADR-0318 d1, d3, d9; ADR-0258 d20. State: planned (PLAN, "The old work, after the move").
- The director's sentence on what ADI is goes into the README and the plan's principles: "A DAW whose entire project state is understandable and editable by both humans and machines, without giving either one a hidden mutation path." ADR-0275 d12. State: planned (PLAN Â§1.1); in work (README).
- The source of the director's own plug-ins goes into a repository of its own: source only, no build output, no installers, nothing of another maker's, nothing from his research folders. A new clean public repository is made for it now, from a snapshot that is read before it is published; what does not pass stays in the old one until it does, and the director deletes the old one himself. DF-R4's second copy of everything else still waits for his word. ADR-0275 d14 as amended by ADR-0276 d3 and ADR-0284 d2, d3 and ADR-0317 d18. State: in work (DF-R1, DF-R14); deferred (DF-R4) for the rest.
- The repositories are rebuilt because the director asked on 6 December: each built again from a snapshot with structured folders, correct names and what he does not want public left out; see "Repositories and publication". ADR-0276 d3 as amended by ADR-0284 d2, d3. State: in work (DF-R1).
- The standing rule: Live's behaviour unless Live lacks the ability; additions are first-class; the director's deliberate deviations are named. ADR-0203 d1, d2, d12. State: planned (PLAN §1.1).
- In the engine layer, ADI copies whichever DAW does it best, not Live by default. ADR-0205 d10. State: planned (PLAN §1.1).
- The director's direct instruction overrides any plan or entry at once. ADR-0109 §3. State: in work (a standing rule).
- Behaviour matches the reference DAW one to one before additions; a step closes with his signed side-by-side session. ADR-0108 d1 to d5. State: planned (WTS-09).
- The basics of the sanity check come first: the repair of what is broken goes on beside the steps of `docs/ROAD.md` (the lead's reading, his to strike). ADR-0257 d1, ADR-0278 d14, ADR-0318 d1. State: in work.
- The order of the work until ADI is out is one page, `docs/ROAD.md`, and it wins where the plan's order differs: (1) the director's plug-ins; (2) the clean repository for ADI; (3) groundwork; (4) the Mix View; (5) the rest of the list, until nothing from Live is missing; (6) his instruments; (7) ready for real songs; (8) ADI is out, then the three servers. Steps 2 and 3 run beside step 1 only where they take nothing away from it. ADR-0318 d1, d15 (in place of ADR-0280 d2's order). State: in work (the plug-ins).
- The groundwork is four things, each standing on its own: the parts that are built but not switched on; samples copied into their song; an ADI the director can start any day and test beside Live in small pieces, never something known to be broken; ADI's effects matched to Live's. It waits for nothing, and its two parts of the old work come in before ADI's move (the lead's ruling, his to strike). ADR-0318 d3. State: deferred (DF-E154, DF-E119, DF-R18); planned (PD-17).
- "Ready for real songs" is the last stage before ADI is out, not an early one: some months beside Live on the same songs, for sound and for speed, then a month of the director's own music in ADI without Live. No page calls the groundwork "ready for a song", and there is no "small song" as a milestone. ADR-0318 d2, d4. State: planned (`docs/ROAD.md`, step 7).
- "Better than Live" means more features with nothing of Live's left behind, better performance, and the servers with the web application; a known exception is the locked devices of Live's patch language. Whether it takes back what was ruled out before is not decided (ADR-0318, "Not decided yet"). ADR-0318 d5. State: planned (`docs/ROAD.md`).
- New features of ADI pause: what is cooking is finished and landed, then the director's eight plug-ins are built; rebuilding the plug-ins' repository runs beside them since 6 December, ADI's own begins on his word while its preparation (lists, inventory, a private trial copy) may go on (ADR-0318 d1), and the groundwork runs beside them since 24 December. The lead's reading, his to strike: the pause holds for everything else; a fix to a fault of the basics and the repair of what is on main are not new features and go on. ADR-0278 d14 as amended by ADR-0284 d8 and ADR-0318 d1. State: in work (`collab/SEATS.md`).
- A lock on main: a GitHub ruleset refuses a merge while checks are red, for every account, his own included; it is switched on only once the gate check reports on every pull request, and the director makes the change. ADR-0278 d5. State: deferred (DF-R13).
- The landing rules of 30 November: a landing pull request carries `full-ci` and both heavy macOS legs are confirmed in its run; main's own run is read leg by leg after every landing; a failure on his Mac is never put down to disk or load before main's run is read; a rerun needs a line in `collab/win/RERUNS.md` first, and a second failure of a test opens a row; the landing tool refuses a red main except for the pull request that repairs it. ADR-0278 d6 (win's rules, his to strike). State: built in part (`collab/win/tools/land_top.sh`, `collab/win/tools/merge_stack.sh`, #858); in work (a standing rule).
- Fix before new; one owner per path; reservations before new names and numbers. ADR-0248 d1, d3, d5. State: in work.
- ADR numbers are reserved first and never reused. ADR-0028, ADR-0051. State: built.
- Nothing deferred is left to memory: every postponement is a row. ADR-0239 d3. State: in work (several items above still lack rows).
- The lead merges and brings options with a recommendation; the director does not merge. ADR-0239 d4. State: in work.
- Windows first; plan on the research, prove after the build. ADR-0245 d2, d3. State: in work.
- Every seat works until its limit and parks the director's questions in its log. ADR-0246 d6. State: in work.
- The Gemini seat is the permanent verification seat. ADR-0252 d1, d2. State: in work.
- Tests never run on the director's desktop session; the one exception was the walk he ordered on 25 November. ADR-0231 d1, ADR-0255 d2. State: planned (WTS-01).
- The real-window script starts when the hold ends, on a seat of its own. ADR-0257 d11. State: planned (SC-P5); not started.
- A weekly headless proof each Thursday. ADR-0248 d12. State: deferred (DF-R10); none logged after 19 November.
- Open with the director: which plug-ins, keyboard and interface the weekly test uses. ADR-0248 (open). State: deferred (AWAITING row 31).
- The director's Live 12 readings use one record format. ADR-0220. State: planned (MX-33); in work (live readings log).
- "Faster than Live" may be claimed only beside a measured table against Live. ADR-0102 d3. State: planned (DEV-23).
- The mix suite's proposals became 22 plan rows and Track S. ADR-0254 d1, d25. State: planned (Track S).
- The Master Reference holds every wish of the director, with examples and pictures. ADR-0207 d5, ADR-0204 d4. State: built (v1.3); deferred (DF-R6) for keeping it current.
- The DAW is named ADI; the separate performance app is dropped. ADR-0190 d1, d2. State: built.
- The names stand until a trademark clearance before the first public release. ADR-0191 d1, ADR-0204 d5. State: planned (REL-01); deferred (DF-R7).
- ADI moves to a repository of its own. He asked for it on 6 December; since 24 December the move begins only when he has said he is sure that nothing is lost. That holds back the move and every publication; the preparation (lists, inventory, a private trial copy) may go on. ADR-0013 as amended by ADR-0145 d12, ADR-0190 d4, ADR-0203 d18, ADR-0284 d2, ADR-0318 d1. State: planned (DF-R1).
- The macOS and Linux versions are built immediately after the Windows version works. So they come before the three servers, in step 8 of `docs/ROAD.md` (ADR-0318 d1, the lead's reading, his to strike). ADR-0203 d23 (replaces ADR-0109 §1). State: planned (REL-02).
- One installer with tiers is the director's end goal: base, tools, ADI plug-ins, local AI, AI on another machine. ADR-0204 d2. State: planned (SC-107, the installer only).
- ADI Mobile is designed now and built last, as step 15, with iOS outside the App Store; the transport survives an audio-session interruption. ADR-0200 d1 to d7. State: planned (PLAN §2, the table of P2 and P3 rulings).
- The macOS seat was retired and its areas moved to the lead and a Codex seat. ADR-0202 d1 to d4. State: built.
- ADiJ, a DJ application on ADI's engine, is its own application with its own settings: decks, beat grids, hosted CLAP and VST3 effects, and a small DAW side; it comes after the DAW. ADR-0105 d4, ADR-0145 d10, ADR-0188 d1, ADR-0235 d2. State: deferred (DF-R11).
- ADiJ's DAW side is a few automation lanes per deck, set in advance and anchored to the track's beat grid; it must stay cheap on CPU and never glitch; it has no Mix View. ADR-0235 d1, d3, d4, d6. State: deferred (DF-R11).
- ADiJ plays stems on a deck and serves CDJs over Pro DJ Link, both P1; its USB export writes Pioneer's formats, Rekordbox XML and a stems playlist beside the full mix. ADR-0191 d2, d3, ADR-0205 d8, ADR-0105 d5. State: deferred (DF-R11).
- Channels, instruments, racks and automation drag between ADI and ADiJ. ADR-0133 d5. State: deferred (DF-R11).
- Debug builds: an opt-in compact preset; the full Debug build stays the default; no shared core library for the tests and no merged test programs. ADR-0311 d1 to d3. State: built (#993).
- In the register, a behaviour that works only in a song holding a staged table is partly on main, its gap the format step that must ship. ADR-0315 d1. State: built (#988, #995).
