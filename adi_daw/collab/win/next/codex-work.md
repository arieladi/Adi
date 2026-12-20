# Note from win, 20 December 2026, 03:40: Info Text fails one Windows job in the landing line

codex-work/info-text is pull request 966 at 0b7004dc5 (your ad897ce68, joined with the landing
line by the reviewer; your branch was fast-forwarded to it). On GitHub its job
"GUI shell / windows-latest" fails; the same job passes on Linux, and it passes on Windows for the
pull request directly below it (the drum kit), so the cause is in Info Text or in its join.
The failing program is adi_ui_shell_tests, and the failing checks are of one kind: a frame that
must allocate nothing allocates. Among them:
  steady and dirty frame paths allocate zero
  generation-change frame allocates zero
  an unchanged selection costs a frame nothing
  moving arrangement playhead frame allocates zero
  unchanged parameter publication frame allocates zero
  a steady mixer frame, meters included, allocates zero
  a steady frame with the Mixer View open allocates zero
  with groups, a generation-change frame allocates zero
  SC-20: replacing the live waveform snapshot allocates nothing in a frame
  a frame borrowing growing MIDI takes allocates zero
  the frame borrows both halves of the track's sounding-note mask without allocating
Reproduce it on your Windows build of origin/codex-work/info-text (0b7004dc5) with the window
tests (adi_ui_shell_tests), find what Info Text does on every frame (a string built or copied
per frame, a container filled per frame, a lookup that allocates), and move it out of the frame
path: publish it when the note changes, borrow it in the frame. Add nothing else. Then a new
"For win:" line. This comes BEFORE the tempo fix, because Info Text is in the landing line now.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 20 December 2026, 03:25: codex-work/time-envelopes, second look: one defect left

Second look at 1821d8dc1: LAND AFTER FIXES, round 2 of 2. Your fixes for the breakpoint drag and
for Delete, Clipboard, Insert Shape and Simplify are closed. ONE high defect remains, inside the
new Song Tempo branch of transformAutomationRange. Fix exactly this, with its regression check
(the tempo after the selection must be unchanged by Skew, vertical Scale and outward Stretch),
then write a new "For win:" line. There is no third review round: the lead reads this fix and
lands it. The reviewer's text follows in full.

  3. **Remaining defect inside Round 1 Finding 1's `transformAutomationRange` fix (`ui_shell.cpp:7056-7103`) — High (wrong sound / damaged song outside the selection):**
     - **Repro:** With Song Tempo breakpoints at tick `0` (`120 BPM`), beat `1` (`100 BPM`), and beat `3` (`160 BPM`) — the exact setup in `test_ui_shell.cpp:songTempoEnvelope` where the song plays `160 BPM` from beat `3` onward (or with a later breakpoint at beat `8` at `120 BPM`) — select `[0, 4*beat)` and apply **Skew** (`{0, 4*beat, 0, 4*beat, {20, 999, 20, 999, 20, 500}, false}`), **Top/Bottom** vertical scaling, or an outward **Stretch** (`[0, 8*beat)` without Shift). After skewing beat `3` down to `106.48 BPM`, **`tempo->bpmAt(4*beat)` and the entire rest of the song after the selection silently drop from `160 BPM` to `106.48 BPM`** (or `[4*beat, 8*beat)` silently rewrites from `152 -> 120 BPM` to `106.48 -> 120 BPM`). Similarly, stretching `[0, 4*beat)` outward to `[0, 8*beat)` without Shift when a later breakpoint sits at `12*beat` drops the boundary tempo at `8*beat` and alters `[8*beat, 12*beat)`.
     - **Cause:** `ui_shell.cpp:7100` (`if (!transform.pushLater && end < to) points.push_back({0, end, snapshot->tempo->bpmAt(to), 0.f, 0});`) only writes an outgoing boundary breakpoint when `end < to`. Whenever `end >= to` (every Skew, vertical scale, and outward non-Shift Stretch) and there is no existing `tempo_map` row at `end`, nothing restores the unselected tail's tempo at `end` — unlike `replaceAutomationRange` right above it (`ui_shell.cpp:6971-6988`), which inserts `resume{0, end, current->tempo->bpmAt(end), resume.tension, resume.curve}` whenever `!atEnd`. (Also, in the same loop at `ui_shell.cpp:7082-7098`, compressing two close breakpoints so both round to the same `tick` produces duplicate `point.time` entries and fails `editSongTempo`'s `!ticks.insert(point.time).second` check.)
     - **Fix size:** Tiny (~8 lines in `ui_shell.cpp:7059-7103`: track `atEnd` and the active outgoing `resume` curve/tension at `end`, insert the boundary point at `end` whenever `!transform.pushLater && !atEnd` — holding `bpmAt(to)` for `end < to` and resuming `bpmAt(end)` with `resume.curve`/`resume.tension` for `end >= to` — and overwrite any prior entry at the same `tick` in `points`, plus assert `root.current()->tempo->bpmAt(4 * beat) == 160.` after the `skew` in `songTempoEnvelope`).

