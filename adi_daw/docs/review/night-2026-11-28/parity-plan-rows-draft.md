# Draft plan rows from the device parity lists (28 November 2026)

A draft for win. Nothing here is in PLAN.md yet. Ids are placeholders (DEV-NEW-1 ...); win assigns real
ones. Read from `origin/main` (`docs/review/device-parity-2026-11-28.md`, `docs/PLAN.md`) and from
`origin/win/adr-0267` and `origin/win/adr-0269` (ADR-0267 d7 and d8, ADR-0268, ADR-0269, ADR-0271).

**What was counted.** Every `missing` and `part` row whose PLAN.md column says "no row", or "no
specific row". The lists give: ADI-Shaper 130 missing and 24 part, of which 84 say "no row";
OneShot 42 missing and 28 part, 42 with "no row" and about 10 more with "no specific row"; Sampler
54 missing and 55 part, 43 with "no row" and about 20 more where DEV-21 names only the family. The
rest are covered by existing rows (part 2).

**Rulings these rows obey.**
- ADR-0267 d7: one preset store, the library; presets are found at the device through a floating list
  (the floating search of ADR-0261, narrowed to the device); one button shows the same place in the
  Browser. For ADI-Shaper the list has a part for whole presets and a part for shapes.
- ADR-0267 d8: ADI's presets, shapes and templates are made for ADI; none of a model's own are taken.
- ADR-0243 d1, ADR-0244 d3 and d9: nothing new on screen before its sheet is agreed.
- ADR-0269 d7: one Undo history for the project. A view of it filtered by stage or band may be added; a
  second Undo is not.
- ADR-0271 d2, d3, d8: a changed copy of a sample (crop, reverse, normalize) is a new file in the
  song's folder, stored once by hash, and kept while anything in the history refers to it.
- ADR-0268 d2: after a sample dropped on a MIDI track (SC-474, DEV-34) the next step is what Sampler
  lacks (SC-483).
- ADR-0263 d8: ADI runs no service of its own and holds nobody's files.

**Form.** Each row is written as a §3 table row (ID, need and ADRs, research, contract, reuse,
reject or defer, evidence, unresolved test, lane, milestone), followed by its card line as Appendix A
writes it. "Contains" is the contract column; "stands on" is the card's `after:`; the acceptance test
is the unresolved-test column. Milestones are win's placement, to strike if wrong.

---

## 1. The new rows

### 1a. ADI-Shaper (SC-481): 8 rows

