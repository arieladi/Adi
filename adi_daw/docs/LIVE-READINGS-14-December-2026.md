# Live readings, 14 December 2026

**Live version, for every reading below:** Ableton Live 12 Suite, 12.4 (Build: 2026-04-24_d85a94ab5e), on Windows 11.
**Screen:** 1920 × 1200, Live's zoom at 100 %. All "px" are real screen pixels.
**Method:** Live was worked by hand on the screen, in new empty Sets. Where sound mattered it was rendered or recorded and measured. Exact stored values were read from the saved Sets (an `.als` file is compressed text). Two readings used copies of those test Sets with values written into the file first: SC-662 (the colour number) and SC-607 and (a) (automation lines).
**Audio:** most readings ran on the MME/DirectX driver, because ASIO4ALL stalled.

| Reading | Result |
|---|---|
| SC-532 | settled |
| SC-562, 2 questions | settled |
| SC-577 | settled |
| SC-578 | settled |
| SC-590 | settled for MIDI and audio tracks; returns and Main not read |
| SC-592 | settled |
| SC-602 | settled |
| SC-607, 2 questions | settled |
| SC-609 | settled; the 64 s limit was seen at one tempo only |
| SC-610 and (c) | settled; the row is wrong |
| SC-624, SC-629 | settled |
| SC-628, 7 questions | settled |
| SC-630 | settled; one number in the row was not reproduced |
| SC-645 | settled; one detail open |
| SC-648 | settled; exact change-over heights known to 18 px |
| SC-660, SC-661 | **not determined: the rows have no text** |
| SC-662 | settled |
| (a) red automation mark | settled |
| (b) Multiband Dynamics | settled |

---

## SC-532: which clips a bounce leaves out

**Steps.** Audio track 3 held three 4 s tones (300, 400, 500 Hz) with gaps; the middle one was switched off with `0`. Track 4 held two tones. Clips or time were selected and Ctrl+B pressed.

**What Live did.**
- **Switched-off clips are left out.** With all three clips selected, the new track got only the 300 and 500 Hz clips, at their own places. The place of the 400 Hz clip stayed empty.
- With only the switched-off clip selected, Bounce to New Track is greyed and Ctrl+B does nothing.
- **Gaps stay gaps.** The new track gets one clip per source clip, not one long clip. All of them play from one audio file that covers the whole selection.
- **A time selection cuts clips.** From 2.1.1 to 10.1.1, the half-covered first and last clips were split in the source, and only the selected halves were bounced.
- **Several tracks give several new tracks**, each placed right under its source. The undo step then reads "Bounce to New Tracks".
- **A track switched off in the mixer is still bounced**, with sound in the file. Its new track is switched off too.
- The bounced source clips are switched off afterwards, not deleted.
- **A MIDI track with no instrument stops the whole bounce.** Live says: "Track "1-MIDI" cannot be bounced because it has no audio output." With that track and an audio track selected together, nothing at all was bounced.
- With only a track selected, Bounce to New Track is greyed.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-562: Record Quantization

### Question 1: what "1/8 with triplets" and "1/16 with triplets" do to a note
**Steps.** A MIDI clip with notes at known times was recorded from track 1 into track 2 with the setting on. Besides the four asked positions, every 1/48 of a beat was tested. Undoing Live's separate "Record Quantization" step showed that the raw notes had arrived at exact times.

**What Live did.** Each note goes to the nearest line of the straight and triplet lines taken together.

| Note (beats) | 1/8 + 1/8T puts it at |
|---|---|
| 0.30 | 1/3 |
| 0.40 | 1/3 |
| 0.45 | 1/2 |
| 0.50 | 1/2 |

**Exact ties have no fixed rule.** The same tie goes to the earlier line in some beats and the later line in others: 5/12 went to 1/3 or to 1/2, 7/12 to 1/2 or to 2/3, 1/6 to 0 or to 1/3. Only 5/6 always went up to 1. With 1/16 + 1/16T, 1/12, 5/24, 7/24, 7/12, 17/24 and 19/24 went either way, 5/12 always went to 1/2 and 11/12 always to 1. This looks like rounding noise, so ADI may choose either line.

