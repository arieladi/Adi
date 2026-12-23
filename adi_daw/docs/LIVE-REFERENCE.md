# How Live 12 behaves

This file is a short, facts-only reference of how Ableton Live 12 behaves, for seats that cannot see the
private research.
Each line was either measured in Live 12 or read in its manual, and says which at its end.
Where ADI decided to differ from Live, the decision is in docs/DECIDED.md and it wins over this file.
Dated readings with their steps and full tables are in their own pages: docs/LIVE-READINGS-14-December-2026.md
(Live 12.4: seventeen SANITY-CHECK rows, the red automation mark and Multiband Dynamics' ratios),
docs/LIVE-READINGS-18-December-2026.md (seven rows), docs/LIVE-READINGS-20-December-2026.md (nineteen rows)
and docs/LIVE-READINGS-21-December-2026.md (seven rows).

## Undo and history

- Dragging a track fader, pan knob or send knob is one undo step, labelled Change "Track Volume", Change
  "Track Panning" or Change "<return name>"; a drag of 20 moves is still one step (measured in Live 12)
- Undo labels quote the parameter name, for example Change "Output Gain" for the Utility gain knob; Track
  Delay and clip renames give the generic Change Value (measured in Live 12)
- After the only step is undone, the Edit menu reads "Nothing to Undo", and Redo carries the same name as
  the step (measured in Live 12)
- A fader drag on several selected tracks moves all of them as one step (measured in Live 12)
- Clip gestures are one step each: Drop Clip(s), Resize Clip, Change Fade, Move Warp Marker(s); inserting
  a warp marker is its own step (Live 12 manual, chapter 5)
- Note gestures are one step each: Draw Notes, Move Notes, Change Velocity; stretching notes is Stretch
  Notes (measured in Live 12)
- The first pencil stroke on an automation parameter is Draw Envelope and one Undo removes the whole
  envelope; a click on the line is Add Breakpoint; a breakpoint drag is Moving Breakpoints (measured in
  Live 12)
- Loading a device by double-click or drag is one step, Insert Device, whichever device it is; loading a
  preset onto a track that already has a device adds a second device (measured in Live 12)
- Other labels: Delete Track(s), Insert Return Track, Insert Audio Track, Set Track Color, Move Tracks,
  Delete Parameter "<name>", Split, Join, Crop Clip(s), Slide Clip Content, Nudge Clip(s), Deactivate
  Clip, Capture MIDI, Create Crossfade(s), Import MIDI File, Insert Clip, Humanize, Fit to Scale
  (measured in Live 12)
- These make no undo step: Solo, arming a MIDI track, Solo in Place, launching a Session clip, Stop, the
  Draw Mode toggle, choosing an automation lane, Back to Arrangement, per-parameter Re-Enable Automation,
  auditioning a take lane, Show Take Lanes (measured in Live 12)
- Solo changes do not mark the Set as changed, so saving does not store them (measured in Live 12)
- Cancelling a text edit with Esc adds no step (measured in Live 12)
- Pressing 0 on a selected clip deactivates it (label Deactivate Clip) and the Edit item then reads
  Activate Clip (measured in Live 12)
- After a long sample finishes analysing following a drop, Live adds its own step (Reset Warp Markers and
  Loop), so an immediate Undo can undo that step instead of the drop (measured in Live 12)
- Live 12.4 has an Undo History panel in the View menu (Ctrl+Alt+Z), not in the Edit menu; it lists
  newest on top, the label text without "Undo", and long labels are truncated (measured in Live 12)
- Clicking a row in Undo History undoes or redoes up to that row in one go; newer rows stay listed in
  grey until a new action replaces them; undo/redo cycles add no rows; steps that cannot be undone are
  not listed (measured in Live 12)
- The bottom row of Undo History is Open Live Set with the current file name, even after several Save As;
  the history is not saved with the Set and starts afresh at each opening (Live 12 manual, chapter 5)
- Each Arrangement range command (Cut, Delete, Paste, Duplicate, Insert Silence, Delete Time, Cut Time,
  Duplicate Time) undoes in one step for clips, automation, time signatures and locators; the exception
  is the loop brace, which Undo does not move back after Insert Silence and the Time commands (measured
  in Live 12)
- Range labels are Cut Clip, Delete Clip(s), Paste Clip(s), Duplicate Clip, Insert Silence, Delete Time,
  Cut Time and Duplicate Time; Copy Time makes its own step (measured in Live 12)
- Insert Return Track with returns A and B creates "C Return" after B and before Main; Undo removes it
  and Edit then reads Nothing to Undo (measured in Live 12)
- Undoing a loop recording removes only the last pass and Redo brings it back (measured in Live 12)
- Record Quantization is its own step: the first Undo returns the notes to the times played, the next
  removes the take (measured in Live 12)
- Undoing an automation write pass removes the whole recorded envelope but leaves the control where the
  pass ended; putting the control back is a separate step (measured in Live 12)
- With Automation Arm on and Arrangement Record running, one mouse touch on a knob in a loop pass
  produced four history entries (Record, Record, an empty Record, and the parameter change); two touches
  over two cycles produced seven (measured in Live 12)
- Deleting a plug-in parameter in Configure mode removes its control and envelope; Undo restores the
  whole parameter list and the envelope events exactly (measured in Live 12)
- A custom Macro name on a plug-in parameter survives reload, Unmap and Undo; Undo of Unmap restores the
  whole original mapping (measured in Live 12)
- A split on linked tracks is one step affecting all linked lanes, take lanes included; the audio after
  Undo and Redo is identical (measured in Live 12)
- Comping from a lane that is empty on the linked partner: one Undo restores the main lanes of both
  tracks (measured in Live 12)
- On a frozen track, moving a clip is allowed (Drop Clip(s)); splitting or edge-resizing a frozen clip
  does nothing and adds no step (measured in Live 12)
- Undoing the deletion of a device during an Arrangement recording is allowed; a track recording that
  device's output had its take cut short at that moment (measured in Live 12)
- Bounce to New Track has the undo label "Bounce to New Track" (measured in Live 12)

## Export and render

- The Export Audio/Video dialog has Rendered Track, Render Start, Render Length, Include Return and Main
  Effects, Render as Loop, Convert to Mono, Normalize, Create Analysis File, Sample Rate, PCM file type
  and bit depth, Dither Options, Encode MP3 and Create Video (measured in Live 12)
- Defaults: Rendered Track Main, start 1.1.1, length from the time selection, the four checkboxes off,
  48000 Hz, PCM on as WAV 32 bit, MP3 off, video off (measured in Live 12)
- The Rendered Track list reads Main, All Individual Tracks, Selected Tracks Only, then every track and
  return by name; Include Return and Main Effects is greyed when Main is rendered (measured in Live 12)
- Sample rates offered are 22050, 32000, 44100, 48000, 88200, 96000, 176400 and 192000 (measured in Live
  12)
- File types are WAV, AIFF and FLAC; WAV depths 16, 24 and 32; FLAC lists 32 but refuses it at Export
  with "The FLAC file format does not support 32-bit audio." (measured in Live 12)
- A FLAC 24-bit export decodes to exactly the same samples as the WAV 24-bit export (measured in Live 12)
- MP3 is a single switch, "Encode MP3 (CBR 320)": MPEG-1 Layer III at 320 kbit/s, joint stereo, no other
  controls; PCM and MP3 can be made at once, and with neither on the Export button is disabled (measured
  in Live 12; Live 12 manual, chapter 5)
- Dither choices are No Dither, Rectangular, Triangular, POW-r 1, 2 and 3; they are available at 16 and
  24 bit and greyed at 32; Triangular is the default (measured in Live 12; Live 12 manual, chapter 5)
- Every dither option except No Dither writes noise into digital silence; at 16 bit Rectangular and
  Triangular add plus or minus one LSB and POW-r 3 adds the loudest noise, placed mostly above 20 kHz;
  the noise is independent on the two channels (measured in Live 12)
- At 16 bit, No Dither is exact nearest rounding (measured in Live 12)
- With no default clip edge fades, an unwarped clip at 0 dB, pan centre, exports bit-identical to its
  source (measured in Live 12)
- A mono clip on a stereo track exports as identical left and right, each bit-identical to the source:
  unity gain, not -3 dB (measured in Live 12)
- Summing is exact: a track, a very small track and an inverted copy cancel exactly in any track order
  and through nested groups (measured in Live 12)
- Export audio is identical at output buffer sizes 256 and 1024 (measured in Live 12)
- The export sample rate decides the render, not the engine rate; if it is at or above the project rate
  the render runs once at that rate, if lower Live renders at the project rate and then downsamples
  (measured in Live 12; Live 12 manual, chapter 5)
- A 2-bar export at 120 BPM, stereo, 48 kHz holds exactly 192000 frames; a 4 s export converted to 44100
  holds exactly 176400 frames; a 96 kHz to 44100 Hz export is the exact length, with frame 0 not exactly
  zero because of the resampler filter (measured in Live 12)
- With Create Fades on Clip Edges on, an export runs 192 samples beyond the source end (measured in Live
  12)
- Convert to Mono writes (L + R) / 2 in 32-bit float, except that the very last frame holds the left
  channel alone (measured in Live 12)
- Normalize sets the sample peak of the file to 0 dBFS on both channels; it is not a true-peak ceiling
  and the inter-sample peak can be about 3 dB higher (measured in Live 12)
- Convert to Mono, Normalize and Create Analysis File are independent options (Live 12 manual, chapter 5)
- Render as Loop makes two passes: the first writes nothing but lets delays and reverbs build up, the
  second writes audio including that tail (measured in Live 12; Live 12 manual, chapter 5)
- All Individual Tracks with Include Return and Main Effects on writes one file per track (groups and
  children both), each with Main and return processing, and no return or Main file; empty MIDI tracks get
  no file (measured in Live 12)
- With Include off, the batch also writes the return files and a Main file; the Main file is
  bit-identical to a separate Main export. Stem files are named "<base> <n>-<track name>.wav" and are all
  of equal length (measured in Live 12)
- With Include on and linear Main effects, the stems sum to Main to below -150 dBFS; with Include off, or
  with a nonlinear device on Main, they do not sum to Main (measured in Live 12)
- An exported group file is the exact sum of its children's files; Selected Tracks Only with a group and
  one child writes both files and Live gives no warning about counting the child twice (measured in Live
  12)
- A sidechain ducking effect stays active in a stem render (measured in Live 12)
- Individual-track export renders the post-fader signal and includes return and instrument tracks, all
  sharing one start and length (Live 12 manual, chapter 5)
- Exporting to an existing name asks "Confirm Save As" (default No); after Yes the old file is deleted
  about 3 s into the render, so cancelling afterwards leaves the folder without it. A batch export
  overwrote a colliding stem without asking (measured in Live 12)
- During an export a growing temporary file appears in the target folder until the final name is
  published; cancelling leaves no partial file (measured in Live 12)
- If the Set routes through an External Audio Effect or External Instrument, the affected tracks render
  in real time after a ten-second wait (adjustable, skippable); Cancel deletes the partly rendered file
  (Live 12 manual, chapter 5)
- Live writes a small padding chunk into its WAV files, so renders with identical audio can have
  different whole-file hashes (measured in Live 12)
- A soloed track renders alone; soloing a group renders twice the source level; a soloed return is
  audible; a receiver soloed alone on a Post Mixer route renders silent (measured in Live 12)
- Consolidate on audio creates one new sample per track from the warping engine output, before devices
  and mixer, so it includes clip gain, warping, pitch and clip envelopes; files go to
  Samples/Processed/Consolidate (Live 12 manual, chapters 6 and 38)
- Consolidated audio is 24-bit WAV at 48 kHz stereo, normalised to just under 0 dBFS with the clip Gain
  field compensating; consolidating a Complex-warped or unwarped clip gives Warp on, Beats mode (measured
  in Live 12)
- Bounce Track in Place bakes only the device chain into a new 32-bit float file, empties the chain and
  leaves fader, pan, sends and Track Delay on the track; a Main export before and after is bit-identical
  (measured in Live 12)
- Bounce Track in Place on a MIDI track with an instrument makes it an audio track and removes the
  instrument (measured in Live 12)
- Bounce to New Track needs a clip selection; it copies volume, pan, sends and delay to the new track and
  deactivates (does not mute) the source clip (measured in Live 12)
- Bounce Group in Place replaces the group with one audio track plus a "(Bounce tail)" clip, includes
  sends and return reverb, and leaves out Main's own chain (measured in Live 12)
- Paste Bounced Audio renders at the moment of pasting with the device state of that moment, writes a new
  file per paste, and turns an empty MIDI track into audio (measured in Live 12; Live 12 manual, chapter
  20)
- Freeze is unavailable for a group; the freeze file is 32-bit float, includes the effect tail (shown
  hatched after the clip), and a Main export of a frozen track matches the unfrozen one except for tail
  content below about -100 dBFS (measured in Live 12)
- Re-freezing after a device change writes a whole new file and leaves the old freeze file on disk
  (measured in Live 12)
- Copying a frozen clip elsewhere gives an ordinary editable clip named "<name> (Freeze)" playing the
  freeze file without the tail (measured in Live 12)
- A track whose compressor is keyed from another track at Pre FX cannot be frozen with the source; with
  Post FX both freeze correctly (measured in Live 12)
- Live 12.4 has no Flatten; Bounce Track in Place on a frozen track copies the freeze file into a
  "(Bounce)" clip plus a tail clip and removes the devices (measured in Live 12)

## Fades and clip envelopes

- With Create Fades on Clip Edges on, clip edges and splits get a default fade of 192 samples (4 ms at 48
  kHz) and adjacent audio clips get a 4 ms crossfade (measured in Live 12; Live 12 manual, chapter 6)
- The default fade-in is zero at its first frame and reaches full gain at frame 192; the end fade is
  end-exclusive; the shape is slow-fast-slow, not linear (measured in Live 12)
- With the option off, a dropped clip plays bit-identical to its source from its first frame; turning it
  off later does not change clips already placed (measured in Live 12)
- Clips dropped with the option on carry the default fades; the clip's Fade button does not remove them
  (measured in Live 12)
- Deleting a selected fade handle returns it to the 4 ms default when the option is on and to no fade
  when it is off (measured in Live 12; Live 12 manual, chapter 6)
- A fade made by hand starts S-shaped, close to smoothstep; dragging the slope handle bends the curve
  (measured in Live 12)
- A crossfade made with Create Fade across a join has two gains that sum to unity (complementary
  S-curves, not equal power) (measured in Live 12)
- A fade-in and a fade-out never cross; the longest fade on an unlooped clip is the whole clip; on a
  looped clip a fade cannot cross a loop boundary (measured in Live 12)
- A comp seam is a 192-sample crossfade lying entirely before the seam, reading the incoming clip's
  handle; splitting a clip of one source is an audio identity (measured in Live 12)
- If the incoming piece has no handle, the outgoing clip fades out and the incoming clip starts at full
  gain; Live neither refuses nor shortens the seam (measured in Live 12)
- Fade handles are small squares at the clip corners, shown on hover (Live 12 manual, chapter 6)
- Session clips have a Clip Fade switch giving a short signal-dependent fade of 0 to 4 ms at start and
  end; it is on for new clips only when Create Fades on Clip Edges is on (Live 12 manual, chapter 8)
- The Clip View Fade switch and the Arrangement default edge fades are separate states; switching Fade
  off does not remove the stored edge fades (measured in Live 12)
- In the Arrangement, a range including a clip's edge plus Create Fade makes that fade; a range across
  two adjacent clips makes a crossfade (Live 12 manual, chapter 6)
- A clip Volume envelope at 50 % scales the fader position, not the gain: about -17.0 dB against the
  source with the track at 0 dB (measured in Live 12)
- A device-parameter clip envelope is bipolar, -50 % to +50 % around the middle line, and adds in
  knob-travel percent: +50 % on a knob at 30 % sounds like the knob at 80 % (measured in Live 12)
- The Transposition envelope runs -48 to +48 semitones, adds to the clip's Transpose, and the total is
  clamped to plus or minus 48 (measured in Live 12; Live 12 manual, chapter 26)
- An unlinked clip envelope has its own Start/End and loop; linked envelopes follow the clip's warp
  markers (measured in Live 12; Live 12 manual, chapter 26)
- Send modulation can lower a send to minus infinity but cannot open it past the knob; pan modulation is
  strongest with the knob centred (Live 12 manual, chapter 26)
- In the Session View a clip has automation and modulation envelopes, switched by a toggle; in the
  Arrangement a clip has modulation envelopes only (Live 12 manual, chapter 26)
- A Drum Rack choke ends the choked pad over 48 samples at 48 kHz, gain falling from 48/49 to 1/49,
  independent of the pad's own Fade Out (measured in Live 12)

## Automation

- Track Volume automation is stored as linear gain; its lane runs from -70 dB to +6 dB and straight
  segments change in equal decibel steps (measured in Live 12)
- Alt-dragging a segment bends it; the bend follows a cubic Bezier between time and decibel position; a
  freehand stroke with snap off is one curved segment (measured in Live 12)
- Dragging a breakpoint past its neighbour deletes that neighbour; Shift locks the drag to the dominant
  axis and makes value changes fine (measured in Live 12)
- Stretching a time-selection box scales the selected events; with Shift the later events are pushed
  instead (measured in Live 12)
- Simplify Envelope appears only when a time selection exists and has no tolerance setting (measured in
  Live 12)
- Insert Shape offers ten shapes: sine, triangle, ramp down, ramp up, square, fade-in, fade-out, S-curve
  up, S-curve down, ADSR; automation outside the selection is kept, with guard events at the selection
  edges (measured in Live 12)
- Recording a mouse move writes a point at the old value and the first new value at the same time, then a
  point about every audio buffer, and nothing after release: touch behaviour with no return ramp
  (measured in Live 12)
- In loop recording, a second-pass touch replaces the first pass's points over its span; after a touch,
  later passes write the held value from the loop start; on an early stop the overwrite runs only to the
  stop position (measured in Live 12)
- With Punch In/Out on, recorded points are clamped to the punch range (measured in Live 12)
- Clicking a Device On switch while recording writes one step and the value stays (latch) (measured in
  Live 12)
- Stopping the transport mid-move ends the pass at the stop with a step back to the earlier envelope
  (measured in Live 12)
- A manual change to an automated control suspends its automation without deleting it; Re-Enable
  Automation restores it all, the control's context menu restores one parameter, and relaunching a
  Session clip restores its automation (Live 12 manual, chapter 25)
- An override does not survive save and reopen: the Set stores the overridden value only as the control's
  manual value, and on reopening the automation is in control again (measured in Live 12)
- Automation Arm belongs to the application, not the Set: it keeps its state across loading Sets and
  survives restarts (measured in Live 12)
- An automated knob shows a small dot at its top-left, red; when overridden the dot turns grey, the lane
  envelope is drawn grey and the Control Bar's Re-Enable Automation button lights (measured in Live 12)
- Lock Envelopes is in the Options menu, off by default, shown as a lock button at the top right of the
  Arrangement, and is not saved in the Set (measured in Live 12)
- With Lock Envelopes off, moving a clip carries the automation under it and replaces what was at the
  destination; the vacated stretch becomes a straight ramp between its end values; with a time selection
  active it takes the whole selected range. With Lock on the envelope stays (measured in Live 12)
- Delete over a range never closes up: with Lock off it removes the breakpoints in the range and the line
  bridges its neighbours; with Lock on the envelope is unchanged (measured in Live 12)
- Delete Time, Cut Time and Insert Silence move automation the same way with Lock on or off; Insert
  Silence fills the gap with the value at the insert point (measured in Live 12)
- Duplicate Time with Lock on shifts later events but does not copy the envelope section; with Lock off
  the section is duplicated (measured in Live 12)
- Delete Fragmentary Bar Time writes a point at the cut with the value at the far end; Complete
  Fragmentary Bar inserts a flat segment (measured in Live 12)
- The lane's device chooser lists None, the track's devices in chain order, then Mixer, plus Show
  Automated Parameters Only; automated entries carry a red dot (measured in Live 12)
- Mixer parameters for a track are Speaker On, Track Panning, Track Volume, X-Fade Assign, then the
  sends; Main lists Song Tempo, Global Groove Amount and Crossfade (measured in Live 12)
- The faders and pan offer Show Automation and Show Automation In New Lane; the Preview/Cue Volume knob
  offers no automation items (measured in Live 12)
- Deleting a configured parameter warns that its automation, clip envelopes and mappings go too; after OK
  the lane falls back to Device On (measured in Live 12)
- Mapping a parameter to a Macro keeps its old envelope stored while the Macro value plays; Re-Enable
  Automation brings the envelope back (measured in Live 12)
- Alt-click on a track's fold or lanes triangle acts on that track only; Alt+U unfolds all tracks and U
  folds the selected one (Live 12 manual, chapter 41)
- Automation in Session clips becomes track automation when clips are copied or recorded into the
  Arrangement (Live 12 manual, chapter 25)
- Recording automation in a Session clip with the mouse stops when the button is released; with a MIDI
  controller it continues until the end of the clip's loop (Live 12 manual, chapter 25)
- Hiding an automation lane does not switch its automation off; switches and radio buttons use a discrete
  value axis (Live 12 manual, chapter 25)
- Switching a device between its A and B states disables that device's parameter automation until
  re-enabled (Live 12 manual, chapter 23)
- Volume automation is updated for every audio sample; panning is constant power, 0 dB at the centre and
  +3 dB at a hard side (Live 12 manual, chapter 38)

## Warp and stretch

- Settings > Record, Warp & Launch has Loop/Warp Short Samples (Unwarped One Shot, Warped One Shot,
  Warped Loop, Auto; default Auto), Auto-Warp Long Samples (default On) and Default Warp Mode (default
  Beats) (measured in Live 12)
- With Auto, a 1 s tone arrives unwarped with Loop off; tones of 5 to 45 s arrive warped with Loop on, as
  a power-of-two number of bars; the short/long boundary depends on the Set tempo as well as the file
  length (measured in Live 12)
- Every measured drop used Beats mode with only the start warp-marker pair; a looped clip adds one marker
  at the end of the file (measured in Live 12)
- Switching Warp on for an unwarped clip does not estimate a tempo: the file is laid at the Set tempo in
  Beats mode with Loop off (measured in Live 12)
- A tempo stored in a WAV file's ACID chunk is ignored; the tempo comes from fitting the length to bars
  of 4/4 (measured in Live 12)
- Imported samples are assumed to be well-cut loops of 1, 2, 4, 8 or 16 bars; the x2 and /2 buttons
  correct a doubled or halved estimate (Live 12 manual, chapter 9)
- Dropping the first clip into an empty Set changes the Set tempo to the clip's detected tempo and
  auto-warps and loops it (observed in Live 12)
- Newly recorded clips are warped; unwarped clips cannot loop and have Loop and Fade disabled in the Clip
  View (measured in Live 12; observed in Live 12)
- Save Default Clip stores the clip's settings with the sample; dropping the file again restores them,
  overriding the short-sample option, and they are not applied to existing clips (measured in Live 12;
  Live 12 manual, chapter 8)
- Double-clicking the warp-marker strip inserts a marker; dragging a real marker moves its beat with the
  sample time fixed; dragging a grey pseudo-marker makes a real marker; Shift+drag moves a real marker's
  sample time with the beat fixed (measured in Live 12)
- Shift+drag on a pseudo-marker moves the transient itself (Move Transient(s)) and creates no marker
  (measured in Live 12)
- Inserting a marker changes no tempo; dragging the last user marker retimes only the segment before it;
  the last stored marker is always the last user marker plus 1/32 beat at the tempo after it (measured in
  Live 12)
- Each warp segment is limited to 5 BPM at the slowest and 999 BPM at the fastest (measured in Live 12)
- Ctrl+I in the warp editor: nothing with no selection; one marker at an insert point; over a range with
  transients one marker per transient inside; over a range without transients markers at both edges
  (measured in Live 12)
- "Set 1.1.1 Here" shifts every marker's beat and the loop markers without moving the clip; "Warp Sample
  as 2-Bar Loop" replaces all markers with the start marker and one two bars on (measured in Live 12)
- "Warp From Here" re-warps the rest of the sample; the Straight variant sets one straight tempo; "Warp
  120.00 BPM From Here" sets exactly 120 (measured in Live 12)
- Trimming a warped clip's left edge to or near a warp marker adds, removes and moves no marker (measured
  in Live 12)
