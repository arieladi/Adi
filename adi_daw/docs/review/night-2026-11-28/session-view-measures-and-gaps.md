# The Session View: what stands between tonight's work and a view the director can use

Written 28 November 2026, from the local repository only (GitHub closed). Nothing was built or run.

## Summary (for the director)

- The sound side is far along. ADI can already launch clips and scenes on the beat, stop them, follow actions, change tempo by scene, and copy a performance into the Arrangement. All of this is proved only in tests. It has not been heard in the real window.
- The window side has the grid's "brain" and every Live key and command, with tests. Nothing is drawn yet. It was waiting for the picture, and you agreed the picture today (ADR-0269).
- The one thing that blocks: a song cannot store scenes and clip slots yet. That storage has number 1.26, and 1.26 waits for two numbers below it (the rack macros and modulation work). The project's own rule lets the Session data take the next number (1.24) if it lands first. That is choice A below.
- Missing for a first usable view: draw the grid; wire it to the sound engine; drag files from the Browser into slots (not built anywhere); the Clip View's launch settings box (not built).
- Missing after that: recording into slots, and the crossfader. Recording is built as a separate part but is not connected to playback. The crossfader is not started.
- About 45 behaviours of Live still need a reading from Live 12.4 or a decision. Section 3 lists them. Most have a safe default already written into the code.
- Five choices for you are at the end.

---

## What was read (branches and heads)

| Branch | Head | What it holds |
|---|---|---|
| `origin/main` | `411b3a5ca` | PLAN, SANITY-CHECK, DECISIONS up to ADR-0266, RESERVATIONS |
| `origin/win/adr-0269` | `2454a3e70` | ADR-0267 to ADR-0271 (`adi_daw/docs/DECISIONS.md` from line 21105; ADR-0269 at lines 21243-21323) |
| `origin/seats/session-chain` | `539b3c501` | the session seat's engine work (116 files changed against main) |
| `origin/seats/session-log` | `7ab030fba` | its log, `adi_daw/collab/seats/session.md` (100 lines) |
| `origin/held/session-window-chain` | `a3549f134` | the window side: model, commands, store-side copies, suite |
| `origin/held/session-window-log` | `652b39be9` | its log, `adi_daw/collab/held/session-window.md` (320 lines) |
| commit `36ed3ae47` (on `origin/win/adr-0269`, `origin/win/session-sheet-1`) | | the agreed sheet, `adi_daw/collab/window/design/proposals/session-1.html` and `.png` |

Labels used below: **read in the code** (I saw it in a file), **read in a log** (the seat says so, I did not check it in code), **my inference**, **Live: manual** (the Live 12 manual, as the window log cites it), **Live: my knowledge** (what I know of Live 12; to confirm on Live 12.4), **reading owed** (nobody has measured it).

---

## 1. The engine: what it can do today, and what of Live's Session View it still lacks

### What it can do (on `origin/seats/session-chain`)

**Data (TM-SV-02).** Read in the code: `adi_daw/docs/format/schema-session-1.26.sql` lines 7-61 define three tables.
- `scenes`: order, name, colour (0-69), tempo and signature, each with its own on/off flag, and the scene's Follow Action (lines 7-26).
- `clip_slots`: one row per track and scene. No row means an empty slot with a Stop button (lines 28-39).
- `clip_launch`: per clip, the launch mode, launch quantization, Legato, velocity amount, Follow Actions, clip Fade and RAM mode (lines 41-61).
- Triggers keep a slot clip at zero origin on its own track, with no lane (lines 67-109). Deleting a scene deletes its clips (lines 114-118).

Read in the code: twenty edit and launch op names exist (`adi_daw/src/adi/session_ops.cpp` lines 573-586; `adi_daw/src/adi/engine/launch_ops.cpp` lines 44-54; `adi_daw/src/adi/ops_catalog.cpp` lines 2560-2562).
- Edits: `scene.create`, `.delete`, `.reorder`, `.rename`, `.setTempo`, `.setSignature`, `.setEnabled`.
- More edits: `session.setSlotClip`, `.clearSlot`, `.setStopButton`, `.setLaunchMode`, `.setLaunchQuant`, `.setLaunchSettings`, `.setFollowAction`.
- Launches: `session.launchClip`, `.launchScene`, `.stopTrack`, `.stopAll`, `.cancelSceneLaunch`, `.backToArrangement`.
- Settings outside Undo: `transport.setLaunchQuantization` and `session.setFollowActionsEnabled`. Both are stored in the existing `session_state` table, not in the 1.26 tables (read in the code: `adi_daw/src/adi/transport_settings.cpp`, the added keys `transport.launchQuantization` and `session.followActionsEnabled`).