### Question 2: the menu's words
Edit > Record Quantization, in order: No Quantization · Quarter-Note Quantization · Eighth-Note Quantization · Eighth-Note Triplets Quantization · Eighth-Note and Triplets Quantization · Sixteenth-Note Quantization · Sixteenth-Note Triplets Quantization · Sixteenth-Note and Triplets Quantization · Thirty-Second Note Quantization.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-577: adaptive grid and ruler at each zoom

**Steps.** A new Set's Arrangement (grid Narrow) was zoomed through 34 steps. At each one the distance between grid lines and the ruler's labels were measured.

**What Live did.**
- **Grid:** Live uses the step (4 bars, 2 bars, 1 bar, 1/2, 1/4 …) whose lines stand nearest to 20 px apart. Measured spacings ran from 14.5 to 28.1 px, so it changes at about 14.1 and 28.3 px (20 ÷ √2 and 20 × √2).

| Width of one bar | Grid |
|---|---|
| 3.5–7 px | 4/1 |
| 7–14 px | 2/1 |
| 14–28 px | 1/1 |
| 28–57 px | 1/2 |
| 57–113 px | 1/4 |

- **Ruler, bars and beats:** the smallest step (each twice the last) whose labels stand at least 40 px apart. 39.8 px was refused, 40.7 px accepted.

| Width of one bar | A label every |
|---|---|
| 40 px and up | 1 bar, then beats once a beat is 40 px |
| 20–40 px | 2 bars |
| 10–20 px | 4 bars |
| 5–10 px | 8 bars |
| 2.5–5 px | 16 bars |

- **Ruler, finer than a beat** (labels like 1.1.3): these need about 80 px. They were missing at 73 px and present at 83.8 px.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-578: where Triplet Grid is unavailable

**Steps.** With the adaptive grid on, the Arrangement was zoomed and Ctrl+3 pressed at each grid size.

**What Live did.**
- Triplet Grid works at a 1/2 grid and at every finer one tried (1/2T, 1/4T, 1/8T, 1/32T, 1/128T).
- It is greyed at 1 bar and longer, and Ctrl+3 does nothing there.
- If it is on and you zoom out to 1 bar, the grid reads plain 1/1. Zoom back in and the triplets return by themselves.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-590: the Tab order in the Arrangement

**Steps.** Navigate > Use Tab Key to Move Focus was switched on (it was off, and is off again). Tab was pressed from the lanes until it came round, and Info View's title was read at each stop.

**What Live did.** The order, starting from the lanes:
1. Set/Delete Locator, Previous Locator, Next Locator, Automation Mode, Lock Envelopes
2. For the selected track only: Track Title Bar, Input Type, Input Channel, Monitoring, Output Type, Output Channel, Track Activator, Solo/Cue, Arm Recording
3. An audio track adds: Track Volume, Track Pan, Send A, Send B
4. Waveform Vertical Zoom, Waveform Vertical Zoom Level, Optimize Arrangement Height, Optimize Arrangement Width
5. Loop/Punch-Recording Region, then the lanes (Info View says "Clip/Device Drop Area"), then Set/Delete Locator again

Shift+Tab is the exact reverse. With automation showing, the automation choosers are not extra stops.

**Not determined:** the order when a return or Main is selected; only a MIDI and an audio track were tried.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-592: the Control Bar's titles, Session selector and Sample Rate

**Steps.** The pointer was held over every control and Info View's title read.

