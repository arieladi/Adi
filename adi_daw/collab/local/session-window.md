# Session View, the window side: local rounds 1 to 3 (night of 28 to 29 November)

Round 1: local branch `local/session-window`, made from `origin/held/session-window-chain` (`a3549f134`).
Round 2: local branch `local/session-window-r2`, made from `local/session-window` (`9888bbecc`), because
round 1's branch stays checked out in round 1's worktree. Round 3: local branch `local/session-window-r3`,
made from `local/session-window-r2` (`b70e3a0b3`), for the same reason (round 1's branch is checked out
elsewhere; the round 3 prompt named `local/session-window`, which holds round 1 only: the newest work is
always on the highest `-rN`). GitHub was closed: nothing pushed, every commit stays on these local branches. The held chain's own log is
`origin/held/session-window-log:adi_daw/collab/held/session-window.md`; read it first, this file continues it.

Mission: make the chain certain (merge `origin/main`, a full check, fix what fails), then build the view
itself from the sheet the director agreed on 28 November (ADR-0269 d1 and d2, on `origin/win/adr-0269`;
the sheet is `origin/win/session-sheet-1:adi_daw/collab/window/design/proposals/session-1.html`), on top of
the chain's model and commands. Notes read: `ADI-local/session-view-measures-and-gaps.md` (outside the
repository).

## How to continue

- `git switch local/session-window-r3` in a worktree of this repository (it holds rounds 1 and 2 too;
  if it is checked out elsewhere, make `local/session-window-r4` from it). Build
  place: slot 7, `slot.sh local 7 <core|ui|all> [filter]` from the build tools (the mission prompt names
  them), then `slot.sh wait 7`.
- Quick turns: core `adi_session_view_tests` (the layout); the window checks run inside
  `adi_ui_shell_tests` (the ui leg runs only four named suites: window state, seams, document, shell), and
  alone with `adi_ui_shell_tests --session-view-only` (the panel and, since round 2, the shell).
