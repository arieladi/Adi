# Live readings, 20 December 2026

**Live version, for every reading below:** Ableton Live 12 Suite, 12.4 (Build: 2026-04-24_d85a94ab5e), on Windows 11. The saved Sets carry the same build code.
**Screen:** 1920 × 1200, Live's zoom at 100 %. All "px" are real screen pixels.
**Method:** as on 14 and 18 December: Live was worked by hand on the screen, in new empty test Sets. Exact values were read from the saved Sets and from exported audio where useful. For SC-305's zone fades the zones were written into the test Sets first.
**Audio:** Live's own settings were left alone (ASIO, 48 kHz). Under that driver Live stalls for up to a minute and its transport does not run, so the readings that need no sound were taken with **Options > Audio Engine On** unticked (the menu switch, not a page in Settings). Sound was judged from exports.

| Reading | Result |
|---|---|
| SC-52 and SC-369 | settled for Accessibility; SC-52 not determined: there is no MIDI input to judge |
| SC-176 and SC-185, Crop Clip | settled |
| SC-235, keys in the Note Editor | settled |
| SC-240, a saved groove | settled: every value came back |
| SC-240, a groove with only Random | settled from exports and commits, not from live playback |
| SC-242, the Custom Controller Layout | settled; limits read with one tuning only |
| SC-243, Velocity Shaper and Euclidean | settled; a fixed folder for chord banks not seen |
| SC-245, recording over a clip with Monitor Off | **not determined**: the transport does not run under this driver (read on 21 December) |
| SC-287 | settled |
| SC-295, choke groups | settled |
| SC-303, a chain's pan | settled |
| SC-304, a drum chain dragged out | settled |
| SC-305, an empty rack | settled: the sound passes unchanged |
| SC-305, Auto Select | settled: kept per rack |
| SC-305, zone fades | settled |
| SC-309, a pad onto a pad | **Alt-drag not determined**; the plain drag read instead |
| SC-460, the mixer's right-click menu | settled |
| SC-507, Export while playing | settled; the position after Cancel not determined (read on 21 December) |
| SC-590, arrow keys, returns and Main | settled |
| SC-592, the Sample Rate field | settled at 48 kHz and with the engine off; **44.1 kHz not read** (read on 21 December) |

---

## SC-52 and SC-369: Accessibility, and the MIDI ports

### Options > Accessibility
**Steps.** The menu was read. "Speak Time in Seconds", which was off, was ticked. Live was quit and started again, the menu read again, and the entry unticked.

| Entry, in order | As found |
|---|---|
| Speak Info Text (Ctrl+Shift+Alt+H) | off |
| *(line)* | |
| Speak Menu Commands | **ticked** |
| Speak Minimum and Maximum Sliders Values | off |
| Speak Time in Seconds | off |
| Speak Parameter States | off |
| Speak Extended MIDI Note Description | **ticked** |

**It stayed.** After the restart, "Speak Time in Seconds" was still ticked, also in the new empty Set Live opens with, so it belongs to Live and not to a Set. It was then unticked, and the menu read as found.

### Settings > Tempo & MIDI
Nothing was changed on this page.
- **There is no MIDI input at all.** The "Input Ports" list, with its columns Track, Sync, Remote and MPE, is empty.
- So what Track shows for an input that was never set up by hand is **not determined**: there was no input to look at.
- **One output is listed:** the operating system's built-in synthesizer, with Track, Sync and Remote all off.
- **Control surfaces:** slot 1 holds a logging script of the project's own, with Input None and Output None. Slots 2 to 6 are None. Takeover Mode is None.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-176 and SC-185: Crop Clip in the Arrangement