**What Live showed,** left to right: Show/Hide Browser, Tap Tempo, Tempo, Phase Nudge Down, Phase Nudge Up, Time Signature Numerator, Time Signature Denominator, Global Groove Amount, Metronome, Metronome Settings, Quantization Menu, Scale Mode, Current Scale Root, Current Scale Name, Follow, Arrangement Position, Play Button, Stop Button, Arrangement Record Button, MIDI Arrangement Overdub, Automation Arm, Re-Enable Automation, Capture MIDI, Session Record Button, Loop Start/Punch-In Point, Punch-In, Arrangement Loop, Punch-Out, Loop/Punch-Region Length, Draw Mode, Computer MIDI Keyboard, Key Map Mode, MIDI Map Mode, Sample Rate, CPU Meter, Overload Indicator, Session View Selector, Arrangement View Selector.

- **Sample Rate** stands near the right end, between the MIDI map button and the CPU Meter.
- **The view selectors** are the last two at the far right, Session left of Arrangement.
- Two small lights, beside the Key and MIDI buttons and after the CPU area, have no title.
- A Link button shows under ASIO but not under MME/DirectX. Global Groove Amount was missing in an empty Set and showed once the Set held clips.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-602: which three collection colours an item shows

**Steps.** My own test tone in the Browser was given the collections one at a time, in the order Gray, Purple, Blue, Green, Orange, Favorites (red), Yellow. All were cleared afterwards.

**What Live did.** It shows at most three small squares: **the first three in the list's own order** (Favorites, Orange, Yellow, Green, Blue, Purple, Gray), whatever order they were set in.

| Set on the item | Squares shown |
|---|---|
| Blue, Purple, Gray | blue, purple, gray |
| + Green | green, blue, purple |
| + Orange | orange, green, blue |
| all seven | red, orange, yellow |

The squares sit at the right end of the row, left to right in that order.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-607: Utility's Channel Mode

### Question 1: the switch points under automation or a macro
**Steps.** Channel Mode was mapped to a macro, the macro was typed by number, then swept in a straight line from 0 to 127 over 32 s. A tone with 3 kHz left and 4 kHz right was bounced through it to find each change.

**What Live did.** The order is Left, Stereo, Right, Swap.

| Change | Macro, typed | Macro, swept | Share of the sweep | ADI today |
|---|---|---|---|---|
| Left → Stereo | between 21 and 22 | 21.2 | 0.167 | 1/6 |
| Stereo → Right | between 63 and 64 | 63.5 | 0.500 | 1/2 |
| Right → Swap | between 105 and 106 | 105.9 | 0.834 | 5/6 |

**ADI's points are Live's.** Automation drawn straight on Channel Mode cannot sweep at all: its points hold whole modes and its line is a staircase that changes exactly at each point.

### Question 2: greyed Width and Mid/Side
**They keep showing their value.** With Width at 137 %, Left showed the knob, its hand and "137 %", all greyed. In Mid/Side mode, "0" stayed readable in Left and Right. In both modes Mono, Bass Mono and the phase button of the unused side (Ø R in Left, Ø L in Right) are greyed too. The Bass Mono frequency is not.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-609: the short/long limit when a sample is dropped into Simpler

**Steps.** Samples of many lengths were dropped on an empty MIDI track and into an empty Simpler, at three tempos and two time signatures. Settings were Loop/Warp Short Samples Auto, Auto-Warp Long Samples On, Default Warp Mode Beats.

**What Live did.** Simpler always loaded in Classic, with **Loop off**, Snap on and 6 voices. **Only Warp changes with length.**

| Tempo and meter | Longest seen without Warp | Shortest seen with Warp | 24 bars are |
|---|---|---|---|
| 120 BPM, 4/4 | 48 s | 48.25 s | 48 s |
| 180 BPM, 4/4 | 31.9 s | 32.1 s | 32 s |
| 120 BPM, 3/4 | 35.9 s | 36.1 s | 36 s |
| 60 BPM, 4/4 | 63.9 s | 64.1 s | 96 s |

**The limit that fits all four: longer than 24 bars or longer than 64 s, whichever comes first.** The 64 s part was seen at 60 BPM only, where 64 s is also 16 bars.