- Stored warp-mode defaults: Tones Granularity 30; Texture Granularity 65 and Fluctuation 25; Complex Pro
  Formants 100 and Envelope 128; Beats Transient Envelope 100, Preserve Transients, loop mode
  Back-and-Forth (measured in Live 12)
- Beats Preserve offers 1 Bar, 1/2, 1/4, 1/8, 1/16, 1/32 and Transients; transient loop modes are Off,
  Loop Forward and Loop Back-and-Forth (measured in Live 12)
- Rendering a warped clip in any warp mode gives a file exactly as long as the same span at the Set tempo
  (measured in Live 12)
- Complex and Complex Pro renders are float files and can peak above 0 dBFS even when the source does not
  (measured in Live 12)
- In Re-Pitch mode, Transpose has no effect at the original tempo; pitch follows tempo only (measured in
  Live 12)
- In Beats mode a transposition envelope has no effect on a pure sine; in Complex mode it does (measured
  in Live 12)
- Unwarped audio clips do not change with the tempo (measured in Live 12)
- Ctrl+Shift drag slips the content of warped audio and MIDI clips inside fixed clip edges (undo "Slide
  Clip Content"); unwarped audio does not slip; adding Alt turns snapping off; a slip may go past the
  start of the source, which then plays silence (measured in Live 12)
- Relinking a missing file changes only the path; markers, gain, warp mode and clip bounds are kept
  (measured in Live 12)
- The Set's upper tempo limit is stored a hair under 999 BPM and shown as 999 (measured in Live 12)

## Audio files

- The Browser lists .wav, .mp3, .mp4 and Ogg FLAC .ogg files; ADTS .aac, ALAC .m4a, AAC .m4a, .opus and
  .wma were not listed in one test; an Ogg FLAC file is listed but refused on drop with no message
  (measured in Live 12)
- A dropped long MP3 is decoded first (Status Bar "Buffering samples", progress overlay, grey clip
  header); playback before decoding finishes passes silently, and launching the slot only stops the track
  (measured in Live 12)
- AAC in an MP4 loses 2112 samples from its start, so an impulse arrives 1088 frames early, with or
  without an edit list (measured in Live 12)
- An H.264 MP4 is accepted as an audio clip and opens the Video Window (measured in Live 12)
- A missing file shows "Media files are missing" in the Status Bar and the clip reads "Sample Offline"
  but keeps its settings; the Missing Media Files panel offers Automatic Search with Name, Location and
  Candidates columns (measured in Live 12)
- Automatic Search replaces a file on its own only with an identical-content candidate; a same-name file
  with different content is only offered; a file dragged on by hand is accepted even when different, and
  the clip keeps mode, gain and markers (measured in Live 12)
- A missing sample plays as silence and is marked Offline; manual repair does not check the replacement
  is the original (Live 12 manual, chapter 5)
- Replacing a file in the File Manager changes every clip that uses it; warp markers survive only if the
  replacement is at least as long (Live 12 manual, chapter 5)
- While an external sample editor session is engaged, Live holds the sample offline; markers survive only
  if the length stays the same (Live 12 manual, chapter 5)
- An imported MIDI file is absorbed into the Set and loses its link to the original file (Live 12 manual,
  chapter 5)
- Compressed samples play through decoded temporary audio kept in a size-limited cache; cleanup removes
  files the current Set does not use (Live 12 manual, chapter 5)
- A recorded take is saved under Samples/Recorded as "<track number>-Audio 0001 [date time].wav"; a
  recorded WAV stays locked while its track is armed and the Set is open (measured in Live 12)
- While recording, the file on disk is not yet a standard WAV and an interrupted recording can hold audio
  only for its first part (measured in Live 12)
- A mono input on a stereo track records a mono file at the Record tab's bit depth; a loop recording
  writes one file holding all passes (measured in Live 12)
- Stem Separation takes mono or stereo audio, stops playback when it starts, writes 44.1 kHz files at the
  source bit depth, and can merge two or three of the four stems, not one or all four (Live 12 manual,
  chapter 22)

## Recording and takes

- Audio loop recording in the Arrangement creates one take lane per pass, each named "Lane", with clips
  "Audio", "Audio 2" and so on; the main lane is a comp of the latest material (measured in Live 12)
- Three and a half loop passes gave one audio file and four take lanes (measured in Live 12)
- Insert Take Lane (Shift+Alt+T) adds an empty lane at the top; auditioning a lane greys out the main
  lane (measured in Live 12)
- Ctrl+Up or Ctrl+Down with a time selection on the main lane copies that range from the next lane up or
  down ("Copy Selection to Main Lane"), wrapping and skipping empty lanes; take lanes highlight the
  regions the comp uses (measured in Live 12)
- Selecting a take clip and pressing Enter copies it to the main lane and the track takes the comped
  clip's name (measured in Live 12)
- MIDI Arrangement Overdub on merges new notes into the existing clip, cumulatively across loop passes
  with one lane and one Undo per pass; with Overdub off the new notes replace the old and the originals
  are not kept (measured in Live 12)
- A recorded MIDI clip starts exactly where recording started and ends exactly at the stop point; a note
  held when recording starts is kept from the start, a note released before the start is dropped
  (measured in Live 12)
- Loop-recording MIDI, a key held across the loop end keeps its whole played length and its release
  velocity in the recorded clip, and a key still down at Stop closes at Stop; only the first pass's take
  is cut at the loop end (measured in Live 12)
- Capture MIDI with the transport stopped detects a tempo from the notes (possibly doubled or halved; a
  single note gives 120), places the clip at the insert marker with Loop off, and puts it on the track
  that was played (measured in Live 12)
- Record Quantization offers No Quantization, quarter, eighth, eighth triplets, eighth and triplets,
  sixteenth, sixteenth triplets, sixteenth and triplets, and thirty-second (Live 12 manual, chapter 19)
- Link Tracks (track title menu) is greyed with one track selected, is unavailable in Session View, and a
  track can belong to only one link (measured in Live 12; Live 12 manual, chapter 6)
- On linked tracks, moves, resizes, selections, Time commands, splits, consolidates, fades starting at
  the same position, arming, take-lane insert and delete, and Audition Mode apply to all linked tracks at
  once; take lanes are paired by position (Live 12 manual, chapter 6; measured in Live 12)
- A split from a time selection on a main lane cuts both main lanes and every take lane of both tracks as
  one step; a split with the insert point in one take lane cuts only the lane at that position on both
  tracks (measured in Live 12)
- Comping into a linked track from a lane that is empty on the partner removes the partner's main-lane
  audio over that range, leaving exact silence with no warning; the partner's take clips and sources are
  kept This is a Live fault that ADI must not copy (measured in Live 12)
- Monitoring Auto passes an armed track's input except while clips play; In always passes input and mutes
  the track's clips; Off never passes it; new audio tracks start Off and MIDI tracks Auto (Live 12
  manual, chapter 17)
