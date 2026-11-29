# ADI: devices and tools, what exists and what is planned

28 November 2026. For review: remarks, gaps and ideas are welcome on any line.

ADI is a DAW built on one rule: it behaves as Ableton Live 12 does unless Live lacks the ability, and
what ADI adds, it adds beside Live's way. The list below is everything ADI has or plans as a device or a
tool. It is taken from the plan and the code; a few marks may be one step off.

**Marks.** ● in ADI today · ◐ built or partly built, not finished or not yet merged · ○ planned, has a
row in the plan · ◇ an idea or a goal, no plan row yet

---

## 1. Built-in audio effects

Each is a device on a track, with a card in the Device View. Where Live has the device, ADI's is built
to Live's behaviour.

| Device | Mark | Note |
|---|---|---|
| Auto Filter | ● | planned addition: one instance that cuts lows and highs at once, each automated on its own |
| Chorus-Ensemble | ● | |
| Delay | ● | planned: a Duck control (the delay drops while the dry signal is loud) |
| Echo | ● | |
| EQ (Live's EQ Eight) | ● | the only EQ device on a track; the advanced EQ lives in the Mix View |
| Hybrid Reverb | ● | |
| Multiband Dynamics | ● | addition: the two band edges dragged on a strip |
| Overdrive | ● | |
| Phaser-Flanger | ● | |
| Redux | ● | |
| Resonators | ● | |
| Reverb | ● | planned: a Duck control |
| Saturator | ● | |
| Shifter | ● | |
| Utility | ● | |
| Vocoder | ● | |
| Chord Comb | ● | ADI's own: six tuned comb resonators, eight stored chords; following played notes is decided, not built |
| Color Cab | ● | ADI's own: a tone filter learned from a dropped sample |
| ADI-Shaper | ◐ | multiband shaper modelled on ShaperBox 3. Today seven shapers (Volume, Width, Pan, Filter, Sweep, Drive, Crush). Built and not merged: time, noise and reverb stages, triggers, stage order, more filter kinds, a follower. Still missing: a pitch stage, the compressor, the free curve editor with drawing tools, stored shapes, presets and templates |
| Compressor, Glue Compressor, Limiter, Gate | ◐ | built on branches, being gathered and proved now |
| Channel EQ, EQ Three | ◐ | same |
| Auto Pan-Tremolo, Auto Shift, Beat Repeat | ◐ | same |
| Corpus, Spectral Resonator, Spectral Time, Grain Delay, Filter Delay | ◐ | same |
| Roar, Drum Buss, Dynamic Tube, Erosion, Vinyl Distortion, Pedal, Amp, Cabinet | ◐ | same |
| Spectrum, Tuner, Align Delay | ◐ | same |
| The rest of Live's audio effects | ○ | a queue, each measured against Live |

## 2. Instruments

| Device | Mark | Note |
|---|---|---|
| OneShot | ● | one-sample player. Target: Live's Simpler. Of 89 Simpler features: 19 there, 28 in part, 42 missing (no Warp, one envelope instead of three, Slice incomplete) |
| Sampler | ● | Target: Live's Sampler. Of 116 features: 7 there, 55 in part, 54 missing (zones, envelopes, three LFOs, modulation oscillator) |
| Drum Rack | ○ | with racks |
| Clip to instrument | ○ | one command; and a sample dropped on a MIDI track becomes an instrument |
| Synthesizers | | none built in. They come as plug-ins of the suite (section 7) |

## 3. MIDI effects, racks and modulation

| Tool | Mark | Note |
|---|---|---|
| Live's fourteen MIDI effects | ○ | Arpeggiator, Chord, Scale and the rest |
| Instrument, Audio Effect and Drum Racks | ◐ | chains, zones, chain select; engine work on branches |
| Macros | ◐ | Live's, plus a multimapper (one macro to many targets with a curve each) |
| Modulators | ◐ | LFO and Shaper kernels built; envelope follower, volume shaper and others planned; a modulation ring on every control |
| A Mid/Side rack made by one command | ○ | |
| His own Live rack presets read (read-only) | ○ | |

## 4. Modular: Pure Data inside ADI

| Tool | Mark | Note |
|---|---|---|
| Built-in devices as editable patches | ● | most built-in effects are Pd patches on compiled cores |
| User patches as devices | ○ | |
| A patch editor inside ADI | ○ | |
| "The Grid": a modular device with cables | ○ | cables only here, nowhere else in ADI |
| Max for Live device translator (.amxd) | ◐ | pieces on branches |

## 5. The Mix View (ADI's own mixing page)

One page showing every channel's processing at once, as rows of live, editable mini-panels.

| Tool | Mark | Note |
|---|---|---|
| EQ, Compressor, Limiter, Clip, Unmask on every channel | ◐ | one built-in feature, rewritten from the suite's plug-ins; not plug-in slots |
| The Stack | ◐ | channels' EQs laid over each other |
| Carve and Focus | ◐ | make room for one channel in another; hear one band |
| Align | ◐ | time and phase between channels, with Apply and Fix Delay |
| Reference | ○ | a reference track at matched loudness, spot play |
| A band dragged from one channel's EQ to another, as a copy or inverted | ○ | |
| Hear Difference on any device | ◐ | what the device changes, by ear |
| Auto gain-match for any plug-in | ◐ | |
| EQ sketch, and bands that follow MIDI notes | ○ | |
| The soundstage page | ○ | pan across, level up |
| The Mix Radar | ○ | a table of what stands out in each channel: peak, loudness, width, masking |
| Roles, a channel template, the navigator | ○ | |
| Mixer snapshots, Quick Kick Sidechain | ○ | |
| Loudness Drive, native analog summing on groups and Main | ○ | |
| Control Room | ○ | later |

## 6. Analysers and meters

| Tool | Mark | Note |
|---|---|---|
| Spectrogram and Spectrum in the Info box | ● | asked: colour themes, a window of its own for a second screen |
| Classic Scope | ◐ | an oscilloscope in the classic style, speed adjustable |
| Scope and phase window | ◐ | |
| One loudness meter for every reading | ◐ | peak, RMS, LUFS, dynamic range, correlation in one panel |
| A small scope and spectrum on every mixer strip | ○ | |
| CPU load meter and per-track Performance Impact | ○ | |

## 7. The suite's own plug-ins (VST3 / CLAP, usable in any host)

| Plug-in | Mark | What it is |
|---|---|---|
| ADI-Q | ◐ | 24-band dynamic equaliser, modelled on Pro-Q 4 |
| ADI-L | ◐ | limiter, modelled on Pro-L 2 |
| ADI-Clip | ◐ | clipper, modelled on KClip 3 |
| ADI Still | ● | spectral suppression (resonance taming) |
| Mix-Unmask | ◐ | ducks one track's spectrum under another |
| AdiGuard | ◐ | CLAP synthesizer, a remake of a classic trance synth |
| ADISurge | ◐ | a fork of Surge XT |
| ADIVital | ◐ | wavetable synthesizer |
| ADI Prism | ○ | procedural polyphonic synth, on hold |

## 8. Editing and time tools

| Tool | Mark | Note |
|---|---|---|
| Arrangement editing, clips, fades, automation with curves | ● | |
| Clip View and the Note Editor | ● | planned: MPE, Scale Mode, MIDI Tools, groove, Humanize, probability |
| Audio and MIDI recording, loop recording, record quantization | ● | |
| Session View (clip launching, scenes, follow actions) | ◐ | engine built; window drawn, waiting for agreement |
| Warp and time-stretch | ◐ | ADI's own stretcher; Beats and Texture; auto-warp analysis |
| Pitch Editor | ◐ | per-note pitch editing of audio |
| Take lanes and comping | ○ | |
| Capture (audio and MIDI) | ○ | what was played before Record was pressed |
| Bounce, Freeze, Consolidate | ◐ | |
| The Throw | ◐ | an effect opened over a time range in one gesture |
| Clip prep | ○ | a rider, faded gaps and trimmed breaths written into the clip's volume curve |
| Preverb | ○ | a reverse-reverb swell rendered before a clip |
| A fade editor window, ripple editing | ○ | additions from other DAWs |

## 9. The Browser and samples

| Tool | Mark | Note |
|---|---|---|
| Browser with categories, places, search, preview | ● | |
| Floating search | ◐ | quick pick anywhere; also opens at a device with that device's presets |
| Device presets as files | ◐ | one store in the Browser, found at the device |
| Filters by what a sound measures | ○ | key, tempo, brightness, length |
| Preview in the song's time and key; a drop lands as heard | ○ | |
| Similarity search, "Fits" (samples that complement a loop), a map of the samples | ○ | measured, no cloud |
| Tip Zone | ◇ | tips taught in ADI's own terms with a working example; written by anyone as files; readable by agents |

## 10. AI in ADI

| Tool | Mark | Note |
|---|---|---|
| Control interface for agents (MCP) | ◐ | an agent reads and edits the project through the same operations a user's actions use |
| Proposed changes heard before they are applied; one Undo step; Stop | ◐ | |
| Consent ledger, tiers, always-confirm rules | ◐ | |
| AI as a mode of the Browser | ○ | sheet agreed |
| Built-in stem separator (four stems, offline, on the machine) | ○ | |
| Analysis tools an agent can call | ○ | |
| Mix profile | ○ | learning that stays on the machine |
| Instruments built from the material at hand | ◇ | a folder, a recording or stems become a mapped instrument, shown before it is kept |
| A health check for samples and loops | ◇ | clicks at loop points, tuning jumps, clipping; each fix heard alone |

Rule: no ADI-hosted service. Everything runs on the user's machine or with the user's own accounts.

## 11. Plug-in hosting, hardware and exchange

| Tool | Mark | Note |
|---|---|---|
| VST3 and CLAP hosting, scanned out of process | ● | |
| Plug-ins on another computer as devices (AudioGridder) | ◐ | |
| Sidechain keys into any device | ◐ | |
| Ableton Link | ◐ | |
| Control surfaces | ○ | MCU, HUI, a Stream Deck plug-in, a master focus dial; Push undecided |
| OSC, MIDI clock, MIDI 2.0 | ○ | |
| ADI virtual audio device; system audio as a track input | ◐ | |
| Export | ● | formats, loudness targets, dither, stems; exports while the song keeps playing |
| DAWproject both ways; NI Stems; MIDI files; OTIO and AAF later | ○ | |
| Snapshots, timed backups, Undo History with branches | ◐ | |
| Collaboration | ○ | asynchronous, like a shared document; the owner's own storage |
| Remarks (comments anchored in the project) | ◐ | |

---

## Questions for the reviewers

1. Which device or tool that a working producer reaches for every day is missing from this list?
2. Which planned item is not worth building, or should be folded into another?
3. Which of ADI's own additions (Mix View, Chord Comb, Color Cab, the Throw, Preverb, Fits, Tip Zone)
   would you change, and how?
4. For ADI-Shaper, OneShot and Sampler: which missing features matter most, in what order?
5. What would make the built-in instruments worth using when a user already owns good synths and
   samplers?
