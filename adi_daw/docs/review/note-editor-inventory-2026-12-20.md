# SC-477 · What surrounds the notes · 20 December 2026

The largest gaps are **below the notes** and **in the two MIDI Tool tabs**. ADI has one velocity lane. Live also lets a player edit chance, release velocity and expression for each note. ADI opens one tool directly in each tab. Live offers twelve transformations and five generators.

Compared with ADI at `de6714d05`. **Present** means the operation is available, **Partly** means only some actions are available or the control works differently, **Missing** means no editor control was found. This is a code inventory, with no claim of visual or shortcut parity.

## From the clip title to the grid

| Live 12 control | ADI | What a player can do in ADI |
|---|---|---|
| Clip title and panels | Present | Enable, rename, colour, fold the panels and choose automatic, horizontal or vertical layout. |
| Main panel | Present | Edit start, end, loop, position, length and time signature. Choose, swap or commit a groove. |
| Extended properties | Present | Set Bank, Sub-Bank and Program where the song supports them. Live reserves Launch and Follow Actions for Session clips. |
| Editor tabs | Partly | Switch between notes and envelopes. Channel CC, pressure and pitch bend are available. The separate Note Expression tab is missing. |
| Clip scale | Present | Switch the scale on or off and choose a root and one of 35 scales. Mixed roots or scales show an asterisk. |
| Control Bar scale | Missing | Live also puts the switch and both choices between quantization and Follow. Its choices dim when off. See SC-362. |
| Fold, Scale and Highlight | Present | Fold to used pitches or to the scale plus occupied pitches. Scale and Highlight appear with clip scale on. Keys and rows show scale membership. |
| Piano and drum rulers | Partly | Piano, drum names, spelling and note numbers work. The unfolded ruler labels C octaves regardless of Highlight. See the reading below. |
| Tuning display | Missing | No tuning-specific key layout and pitch names or tuned frequency on hover in the note grid. |
| Preview | Present | Audition a key or pad and hear notes being added or moved. |
| Grid chooser | Present | Read the step, choose adaptive or fixed spacing, widen, narrow, toggle triplets and snapping. |
| Navigation | Partly | Drag either ruler, scroll, zoom, use the overview and zoom back. Both ruler double-clicks share one fit action. Live fits pitch and time independently. |
| Playback and loop | Present | Follow the playhead, scrub in the permanent strip or with Shift, chase held notes, move markers and adjust the loop brace. |
| Multiple clips and Focus | Partly | Click a bar or note to change foreground. N toggles Focus and greys the others. No momentary hold. Select, move, resize or mute across clips. Bars have fixed height, without hover reveal, joint resizing or duplication of selected bars. |
| Arrangement clips | Partly | ADI stacks up to eight clips, one bar per clip. Live allows eight tracks, lays clips on each track in sequence and supports drawing across boundaries. ADI commits a draw stroke to one clip. |
| Session clips | Missing | Session launch controls and Follow Actions are absent. No joint display that repeats up to eight looping clips until their starts coincide again. |

## Selection, editing and lanes

| Live 12 control | ADI | What a player can do in ADI |
|---|---|---|
| Find and Select | Present | Combine filters, invert, see active indicators and reapply. Pitch, Chance, Count with offset and grid grouping, and Velocity are available. Time uses whole beats and Duration uses sixteenths. |
| Condition and Scale filters | Partly | Active and Chance work. The Deviation switch has no data to match. Clip Scale works, but switching it off exposes no independent root or scale chooser. |
| Draw and select | Present | Draw with pitch lock or free movement, double-click to add or remove, box-select, switch between notes and time, invert, duplicate and deactivate. |
| Length, Split, Join and Chop | Partly | Drag ends, fit a time range, split at a point or range, join like pitches and chop to grid. No gesture to vary the chop count continuously. |
| Stretch and time commands | Present | Pull either stretch marker or redistribute around an interior point. Insert, duplicate or delete time and crop the clip. |
| Pitch utilities | Present | Read the range, transpose, fit to scale, invert and add intervals by semitones or scale degrees. |
| Time utilities | Present | Stretch by percentage, double or halve, set length by grid or duration, reverse and apply Legato. |
| Humanize | Missing | No amount and apply control to vary note timing. Velocity randomization changes dynamics. |
| Lane controls | Partly | Resize or hide Velocity with its divider. Missing lane chooser, show or hide all, Swap Lane and individual resizing by modified wheel or pinch. |
| Velocity | Present | Drag one or several markers, draw, edit on notes, enter numbers, randomize by amount and ramp between two values. |
| Velocity Deviation | Missing | No per-note range for variation on playback or reset of that range. |
| Release Velocity | Missing | No note-off velocity markers. |
| Chance | Missing | Find and the status readout expose probability. No percentage markers, randomization or Play All and Play One groups to create or dissolve. See SC-230. |
| Pitch bend, Slide and Pressure | Missing | No per-note lanes to select, draw or edit curves and breakpoints independently for simultaneous notes. |