- Keep Monitoring Latency in Recorded Audio is on by default for In and Auto and shifts the recording to
  match what was heard; it is a per-track button, not a Settings option (Live 12 manual, chapter 17;
  measured in Live 12)
- Recordings from the Resampling input land with zero offset at any tested buffer size; a track taking
  Resampling never sounds on its own output meter (measured in Live 12)
- Arrangement Record starts playback according to Start Playback with Record, Shift does the opposite;
  punch-in and punch-out are the Arrangement loop's start and end (Live 12 manual, chapter 19)
- Session Record records new clips into the selected scene on all armed tracks; pressing it again turns
  recording into loop playback; over a looping MIDI clip it overdubs (Live 12 manual, chapter 19)
- Step recording: with the track armed and Preview on, held notes are added each time the right arrow
  moves the insert marker by the grid step; the left arrow deletes the ones just entered (Live 12 manual,
  chapter 19)
- Post FX recording from another MIDI track captures the notes after that track's MIDI effects; Pre FX
  captures the source notes (measured in Live 12)
- The recording of an unsaved Set is not recovered after a crash (measured in Live 12)
- A track with an instrument was auto-armed on selection; a MIDI track without one was not (measured in
  Live 12)

## Editing and arrangement

- Dropping or moving clip B over clip A splits A when B lands in its middle, trims A when B covers its
  start or end, and removes A when covered; this is the same for warped audio, unwarped audio and MIDI,
  and one Undo restores both (measured in Live 12)
