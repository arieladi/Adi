# Live readings, 18 December 2026

**Live version, for every reading below:** Ableton Live 12 Suite, 12.4 (Build: 2026-04-24_d85a94ab5e), on Windows 11 (read from Live's start-up window).
**Screen:** 1920 × 1200, Live's zoom at 100 %. All "px" are real screen pixels.
**Method:** as on 14 December: Live was worked by hand on the screen, in new empty test Sets. Exact values were read from the saved Sets where useful. For SC-461 and SC-217 the starting values were written into copies of the test Sets first.
**Audio:** Live started on ASIO. A bounce stalled there (see SC-217), and from then on the readings ran on the MME/DirectX driver.

| Reading | Result |
|---|---|
| SC-140 | settled; whether a label picks up items added later not determined |
| SC-183 | settled: the second paste replaces the first |
| SC-217 | settled |
| SC-323 | settled with one plug-in; the second plug-in had no text field to try |
| SC-361 | settled |
| SC-362 | settled |
| SC-461 | settled: every breakpoint read for four moves |

---

## SC-140: the Browser's tags

**Steps.** In the Browser, the Library's **Sounds** label was opened and the filter view shown with its toggle beside the search field. It shows tag groups: "Sounds" (Bass, Brass, Guitar & Plucked, Lead, Mallets, Pad, Piano & Keys, Strings, Voice, Woodwind, Ambience & FX) and "Character" (Acoustic, Analog, Arpeggiated, Basic, Bright, Chord, …). A click picks one tag. Info View says Ctrl+click picks several tags in the same group.

**Two tags in one group: only items that carry both.**
- Bass alone listed many sounds ("Results · 1 Filter").
- **Ctrl+click on Brass as well** ("2 Filters") gave **"No Results"**. Had either tag been enough, every bass would still have shown.
- While Bass was on, Brass and the other tags of the same group were not greyed.

**One tag in each of two groups: also only items that carry both.**
- Bass plus Acoustic (group Character) listed **7 items**, all acoustic basses: Acoustic Synth Bass, Fretless Bass, Guitar Bass, Synth String Bass, Upright Bass, Upright Close Bass, Upright Far Bass.
- While Bass was on, the Character tags that would give nothing with it were greyed: Arpeggiated, Cinematic, Evolving, Lo-fi & Vinyl, Spacious, Stab, Synthetic, Textural.

**Saving a search as a label.**
- Typing "upright" in the search field with Bass and Acoustic on left 3 results: Upright Bass, Upright Close Bass, Upright Far Bass.
- The button at the right of the "Results · 2 Filters · Clear" row is **"Add Label"**. Info View: it adds the current search results and active filters into a user label in the Browser's sidebar.
- Clicking it **added a label at the end of the Library list**, just under Reverb, with its name open for editing. **The name Live proposed: "upright Acoustic Bass"**, the search text followed by the tag names. Its icon is a label icon, and Info View calls it "Custom User Label".
- **Opening the label shows the 3 items.**
  - The search field is **empty**.
  - The filter view shows only the tags those items carry (Sounds: Bass; Character: Acoustic, Basic), all **unselected**: no tag is active, and there is no "Results · Filters" row.
  - Clicking Basic there narrowed the list to 2 (Upright Bass, Upright Close Bass) with "1 Filter". So the label's 3 items are its contents, and filters inside it act on those.
- **What is kept:** the 3 results; the search text and tags only as words in the label's name. In the label they are not shown as an active search or as active tags. Which place it searched (Sounds) is not shown anywhere in the label.
- **Coming back to it:** after opening Sounds and then the label again, it showed **the same 3 items**, so a label of your own keeps its contents.
- **Not determined:** whether the label would pick up a sound added to the Library later that matches the same search and tags. No such sound could be added for the test.
- Seen on the way: **the Sounds label itself kept its two tags** (Bass and Acoustic, "2 Filters") when it was opened again. Its search text "upright" was gone.

The test label was removed with its context menu's "Remove from Sidebar". The menu also offers Rename (Ctrl+R), Default Icon and a grid of icons.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-183: pasting twice

**Steps.** In a new Set's Arrangement, a 2-bar audio clip (bars 1–3) on audio track 3 was selected and copied with Ctrl+C. Then one click in empty time on the same track, at bar 11, and Ctrl+V twice with nothing in between. The saved Set was read afterwards.

**What Live did.**
- **Before pasting**, the click left a blue insert marker at bar 11. The status bar read "Insert Mark 11.1.1 (Time: 0:20)".
- **After the first Ctrl+V**, the copy sat at bars 11–13. **The copy was selected**, and so was its time (the status bar read "Time Selection Start: 11.1.1 End: 13.1.1 Length: 2.0.0"). **There was no separate insert marker any more.** The ruler showed only the selection's start and end marks, at bars 11 and 13. The marker did not move on to bar 13.
- **After the second Ctrl+V**, still **one copy at bars 11–13: the second paste landed on the same place and replaced the first.** Selection and time selection were the same as after the first paste. The Undo History showed two "Paste Clip(s)" steps.
- **In the saved Set**, track 3 holds exactly two clips: the original (beats 0–8) and one copy (beats 40–48).
- **Undoing one step** left the copy at bars 11–13, which is the first paste's.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-217: a clip envelope when Warp is switched off

**Steps.** An 8 s test file was dropped on audio track 4: a 440 Hz tone with a click every 0.5 s, so positions in the audio can be seen. Live warped it (Warp on, Beats, Loop on, Seg. BPM 120.00; 16 beats long). Clip envelopes for **Gain** and **Transposition** were drawn in the clip's Envelopes tab. Their breakpoints were then set to exact values in a copy of the test Set, and **the Set's tempo was set to 90 BPM**, so a beat in the audio (0.5 s at the file's 120) differs from a beat on the clock (0.667 s at 90).

**Breakpoints before** (time in the clip's beats, as Live stores them):

| Envelope | Breakpoints (beat: value) |
|---|---|
| Gain | 0: 1 · 2: 0.5 · 4: 1 · 8: 0.25 · 12: 1 |
| Transposition | 0: 0 st · 4: +12 st · 8: −12 st · 12: 0 st |

**Warp switched off** (the clip's Warp button):
- **The envelopes are no longer shown.** The **Envelopes tab disappears** from the Clip View; only the **Sample** tab is left. There is no envelope chooser and no line anywhere for this clip.
- **The clip's displays switch to seconds**: Start 0:0:0, End 0:8:0, Position 0:0:0, Length 0:8:0. The Clip View's ruler reads 0:00 to 0:07. Loop is greyed (stored off) and Follow is greyed.
- **In the Arrangement** the clip now plays the file at its own speed: 8 s, which is 12 beats at 90 BPM (stored end moved from beat 26 to beat 22).
- **The envelopes are still there.** In the saved Set, both clip envelopes are kept **unchanged, with the same beat times and values**. The Transposition envelope still exists.
- The warp markers stay stored too (0 s = beat 0, 8 s = beat 16).

**Sound with Warp off** (the clip bounced with Ctrl+B and the file measured every quarter second). **Neither envelope has any effect.** The 8 s file came out unchanged: the tone stayed at 440.0 Hz and 0.0 dB from start to end. The envelopes follow neither the places in the audio nor clock time; they act nowhere at all.

A first try of this bounce, under ASIO, stalled at 0 %, and Live stopped responding for 8 minutes. It was closed and opened again; the Set had been saved just before.

**Warp switched on again.** Live asked: "Would you like to keep the current timing of the clip(s)? Choose Yes to keep the current timing or No to revert to the previous set of warp markers." (buttons Yes, No, Cancel). **No** was chosen.
- **The Envelopes tab came back**, showing the Gain line as before. The saved Set holds both envelopes **unchanged**. The warp markers are back (0 s = beat 0, 8 s = beat 16), and the clip is again 16 beats long, Start 1.1.1, End 5.1.1.
- **One difference: Loop stayed off.** It was on before Warp was switched off, and switching Warp on did not turn it back on.
- **Sound, as a check** (bounced again; read every half beat at 90 BPM). The envelopes act again, on the clip's beats:

| Clip beat | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Pitch (st) | +0.3 | +3.2 | +6.2 | +9.2 | +11.5 | +5.5 | −0.5 | −6.5 | −11.8 | −8.8 | −5.8 | −2.8 | 0.0 |
| Level (dB) | −1.2 | −6.2 | −8.7 | −3.8 | −1.0 | −4.7 | −8.4 | −12.2 | −9.9 | −9.1 | −6.5 | −2.8 | 0.0 |

The pitch follows the Transposition ramp: 0 at beat 0, +12 at beat 4, −12 at beat 8, 0 at beat 12. The level dips toward beats 2 and 8, where Gain is lowest. The measurements were taken over half-beat windows, so they read a little short of the peaks.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-323: keys while a plug-in's window is in front

**Setup.** Live's Settings > Plug-Ins had every plug-in source off. "Use VST3 Plug-In System Folders" was switched on for this test and off again afterwards. Two third-party VST3 plug-ins of different makers were used, called here "plug-in one" (an instrument) and "plug-in two". The Set had a MIDI clip on track 1, empty tracks 2–4, and the plug-in under test on a selected MIDI track. Its window opened by itself when it was loaded (Auto-Open Plug-In Windows On, Multiple Plug-In Windows On, Auto-Hide Plug-In Windows On).

### Plug-in one
Track 2 (MIDI) was selected with plug-in one on it. The plug-in's window was clicked in an empty grey part, not on a control or a text field.

- **Delete: nothing was deleted in Live**: the device, the tracks and the clip all stayed. Instead **the plug-in took the key itself** and showed its own dialog, offering to switch on its own keyboard shortcuts. Cancel was chosen, so the plug-in's settings stayed as they were.
- **Backspace** (after clicking the empty part again): **nothing was deleted in Live**, and the plug-in showed nothing new.
- **Space** (after clicking the empty part again): **Live's playback started.** The Play button lit and the position ran (2.3.3 when read). **Space again stopped it** (5.2.3).
- **Text field.** The plug-in's search field is a text field; it took typing once the plug-in had finished building its patch list.
  - **"b"** went into the plug-in's field. **Live did not react**: "b" is Live's Draw Mode key, and Draw Mode stayed off.
  - **Space** went into the field (the next Backspace removed it). **Live's playback did not start.**
  - **Delete** with the cursor at the end of the text changed nothing in the field and **deleted nothing in Live**.
  - **Backspace** twice emptied the field. **Escape** closed the search without loading a patch.

### Plug-in two
Track 1 (MIDI, holding a clip in its first slot) was selected and plug-in two loaded on it. Its window showed only its own start screen, a text and two buttons, with no controls and no text field. None of its buttons were clicked. An empty part of that window was clicked first.

- **Delete: nothing was deleted in Live.** After the window was closed, the device, all four tracks and the clip were still there.
- **Backspace:** the same, **nothing deleted**.
- **Space: Live's playback started** (Play lit, position running). **Space again stopped it.**
- **Text field: not determined for plug-in two.** Its window offered no text field in the state it opened in, and making one appear would have meant going past its start screen.

**Both plug-ins agree:**
- Delete and Backspace in a plug-in's window **never deleted anything in Live**.
- **Space in an empty part of the window works Live's transport** (start, and stop again).
- With plug-in one, **keys typed into its own text field stayed in the plug-in**: Live reacted to neither the letter nor Space nor Delete.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-361: Time Ruler Format (Options menu)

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

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-362: Scale Mode in the Control Bar

**Steps.** In a new Set, each part of the Control Bar was hovered and its Info View text read, and both choosers were opened. An empty MIDI clip was made in track 1's first Session slot and looked at in the Clip View, with Scale Mode on and off. Then the Set was saved in a scale that is not the default, a new Set was made, and the first Set was opened again. Stored values were read from the saved file.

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

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-461: moving a clip with its automation

**Steps.** A 2-bar audio clip sat on audio track 3 at bars 11–13 (beats 40–48). The track's volume automation was written into a copy of the test Set first, so the starting values are exact. Live opened the Set, and the line showed in the track's lane under Mixer > Track Volume, with Automation Mode on. **Lock Envelopes was off:** its button was unlit, and nothing in the Set locks envelopes.

Each move was made by dragging the clip's title bar with the grid snapping to whole bars. After each move the Set was saved and every breakpoint read from the file. "Beat" counts from the Set's start (bar 1 = beat 0), and values are Live's volume (1 = 0 dB).

**Before.** Clip at beats 40–48.

| Beat (bar) | Value | dB |
|---|---|---|
| 32 (9) | 0.3 | −10.46 |
| 42 (11.3) | 0.4 | −7.96 |
| 44 (12) | 0.6 | −4.44 |
| 46 (12.3) | 0.8 | −1.94 |
| 56 (15) | 0.9 | −0.92 |

Between two breakpoints Live draws a straight line **in dB**, not in the 0–1 value: every new point Live made lies on that dB line (for example beat 36 = −9.46 dB, beat 40 = −8.46 dB, beat 48 = −1.73 dB).

**(a) One bar left: clip now at beats 36–44 (overlaps its old place).**

| Beat | Value | dB | What it is |
|---|---|---|---|
| 32 | 0.3 | −10.46 | unchanged |
| 36 | 0.3366 | −9.46 | **new start, first of two points: the line's old value there** |
| 36 | 0.3776 | −8.46 | **new start, second point: the value that was at the old start (beat 40), moved with the clip** |
| 38 | 0.4 | −7.96 | was beat 42, moved 4 beats left |
| 40 | 0.6 | −4.44 | was beat 44 |
| 42 | 0.8 | −1.94 | was beat 46 |
| 44 | 0.8191 | −1.73 | **new end: the value that was at the old end (beat 48), moved with the clip** |
| 48 | 0.8191 | −1.73 | **old end: the line's value there** |
| 56 | 0.9 | −0.92 | unchanged |

So the whole stretch under the clip moved with it. At the new start Live put a step (two points at one time). The part the clip left behind (beats 44–48) holds a flat line from the new end to the old end.

**(b) Back to beats 40–48.**

| Beat | Value | dB |
|---|---|---|
| 32 | 0.3 | −10.46 |
| 36 | 0.3366 | −9.46 |
| 40 | 0.3776 | −8.46 |
| 42 | 0.4 | −7.96 |
| 44 | 0.6 | −4.44 |
| 46 | 0.8 | −1.94 |
| 48 | 0.8191 | −1.73 |
| 56 | 0.9 | −0.92 |

The step at 36 is gone, and one point stays at 36 (the line's value before the move). The moved points are back at 42, 44 and 46. Three points are left over at 36, 40 and 48, and **all three lie on the original line**, so the automation sounds the same as before the two moves but has three extra breakpoints.

**(c) One bar right: clip now at beats 44–52 (overlaps its old place).**

| Beat | Value | dB | What it is |
|---|---|---|---|
| 32 | 0.3 | −10.46 | unchanged |
| 36 | 0.3366 | −9.46 | left from (a) and (b) |
| 40 | 0.3776 | −8.46 | **old start** |
| 44 | 0.3776 | −8.46 | **new start: the old start's value, moved** |
| 46 | 0.4 | −7.96 | was beat 42 |
| 48 | 0.6 | −4.44 | was beat 44 |
| 50 | 0.8 | −1.94 | was beat 46 |
| 52 | 0.8191 | −1.73 | **new end, first point: the old end's value, moved** |
| 52 | 0.8586 | −1.32 | **new end, second point: the line's old value there** |
| 56 | 0.9 | −0.92 | unchanged |

The part left behind (beats 40–44) holds the old start's value flat. At the new end there is a step.

**(d) Far right: clip now at beats 92–100 (does not touch its old place).**

| Beat | Value | dB | What it is |
|---|---|---|---|
| 32 | 0.3 | −10.46 | unchanged |
| 36 | 0.3366 | −9.46 | left from before |
| 40 | 0.3776 | −8.46 | left from before |
| 44 | 0.3776 | −8.46 | **old start: kept, value from just before the clip** |
| 52 | 0.8586 | −1.32 | **old end: kept, value from just after the clip** |
| 56 | 0.9 | −0.92 | unchanged |
| 92 | 0.9 | −0.92 | **new start, first point: the line's value there** |
| 92 | 0.3776 | −8.46 | **new start, second point: the moved start value** |
| 94 | 0.4 | −7.96 | moved |
| 96 | 0.6 | −4.44 | moved |
| 98 | 0.8 | −1.94 | moved |
| 100 | 0.8191 | −1.73 | **new end, first point: the moved end value** |
| 100 | 0.9 | −0.92 | **new end, second point: the line's value there** |

At the old place, every point that was under the clip went with it. One point stayed at each old edge, and the two are joined by a straight line from the old start's value to the old end's value, not by a flat line. At the new place Live put a step at both edges.

**One rule fits all four moves.** The automation under the clip moves with it, edges included. Where the moved stretch meets the line around it, Live puts two points at one time (a step), unless the two values happen to be equal. Where it leaves a place, it keeps one point at each old edge with the value the line had just outside the clip.

Pictures of this reading exist and are kept privately, outside the repository.

---

## What was changed in Live, and put back

- **Audio settings:** Live started on ASIO, 48 kHz, 512 samples, where it took about a minute to load each Set. After the stalled bounce (SC-217) Live was closed and opened again; its "recover your work?" question was answered No, and the crash-report page it then showed sent no report. From then on the driver was MME/DirectX, with the devices Live offered for it. **At the end it was set back to ASIO, 48 kHz, 512 samples.**
- **Settings > Plug-Ins > Use VST3 Plug-In System Folders:** on for SC-323, **back to off**.
- **Browser:** the test label removed, the Sounds tags cleared, the filter view hidden again, and Current Project chosen as at the start.
- **View:** Undo History shown again in the side panel, and the Clip View height put back. A new Set at the end looked as at the start.

**Files.** The test Sets are kept privately, outside the repository. No Set of the owner's was opened or saved. Live was not running when the readings began, and it was quit normally at the end. Live and the plug-ins write their own settings, log, crash report and plug-in database on the system drive whenever they run.