## MIDI Tools

**Partly** · Transform and Generate support preview, Auto Apply, Apply and reset. There is no tool chooser or loader for user tools. ADI also has Functions and Chords, velocity arithmetic, overlap and polyphony controls, trim handles, line shapes and five ways to colour notes (clip, velocity, pitch, channel or degree).

| Live 12 tool | ADI | Operation or gap |
|---|---|---|
| Transform · Arpeggiate | Missing | Turn held chords into patterned runs. |
| Chop | Partly | Grid chop exists. No transformation with adjustable part counts, gaps and timing. |
| Connect | Missing | Fill gaps between notes with intermediate notes. |
| Glissando | Missing | Connect pitches with a per-note bend. |
| LFO | Missing | Write repeating modulation into note expression. |
| Ornament | Missing | Add flams or grace notes. |
| Quantize | Present | Functions and the settings dialog offer grid, start, end and amount. Live also lists it under Transform. |
| Recombine | Missing | Exchange timing, pitch, length or velocity between notes. |
| Span | Partly | Legato covers one articulation. No choice of tenuto or staccato. |
| Strum | Missing | Stagger chord attacks. |
| Time Warp | Missing | Retime a phrase along a curve. |
| Velocity Shaper | Present | Edit breakpoints, minimum, maximum, loop, rotation and division. |
| Generate · Rhythm | Missing | Build a rhythm from a repeating pattern with variations. |
| Seed | Missing | Scatter notes within chosen ranges. |
| Shape | Missing | Generate a melody along a drawn contour. |
| Stacks | Partly | Insert and voice a chord. No sequence of chord stacks or user banks. |
| Euclidean | Partly | Four voices, pattern, steps, density, division, pitch, velocity and rotation work. Pitch fields show note names even for drum pads. |

## What the 21 December reading settles

**Highlight and Fold.** In D# Dorian, Live keeps the seven scale marks with Highlight off. The rows lose their tint and the root keys return to black. The octave labels move from D# to the C keys, spelled B#2 at MIDI 60 and B#3 at 72. F3 reads E#3. Folding to the scale labels every remaining row, including the occupied E3 outside the scale. E3 has no mark. ADI keeps the marks, removes the tint and includes occupied pitches. Its unfolded labels stay on C either way, and [its spelling choices](../../src/adi/ui/note_geometry.hpp) do not produce B# or E#.

**Narrow Clip View.** Live keeps the clip controls, tool, Find and both lanes open. The editor loses space on the right. Near 800 px the grid chooser disappears. Near 650 px the right tabs, Find actions and ramp controls start to disappear. Near 520 px only the left controls fit. Widening restores the controls automatically. Smaller widths were not observed. ADI has no Chance lane on this revision, so the full combination cannot be compared.

The 20 and 21 December readings also cover the SC-235 arrow keys and SC-243 session settings, ranges, resets and rhythms. Ctrl+Shift+F for Find was settled by SC-587.

**Evidence** · Live 12 manual chapters 8, 10 (pp. 247–287), 11 (pp. 288–324), 12, 15 and 26, plus the 21 December SC-477 reading and the 18 December SC-362 reading §4. ADI [editor](../../src/juce/ui_clipview.cpp), [filters](../../src/adi/ui/note_filters.hpp), [channel envelopes](../../src/juce/ui_clip_controller.cpp), [Control Bar](../../src/juce/ui_controlbar.cpp), [tool controls](../../src/juce/ui_midi_tools.cpp) and [tool operations](../../src/adi/ui/midi_tools.cpp). Cross-checks in [shell tests](../../tests/test_ui_shell.cpp) include `clipViewNoteGrid`, `clipViewNotePreview`, `clipViewTools`, `noteEditorThemeRows` and `clipViewMulti`.