- The surviving pieces of A keep A's name and their place in the source (measured in Live 12)
- Split (Ctrl+E) at the insert marker makes two pieces with the same name, colour and loop settings; with
  no clip at the marker nothing happens; over a time selection it makes two cuts and three pieces in one
  step (measured in Live 12)
- After splitting a looped audio clip, the right piece keeps the whole loop and starts reading from the
  cut (measured in Live 12)
- Trimming the left edge of a looped audio clip moves the clip Start but not the loop and leaves warp
  markers alone (measured in Live 12)
- Snapping: clip edges are never snap targets; with Snap to Grid on, locators join the grid points and
  the nearest wins; with Snap off nothing snaps; pressing Alt after a drag has started disables snapping
  (measured in Live 12)
- Grid: the default adaptive width is Narrow; Ctrl+1 narrows, Ctrl+2 widens, Ctrl+3 toggles triplets,
  Ctrl+4 toggles Snap, Ctrl+5 switches Fixed and Adaptive; with Snap on, a click lands on the nearest
  grid line (measured in Live 12)
- Range commands on a time selection over selected tracks: Cut and Delete trim clips to the part outside,
  Paste puts the copy at the insert point, Duplicate puts the copy directly after; unselected tracks,
  automation, signatures and locators are unchanged (measured in Live 12)
- Insert Silence, Cut Time, Delete Time, Duplicate Time and Paste Time act on all tracks, selected or
  not, and also move automation, time signatures and locators (measured in Live 12; Live 12 manual,
  chapter 6)
- Delete Time over a range collapses a loop brace inside it to the range start with a length of one beat,
  moves a locator at the range end to the range start, and deletes a signature change at the range start
  (measured in Live 12)
- A time-signature marker can be placed anywhere the grid allows, leaving a fragmentary bar shown
  crosshatched; its menu offers Edit Time Signature, Delete, Delete All Time Signature Changes, Delete
  Fragmentary Bar Time, Complete Fragmentary Bar, Loop to Next Time Signature Change and Select to Next
  Time Signature Change (measured in Live 12; Live 12 manual, chapter 6)
- Delete Fragmentary Bar Time removes the partial bar and moves later items back; Complete Fragmentary
  Bar inserts the missing beats and moves later items forward (measured in Live 12)
- Create > Insert Time Signature Change works at an off-grid insert marker with Snap off and is one step
  (measured in Live 12)
- Ctrl+A in the Arrangement selects across all tracks including returns and Main, from the earliest to
  the latest clip or breakpoint, rounded outward to the visible grid; with no content it makes no time
  selection; in a text field it selects the text only (measured in Live 12)
- With a Ctrl+A selection the Edit menu enables Cut, Copy, Duplicate, Delete and the four Time commands;
  Select Loop is Ctrl+Shift+L and Loop Selection is Ctrl+L (measured in Live 12)
- Dropping a file or moving a clip onto an empty track converts it between audio and MIDI; a non-empty
  track of the other type refuses; one Undo reverts the conversion and the track name (measured in Live
  12)
- Dropping audio onto a MIDI track with an instrument opens a Convert Audio To MIDI dialog (Harmony,
  Melody, Drums, Cancel); Cancel creates nothing and adds no step (measured in Live 12)
- Folded groups refuse every drop; a return track refuses files and Ctrl-copies, but a plain move of a
  clip onto a return lane creates a new audio track holding it (measured in Live 12)
- Default track names are "<number> Audio", "<number> MIDI" and "<number> Group", renumbered on insert; a
  # at the start of a name is replaced by the track number (measured in Live 12; Live 12 manual, chapter
  18)
- Ctrl+T inserts a new audio track after the selected track; Ctrl+G on two tracks makes a Group track and
  routes the children to it (measured in Live 12)
- With no clip selected, Left and Right move the insert marker one grid step and Up and Down move between
  tracks; with Move Clips With Arrow Keys on (default), Left and Right nudge a selected clip one grid
  step (Nudge Clip(s)) (measured in Live 12)
- Consolidating two clips with a gap gives one clip over the whole selection, with the gap digital
  silence and edge fades baked in; consolidating MIDI cuts notes at clip boundaries and does not merge
  them (measured in Live 12)
- Alt+= and Alt+- change track height by 17 pixels per press at 100 percent (measured in Live 12)
- The lane right-click menu includes Zoom Back from Time Selection, Insert Empty MIDI Clip, Activate
  Loop, Freeze Track, Bounce Track in Place, Bounce to New Track, Paste Bounced Audio and grid items;
  Insert Empty MIDI Clip over an existing clip inserts nothing (Live 12 manual, chapter 6; measured in
  Live 12)
- Edit Info Text is offered on tracks, clips, devices, scenes, returns, Main, racks and chains; the text
  survives grouping, duplication, copying to another Set and saving as a preset (measured in Live 12)
- Dropping a MIDI file asks whether to import tempo and time-signature data into the Arrangement
  (measured in Live 12)

## Transport, metronome and navigation

- A new Set has 120 BPM, 4/4, Global Quantization 1 Bar, 8 scenes, tracks 1 MIDI, 2 MIDI, 3 Audio, 4
  Audio, returns A Reverb and B Delay, and Main (measured in Live 12)
- The lower tempo limit is 20 BPM; dragging the Tempo field moves in whole BPM, about 0.3 to 0.37 BPM per
  pixel (measured in Live 12)
- Tap Tempo changes the tempo from the second tap, averaging later taps; a pause of about 1.0 to 1.25 s
  ends a run; one run is one undo step (measured in Live 12)
- The Metronome menu offers Count-In (None, 1, 2, 4 Bars), Sound (Classic, Click, Wood), Rhythm (Auto, 1
  Bar, 1/2, 1/2T, 1/4, 1/4T, 1/8, 1/8T, 1/16, 1/16T) and Enable Only While Recording; it has no output
  routing (measured in Live 12)
- A 1-bar count-in at 120 BPM shows -1.1.1 to -1.4.4 for about 2.03 s, the metronome sounds during it,
  and the position then returns to the insert position (measured in Live 12)