| ID | Need · ADR now | Research | Proposed contract | Reuse | Reject / defer | Ev. | Unresolved test (NOT RUN) | Lane | M |
|---|---|---|---|---|---|---|---|---|---|
| DEV-NEW-1 | **ADI-Shaper's curve editor, its tools on a selection** · 0267 d8; 0244 d3, d9; 0269 d7; 0247 d5 | SC-481 pp. 9-28, 29-30, 35-41 | After DEV-31's editor and its sheet: select all or several points; move, scale and skew the selection; randomize positions and weights, with a keep-the-rhythm switch; double and triple time; nudge by the grid or by smaller steps; snap existing points to the grid; flip across either axis; copy a wave between bands, stages and instances, scaled on paste; the parameter slider moves the whole curve up or down and keeps its shape until it meets an end; a short guide to the gestures. Undo is the project's one history; a view filtered to the selected stage and band is the "per stage and band" part. | DEV-31's editor (in tree after its sheet) | A second Undo with its own Ctrl+Z (ADR-0269 d7). | doc | **A tempo-synced volume pump:** draw it with the selection tools, double its time, flip it, copy it to the other two bands scaled to half; every step undoes in order from the project's history; the render at 120 BPM matches the drawn shape. | clones, window | M6 |
| DEV-NEW-2 | **Shapes kept and reused: ADI's shape library and the nine-slot palette** · 0267 d7, d8; 0258 d18; 0261 | SC-481 pp. 35-36 | A shape is a library file. Load a shape and keep the stage's and band's other settings; match its height to the current shape on request; ADI-made shapes for each stage; favourite shapes reachable from every instance; import and export a set of favourites. Nine slots in the device hold shapes tied to their stage and band; MIDI notes switch slots back to their stages and bands, with note C still free to retrigger; each target's slot choice is automatable. Shapes appear in the floating list's shapes part (ADR-0267 d7, win's reading). | DEV-NEW-1; DEV-31's MIDI retrigger | The model's shapes (marked `out`). | doc | **A gate retriggered by MIDI notes, one stored shape used on three clips:** store a gate shape once, use it on three clips through note switching; change the stored shape and all three follow; save, reopen, and the three render the same. | clones, window | M6 |
| DEV-NEW-3 | **ADI-Shaper's presets at the device, and ADI's own templates** · 0267 d7, d8; 0258 d18; 0261; 0243 d1 | SC-481 pp. 29-34 | Whole-device presets as library files: save and recall; step through with previous and next; favourite; filter by name, category, pack, favourite and by stages included or left out; initialize the whole device or reset only the selected stage; a user-chosen startup preset, set and removed; quick starting setups for a single stage (Time, Volume, Reverb); a set of ADI-made whole-device presets for common production and sound-design jobs. Opened from the card's preset row and the floating list, with the button to the Browser. | DEV-NEW-2 (the shapes part of the same list) | A store inside the device; the model's presets (marked `out`); FXP itself, since ADI's preset is already a portable file (see choice F). | doc | Save a three-stage setup, reopen a new song, find it from the device's floating list filtered by "has Drive", load it: the render matches the saved one; reset only Filter and the other stages are untouched; the startup preset loads on insert and stops after it is removed. | clones, window, devices | M6 |
| DEV-NEW-4 | **Triggers and sync that can be relied on** · 0245 d8; 0247 d5 | SC-481 pp. 41-45 | On DEV-31's transport and retrigger: a MIDI Pitch mode that sets the rate from the note, with an octave control; link mode, length and trigger across bands; an end marker that a one-shot trigger stops at; MIDI from the track only, filtered to one channel or all (choice G); audition the detector's filtered input; send a chosen MIDI note for each detected transient (choice G). | DEV-31 (beat sync, transport, retrigger) | A hardware MIDI port opened by the device itself (choice G). | doc | The volume pump stays on the beat through a tempo change from 120 to 90 and a locate; a one-shot shape triggered by a note stops at the end marker; two linked bands keep the same length after one is changed. | clones, engine | M6 |
| DEV-NEW-5 | **The per-band envelope follower** · 0247 d5; 0203 d3 | SC-481 pp. 47-54 | A switch adds level-driven movement beside the drawn shape, for the stages that take it: attack, hold, release and adaptive release; threshold; amount with its sign; shift; depth that scales the drawn shape first; Add and Multiply ways to combine; the detector follows the band or free frequencies, with its own high-pass and low-pass; solo the filtered detector to the output. The external key is DEV-05's. | DEV-31; DEV-05 for an external key | A follower keyed from another track before DEV-05 (M4). | doc | A drum loop drives Filter's cutoff through the follower: release 50 ms against 500 ms gives two measured decays; Multiply with a flat shape gives silence of movement; the solo plays only the band-passed detector. | clones | M6 |
| DEV-NEW-6 | **What ADI-Shaper shows: the signal behind the curve** · 0243 d1; 0267 d1-d3 (sheet 6); 0183 d7 | SC-481 pp. 9-28, 36-41, 45-46, 61 | A scope that lays incoming and processed audio over the contour, in split stereo, overlaid stereo, peak or a per-stage view; the filtered detector shown while its controls are hovered; a trace of the shape actually played after smoothing and the follower; a mark on the parameter that is moving; the Time stage's offset and buffer-start line; Drive's transfer graph; a filter response that follows its moving cutoff and resonance; a sidechain waveform behind Volume; a vectorscope for Pan and for Width; the band editor's input spectrum and modulation values; the help bar naming the hovered control, shape or point; a shortcut that shows which controls are automation targets. | the Mix View's shared analyser (ADR-0183 d7) for the spectrum | A second analyser of the device's own. | doc | Each drawing reads the same signal the core plays: a held sine's scope trace matches the rendered output within one block; the moving-parameter mark lights only on the moving one. | window, clones | M6 |
| DEV-NEW-7 | **The chain: remove a stage, solo a band, and the Compressor and Scope tools** · 0247 d5 | SC-481 pp. 29-30, 45-46, 55-60, 30-34 | Remove a stage and its effect; Master Bypass that returns dry audio and keeps the mix for later; solo a band and mute the other two; keep Drive's delay while Drive is off, so switching it keeps timing. A Compressor placed anywhere in the chain: threshold, ratio, attack, hold, release, adaptive release, manual or automatic makeup, per band on the shared band editor (its key from DEV-05). A Scope tool placed anywhere, passing audio untouched: length, trigger from sync, MIDI or audio, vertical zoom, channel views, the sidechain overlaid, freeze, and a mark for input above full scale. | DEV-31's serial chain and reorder | Compressor's external key before DEV-05. | doc | **A filter plus drive with the stage order changed and undone:** Filter then Drive, swap to Drive then Filter, undo: the render is bit-identical to before the swap; Drive off and on keeps the latency the same; the Scope tool nulls against its input. | clones, window | P2 (Compressor and Scope); M6 (the rest) |
| DEV-NEW-8 | **The later stages' extras: pitch steps and cents, user noise and impulse files** · 0245 d3; 0271 d2, d3 | SC-481 pp. 9-28 | With DEV-31's Pitch, Noise and Reverb stages: snap the pitch contour to semitones and mark musical intervals; edit in cents, and reset whole semitones while keeping the cents; Density for short gaps when formant and pitch shift differ; the user's own audio as a noise source; the user's own impulse-response files. Imported files are copied into the song's folder by default (ADR-0271 d2). | DEV-31's Pitch (on the Shifter's kernel), Noise and Reverb stages | The model's noise library and impulse responses (marked `out`). | doc | A contour snapped to +7 plays a fifth, measured; a user WAV as noise and a user impulse response survive moving the song by a package. | clones | M6 |

Card lines:

- DEV-NEW-1: *proposed* · size M · evidence documented · lane clones, window · milestone M6 · after: DEV-31 (its editor and sheet)
- DEV-NEW-2: *proposed* · size M · evidence documented · lane clones, window · milestone M6 · after: DEV-NEW-1, DEV-31 (MIDI retrigger)
- DEV-NEW-3: *proposed* · size M · evidence documented · lane clones, window, devices · milestone M6 · after: DEV-NEW-2; the floating list's sheet (ADR-0267 d7)
- DEV-NEW-4: *proposed* · size M · evidence documented · lane clones, engine · milestone M6 · after: DEV-31 (transport, retrigger)
- DEV-NEW-5: *proposed* · size M · evidence documented · lane clones · milestone M6 · after: DEV-31; DEV-05 for the external key
- DEV-NEW-6: *proposed* · size L · evidence documented · lane window, clones · milestone M6 · after: DEV-NEW-1; sheet 6
- DEV-NEW-7: *proposed* · size L · evidence documented · lane clones, window · milestone M6 and P2 · after: DEV-31; DEV-05 for the Compressor's key
- DEV-NEW-8: *proposed* · size S · evidence documented · lane clones · milestone M6 · after: DEV-31 (Pitch, Noise, Reverb)

### 1b. Shared by OneShot and Sampler: 5 rows

The panel's advice: one zone and one mapping, built once. These five rows serve both instruments, and
later Drum Rack (DEV-04). Each lists the features from both lists it builds.

| ID | Need · ADR now | Research | Proposed contract | Reuse | Reject / defer | Ev. | Unresolved test (NOT RUN) | Lane | M |
|---|---|---|---|---|---|---|---|---|---|
| DEV-NEW-9 | **One zone and one mapping for OneShot, Sampler and Drum Rack** · 0169 d4; 0060; 0268 d2; 0271 d3 | SC-482 Slicing; SC-483 Zone and Sample tabs | A zone is one region of a sample with root key, fine tuning, Scale percentage, gain (silence to +24 dB), pan, start, end and loop, with Link Sample Start to Loop Start (the original start restored on unlink) and the loop crossfade's law (constant-power or linear). A mapping is how a device picks zones for a note: Sampler by key, velocity and selector ranges with edge crossfades on either law; OneShot's slices as zones of one sample; Drum Rack's pads later. Zones and mappings are saved with the song (the persistence the Sampler list finds missing). Sampler's immutable zones (DEV-21) move onto it; DEV-02's 4-byte zone stays the rack's. | DEV-21's published zones; DEV-02's fade laws | A second zone type per device. | doc | **A sliced break that survives save and reopen** (with DEV-NEW-11); a three-layer multisample with key and velocity crossfades renders bit-identical after save and reopen. | devices, engine | M6 |
| DEV-NEW-10 | **The sample display: a larger view, zoom, pan, height and channels** · 0243 d1; 0169 d4 | SC-482 Sample display; SC-483 Sample tab | Expand the waveform to a larger view with the sound controls still reachable; zoom and pan in every mode; jump to the playback or loop region; magnify height without changing gain; show both channels, mono sum, left or right. | the Clip View's waveform drawing | Drawing that changes the audio. | doc | Zoom to one slice and back; the view's height change leaves the render bit-identical; the left-only view shows a left-only test file's content and right-only shows silence. | window | M6 |
| DEV-NEW-11 | **The shared filter: circuits, drive, its envelope, velocity and key** · 0169 d4; 0203 d8 | SC-482 Filter, Envelopes; SC-483 Filter/Global tab | Clean and OSR circuits for every type, MS2, SMP and PRD for low-pass and high-pass; Drive on the circuits that take it; the display switches between the response and the cutoff envelope; velocity and note pitch move the cutoff; a filter envelope with its own amount. Absorbs Sampler's "no row for circuits, circuit drive, filter envelope, waveshaper and its order, envelope curves" under DEV-21's family (choice D). Each circuit measured against a Live 12 render. | DEV-21's filter core; Auto Filter's cores (DEV-22) where they match | Parity claims from synthetic tests. | doc | Each circuit against a Live 12.4 render of a saw at three cutoffs and two resonances; velocity 127 against 1 moves cutoff by the measured amount. | devices, measurement seat | M6 |
| DEV-NEW-12 | **Voice movement: pitch envelope, LFO extras, envelope timing** · 0169 d4 | SC-482 Envelopes, LFO; SC-483 Filter/Global, Modulation tabs | A pitch envelope with its own amount; LFO attack (fade-in), retrigger on new notes, start phase when retriggered, and rate that follows the key; envelope times that change with velocity. Absorbs Sampler's "no row for pitch envelope, LFO attack, retrigger, phase, key tracking, stereo modes, time scale" (choice D). | DEV-21's envelopes and LFO | Live's other instruments' modulators. | doc | **A one-shot kick with trimmed ends and an envelope** gets a pitch drop from the pitch envelope, measured; a retriggered LFO starts every note at the set phase. | devices | M6 |
| DEV-NEW-13 | **Voice pitch and placement: spread, glide, portamento, pan and ranges** · 0169 d4 | SC-482 Global parameters; SC-483 Pitch/Osc, Filter/Global tabs | Spread (two detuned stereo voices a note); mono Glide and polyphonic Portamento at a set time; static pan and random pan per note; velocity to level; Transpose over ±48 semitones; fine tune ±50 cents for the whole instrument; pitch bend over the measured range (five semitones in OneShot, 0 to 24 in Sampler); Sampler's zone shift that moves which zones answer and keeps the played pitch. | DEV-21's shared voice engine | — | doc | **A melodic loop played over three octaves** (with DEV-NEW-15): glide between two notes takes the set time, measured; Spread at 0 nulls against the plain voice. | devices | M6 |

Card lines:

- DEV-NEW-9: *proposed* · size L · evidence documented · lane devices, engine · milestone M6 · after: DEV-21
- DEV-NEW-10: *proposed* · size M · evidence documented · lane window · milestone M6 · after: DEV-21; its sheet
- DEV-NEW-11: *proposed* · size L · evidence documented · lane devices, measurement seat · milestone M6 · after: DEV-21; G-1 (the Live 12 seat)
- DEV-NEW-12: *proposed* · size M · evidence documented · lane devices · milestone M6 · after: DEV-21
- DEV-NEW-13: *proposed* · size M · evidence documented · lane devices · milestone M6 · after: DEV-21

### 1c. OneShot (SC-482): 4 rows of its own, on the shared five

| ID | Need · ADR now | Research | Proposed contract | Reuse | Reject / defer | Ev. | Unresolved test (NOT RUN) | Lane | M |
|---|---|---|---|---|---|---|---|---|---|
| DEV-NEW-14 | **OneShot's slices as markers you edit** · 0169 d4; 0062 | SC-482 Slicing | Slices are zones (DEV-NEW-9). Start and end flags limit which slices play; add a slice by double-click; drag a marker; delete one by double-click; turn an automatic marker into a manual one, and keep manual markers when sensitivity changes; Trigger or Gate, with fades measured against the slice or the whole region; Mono plays one slice at a time; the sensitivity control's own checks. | DEV-NEW-9; TM-WT-01's onsets when they land | — | doc | **A sliced break that survives save and reopen:** auto-slice, move two markers, add one, delete one, raise sensitivity: the manual ones stay; save, reopen: every marker and the render are the same. | devices, window | M6 |
| DEV-NEW-15 | **Warp's length: fit to bars and beats, double and halve** · 0061; 0169 d4 | SC-482 Warp controls | Fit the sample to a chosen number of bars or beats; double or halve Warp's guessed length. Stands on DEV-21's Warp (choice B for when). | DEV-21's Warp; TM-WT-04 (the real-time stretcher) | A second stretcher in the device. | doc | **A melodic loop warped at two tempos and played over three octaves:** fitted to 2 bars at 100 and at 130 BPM it stays 2 bars; played an octave down and up its length holds and its pitch moves. | devices, engine | M6 |
| DEV-NEW-16 | **One-Shot mode as Live's, and Gain apart from Volume** · 0169 d4 | SC-482 Classic, One-Shot | Gain on the source apart from the output Volume in every mode; One-Shot plays a fixed region once with one voice and none of Classic's Loop, Length or Voices settings. | DEV-21 | — | doc | **A one-shot kick with trimmed ends and an envelope:** trim start and end, set the fade, play it at three velocities: it plays once, one voice, and Gain +6 dB with Volume −6 dB nulls against both at 0. | devices | M6 |
| DEV-NEW-17 | **The sample's commands: normalize, crop, reverse, reveal, convert** · 0271 d2, d3, d8; 0169 d4 | SC-482 Context menu; SC-483 Title bar, Zone tab | Normalize so the loudest peak meets the headroom; crop to the start and end, and reverse the whole sample, each by making a changed copy (a new file in the song's folder, ADR-0271); reveal the source in the Browser or the file manager; convert OneShot to Sampler and Sampler to OneShot keeping what fits; Sampler's normalize of selected layers' level and balance through their gain and pan; loop crossfade law, and no loop fade while Warp is on. | DEV-NEW-9 | Writing over the user's own file. | doc | Crop, then undo: the original plays again and the copy stays in reach until the history drops it (ADR-0271 d8); convert OneShot to Sampler and back: the render nulls. | devices, window | M6 |