**Launching (TM-SV-03).** Read in the code: `adi_daw/src/adi/engine/launcher.hpp`.
- The four modes, quantized launch and stop, Legato, velocity, Fade and RAM mode.
- Clip Update Rate for gain, region and source changes.
- Back to Arrangement.
- A per-track status frame that the window can read without locks: `LaunchTrackStatus`, lines 125-133, and `LaunchStatusHeader`, lines 135-141, read through `Session::readLaunchStatus` (`adi_daw/src/adi/engine/session.hpp` line 582).
- Read in a log: the proofs are sample-exact. Two scenes switch at frame 96,000 with zero error, across 28 rate and block-size pairs, with no allocation on the audio thread.

**Follow Actions, scenes, capture (TM-SV-04).** Read in a log:
- Clip and scene Follow Actions with Live's ten actions; a user launch wins over a due follow; the global switch.
- Scene tempo and signature applied at the launch boundary.
- Capture and Insert Scene (`adi_daw/src/adi/engine/capture_scene.hpp` lines 16-59, read in the code).
- A Session performance written into the Arrangement as one Undo step (`capture.sessionPerformance`, `adi_daw/src/adi/session_performance_capture.cpp` line 67, read in the code). It matches the played audio sample for sample in the cases it admits, and it refuses the cases it cannot replay exactly.

**Playback in the app.** Read in the code: `adi_daw/src/adi/engine/session.cpp` lines 2161-2173. A Session creates its launch driver by itself when the project has a `clip_slots` table. So the real app will play slots as soon as a song holds the tables. No extra wiring is needed for playback.

### What it still lacks

| # | Missing | Evidence | Blocks a first usable view? |
|---|---|---|---|
| E1 | **The tables are staged, not active.** `kSchemaMinor` is still 23, with `kSessionSchemaUserVersion = 1026` "reserved until 1.24 and 1.25 land" (`adi_daw/src/adi/store.hpp`, the added line after `kUserVersion`). Only tests apply the DDL, through `tests/session_schema_fixture.hpp` lines 21-37. A real song cannot hold a scene. | read in the code | **Yes** (see section 5) |
| E2 | **The older-build warning.** An unmodified 1.23 build has no essential-extension check. The new build has one (`Store::essentialExtensionProblem`). An older build that opens a song with slot clips would play them at the song's start. | read in a log (`session.md` line 14); the new check is read in the code | No, but it is a risk for songs opened in older builds |
| E3 | **Session Record is not connected.** `SlotInputRecorder` (`adi_daw/src/adi/engine/slot_recording.hpp` lines 60-97) and the commit `prepareSlotCommit` (`adi_daw/src/adi/recording_commands.hpp` line 179) exist. Nothing in `session.cpp` hosts the recorder in the audio callback: no source file outside the recorder itself includes `slot_recording.hpp`. Crash recovery of a slot take is refused on purpose (commit `a1f29d0b6`). | read in the code | No for a first view; yes for recording into slots |
| E4 | **The queued scene is not published.** `LaunchStatusHeader` (`launcher.hpp` lines 135-141) has no pending scene. The launcher holds it privately (`userScene_`, `followScene_`, line 295). The window cannot tell which scene button should blink. | read in the code; the gap is named in the window log | Small; needed for the scene column's blink |
| E5 | **No helper for Capture and Insert Scene.** The owner entry needs a `SceneCaptureSnapshot` (`capture_scene.hpp` line 16). Only tests build one. The window needs a `Session` helper that fills it from its last published frame. | window log; struct read in the code | Only for Ctrl+Shift+I |
| E6 | **No op for a scene's colour (`scene.setColor`) and none for info text (`info.setText`, RE-03).** The `scenes.color` column exists. | read in the code (the op list above) | No |
| E7 | **Warp under a changing tempo.** It lives on the stretcher companion, `origin/seats/stretcher-session-integration`, and is not integrated. | read in a log | No: fixed-tempo clips play |
| E8 | **Follow Actions that change tempo or signature.** Not done yet: conditional clock-bearing scene follow; Legato across a tempo scene; No Stop outside one resident case; tempo changes inside an active Arrangement loop. | read in a log (`session.md` line 7) | No |
| E9 | **Exact capture into the Arrangement has limits.** Clip envelopes, outgoing Fade tails, Warp beyond the authored fixed-tempo case and many moving-controller MIDI cases are refused, not captured. | read in a log (`session.md` line 8) | No |
| E10 | **Six Session preferences are backlog:** Record Session automation in, Default Launch Mode, Default Launch Quantization, Select on Launch, Select Next Scene on Launch, Start Recording on Scene Launch. | read in the code: `adi_daw/src/adi/settings/catalogue.cpp` lines 428-439 on `origin/held/session-window-chain` | No (the window uses named defaults) |
| E11 | **The crossfader (MX-15).** Not started. It needs a schema minor of its own, and none is reserved. | PLAN on main line 995 and section MX-15; RESERVATIONS lists no minor for it | No (the X button stays greyed) |
| E12 | **Session automation.** Automation recorded into Session clips and clip envelopes played in slots. No code or log mentions them. | my inference | No |
| E13 | **Live readings owed.** TM-SV-02 defaults, TM-SV-03 L1/L2 and N2, N3, N5, N8, N10-N12, TM-SV-04 L3, L4, L6 and N6, N7, N9 (`adi_daw/docs/AWAITING.md`, the added "Session View engine readings" section). Every assumption sits behind a named constant. | read in the code | No |