- Global Quantization offers None, 8 Bars, 4, 2, 1 Bar, 1/2, 1/2T, 1/4, 1/4T, 1/8, 1/8T, 1/16, 1/16T and
  1/32 (Ctrl+0 for None, Ctrl+9 to Ctrl+6 for 1 Bar to 1/16) (measured in Live 12)
- Launch quantization counts note values from the song start, not from each bar, so in 7/8 a 1/4 grid
  falls off the bar starts (measured in Live 12)
- A Scrub Area click with the transport stopped starts playback at the clicked point, not quantized;
  during playback the jump is quantized (measured in Live 12)
- Clicking a locator's triangle while playing jumps at the next global-quantization point; clicking the
  locator's name does not jump (measured in Live 12)
- Phase Nudge Up and Down change the playback rate continuously while held (about +24 % and -25 %),
  starting at the press, while the tempo field keeps the song tempo (measured in Live 12)
- The transport runs at real time and keeps running past the end of the material (measured in Live 12)
- Follow is a Control Bar switch (Shift+Alt+F) and pauses when the user scrolls manually; Ctrl+Shift+F
  does not toggle it (measured in Live 12)
- Follow pauses when the user edits, scrolls horizontally or clicks the beat-time ruler, and resumes when
  playback stops or restarts or the user clicks in the Arrangement; Z zooms to the time selection and X
  goes back one zoom state (Live 12 manual, chapter 6)
- Settings > Display & Input offers Follow Behavior Scroll or Page; Playback options include Start
  Transport With Record, With Tap Tempo and Link Start Stop Sync (measured in Live 12)
- Starting the transport restarts a Session clip still in the playing state at 1.1.1 (measured in Live
  12)
- Status Bar texts: a time selection reads "Time Selection Start / End / Length (Duration ...)" with
  milliseconds; an off-grid insert marker shows a plus sign after the position (measured in Live 12)
- With Use Tab Key to Move Focus on, Tab and Shift+Tab move control to control (Arrangement and Session
  orders are fixed and wrap when Wrap Tab Navigation is on); with it off, Tab toggles between Session and
  Arrangement (measured in Live 12; Live 12 manual, chapter 40)
- Alt+4 shows the Device View and Ctrl+Alt+4 toggles it; Alt+5 shows the Browser but does not hide it
  again (measured in Live 12)
- Holding a shortcut key about 500 ms switches its state only while held (Live 12 manual, chapter 41)
- A control accepts a typed number: digits start entry, Enter confirms, Esc cancels, Delete returns to
  default, Shift while dragging gives finer resolution (Live 12 manual, chapter 41)
- Interface zoom is 50 % to 500 %, Ctrl+= and Ctrl+- step 1 % and flash "Zoom NNN%" in the Status Bar
  (measured in Live 12)
- File > Quit with no unsaved changes closes Live without a prompt (measured in Live 12)
- Link keeps beat, tempo and phase across applications on a network; any peer can start and stop alone;
  Start Stop Sync shares start and stop only among peers that enabled it; the last tempo change wins and
  overrides tempo automation; the recording count-in cannot be used with Link (Live 12 manual, chapter
  36)
- Link Audio needs Link on and its own Audio switch; Sync to Incoming Audio delays playback by the set
  latency and should be enabled by one participant only (Live 12 manual, chapter 36)
- Under the MME/DirectX driver Link is unavailable and has no Control Bar button; under ASIO a Link
  button appears and shows the number of connected peers (measured in Live 12)
- Live sends and receives MIDI Clock but only receives MIDI Timecode, which gives position and no tempo
  (Live 12 manual, chapter 36)
- In MIDI Clock Song mode Live sends Song Position Pointer and Continue on each position change; in
  Pattern mode only Start, at the next bar (Live 12 manual, chapter 17)
- Tempo Follower and External Sync are mutually exclusive (Live 12 manual, chapter 36)

## MIDI and notes

- Note overlap: the newer (drawn or moved) note survives whole; an older note starting before it is cut
  at its start and its remainder after the new note is discarded; an older note starting inside the new
  note is deleted (measured in Live 12)
- Clips hold no MIDI channel; channels merge on import (measured in Live 12)
- Importing two overlapping same-key notes removes the overlap (C3 0-2 and 1-3 become 0-1 and 1-2)
  (measured in Live 12)
- Import MIDI File drops Poly Key Pressure; channel pitch bend and channel pressure become clip
  envelopes; velocities are kept and release velocity is set to 64 (measured in Live 12)
- A format-0 file imports as one clip cut at its last note; a format-1 file makes one clip per note track
  on existing MIDI tracks starting at the insert marker; the conductor track makes no clip (measured in
  Live 12)
- Answering Yes to the tempo question writes the file's tempo map and time signature as automation and
  markers (measured in Live 12)
- Export MIDI Clip writes a format 0 file at 96 ticks per quarter note with the track name and a 4/4
  signature, no tempo event and no tuning data (measured in Live 12)
- In Draw Mode a click on an existing note deletes it; a click on a free cell of a 1-bar fixed grid draws
  a note filling the cell at velocity 100 (measured in Live 12)
- Stretching notes past the selection start mirrors them (order reversed, lengths positive); they can
  land before the clip start (undo "Stretch Notes") (measured in Live 12)
- Crop Clip (Ctrl+Shift+J) cuts notes crossing the kept region's edges, keeping velocity and per-note
  expression; with Loop off a note crossing the End is kept whole; on a looped clip it re-bases the clip
  to Start 1.1.1 and the loop length (measured in Live 12)
- Splitting a MIDI clip through a crossing note keeps the note whole in both clips' data (measured in
  Live 12)
- Ctrl+U quantizes exactly onto the grid; Ctrl+Shift+U opens the Transform panel on the Quantize tool;
  Humanize shifts note starts by up to a quarter of the grid step at 100 % (default amount 10 %)
  (measured in Live 12)
- The Scale chooser holds 35 scales (Major, Minor, Dorian, Mixolydian, Lydian, Phrygian, Locrian, Whole
  Tone, the two diminished scales, blues and pentatonics, harmonic and melodic variants, several world
  scales and five Messiaen modes); roots run C to B with sharps and flats (measured in Live 12)
- Note names follow the key of the clip's scale; MIDI 60 is C3; Fit to Scale moves a note exactly halfway
  between two degrees down to the lower one (measured in Live 12)
- Tuning files (.scl, .ascl) load by double-click; a refused file raises an "Error reading tuning file"
  dialog and the previous tuning stays; tunings not 12 notes per octave remove the Scale section and grey
  Fit to Scale (measured in Live 12)
- A tuning is saved with the Set as a Set-wide setting; changing it normally keeps each note at the same
  position in the tuning; "Retune Set On Loading Tuning Systems" instead tries to keep original pitches
  and can modify notes, after a confirmation dialog (Live 12 manual, chapter 15)
- MIDI tracks holding a Drum Rack bypass any loaded tuning; tuning output to MPE-capable external
  plug-ins assumes a 48-semitone bend range (Live 12 manual, chapter 15)
- A tuning file's ASCL frequency bounds run from 4 to 21000 Hz, with at most one NOTE_RANGE directive
  (Live 12 published specification)
- Per-note (MPE) pressure drawn in the MPE tab is stored per note with offsets from the note start (undo
  "Draw Envelope"); clip envelopes offer Channel Pressure but no per-key pressure (measured in Live 12)
- In the Arrangement a seek into a held note sends note-off then note-on; a seek outside sends note-off;
  global loop wraps send nothing and the held note continues; Stop sends note-off and CC 123 (measured in
  Live 12)
- Options Chase MIDI Notes and MIDI Envelope Auto-Reset are both checked in a fresh Live 12 profile
  (measured in Live 12)
- Toggling or deleting a MIDI effect while a note is held ends the note at the pitch it started with,
  with no stuck or retriggered notes; later notes follow the new state (measured in Live 12)
- The Computer MIDI Keyboard is off by default (Options menu); A plays C3, S plays D3, Z and X shift the
  octave, C and V change velocity, M switches it off; focused text fields take letters as text (measured
  in Live 12)
- On a MIDI track without an instrument, a note lights an orange column of dots that rises and falls;
  non-note data lights only the bottom dot in yellow; a MIDI track with an instrument shows an audio
  meter (measured in Live 12)
- The Notes editor initially shows the Velocity lane, not the Chance lane; the note ruler shows octaves
  C-2 to C8 (Live 12 manual, chapter 10)
- Ctrl+Shift+F in the Note Editor opens and closes the search bar (measured in Live 12)
- Live takes MIDI input timestamps from the driver; incoming MIDI is still captured while the audio
  engine is overloaded (Live 12 manual, chapter 39)

## Clip View

- In an unwarped audio clip's Clip View the Start and End fields are shown as minutes and seconds, not
  bars and beats (measured in Live 12)
- An audio file dropped from the browser arrives with Warp on, Beats mode and Loop on (measured in Live
  12)
- The lower half of the Sample Editor waveform is a scrub area (a click starts playback); the upper half
  is the warp editor (measured in Live 12)
- The Save Default Clip button sits in the Clip Title Bar and saves all selected clips (Live 12 manual,
  chapter 8)
- Dropping a sample onto the Clip View of a selected clip replaces the sample and leaves every setting,
  including envelopes, unchanged (Live 12 manual, chapter 26)

## Session View

- Launch modes: Trigger reacts to the press; Gate also stops on release; Toggle alternates; Repeat
  retriggers at the clip's launch quantization while held (Live 12 manual, chapter 16)
- Legato takes over the previous clip's play position, even with launch quantization off (Live 12 manual,
  chapter 16)
- A follow-action group is a run of contiguous occupied slots; Linked timing follows the clip end and
  loop count, Unlinked uses elapsed time; follow actions bypass Global quantization but honour a clip's
  own explicit quantization (Live 12 manual, chapter 16)