Card lines:

- DEV-NEW-14: *proposed* · size M · evidence documented · lane devices, window · milestone M6 · after: DEV-NEW-9, DEV-NEW-10
- DEV-NEW-15: *proposed* · size S · evidence documented · lane devices, engine · milestone M6 · after: DEV-21 (Warp); TM-WT-04 for real time (choice B)
- DEV-NEW-16: *proposed* · size S · evidence documented · lane devices · milestone M6 · after: DEV-21
- DEV-NEW-17: *proposed* · size M · evidence documented · lane devices, window · milestone M6 · after: DEV-NEW-9

### 1d. Sampler (SC-483): 4 rows of its own, on the shared five

| ID | Need · ADR now | Research | Proposed contract | Reuse | Reject / defer | Ev. | Unresolved test (NOT RUN) | Lane | M |
|---|---|---|---|---|---|---|---|---|---|
| DEV-NEW-18 | **Which layers a note plays: select, cycle, random, reset** · 0169 d4; 0060 | SC-483 Zone tab | On the mapping (DEV-NEW-9): select every layer that can play the incoming note; cycle matching layers forward or backward in list order; pick at random, with or without repeats; reset the cycle at a chosen musical interval. Choices are made at note-on, as Sample Selector is (A7M-127). | DEV-NEW-9 | — | doc | Four matching layers in Cycle play 1, 2, 3, 4, 1 in order; Random without repeats never plays one twice in a row over 1,000 notes with a fixed seed; reset at 1 bar starts each bar on layer 1. | devices | M6 |
| DEV-NEW-19 | **The layer editor: maps, the list and range tools** · 0243 d1; 0169 d4 | SC-483 Zone tab | A layer editor with separate key, velocity and selector maps; a scrolling list of named layers showing source and zone; duplicate selected layers with their properties; rename a layer apart from its file; spread selected layers evenly over the range, or around their root notes; zoom the range editor; select every layer whose range matches; sort by name, key, velocity or selector; the range and crossfade edges drawn and dragged. | DEV-NEW-9, DEV-NEW-10 | — | doc | Spread eight layers evenly over C1 to C5: each covers six keys; duplicate two and undo: one step; sort by key then reopen: the order is kept. | window, devices | M6 |
| DEV-NEW-20 | **Sampler's instrument options** · 0267 d7; 0258 d18; 0127 | SC-483 Title bar options | Edit the instrument's Info Text; switch the title between the preset or top layer's name and the instrument's name; lock a control surface to the instrument; save the current instrument as the default on insert; switch sections and see which ones are moving. | DEV-21 | — | doc | Info Text survives save and reopen; with the surface locked, moving focus to another track leaves the surface on Sampler. | window, devices | M6 |
| DEV-NEW-21 | **Imports: loop formats, saved imports, and one rack when one Sampler is not enough** · 0271 d2; 0258 d18; 0060 | SC-483 Importing third-party multisamples | Import REX, ACID and Apple loop material as playable material; save an import as a reusable preset in an Imports category; turn an import that needs several Samplers into one Instrument Rack (DEV-01). | DEV-NEW-9; DEV-01 | — | doc | An ACID WAV imports with its tempo and plays in time; a two-Sampler import becomes one rack in one undo step and reopens the same. | devices, engine | P2 |