---

## 2. The window side: what the chain built and what it left

The chain is **held**: it lands only when the director says so (window log, line 3). It is built on the session seat's chain, so it cannot land before it.

### Built (on `origin/held/session-window-chain`, all new files; only `CMakeLists.txt` is shared)

**The model:** `adi_daw/src/adi/ui/session_view_model.hpp` and `.cpp`. Read in the code.
- Columns: clip tracks, groups and returns (line 41). Main is the scene column.
- Slot states, most urgent first: Recording, QueuedRecord, QueuedStart, QueuedStop, Playing, Stopped, Empty (lines 45-47).
- Slot facts (lines 97-108): name, colour, Stop button, Deactivate, Follow Actions, launch mode, MIDI or audio.
- Scene facts (lines 119-131): number, name, colour, tempo and signature each with an on/off flag, Follow Action, and how many tracks hold a clip in it.
- Track Status (lines 140-148).
- Selection by identity, including Ctrl+click picks (lines 154-170).
- Two halves (lines 175-184). `rebuild` runs after each load, commit, Undo and Redo, and may allocate. `applyStatus` and `applyRecording` run every frame and allocate nothing. Read in a log: the suite counts allocations over 200 frames and finds zero.

**The commands and keys:** `adi_daw/src/adi/ui/session_view_commands.hpp` and `.cpp`. Read in the code.
- A command returns data and does nothing itself (`Outcome`, lines 176-189).
- `edits` are one Undo step. `launches` are one gesture, outside Undo. `capture`, `copies`, `view`, `selection`, `rename` and `recordInto` go to the window.
- Keys (`Command`, lines 70-97):
  - Tab or F3 switches the view (line 749 of the `.cpp`; Tab only when "Use Tab to Move Focus" is off).
  - Enter launches and its release is caught. Ctrl+Enter stops tracks.
  - Arrows, Shift+arrows, Page Up/Down (8 scenes), Home, End, Esc, Ctrl+A.
  - Ctrl+I inserts a scene; Ctrl+Shift+I captures and inserts one. Ctrl+E adds or removes a Stop button. Ctrl+R renames, with Tab to the next.
  - Delete, 0 (Deactivate), Ctrl+Up/Down (move scenes).
  - Ctrl+Shift+M (Insert MIDI Clip), Shift+Enter (toggle Follow Actions), Ctrl+Shift+Enter (Follow Action chain).
  - Ctrl+D, Ctrl+C, Ctrl+X, Ctrl+V.
- Mouse paths (lines 195-221): launch a slot, release a slot, launch a scene, stop a column, click with Shift or Ctrl, rubber band, drop clips (Ctrl copies), drop scenes, recolour.
- An empty slot on an armed track returns `recordInto` (`.cpp` line 833).
- A group slot launches the clips of the tracks it holds (`.cpp` lines 843-851).

**Store-side clip copies:** `adi_daw/src/adi/ui/session_view_edits.hpp` and `.cpp` (`prepareEdit`, `snapshotClipboard`). Read in a log: a copy carries the clip's image and all its launch settings, in one Undo step.