The row expects a long sample to loop. It did not: Loop stayed off at every length tried.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-610 and (c): Keep Latency on new tracks

**Steps.** A new audio and a new MIDI track were made, the button was read on screen, and its stored value was read from the saved Set.

**What Live did.**
- **Both kinds start with it on.** The stored value is on for both.
- On a new **MIDI** track monitoring is Auto, and the button is lit orange.
- On a new **audio** track monitoring is Off, and the button is greyed. It is still on: setting monitoring to Auto or In lights it without touching it.
- So the row's "starts off" misread the grey. `docs/LIVE-REFERENCE.md:428` is right, and the row's fix should not be built as written.
- **Where it is:** in the mixer's Track Options section, under Track Delay, switched on with View > Mixer Controls > Track Options (off by default). Info View calls it "Keep Monitoring Latency in Recording". Returns and Main have only Track Delay.
- The owner's User Library holds no default tracks, so these are Live's factory values.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-624 and SC-629: Main Out and Cue Out

**Steps.** With outputs 1 and 2 on, as mono and as stereo, both lists were opened in the mixer.

**What Live showed.** Both lists are the same: **1/2, 1, 2, a line, Configure…** With the stereo pair switched off in Output Config they read 1, 2, Configure…, and a stored 1/2 stays, greyed.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-628: a track sent to Ext. Out

**Steps.** A test tone on tracks sent to Ext. Out, its channels and Output Config changed, the hardware output recorded and Main exported.

1. **A stored channel the device lacks** is kept and shown greyed ("7/8"). The track is silent at the hardware (at least 96 dB down) and is not sent elsewhere. Its meter still moves, in blue instead of green.
2. **Output Config splitting or joining a pair:** the stored choice is kept, greyed, and not remapped. It works again when its channels come back. The window warns: "This change will disable active track routings. To view and modify track routings, choose In/Out from the View menu."
3. **Sends:** a track on Ext. Out still feeds its returns at full level.
4. **Export of Main:** the track is left out, but what its sends put into the returns is in. Live rendered faster than real time (16 s in under about 5 s) and did not refuse. The Rendered Track list still offers the track on its own.
5. **Configure…** opens Settings on the Audio page with a hint strip. The routing does not change.
6. **Grouping:** Ext. Out (stereo, mono or missing) and Sends Only are all kept. Only a track on Main was moved to the group.
7. **Mono sum:** exactly (left + right) × 0.5, which is −6.02 dB, so equal left and right come out at the same level. It goes only to the chosen channel.

Pictures of answers 1, 2, 5 and 6 exist and are kept privately, outside the repository. Answers 3, 4 and 7 were measured in sound and have no picture.

---

## SC-630: arrow keys on a send

**Steps.** A send at the bottom was selected and Up pressed, with the stored value read after set numbers of presses.

**What Live did.** **Each press is exactly 1 dB.** The first goes from −inf to −69 dB. Then 20 presses reach −50, 50 reach −20, 60 reach −10 and **70 reach 0 dB**, where it stops. Down is −1 dB, and Shift with an arrow is 0.1 dB.

The row's 20 presses to −50 dB is right. Its "78 reach 0 dB" was not reproduced.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-645: the MIDI meter, and an armed track

**Steps.** A MIDI file with notes at nine velocities, then controller, pitch bend and pressure data, was played. The meter was filmed on the playing track and on an armed track fed by it.

**What Live showed.**
- **An armed track's meter is the same as the playing track's**, picture by picture.
- The meter is a column of dots, 13 at the default mixer height and more when it is taller.
- **A note** lights an orange column at once, about velocity × 13 ÷ 127 dots high and at least one:

| Velocity | 1 | 16 | 32 | 48 | 64 | 80 | 96 | 112 | 127 |
|---|---|---|---|---|---|---|---|---|---|
| Dots | 1 | 2 | 3 | 5 | 7 | 8 | 10 | 11 | 13 |