- A scene's follow action takes precedence when it triggers; clip follow actions keep running while a
  scene action is only scheduled; a global switch enables or disables follow actions (Live 12 manual,
  chapter 16)
- The scene context menu lists Cut, Copy, Duplicate, Delete, Rename, Edit Info Text, Insert Scene
  (Ctrl+I), Capture and Insert Scene (Ctrl+Shift+I), Select All Slots in Scene, Cancel Scene Launch,
  Select Next Scene on Launch (ticked by default), Trigger Recording on Launch, Scene Tempo and Time
  Signature, and colours (measured in Live 12)
- Scene tempo and time-signature controls have an enabled state separate from their values; the first
  Enter selects a scene and only a second Enter launches it (Live 12 manual, chapter 7)
- Stopping a Session clip does not return the track to Arrangement playback; Back to Arrangement does
  (Live 12 manual, chapter 7)
- A slot with its stop button removed is left alone by a scene launch; Capture and Insert Scene copies
  the running clips into a new scene and launches it (Live 12 manual, chapter 7)
- Selecting a group track's slot selects its child clips; empty group slots carry stop controls (Live 12
  manual, chapter 7)
- The two buttons under the Main slot column are Enable Follow Actions Globally and Back to Arrangement
  (measured in Live 12)
- Ctrl+Alt+M hides the Session mixer; the Mixer flag is kept per view (new Sets show the Session mixer
  and hide the Arrangement mixer); a value typed into a Session send knob is not accepted (measured in
  Live 12)
- Manual MIDI and key mappings to the Session View attach to the slot, not to the clip in it (Live 12
  manual, chapter 33)

## Browser

- Double-clicking a device in the Browser loads it onto the selected track, not Main (measured in Live
  12)
- Text search requires every term to match; # followed by a tag name searches by tag; the x in the search
  bar clears text but leaves filters set (Live 12 manual, chapter 4)
- Browser history includes searches and navigation; Ctrl+[ goes back and Ctrl+] forward; filters are
  remembered per Library label and filtered results can be saved as a custom label (Live 12 manual,
  chapter 4)
- Factory tags cannot be removed but tags can be added; Live automatically tags user samples up to 60
  seconds long; Similarity Search works on samples up to 60 seconds and on instrument and drum presets
  (Live 12 manual, chapters 3 and 4)
- Quick Tags for several items marks tags not shared by all with an asterisk; no more than three
  collection colour squares are shown (Live 12 manual, chapter 4)
- Preview with Raw off starts at the next bar and loops; with Raw on, files play at original tempo,
  unlooped, and cannot be scrubbed (Live 12 manual, chapter 4)
- A user folder added to Places is indexed in place; if missing its name is greyed; Remove from Sidebar
  makes Live forget it without deleting content (Live 12 manual, chapter 4)
- Generated sine and noise files received automatic tags such as One Shot and Noise (measured in Live 12)

## Effects

- A new Set is not empty: Return A holds a Reverb and Return B a Delay (measured in Live 12)
- Devices are ordered MIDI effects, then instrument, then audio effects; pasting a device puts it before
  the selected one (Live 12 manual, chapter 23a)
- The device title bar carries Device Activator, Unfold Device Parameters and Show/Hide Plug-In Window on
  the left, and Configure, Hot-Swap Presets, Save Preset and Show Options on the right; double-clicking
  the title folds the device into a narrow strip (measured in Live 12)
- Built-in devices have A and B states that start equal; copying a device or saving a preset uses only
  the selected state; A/B does not apply to Racks, Max devices or plug-ins (Live 12 manual, chapter 23a)
- Hot-Swap replacement must keep the device type (Live 12 manual, chapter 23a)
- Loading a device from the Browser shows a Status Bar message naming the preset used (measured in Live
  12)
- Compressor defaults: Ratio 4:1, Attack 1 ms, Release 30 ms, Threshold 0 dB, Knee 6 dB, Lookahead 0 ms,
  Dry/Wet 100 %, SC Filter on at 80 Hz high-pass (measured in Live 12)
- Compressor Lookahead offers 0, 1 and 10 ms, reporting 48 and 480 samples at 48 kHz; the render is
  time-aligned; a switched-off Compressor still reports its lookahead latency while passing dry
  bit-identically (measured in Live 12)
- Compressor sidechain: Source starts at No Input; choosing a track preselects Post FX; taps are Pre FX,
  Post FX and Post Mixer; choosing a Source does not switch External on (measured in Live 12)
- Compressor attack reaches about 63 % of its change in about the Attack time; RMS mode is slower than
  Peak; the default 80 Hz sidechain filter makes a DC step barely compressed (measured in Live 12)
- Glue Compressor: Attack 0.01 to 30 ms (default 1), Release 0.1 s to 1.2 s and A (default 0.6), Ratio 2,
  4, 10 (default 4), Threshold -40 to 0 dB, Range 0 to 70, Makeup 0 to 20; Auto release recovers only
  about 40 % in 2 s; Soft Clip limits near -0.5 dBFS; Hi-Quality adds 32 samples of latency (measured in
  Live 12)
- Gate defaults: Threshold -12 dB, Return 3 dB, Attack 3.5 ms, Hold 10 ms, Release 15 ms, Floor -40 dB,
  Lookahead 1.5 ms (0, 1.5 or 10); Hold cannot be 0; the Gate's detector holds DC; Hold delays release by
  exactly the Hold time (measured in Live 12)
- Sidechain Listen with SC Filter on outputs the filtered sidechain with the device bypassed; with the
  filter off it is identical to dry (measured in Live 12)
- Shifter reports "Latency: 0 samples" yet at 0 semitones delays by half its Window (240, 1920 and 8400
  samples at 10, 80 and 350 ms, 48 kHz), and Live does not compensate it even with Delay Compensation on;
  this is a Live fault that ADI must not copy (measured in Live 12)
- Shifter at +7 semitones smears an impulse over the Window (measured in Live 12)
- Auto Filter types in order: Low-pass, High-pass, Band-pass, Notch, Morph, DJ, Comb, Resampling, Notch +
  LP, Vowel; defaults Freq 10 kHz, Res 0 %, 24 dB slope, SVF circuit; frequency is logarithmic from 20 Hz
  to 20 kHz; Morph at 0 % equals Low-pass; DJ at Control 0 % equals dry (measured in Live 12)
- In Live 12.4 Auto Pan is named Auto Pan-Tremolo (measured in Live 12)
- Of 40 audio effects, 30 report zero latency at default settings; non-zero examples at 48 kHz: Saturator
  3, Overdrive 5, Corpus 64, Limiter 64, Redux 64, Gate 72, Erosion 96, Vinyl Distortion 144, Spectral
  Time 1280, Spectral Resonator 1536 (measured in Live 12)
- The latency a device reports does not change when it is switched off; a bypassed device with inherent
  delay still delays, so compensation stays aligned (measured in Live 12; Live 12 manual, chapter 38)
- Hi-Quality latencies at 48 kHz: EQ Eight 16, Saturator 3 (on by default), Glue Compressor 32; each is 0
  when Hi-Quality is off; Limiter lookahead 1.5, 3 and 6 ms reports 64, 128 and 256, and True Peak adds 6
  (measured in Live 12)
- EQ Eight with flat bands and Utility at defaults pass audio exactly (measured in Live 12)
- Utility Gain runs from minus infinity to +35 dB (linear factor 0 to 56.23, default 1); Width 0 to 400
  %; Bass Mono 50 to 500 Hz (default 120); Mono greys out Width and Bass Mono; Mute stops the signal at
  once while a following Reverb rings out (measured in Live 12)
- Arpeggiator steps follow the global grid, not the note start; Hold keeps the chord after release until
  the next note-on, which replaces the set; deleting a held note sends note-offs; it has 18 Styles (Up,
  Down, UpDown, DownUp, Up & Down, Down & Up, Converge, Diverge, Con & Diverge, Pinky Up, Pinky UpDown,
  Thumb Up, Thumb UpDown, Play Order, Chord Trigger, Random, Random Other, Random Once) (measured in Live
  12)
- When the Chord effect puts two notes on one key at overlapping times, the second note-on retriggers and
  the first note-off ends it (measured in Live 12)
- Random MIDI with Chance 50 % gives different exports each time (measured in Live 12)
- In Amp, Gain drives the preamp and Volume the power amp (Live 12 manual, chapter 28a)
- Freezing a Max device packages its dependencies; saving an edited Max device updates all instances
  (Live 12 manual, chapter 31)

## Instruments

- Sampler's Sample Selector is read at note start; changing it while a note is held takes effect from the
  next note (measured in Live 12)
- "Distribute Ranges Equally" on two selected Sampler zones splits the range 0-63 and 64-127 (measured in
  Live 12)
- A sample dropped on a Drum Rack pad creates a Simpler in 1-Shot mode with Trigger, Fade In 0 ms, Fade
  Out 0.1 ms, Volume -12 dB and Vel 45 % (measured in Live 12)
- In Simpler's 1-Shot mode with Trigger, a sample keeps playing after the note ends until choked or
  finished; Fade Out acts before the end of the sample region (measured in Live 12)
- An empty Simpler is not playable until it holds a sample; short samples play once, long ones are set to
  loop and warp (Live 12 manual, chapter 35)

## Racks and modulation

- A Drum Rack's chains run in parallel, devices inside a chain run in series, and a Rack can hold up to
  six return chains fed by per-chain send sliders after the chain fader (Live 12 manual, chapter 24)
- A Drum Rack has sixteen choke groups, shows all 128 notes as pads moving in groups of 16, and dragging
  one pad onto another swaps note mappings while clips keep their notes (Live 12 manual, chapter 24)