Card lines:

- DEV-NEW-18: *proposed* · size M · evidence documented · lane devices · milestone M6 · after: DEV-NEW-9
- DEV-NEW-19: *proposed* · size L · evidence documented · lane window, devices · milestone M6 · after: DEV-NEW-9, DEV-NEW-10; its sheet
- DEV-NEW-20: *proposed* · size S · evidence documented · lane window, devices · milestone M6 · after: DEV-21
- DEV-NEW-21: *proposed* · size L · evidence documented · lane devices, engine · milestone P2 · after: DEV-NEW-9, DEV-01

**Count.** ADI-Shaper 8; OneShot 4; Sampler 4; shared by the two instruments 5. Counting the shared
rows with each instrument, OneShot stands on 9 and Sampler on 9. Total 21 new rows.

---

## 2. Missing features an existing row already covers (do not plan twice)

- **DEV-31 (ADI-Shaper's stages and editor).** The Time stage (buffer read, its range, jump or fade);
  the Pitch stage (range, four modes, grain sizes, formants and their link); Drive's styles, Grip, Push,
  Accent, Tone; the Noise stage (source, its library, level and pitch contours, trim, filters, mono and
  solo, follow or duck); the Reverb stage (impulse response, send and return curves, pre-delay, decay
  and gate, size, wet width, clear at zero, follow or duck, dry/wet); Filter's stereo offset, warm
  saturation, safe resonance, hard distortion and left/right shift; Crush's DC bias, jitter, pre-filter
  and treble shelf; Volume's output trim; Pan's laws; Width's Haas time and output gain; adding,
  selecting and switching stages; reordering stages; the editor's points, curve types, line, arc and
  S-curve pens, grid snap, delete and clear, smoothing; beat lengths and the free clock; MIDI and audio
  retrigger, loop or once, retrigger smoothing, the detector's threshold, range, modes, sensitivity
  and offset.
- **DEV-05 (a key into a device).** An external sidechain that retriggers the shape; the follower
  keyed from another track; the Compressor's external key.
- **DEV-21 (OneShot and Sampler).** OneShot: Warp in every mode and its six modes (real time is
  TM-WT-04); Classic's start, length, zero crossings, voices and Retrig; One-Shot's zero crossings;
  auto-slicing; Poly slices; filter types, slopes, Morph and a draggable response; the amp envelope
  and its loop; the LFO's shapes, rate, sync and its pan and cutoff depth. Sampler: layers that sound
  together or split; multisample presets from the Browser; deleting layers; key, velocity and selector
  ranges; reverse; zero crossings; layer fine tune; start, end and offset; sustain, ping-pong and
  release loops with their crossfades and tuning; interpolation; RAM mode; the oscillator (waveforms,
  depth, tuning, envelope); transpose; filter types, slope, resonance and Morph; the waveshaper and its
  order; envelope curves and loop modes; pan; time scale; voices; retrigger; the auxiliary envelope
  and its destinations; three LFOs (shapes, rate, depth, stereo modes); the MIDI tab's routes; bend
  range; MPE bend.
  The list itself says DEV-21 names many of these by family only ("no row for circuits", "no row for
  LFO attack" ...). DEV-NEW-11 to DEV-NEW-13 build the ones that both instruments share; the rest stay
  DEV-21's. See choice D.
- **DEV-34 (clip to instrument).** An audio clip loaded with its bounds and Warp (its loop and marker
  transfer has no specific row: fold into DEV-34).
- **TM-WT-08 with DEV-04 (slicing, Drum Rack).** Replace the instrument with a Drum Rack of slices;
  a new track with one slice per pad and a MIDI clip that plays them (the device-menu command has no
  specific row: fold into TM-WT-08).
- **DEV-01 and DEV-03 (racks).** Put the instrument inside a new Instrument Rack with Group.
- **DEV-08 and AU-06.** Automate Transpose from clip envelopes and controls.
- **MI-08 with DEV-21.** MPE Slide and Press routed per note.
- **DEV-07.** LFOs 2 and 3 routed to modulation targets.
- **Marked `out` (stays out, 5 November ruling).** The model's impulse responses, presets and preset
  waves.

---

## 3. Build order

### ADI-Shaper

1. DEV-31's editor, after its sheet: nothing else draws on the curve until it exists.
2. DEV-NEW-1, the editor's tools: the panel's first advice, a free curve editor before more stages.
3. DEV-NEW-2, stored shapes and the palette: shapes reused across clips are the second advice.
4. DEV-NEW-4, triggers and sync, beside DEV-31's queued retrigger: the gate and pump tests need them
   dependable.
5. DEV-NEW-3, presets and templates: needs shapes in the same floating list, and the list's sheet.
6. DEV-NEW-7 (M6 part), remove, bypass, band solo and stage order: the filter-plus-drive test.
7. DEV-NEW-6, the drawings: the sheet asks for the signal behind the curve; easier once the editor
   is settled.
8. DEV-NEW-5, the follower: a second source of movement, after the drawn one is solid.
9. DEV-31's four later stages (choice A), each with its part of DEV-NEW-8.
10. DEV-NEW-7 (P2 part), the Compressor and Scope tools: new tools come last.

### OneShot

1. DEV-NEW-9, the one zone and mapping: the panel's foundation; slices stand on it.
2. DEV-NEW-16, One-Shot mode and Gain: small, and the kick test is the first real setup.
3. DEV-NEW-14, slices as markers: the sliced-break test proves the zone saves and reopens.
4. DEV-NEW-10, the display: slices and trims are edited on it.
5. DEV-NEW-12 and DEV-NEW-13, envelopes, LFO extras, glide and spread: shared with Sampler, one build.
6. DEV-NEW-15, Warp's length, when DEV-21's Warp is in (choice B).
7. DEV-NEW-11, the filter circuits: needs Live renders from the measurement seat, so it waits for G-1.
8. DEV-NEW-17, the commands: convert needs both instruments on the one zone.

### Sampler

1. DEV-NEW-9, Sampler's zones moved onto the shared zone: first, so nothing is built twice.
2. DEV-NEW-18, which layers a note plays: the mapping's own work, small and testable alone.
3. DEV-NEW-19, the layer editor: the largest gap a user sees; needs its sheet.
4. DEV-NEW-11 to DEV-NEW-13, already built for OneShot by now; Sampler's family items join them.
5. DEV-NEW-20, the instrument options: small, any time after.
6. DEV-NEW-21, imports: last; P2, and it needs racks (DEV-01).

---

## 4. For the director

**A. Which of ADI-Shaper's four missing stages come first.** Time, Pitch, Noise and Reverb are in
DEV-31 already; the order is open. Recommendation: Time first (a stutter and reverse stage on the
recent audio; no new kernel and close to the gate and pump uses), then Pitch (on the Shifter's kernel,
as DEV-31 rules), then Noise, then Reverb (both need ADI-made sources and impulse responses first).
All four after the curve tools and stored shapes.
Reply: "A a" (this order) or give your own.

**B. Whether Warp in OneShot waits for the engine's real-time stretcher (TM-WT-04, P2).**
- a. OneShot warps now on the prepared path clips use today (a tempo change prepares again), and moves
  to real time when TM-WT-04 lands. One stretcher, no wait. **Recommended.**
- b. Wait for TM-WT-04.
Reply: "B a" or "B b".

**C. Build the one shared zone now, before Drum Rack exists.**
- a. Yes: move Sampler's zones and OneShot's slices onto it now; Drum Rack (DEV-04, P2) uses it later.
  **Recommended** (the panel's advice; one zone, tested once).
- b. Keep each device's own zones; join them when Drum Rack is built.
Reply: "C a" or "C b".

**D. DEV-21's items the list says have no row of their own** (filter circuits, LFO attack, pitch
envelope and the like).
- a. The new shared rows DEV-NEW-11 to DEV-NEW-13 build them for both instruments; DEV-21 keeps the
  contract. **Recommended.**
- b. Leave them inside DEV-21 as they are.
Reply: "D a" or "D b".

**E. The preset library's online sync (download new presets, back up the user's).**
- a. Out. ADI runs no service (ADR-0263 d8); a library in the user's own synced folder already works
  (ADR-0271 d7). **Recommended.**
- b. A row for it.
Reply: "E a" or "E b".

**F. What the ADI-Shaper list asks that is not the device's.** Display scaling and a high-contrast
mode; an OpenGL switch on Windows; a menu with help, update and system information; a portable FXP
preset file.
- a. Scaling and contrast go to one app-wide window row; the OpenGL switch and the update menu are
  out; FXP is out because ADI's preset is already a portable file. **Recommended.**
- b. Build them inside ADI-Shaper.
Reply: "F a" or "F b".

**G. MIDI in and out of ADI-Shaper.**
- a. The device takes MIDI from its track only, as Live's devices do, filtered by channel; it does not
  open a hardware port itself. Sending a MIDI note for each transient waits for its own ruling.
  **Recommended.**
- b. The device may open a hardware port, and sends notes from transients now.
Reply: "G a" or "G b".

One-line reply for all: "A a, B a, C a, D a, E a, F a, G a".