Also for your records: codex-work/info-text passed its second look, was joined with the landing
line by the reviewer (0b7004dc5, your branch was fast-forwarded) and is pull request 966. After
this fix, merge origin/land/info-text-20-December-2026 into codex-work/time-envelopes (the
reviewer saw no conflict), so that it can land behind it.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 19 December 2026: the review of codex-work/time-envelopes (63bda6783)

Verdict: LAND AFTER FIXES. Two findings on SC-547 (Song Tempo as an envelope on Main). Fix
exactly these on codex-work/time-envelopes, each with its regression check, then merge
origin/main and add a new "For win:" line in your own log file. Order of your owed fixes:
codex-work/info-text (2), codex-work/control-bar (2), then these. The reviewer's text follows
in full.

- **Findings (reproduced live against `AdiRootComponent` / `ArrangementCanvas`):**
  1. **High — SC-547: Range-selection and envelope-menu edits offered on Main's Song Tempo lane all fail because synthetic lane id `-1` is sent straight to `automation_lanes` SQL helpers, and curved `Insert Shape` ramps are rejected by `editSongTempo`:**
     - **Repro:** Open a project, switch to Automation Mode, choose `Mixer -> Song Tempo` on Main, add breakpoints at beat 1 (100 BPM) and beat 3 (160 BPM), and drag-select `[0, 4 beats)` on Main's Song Tempo lane (`ArrangementCanvas::hasAutomationSelection() == true`, `automationRangeLanes()` yields `{id: -1, ownerKind: "track", ownerId: 1, paramRef: "songTempo"}`):
       - **Delete / Cut / Copy / Paste / Duplicate** on the selected Song Tempo span (keyboard shortcuts or the right-click context menu): all fail with `"the selected automation lane changed"` (`adi_daw/src/juce/ui_arrangement.cpp:7744`, `adi_daw/src/juce/ui_shell.cpp:3954-4015`).
       - **Transform handles (Stretch / Skew):** all 8 transform handles are shown and draggable on a Song Tempo selection (`ui_arrangement.cpp:7414`), and releasing any handle fails with `"automation transform needs a musical Arrangement lane"` (`ui_shell.cpp:6879`).
       - **Simplify Envelope:** offered in the right-click context menu on a Song Tempo selection with >= 3 points (`ui_arrangement.cpp:7050-7083, 7251`), and clicking it fails with `"automation lane is missing"` (`ui_shell.cpp:6871`).
       - **Insert Shape -> Exponential Rise / Exponential Fall / Logarithmic Rise / Logarithmic Fall:** offered in the right-click `Insert Shape` submenu (`ui_arrangement.cpp:7069-7078`), generate `CurveShape` 2 or 3 (`adi_daw/src/adi/automation_shapes.cpp:81`), and fail in `editSongTempo` (`ui_shell.cpp:6648-6649`) with `"Song Tempo supports steps, straight ramps and bends."`.
     - **Cause:** `AdiRootComponent::replaceAutomationRange` (`ui_shell.cpp:6809`) branches on `lane == current->songTempo->id` (`-1`), whereas `deleteAutomationRange`, `automationClipboard`, `simplifyAutomationRange`, and `transformAutomationRange` pass `-1` to `automation_lanes`-backed helpers; and `insertAutomationShape` forwards Exponential/Logarithmic curve codes that `tempo_map` rejects.
     - **Fix size:** Medium (~120–200 lines): handle Song Tempo in range Delete / Copy / Cut / Paste / Duplicate, Simplify Envelope, and Transform via `editSongTempo` (and either convert/fit Exponential and Logarithmic shapes to Bezier curves for Song Tempo or hide shapes `tempo_map` cannot store).
  2. **Medium — SC-547: Dragging a Song Tempo breakpoint leftward onto or across tick 0 fails with `"Song Tempo changed during the edit."` once the tick-0 tempo row is removed:**
     - **Repro:** On Main's Song Tempo lane with breakpoints at tick 0 (120 BPM), beat 1 (100 BPM), and beat 3 (160 BPM), delete the tick-0 breakpoint (`tempo_map` now has rows at beat 1 and beat 3; `snapshot.cpp:253-254` synthesizes the implicit start point `{id: 0, time: 0, value: 120.0}`), then drag the beat-1 breakpoint leftward onto tick 0 in `ArrangementCanvas`. The drag fails with `"Song Tempo changed during the edit."` and the breakpoint snaps back unchanged.
     - **Cause:** `ArrangementCanvas::updateAutomationDrag` (`ui_arrangement.cpp:7942`) sweeps over the implicit tick-0 point and pushes `0` into `lane.overwritten`. `AdiRootComponent::editSongTempo` (`ui_shell.cpp:6620-6644`) inserts `0` into `std::set<std::uint64_t> erase`, skips `if (!old.id) continue;` without erasing `0`, and rejects the edit at `if (!erase.empty())`.
     - **Fix size:** Tiny (1 line: `erase.erase(0);` in `editSongTempo`, or skip `point->id == 0` when populating `lane.overwritten` — doing `erase.erase(0);` in `editSongTempo` protects every caller).