- Racks have up to sixteen Macros, eight visible at first; Macro variations store Macro states only;
  randomization and recall have separate per-Macro exclusions (Live 12 manual, chapter 24)
- A chain select zone filters notes by default and not all MIDI controllers; leaving a zone without a
  fade can leave a tail, leaving through a fade takes the output to zero (Live 12 manual, chapter 24)
- A Macro mapped to a four-state parameter rounds to the nearest state with no hysteresis; the states
  switch at integer values 22, 64 and 106 (measured in Live 12)
- A Macro mapped to Gain interpolates in dB; a reversed Min/Max is accepted and stored; changing a mapped
  range makes the parameter jump to the value the Macro implies, while the act of mapping moves the Macro
  to the parameter's value with no jump (measured in Live 12)
- On Unmap the last driven value becomes the Manual value; on reload a mapped parameter takes the
  Macro-driven state (measured in Live 12)
- The arrow keys step a Macro by 1/127 per press (measured in Live 12)
- Deleting a Macro-mapped parameter through Configure removes the mapping and leaves the target's
  automation; Undo restores both exactly (measured in Live 12)
- Parallel rack chains with different device latencies are aligned to the sample and the Rack's latency
  is compensated in export; changing a lookahead while playing misaligns the branches briefly (a hard cut
  when shortening, a replay when lengthening) (measured in Live 12)

## Pd and modular

- No Live 12 facts are recorded for this subject.

## Mix View

- No Live 12 facts are recorded for this subject.

## Mixer and routing

- Track Delay is shown through View > Mixer Controls > Track Options; its field toggles between ms and
  samples, runs -1000 to 1000 ms (-48000 to 48000 samples at 48 kHz) and the Up key steps 1 ms or 1
  sample (measured in Live 12)
- Track Delay exists on audio tracks, MIDI tracks, returns and Main; a 10 ms delay shifts the first
  non-zero frame of the export by 480 frames (measured in Live 12)
- With Delay Compensation off, Track Delay and Reduced Latency When Monitoring are greyed; wet stems from
  latency-reporting devices arrive late by the reported latency; with it on they are aligned (measured in
  Live 12; Live 12 manual, chapter 23)
- Reduced Latency When Monitoring turns compensation off for tracks with input monitoring on (Live 12
  manual, chapter 23)
- An audio track's Audio From lists Ext. In, Configure..., Resampling, the other tracks, returns, Main
  and No Input; picking a track preselects Post Mixer; return tracks have no Audio From chooser (measured
  in Live 12)
- Live does not refuse a two-track feedback loop and gives no message (measured in Live 12)
- A track's Audio To list has Ext. Out, Configure..., Main, other tracks and Sends Only (no "No Output");
  Sends Only removes it from Main while sends and taps still receive it (measured in Live 12)
- A MIDI track's MIDI From lists All Ins, Computer Keyboard, Configure..., other tracks and No Input; the
  tap list is Pre FX, Post FX, Post Mixer, with Post Mixer the default (measured in Live 12)
- Sends on return tracks are greyed by default; Enable Send and Enable All Sends turn them on (measured
  in Live 12; Live 12 manual, chapter 18)
- A send runs from minus infinity to 0.0 dB and shows its value in the Status Bar; example knob
  positions: 0.5 of travel is about -19 dB, 0.745 is -10.2 dB, 0.945 is -2.2 dB (measured in Live 12)
- Save as Default Audio Track keeps no send levels (measured in Live 12)
- A new return is "A Return" if alone, otherwise it is inserted after the selected return and letters
  follow position; deleting A relabels B as A; a renamed return keeps its name behind the letter
  (measured in Live 12)
- Returns reorder by dragging a return's title onto the left half of another's (undo "Move Tracks")
  (measured in Live 12)
- Each return's Pre/Post toggle defaults to Post; Pre survives save and reopen; it taps the signal before
  or after the mixer stage (measured in Live 12; Live 12 manual, chapter 18)
- A group has no separate Mute: its Track Activator is the mute; switching it off silences the Main
  export entirely including the children's sends, while the children's activators stay lit (measured in
  Live 12)
- Soloing a track inside a group also lights the group's Solo; soloing a return mutes other tracks' main
  outputs but still lets the return be heard through sends; Solo in Place is ticked by default (measured
  in Live 12; Live 12 manual, chapter 18)
- Mute and the Track Activator are one control (measured in Live 12)
- Main's strip has no Track Activator, no Arm and no send knobs; it has Solo/Cue, Pre/Post toggles for
  each return, Cue Out and Main Out choosers and the Preview/Cue Volume knob (measured in Live 12)
- The Preview/Cue Volume knob runs from -inf to 6 dB and typing a value into it has no effect; the "-6.0"
  field beside Main is this knob, not Main's volume, and exports are at unity (measured in Live 12)
- With one output pair, the Solo Switches and Cue Switches options are greyed and Solo/Cue does nothing;
  Cue mode replaces the Solo switches and plays to Cue Out (measured in Live 12; Live 12 manual, chapter
  18)
- Typing -200 into a track fader displays -inf but stores -70 dB (measured in Live 12)
- Normal pan is a balance law with no crossfeed: centred is unity, hard pan gives the near side +3.01 dB
  and the far side about -100 dB; Split Stereo Pan gives each side its own constant-power panner, with
  50L/50R an identity (measured in Live 12)
- Pan modes are chosen from the Pan context menu; double-clicking Pan resets it (Live 12 manual, chapter
  18)
- Of the three sidechain taps, only Post Mixer follows the source's mute, solo and fader; Pre FX and Post
  FX keep ducking (measured in Live 12)
- With Delay Compensation on, every tap keys at the source's own time; with it off, Post FX and Post
  Mixer arrive late by the source's latency (measured in Live 12)
- Nested groups of any tested depth and a return fed by one send give the same audio as direct routing
  (measured in Live 12)
- A mono source on a stereo track plays on both channels at unity; signals in a device chain are always
  stereo; routed into a mono output, left and right are added and attenuated by 6 dB (measured in Live
  12; Live 12 manual, chapter 17)
- When tracks are grouped, their Audio To is set to the Group Track unless they had a custom destination;
  deleting a Group Track deletes its contents (Live 12 manual, chapter 18)
- The crossfader changes each assigned track's volume at its gain stage and does not change routing; with
  neither A nor B assigned, a track is unaffected (Live 12 manual, chapter 18)
- View > Mixer Controls offers In/Out, Sends, Volume, Track Options, Crossfader, Performance Impact and
  Return Tracks; Arrangement Track Controls has no Sends entry and the Arrangement send boxes are always
  visible (measured in Live 12)
- Ctrl+Alt+M toggles the mixer; Ctrl+Alt+S and Ctrl+Alt+I toggle Sends and In/Out (measured in Live 12)
- Mixer shown or hidden and the Mixer Controls choices persist through save and reopen but do not mark
  the Set as changed (measured in Live 12)
- The Arrangement mixer resizes in 18 px steps; meter ticks, the numeric volume field and the peak reset
  appear only when the mixer is tall enough (measured in Live 12; Live 12 manual, chapter 18)
- Live sums at every mix point in 64-bit double precision while its processing stays 32-bit (Live 12
  manual, chapter 38)
- Settings > Audio > Output Config offers mono and stereo outputs and notes that deactivating outputs
  lowers CPU load (measured in Live 12)
- A # at the start of a track name shows its track number (Live 12 manual, chapter 18)

## Analysers and meters

- The peak box shows one decimal and holds its maximum after the signal ends; clicking it resets to -inf
  and selects the track; restarting playback resets it to the new peak (measured in Live 12)
- Each meter bar carries a held-peak line that stays about 2 s after the signal ends, then falls about 75
  dB/s; the main bar falls about 20 dB/s (measured in Live 12)
- The two meter bars are the left and right channels, not peak versus RMS; a 50 ms burst lights the same
  peak height as a steady tone at that level (measured in Live 12)
- Meters redraw about every 33 ms; the brighter part rises like a power envelope with a time constant
  near 209 ms (measured in Live 12)
- Meter colour is solid green, a smooth gradient from about 15 dB below 0 dB through yellow and orange,
  and a separate red segment lit only above 0 dB (measured in Live 12)
- Tick labels show at every height and gain more ticks as the panel grows (measured in Live 12)
- Main shows no LUFS or true-peak readout; its peak box shows sample peak only (measured in Live 12)
- While a track is monitoring, its meter shows input levels instead of output (Live 12 manual, chapter
  18)
- Spectrum options: Block 2048, 4096, 8192 or 16384 (default 8192); Channel L, R or L+R; Refresh 40 to
  200 ms (default 60); Avg 1 to 8; Line or Bins; Scale X Lin, Log or ST (default Log); Range Auto on by
  default (measured in Live 12)
- The Spectrum display redraws about every 50 ms whatever Refresh is; after input stops it falls about 60
  dB/s (measured in Live 12)
- Tuner has Classic and Histogram views, Target or Strobe, ct or Hz, reference pitch 410 to 480 Hz
  (default 440); it is accurate to a fraction of a cent up to 1 kHz and reads low at 5 kHz and 10 kHz;
  first reading arrives about 116 to 199 ms after the note starts (measured in Live 12)
- The CPU meter measures buffer processing time against buffer play time, so values over 100 % are
  possible; audio work only (Live 12 manual, chapter 37)

## Plug-in hosting

- A plug-in window is a tool window owned by Live's main window; it has no taskbar entry; Esc does not
  close it; its title is the plug-in name, a slash, then the track name, updating on rename (measured in
  Live 12)
- Auto-Hide Plug-In Windows (default on) hides the previous track's window when another track is
  selected; Auto-Open (default on) opens the window when a plug-in is loaded; Ctrl+Alt+P hides open
  windows (measured in Live 12)