**Steps.** A 20 s test file at 96 BPM (32 beats, so 1 beat is 0.625 s) sat at the start of three tracks: warped, unwarped, and warped with a loop. A time range was selected inside each clip and Ctrl+Shift+J pressed (Crop Clip is in the clip's right-click menu). The saved Set and the new files were read afterwards. Beats count from bar 1 = 0.

### (a) Only part of the clip selected, bars 3 to 5 (beats 8–16)

| | Warped clip | Unwarped clip |
|---|---|---|
| Arrangement start and length | beat 8, 8 beats | beat 8, 8 beats |
| Start and end inside the sample | 0 to 8 beats | 0 to 5.0 s |
| Loop | off, as before | off, as before |
| New sample file | yes, 5.0 s | yes, 5.0 s |

- The parts of the clip outside the selection are gone. The clip stays where the selection was.
- **A new sample is written every time, holding just the selected part**, so the clip's start in it is 0 and its end is the file's end.

### (b) A looped clip, with the selection longer than one pass
The loop ran over beats 2–8 of the sample (6 beats), and the clip was 32 beats long. Selected: bars 2 to 5, beats 4–16, which is two passes.

| | Before | After |
|---|---|---|
| Arrangement start and length | beat 0, 32 beats | **beat 4, 12 beats** |
| Loop | on, beats 2–8 of the sample | **still on, 0–6 of the new sample** |
| Where the clip starts playing | at the loop's start | **4 beats into the loop**, so the sound is unchanged |
| New sample file | | **yes, 3.75 s: just the 6 beats of the loop**, not the 12 beats selected |

**Where the files go:** the Set's own project folder, `Samples/Processed/Crop/`, named after the source with the date and time, for example `mono1k [2026-12-20 194656].wav`. The source was 48 kHz mono and 32-bit float, and so were the new files. The original sample stays where it was.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-235: keys in the MIDI Note Editor

**Steps.** A 4-bar MIDI clip was opened in the Clip View, with the editor on a fixed 1/16 grid. It held C3 at beat 4 (length 1, velocity 100), E3 at beat 8 (0.5, 80), G3 at beat 8 (0.5, 90) and E3 at beat 10 (0.5, 70). Beats count from the clip's start, and 1 beat was 69 px wide. After each key the Set was saved and the notes read from the file.

**One note selected (C3 at beat 4).**

| Key | Start | Length | Pitch | Velocity |
|---|---|---|---|---|
| before | 4 | 1 | C3 (60) | 100 |
| Alt+Right | **4.0145** | 1 | 60 | 100 |
| then Alt+Left | **4** | 1 | 60 | 100 |
| Ctrl+Shift+Up | 4 | 1 | 60 | 100 |
| Ctrl+Shift+Down | 4 | 1 | 60 | 100 |

- **Alt+Left and Alt+Right move the note's start without the grid, by one screen pixel** (1 ÷ 69 = 0.0145 beat at this zoom). So the step depends on the zoom. The undo step is "Move Notes".
- **Ctrl+Shift+Up and Ctrl+Shift+Down change no value. They grow the selection by one note.** From E3 at beat 8, Up added the next note (G3 at beat 8), and Up again the one after it (E3 at beat 10). Down then added the note before (C3 at beat 4). Further presses had nothing left to add.

**The loop region selected** (a click on the loop bar; Info View calls it "Loop Brace"). It ran from beat 0 to 16.

| Key | Region after |
|---|---|
| Alt+Right, Shift+Right, or Right alone | 0.25–16.25, one grid step to the right |
| Alt+Left, Shift+Left, or Left alone | one grid step back |
| Alt+Up, Shift+Up, or Up alone | 16–32, by its own length to the right |
| Alt+Down, Shift+Down, or Down alone | by its own length back |
| Ctrl+Right, Ctrl+Left | end moves: 0–16.25, then 0–16 again |

So **Alt and Shift make no difference here. The arrows only move the region; only Ctrl resizes it.** The notes did not move.

**A time selection in the editor** (dragged over empty time, about 2.2.3 to 2.4.1).
- **Alt+Right** did not move it: it **collapsed to an insert mark** near its end (2.4.2). **Alt+Left** then moved that mark by a hair, without the grid (2.4.1+).
- **Shift+Right** and **Shift+Left** stretch the selection from the insert mark to the next grid line on that side (2.4.1+ to 2.4.2, then 2.4.1 to 2.4.1+).
- **Alt+Up** did nothing. **Shift+Up** stretched the selection to the next note's start (2.4.1+ to 3.1.1).

**Several notes selected (all four).** **+ and − only zoom the editor in and out.** No note changed, and the notes stayed selected.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-240: a saved groove

**Steps.** A 2-bar MIDI clip of eighth notes (C3) was made with velocities 100, 60, 90, 50, 110, 70, 80, 40, repeated, and the note at beat 2.5 moved late to 2.6. Its groove was extracted with Extract Groove(s). In the Groove Pool it was set to Base 1/8T, Quantize 35 %, Timing 82 %, Random 13 %, Velocity −45 %. The groove was then dragged from the pool to a folder in the Browser, which saved it as `Groove.agr`. The file was read, then loaded into a new Set by double-clicking it.

**A freshly extracted groove starts at** Base 1/16, Quantize 0 %, Timing 100 %, Random 0 %, Velocity 0 %. Base offers 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32.

**What the file holds** (`.agr`, compressed text like a Set):

| Field | In the file | Unit |
|---|---|---|
| Name | `Groove` | text |
| Pattern | a whole MIDI clip with 16 notes | see below |
| Length | loop 0 to 8 | beats, so 2 bars |
| Base (`Grid`) | 2 | place in the Base list, counted from 0: 2 = 1/8T |
| Quantize (`QuantizationAmount`) | 35 | percent |
| Timing (`TimingAmount`) | 82 | percent |
| Random (`RandomAmount`) | 13 | percent |
| Velocity (`VelocityAmount`) | −45 | percent |
| Annotation | empty | text |

**The pattern is not a plain copy of the clip.**
- **Times are kept exactly, in beats**: the late note is at 2.6.
- **All pitches become C1 (36), and every note is 1/64 long** (0.0625 beat).
- **Velocities are scaled up so that the loudest becomes 127.** 110 became 127, 100 became 115.45, 60 became 69.27, 40 became 46.18: each × 127 ÷ 110.
- The pool's **Global Amount is not in the file**; it belongs to the Set.

**Loaded into a new Set: every value came back**, the pattern note for note, the name, the length, Base 1/8T, 35 %, 82 %, 13 % and −45 %.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-240: a groove with only Random

**Steps.** Straight sixteenth notes were given a groove with Base 1/16, Random 100 %, Timing, Quantize and Velocity 0 %, Global Amount 100 %. The groove was committed in several clips and the notes read from the saved Set. For the loop question, a one-bar clip with the same groove was looped 16 times in the Arrangement, playing a short tone, and exported twice. The same clip without the groove, exported beside it, was exact to 0.04 ms.

**How far a note moves.** Over 2048 committed notes: **from −51.3 to +51.3 ticks** (960 ticks to a beat). That is **0.214 of a sixteenth**, or about 0.053 beat, early or late. The offsets are spread evenly over that range, not bunched in the middle. Velocities did not change. Each note's end moves by its own amount, so lengths changed too: notes of 192 ticks became 112 to 274 ticks long.

**A second commit gives different offsets.** Two identical clips, committed one after the other, shared no pattern. The first three notes moved by +39.3, −50.3 and +3.4 ticks in one, and by 0.0, −39.0 and −22.5 in the other. In a longer clip, each bar got its own offsets.

**Loop passes: the same, except the first.** In the exports, the first pass had one set of offsets and **passes 2 to 16 all shared another, identical to 0.1 tick**. The second export had new values but the same behaviour: pass 1 on its own, pass 2 and those after it alike. So offsets are not drawn again at each pass, but every new start of playback draws new ones. Live's playback was not recorded, only exported.

The exported sound is kept privately, outside the repository.

---

## SC-242: the Custom Controller Layout of a MIDI track's tuning

**Steps.** In a Set with the tuning 19-EDO loaded from the Browser, the mixer's MIDI From area was used. With a tuning loaded, each MIDI track gets two more rows there: **Bypass Tuning** (a switch) and a note-mapping list with a "…" button. The list reads: All Keys (the default), Black Keys Only, White Keys Only, Closest In Pitch To Keyboard, a line, **Custom Controller Layout**. With the last one chosen, "…" opens a window called **Configure MIDI Layout**.

**The window's controls, in order:**

| Group | Control | Choices, with 19-EDO | Default |
|---|---|---|---|
| Pinned Note | **Key** (list) | C-2 (0) to G8 (127), every semitone | C3 (60) |
| Pinned Note | **Play: Octave** (list) | 0, 1, 2, 3, 4, 5, 6 | 2 |
| Pinned Note | **Play: Pitch Class** (list) | the tuning's 19 notes: C, C#, D♭, D, D#, E♭, E, E#\|F♭, F, F#, G♭, G, G#, A♭, A, A#, B♭, B, B#\|C♭ | C |
| Layout Options | **Map To** (list) | All Keys, Black Keys, White Keys | All Keys |
| Layout Options | **Skip Every … Notes** (number) | 1 to 18, in steps of 1 | 1 |
| Layout Options | **Octave Every … Keys** (number) | 1 to 19, in steps of 1 | 12 |
| Layout Options | **Unfilled Notes Play** (list) | Silence, Following Notes | Silence |
| Buttons | Reset, Cancel, Save | | |

- The numbers take typing and the Up and Down arrows. A typed number outside the range (0, 999) was refused and the old one stayed.
- 18 and 19 are one less than, and equal to, this tuning's notes per octave. Whether the limits follow the tuning was not tried with a second tuning here (see the readings of 21 December).

**Saved with the Set, per track.** The layout was set to Key E3 (64), Play 2 and E♭, White Keys, Skip Every 3, Octave Every 17, Following Notes, then saved with the window's Save button, and the Set was saved.
- **The Set closed and opened again: everything came back**, the choice "Custom Controller Layout" and all seven values. In the file they sit in the track, as `ControllerLayoutCustomization`.
- **A new Set with the same tuning loaded: the layout was gone.** The track was on All Keys, and the window showed the defaults in the table.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-243: Velocity Shaper and Euclidean

**Steps.** A 1-bar MIDI clip with sixteen notes was opened. Velocity Shaper was chosen in the Clip View's Transform panel and Euclidean in its Generate panel. Each control was driven to both ends with the arrow keys or typed numbers, then reset with Delete.

### (a) Ranges and reset values

| Tool | Control | Minimum | Maximum | Delete resets to |
|---|---|---|---|---|
| Velocity Shaper | Loop | 1 | 16 | 1 |
| Velocity Shaper | Rotate | 0 | 255 | 0 |
| Velocity Shaper | Division | a list: 1/16, 1/8, Grid | | starts at 1/16 |
| Euclidean | Steps | 2 | 16 | 16 |
| Euclidean | Density | 1 | 16 | 8 |
| Euclidean | Division (Live writes "Divison") | 1/4, 1/4T, 1/8, 1/8T, 1/16, 1/16T, 1/32, 1/32T, in that order | | 1/16 |
| Euclidean | Pitch, each voice | C-2 | G8 | **C1, for all four voices** |
| Euclidean | Velocity, each voice | 1 | 127 | 100 |
| Euclidean | Rotation, each voice | 0 | 15 | 0 |

- **A freshly opened Euclidean has the voices on D#1, D1, C#1 and C1** (top to bottom: green, red, blue, orange). Delete does not go back there: it puts any voice on C1.
- **Density goes to 16 even when Steps is lower** (tried with 6 steps).
- Pitch and velocity limits were driven on the first voice, and pitch reset on all four. Rotation was driven on the first voice, at 16 steps. A double-click was not tried, only Delete.

### (b) 16 steps, Density 8, no rotation
These are the values the tool opens with. After Generate, the saved notes were:

| Voice | Pitch | Steps that fire |
|---|---|---|
| 1 (green) | D#1 | 1, 3, 5, 7, 9, 11, 13, 15 |
| 2 (red) | D1 | 1, 3, 5, 7, 9, 11, 13, 15 |
| 3 (blue) | C#1 | 1, 3, 5, 7, 9, 11, 13, 15 |
| 4 (orange) | C1 | 1, 3, 5, 7, 9, 11, 13, 15 |

**All four voices fire on the same eight steps**, each note 1/16 long at velocity 100.

### (c) Are the settings kept?
**Neither per clip nor per Set: the running program keeps one set of values for everything.**
- Euclidean was set to Steps 10, Density 3 and voice 1 Rotation 5. The second clip on the track showed the same values, and so did the first clip again.
- After saving, opening a new Set and opening the first one again, the values were still 10, 3 and 5. A new clip on **another track** showed them too.
- **The saved file does not hold them.** It holds only which tool each track shows (`SelectedTransformationName`, `SelectedGeneratorName`).
- **Restarting Live clears them.** After the restart for SC-369, Euclidean was back at 16 steps, Density 8 and no rotation.

### (d) Where Live looks for the user's own tools and chord banks
- **Tools:** Max for Live devices (`.amxd`) in the **User Library**, in two folders that Live makes itself: **`MIDI Tools/Max Transformations`** and **`MIDI Tools/Max Generators`**. Both were there, empty. The tool lists have a "User:" part at the bottom. With the folders empty it offers one starter each: "Max MIDI Transformation" and "Max MIDI Generator". No tool of the user's own was put there, since that library is not a test folder.
- **Chord banks for Stacks:** files ending in **`.stacks`**, plain JSON text holding lists of chords per scale size. Live's own is `Default Chord Bank.stacks` in its program folder (`Resources/Misc`). **No fixed folder is needed:** a bank written for the test, in the test project, showed in the Browser, and a **double-click on it loaded it** ("Stacks: Loaded Second"). Stacks then shows an extra "Bank" row with its name. Dragging the file onto the chord pad did nothing. Whether Live also looks in a set folder for banks was not seen.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-245: recording over a clip with Monitor Off

**Not determined on this day.** The test was set up but could not be run:
- The Set holds an armed audio track with a 20 s tone clip, Monitor Off, and punch in and out set to bars 3 to 5, inside the clip.
- The answer needs Live to play and record in real time. With the audio engine on, under ASIO, **Play lit up but the position stayed at 1.1.1 for more than 15 s**, the CPU meter stayed empty and clicks took effect only later. With the engine off nothing runs either. An export does not record, so it cannot stand in.
- On 14 December the same trouble was got round by switching Live's audio driver for a while. These readings were not to change Live's settings, so that was not done.

It was read on 21 December under MME/DirectX (`docs/LIVE-READINGS-21-December-2026.md`, section SC-245).

---

## SC-287: an instrument from the Browser with an audio track selected

**Steps.** A new Set with tracks 1 MIDI, 2 MIDI, 3 Audio, 4 Audio. Audio track 3 was selected, then Operator was double-clicked in the Browser's Instruments list.

**What Live did.**
- **It made a new MIDI track**, named "5 Operator", with Operator on it.
- **It went to the far right, after the last track** (after 4 Audio), not next to the selected track 3.
- **The new track was selected** and its Device View shown. Its Arm button was lit. The undo step is "Insert Device and Track".

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-295: choke groups

**Steps.** A Drum Rack with two chains in choke group 1, exported at 48 kHz. Chain one was triggered first, chain two 2.5 s later, on an exact beat. Each case was also exported with the choke off, and the two files were subtracted to see what the choke did.

**(a) A one-shot sample (Simpler, 1 kHz tone): silent about 1 ms after chain two's note.** The level starts to fall at the first sample of chain two's note (within 0.02 ms). It is about half gone over the first millisecond, and from 1 ms on nothing is left (more than 80 dB down).

**(b) An instrument with a long release (Operator, release 10 s): just as fast.** Chain one was ringing in its release, and the same cut came at the first sample, with nothing left after about 1 ms. A note still held down when chain two was hit was cut the same way. The release is skipped.

**(c) A reverb inside chain one: its tail rings on.** Only the sample is cut. The reverb's own sound then died away at its own pace:

| After chain two's note | 0.2 s | 0.4 s | 0.8 s | 1.5 s | 3 s | 5 s |
|---|---|---|---|---|---|---|
| Level at 1 kHz | −27 dB | −41 dB | −46 dB | −62 dB | −104 dB | silent |

**(d) Both notes at exactly the same place: only one chain sounds, the one with the higher note.** Chain A was a low tone and chain B a high tone, on C1 and C#1.

| Chain order in the list | A's note | B's note | Sounds |
|---|---|---|---|
| A, B | C1 | C#1 | B only |
| B, A | C1 | C#1 | B only |
| A, B | C#1 | C1 | A only |
| B, A | C#1 | C1 | A only |

- **Swapping the two notes swaps which chain sounds. Swapping the chains in the list changes nothing.**
- Writing the two notes in the other order inside the file changed nothing either.
- The losing chain is silent from the start (more than 100 dB down). Live seems to play notes at one place from low to high, so the last one chokes the others.

The exported sound is kept privately, outside the repository.

---

## SC-303: a chain's pan control

**Steps.** An Audio Effect Rack with one chain (Utility, at its defaults) and the chain's pan set to five places, one track each. The mono source was 1 kHz at −12.04 dB. The stereo source was 1 kHz at −12.04 dB left and −18.06 dB right. Each track was exported.

| Chain pan | Mono: left | Mono: right | Stereo: left | Stereo: right | Against centre, left / right |
|---|---|---|---|---|---|
| hard left (50L) | −9.03 | silent | −9.03 | silent | **+3.01** / −100 or less |
| half left (25L) | −9.72 | −17.37 | −9.72 | −23.39 | **+2.32 / −5.33** |
| centre | −12.04 | −12.04 | −12.04 | −18.06 | 0 / 0 |
| half right (25R) | −17.37 | −9.72 | −17.37 | −15.74 | **−5.33 / +2.32** |
| hard right (50R) | silent | −9.03 | silent | −15.05 | −100 or less / **+3.01** |

All levels are in dB.
- **Centre changes nothing. The favoured side rises, up to +3.01 dB, and the other falls**: a sine and cosine law with 0 dB at the centre.
- **A stereo signal is balanced, not mixed:** each side only gets its own gain, the same as for mono. Nothing from the left reaches the right.

The exported sound is kept privately, outside the repository.

---

## SC-304: dragging a drum chain out to a track

**Steps.** Three Drum Racks with two chains each. Every track held the same clip twice, once in the Arrangement and once in a Session slot: C1 at beat 0, D1 at beat 4, C1 at beat 8. In the Session mixer, with the rack unfolded, one chain's title was dragged to the empty area right of the tracks. The notes were then read from the saved Set.

**Arrangement and Session clips behaved exactly alike, and one drag handled both.**

| Case | Dragged chain | Source clip afterwards | New track's clip |
|---|---|---|---|
| **Shared Receive note** (both chains on C1) | Receive C1, Play C3 | **all three notes stay**, the C1 notes too | both C1 notes, with their velocities |
| **All Notes** | Receive All | all three notes stay | **no clip at all**, in either view |
| **Receive differs from Play** | Receive C1, Play C2, the only chain on C1 | **the C1 notes are taken out**, D1 stays | both C1 notes **at the original pitch, C1** |

- **So Live moves the notes a chain receives, but leaves a copy behind when another chain in the rack still needs them.**
- **The pitch is not translated.** It needs no translation: the new track gets a whole new **Drum Rack** holding that one chain, with its Receive and Play notes as they were.
- The clip on the new track has the same place and length as the source clip.
- The chain is gone from the source rack. The new track goes to the right of the last track, takes the chain's name, and is selected. The undo step is "Insert Device and Track".

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-305: an empty Audio Effect Rack

**Steps.** Two audio tracks played the same 1 kHz tone (peak −12.04 dB), one through an Audio Effect Rack with no chains, one with no device. Both were exported as separate files.

**The sound passes unchanged.** Both files read −12.04 dB, and the largest difference between any two samples was **0**.

The exported sound is kept privately, outside the repository.

---

## SC-305: Auto Select

**Steps.** Auto Select (the arrow button above a rack's chain list) was switched on in the Audio Effect Rack on track 4 and left off in the Instrument Rack on track 5. The Set was saved, a new Set opened, then the first one opened again.

**Each rack kept its own switch**: on for track 4, off for track 5. The file holds one `IsAutoSelectEnabled` value per rack. An Audio Effect Rack and an Instrument Rack start with it off; a Drum Rack starts with it on.

**One catch:** Auto Select does not count as a change to the Set. No star appears in the title, and Ctrl+S on its own saved nothing: after reopening, the switch was off again. It was kept only once something else in the Set had been changed too (here, a track was switched off).

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-305: fades in a rack's zones

**Steps.** The zones were written into test Sets, opened in Live and exported. For (a) and (b) the chain held an Operator playing a steady sine. A second track without zones played every velocity from 1 to 127, which gave the table from loudness back to velocity.

**(a) Key zone.** Keys 40 to 100, with the fade from 40 to 60 (20 keys wide), notes at velocity 100.

| Place in the fade | Key | Velocity that reached the instrument |
|---|---|---|
| start | 40 | about 5 (below what the table reads well) |
| one quarter | 45 | **28** |
| half | 50 | **52** |
| three quarters | 55 | **76** |
| end | 60 | 100 |
| outside | 39 | no sound |

**(b) Velocity zone.** Velocities 20 to 127, with the fade from 20 to 60 (40 wide). A note's velocity is scaled by its place in the fade.

| Place in the fade | Velocity played | Velocity that reached the instrument |
|---|---|---|
| one quarter | 30 | **8.0** |
| half | 40 | **20.5** |
| three quarters | 50 | **37.8** |
| end | 60 | 60 |
| outside | 19 | no sound |

**One rule fits every key and velocity tried, in both zones: a straight line,**
velocity out = velocity in × (value − zone start + 1) ÷ (fade width + 1).
So the very first step of a fade already lets a little through.

**(c) Chain selector zone.** Zone 40 to 100, with the fade from 40 to 60, a steady 1 kHz tone through the chain, and the selector parked on each value.

| Place in the fade | Selector | Output against full level |
|---|---|---|
| outside | 39 | silent |
| start | 40 | −22.5 dB (× 0.075) |
| **one quarter** | 45 | **−7.25 dB (× 0.434)** |
| **half** | 50 | **−2.70 dB (× 0.733)** |
| **three quarters** | 55 | **−0.62 dB (× 0.931)** |
| end | 60 and 80 | 0 dB |

**This fade is not a straight line but a quarter of a sine wave** (equal power): level = sin(90° × (value − zone start + 1) ÷ (fade width + 1)). It gives 0.434, 0.733 and 0.931, as measured.

The exported sound is kept privately, outside the repository.

---

## SC-309: dragging a pad onto a pad

**The Alt-drag could not be read.** It needs Alt held down while the mouse button is let go, and the means used to work Live in these readings could not hold a key through a drag. So nothing here says what Alt-drag does: the nested Instrument Rack, its notes, choke, sends and pitches are **not determined**. It takes one Alt-drag by hand to settle, and the test Set for it is kept.

**What was read instead: the same drag without Alt.** Four Drum Racks, each with a return chain. Pad A had Receive C1, Play C2, choke 1, send −6 dB, volume −3.1 dB, pan 15L. Pad B had Receive C#1, Play C4, choke 2, send −12 dB, volume −6 dB, pan 20R. In two racks, pad B had a second layer with Play C5, choke 3 and its own mixer values.

| Drag without Alt | Result |
|---|---|
| A onto B | the two pads **swap places**: A now receives C#1, B receives C1 |
| B onto A | the same |
| A onto the pad with two layers | the same; both layers now receive C1 |
| the layered pad onto A | the same |

- **Only the Receive notes change.** Every chain kept its Play note, choke group, send, volume and pan, and no rack was nested.
- The clip's notes were not touched, so C1 now plays what C#1 played before.
- The undo step is "Paste Into Drum Pad".

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-460: the right-click menu on mixer controls

**Steps.** In the Arrangement's track controls, Track Volume, Track Pan and Send A were right-clicked on a track without automation and on one with an envelope on all three, first with Automation Mode off and then on. There were two returns.

**Every entry, in order.** Lines separate the groups. Only the entries with a shortcut named have one.

| Group | Entry | Shortcut | Volume | Pan | Send |
|---|---|---|---|---|---|
| 1 | Select Split Stereo Pan Mode | | – | yes | – |
| 1 | Disable Send | | – | – | yes |
| 1 | Disable All Sends | | – | – | yes |
| 2 | Show Automation | | yes | yes | yes |
| 2 | Show Automation In New Lane | | yes | yes | yes |
| 3 | Show Modulation Source 1: Clip Envelope | | yes | yes | yes |
| 4 | **Delete Automation** | Ctrl+Del | only with an envelope | only with an envelope | only with an envelope |
| 4 | Return to Default | Del | only when the value is not the default | not tried | not tried |
| 5 | Edit MIDI Map | Ctrl+M | yes | yes | yes |
| 5 | Edit Key Map | Ctrl+K | yes | yes | yes |
| 6 | Copy Max for Live Path | | yes | yes | yes |

**The three states:**
- **No automation:** the list without Delete Automation.
- **An envelope exists:** Delete Automation is there too. This is the only entry that the envelope adds.
- **Automation Mode on:** the same entries, in both cases. It neither adds nor removes any.

**Greyed out:** only "Show Modulation Source 1: Clip Envelope" was ever greyed. It was greyed on the track without automation every time. On the automated track it was greyed at first and usable later, after that track, with its clip's time, had been selected. So it seems to depend on a selected clip rather than on automation; that was not tested on its own.

Return to Default was found by moving Track Volume to −5 dB. With every control at its default it is missing, not greyed. Whether it and Delete Automation can appear together was not looked at.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-507: Export while playing

**Steps.** Play was pressed and Export Audio/Video called (Ctrl+Shift+R). This was done with the audio engine switched off, because under the ASIO driver Live was set to, playback does not run (see SC-245). With the engine off, Play lights up and Live counts itself as playing, but the position stays at 1.1.1.

**What Live did.**
- **It asks first.** Before any Export window opens, Live shows **"This action will stop audio. Proceed?"** with OK and Cancel. Play is still lit while the question stands.
- **OK stops playback at once, and the Export window opens with Play already off.** So playback stops before the window appears, not when the render starts.
- **Cancel in that question:** no Export window, and Play stays on.
- **Cancel in the Export window:** Play stays off. **Playback does not go on.**

**Not determined:** where a real playback would stand after Cancel, since the position did not move. Nor was the question seen with sound running: with the engine on under ASIO, Play lit up but Live's clock did not run. Live then opened the Export window without asking, and Play stayed lit, also after Cancel there. Both were read on 21 December (`docs/LIVE-READINGS-21-December-2026.md`, section SC-507).

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-590: moving the track selection with the arrow keys, returns and Main

**Steps.** A Set with two audio tracks, returns A and B, and Main. A track's title was clicked, then arrow keys pressed. Wrap Keyboard Navigation (Navigate menu) was on when last looked at, on 14 December; it was not looked at again.

**In the Arrangement** (tracks stand one above the other):

| From | Down | Up | Right | Left |
|---|---|---|---|---|
| Return A | Return B | the last ordinary track | | |
| Return B | **Main** | Return A | unfolds it | folds it |
| **Main** | stays on Main | Return B | unfolds it | folds it |

- The order is: ordinary tracks, returns, Main. **It does not wrap:** Down on Main stays there, and Up on the first track stays on the first track.
- Left and Right do not move the selection. On Return A they were not pressed.

**In the Session mixer** (tracks stand side by side):

| From | Right | Left | Down | Up |
|---|---|---|---|---|
| Return A | Return B | the last ordinary track | into the return's empty slot area; A stays the track | back to its title |
| Return B | **Main** | Return A | | |
| **Main** | stays on Main | Return B | **scene 1** is selected | |

- Here too **it does not wrap**: Right on Main stays, and Left on the first track stays.

---

## SC-592: the Sample Rate field

**Steps.** The field stands in the Control Bar between the MIDI map button and the CPU meter. It was read, clicked and right-clicked.

| State | Text |
|---|---|
| 48 kHz | **`48.0 kHz`** |
| audio engine switched off (Options > Audio Engine On unticked) | **`48.0 kHz`**, unchanged |
| 44.1 kHz | **not read** |

- **44.1 kHz was not read** because it means changing the sample rate in Live's Settings, and these readings were not to change any setting. It was read on 21 December (`docs/LIVE-READINGS-21-December-2026.md`, section SC-592).
- **With the engine off**, other things change around it: the CPU meter beside it shows an orange **OFF**, and the status bar turns orange with "The audio engine is off. Please click here to choose an audio device from Live's Audio Settings." Settings > Audio then shows Driver Type "No Audio".
- **A click opens Settings on its Audio page.**
- **A right-click does nothing** beyond lighting the field up: no menu. The right-click was tried with the engine off, the click with it off and on, with the same result.

Pictures of this reading exist and are kept privately, outside the repository.

---

## What was changed in Live, and put back

- **No setting on any Settings page was changed.** The audio page was checked after the last restart: ASIO, 48 kHz, 512 samples, as before.
- **Options > Audio Engine On** was unticked for most readings and ticked again at the end.
- **Options > Accessibility > Speak Time in Seconds** was ticked for SC-369 and unticked again.
- **View:** the Groove Pool is hidden again, and the Browser width, Clip View height and Browser place (Current Project) were put back. A new Set at the end looked as at the start.
- **MIDI tools:** the restart cleared the tried values; the Stacks chord bank was reset by hand.
- The saved groove went into the test project, not into the User Library. Nothing was written to the User Library and nothing was installed.

**Files.** The test Sets and the exported sound are kept privately, outside the repository. Every Set opened or saved was a test Set made for these readings; no Set of the owner's was opened. Live was not running at the start and was quit normally at the end. Live writes its own settings, log and library database on the system drive whenever it runs.
