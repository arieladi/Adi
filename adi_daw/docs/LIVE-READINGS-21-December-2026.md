# Live readings, 21 December 2026

**Live version, for every reading below:** Ableton Live 12 Suite, 12.4 (Build: 2026-04-24_d85a94ab5e), on Windows 11.
**Screen:** 1920 × 1200, Live's zoom at 100 %.
**Method:** as on 20 December: Live was worked by hand on the screen, in new test Sets and in copies of the test Sets of 20 December. Exact values were read from the saved Sets and from recorded audio where useful.
**Audio:** as found before anything was touched: Driver Type ASIO, In/Out Sample Rate 48000, Default SR & Pitch Conversion High Quality, Buffer Size 512 samples (input latency 16.2 ms, output latency 17.0 ms, Driver Error Compensation 0.00 ms, overall 33.2 ms); Test Tone Off, Tone Volume −36 dB, Tone Frequency 440 Hz, CPU Usage Simulator 50 %. The Control Bar's sample rate field read "48.0 kHz". Under ASIO the transport does not run, so SC-245, SC-507 and SC-592 were read under MME/DirectX, where playback had run on 14 December. The driver was changed for those three readings only.

| Reading | Result |
|---|---|
| SC-242, which key plays which note | **runs not determined**: no MIDI input, and no running transport under ASIO. Read instead: the window's limits and Reset values under 7-EDO |
| SC-243, Euclidean with more hits than steps | settled |
| SC-245, punch recording with Monitor Off | settled |
| SC-309, Alt-drag of a pad | **not determined**: a key could not be held through a drag |
| SC-477, the scale display and a narrow Clip View | settled; a Clip View under about 520 px not seen |
| SC-507, after Cancel in the Export window | settled |
| SC-592, the Sample Rate field at 44.1 kHz | settled |

---

## SC-242: which key plays which note under a Custom Controller Layout

**The four recorded runs were not done.** A run needs two things that were not to be had within these readings' rules:
- **Something to play keys 48 to 84.** Settings > Link, Tempo & MIDI lists **no MIDI input at all** (as on 20 December). The only other source would be Live's Computer MIDI Keyboard. It is off (Options menu), and switching it on is a setting these readings were not to change.
- **A transport that runs, for recording.** Under ASIO, Play lit up again, but the position stayed at 1.1.1 for 5 s. The driver could be changed only for SC-245, SC-507 and SC-592.

So which note each key records, and which keys stay silent, is **not determined** for Reset, for the seven saved values of 20 December, for those values with Following Notes changed to Silence, and for Skip Every 3.

**What was read: the window under another tuning, 7-EDO.** A new Set, 7-EDO loaded from Browser > Tunings by double-click (Tuning area: Octave 3, Note 5, 440.00 Hz). Track 1's note mapping was set to Custom Controller Layout and "…" opened Configure MIDI Layout. The numbers were driven with 40 to 50 presses of Up and Down, and out-of-range numbers typed in.

| Control | Under 7-EDO | Under 19-EDO (limits from 20 December; Reset read on this day) |
|---|---|---|
| Key | C3 (60) when opened | C3 (60) |
| Play: Octave, a list | **−7 to 12**; 2 when opened | 0 to 6; 2 |
| Play: Pitch Class, a list | **0\7, 1\7, … 6\7** (the step numbers); 0\7 when opened | the 19 note names; C |
| Skip Every … Notes | **1 to 6**; 7 typed was refused; 1 when opened, 1 after Reset | 1 to 18; 1 |
| Octave Every … Keys | **1 to 12**; 13 typed was refused; **12 when opened, 7 after Reset** | 1 to 19; **12 when opened, 19 after Reset** |
| Map To / Unfilled Notes Play | All Keys / Silence, also after Reset | the same |

- **Skip Every's highest value is one less than the tuning's notes per octave** in both tunings.
- **Octave Every's highest is 12 or the tuning's notes per octave, whichever is larger.**
- **Reset sets Octave Every to the tuning's notes per octave** (7, or 19). A window that was never set up opens with 12 in both tunings.
- The other Reset values were the same in both: Key C3 (60), Octave 2, the first pitch class, Map To All Keys, Skip Every 1, Unfilled Notes Play Silence.
- Seen on the way: values typed into the window went into the Undo History at once, as "Change … Customization". After Reset and then Cancel, the typed values (Skip 3, Octave Every 5) were back. They stayed when 19-EDO replaced 7-EDO in the same Set.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-243: Euclidean with more hits than steps allow