**The suite:** `adi_daw/tests/test_session_view.cpp` (1,136 lines). Read in a log: every key, every command against the op registry, and on a real store with the staged tables each edit is one Undo step that restores the song exactly.
- Round 1: MSVC Debug with warnings as errors; 312 of 314 suites passed. The two failures are outside this chain and passed when rerun alone.
- Round 2, focused: 9 of 9 suites passed at `078f44ed`.
- **The full run at the head `a3549f134` is still marked `CHECK_PENDING_ALL`**, so it is unproved (read in a log).
- Linux and macOS have not been run.

### Left

| # | Left | Owner |
|---|---|---|
| W1 | **Nothing is drawn and nothing is wired into the shell** (`src/juce/ui_shell.cpp`), on purpose: it was waiting for the picture. The log's "Next" step 2 describes the wiring: a `SessionViewPanel` owns a `Model`, rebuilds on the `ProjectView` generation, polls `readLaunchStatus` on its timer, sends keys through `commandForKey`, edits through `OpSubmitter`, copies through `prepareEdit` and launches through `dispatchLaunchOperations`. | window |
| W2 | **The view switch of ADR-0269 d2**: a two-button switch at the top right of the tracks. SC-356 on main (`src/juce/ui_mixer.cpp:1697`, two round buttons painted only) is answered by it. | window |
| W3 | **The pie in Track Status cannot show the play position.** `TrackLive` (model lines 140-148) keeps the loop count and length but not `sourceTick` and `loopStartTick`. The engine publishes both (`launcher.hpp` lines 126 and 130). A small fix. | window (my inference) |
| W4 | **Dropping files from the Browser into a slot, and dragging clips between the Arrangement and the Session.** No code path exists: `session.setSlotClip` is used only by the capture, the slot recording commit, the ops and this chain's internal moves (read in the code: `git grep`). | window + engine |
| W5 | **The Clip View's Launch box** (mode, quantization, Legato, velocity, Follow Actions) and **the Scene View** in the Detail View. Not built: `ui_clipview.cpp` has no launch settings (read in the code). The ops exist (`session.setLaunchSettings`, `session.setFollowAction`, `scene.setTempo`, `.setSignature`). | window |
| W6 | **The strip's Launch chooser and Follow-actions switch, and the Control Bar's Launch Quantization and Session Record.** The Control Bar's two are greyed today (`src/juce/ui_controlbar.cpp` lines 402 and 416 on main). | window |
| W7 | **The Mixer part under the grid.** My inference: the vertical `MixerPanel` and `MixerStrip` already exist (`src/juce/ui_mixer.hpp` lines 87 and 389). They can be aligned under the columns. Their width is 95 (line 396), but the sheet's column pitch is 104 (see M2). | window |
| W8 | Edit Info Text (waits for `info.setText`); a scene's colour (waits for `scene.setColor`); track moves and track copy and paste (the track commands'). | engine ops, then window |
| W9 | **Readings owed from Live 12.4**: 16 items in the window log under "Readings owed". They are folded into section 3. | win's reading seat |

---

## 3. Measures and behaviours the picture does not settle

**What the sheet does settle** (read in `session-1.html`, at 1920 by 1080):
- Sizes: column pitch 104 px (102 drawn, 2 gap); title bar 24 px; slot pitch 22 px (20 drawn); Main column 158 px; the launch triangle sits in a 19 px dark block at the slot's left edge.
- What is shown: 12 scene rows; the In/Out, Sends and Mixer parts below the grid; returns with no slots; scene tempo shown at the right of the scene name only when it is set.
- Colours: an empty slot is `#2a2a2b` with a `#4a4a4c` Stop square; the Track Status Stop is `#8c8c8c`; the selection is a 1.5 px white outline; a group slot is shaded at 42 % with diagonal stripes; playing is green; record is red.
- A queued clip has an outlined green triangle (the Keys clip in scene 6).

These numbers are the sheet's, not measured from Live. Everything below is what the build still needs.

### Sizes and layout