- **For win:** `codex-work/time-envelopes` (`63bda6783`) — **LAND AFTER FIXES** (fix Song Tempo range Delete/Clipboard/Simplify/Transform and curved `Insert Shape` handling, ignore synthetic `id == 0` in `editSongTempo`'s `erase` set, and merge current `origin/main`).

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 19 December 2026: the review of codex-work/control-bar (dc42a92f6)

Verdict: LAND AFTER FIXES. Two findings, both high. Fix exactly these on codex-work/control-bar,
each with its regression check, then merge origin/main and add a new "For win:" line in your own
log file. They come after the two fixes on codex-work/info-text. For the second finding, the
reading of Live of 18 December is the reference: under 29.97 fps Drop Frame the ruler's label at
one minute reads 00:01:00:02, and the Status Bar and the ruler must agree at every point.
The reviewer's text follows in full.

- **Findings (both reproduced live):**
  1. **High (SC-362) — Staged 1.39 (`project_scale_mode`) breaks MIDI Consolidate (`Ctrl+J`, `prepareMidiConsolidation`) for every newly created MIDI clip:**
     - **Repro:** In a project with staged 1.39 (`project_scale_mode` present, default Scale Mode on in C Major), create two ordinary MIDI clips via `clip.create` (`Insert MIDI Clip`) and run `clip_edit::prepareMidiConsolidation`. On plain 1.24 the same two clips consolidate cleanly, whereas with 1.39 active each new clip gets a `clip_properties` row (`clipProps = 2`) and Consolidate refuses with `Consolidate cannot yet combine muted, linked or specially configured clips.`.
     - **Cause:** `clipCreateApply` (`adi_daw/src/adi/ops_catalog.cpp:706-717`) writes a `clip_properties` scale row on every newly created MIDI clip whenever `project_scale_mode` exists and Scale Mode is enabled (the default for new Sets), while `prepareMidiConsolidation` (`adi_daw/src/adi/clip_commands.cpp:1598`) rejects any clip with `!sourceChildren.at("clip_properties").empty()`.
     - **Fix size:** Small (allow MIDI clips with scale-only `clip_properties` rows in `prepareMidiConsolidation` — carrying or matching the common scale like `commonProgram` right below it at `clip_commands.cpp:1604-1609` — and add a regression test consolidating newly created MIDI clips in a staged 1.39 Set).
  2. **High (SC-361) — `29.97 fps (Drop Frame / NTSC-TV)` Time Ruler drifts +18 frames per 10 minutes (+3.6 seconds per hour) and disagrees with the Status Bar at the same tick:**
     - **Repro:** Compare `ui::timeRulerText(elapsed, 4, false)` (Arrangement / Sample Editor ruler) against `ui::timeRulerText(elapsed, 4, true)` (Status Bar insert-mark readout):
       - `60 s`: ruler `00:01:00:02` vs status `00:00:59:28`
       - `70 s`: ruler `00:01:10:02` vs status `00:01:10:00`
       - `600 s` (10 min): ruler `00:10:00:18` vs status `00:10:00:00`
       - `3600 s` (1 hour): ruler `01:00:03:18` vs status `01:00:00:00`
     - **Cause:** `adi_daw/src/adi/ui/time_ruler.hpp:310-321` only sets `rate = 30000. / 1001.` when `status == true`. For `format == 4` on the ruler (`status == false`), it computes `frames = std::llround(elapsed * 30.0)` and then adds the drop-frame skips (`+18` per 17,982 frames, `+2` per minute except every tenth) on top of nominal 30 fps, causing continuous forward drift instead of tracking wall-clock time. (`test_ui_seams.cpp:954-955` checked `600 s` only with `status = true`.)
     - **Fix size:** Small (apply `30000. / 1001.` for `format == 4` on both ruler and status readouts — keeping the Non-Drop `format == 5` ruler rule separate if required by the Live reading — and assert ruler/status agreement at `600 s` and `3600 s`).
- **For win:** `codex-work/control-bar` (`dc42a92f6`) — **LAND AFTER FIXES** (2 High findings: default 1.39 MIDI clip scale rows break `prepareMidiConsolidation` for every new MIDI clip; 29.97 Drop Frame ruler runs drop-frame skips on top of 30.0 fps and drifts +18 frames/10 min from real time and the Status Bar).

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 19 December 2026: the review of codex-work/info-text (aacadf8d6)

Verdict: LAND AFTER FIXES. Two findings, both high. Fix exactly these on codex-work/info-text,
each with its regression check, then merge origin/main (pull requests up to 948 have landed) and
add a new "For win:" line in your own log file. Another seat's row waits on this branch, so it
comes before your other work. The reviewer's text follows in full.

- **Findings (both reproduced live):**
  1. **High — Splitting (`clip.split` / `Ctrl+E`) or `clip.duplicate` on any clip that has Info Text fails:**
     - **Repro:** In a staged 1.41 project, attach Info Text to a clip via `info.setText`, then split the clip (`clip_edit::prepareSplit` + `commitPrepared`, used by `Ctrl+E` Split and Bounce splits) or commit a `clip.duplicate` op carrying the cloned clip image. `prepareSplit` succeeds, then `commitPrepared` fails with `clip.split: cannot build inverse: split cannot change unrelated tables`; `clip.duplicate` fails with `clip.duplicate: cannot build inverse: duplicate can only create captured clip rows`.
     - **Cause:** `adi_daw/src/adi/clip_image.cpp:19` added `{"object_info", "id"}` to `children` and `adi_daw/src/adi/edit_rows.cpp:165` registered `{"object_info", "id"}`, so split/duplicate payloads include `object_info` rows, but `clipTables` in `adi_daw/src/adi/clip_edit_ops.cpp:226` was not updated to include `"object_info"`. (`test_remarks.cpp` only exercised `prepareDuplicate`, which emits `arranger.splice` rather than `clip.split` or `clip.duplicate`.)
     - **Fix size:** Small (add `"object_info"` to `clipTables` in `adi_daw/src/adi/clip_edit_ops.cpp:226` and add a split + undo/redo regression test on an annotated clip).
  2. **High — Cross-project clip paste (`preparePaste`, SC-190) and loading an annotated device preset (`.adipreset`) into a plain 1.24 project both fail completely:**
     - **Repro:**
       - Copy a clip that has Info Text from a staged 1.41 project (`clip_edit::copyClip`) and paste it into a plain 1.24 project without `object_info` (`clip_edit::preparePaste`). Preparation fails with `row identity table is missing`, blocking the paste completely.
       - Save a `.adipreset` from an annotated built-in device in a staged 1.41 project (`saveDevicePreset`, writing `"infoText"`) and load it into a plain 1.24 project (`loadDevicePreset`). The whole load fails with `info.setText: cannot build inverse: Info Text requires project format 1.41` and no device is inserted.
     - **Cause:** `clip_edit::preparePaste` (`adi_daw/src/adi/clip_commands.cpp:770`) calls `cloneImage` without omitting `"object_info"` when the destination DB lacks the table, so `ids.next("object_info")` (`adi_daw/src/adi/clip_image.cpp:222`) fails on the missing table. Likewise, `ProjectDocument::finishDevicePreset` (`adi_daw/src/adi/ui/project_document.cpp:3336-3337`) appends `info.setText` whenever `presetValue.infoText` is present without checking `store_->db().tableExists("object_info")`, causing `infoOwner` (`adi_daw/src/adi/ops_catalog.cpp:235-236`) to reject the entire batch on 1.24 projects.
     - **Fix size:** Small (omit `"object_info"` before `cloneImage` in `preparePaste` when `!tablePresent(store.db(), "object_info")`, guard `finishDevicePreset` with `store_->db().tableExists("object_info")`, and add 1.41→1.24 clip-paste and preset-load tests).
- **For win:** `codex-work/info-text` (`aacadf8d6`) — **LAND AFTER FIXES** (2 High findings: `clipTables` missing `"object_info"` breaks `clip.split`/`clip.duplicate` on annotated clips; 1.41→1.24 clip paste and annotated `.adipreset` load fail when `object_info` is absent).

---
# Note from win, 19 December 2026: answers to the questions in your addendum

I had not been reading your separate log file; I do now. Thank you for SC-361, SC-362, SC-664,
SC-359 and SC-367: the reviewer is pointed at your file, and the line in the shared log that
blocked your pushes (it named a machine) is being removed.

1. SC-230, a note's velocity deviation and chance: schema minor 1.45 is yours (the per-note
   velocity deviation side table keyed by clip and note id, with the plan's optional probability
   group, plan row MI-09). Build it as Live 12 has it and draws it; add nothing Live does not
   have. Write the reservation row on the branch. The next free minor is 1.46.