**Steps.** A new Set, a 1-bar MIDI clip on track 1 (loop 0 to 4 beats). Euclidean was chosen in the Generate panel, with Division 1/16, Auto on (it writes the clip again at each change) and all rotations 0. The voices were as the tool opens: D#1, D1, C#1, C1. The values were typed into the fields, the Set saved after each case, and the notes read from the file.

**(a) Steps 6, Density 16.** Density takes 16 and keeps showing 16; it is not cut back to 6. **Every voice fires on all 16 sixteenths of the bar** (steps 1 to 16), each note 1/16 long at velocity 100. All four voices are the same.

**(b) Steps 10, Density 3.** **Every voice fires on sixteenths 1, 4, 7, 11 and 14.** So the 10-step pattern (hits on 1, 4 and 7) starts again at sixteenth 11 and is cut off at the end of the bar. All four voices are the same.

| Case | Voice 1 (D#1) | Voice 2 (D1) | Voice 3 (C#1) | Voice 4 (C1) |
|---|---|---|---|---|
| Steps 6, Density 16 | 1–16 | 1–16 | 1–16 | 1–16 |
| Steps 10, Density 3 | 1, 4, 7, 11, 14 | 1, 4, 7, 11, 14 | 1, 4, 7, 11, 14 | 1, 4, 7, 11, 14 |

**(c) The largest Rotation at Steps 6 is 15**, the same as at 16 steps. Typing 99 into voice 1's Rotation gave 15, and 50 presses of Up stayed at 15. It was then set back to 0. With Density 16 every step fires, so this rotation changes no note.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-245: recording over a clip with Monitor Off

**Steps.** Under MME/DirectX at 48 kHz, playback ran. A fresh copy of the test Set of 20 December was used (tempo 96, so one beat is 0.625 s):
- Track **"take"** holds the Arrangement clip `mono1k` (a 1 kHz tone, −15.1 dBFS RMS) from bar 1 to bar 9. It is armed, with Monitor **Off** and input Ext. In 1. Under this driver that input is a virtual cable carrying nothing, so it records silence (−96.7 dB noise).
- **Punch-In and Punch-Out on**, the punch range bar 3 to bar 5 (beats 8 to 16), inside the clip.
- To hear what Live plays, track **"empty"** was set to input **Resampling** (Live's Main output), Monitor Off, and armed as well (Ctrl-click, since Exclusive Arm is on). It recorded into a **Session clip slot**, which a punch does not cut.

Arrangement Record (F9) started from 1.1.1, the slot's record button was clicked right after (it began at bar 2, the next bar), and playback was stopped near bar 12. The recorded files were read sample by sample.

**What Live did.**

| Range | Heard on the Resampling take (Live's Main output) |
|---|---|
| bar 2 to bar 3 (beats 4 to 8), before the punch | **the old clip: tone at −15.1 dBFS**, as the file |
| bar 3 to bar 5 (beats 8 to 16), inside the punch | **nothing: exact digital silence, from beat 8.0000 to 16.0000 to the sample** |
| bar 5 to bar 9 (beats 16 to 32), after the punch | **the old clip again, −15.1 dBFS** |
| from bar 9 | silence; the clip ends there |

- So **with Monitor Off, the old clip plays before and after the punched range, and is muted inside it.** The new recording (silence from the input) is not heard there either, because Monitor is Off.
- Bar 1 is not on the Session take, which started at bar 2. A second file Live wrote in the same pass, 2.5 s long and not used in the Set, holds the tone all through.
- **Afterwards the Arrangement holds** `mono1k` 0–8, the new take 8–16, and `mono1k` 16–32 (continuing at the clip's own beat 10). The take is cut exactly to the punch range.

**Seen on the way, not asked for:**
- **The punch switches were off when the Set was opened, although the file says on.** The copy's source has `PunchIn` and `PunchOut` true. Live showed both off, and a Set saved from there had them false. They were switched on by hand for the pass above.
- **A first pass ran with punch off by accident.** It recorded over the whole clip, and the Resampling take was **silent all through: with no punch and Monitor Off, the old clip was not heard at any point while it was being recorded over.**

The recorded sound is kept privately, outside the repository.

---

## SC-309: Alt-dragging a drum pad onto another, second try

**Still not read: a key could not be held down through a drag.** The means used to work Live could press, move and release the mouse, and hold a key for a set time, but only one after the other, never at once. That was checked with Shift: Shift held for 5 s, and a click on a second track header sent alongside it, selected only that track, so Shift had already been let go. The drag tried with Alt held this way (pad A onto pad B, in a copy of the test Set of 20 December) gave the same plain swap as on 20 December, undo step "Paste Into Drum Pad", and was undone. It still takes one Alt-drag by hand.

---

## SC-477: the scale display in the MIDI Note Editor

**Steps.** A 1-bar MIDI clip held ten notes, one after another: D#2, D#3, F3, F#3, G#3, A#3, C4, C#4, D#4, all in D# Dorian, and **E3**, outside it. In the Clip View's Scale area the root was set to D#/E♭ and the scale to Dorian, with Scale Mode on. This changed the Set's scale in the Control Bar too, to "D#/E♭ Dorian". Each state was pictured and the key strip read pixel by pixel.

### (a) Highlight Scale switched off

| | Highlight Scale on (for comparison) | **Highlight Scale off** |
|---|---|---|
| Rows of the scale's notes | tinted purple | **not tinted**, like the others |
| Octave labels at the left | on the **root (D#) rows**: D#2, D#3, D#4 | on the **C rows, spelled B#**: B#2 (C3, note 60), B#3 (C4, note 72) |
| Root keys (D#) | the whole key purple | **plain black, like other keys** |
| Small mark beside each key in the scale | purple, on all seven (D#, F, F#, G#, A#, C, C#) in every octave | **kept: the same purple marks** |
| Key outside the scale (E) | no mark | no mark |

- In both states the notes are named in the scale's spelling: **E#3 for F3 and B#3 for C4**; the outside note reads E3.
- The Fold and Scale buttons stay. Scale is Fold to Scale.

**Fold to Scale on, Highlight Scale still off:** only the scale's rows are shown, **plus the row of E3**, which holds a note. **Every row has a label now**, in the scale spelling (… D#2, E#2, F#2, G#2, A#2, B#2, C#3, D#3, **E3**, E#3, F#3 … B#4). Each scale row keeps its purple key mark; the E3 row has a plain white key with no mark. Rows are not tinted.

### (b) Making the Clip View narrower

**Steps.** Same clip and Set. Opened: the **Find** panel (magnifier button; a row with "Pitch", the scale's note buttons B# C# D D# E E# F# G G# A A# B, "Invert" and "Select"), the **Velocity** lane and the **Chance** lane (both at once, from the lane chooser: Velocity, Release Velocity, Chance), and one MIDI tool (Transform tab, **Arpeggiate**). The Clip View is as wide as the window, less the Info View on the left and the Undo History panel on the right. It was narrowed by dragging the Undo History panel wider, and below that by un-maximising the window. Two tracks were deleted from the test Set, because the Session View's own minimum width otherwise stopped the panel. The view was then widened again in the same steps.

**What Live did: it hides nothing. The editor is cut off from the right.**
- **The left part never changes**: the Clip box (Start, End, Loop, Position, Length, Signature, Groove, Scale) and the Arpeggiate tool keep their full width and every control at every step.
- **The note editor takes all the loss**, and its rows are cut off from the right, not rearranged. In order of what went first:
  1. with the Clip View about 800 px wide: the editor's grid setting at the top right ("1/16" and its menu);
  2. at about 650 px: the right part of the editor's top row: the MPE tab, then most of Envelopes ("En…"); the Find row loses "Invert" and "Select"; the Velocity lane's bottom row stops after "Ramp";
  3. at the narrowest that could be made, about 520 px: the top row reads "Fold, Scale, Highlig…"; the Find row stops after D#; the bottom row stops at "Velocity, Randomize". Both lanes, the notes and the Find panel are still there, only narrower.
- **Everything came back by itself when widened.** No button was needed.
- **The narrowest was set by Live's window.** The window cannot be made narrower than about 1380 px, and the Undo History panel no wider than about 610 px. So what Live does with a Clip View under about 520 px was not seen.
- Seen on the way, not asked for: **View > "Arrange Clip View Panels Automatically"** was ticked. When the Clip View was made very tall for (a), Live stacked the panels in one column, with headings Clip, Launch, Pitch & Time, Transform and Generate, instead of tabs side by side. Back at normal height, it showed tabs again.

Pictures of this reading exist and are kept privately, outside the repository.

---

## SC-507: after Cancel in the Export window

**Steps.** Under MME/DirectX at 48 kHz, in an empty new Set in Session View, tempo 120, start marker at 1.1.1. Space started playback, and the position ran (2.3.2 after 3 s). File > Export Audio/Video was called with Ctrl+Shift+R while it played. The position was read from the Control Bar after each step.

**What Live did.**
1. **The question "This action will stop audio. Proceed?" (OK, Cancel) came first, and playback went on behind it**: 3.1.4 when it appeared, 6.3.1 just before it was answered.
2. **OK stopped playback at once, at 6.3.3**, and the Export Audio/Video window opened.
3. **Cancel in the Export window: playback did not start again by itself.** Play stayed off for 5 s after.
4. **The position stayed at 6.3.3, where it had stopped**, not at the start marker.
5. The next Space started from **1.1.1**, the start marker, as a plain Stop and Play would.

Seen on 20 December with the engine off: Cancel in the question itself leaves playback on, with no Export window (`docs/LIVE-READINGS-20-December-2026.md`, section SC-507).

---

## SC-592: the Sample Rate field at 44.1 kHz

**Steps.** Under MME/DirectX, Settings > Audio > In/Out Sample Rate was set from 48000 to **44100**. The list offers 22050, 32000, 44100, 48000, 88200 and 96000 under this driver. The field at the right of the Control Bar (between "MIDI" and the CPU meter) was read with the engine on, then with Options > Audio Engine On unticked, then on again.

| State | Exact text in the field | The CPU meter next to it |
|---|---|---|
| 44100, engine on | **`44.1 kHz`** | `2 %` |
| 44100, engine off | **`44.1 kHz`** (unchanged) | **`OFF`**, white on orange |
| 44100, engine on again | `44.1 kHz` | `2 %` |
| 48000, for comparison (20 December and this day) | `48.0 kHz` | |

So the field shows one decimal and "kHz", and does not change when the engine is switched off; the "OFF" sign takes the CPU meter's place instead. Settings showed the latencies for 44100: input 186 ms, output 92.9 ms, overall 279 ms, with buffers of 8192 and 4096 samples. The rate was then put back to 48000.

Pictures of this reading exist and are kept privately, outside the repository.

---

## What was changed in Live, and put back

- **Audio settings (for SC-245, SC-507 and SC-592 only):** Driver Type ASIO to **MME/DirectX**, with the input and output devices Live had stored for that driver; In/Out Sample Rate 48000 to 44100 and back to 48000 for SC-592. **All put back**, and checked on Settings > Audio before quitting: ASIO, 48000, High Quality, 512 samples, latencies 16.2 / 17.0 / 33.2 ms as found. The MME/DirectX page was also back at 48000 before the switch back.
- **No other setting was changed.** The Settings page last shown is Record, Warp & Launch, as at the start.
- **Options > Audio Engine On** was unticked for SC-242, SC-243, SC-309, SC-477 and part of SC-592, and ticked again.
- **View:** the window was un-maximised and the Undo History panel widened for SC-477 (b). The window is maximised again, and the panel back at its usual width. The Browser is back on Current Project with the filter view off. The Clip View height was put back after SC-477 (a).
- **MIDI tools:** Euclidean was left at Steps 10, Density 3. Those values live only in the running program, and quitting Live clears them (seen on 20 December).
- Tracks were deleted only in a test Set that was not saved after. Nothing was installed. Nothing was written to the User Library.

**Files.** The test Sets and their recordings are kept privately, outside the repository. Every Set opened or saved was a test Set or a copy of one; no Set of the owner's was opened. Live was not running at the start and was quit normally at the end. Live writes its own settings, log and database on the system drive whenever it runs.