| # | What | Live 12 | Proposed |
|---|---|---|---|
| M1 | Do the sheet's pixel sizes scale with the window zoom? | Live: my knowledge: all of Live scales with the Zoom preference; slot height does not follow the Arrangement zoom | Use the sheet's sizes at 100 %, scaled by the window zoom |
| M2 | Column width: the sheet uses 104; ADI's vertical mixer strip is 95 (Live 11's 93 measured) | Live: manual 7.2: track width can be dragged at the title's edge, down to a narrow width; reading owed for default, minimum and maximum | One width per column, shared by slots and mixer; default to be measured |
| M3 | How many scenes a new song has | Live: my knowledge: a new Set has 8 scenes; reading owed. The sheet's 12 is its content, not a default | Reading first |
| M4 | The space below the last scene, and vertical scrolling | Live: manual: the grid ends at the last scene, with empty area below; reading owed for scrolling | As Live |
| M5 | The Main column's hidden tempo and signature fields (shown by dragging its left edge) | Live: manual 7.2.1 | The sheet shows tempo only; decide whether the signature shows too |
| M6 | Track Status row height and content (pie with count and length, one-shot time left, monitoring icon, Arrangement miniature, silence) | Live: manual 7.3; reading owed for the exact text and icons (M5-A5C-039) | The sheet shows the pie only |
| M7 | The "Drop Files and Devices Here" area: its width, and what a drop there does | Live: my knowledge: a file dropped there makes a new track with the clip in the slot dropped on; a device makes a new track with it | As Live |
| M8 | The top strip's other controls in the sheet: "Show All groups", I·O/S/R/M/D/X, and two buttons marked H and W | Live: my knowledge: the section toggles (In/Out, Sends, Returns, Mixer, Track Delay, Crossfader) are Live's. "Show" and H/W are not Live's as far as I know | Ask what H, W and "Show" do (Open questions) |

### What a slot shows

| # | State | Live 12 | Sheet / proposal |
|---|---|---|---|
| S1 | Clip at rest | Live: manual 7.1: clip colour fill, name, triangle at the left | Sheet: as Live |
| S2 | Playing | Live: manual: the triangle turns green. Whether the slot also shows progress: reading owed | Sheet: green triangle, darker block. Progress: none until read |
| S3 | Queued to start | Live: manual: the triangle blinks. Blink rate, and whether it follows the tempo: reading owed | Sheet: outlined green triangle. The rate is not settled |
| S4 | Queued to stop | Live: manual: the playing clip's triangle and the track's Stop button blink | Not drawn in the sheet |
| S5 | Queued to record, recording | Live: manual 19: the record circle blinks while waiting; the slot is red while recording | Sheet: red slot with a lighter block (the Lead Vocals slot in scene 7) |
| S6 | Empty, with Stop / without / armed | Live: manual 7.4.2: a Stop square, nothing, or a record circle | Sheet: as Live |
| S7 | Deactivated clip (key 0) | Live: manual: grey | Not drawn: the grey to be chosen |
| S8 | Follow Actions on, and set but switched off | Live: manual 16: a striped or marked launch button; reading owed for the off look | Not drawn |
| S9 | Launch mode or Legato mark | Live: my knowledge: no mark in the slot; reading owed | None |
| S10 | Group slot | Live: manual 7.1: shaded in the left-most held clip's colour | Sheet: stripes at 42 % |
| S11 | Selected slot, a range, picks, the focus | Live: reading owed for how picks differ from a range | Sheet: white outline only |
| S12 | A long name | Live: my knowledge: cut off at the slot's edge | Sheet: cut with a dot ("Lead Voc. 1") |

### Scenes

| # | What | Live 12 | Proposal |
|---|---|---|---|
| C1 | Scene launch button: plain, coloured when the scene has tempo or signature, striped with Follow Actions, blinking when queued (needs E4), green when playing | Live: manual 7.2.1 for the colour. Reading owed: is it green when all, any, or only the last launched scene plays? | Sheet: green triangle on the playing scene, plus a lighter row |
| C2 | Number versus name: an unnamed scene shows its number | Live: my knowledge: an unnamed scene shows its number | Sheet: as Live |
| C3 | Tempo and signature format | Reading owed | Sheet: "98.00" in the value colour |
| C4 | Select Next Scene on Launch | Live: manual 7.2: on by default | Built: `defaultSelectNextSceneOnLaunch` (`commands.hpp` line 36) |

### Clicks, double-clicks and drags