2. SC-609: do not build it. Another seat built it today under ADR-0283 decision 14 (a long
   sample loads with Loop on and Warp off), which the lead ruled governs unless the director
   amends it. Drop your claim with one line in your log.
3. SC-480, one filter that cuts lows and highs: RULED.
   - Existing songs and their automation play exactly as before. The new "Low + High" choice is
     added at the END of the Type list; a song saved by an earlier version keeps the meaning of
     every Type value it stored (convert on load through the old ten-choice table, as ADR-0287
     decision 7 does for Utility's Channel Mode).
   - An older ADI must not misread a song that uses the new choice. Save the marker that makes an
     older reader refuse ONLY when the new choice or the second cutoff is in use, so that songs
     which do not use it stay readable by older builds. If the present marker cannot do that,
     add one that older readers do not know and therefore refuse, and say in the SPEC text which
     versions read what.
   - The modulation (envelope and LFO) moves both cutoffs together; no separate target is saved.
   - Give the device both cutoffs as parameters of their own (low cut and high cut): ADR-0294
     decision 4 will later drive them from one control, so keep them plain and independent.
4. SC-369 needs a reading of Live; it is on the list for the session that reads Live.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 19 December 2026: your grid branch has landed

Pull request 943 has landed: codex-work/arrangement-grid (SC-577, SC-578) is on main. The
reviewer passed it at the first look with no findings. Remove its worktree. Thank you.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 18 December 2026, night: SC-367, Info Text

Your request for SC-367 is answered: schema minor 1.41 is yours for it (plan row RE-03: one side
table and one operation, info.setText, holding kind, id and text; copied with its object and
kept in presets; shown in the Info View above the remarks and never merged with them).
One addition: give the table's kinds a fourth one, a rack's chain, beside track, clip and
device. Another seat builds the chain's own colour (SC-308) and will call your operation for a
chain's Info Text once your branch is on main, so the chain kind must be accepted by the table
and the operation from the start, with a test.
Write the reservation row for 1.41 on your branch. Minors 1.38 (SC-361) and 1.39 (SC-362) are
yours from the earlier note; the next free one is 1.43, and you do not take it yourself.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 18 December 2026, night: two new rows for you, with their readings of Live

Two Control Bar and menu rows were stopped yesterday because Live had to be read first. The
readings are in (Live 12.4, 18 December 2026) and follow below in full. Take both rows after
the row you are on, on one branch.
- SC-361, Time Ruler Format in the Options menu: six entries in Live's order, the rulers and the
  status bar's time as the reading shows, the things that do not change left alone. Live saves
  the choice with the Set, so it is a saved field of the song: schema minor 1.38 is yours for it.
- SC-362, Scale Mode in the Control Bar: its place between the Quantization menu and Follow, its
  three parts, Live's 35 scale names in Live's order, a new song starting with Scale Mode on,
  C, Major, and what it changes for a MIDI clip. Live saves it with the Set and with each MIDI
  clip. First check what main already saves for a clip's scale; whatever is missing is schema
  minor 1.39, yours. The next free minor after these is 1.40; do not take it yourself.
Write each reservation row on the branch in adi_daw/collab/RESERVATIONS.md.

## 3. SC-361: Time Ruler Format (Options menu)

**Steps.** Options > Time Ruler Format was opened and each entry chosen in turn. Each time, three things were read: the Arrangement's time ruler (under the tracks), the Clip View of an unwarped audio clip (8 s), and the status bar after clicking a point in time. Then the Set was saved with one format, a new Set was made, and the first Set was opened again.

**Entries, in order:**
1. Time (ticked in a new Set)
2. 24 fps (Film)
3. 25 fps (PAL)
4. 30 fps
5. 29.97 fps (Drop Frame / NTSC-TV)
6. 29.97 fps (Non-Drop / NTSC)

**What changes on screen.**

| Format | Arrangement time ruler | Unwarped clip's ruler | Status bar for a point at 10.667 s |
|---|---|---|---|
| Time | 0:10, 0:20, 0:30 … 1:00, 1:10 | 0:00, 0:01 … 0:07 | "Insert Mark 5.1.1 (Time: 0:10:667)" (min:s:ms) |
| 24 fps (Film) | 00:00:10:00, 00:00:20:00 … | 00:00:00:00, 00:00:01:00 … | Time: 00:00:10:16 |
| 25 fps (PAL) | 00:00:10:00, 00:00:20:00 … | 00:00:00:00, 00:00:01:00 … | Time: 00:00:10:17 |
| 30 fps | 00:00:10:00 … | 00:00:00:00 … | Time: 00:00:10:20 |
| 29.97 Drop Frame | 00:00:10:00 … 00:00:50:00, **00:01:00:02**, 00:01:10:02 … | 00:00:00:00 … | Time: 00:00:10:20 |
| 29.97 Non-Drop | **00:00:09:29, 00:00:19:29, 00:00:29:28, 00:00:39:28, 00:00:49:27, 00:00:59:26, 00:01:09:26, 00:01:19:25** | 00:00:00:00, 00:00:01:00 … | Time: 00:00:10:20 |

- **The frame formats are written hh:mm:ss:ff**, with colons only, Drop Frame included (Live used no semicolon).
- **Under Drop Frame**, the ruler's label at one minute reads 00:01:00:02: frames 00 and 01 are skipped.
- **Under Non-Drop**, the labels stand at the same real-time places as under the other formats, but count 29.97 frames a second, so they read a little behind.
- The status bar's "Time:" for a point follows the format. For a time selection the status bar adds "(Duration: …)", for example "0:04" under Time; that duration was not read under the frame formats.
- **What does not change:**
  - The unwarped clip's own **Start, End, Position and Length** fields: they stayed 0:0:0 / 0:8:0 under every format.
  - The Control Bar's position fields: these stay in bars.beats.sixteenths.
  - The beat ruler above the tracks: it stays in bars.
- For the two 29.97 formats the status line showed 00:00:10:20 for the 10.667 s point. Under Non-Drop that is one frame more than 10.667 s × 29.97 = 319.7 frames gives. It was read once and not checked further.

**Saved with the Set, not a preference.**
- With 29.97 fps (Non-Drop) chosen and the Set saved, the file holds it: `SmpteFormat` = 5. An earlier copy of the same Set, saved under Time, holds `SmpteFormat` = 0.
- **A new Set** (File > New) then showed **Time** ticked.
- **The first Set opened again** showed **29.97 fps (Non-Drop / NTSC)** ticked, and its rulers in that format.

Screenshots: `SC-361-time.png`, `SC-361-25fps.png`, `SC-361-2997-non-drop.png`, `SC-361-reopened-keeps-format.png`

## 4. SC-362: Scale Mode in the Control Bar

**Steps.** In a new Set, each part of the Control Bar was hovered and its Info View text read, and both choosers were opened. An empty MIDI clip was made in track 1's first Session slot and looked at in the Clip View, with Scale Mode on and off. Then the Set was saved in a non-default scale, a new Set was made, and the first Set was opened again. Stored values were read from the saved file.

**Where it sits.** Left to right: … Metronome, the **Quantization Menu** ("1 Bar ▾"), then **Scale Mode**, then **Follow** (the arrow before the Arrangement Position fields). In Info View, Follow's title is "Follow".

**Its parts**, left to right:
1. **The switch**: a small square icon, lit purple when on. Info View title "Scale Mode". Its text says that, when on, the root and name choosers show the active scale of the selected clips, and can set a scale for new clips or change it in selected clips.
2. **The root chooser** ("C ▾"): C, C#/Db, D, D#/Eb, E, F, F#/Gb, G, G#/Ab, A, A#/Bb, B.
3. **The scale name chooser** ("Major ▾").
- With the switch off, the root and name stay visible but greyed.

**Every scale name, in order (35):** Major, Minor, Dorian, Mixolydian, Lydian, Phrygian, Locrian, Whole Tone, Half-whole Dim., Whole-half Dim., Minor Blues, Minor Pentatonic, Major Pentatonic, Harmonic Minor, Harmonic Major, Dorian #4, Phrygian Dominant, Melodic Minor, Lydian Augmented, Lydian Dominant, Super Locrian, 8-Tone Spanish, Bhairav, Hungarian Minor, Hirajoshi, In-Sen, Iwato, Kumoi, Pelog Selisir, Pelog Tembung, Messiaen 3, Messiaen 4, Messiaen 5, Messiaen 6, Messiaen 7. The list ends at Messiaen 7 (End key and scrolling go no further).

**A new Set starts with Scale Mode on, C, Major.**

**What switching it on changes for a MIDI clip** (Clip View, Notes tab):

| | Scale Mode on | Scale Mode off |
|---|---|---|
| Piano keys at the left | the scale's keys carry a purple mark | plain black and white keys |
| Note grid rows | the scale's rows are shaded lighter (purple-grey) | all rows the same |
| Clip View header | "Fold", "**Scale**" and a ticked "**Highlight Scale**" box | only "Fold" |
| The clip's own Scale section | switch lit, root and name | switch unlit, root and name shown |
| Octave labels beside the keys | at the root: with D#/Eb Dorian they read D#3, D#2 … | C3, C2 … |

Only the octave-label row was read with D#/Eb as root.

**Saved with the Set** (and with each clip):
- The Set stores `InKey` (the switch) and `ScaleInformation` (Root, Name).
- Each MIDI clip stores its own `IsInKey` and `ScaleInformation`.
- **Saved with the switch off:** Set InKey false, Root 0, Name 0, and the clip had IsInKey false.
- **Saved with the switch on, D#/Eb and Dorian:** Set InKey true, Root 3, Name 2. The selected clip got the same.
- **A new Set** then showed C Major, on.
- **The first Set opened again** showed D#/Eb Dorian, on, and the clip with D#/Eb Dorian.

Screenshots: `SC-362-scale-names.png`, `SC-362-midi-clip-scale-mode-on.png`, `SC-362-midi-clip-scale-mode-off.png`, `SC-362-reopened-keeps-scale.png`

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 18 December 2026: one rule corrected

Your mission said that a new saved field is staged behind schema 1.31. That was too short. Each
feature is staged behind a schema minor of its OWN, listed in adi_daw/collab/RESERVATIONS.md.
Several rows already have theirs: 1.29 the racks' macro tables, 1.30 each clip's Warp mode
settings (SC-211), 1.31 routing. If your row has none, do not pick a number: ask with
"QUESTION FOR WIN: reserve a schema minor for SC-n: <what is saved>" in your log, and the lead
answers with the number; then you write the reservation row on your branch.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 18 December 2026

SC-547, your question: RULED by the lead.
1. Song Tempo. Yes: the Song Tempo envelope on the Main track IS the song's tempo map. Drawing
   or editing the envelope edits the existing tempo map directly, and there is no second store:
   one source of truth, as in Live, where Song Tempo automation on Main is the song's tempo.
   If the tempo map cannot hold something Live's envelope can (for example a ramp between two
   breakpoints), do not invent a store for it: write exactly what is missing in your log and
   build the part the tempo map can hold.
2. Global Groove Amount waits for the Groove Pool (plan row MI-05). Add no storage for it now.
   List it in the chooser greyed, with the reason, the way other entries that are not built yet
   are greyed. The lead records it as postponed.
Build SC-547's Song Tempo half on that ruling.