- Plug-in windows remember their position across saving and restart, offset new windows by 7 px right and
  12 px down, and keep themselves on screen (measured in Live 12)
- Deleting a device closes its plug-in window; Undo brings the device back but not the window (measured
  in Live 12)
- In Configure mode, moving a control in the plug-in's window adds that parameter to the device panel
  under the plug-in's own name; turning Configure on opens the plug-in window (measured in Live 12)
- A VST or Audio Unit plug-in with up to 64 parameters gets a panel of every parameter as a slider; one
  with more opens with an empty panel to configure; a saved default configuration stores which parameters
  appear, not their values (Live 12 manual, chapter 23)
- A plug-in missing at load stays in the Set with its identity, state, order and routes; reopening the
  saved Set after reinstalling resolves it (measured in Live 12)
- Rescan picks up newly installed plug-ins; Alt-Rescan clears the plug-in database for a clean scan;
  holding Alt at startup skips the scan (Live 12 manual, chapter 23)
- A plug-in that crashes a scan is named at next launch and, if it crashes a second time, is made
  unavailable automatically (Live 12 manual, chapter 23)
- Plug-in scan data lives in a database separate from the Live Set; scanning runs in a separate process;
  VST3 plug-ins are identified by kind (instrument or effect) plus class ID, and one module can give both
  rows (measured in Live 12)
- Settings > Plug-Ins has a "Use VST3 Plug-In System Folders" switch; with it off, installed VST3
  plug-ins are not listed (measured in Live 12)

## Look and design

- Palette: 5 rows of 14 swatches (70), indexed row by row from zero; recolouring from the context menu
  uses these indices (measured in Live 12)
- Auto-Assign Track Colors is on by default; new track colours do not follow the previous index plus one
  and differ from Set to Set (measured in Live 12)
- Settings > Theme & Colors defaults: Auto-Assign Track Colors On, Reduced Automatic Colors Off, Clip
  Color "Track Color" (measured in Live 12)
- Lit controls share one orange fill (about RGB 255,156,57) in the Classic Medium Dark theme; a lit track
  activator is orange and an off one is dark grey (measured in Live 12)
- Solo lit is blue; the Pre toggle of a return is cyan and Post orange or yellow depending on the theme
  (measured in Live 12)
- An automated knob carries a small red dot; an overridden knob's dot is grey (measured in Live 12)
- The Device View panel is 188 px high at 100 % zoom and 282 px at 150 % (measured in Live 12)
- Display & Input has separate zoom for the main and second window, a focus outline, pen mode and
  persistent scrub areas; Theme can follow the operating system's light or dark setting (Live 12 manual,
  chapter 2)
- The Arrangement waveform's vertical zoom is a display scale only and does not change a clip's gain
  (Live 12 manual, chapter 6)
- Status Bar hover text appears for only a few controls (send and pan values, track volume, preview
  volume); most hovers leave it blank (measured in Live 12)

## First launch and settings

- Settings has ten tabs, including switches for GPU Renderer, HiDPI Mode, Allow Multiple Instances, Use
  Tab Key to Move Focus, Wrap Tab Navigation, Auto-Assign Track Colors and Clip Color (measured in Live
  12)
- The Driver Type list on Windows offers No Audio, MME/DirectX and ASIO (measured in Live 12)
- The Audio tab holds Buffer Size, Input and Output Latency, Driver Error Compensation, Overall Latency,
  Test Tone, Default SR & Pitch Conversion and a CPU Usage Simulator; the simulator only runs while Test
  Tone is on (measured in Live 12; Live 12 built-in help)
- The File & Folder tab holds Create Analysis Files, Sound Content Analysis, a Temporary Folder and a
  Decoding Cache with minimum free space and maximum size (measured in Live 12)
- Create Fades on Clip Edges is in the Record, Warp & Launch tab, not the Options menu (measured in Live
  12)
- The Link tab holds Show Link Toggle (default Show), Start Stop Sync (default Off) and Link Audio (Audio
  Off, Name "Live", Latency 100 ms, Sync to Incoming Audio Off) (measured in Live 12)
- The Takeover Mode chooser offers None (default), Pick-Up and Value Scaling; Pick-Up ignores the control
  until it reaches the target, Value Scaling converges smoothly (measured in Live 12; Live 12 manual,
  chapter 33)
- Live 12.4 sends MIDI sync as MIDI Clock only; each output port with Sync has MIDI Clock Sync Delay
  (-300 to +300 ms, clamped), Clock Type (Song or Pattern) and Hardware Resync (Start Only, Stop and
  Start default, or Don't Resync) (measured in Live 12)
- MIDI port switches: Track carries notes to tracks, Sync carries clock, Remote allows mapping and
  controller feedback; messages used for mapping are not passed to MIDI tracks (Live 12 manual, chapter
  17)
- The main window position and size survive relaunch and are kept per installation; the Settings window
  always opens centred on the main window (measured in Live 12)
- Preferences are kept in a folder named for the minor version with no patch number (measured in Live 12)
- Restoring dialogs switched off with "Don't Show Again" is done in Settings' Application Options (Live
  12 manual, chapter 2)
- Move Clips With Arrow Keys and Permanent Scrub Areas are in Display & Input and On by default (measured
  in Live 12)

## Project and saving

- The File menu save group: Save Live Set (Ctrl+S, greyed when nothing changed), Save Live Set As
  (Ctrl+Shift+S), Save a Copy, Collect All and Save, Save Live Set As Template, Save Live Set As Default
  Set (measured in Live 12)
- Save Live Set As makes a new "<name> Project" folder and the new file becomes the open one; Save a Copy
  pre-fills "<name> Copy.als" and keeps the original open (measured in Live 12)
- Collect All and Save asks which used media to copy: from elsewhere, other Projects and the User Library
  (Yes by default) and Factory Packs (No) (measured in Live 12)
- Save Live Set As Template saves at once into the User Library Templates folder as "Untitled.als" with
  the name open for renaming (measured in Live 12)
- Backups go to the Project's Backup folder as "<Set name> [date time].als", each the previous version of
  the Set; the first save makes none; Live keeps ten and deletes the oldest (measured in Live 12; Live 12
  manual, chapter 4)
- After a crash or forced kill Live offers to recover the Set; recovery is partial (a new track and
  routing came back, a later fader edit, arm state and unfinished recording did not) and the original
  file stays untouched (measured in Live 12)
- Save as Default Audio Track writes Default Audio Track.als into Defaults/Creating Tracks/Audio Track of
  the User Library; saving a device preset writes it under Presets/Audio Effects/<device> with its info
  text (measured in Live 12)
- Freezing marks the track frozen in the saved Set and writes the freeze audio under
  Samples/Processed/Freeze (measured in Live 12)
- Dropping a Live Set from the Browser adds all its tracks except returns, rebuilt with clips, devices
  and automation (Live 12 manual, chapter 5)
- Collect Files on Export has three values: Always (default), Ask and Never (Live 12 manual, chapter 5)
- A file counts as unused when no Set, clip or preset of this Project refers to it; a Project can be
  packed into a Pack file from the File Manager and external files are not included automatically (Live
  12 manual, chapter 5)
- Default presets in a Project's Defaults folder override the User Library ones for that Project's Sets
  (Live 12 manual, chapter 23)

## Performance and CPU

- The Control Bar CPU meter's menu offers Enable CPU Meter, Average and Current readouts, Meter Text
  Shows, Warn on Current CPU Overload (off by default), Audio Engine On and Configure Audio (measured in
  Live 12)
- Each track strip has a Performance Impact meter of six small rectangles showing relative load, filled
  from the left; Performance Impact can be shown or hidden in the mixer (measured in Live 12; Live 12
  manual, chapter 37)
- Settings has no Multicore or thread-count switch (measured in Live 12)
- Live does not process tracks and devices that receive no audio; effects with tails stop only once the
  tail is finished (Live 12 manual, chapter 37)
- Freeze renders a sample file per clip and plays it instead of computing devices; groups cannot be
  frozen; a track with an External Audio Effect or Instrument freezes in real time; frozen Session clips
  hold only two loop cycles (Live 12 manual, chapter 37)
- Switching Delay Compensation off and changing sample-rate conversion quality showed no measurable CPU
  difference (measured in Live 12)
- Turning RAM mode on for 32 clips raised committed memory by about 1.45 GB (measured in Live 12)

## Surfaces and hardware

- Instant mappings follow the focused device and can be locked to one device; a remote mapping to a Clip
  View control acts on whichever clips are selected at that moment (Live 12 manual, chapter 33)
- The Mapping Browser stores each mapping's range and inversion but does not list instant mappings (Live
  12 manual, chapter 33)
- Output port Remote on sends controller feedback to the hardware (Live 12 manual, chapter 17)
- A fresh Tempo & MIDI tab has Takeover Mode None, Tempo Follower and Resync toggles hidden, and MIDI
  ports with Track, Sync and Remote off (measured in Live 12)

## Interchange

- Create > Import MIDI File opens "Import Audio or MIDI File:" filtered to .mid and .midi; clips are
  placed first, then Live asks whether to import tempo and time-signature data, with a "Don't show again"
  box (measured in Live 12)
- In the Arrangement the file goes in at the insert marker; in Session View into the selected slot; the
  clips keep no link to the file (Live 12 manual, chapter 5)
- Dragging a .mid file from the Browser into the Arrangement asks the same tempo question; No keeps the
  Set tempo and writes no signature markers (measured in Live 12)
- File > Export MIDI Clip offers one file type, Standard MIDI File (.mid, .midi), format 0, 96 ticks per
  quarter note (measured in Live 12)
- Live receives MIDI Timecode but cannot send it and cannot follow tempo from it; MIDI Clock can be sent
  and received (Live 12 manual, chapters 17 and 36)