| # | Gesture | Live 12 | Built? |
|---|---|---|---|
| G1 | Click the triangle | Launch on press; Gate and Repeat use the release | Yes (`launchSlot`, `releaseSlot`) |
| G2 | Click the clip body | Select it; the Detail View shows the clip | Selection yes; Detail View no |
| G3 | Double-click a clip | Live: my knowledge: opens the Clip View | No |
| G4 | Double-click an empty slot of a MIDI track | Live: my knowledge: makes an empty MIDI clip; reading owed for its length (the code uses 1 bar, `newSlotClipBars`) | The command exists (Ctrl+Shift+M); the double-click is not wired |
| G5 | Double-click a scene or a track title | Reading owed | No |
| G6 | Click the Stop square in an empty slot | Stops the track | Yes |
| G7 | Click a scene's triangle | Launches the scene; selects the next one | Yes |
| G8 | Drag a clip to another slot | Moves it; Ctrl (Alt on a Mac) copies (manual 41.15). Reading owed: does a drop on a full slot replace it? | Yes; ADI replaces |
| G9 | Drag below the last scene | Reading owed | ADI refuses |
| G10 | Drag a clip to the Arrangement | Live: my knowledge: drag over the view switch to change view, then drop; or use a second window (manual 7.5). With ADR-0269 d2's switch, this matters | No (W4) |
| G11 | Drag an Arrangement clip into a slot | Live: my knowledge: allowed | No (W4) |
| G12 | Drag a file from the Browser into a slot | Makes the clip there | No (W4) |
| G13 | Drag scenes | An insertion line; nonadjacent scenes collapse (manual 7.2) | Yes; the look of the line is not settled |
| G14 | Rubber band from an empty slot | Manual 7.4 | Yes; the look is not settled |
| G15 | Right-click menus of a clip, an empty slot, a scene and a title: items, order, greyed items, the colour palette (swatches, layout, mark) | Reading owed | Commands yes; menus no |
| G16 | Enter with several slots selected | Reading owed | ADI: the focused slot only |

### Colours still to choose

