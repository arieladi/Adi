# Readings of Ableton Live 12, 27 November 2026

The answers to `adi_daw/collab/prompts/2026-11-27-live-readings.md`, done in Live itself on Windows 11.

- **Live's version:** Ableton Live 12 Suite 12.4 (the program file's version reads 12.4).
- **The default Set looks like Live's factory default:** two MIDI tracks (1 MIDI, 2 MIDI), two audio tracks
  (3 Audio, 4 Audio), two returns (A Reverb, B Delay) and Main, 120 BPM, 4/4. No user template is in the
  User Library's Templates folder. The new Set opens in the Session View; Tab shows the Arrangement.
  Its loop brace is at 3.1.1 with a length of 4.0.0.
- **The screen:** 1920 x 1080 at 100 %. Live is maximised. All positions below are screen pixels.
  The Arrangement's lanes run from x 344 to x 1619, so they are 1275 px wide. The track headers start
  at x 1620.
- Every reading used a new Set. Nothing was saved over an existing Set, no Setting was changed, and the
  library was not touched.

| R | What Live 12 does | How it was observed |
|---|---|---|
| R1 | **A new Set opens fully zoomed out.** The lanes are 1275 px wide. The left edge is bar 1 and the right edge is about bar 82.3, so a bar is **15.68 px** (16 bars = 251 px). **A label every 4 bars:** 1, 5, 9 … 81. An unlabelled 1 px tick falls halfway between labels (bars 3, 7, 11 …), and every label has a 6 px tick at its left. Pressing - does not zoom out further. With narrower lanes (733 px, window 1394 wide, 27 Nov) the fully zoomed-out view showed about 58 bars at 12.6 px per bar, so the outermost zoom is neither a fixed bar count nor a fixed px per bar. | Pixel profile of a lane row and of the ruler, in a capture of the window. |
| R2 | **The grid text** sits in the lowest row of the lanes, the Main track's row (y 758–774). It is **right-aligned against the lanes' right edge**: the text spans x 1590–1615 and y 759–771, 4 px from the lanes' right edge and 1 px below the row's top. It is bold grey, 13 px tall, and reads **"1/1"** in a new Set. **The time ruler** is a separate strip below the Main row (y 777–792), the full width of the lanes. Its labels read "0:00", "0:10", "0:20" … (m:ss, every 10 s at the new Set's zoom). Each label has a short tick at its left. The insert marker shows as a cyan triangle on this ruler. The bar ruler, with the bar numbers, is at the top of the lanes (labels at y 114–120), above the loop brace row. | Pixel bounds read from the capture. |
| R3 | **Each zoom step is about ×1.6.** There are 30 steps from fully out to the closest zoom, centred on the insert marker. Measured levels: see the table below this one. **The grid** is the finest power-of-two note value whose lines are at least about 14 px apart (accepted spacings were 14.1–27.6 px; 12.9 px was refused). **The bar ruler's label step** is the finest of 4 bars, 2 bars, 1 bar, 1 beat, an eighth and a sixteenth that leaves room for its text. Bar and beat labels ("21", "21.2") need about 40 px; bar.beat.sixteenth labels ("21.1.3") need about 80 px. **Nothing finer than a sixteenth is ever labelled.** The time ruler's labels step 1-2-5 (10 s, 5 s, 2 s, 1 s, 500 ms … 1 ms). They are m:ss down to 1 s, then **m:ss:mmm** ("0:40:500"). **Past 1/16384 (step 22 and closer) the grid text is blank and no grid lines are drawn.** | 30 keypresses of +, capturing the window after each. Lines, labels and grid text were read from each capture. |
| R4 | **Every grid line is 1 px wide;** only the brightness differs. The lane's background alternates between two shades in bands (lum 72 and 79 in an empty lane). The bands are 16 bars wide when fully zoomed out, 4 bars at 65 px per bar, 1 bar at 165 px per bar and 1 beat from 672 px per bar. **Bar lines are darkest** (lum 51 on the 72 band, 55 on the 79 band). **Beat lines are lighter** (58 / 63). **Finer lines are lightest** (64 / 70). There is no thickness difference. | Luminance along a lane row at five zooms, matched to the musical position of each line. |
| R5 | **Follow is off in a new Set.** The Follow button, left of the position field, is unlit. Playing from bar 21 to 25.3.2 ran the playhead off the right edge (bar 24.4) and the view did not move. The button's Info View text gives the shortcut **Shift+Alt+F**, and says Follow can scroll continuously or page by page, as set in Display & Input. | Played 9 s at a 1/16 zoom and compared the view. |
| R6 | **While playing, a click in an empty part of a lane at a later bar moves only the insert marker** (the Status Bar reads "Insert Mark 41.1.1 (Time: 1:20)"); playback goes on unbroken (2.1.1 → 2.2.4). **A click in the scrub area** (the strip just above the tracks, between the bar numbers and the first track; its Info View title is "Scrub Area") **makes playback jump** there, launched on the global quantization (1 Bar): clicked at bar 61 while at 9.3.4, playing at 61.1.2 half a second later; the insert marker stays where it was. A click on the bar-number row itself (the "Beat/Time Ruler": drag to scroll and zoom) does nothing to playback. **While Arrangement Record runs**, a lane click moves the insert marker and recording goes on; **a scrub-area click is ignored**: clicked at bar 71 while recording at 21.3, still recording at 23.1.1 2.5 s later. | Position field read before and after each click; Status Bar and Info View read. |
| R7 | **The first Stop stops where it is**: the position field keeps the stop point (22.3.2) and the playhead line stays there. **A second Stop returns the position to 1.1.1** (the Stop button's Info View: "[Double-Click] Stop and Return Song Position to 1.1.1"). **Space after a stop starts from the insert marker, not from the stop point**: stopped at 22.3 with the insert marker at 21, Space started again at 21. After the double Stop, Space started at 1.1.1. **Shift+Space after a stop continues from the stop point**: stopped at 2.3.2, Shift+Space was at 2.4.4 0.6 s later. | Position field read 0.4–0.6 s after each press. |
| R8 | **Home moves the insert marker to 1.1.1 and scrolls the view so bar 1 is at the left edge**; the zoom stays. **Typing a far position into the Control Bar's position field** (61, Enter, while stopped) sets the position to 61.1.1 but **does not scroll the view**. **Create > Add Locator while stopped puts the locator at the song position** (61), not at the insert marker (1.1.1); the Set button then reads "Del". The jump to a far locator: see the second R8 row below. | View read before and after; locator seen after zooming out. |
| R8 (cont.) | **The Set button under the Arrangement's top-right corner adds a locator at the song position** while stopped: a locator named **"1"** appears at bar 41 in the scrub area as "▷ 1", and Set turns to **Del**. **The next-locator arrow (right of the two arrows under Set) jumps to the locator and scrolls the view to show it**: from bar 1, zoomed in to 1/8, stopped, the position became 41.1.1 and the view moved to bars 39.3–42.3, the locator about mid-way across the lanes. **The previous-locator arrow went back to 1.1.1 and scrolled bar 1 to the left edge.** While playing from 1.1.1, the next arrow scrolled the view to the locator at once; the playhead had not yet jumped 0.9 s later (still 1.4.x, so the jump waits for a quantized boundary, probably the global 1 Bar). | Live's window was 1394 x 1047 for this row (another program's window covered the right of the screen); captured after each click. |
| R9 (tempo only; the other fields not yet read) | **Tempo field.** A click selects it (grey). **Up/Down: ±1 BPM**, wherever in the field the click was (the integer or the decimals). **Shift+Up: +0.10.** Ctrl+Up, Alt+Up and Page Up: no change. **The mouse wheel does not change it** (plain, Shift or Ctrl). **A vertical drag changes it in whole BPM** and drops the decimals (121.20 → 122.00 for a 1 px drag); the count grows faster than the distance (1 px → +1, 5 px → +16, 20 px → about ±150 at the drag speed used, so Live accelerates with speed). **Shift+drag is finer and keeps decimals** (20 px → +16.2). Ctrl+drag behaves as a plain drag. A drag on the decimals behaves as on the integer. **Typing** a number and Enter sets it (98.5 → 98.50); **it clamps to 20.00–999.00** (1000 → 999.00, 5 → 20.00). A double-click reset 20.00 to 120.00 in one try (not confirmed as a reset to default). **Not yet read:** the position, loop start, loop length and signature fields. | Keys, wheel and drags sent as synthetic input; the Control Bar captured after each step. Drag amounts depend on the speed of the synthetic drag, so only "whole BPM", "accelerates" and "Shift is finer" are firm. |

**R3's zoom levels.** "Step" counts + presses from fully zoomed out. The px per bar is the grid line
spacing times the division.

| Step | px per bar | Grid text | Bar-ruler label step (form) | Time-ruler step |
|---|---|---|---|---|
| 0 | 15.7 | 1/1 | 4 bars ("21") | 10 s ("0:40") |
| 1 | 25.1 | 1/1 | 2 bars | 10 s |
| 2 | 40.2 | 1/2 | 1 bar | 5 s |
| 3 | 64.5 | 1/4 | 1 bar | 5 s |
| 4 | 103 | 1/4 | 1 bar | 2 s |
| 5 | 165 | 1/8 | 1 beat ("21.2") | 1 s |
| 6 | 264 | 1/16 | 1 beat | 1 s |
| 7 | 421 | 1/16 | 1 beat | 500 ms ("0:40:500") |
| 8 | 672 | 1/32 | an eighth ("21.1.3") | 500 ms |
| 9 | 1080 | 1/64 | an eighth | 200 ms |
| 10 | 1728 | 1/64 | a sixteenth ("21.1.2") | 100 ms |
| 11 | 2768 | 1/128 | a sixteenth | 100 ms |
| 12 | 4416 | 1/256 | a sixteenth | 50 ms |
| 13 | 7072 | 1/256 | a sixteenth | 50 ms |
| 14 | 11264 | 1/512 | a sixteenth | 20 ms |
| 15 | 18000 | 1/1024 | a sixteenth | 10 ms |
| 16 | 28900 | 1/2048 | a sixteenth | 10 ms |
| 17 | 46300 | 1/2048 | a sixteenth | 5 ms |
| 18 | 74500 | 1/4096 | a sixteenth | 5 ms |
| 19 | 119000 | 1/8192 | a sixteenth | 2 ms |
| 20 | 189000 | 1/8192 | a sixteenth | 1 ms |
| 21 | 303000 | 1/16384 | a sixteenth | 1 ms |
| 22 | 488000 | (blank, no lines) | a sixteenth | 1 ms |
| 30 | the closest zoom (about 2·10^7 by the ×1.6 rule) | (blank) | — | under one label per lane width |

# Readings of Ableton Live 12, 29 November 2026

Four readings that were owed and held by no seat, taken in Live itself, in this order: R47 (Mute, Solo
and Arm in Undo), the right-click menus of SC-478, the Live side of the Warp comparison (ADR-0273 d14),
and MIDI loop recording in the Arrangement (ADR-0272 d4). ADI was not driven on the director's desktop;
only Live was.

**Where they stand:** R47 is done.

**The record (ADR-0220 d1), common to every row below unless a row says otherwise:**

- **Program:** Ableton Live 12 Suite, 12.4 (the program file's version reads 12.4).
- **Machine class:** Windows 11 IoT Enterprise LTSC, build 26100; AMD Ryzen 7 5700X3D (8 cores, 16 logical);
  ASIO4ALL at 48 kHz; the screen 1920 x 1080 at 100 %.
- **Profile:** the existing account (not factory settings). Every reading used a new Set, saved nothing
  and touched nothing in the library. Settings changed for a reading are named in its row and were
  put back.
- **Fixture:** none for R47 (Live's own default Set).
- **Raw evidence** stays on the seat's machine (ADR-0220 d5); nothing of Live's is committed here.

## R47: are Mute, Solo and Arm steps of Undo? (ADR-0269 d13)

**Method:** the tracks seat's steps (`basics/tracks-log`). In a new, stopped Set, track 4 was renamed
"Undo sentinel". Track 3 (an ordinary audio track) was the one clicked. For each of the three switches:

1. Read the Edit menu before and after the click.
2. Undo once, and read the switch and the sentinel's name.
3. With the rename undone (so Redo offers it), click the switch again, read the Edit menu, press Redo,
   and see whether the rename comes back.

Each switch was tried in its own new Set.

The Edit menu's two first entries were read in the open menu and checked against Live's Undo History
panel (View > Undo History).

**Gate, declared before the run:** same text (the Edit menu's labels), observed (the switch, the name, Redo).

| Switch | After the click, Edit menu | One Undo | Click with the rename undone, then Redo | Verdict |
|---|---|---|---|---|
| Track Activator (Mute) | `Undo Change "Speaker On"` / `Nothing to Redo`. The Undo History gains a row "Change "Speaker On"". | Turns the Track Activator back on; the name stays "Undo sentinel" | After the click, the Edit menu read `Undo Change "Speaker On"` / `Nothing to Redo`. **The Redo line is cut**: Ctrl+Y does nothing and the name stays "4 Audio". | measured: **a step of Undo** |
| Solo | `Undo Change "Track Name"` / `Nothing to Redo` (unchanged). No row is added. | Undoes the **rename** ("4 Audio" again); Solo stays on | After the click (Solo off), the Edit menu read `Nothing to Undo` / `Redo Change "Track Name"`. **The Redo line is kept**: Ctrl+Y brings back "Undo sentinel", and Solo stays off. | measured: **not a step** |
| Arm | `Undo Change "Track Name"` / `Nothing to Redo` (unchanged). No row is added. | Undoes the rename; Arm stays on | After the click (disarmed), the Edit menu read `Nothing to Undo` / `Redo Change "Track Name"`. Ctrl+Y brings back "Undo sentinel", and Arm stays off. | measured: **not a step** (agrees with ADR-0272 d6) |

**What this says against ADR-0269 d13 ("mute and solo are undoable and arm is not"):**
- **Mute agrees.** Live's Track Activator is a step, named `Change "Speaker On"`, and a click on it
  cuts the Redo line as any edit does.
- **Solo does not agree.** In Live 12.4, Solo is never a step: it adds nothing to Undo, an Undo passes
  over it, and a click on it keeps the Redo line. It behaves as Arm does. ADI's tracks chain
  (`98e73c411`) keeps Solo an Undo step; that is the difference to settle.

**Note on the run:** the first attempt went wrong and was thrown away. A stray keystroke from the operator's
focus helper deleted three tracks of that Set (Live's Undo History showed three "Delete Track(s)" rows). The
Set was discarded unsaved, and the readings above are from fresh Sets only.