- The column falls back in 0.1–0.15 s. Its top dot stays lit for about 1 s and then falls; all is dark about 1.3 s after the note began.
- **Controller, pitch bend and pressure** light only the bottom dot, in yellow (240, 220, 0), not the notes' orange (255, 156, 57). It goes out 0.4–0.5 s after the last message.

**Not determined:** whether the top dot waits a fixed second or waits for the note to end, because every test note was 1 s long.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-648: dB numbers beside the meter

**Steps.** The mixer's edge was dragged and the numbers read at each height. Height here is the volume section only, from its border line to the track's colour bar. The row's 324 px counts other sections too.

| Height of the volume section | Numbers |
|---|---|
| 61, 71 px | 0, 24, 48 |
| 89 px | 0, 12, 24, 36, 60 |
| 107 px | 0, 12, 24, 36, 48 |
| about 123 px (a new Set's default) | 0, 12, 24, 36, 48, 60 |
| 125 px | 0, 6, 12, 18, 24, 36, 48, 60 |
| 143, 161 px | 0, 6, 12, 18, 24, 30, 36, 48, 60 |
| 179, 197 px | 6 above 0, then 0, 6, 12, 18, 24, 30, 36, 42, 48, 60 |
| 215 px and taller (to about 650) | 6 above 0, then every 6 from 0 to 60 |

Dragging the edge moves in 18 px steps, so the exact height where each set changes over is known only to one step.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-660 and SC-661

**Not determined.** Both rows are empty in `docs/SANITY-CHECK.md`, on main and in the commit that added them (`f2166c0f9`). They name only a file (`src/adi/ui/track_edits.hpp`) and "look", so there is nothing to read in Live. The session that wrote the rows must say what it meant.

---

## SC-662: how Live picks a new track's colour

**Steps.** In eleven new Sets, tracks and returns were added in several orders and the stored colours compared. Three sequences that chance did not bring up were read by writing their number into copies of a test Set.

**What Live does.** It is not random track by track. Each new Set gets one random number, and all colours follow from it.
- The number, divided by 8, leaves a remainder of 0–7. That picks one of **eight fixed sequences of 17 colours**. The place to start in it is random too.
- **Audio and MIDI tracks** share one counter and go forward through the sequence in the order they are made, wherever they are put. Undo steps the counter back.
- **Main** takes the colour one place before the start. **Returns** go backward from there: two before, three before, and so on.
- **A Group** copies the colour of its first track and does not move the counter.
- After 17 colours it starts round again.

All eleven Sets fitted with no mismatch. The numbers are places in Live's palette, counted from 0:

| Remainder | Sequence |
|---|---|
| 0 | 22 3 2 19 18 6 20 7 17 16 1 4 5 21 10 9 23 |
| 1 | 24 11 0 16 2 1 3 15 17 6 20 23 22 10 25 26 12 |
| 2 | 14 1 4 19 18 20 21 6 17 16 3 2 0 25 10 12 26 |
| 3 | 17 16 3 1 2 15 0 26 14 12 24 10 25 8 20 22 21 |
| 4 | 21 7 22 8 10 9 24 23 25 11 12 0 26 2 1 16 3 |
| 5 | 1 14 16 0 3 2 26 24 11 25 12 9 10 23 20 6 8 |
| 6 | 19 4 2 17 1 3 18 6 5 21 20 8 7 10 9 11 25 |
| 7 | 0 1 2 16 15 17 18 6 4 3 7 8 10 22 24 12 25 |

Pictures of this reading exist and are kept privately, outside the repository.

---

## (a) The red automation mark

**Steps.** Controls of each kind were automated in a test Set and the marks measured pixel by pixel.

**What Live drew.** The same mark everywhere: **a red dot 4 × 4 px with its four corner pixels missing** (12 red pixels, colour 255, 77, 71), with a dark rim 1 px wide, so 6 × 6 px in all.

| Control | Where the dot sits |
|---|---|
| Knob (device knob, pan, send) | top left, at the corner of the square around the knob's ring, so it touches the ring at about half past ten |
| Button (Mute, Makeup, Track Activator) | top left corner, 1 px in from the button's outer edge |
| Number box or slider box (120 Hz; the Arrangement's volume, pan and sends) | top left corner, the same |
| Chooser (Channel Mode) | top left corner, the same; it covers part of the first letter |
| Plain number without a box (Compressor's Thresh) | top left corner of the number |
| **Volume fader in the Session mixer** | **not a corner:** on the right tip of the triangle handle, halfway up it, so it moves with the handle |

Not tried: an upright slider inside a device.

Pictures of this reading exist and are kept privately, outside the repository.

---

## (b) Multiband Dynamics

### How a ratio is written and typed
**Steps.** Numbers were typed into the high band's Above and Below ratios, each confirmed with Return.

- **Written "1 : x"**, two decimals, for Above and Below alike. A new device shows 1 : 1.00.
- **The number you type is the left side of "n : 1", and Live shows it turned over.** Type 0.5 and it reads 1 : 2.00; type 4 and it wants 1 : 0.25.

| Typed | Above shows | Below shows |
|---|---|---|
| 0 | 1 : Inf | 1 : Inf |
| 0.25 | 1 : 4.00 | not tried |
| 0.4 | 1 : 2.50 | not tried |
| 0.5 | 1 : 2.00 | 1 : 2.00 |
| 1 | 1 : 1.00 | 1 : 1.00 |
| 4 | 1 : 0.50 (its limit) | 1 : 0.25 (its limit) |
| 1000 | 1 : 0.50 | 1 : 0.25 |
| −3 | 1 : Inf | not tried |

- **Range:** Above 1 : 0.50 to 1 : Inf, Below 1 : 0.25 to 1 : Inf.
- **A colon is dropped and letters are ignored.** "1.6:1" became 1.61 and showed 1 : 0.62, "1.2:9" became 1.29 and showed 1 : 0.78, and "inf" changed nothing.
- **Arrow keys** move the typed number by 0.1: from 1 : 1.00, Up gives 0.91 and five Ups 0.67; ten Downs from there give 2.00.
- The saved Set stores 1 minus the typed number (Above from −1 to 1, Below from −3 to 1).

### What the display shows when a band adds gain
**Steps.** A steady −23 dB tone (3 kHz left, 4 kHz right) was played through the high band.

| Setting | Number shown | Block colour |
|---|---|---|
| Above −40 dB, 1 : 0.50 (adds gain) | **+16.8** | blue-green |
| Below −10 dB, 1 : 2.00 (adds gain) | **+6.6** | blue-green |
| Above −40 dB, 1 : 2.00 (takes gain away) | −8.4 | dark red |

- **The bars show the level after the band's gain.** They grow past the input when gain is added and stop short of it when gain is taken away. There is one bar for left and one for right.
- **A small orange tick on each bar marks the level before.**
- **The gain is written as a number with its sign** at the bottom left of the band, in the bars' blue.
- The Above or Below block turns blue-green for a ratio that adds gain and dark red for one that takes it away, even with no sound. At 1 : 1.00 it is only an outline.

Pictures of this reading exist and are kept privately, outside the repository.

---

## What was changed in Live, and put back

Every change was put back and checked in a new Set before Live was closed.
- **Audio settings:** ASIO, ASIO4ALL v2, 48 kHz, 512 samples. Output Config and the MME/DirectX output device are back too.
- **Use Tab Key to Move Focus:** off.
- **Browser:** collection colours cleared from the test tone, and the six collection names that had appeared in the sidebar hidden again.
- **View:** Info View, lower pane, mixer height and maximised window as before.

Record Quantization and Triplet Grid were changed only inside test Sets.

**Files.** The test Sets and the measuring scripts are kept privately, outside the repository. No Set of the owner's was opened or saved. Live itself writes its settings, log and library database on the system drive whenever it runs.