Each one, read from Live's theme and set beside ADI's palette: queued blink (on and off); queued stop; the deactivated grey; the Follow Actions mark; the selection fill (beyond the outline); picks versus range; the drag outline; the copy mark on the pointer; a refused drop; the Back to Arrangement light (the sheet uses the accent colour for the arrow at Main's Stop row).

---

## 4. Build order to a first usable Session View, in pieces

Each piece is shown to the director against sheet 1 (ADR-0269 d1).

| Piece | What | Depends on | Size (my inference) |
|---|---|---|---|
| **0. Storage** | Make the Session tables real in a song (choice A): number, migration, frozen history file, check 9; land `seats/session-chain` on main. Settle the older-build risk (choice C). | E1, E2 | M |
| **1. Engine small adds** | Publish the queued scene in `LaunchStatusHeader` (E4). A `Session` helper for `SceneCaptureSnapshot` (E5). `scene.setColor` (E6). | piece 0 | S |
| **2. The grid, shown** | `SessionViewPanel` in the shell (W1). The two-button switch and Tab (W2). Columns, titles, 12 rows of slots, the scene column, Track Status with the pie position (W3). Draw-only from the `Model`; poll `readLaunchStatus`. | piece 0 | M |
| **3. Play it** | Click to launch and stop. Scene launch. Stop All. Back to Arrangement. All keys. The strip's Launch chooser and Follow-actions switch, and the Control Bar's Launch Quantization (one setting, W6). | piece 2 | S (the commands exist) |
| **4. The Mixer part** | In/Out, Sends, Mixer under the columns (W7): returns, Main, the section toggles; X greyed until MX-15. | piece 2 | M |
| **5. Fill it** | Browser file drops into slots and into the drop area (W4, G12, M7). Double-click to make a MIDI clip (G4). Edits through the built commands: rename, insert, delete, duplicate, copy, paste, drag, colour. Context menus (G15). | pieces 2-3 | M |
| **6. Shape clips** | The Clip View's Launch box and the Scene View (W5). | piece 5 | M |
| **= first usable** | Pieces 0-6: make, fill, play, mix and shape a Session. | | |
| 7. Record | Host the slot recorder in the Session's callback (E3). Session Record, the armed slot's circle, Start Recording on Scene Launch. Recording the performance into the Arrangement. Drags between Session and Arrangement (G10, G11). | piece 3 | L |
| 8. Crossfader | MX-15 with its own minor (E11). | piece 4 | M |
| 9. Tempo-following Warp | The stretcher companion (E7), then E8. | piece 0 | L |

---

## 5. What needs schema minor 1.26, and does it block?

**Needs 1.26** (read in the code, the DDL above):
- every scene;
- every clip in a slot;
- Stop buttons;
- each clip's launch settings and Follow Action;
- each scene's tempo, signature and Follow Action.

That is all of pieces 2 to 7: there is nothing to show without a scene.

**Does not need 1.26:**
- Global launch quantization and the Follow-actions switch. They live in `session_state` (read in the code: `transport_settings.cpp`).
- The crossfader. It needs its own, unreserved minor.

**It blocks**, for the real app. My inference from the code: `session.cpp` lines 2171-2173 switch the launch driver on only when `clip_slots` exists, and only the test fixture creates it.

Read in the code, `adi_daw/collab/RESERVATIONS.md` on main, lines 19 and 32:
- Minors land in order with no gap.
- 1.26 waits for 1.24 (DEV-06, "lands after DEV-03 and 3 December") and 1.25 (DEV-07, after DEV-06).
- Line 19 also says: "If work lands before a lower reserved minor, it takes that number, and the rows it passes move up by one."

So the Session data may land as **1.24**, and the rack macros and modulation become 1.25 and 1.26. Neither has a pull request ("none yet" in the table), so the renumbering costs little. The session chain must change:
- `kSessionSchemaUserVersion` from 1026 to 1024;
- the DDL file name and its header;
- the essential marker's `min_reader` (1026, `session_schema_fixture.hpp` line 41);
- the validator check 9b.

What holds it back is not the number. It is the order of work: ADR-0257 puts the basics first, and RESERVATIONS line 88 lends the seat "after the basics, as one bundle".

---

## For the director

**A. Let the Session View's storage land before the rack macros.**
- Session data takes number 1.24 now; the rack macros and modulation move to 1.25 and 1.26.
- Recommendation: yes, once the basics bundle it rides with is ready.
- Cost: a few hours of renumbering in two chains. The rack macro work, already waiting for 3 December, is untouched.
- Reply "A yes" or "A wait".

**B. F3 beside Tab.**
- ADR-0269 d2 gives Live's Tab and the two-button switch. WIN-01 already holds F3 free for the Session View.
- Recommendation: keep F3 as ADI's addition beside Tab.
- Cost: none; F3 is unused.
- Reply "B yes" or "B Tab only".

**C. Older ADI builds and songs with Session clips.**
- An older ADI build would play Session clips at the song's start.
- Choice 1: build a warning into a patch of the older build.
- Choice 2: you agree never to open new songs in builds from before the Session View.
- Recommendation: choice 2, since you are the only user and you test on current builds.
- Cost: a song opened by mistake in an old Mac build would sound wrong (no data is lost unless it is saved there).
- Reply "C 1" or "C 2".

**D. The first usable Session View without recording into slots.**
- Pieces 0-6 first; Session Record (piece 7) next.
- Recommendation: yes. Recording needs the engine to host the recorder in the audio callback, which is the largest remaining engine job.
- Cost: until piece 7 you fill slots by dragging files, drawing MIDI, copying and capturing, not by recording.
- Reply "D yes" or "D record first".

**E. The crossfader after the first usable view, not with it.**
- The plan puts it with Session View (MX-15).
- Recommendation: after. It needs its own storage number and has no Live reading yet (AWAITING 16).
- Cost: the X toggle stays greyed meanwhile.
- Reply "E after" or "E with".

## Open questions

1. What the sheet's "Show All groups" chooser and its H and W buttons do. They are not Live's as far as I know. Is "Show" ADR-0257 d6's view filter?
2. The strip's "Launch 1 Bar" and the Control Bar's "1 Bar": one setting shown twice? (My inference: yes, both are `transport.launchQuantization`.)
3. A new song: how many scenes (Live, M3), and does a new song start with any?
4. Does the Session column width follow the mixer strip's 95 or the sheet's 104 (M2)?
5. Readings owed from Live 12.4 (window log and AWAITING):
   - the last scene's delete;
   - a group launch and empty held tracks;
   - Enter on several slots;
   - the scene button's "playing" rule;
   - Duplicate and Paste rules;
   - Follow Action chain values;
   - the Insert MIDI Clip length;
   - a drop on a full slot;
   - the blink rate;
   - Track Status text;
   - Stop-button and dormant-scene defaults;
   - L1-L6 and N2-N12.
6. Whether the window chain's head `a3549f134` passes the full Windows run; it is marked `CHECK_PENDING_ALL` in its log.
7. Whether the window chain stays held until the director's word (window log line 3), or lands with the session chain once piece 0 is decided.