- What is new:
  - `src/adi/ui/session_view_layout.hpp/.cpp`: `session_view::Layout`, where every part of the sheet stands
    and what a point is (`hit`), free of drawing; in `adi_core` beside the model.
  - `src/juce/ui_session.hpp/.cpp`: `adi::ui::SessionViewPanel`, the view painted from the model through the
    layout; clicks and keys become the commands' `Outcome` for `onOutcome`. Round 2: `paintViewSwitch` and
    `ViewSwitch` (the Arrangement's two-button switch), `onPlaced`, and a key whose command is the
    shell's (`passToShell`) goes on to the shell.
  - `src/juce/ui_shell_session.cpp` (round 2): the root's side; `ui_shell.hpp` declares it (the
    `SessionViewPanel sessionView`, `ViewSwitch viewSwitch`, `SessionLauncher sessionLauncher`,
    `mainView`, `setMainView`, `submitSessionOutcome`, `rebuildSessionView`). In `ui_shell.cpp` only six
    small hooks: the constructor (`wireSessionView`), `resized` (the names bar narrower by the switch, the
    view placed at the end, both hidden under the docked Mix View), `frame` (`sessionFrame`) and
    `keyPressed` (Tab/F3, then the view's keys while it is shown).
  - `src/juce/ui_mixer.hpp/.cpp` (round 2): `MixerPanel::placement` and `placedWheel`, the hook that stands
    the vertical strips under another view's columns.
  - `src/juce/ui_main.cpp` (round 2): the application hands the root the document's engine Session
    (`launchIncarnation`, `readLaunchStatus`, `dispatchLaunchOperations`).
  - `tests/session_view_window_fixture.hpp`, `tests/session_view_shell_fixture.hpp` (round 2): the headless
    window checks, called from `test_ui_shell.cpp`.
  - `tests/test_session_view.cpp`: `sheetLayout()` and `layoutScrolls()` added.

## Steps

| Step | Commit | What | Check | Result |
|---|---|---|---|---|
| merge | `5fff4a0e6` | `origin/main` (`411b3a5ca`) merged into the chain: two commits, no conflict (RESERVATIONS, win.md, DEFERRED). | slot 7, "all", MSVC Debug, warnings as errors; five validators passed | core built; 312 of 314 passed. `adi_scan_cache_tests` (two refresh timing checks, 334 s) and `adi_ui_document_tests` ("first save names the active project", "opening yields to the owner between slow plug-in loads", 368 s) failed. ui built; 3 of 4 passed, `adi_ui_document_tests` failed again on the slow plug-in loads check (97 s). Nothing of this chain is in either suite; see the rerun below. |
| layout | `ae4f5b30f` | `session_view::Layout` and its core checks. | slot 7, core, filter `adi_session_view_tests\|adi_scan_cache_tests\|adi_ui_document_tests` | build FAILED: the layout header used `MainView` without including `session_view_commands.hpp` (fixed in the next commit) |
| panel | `3f6a3255f` | `SessionViewPanel`, the window checks, the include fix. | slot 7, "all", MSVC Debug, warnings as errors; five validators passed | core built; 308 of 314 passed, `adi_session_view_tests` among them (10 s). Failed, none touching this work (a timing fixture or a timeout under eight sessions' load): `adi_ui_document_tests` (first save names the active project, 628 s), `adi_warp_playback_tests` (prime warped project), `adi_clip_playback_tests` (timeout at 600 s), `adi_link_playback_tests` (four performed-history checks), `adi_agent_log_tests` (three child writers, as in the held rounds), `adi_library_tests` (timeout at 121 s). ui built (MSVC, JUCE, warnings as errors on `ui_session.cpp`); 4 of 4 window suites passed, `adi_ui_shell_tests` with the Session View checks. |
| no mark | `d3d4fb714` | The Follow Actions mark taken out of the slot (the sheet draws none; no new look). This log. | slot 7, "all" with the core filter of the six suites above and `adi_session_view_tests`; validators passed | core built; 4 of 7 passed: `adi_session_view_tests`, and alone `adi_ui_document_tests`, `adi_warp_playback_tests`, `adi_clip_playback_tests` now pass (so their failures above were the load). Still failing: `adi_agent_log_tests` (the same three writer checks), `adi_link_playback_tests` (three other performed-history checks), `adi_library_tests` (timeout at 121 s). ui built; 4 of 4 window suites passed. |
| main alone | `411b3a5ca` (`origin/main`, detached for the check only) | nothing: the three suites still failing, on main without this chain | slot 7, core, filter `adi_agent_log_tests\|adi_library_tests\|adi_link_playback_tests` | 0 of 3 passed: the same agent log checks, link playback (eight checks this time), the library's timeout. They are main's under tonight's load, not this chain's. The agent log's fix is `ab0196602` ("Let agent log writers queue behind each other"), on `origin/win/adr-0269`, not yet on main. |
| r2: shell | `a8e4aadf4` | Round 2. The Session View in the shell: Tab, F3, the two-button switch on both views, the model rebuilt after each change and the status read each frame, edits through the OpSubmitter, launches through the application's launcher; the shell checks (`session_view_shell_fixture.hpp`). | slot 7, ui; validators passed | ui built (MSVC, JUCE, warnings as errors); 2 of 4 window suites passed. `adi_ui_shell_tests`: every Session check passed, but "generation-change frame allocates zero" (and its groups twin) FAILED: the frame read the store (`tableExists`) after each change. Real, mine; fixed in the next commit. `adi_ui_document_tests`: first save names the active project, slow plug-in loads (the load, as in round 1). |
| r2: mixer | `95e4e86bb`, `1dc0587bf` | `MixerPanel::placement`: the Mixer View's strips under the Session View's columns; the store read once, on the first frame; a check that says where the strips stand when it fails. | slot 7, ui (at `b18f527f9`, the log after them); validators passed | 3 of 4 passed; both allocation checks pass again. `adi_ui_shell_tests`: one FAIL, "the mixer strips stand under the Session View's columns, Main's under the scenes": the two track strips stood under their columns, Main had none. `adi_ui_document_tests` passed this time (its round 1 failures were the load). |
| r2: Main | `3cef02cda` | The placed strips come from the project's tracks, Main among them (I took the missing strip for the lanes' rows leaving Main out). | slot 7, all; validators passed | core built; 307 of 314 passed. Failed, none touching this round (round 2 changes nothing in `adi_core`): `adi_agent_log_tests` (the three writer checks, main's, see "main alone"), `adi_link_playback_tests` (tempo checks, main's), `adi_scan_cache_tests` and `adi_ui_document_tests` (the load, as in round 1), and three new to this log: `adi_recording_commands_tests` ("prime recorded clip"), `adi_project_files_tests` ("a busy external writer refuses promptly"), `adi_app_control_tests` ("receive its WebSocket reply"); rerun alone below. ui built; 2 of 4: `adi_ui_document_tests` (slow plug-in loads, the load) and `adi_ui_shell_tests` with the same one FAIL: still no Main strip. The cause was the check, not the code: the check's song (`Store::create` in this suite) has no Main track at all. |
| r2: test's Main | `16022c5a9` | The check's song gets its Main track (as a new song has one), so Main's strip under the scenes is really checked; a title drag in the Session mixer part moves nothing until the drop reads the placed boxes (Unfinished 3). | slot 7, all, core filter of the five suites above that are not main's, and `adi_session_view_tests` | core built; 5 of 6 passed: alone, `adi_recording_commands_tests`, `adi_project_files_tests`, `adi_app_control_tests` and `adi_scan_cache_tests` pass (their failures above were the load), and `adi_session_view_tests`. `adi_ui_document_tests` failed on one check, "opening yields to the owner between slow plug-in loads" (452 s; a timing check, failing in every run tonight under eight sessions, passing alone in round 1). ui built; 3 of 4 passed: **`adi_ui_shell_tests` passed whole, every Session View check with it**; `adi_ui_document_tests` the same one timing check. |
| r3: start | `b70e3a0b3` | Round 3. `origin/main` has not moved since `411b3a5ca` (already merged), so no merge. | slot 7, **"all", unfiltered**; five validators passed | core built; 309 of 314 passed. Failed: `adi_agent_log_tests` (the three writer checks, main's), `adi_library_tests` (timeout at 121 s, main's), `adi_scan_cache_tests` ("cancellation reaps the child", 304 s: load), `adi_ui_document_tests` (slow plug-in loads: load), and new to this log `adi_acceptance_wts01` (2a: "the input came faster than it could be written, and the take was stopped": the recorder's disk writer fell behind under eight sessions; nothing of this chain records). ui built; **4 of 4 passed**. |
| r3: drop | `d75a4eac8` | `MixerPanel::trackDropAt` reads the placed strips (Unfinished 3 of round 2): a title drag in the Session mixer moves the track. | with the next row | |
| r3: capture | `7c3c66d27` | Capture and Insert Scene in the window (Unfinished 1 of round 2); the shell checks for the drop and the capture. | with the next rows | |
| r3: pie | `738283198` | The Track Status pie follows the loop's position (gaps note W3; Unfinished 5 of round 2). | with the next row | |
| r3: double-click | `2fcbd28ca` | A double-click on an empty MIDI slot inserts a MIDI clip there (gaps note G4). | slot 7, "all", core filter `adi_session_view_tests\|adi_acceptance_wts01\|adi_scan_cache_tests\|adi_ui_document_tests\|adi_session` (11 suites); validators passed | core built; 9 of 11 passed, `adi_session_view_tests` (the pie's checks) and every `adi_session*` suite and `adi_scan_cache_tests` among them. Failed: `adi_acceptance_wts01` (2a, the same recorder overrun, and 6a, which measures the gain over that cut-short take) and `adi_ui_document_tests` ("first save names the active project", load as in round 1). ui built; 3 of 4 passed: **`adi_ui_shell_tests` passed whole** (the drop, the capture, the pie and the double-click checks with it); `adi_ui_document_tests` the slow plug-in loads timing check. |
| r3: meter | `e8c9edf12` | A new Session MIDI clip is one bar of the song's first meter (`context.barTicks` from the arrangement's meters), no longer always 4/4. | in the last row's "all" | |
| r3: wts01 | `776fc3771` | nothing: `adi_acceptance_wts01` again | slot 7, core, filter `adi_acceptance_wts01$\|adi_ui_document_tests` | 0 of 2: wts01 the same 2a and 6a (70 s, beside the document suite); the document suite the slow plug-in loads check. |
| r3: wts01 on main | `411b3a5ca` (`origin/main`, detached for the check only) | nothing | slot 7, core, filter `adi_acceptance_wts01$` | 1 of 1 passed (40 s). |
| r3: wts01 alone | `9fedda959` | nothing | slot 7, core, filter `adi_acceptance_wts01$` | **1 of 1 passed** (38 s): alone it passes on this chain as on main; its failures beside other suites are the recorder's disk writer under load (it passed in every "all" of rounds 1 and 2). |
| r3: end | `fbea83079` (all of round 3's code) | nothing new | slot 7, **"all", unfiltered**; five validators passed | core built; **311 of 314 passed**, `adi_acceptance_wts01`, `adi_session_view_tests` and every `adi_session*` suite among them. Failed: `adi_agent_log_tests` and `adi_link_playback_tests` (main's, see "main alone"), `adi_project_files_tests` ("a busy external writer refuses promptly", load; rerun alone below). ui built; 3 of 4 passed: **`adi_ui_shell_tests` passed whole**; `adi_ui_document_tests` the slow plug-in loads timing check. |
| r3: files alone | `fbea83079` | nothing | slot 7, core, filter `adi_project_files_tests` | **1 of 1 passed** (load, as in round 2). |


## What was built

**The layout** (`Layout::place(model, width, height, mixerPart, scroll, firstRow)`), all in the view's logical
pixels at 100 %, the sheet's numbers (`Measures`, `sheetMeasures()`):

- the strip over the tracks at 5, 20 high: the Launch chooser at 56 (64 by 16), the Follow Actions switch at
  216 (26 by 12), the two-button switch 58 wide at the right edge less 6, each half 27 by 16, Session at its
  left (ADR-0269 d2);
- titles at 40, 24 high; slots from 66, every 22 (20 drawn); columns every 104 (102 drawn) from 6; the 19 px
  launch block at a slot's left, the 7 px Stop square 6 in;
- the tracks (clips and groups) scroll sideways under the area left of the returns; the returns (no slots,
  one body) and the Main column (158) stay at the right; "Drop Files and Devices Here" from the last track
  to the returns;
- a group's bar over its own title and those it holds: the outermost 7 above the titles, 3 high (the sheet);
- the Track Status row where the slot area ends (with the mixer part: 8 above it), its Clip Stop 8 px, 17
  from the column's right; Main's Stop All 8 in, Back to Arrangement at its right;
- `hit(x, y)` names the part (launch block, slot, title, Track Status, its Stop, scene launch, scene, Stop
  All, Back to Arrangement, the switch's halves, the Launch chooser, the Follow Actions switch, the drop
  area, the ground); `scrollXToShow` and `firstRowToShow` keep a column and a scene in view.

**The panel** (`SessionViewPanel`): paints the grid, the group bars, the returns, the drop words, the Main
column with the scenes (a scene without a name shows its number; tempo and signature at the right in the
value colour when they are on), the Track Status (the pie with the loop count while a Session clip plays),
the strip and the switch. Slot states as the model gives them: a clip at rest in its colour with the ink
triangle; playing: the triangle green, the block darker; queued to start: the sheet's outlined green
triangle, blinking (`setBlinkOn`, the owner's clock); queued to stop: the green triangle blinking and the
track's Clip Stop blinking green; recording: the slot red with a lighter block; queued to record: the record
circle blinking; an armed track's empty slot: the record circle; an empty slot: its Stop square, or nothing
where it was removed; deactivated: grey (`mutedClip`); a group slot: shaded in the held clip's colour with
the sheet's stripes; the selection: the sheet's outline round a slot, a title or a scene row.

Clicks go through the commands' mouse paths: a launch block launches (and its release goes to
`releaseSlot`), a slot's body, a title and a scene select (`click`, with Shift and Ctrl), the Clip Stop,
Stop All and Back to Arrangement launch their ops, the switch's halves ask for their view, the Launch chooser
and the Follow Actions switch call the owner. Keys through `commandForKey` (Tab switches unless Use Tab Key to
Move Focus is on; Enter's release through `keyStateChanged`). A selection with no edit is applied by the
panel and scrolls the grid to keep it in view; everything else goes to `onOutcome`.

Colours are the theme's roles (no new look, ADR-0243): the ground `browserEdge` (#202020 in Dark, the
sheet's), an empty slot `panel`, its Stop `outline`, the Track Status `band`, its Stop `textDim`, a return's
title between `text` and `textDim`, Main's title `textBright`, playing `play`, recording `record`, the
selection `textBright`, the switch `group`/`groupEdge` and `accent`.

**The checks.** Core (`adi_session_view_tests`): every box of the sheet at 1576 by 702 with the 342 px mixer
part, the hit test of each part, the layout without the mixer, sideways and vertical scrolling and their
clamping. Window (`adi_ui_shell_tests`, software rendering, no peer): the picture is the same each time;
names are words, and with every word masked two grids that differ only in names give the same picture; an
empty slot, a removed Stop, an armed slot, a clip at rest, a deactivated clip, a group slot, a return, the
switch and the Follow Actions switch in their colours; playing turns the triangle green and changes only
its slot, Track Status and scene; a queued clip blinks and a playing one does not; recording is red; a click
selects and outlines; clicks on a launch block, a scene, a Clip Stop, Stop All, Back to Arrangement and the
switch give their outcomes; Tab, Use Tab Key to Move Focus, Down, Enter and Ctrl+I; scrolling keeps the
selection in view.

**Round 2: the view in the window** (`ui_shell_session.cpp`, six hooks in `ui_shell.cpp`):

- **Behind the Session tables.** The root reads once, on its first frame, whether the song holds
  `clip_slots` (`sessionAvailable`). Without them nothing changes: no switch, Tab and F3 as before, and
  `setMainView(Session)` is refused with the reason in the Status Bar. Until the storage (1.26, the gaps
  note's choice A) is active, only the tests make such a song.
- **The switch.** Tab (with Use Tab Key to Move Focus off) and F3 through `commandForKey`, wherever the
  focus is in the window; the panel's own switch in the Session View; in the Arrangement `ViewSwitch`, the
  same drawing (`paintViewSwitch`) with the Arrangement's half lit, 58 by 20 at the right end of the bar
  over the track names (the bar narrower by it), shown only while the song can hold a Session View.
  Switching to the Session View closes a docked Mix View first (both take the same place).
- **The place.** The Session View takes the arrangement's place, its track controls, their strip and the
  Mixer View (the union of their boxes); the Browser, the Clip View, the Device View and the Info View
  stay, as on the sheet. Back in the Arrangement every part is where it was (checked).
- **The model.** Rebuilt from the store (`rows::readModel`, `readLaunchData`, the strip's two settings from
  `readTransportSettings`) when the view opens, after each of its edits, and after every change of the
  project while it is shown; never in an Arrangement frame, which still allocates nothing. Each frame
  while shown: the launcher's status (`applyStatus`, rows sized only when the tracks grow), the launch
  incarnation into the commands' `Context`, the blink phase (250 ms on the window's clock).
- **What the view asks for** (`submitSessionOutcome`): `edits` as one batch through `submitEdits` (one step
  of Undo); with `copies` through `prepareEdit` and `commitEdit`, the step named by the outcome's label;
  the selection an edit names applied after the rebuild; `launches` through `sessionLauncher.dispatch`
  (outside Undo; checked: no step made); the clipboard kept by the root, its images taken at once
  (`snapshotClipboard`) so a Paste after a Cut still has them; a slot or title selected selects its track
  for the window (the Device View follows, as Live's); `view` switches. A key whose command is the
  shell's (`passToShell`: a title's Delete, Duplicate, 0) goes on to the shell's commands.
- **The strip's settings.** The Launch chooser opens Live's Global Quantization list (None to 1/32) and sets
  `transport.setLaunchQuantization`; the Follow Actions switch flips `session.setFollowActionsEnabled`;
  both outside Undo, as the ops are.
- **The launcher** (`ui_main.cpp`): the document's engine Session: `launchIncarnation`, `readLaunchStatus`,
  `dispatchLaunchOperations` (a refusal says its first issue).
- **The mixer part.** With the Mixer shown (the Mixer View's switch and height, Ctrl+Alt+M), the Session
  View leaves its mixer part at the foot and the Mixer View's strips stand in it under the columns,
  through `MixerPanel::placement`: a track's strip at its column (102 wide), Main's under the scenes
  (158), a track scrolled even partly out of the area left of the returns without one; the wheel over
  the strips scrolls the grid. The height is the Mixer View's, kept at least 160 below the strip for the
  slots.
- **The checks** (`session_view_shell_fixture.hpp`, in `adi_ui_shell_tests` and its `--session-view-only`
  mode): a song without the tables keeps the Arrangement on Tab and F3 and shows no switch; with them the
  switch stands at the top right of the tracks with the Arrangement's half lit; Tab, the panel's Tab, F3,
  both switches; the view in the arrangement's place; the song's tracks, scenes and slots in the model;
  Ctrl+I from the window is one step of Undo and Undo is followed; a launch block's click reaches the
  launcher and makes no step; the launcher's status frame reaches the view; the mixer strips under the
  columns and Main's under the scenes; back in the Arrangement everything where it was.

**Round 3:**

- **A title drag in the Session mixer** (`ui_mixer.cpp`, `MixerPanel::trackDropAt`): each row's strip is
  read from `placement` when another view stands the strips, so a drop lands before or after the track
  whose column it is over, into a group on a group title's middle, at the foot past the last track, as in
  the Mixer View. The sheet's 2 px gap between two columns belongs to the column on its left; the drop
  line fills the gap (`TitleDrop::width` outlines a group's title at its placed width). The guard of
  round 2 is gone. `trackDropAt` and `TitleDrop` are public, for the checks.
- **Capture and Insert Scene** (Ctrl+Shift+I, `captureAndInsertScene` in `ui_shell_session.cpp`): the
  root reads the launcher's status (once more when the tracks grew), takes the launcher's
  `publication` (the Session's realised applied sequence and the journal head) and the incarnation,
  prepares with `engine::prepareCaptureAndInsertScene` below the selected scene, and commits through the
  OpSubmitter (one step of Undo, "Capture and Insert Scene") with the launcher's `commitCapture`
  (`engine::commitCaptureAndInsertScene` with the Session: the playing clips move to their copies
  without a retrigger); unset, the edit lands alone. The new scene is selected. Refusals in the Status
  Bar: no engine; nothing playing in the Session View; the engine has a change still to take. The
  application (`ui_main.cpp`) gives both doors.
- **The pie** (`TrackLive::sourceTick`, `loopStartTick`, `loopFraction()`): sweeps clockwise from the top
  as far as the loop has played; 0 before the loop's start; a clip that does not loop keeps the sheet's
  fixed 250 degrees.
- **A double-click on an empty slot of a MIDI track** (`SessionViewPanel::doubleClick`): selects it and
  runs Insert MIDI Clip there (one bar). On an audio track's empty slot, a clip or a Stop square: nothing.
  A new Session MIDI clip is one bar of the song's first meter (`context.barTicks`, from the
  arrangement's meters), no longer always 4/4.
- **The checks**: `session_view_shell_fixture.hpp` (the drop places at the gap and past the last column; a
  real title drag of Keys onto Bass's right half moves Keys after Bass, the columns follow, Undo; the
  capture refused without the publication and with a stale one, then a copy of the playing clip in a new
  scene below the selected one, the new scene selected, one step of Undo, Undo); `test_session_view.cpp`
  (the loop position and fraction); `session_view_window_fixture.hpp` (the pie changes with the position
  and nothing else; the double-click cases).

## Decisions taken (and why)

- **Round 3: the head of the publication is the journal's head now.** The Session keeps no head of its
  own; it realises the project's applied batches in order, so when its realised sequence is the
  project's (which the preparation checks) the graph is the song at the journal's present head. When the
  engine still has a change to take, the preparation refuses and the Status Bar says to wait.
- **Round 3: the capture's refusals in plain words**, matched from the engine's reasons (a reason not
  matched is shown as the engine gives it), so nothing technical reaches the Status Bar for the two
  common cases.
- **Round 3: the gap between columns is the left column's for a drop.** Some column must own it; the
  left one gives "after this track" there, the same drop the right one's left half gives.

- **The layout is its own drawing-free class in `adi_core`**, beside the model, so every measure is checked
  on every platform without JUCE, and the panel only paints what it says.
- **The panel does not touch the project.** It hands the `Outcome` to its owner, as the chain's commands were
  built for: edits through `OpSubmitter` (copies through `prepareEdit`), launches through
  `dispatchLaunchOperations`. Only a selection without an edit is applied in the panel, because selection is
  the window's state (ADR-0021).
- **Returns and Main stay at the right; tracks scroll beneath.** As Live's Session View does.
- **The Follow Actions mark is not drawn.** The sheet draws none and the look of one is not agreed; the slot's
  `follow` fact is there for it.
- **Round 2: the root's Session side is its own file** (`ui_shell_session.cpp`), so `ui_shell.cpp`, which
  other chains change tonight, has six small hooks only.
- **Round 2: availability is read once.** A frame of the Arrangement must allocate nothing (the shell's
  own check caught the first version); no edit makes or drops the Session tables, a migration on opening
  does, and an opened song is a new root.
- **Round 2: no Status Bar word for Tab in a song without a Session View.** Today's behaviour stays exactly
  (Tab does nothing there); the switch is not shown there, so it cannot be asked.
- **Round 2: what has no window yet says so.** Capture and Insert Scene, the name editor (Ctrl+R) and
  Session Record into a slot are the commands' outcomes but not wired: each says in the Status Bar that
  it is not wired yet, rather than doing nothing.
- **Round 2: a new branch name.** Round 1's `local/session-window` stays checked out in round 1's
  worktree; round 2 works on `local/session-window-r2`, made from it, as the other sessions' second rounds
  do (`local/sampler-r2`, `local/shaper-r2`).
- **The window checks live in `adi_ui_shell_tests`** because the ui leg of the build PC runs only four named
  suites; a fifth suite would never run there.

## State of the full check

**Round 3, at `fbea83079`** (the log's commits after it change no code): an unfiltered "all" ran on it.
Core 311 of 314, ui 3 of 4. What remains, and why:

- `adi_agent_log_tests`, `adi_link_playback_tests`: fail on `origin/main` alone at `411b3a5ca` the same way
  (round 1, "main alone"); the agent log's fix is `ab0196602` on `origin/win/adr-0269`.
- `adi_ui_document_tests`, "opening yields to the owner between slow plug-in loads": a timing check that
  failed in every run tonight under eight sessions' load and passed alone in round 1; nothing of this
  chain is in it.
- `adi_project_files_tests`, "a busy external writer refuses promptly": a timing check; it passed alone
  in round 2 and again alone in round 3 ("r3: files alone").
- `adi_acceptance_wts01` failed in two filtered runs beside other suites (the recorder's disk writer
  fell behind) and passed alone and in the last "all".

Every suite this chain touches passed in the last "all": `adi_session_view_tests` and
`adi_ui_shell_tests` (the panel and the shell checks, round 3's with them). Linux and macOS not run (no CI
tonight): round 3 was written for `-Wconversion`, `-Wshadow`, `-Wsign-conversion` (casts spelled, no
local named after a member function), unproved there.

Round 2, at `16022c5a9` (the log's commit after it changes no code): the last "all" ran at `3cef02cda`
(307 of 314 core, 2 of 4 ui), and the code change after it (`16022c5a9`: the shell check's Main track and
the title-drag guard, both in the ui leg only) ran in "all" with a core filter: the ui leg whole (3 of 4)
and every core suite that had failed for other reasons than main's own. What remains, and why:

- `adi_agent_log_tests`, `adi_link_playback_tests`: fail on `origin/main` alone at `411b3a5ca` the same way
  (round 1, "main alone"); the agent log's fix is `ab0196602` on `origin/win/adr-0269`.
- `adi_ui_document_tests`, one check, "opening yields to the owner between slow plug-in loads": a timing
  check that failed in every run tonight under eight sessions' load and passed alone in round 1. Round 2
  touches nothing it runs (the root's Session side is in `adi_ui_shell` only, and this suite builds no
  root).

Every suite this chain touches passed: `adi_session_view_tests` and `adi_ui_shell_tests` (the panel and
the shell checks). Linux and macOS not run (no CI tonight).

## Unfinished

1. Done in round 3 (Capture and Insert Scene). Not proved: the application's `commitCapture` with a real
   engine Session (the handover); the engine's own suite `adi_capture_scene_tests` proves the helper,
   the shell check proves the window's path without the engine.
2. **The name editor** (Ctrl+R, a double-click) and **Session Record into a slot**: their looks are not on
   the sheet (held log, items 19 and 33 to 38); the outcome says so in the Status Bar.
3. Done in round 3 (the title drop in the Session mixer).
4. Rubber band, drags of clips and scenes, context menus: the commands exist (`rubberBand`,
   `dropSlots`, `dropScenes`, `recolour`, `renameTo`); their looks are on the sheet's list and not drawn.
   Of the double-clicks, round 3 built the empty MIDI slot's (G4); **a clip's double-click** (G3: Live
   opens it in the Clip View) is not built: the Clip View follows the Arrangement's selected clip
   (`chosenClip` in `ui_shell.cpp`, a clip span on a track's lane), and a Session clip has no lane; the
   Clip View needs a way to show a clip by id first (gaps note W5, G2).
5. Done in round 3 (the pie). A one-shot's time left (`remainingSamples`) is carried but not drawn: Live
   shows it as text; the reading is owed (gaps note M6).
6. **The main view is not saved** with the window's state: a song opens in the Arrangement. Live saves the
   view with the Set. Saving it is a `WindowState` field (`window_state.hpp`, its JSON), left for when the
   storage is active; see "For the director", L.
7. The Control Bar's quantization item still reads "Unavailable until Session View can launch clips"; it
   should become the same Global Quantization chooser as the strip's once a saved song can hold a Session.
   Round 3 looked: the Arrangement's frame may not read the store (the shell's "generation-change frame
   allocates zero" check), and the setting is not in the engine's snapshot; it needs
   `launchQuantization` in the snapshot (engine side) before the bar can show it in the Arrangement.
8. Linux and macOS have not built round 2 (no CI tonight): it was written for `-Wconversion`, `-Wshadow`
   and `-Wsign-conversion` (no local named after a member function, casts spelled), unproved there.

## Next round

Start with: an unfiltered "all" on the head of `local/session-window-r3` (slot 7); merge `origin/main`
if it moved. Then, of what needs no new look: the Clip View showing a Session clip by id (for a slot's
selection and its double-click, gaps note G2, G3); the Control Bar's Launch Quantization once the
snapshot carries the setting (Unfinished 7, an engine field first: write "Reserve" if it needs a
schema change).

## Reserve

Nothing: no schema minor, ADR, register id or op name was taken.

## For the director

Measures the sheet does not give, taken from Live 12 or from today's look, each to correct by its letter:

A. **Track Status row at the foot of the slot area**, with empty ground between the last scene and it (Live);
   the sheet shows twelve full rows, so the two agree there. Reply "A yes" or say where it goes.
B. **Column width.** The sheet's column is 104 (102 drawn); ADI's vertical mixer strip is 95 (Live 11's 93,
   measured). Live uses one width for a track's slots and its mixer strip. Recommendation: the sheet's 104
   for both in the Session View, the Arrangement's Mixer View keeps 95 until its own sheet says. Reply "B
   104", "B 95" or "B one width everywhere". Round 2 built the recommendation: the Session mixer's strips are 102 wide.
C. **Blink.** Queued launches, stops and recordings blink; the rate is not on the sheet. Recommendation: Live's
   (a reading owed; until then twice a second, on the window's clock). Reply "C yes" or give the rate.
D. **Scene tempo and signature text**: "98.00" and "7/8" at the scene's right in the value colour, both when
   both are on ("98.00 7/8"). The sheet shows only a tempo. Reply "D yes" or the format.
E. **Wheel**: up and down by one scene a notch, sideways (or with Shift) by pixels, as the Arrangement's. Reply
   "E yes" or Live's reading.
F. **Colours from roles**: the return title between the text and dim greys (the sheet's #b7b7c2), Main's
   title the bright text (#e8e8ee), the selection outline the bright text (the sheet's white). Reply "F yes".
G. **The strip's other controls on the sheet** ("Show All groups", the I·O S R M D X toggles, H and W) are not
   built: H, W and "Show" are not Live's as far as known (the gaps note, open question 1). Reply with what
   they do, or "G leave them out".
H. **Deeper groups**: the sheet draws two levels of group bars; a third and further level steps 4 px nearer the
   titles. Reply "H yes".
I. **F3 beside Tab** (the held log's A, still open): kept, as `commandForKey` has it. Reply "I yes" or "I Tab only".
J. **The Arrangement's switch** stands at the right end of the bar over the track names, level with the
   beat ruler, the bar narrower by it (the Arrangement's sheet does not draw it); its Arrangement half is
   lit the way the Session's is on the Session sheet. Reply "J yes" or say where it goes.
K. **The Session mixer's height** is the Mixer View's (one height for both, as one switch shows both),
   kept at least 160 below the strip for the slots. Reply "K yes" or "K its own height".
L. **The main view saved with the song** (Live does): recommended once the Session storage is active.
   Reply "L yes" or "L no".
M. **A scrolled track's strip**: a track partly scrolled under the returns shows no mixer strip until it
   is wholly in view (Live clips it). Reply "M yes" or "M clip it as Live".
N. **Switching to the Session View closes a docked Mix View** (both take the same place; Live has no Mix
   View). Reply "N yes" or "N refuse instead".
O. **(Round 3) A title dropped on the 2 px gap between two Session columns** goes after the left track (the
   same place as the right track's left half); the drop line fills the gap. Reply "O yes".
P. **(Round 3) Capture and Insert Scene selects the new scene** (as Insert Scene does in Live, as far as
   known; a reading is owed), and refuses with a word in the Status Bar when nothing plays in the Session
   View. Reply "P yes" or Live's reading.
Q. **(Round 3) The pie**: it fills clockwise from twelve o'clock as the loop plays; a clip that does not
   loop keeps the sheet's drawing until Live's one-shot display is read. Reply "Q yes" or Live's reading.
R. **(Round 3) A double-clicked empty MIDI slot** gets a one-bar clip in the song's first meter, looped
   (Live's, as far as known: one bar; the length is a reading owed, gaps note G4). Reply "R yes" or the
   length.
