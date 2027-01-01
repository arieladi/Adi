# Feature scope — Live as the base, plus the best of Cubase, Bitwig, REAPER and Reason, and what none of them has

**Purpose of this document.** Not a wish list. The format has to be designed
against the *full* feature set even though the software will implement a
fraction of it for years, because retrofitting schema is the expensive kind of
mistake and reserving it now is nearly free. Every row here is checked against
[`format/SPEC.md`](format/SPEC.md): if the format can't already carry it, that's
flagged, and it is a bug in the format, not in the plan.

**The director's rulings of October 2026 (ADR-0203)** reach most sections below: Ableton Live
is the sole parity base, additions Live lacks are first-class, sends and returns are back, and
the priorities were re-ruled row by row. A row that cites ADR-0203 was changed by them.

**Priority key**

| | Meaning |
|---|---|
| **P0** | MVP. Without it there is no DAW. |
| **P1** | The first release anyone would actually use. |
| **P2** | What makes it competitive rather than a toy. |
| **P3** | The long tail. Reserve format space, build much later. |

In the column From, "both" means Live and Cubase, and "neither" means neither of those two.

**Format key**

| | Meaning |
|---|---|
| ✅ | Schema exists in v1.0 |
| 🔶 | Partially reserved — needs more schema before build |
| ❌ | No schema yet — must be specified before this feature is built |

**Built is not the same as the tick.** The Fmt column says only that the file format can store a
feature. It never says the feature works. A row says it is built in its Notes, with the word "Built" or
"built". Where the Notes do not say so, this file does not claim the feature works: the plan row and
`docs/SANITY-CHECK.md` say what is built (SC-P1).

---

## 1. Transport, timeline and time

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Arrangement timeline | both | P0 | ✅ | `clips`, `tracks` |
| **Tempo detection from audio** (Live's Auto-Warp finds the tempo and the transients) | Ableton | **P0** | ✅ | ADR-0203 d7 (B4-18): raised to P0 with warping, because Warp on a clean import runs what Live's Auto-Warp runs on import. No Tempo Follower: the director does not need it (ADR-0203 d9) |
| **Cancelled (ADR-0234): the FilmCraft time base. The general integer time base and SMPTE timecode continue in PLAN TM-IC-01.** ~~Exact time-base converter for picture and audio-post apps~~: FilmCraft's and EffectCraft's 254,016,000,000 ticks/s (= 2¹²·3⁴·5⁶·7²) ↔ sample frames at any ADI rate (exact: 5,760,000 ticks per 44.1 kHz sample, 5,292,000 at 48 kHz, 330,750 at 768 kHz), ↔ nanoseconds (exact on the 125 ns = 31,752-tick grid), musical ticks through the tempo map (rounded, < 2 ps), a range check against `Tick::MAX`; units = samples for SoundCraft | neither | P1 | — | ADR-0206 d3: one pure component in the time library, integer arithmetic, tests from `docs/INTEROP-ARTCRAFT.md` §3; nothing calls it until the bridge |
| Tempo map with ramps | both | P0 | ✅ | `tempo_map.curve` covers jump/linear/bezier |
| Time signature map | both | P0 | ✅ | separate table, deliberately (SPEC §4.4) |
| Musical **and** linear time per track | Cubase | P0 | ✅ | `time_base`; the reason for the dual-domain model |
| Loop / cycle, punch in-out | both | P0 | ✅ | `markers.kind='cycle'` |
| Markers, marker track, **with a note and an optional agent prompt** | both + | P1 | 🔶 | `markers` gains nullable `note`, `prompt` (ADR-0115) |
| Arranger track / section playlist | Cubase | P2 | ✅ | `arranger_sections` + `arranger_chain` |
| Key/scale track | Cubase-ish | P2 | ✅ | `key_map`, with a 12-bit `scale_mask` so any scale fits |
| **Ableton Link**: tempo, beat and phase shared with other apps and peers | Ableton | P1 | — | **Link Audio is reopened at P2, beside the LAN audio node, which stays as ADI's addition (ADR-0275 d8; answers PLAN Q-F1): ~~ADR-0204 d5 closed it~~ on the premise that Ableton's SDK is not open, which was false (Link Audio is in the open SDK since Link-4.0.0b1). It is built after Link lands on its pinned version.** Link works on Windows' own audio system as well as on ASIO, each driver offered only after it passes the timing test; DirectSound stays off, as Live's (ADR-0275 d9; answers PLAN Q-F2). ADR-0185 d7. The SDK is GPL-2.0-or-later (its `LICENSE.md`), pinned into `third_party/` when built, pinned at Link-4.1.1. It sits beside PTP (ADR-0107), which shares a sample clock, a different job. ~~Link Audio stays a wish (ADR-0126)~~ |
| Chord track, chord pads, harmonic linking | Cubase | P3 | 🔶 | `key_map` is the anchor; chord events need their own table |
| Timecode, video sync, pull-up/down | Cubase | P3 | 🔶 | `project.frame_rate_*` exists; video handling unspecified |
| **Tempo leaders**: warped clips lead the tempo; the bottom-most leader wins; Unfollow turns the result into tempo automation in one undo step | Ableton | P2 | ✅ | TM-WT-07; writes `tempo_map` on Unfollow; not the Tempo Follower (ADR-0203 d9) |
| **Global Quantization** (None to 8 Bars; Ctrl+6 to 0): timing for locator jumps, scrub, Set Locator and the Clip View's Set commands; Link's quantum | Ableton | P1 | ✅ | TM-SV-01, under ADR-0203 d1; in `session_state`, outside undo; the launch settings stay P2 with Session View (d10) |
| **MIDI clock in and out, MIDI timecode in**, as Live (Sync Delay, Song or Pattern clock, Hardware Resync, SMPTE All); MTC out as an ADI option | Ableton + | P2 | — | TM-LS-03; the one MIDI port host (SRF-05); MIDI 2.0 over Windows MIDI Services is SRF-16 (P2); no Tempo Follower (ADR-0203 d9) |
| **Convert Harmony, Melody and Drums to New MIDI Track** (an audio clip's context menu; one MIDI track and clip each) | Ableton | P2 | — | TM-WT-09, under ADR-0203 d1; Drums on the cached onsets, Harmony and Melody on the suite's pitch tracker (Q-D); separate from the AI workflows' audio-to-MIDI |

## 2. Tracks, routing and mixing

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Audio / MIDI / instrument tracks | both | P0 | ✅ | |
| Volume, pan, mute and solo on every track; solo across groups | both | P0 | ✅ | `mixer_strip`, `tracks.muted/soloed/solo_defeat`. **In the engine** (ADR-0163): a strip after each chain, 5 ms ramps, four pan laws with Live's the default (SPEC §6.9), solo that keeps a soloed track's group and a soloed group's children. Input gain and Track Delay play; width and the phase switches stay in Utility (ADR-0203 d9), so the strip's stored `width` and `phase_invert` are not applied; the VCA group is the Loudness Drive's mechanism. |
| **Auto Gain Stage Session**: one command stages every track to a headroom target (default −18 dBFS RMS) | neither | P2 | ✅ | ADR-0195 d4. Offline and deterministic: audio tracks from their clips, instrument tracks by rendering the instrument; gated RMS, or integrated LUFS; a −1 dBTP ceiling. One transaction of `mixer.setInputGain`, one undo. No utility plug-in on any track |
| Group tracks: folder **and** bus, one object | Ableton | P0 | ✅ | `kind='group'`. Grouping auto-routes children into the bus in the same transaction; `routing.origin` protects a manual override (ADR-0044). |
| ~~Folder (organisational) tracks~~ | Cubase | **no** | — | **Removed** (ADR-0044). One grouping concept. A container whose fader does nothing is the thing users pick by accident. |
| Hybrid tracks: audio and MIDI on one channel | Bitwig | **P0** | ✅ | `tracks.kind` is a hint, never a constraint (ADR-0045). *[ADR-0255 d7 (c): Paste refuses across kinds, as Live, storage and replay stay hybrid, and "a hybrid track is a later addition that needs his yes". Answered (ADR-0275 d6): hybrid tracks stay, as a later addition at P2; until it is built a track behaves as Live's, and ADR-0045 d1 stands as the rule of the stored format.]* |
| Return tracks / FX channels | both | P0 | ✅ | `kind='return'` + `routing.kind='send'`. **Back as Live** (ADR-0203 d3 reverses ADR-0072): one send knob per return on every track and group; Pre/Post is a switch on each return; a return's own sends are off until Enable Send, then a return may feed another return, or itself. The engine must plan and play them, with delay compensation across them; step 6 is not closed until it does |
| Sends, pre/post fader | both | P0 | ✅ | ADR-0203 d3. A new send starts where Live's does (fully down; measured, AWAITING). No "default send level" setting. **ADI's addition, first-class (sends-choice-4): a send into a track that is not a return, and a pan on a send**, as Cubase and Bitwig, made from the send slot; a converted project holding such sends plays as written |
| **Sidechain and track-to-track tap points**: Pre FX, Post FX, Post Mixer, as Live; only Post Mixer follows fader, mute and solo | Ableton | P1 | ✅ | ADR-0203 d3. No key reaches a device on main yet; the taps share one vocabulary and one format home (win's placement, M0); keys into devices at P1 (DEV-05, MX-24) |
| **Solo as Live**: Solo in Place keeps a soloed track's returns; Solo/Cue switch, Cue Out and Cue Volume; the metronome to Cue Out | Ableton | P1 | ✅ | ADR-0203 d3, d9. Solo defeat (Cubase), Solo in front and a dedicated solo bus (REAPER) stay as options that do nothing until switched on |
| **Split Stereo Pan Mode**: two sliders place left and right separately | Ableton | P1 | ✅ | ADR-0203 d9, with the mixer screen. Width and the two phase switches stay in Utility, as Live |
| Sidechain routing | both | P1 | ✅ | `routing.kind='sidechain'` |
| ~~VCA faders~~ **Loudness Drive, the "VCA trick" as one control**: scales every track's level into the whole clipper cascade (tracks, buses, master) together, so the mix is auditioned and exported at any loudness target without altering the balance | neither (CTZ's VCA trick) | P1 | ✅ | ADR-0203 d14 (D-04 c). **No VCA fader tracks**: Cubase-style VCA faders are not wanted (A3-14). The format's VCA group (`kind='vca'`, `mixer_strip.vca_group_id`, ADR-0077) and the pre-FX input gain are its mechanism. Pairs with export LUFS targeting. P1 is win's placement, to strike if wrong. Built as one automatable gain over the leaf tracks' input gain, engaging nothing: the cascade is whatever clippers and limiters the user places, his own plug-ins included, until the unified feature (the ruling of 5 November; win's placement, to strike if wrong) |
| Direct Routing (multiple simultaneous outs) | Cubase | P2 | ✅ | falls out of `routing` being a table |
| Up to 64 buses per node; no cable UI | REAPER (engine), Ableton (UI) | P2 | ✅ | replaces ADR-0056's two buses; routing stays Ableton's menus and auto-grouping (ADR-0113) |
| System-audio (loopback) input on any track | neither | P1 | — | WASAPI loopback, Core Audio process taps; a resampler with declared latency (ADR-0106) |
| ADI virtual audio device out (master or any bus as an OS input) | REAPER (ReaRoute) | P2 | — | an OS driver: BlackHole fork on macOS; on Windows our own `sysvad`-based kernel driver (sysvad is MS-PL, fetched at build time, never vendored; the ruling on shipping MS-PL-derived code is the director's, ADR-0120) signed for free through SignPath Foundation, the route Virtual-Audio-Driver has used since 2025; bundling VB-CABLE was proposed and rejected (ADR-0106, ADR-0117, ADR-0118). Build workflow: `driver-build.yml` |
| Track freeze / bounce in place | both | P1 | ✅ | `tracks.frozen`, `freeze_media_id`. ADR-0203 d16: freeze records the whole chain's output; a frozen or flattened render is placed with Warp off, so it nulls against its source (Live places it with Warp on; the director's deviation) |
| **Bounce to New Track** (Live's command) and Bounce in Place | Ableton | P1 | — | ADR-0203 d16 (D-05). Bounce prompts by default, with "don't show this again" (the director's deviation, ADR-0203 d11) |
| **Freeze All Channels** (every sub-group and channel inside a group rendered separately, so sidechains, sends and single-track solo keep working) and **Freeze Group** (one render, effects baked in, a warning that the children's sidechains and sends are muted until unfrozen); fader and pan stay live on both | neither (Live 12's group freeze is experimental, behind Options.txt) | P1 | ✅ | ADR-0203 d16. Freeze tail 4 s (`devices.freezeTailSeconds`). Track freeze and Freeze Group built; Freeze All Channels waits on the tap placement (TM-FC-04) |
| Control Room (separate monitor path, cue mixes, talkback) | Cubase | P3 | 🔶 | `routing.kind='cue'` reserved; no monitor-section model |
| Crossfader, DJ-style mixing | Ableton | P2 | 🔶 | needs a master-section table. ADR-0203 d10: P2, arriving with Session View, as in Live (curves, A/B assign per track, mappable) |
| ~~Channel strip (gate/comp/EQ built in)~~ | Cubase | **no** | — | **Struck (ADR-0203 d14):** the director did not ask for a channel strip; no compressor, no gate on a channel. (ADR-0204 d1's exception, the EQ built into every channel, was withdrawn by the director on 5 November.)
| ~~**ADI-Q and ADI-L built into every channel and group, present but off**: the director's Pro-Q 4 and Pro-L 2 behaviour clones, costing nothing until touched (a switched-off device is not calculated; a flat band is unity), switching on without a click or a timing jump; **one window shows every channel's EQ and limiter** (the Mix View's STACK tab, ADR-0209 d11, P1); EQ Match lives in ADI-Q; the DJ Filter shares its cores; the per-channel ADI-L instances are the Loudness Drive's cascade~~ | neither (FabFilter's "show all instances" as the model) | **withdrawn** | — | Withdrawn by the director on 5 November. His plug-ins load as ordinary VST3 and CLAP plug-ins (DEV-26). When all are finished and he sends his list, their source becomes one unified built-in feature with a device-like window, reached from the track and from the Mix View; it never hosts the VST3. ~~Its design waits for the list.~~ His list came in on 12 November and the design started (ADR-0236 d1); the functions are ruled in ADR-0237, in the rows below. (For the record: ADR-0204 d1 replaced the ZL-based Dynamic EQ, retired. What the channels have instead: the summing dial, the Loudness Drive, Auto Gain Stage, the strip's small scope) |
| ~~**A third present-but-off slot on every channel and group, the sidechain slot** (RMSC, ADI Spacer, ADI Fuser): its DSP costs nothing while off; drawn dimmed, one tap per visible row, until a click or a drag in the Mix View wakes it with a 5 ms ramp; a Delta toggle on every slot~~ | neither | **withdrawn** | 🔶 | Withdrawn on 5 November with the slots (N16). The sidechain itself is Live's (DEV-05, MX-24). ~~What a Kick button engages waits for his list.~~ His list came on 12 November (ADR-0236 d1); a function keyed from the kick, the EQ's unmasking, is enabled and routed in the Mix View (ADR-0237 d2, d3). (For the record: ADR-0209 d1, d3, d11) |
| **The Mix View's functions**: the EQ (ADI-Q), which also carries the unmasking (ADI-FUSE); the compressor (ADI-C), the de-esser (ADI-DS) and the gate (ADI-G), each with a design of its own; the limiter (ADI-L), with the clipper (ADI-Clip) as one of its modes. **One of each on a channel**; a second EQ is an ordinary plug-in | neither | P1, with the Mix View (win's placement, to strike if wrong) | — | ADR-0237 d1, d2; DF-C5 (the operation is still to refuse a second one); DF-M28 (the compressor, gate and de-esser). Written from the source of his plug-ins, never hosting their VST3 (ADR-0212, ADR-0236 d1). They are for broad changes across all channels at once, easy routing and the AI assistant's work across channels |
| **Added and removed like Live devices**: nothing is on a new track; a function is added from the Mix View or the device area's add control, starts at its reference's defaults, and Undo brings back one that was removed. By default it sits after the track's devices and before the fader, and each can be moved among the devices | neither | P1, with the Mix View | — | ADR-0237 d3; ADR-0269 d3; ADR-0272 d7: they stay ordinary devices, no second chain. A function that needs a second input (the EQ's unmasking keyed from the kick) is enabled and routed in the Mix View |
| **Presets at two levels**: each function's own, and a channel's whole set; loading a set replaces the channel's functions in one step of Undo | neither | P1, with the Mix View | — | ADR-0237 d4; ADR-0240 d3; DF-M23 |
| **One change across many channels** in the Mix View (the VCA trick, clip-to-zero) | neither | P1, with the Mix View | — | ADR-0237 d1. Relative (ADR-0275 d5, closing ADR-0240 d4's open point): each channel moves by the same amount, so the balance is kept; win's reading, his to strike: a value typed in sets that value on every selected channel |
| **Analysers and visualisers outside the chain**: boxed in the Info box, and on a page of their own in the Mix View with a master view and a compare view; **nothing unseen costs CPU** | neither | P1, with the Mix View | — | ADR-0237 d5, d6; ADR-0244 d18 (the Analysers page). Never a device-area tab. Hidden, they feed no taps and run no workers |
| **Hovering a function's tab** shows its information, latency included, in the Info box; then the box returns to the analysers | neither | P1, with the Mix View | — | ADR-0237 d7 |
| **A Mix View row** shows the track's devices without modulation, folded as a double-click folds a Live device: each name and its on/off switch | neither | P1, with the Mix View | — | ADR-0237 d8; ADR-0244 d12 |
| **The analyser window**: follows the channel you are on and is its full analyser suite; from it the Mix View opens on the same channel | neither | P1, with the Mix View | — | ADR-0237 d9; DF-M25. Whether separate standalone apps are also wanted is for the Mix View seat to confirm with him |
| **Anchor roles** ★ Kick, ★ Bass, ★ Vocal, ★ Reference, and the **CTZ hierarchy as a bundled template**: Master → PreMaster → Kick Bass & Percussions [Kick & Bass, Percussions], FX, Instruments; the CTZ navigator in the Mix View's header | neither | P1 ★ Reference; P2 the other roles, the template and the navigator | 🔶 | ADR-0209 d2, d10, d11; Live's default Set stays the default; roles live in a side table, `track_roles`, schema minor 1.20 on its own (ADR-0209 Q8's column corrected: a minor cannot add a column, ADR-0144 d3) |
| **Quick Kick Sidechain**: one [⚡ Kick] button on every row and strip and a draggable pill; wires the compensated edge from ★ Kick, Pre FX by default; drag track A onto B for any other key; ~~what the button engages or inserts waits for his list~~ his list came on 12 November (ADR-0236 d1), and a function keyed from the kick, the EQ's unmasking, is enabled and routed in the Mix View (ADR-0237 d2, d3) | neither | P2 | 🔶 | ADR-0209 d3, d11; ADR-0058's sidechain edge, ADR-0203 d3's taps |
| **The ★ Reference track**: on the timeline, Warp off, hidden by the default project filter with a [👁 Reference Track] toggle, mirrored in the Mix View; exclusive playback with the Master bypassed, straight to the monitor and Cue Out, a 5 ms swap; Shift+R and [REF]: a tap latches, a hold is momentary, Alt+hold auditions a spot; LUFS match | neither | P1; the Bluprint matcher, the four-stem split and phone translation P2 | 🔶 | ADR-0209 d4, d9, d11; Ctrl+R stays Live's Rename and Ctrl+Shift+R its Export, so Shift+R (win's placement) |
| **The Mix View (F4)**: every channel in one window; until the unified feature, STACK lists each track's own devices (Q-B); docked in the centre or detached; the CTZ navigator; the tabs OVERVIEW (the analyser, SPAN parity; Bluprint's matcher), STACK (the instance list), SCOPE & PHASE (the Scope, s(M)exoscope parity; Fuser phase), SPECTROGRAM (the analyser's spectrogram, VISU parity), CTZ CASCADE; the Info View's switcher and the device strip's pinned analyser | neither | P1 the shell and STACK; P2 the other four tabs, the switcher, the pinned slot, Bluprint | 🔶 | ADR-0209 d5, d7, d11, d12, d13; `ui_view` carries the tab, the filter and the comparison pair |
| **A small live scope and spectrum in every channel strip**, drawn only while the strip is on screen; a click opens the big Scope or the analyser on that track | neither | P1 | — | ADR-0203 d14 (D-04 d), with the Scope (ADR-0167) |
| **Loudness meter (LUFS and true peak) on the master channel only**, and in the Scope, the analyser and the export dialog | both | P1 | — | ADR-0203 d14 (A3-24), with the mixer screen; not on every bus; on condition that it does not degrade performance |
| Mixer snapshots | Cubase | P2 | ✅ | `snapshots.kind='mixer'` |
| **Native analog group summing**: on a group, each child through a console's channel half, the sum through its buss half; 8 Airwindows console flavours, level-matched; drive as gain staging | neither | P1 | ✅ | Built (ADR-0174): `group_summing` (schema 1.7), `group.setSumming`, `group.setSummingFlavor`, `group.setSummingDrive`. The toggle, dial and flavour menu in the group header come with step 7. EveryConsole is dropped for a fault in its source; the eight flavours stand (ADR-0203 d14). **The master is summed too** (amends ADR-0173 d4; built), **and a real "Crosstalk" option is added at P2**, a new model, since none of the eight has one. A send is tapped before the console colouring |
| Per-channel delay compensation offset | both | P1 | ✅ | `mixer_strip.delay_samples`. **Plays** (ADR-0172): `mixer.setDelay`, either sign, ±1 s, as latency of the opposite sign, so delay compensation places it |
| **64-bit summing at every mix point** with 32-bit processing, as Live (the graph sums in float today, `Graph::accumulate`); **a Processing Precision switch on the Audio page, 32 (default) or 64-bit end to end**, as Cubase offers | Ableton (default), Cubase (the switch) | P0 the summing; P1 the switch | — | ADR-0205 d6, d10; ADR-0207 d2 (the director, 2026-10-25). The cancellation case of Live's Fact Sheet is the test; the sample type sits behind the `AudioIo`/`NodeIo` seam so the switch is one graph, not two engines |
| **CPU Load Meter and Performance Impact**: the control bar's meter (Average, Current, an overload warning) and six rectangles per track | Ableton | P1 | — | DEV-24, MX-28, under ADR-0203 d1; per-track impact from per-node timings |

## 3. Clips, editing and comping

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Clip loop window separate from placement | Ableton | P0 | ✅ | one object, not N repeats (SPEC §6.2) |
| Fades, crossfades, fade curves | both | P0 | ✅ | ADR-0203 d7: Live's fade handles on the clip at P0 (a length handle and a curve handle, one fade for all selected clips); Create Fade/Crossfade on Ctrl+Alt+F / Cmd+Option+F. No automatic fade on clip edges: Live's own switch starts off (the director's deviation). **Double-clicking a fade opens Cubase's fade editor, P2, an addition** |
| **Time-range selection** as Live's, and the cut, copy, delete and silence commands over a range | Ableton, Cubase | P0 selection, P1 commands | — | ADR-0203 d7 (A1-14). Ctrl+I / Cmd+I is Live's Insert Silence |
| **Video clips in the Arrangement and the Video Window, as Live** (Live 12 manual chapter 27: a movie on an audio track, the floating Video Window, full screen on a second monitor) | Ableton | P2 | ❌ | P2 stands by ADR-0207 d3 ("Live's video clips and Video Window stay at P2"). It was ruled for ~~the picture side of the ArtCraft bridge~~, which ADR-0234 cancelled (ADR-0206 d4); ADR-0234 did not cancel ADR-0207 d3. Put to the director on 29 November 2026; he answered that it stays at P2 (ADR-0275 d7). SPEC §12 item 5 lists video as not specified |
| Take lanes and comping | both | P1 | ✅ | `lanes`. Live 12's model: the main lane plays and take lanes are auditioned; a comp is copies on the main lane (ADR-0203 d1; SPEC §6.2 reworded; ADR-0037's Cubase wording superseded) |
| Linked / aliased clips (edit one, change all) | Cubase, FL Studio | P2 | ✅ | `clips.alias_of`. Cubase's *shared copies*; in FL every Playlist clip is an instance of its pattern. Live has none (this row said "both" until ADR-0160). **Stays P2** (ADR-0160). The engine plays no alias yet and reports one as a problem (ADR-0155). |
| **Make unique**: one linked clip becomes an independent copy | FL Studio, Cubase | P2 | ✅ | One op, `clip.makeUnique`: the source's content and settings are copied into the clip and `alias_of` is cleared; an audio clip keeps the same media file. Not a toggle: undo re-links, and `clip.setAlias` links again. Cubase: *Convert to Real Copy* (p. 272). FL's *Make unique as sample*, a new audio file, is `clip.consolidate`. FL's *Select all similar Clips* comes with it. **Ships with linked clips, never after them** (ADR-0160). |
| Track versions | Cubase | P2 | ✅ | `snapshots.kind='track_version'` |
| Ripple edit / insert-delete time | both | P1 | — | pure op, no schema needed; a visible switch: Off (Live's leave-gap, the default), Per track, All tracks (ED-07) |
| Warp / elastic audio | Ableton | P1 | ✅ | `audio_clips.warp_markers` (AWRP) |
| Hitpoints, slice to track | Cubase | P2 | ✅ | hitpoints are warp markers. One onset detector, cached per media file, serves hitpoints, slicing, Audio Alignment and the agent's `analyze.transients`; its filters are Cubase's Threshold, Intensity, Minimum Length and Beats (p. 637) (ADR-0176) |
| **Audio Alignment**: target clips' timing matched to a reference clip | Cubase | P2 | ✅ | The result is warp markers: one changeset of `audioClip.setWarpMarkers`, plus a split and a crossfade at a partial overlap; no schema change. The matching is a dynamic time-warping path over audio features, not transient-to-transient mapping, which fails on vocals and on takes with an extra note. Cubase's options (pp. 261–263): Match Words, Prefer Time Shifting (tries the scope's `bestOffset` first) and Alignment Precision; its bounce-first rules are not copied. **Needs warped playback first** (ADR-0061), which the engine does not have yet (ADR-0176) |
| AudioWarp quantise / groove from audio | Cubase | P2 | 🔶 | groove templates need a table |
| Groove pool | Ableton | P2 | ❌ | shared groove templates — no schema |
| VariAudio / pitch-time editing of vocals | Cubase | P1 | ❌ | per-segment pitch model; P1 by ADR-0241, no plan row yet |
| ARA2 (Melodyne, SpectraLayers) | Cubase | P3 | 🔶 | ARA state lives in `plugin_state`; doc model needed |
| **Consolidate** (Ctrl/Cmd+J) as Live's: audio rendered pre-effects into one clip with a compensating clip gain, MIDI clips merged with no render; **Paste Bounced Audio**; **Bounce Group in Place** and **Bounce Group to New Track** | Ableton | P1 | ✅ | TM-FC-02 with ED-06; ~~the consolidated clip's warp state is the director's (Q-H)~~ the new clip keeps what its pieces were, warped if they were warped and Warp off if not; every other render keeps Warp off (ADR-0276 d1, replacing ADR-0275 d1; answers Q-H); FL's `clip.consolidate` is this op |
| **Crop** a clip to its loop or the selection | Ableton | P1 | ✅ | ED-04; no file written |
| **Slip** a clip's content inside fixed edges (Ctrl+Shift-drag; Shift+Option on macOS), unwarped audio included as ADR-0115 d2's addition | Ableton + | P1 | ✅ | ED-05 |
| **Object snapping**: clips snap to other clips' edges, locators and signature changes | Ableton | P0 | — | ED-09; with the Arrangement's gestures (parity-7.3 row 27) |
| **Linked-Track Editing** (Live 12): one linked set per track; clip and take-lane edits mirrored in one transaction | Ableton | P2 | — | ED-08 |
| **Crossfades between takes** at comp seams, off by default | Cubase | P1 | ✅ | CT-05; the copies' own fades over their handles (the Dream, chapter 3) |
| **Offline processing on F7** (Cubase's Direct Offline Processing: a chain rendered onto a clip, re-editable, the source file untouched) | Cubase | P2 | 🔶 | ADR-0069, ADR-0203 d6; waits for `device_chains` to accept a clip owner and the M2-C-DOP readings (XC-36) |

## 4. MIDI and expression

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Piano roll, velocity, CC lanes | both | P0 | ✅ | `event_streams` |
| Layered editing: several clips and tracks in one note editor, one in focus | both | P2 | — | ADR-0047 d2, opt-in. Live 12's multi-clip editing and Focus Mode (§10.8.1: inactive clips' notes in gray); Cubase's Key Editor with several parts and an active part (p. 1142). Rendering and hit-testing only; no schema. |
| **Ghost-note focus switch** in layered editing | FL Studio, Live | P2 | — | Switch the editor to the clip and track that own a background note. **Parity gesture: a click on it**, as Live's Focus Mode does. FL's double right-click and X1 mouse button, from FL's own *Piano roll > Ghost notes*, are an optional binding in an FL-style mouse preset, because ADI's right-click opens the context menu, as Live's does. The context menu offers it too. Not ANOT's `ghost` flag (ADR-0160). |
| Quantise, groove, swing | both | P0 | ✅ | |
| Per-note probability | Ableton | P2 | ✅ | in the v1 note record |
| Per-note microtuning | neither, fully | P2 | ✅ | `tuning_cents` in the v1 note record |
| **Per-note expression / MPE** | both, partially | **P1** | ✅ | `note_expression` — first-class, SPEC §6.3.2 |
| **MPE+ (Haken), 14-bit Y and Z at 500 Hz** | neither | **P1** | ✅ | `ExpressionPoint.value` is f32, so bit depth was never the constraint. The binding constraint is ADR-0042's sub-block floor, which MUST NOT exceed `sample_rate/500` (ADR-0054). |
| **MPE out to plugins, VST3 and CLAP** | both, partially | **P1** | — | CLAP (ADR-0099): the dialect the plugin declares -- CLAP note expression, MIDI-MPE or MIDI. VST3 (ADR-0097): per plugin, VST3 note expression, MPE over MIDI on member channels, or plain MIDI with poly aftertouch. The controller's channel never reaches a plugin. Pitch, pressure and timbre measured by ear per route (ADR-0098, ADR-0100); a fixture VST3 exercises the IMidiMapping parameter path in CI. Surge XT reads MpeMidi, Serum 2 reads note expression, and `Auto` can only be right for one of them -- so the route choice must be remembered: decided, in an application registry per plugin and on the device row per project (ADR-0134 d7), not built yet. |
| **MIDI 2.0 in (UMP)**: 32-bit notes, per-note pitch, pressure and controllers from hardware | MIDI 2.0 | P2 | ✅ | ADR-0185 d2. Parsed into ADI's own events and `AEXP` per-note expression, so MPE channel rotation stops being the only route. Out: a CLAP whose note port declares MIDI 2.0 gets UMP (ADR-0099 left it unbuilt); a VST3 cannot, since JUCE 9.0.2's VST3 host has no UMP path (ADR-0073). In: JUCE 9.0.2's own UMP endpoints (`juce::universal_midi_packets::Endpoints`) on CoreMIDI, ALSA and Windows MIDI Services, with `JUCE_USE_WINDOWS_MIDI_SERVICES` switched on (ADR-0188 d7) |
| **MIDI-CI property exchange**: a controller discovers the DAW and labels itself from the track in focus | MIDI 2.0 | P3 | — | ADR-0185 d3: moved from WISH. It reads the one parameter feed (ADR-0181 d3), as the control API and OSCQuery do. JUCE runs MIDI-CI over MIDI 1.0 SysEx on plain ports, so it waits only on its priority (SRF-11) |
| **Hardware CV/Gate**: CV Out and CV In nodes in the modulation graph, for Eurorack | Bitwig | ADI 2 | — | **Deferred to ADI 2, unprioritized** (ADR-0188 d7): no settings and no calibration work until then. The design stays ADR-0185 d5's. Audio-rate and sample-accurate. Three safeguards: the user marks DC-coupled outputs; a CV channel is never the main or monitor output and never summed to the master, because DC can damage a speaker; a per-output calibration for 1 V/octave. The round trip is declared as latency. The Lynx E44's coupling is to be confirmed from its manual |
| Scale-aware / scale-locked editing, **every scale including Arabic and microtonal** | Ableton 12 + | **P1** | 🔶 | reads `key_map`; a 12-bit `scale_mask` cannot name a quarter tone, so `tuning_systems` + `tuning_degrees` + `key_map_degrees` child tables come first (ADR-0103, ADR-0117, gap 6). **In the format since 1.8** (ADR-0178), with `key_map_tunings` beside `key_map`; their ops come with the editing. Notation stays out. **ADR-0203 d7: Scale Mode exactly as Live 12 at P1, with the note editor; microtonal and custom tunings, a tuning per key change, P1 as well** |
| **Step input** exactly Live's (track armed, Preview on, hold notes, right arrow advances by the grid, left arrow deletes) | Ableton | P2 | — | ADR-0203 d7 (A2-05) |
| **Humanize** (note starts) and **Randomize** (velocity), exactly Live's two controls | Ableton | P2 | — | ADR-0203 d7 (A2-06) |
| **Pattern editor**: another view of a clip's ordinary notes; no change to the file | Bitwig-ish | P3 | ✅ | ADR-0203 d7 (A2-07) |
| Expression Maps (articulations) | Cubase | P3 | ❌ | needs its own schema; big win for orchestral |
| Logical Editor / Project Logical Editor | Cubase | P3 | — | query+transform over the model; no schema |
| Score editor / notation | Cubase | P3 | ❌ | engraving data is **not** derivable from MIDI |
| MIDI effects / devices in chain | both | P1 | ✅ | `devices` with `subtype='midi_effect'` |
| Capture MIDI (retroactive record), and the 30-second audio memory per armed or monitored input | Ableton; the audio half is ADI's | **P1** | — | runtime buffer, no schema. ADR-0203 d7 (A2-03): both P1; the audio memory is an addition (ADR-0132 d9) |

> **Why per-note expression is P1 and not P3.** A Continuum, Osmose or Seaboard
> produces continuous per-note pitch, pressure and timbre. Cubase VST Note
> Expression and Ableton MPE each model part of this and neither is a superset.
> Storing it as "MIDI channel tricks" discards the performance irreversibly, and
> no later version can recover it. This is the one place where being late is
> equivalent to being wrong.

## 5. Session View — P2, as a secondary window (ADR-0203 d10; it was "last")

ADR-0037 removed the clip-launching matrix; **ADR-0101 brings it back as a
secondary, undockable window** (F3, like Cubase's MixConsole), built after the
arrangement is finished and verified (ADR-0108). The same window carries a
Cubase-style MixConsole view with a toggle between the two.

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Session View, docked in the main window Ableton-style, detachable | Ableton | **P2** (ADR-0203 d10; was P3, last) | ❌ | `scenes`, `clip_slots` return as whole new tables in a schema minor when Session View starts, with an essential row so older readers warn (TM-SV-02, amending ADR-0117 §2's wording), mirroring Live's shape: a scene list, one slot per track per scene, launch settings on the clip (ADR-0101, ADR-0117); the 14 ops return with the UI *[26 December: the tables are schema 1.25, a finished step on `claude-work/schema-1.25-session` (ADR-0318 d12). The window is not built.]* *[29 December 2026, the lead's answer: until the window comes, an agent may not send any Session View op (22 of them, OPS.md §9.13), and scenes stay out of the text projection. The window's own commands keep using them.]* |
| MixConsole view toggled inside it, with its button | Cubase | **P2**, with the Session window (ADR-0203 d10; ADR-0273 d23; was P3, last) | ✅ | same strips, reparented; one `TrackOrderModel` (ADR-0063) |
| Live performance | — | ~~ADI Live app~~ dropped | — | **Dropped by ADR-0190:** live performance is ADI's own Session view, docked and detachable (ADR-0101, ADR-0117), as in Ableton. The suite is ADI and ADiJ (ADR-0133, ADR-0188 d1, ADR-0190). ADiJ runs on ADI's engine; Mixxx is a reference, never forked (ADR-0188 d8) |

ADI is still an arrangement-first DAW: the timeline is the default screen and the
first thing built, and what it takes from Cubase is **arrangement and
audio-editing depth**. Sketching has to be earned on the timeline *first*; the
Session window is the last step, not a way around that.

## 6. Devices, racks and plugins

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| VST3 hosting | — | P0 | ✅ | `plugin_state.stream_role` |
| CLAP hosting | — | **P0, mandated** | ✅ | same. **JUCE has no CLAP host**, so this is our code (ADR-0041). Level with VST3 and sequenced after it — CLAP's `PARAM_MOD` is ADR-0046's rule expressed in a plugin API, so the modulation architecture depends on it (ADR-0052). Audited against the pinned headers (linux, #72): activation bounds, the start result, the host's rescan query, pre-activation flushes and the main-thread latency rule corrected (ADR-0123); the active-state port scan is mac's. |
| LV2 (Linux) | — | P2 | ✅ | same |
| ~~AU / AUv3 (macOS)~~ | — | **no** | ✅ | **Ruled out** (ADR-0041). Not the hosting wrapper — JUCE ships one — but the registry-based discovery, `auval`, a third stream role and a macOS-only bug class around it. |
| ~~VST2~~ | — | **no** | ✅ | **Ruled out** (ADR-0015): SDK unobtainable for years, and its terms were never GPL-compatible. Not recoverable. |
| *Unhosted formats still open as placeholders* | — | **P0** | ✅ | `plugin_refs.format` still admits `au`, `auv3`, `vst2`. We do not host them; the format must still be able to say one was **there**, or a converter silently drops devices (ADR-0011, ADR-0041). |
| **Missing-plugin preservation** | both | **P0** | ✅ | SPEC §7.1 — non-negotiable. Live in the session: a plugin that will not load stands in as a placeholder carrying its parameter mirror and its state bytes, bypassed, in its place in the chain (ADR-0122 d4, d5) |
| **A project, live: the session runtime** | — | **P0** | ✅ | `engine::Session` (ADR-0122): a `.adi` read, its device rows resolved through an injected loader, the graph published to the device callback. The rows place devices — an edit re-read follows `ord` on the same instances; a removed device retires rather than dies, and an undo finds it waiting. Sources (a clip reader, a tone) inject like devices. Headless, all seven ABIs; JUCE supplies only the callback and the loader. Racks are skipped and named until ADR-0060's node exists. `adi_play` (`src/juce/play.cpp`) proves it through a real device: a project with the fixture VST3 and a real CLAP, a tone through the CLAP at the level it went in, a 512 → 2048 block-size change mid-run on the same instances. |
| **Plugin parameter edits inside the plugin's window are ops** (global Ctrl-Z) | neither | **P0** | ✅ | one gesture, one op; chunk snapshots for what is not a parameter (ADR-0110, amends ADR-0038). Built: the capture layer (linux, #70) and the glue `engine::ParamOps` (ADR-0124) — CLAP output events and JUCE's VST3 listener in, `device.setParam` out, undo back through the plugin with the echo swallowed; the first edit of a parameter writes where it started. Proved on a real VST3 through JUCE (the fixture's in-window drag is one op; ADR-0141). A preset picked in the plugin's own browser is one `device.loadState`, VST3 and CLAP, and the state round-trips through the project (ADR-0142). |
| Racks: instrument / effect / drum | Ableton | P1 instrument and effect racks (ADR-0249 d3); P2 the Drum Rack | ✅ | `device_chains` with key/vel/chain zones |
| Macros with per-target range and **multi-breakpoint curve**, several mappings per target, per-macro enable | Ableton + | P1 (ADR-0249 d3) | 🔶 | `macros`, `macro_mappings`; `curve` becomes a breakpoint BLOB (ADR-0114). ADR-0203 d15 (D-06): adi_multimapper natively; several macros on one parameter sum in the parameter's own unit up to a ceiling and a floor; Live's Min/Max is the simplest case; the director supplies the device file so the sum is matched exactly |
| Cross-track modulation and macro targets | Bitwig | P1 (ADR-0249 d3) | 🔶 | arrives with the modulation schema (ADR-0114, ADR-0046) |
| A Pd device with a second, floating view (the analyser) | neither | P2 | — | published arrays in the device contract (ADR-0116) |
| **The analyser's multi-track overlay**: tick tracks in its big window to superimpose their spectra, before or after their devices, in their track colours, with masking highlighted | neither | P2 | — | ADR-0195 d5. Drawn by the analyser's C++ view from engine taps, `track.<id>.spectrum.pre` / `.post`; only ticked tracks are analysed, on a worker. Masking uses `analyze.masking`'s measure. The Mix View seat's, which owns the analysers (ADR-0236 d3, ADR-0237 d5); it was mac's analyser session until mac was retired (ADR-0202) |
| **`.amxd` translator** with a pre-flight scan: Max for Live devices into ADI Pd | neither | P2 | — | An allowlist scan first. If every box is in the translation table, the device converts automatically, with Max's right-to-left order made explicit. If not, nothing is written, and a dialog hands over the JSON and a prompt for an AI. Whatever comes back passes a second, vanilla-only scan. Needs the device contract (DEVICE-CONTRACT-PANEL §6). |
| Plugin delay compensation | both | P0 | ✅ | `devices.latency_samples`. Reported in samples and **excludes** the device buffer — ADR-0042. |
| **Plug-in scanner out of process, always**; plug-ins run in-process at runtime | both | P1 | — | ADR-0203 d8 (D-03, A6-37): approved R-17, not built (the scan runs in process today); no switch |
| **Multi-threaded graph processing** | both | P1 | — | ADR-0203 d8 (A7-06), ADR-0102 d4 |
| **Stem separation built in**, offline, four stems as Live 12, a model in its own process; the 4-stem model ships in the installer (~100 MB), 6-stem and high-quality models as downloads; a named service (local or cloud) instead, for N stems or other models | Ableton 12 | P1 | — | ADR-0203 d8 (A7-12, A2-17); amends ADR-0064 d4 for stem separation only; PLAN AGT-10; on the CPU only, with a drum-kit model and voice isolation as further optional downloads (ADR-0254 d11) |
| **Automatic gain-match for any plug-in**, as the Airwindows suites do per device | neither | P2 | 🔶 | ADR-0203 d8 (A4-14); needs a per-device flag; PLAN MX-39, with a Match Output Gain commit (ADR-0254 d23) |
| 2048–4096-sample blocks, tested | — | **P0** | — | runtime. Dense chains, not low-latency tracking (ADR-0042). **4096 is the cap on every platform** and the granted size is the only one that exists (ADR-0049). |
| Sub-block automation and MIDI accuracy | both | **P0** | ✅ | runtime. At 8192 a block is 171 ms; per-block updates would step audibly. The price of the row above (ADR-0042). |
| Change block size without reloading | both | **P0** | — | runtime. At 8192 overdubbing is impossible, so moving between sizes mid-session is not optional (ADR-0042). **Built at the engine** (ADR-0122 d6): `Session::prepare` at a new size rebuilds the graph on the same instances, tested at every size from 32 to 4096; a same-format restart is a no-op. |
| VST3 silence flags + tail-aware suspension | — | **P0** | ✅ | runtime; `devices.always_process` opts out (ADR-0043) |
| Host-side modulation to any VST3 parameter | Bitwig | P1 | — | routing persists, output never does (ADR-0046) |
| ~~Plugin sandboxing (crash isolation)~~ | Cubase | **no** | — | **Rejected** (ADR-0047). Not for IPC cost — that amortises over a 171 ms block and is cheapest here — but for latency and complexity. Affordable because a crash loses one gesture, not the session (ADR-0001; interrupted audio and MIDI takes recover at next launch under SC-250 and SC-680). |
| ~~Dedicated Inspector panel~~ | Cubase | **no** | — | **Rejected** (ADR-0047). Mixer strip, device chain and detail editor must carry every property between step 7 and step 9, and must be keyboard-reachable. |

### Live's devices, cloned (ADR-0169)

Behaviour from the Live 12 manual (`reference/DOCS`, chapters 28–32). The names
are Live's, the special ones too (ADR-0318 d7), except the two the director chose
himself: OneShot for Simpler (ADR-0169 d5) and EQ for EQ Eight (ADR-0267 d4).
Every one is a native device in the graph,
for the transport, the tempo map, the groove pool and the track's scale
(`key_map`). Randomness is Live's by default (each pass may differ); a visible switch on the device keeps a result, so a render repeats exactly when asked (ADR-0203 d7).

| Device | Kind | P | Fmt | Notes |
|---|---|---|---|---|
| Arpeggiator | MIDI effect | P1 | ✅ | Styles, including Play Order, Chord Trigger and three random styles; Hold; Offset; Groove; Rate in ms or synced; Distance and Steps, in semitones or scale degrees; Gate; Retrigger (off, note, beat) with Interval; Repeats; velocity decay to a target |
| Chord | MIDI effect | P1 | ✅ | Six shifts of ±36 st with Learn; per-note velocity or chance; Strum up to 400 ms with Tension and Crescendo; per-note events to the generated notes |
| Scale | MIDI effect | P1 | ✅ | A 13×13 note matrix, base and scale or the track's own, Transpose ±36, Fold, Lowest and Range |
| Pitch | MIDI effect | P1 | ✅ | ±128 st or ±30 degrees, step buttons, Lowest and Range with Block, Fold or Limit |
| Velocity | MIDI effect | P1 | ✅ | A curve with Drive and Compand; output range; Clip, Gate or Fixed; Random; note-on, note-off or both |
| Note Length | MIDI effect | P1 | ✅ | Trigger on note on or note off; Gate and Length in ms or synced; Latch; release velocity, Decay and Key Scale |
| Random | MIDI effect | P1 | ✅ | Chance, Choices × Interval, Random or Alt (round robin), Add, Sub or Bi, scale-aware |
| CC Control | MIDI effect | P2 | ✅ | Mod wheel, pitch bend, pressure, a switch and twelve assignable controls, Learn and Send |
| Note Echo, MPE Control, Expression Control, MIDI Monitor | MIDI effect | P2 | ✅ | Live Suite's Max for Live MIDI effects, as native devices |
| Envelope MIDI, Shaper MIDI | modulator | P2 | 🔶 | They map to any parameter, so they wait for the modulation architecture (ADR-0046, ADR-0052) |
| **Utility** | audio effect | P1 | ✅ | Phase L and R; channel mode; Width and Mid/Side; Mono; Bass Mono 50–500 Hz with audition; Gain −∞ to +35 dB; Balance; Mute; DC filter |
| **OneShot** (Live's Simpler) | instrument | P1 | ✅ | Classic, 1-Shot and Slice; Start, Loop, Length and Fade; warp; filter; LFO; envelope; voices; the Controls tab |
| **Sampler** | instrument | P2 | ✅ | OneShot's engine plus multisample zones (key, velocity, sample select), loops with crossfade, a modulation oscillator, modulation, MIDI routing and MPE |
| **Redux** | audio effect | P2 | ✅ | Rate with Jitter; pre and post filters; Bits with Shape; DC Shift; Dry/Wet Sources (ADR-0187 d3): Bespoke's `BitcrushEffect` (GPL-3.0), Airwindows DeRez (MIT, already in `third_party`), the p0p bitcrusher (GPL-3.0); none has jitter, which is ours to write. |
| **Shifter** | audio effect | P2 | ✅ | Pitch, Freq and Ring modes; Spread and Wide; a synced delay with Feedback and Tone; an LFO with ten shapes; an envelope follower Sources (ADR-0187 d3): Freq and Ring from Surge's Frequency Shifter and Ring Modulator (GPL-3.0), Speechrezz FrequencyShifter (MIT) or Pd's `hilbert~`; Pitch from ADR-0176 d8's candidates. |
| **Overdrive** | audio effect | P2 | — | ADR-0187 d3. A band-pass before a waveshaper (BYOD's, GPL-3.0), a low-pass tone stage after it, and an envelope follower on a VCA for Dynamics; Dry/Wet. In Pd: `env~` (RMS in dB, ADR-0096) and `*~` |
| Live 12's MIDI Tools (Transform and Generate) | clip ops | P2 | — | Not devices: clip-editing tools (manual chapter 11). **Ruled (ADR-0203 d7): built as Live has them, at P2** |
| **Random MIDI effects repeat on demand**: Live's behaviour by default (each pass may differ), plus a visible switch on Random, Chord's Chance and Velocity's Random that keeps the result | neither | P1, with the devices | ✅ | ADR-0203 d7 (A2-12): a stored seed per device |
| **Auto Filter** (Live's, ten types, DJ among them) | Ableton | P2 | ✅ | ADR-0203 d8 (A4-19): built; the row it owed |
| **DJ Filter device**: a clone of the filter knob on a DJ controller, with rekordbox's kind of filter settings, the curve changeable a little; on Auto Filter's filter cores, a pure bypass at centre (the channel EQ's cores were withdrawn with the slots on 5 November) | neither | P2 | ✅ | ADR-0203 d8, the director's addition for the DAW; rekordbox's options are read before it is specified. ADiJ's own DJ filter stays §10.5's |

## 7. Automation

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Track and device automation | both | P0 | ✅ | `automation_lanes`. **Track lanes play** (ADR-0164): volume, pan and mute, read by the strip every 32 samples at the playhead, with Live's override and Re-Enable (ADR-0162). **Device lanes play in the engine** (ADR-0165): normalized `ParamValue` events on ADR-0054's grid and at every point, on their own segments, with the same override. Real plug-ins hear them once the device host translates them, which is mac's (VST3 `IParameterChanges`, CLAP plain values). |
| Clip envelopes / clip modulation | Ableton | P1 | ✅ | `automation_data.clip_id` |
| Event volume curves drawn on the clip (Cubase 14) | Cubase | P1 | ✅ | a clip-scoped gain lane rendered on the event (ADR-0115) |
| Automation modes: touch/latch/cross/overwrite/trim | Cubase | P2 | ✅ | `tracks.automation_mode`. ADR-0203 d7: Live's Automation Arm is the default; Cubase's modes are a visible addition |
| **Automation shapes, exactly Live's set**: sine, triangle, sawtooth, inverse sawtooth, square, the two sets of ramps, the ADSR | Ableton | P1 | ✅ | ADR-0203 d7 (A3-06) |
| **MIDI Learn on every automation lane header**: arm (amber), turn a knob, bound (cyan) | Ableton, Bitwig | P2 | ✅ | ADR-0195 d3. One `controller.bind` op (new; `controller_maps` exists), one undo. Relative or absolute detected from the stream; the Master Focus Dial's own control is never learnable; no modal overlay. Built with step 7's lane headers |
| Curved automation segments | both | P1 | ✅ | `curve` + `tension` per point |
| Automation in real units, not just normalized | neither | P1 | ✅ | `value_domain='real'` — SPEC §6.3.3 |
| **Lock Envelopes** (the Options menu and the control bar; off by default): with it off, clip moves and range commands carry the track's automation | Ableton | P1 | ✅ | AU-05; one switch, read by the engine's planner |

## 8. Recording and audio

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Multi-track audio + MIDI record | both | P0 | ✅ | |
| Loop record to take lanes | both | P1 | ✅ | |
| Input monitoring modes | both | P0 | ✅ | `tracks.monitor_mode` |
| Media pool with content addressing | Cubase-ish | P1 | ✅ | BLAKE3, SPEC §10.1 |
| ~~Collect & Embed~~ **Collect and Export to ZIP** | both | P1 | ✅ | media is never embedded (ADR-0127); `media_blobs` and `media_files.embedded` retired and locked in schema 1.1, removed at 2.0 (ADR-0136); SPEC §10.4 |
| Missing-file relink by content hash | neither | P1 | ✅ | SPEC §10.2 |
| Stem / batch / queued export | Cubase | **P1** (ADR-0205 d5, win's placement; the matrix's grid UI stays P2) | — | runtime. ADR-0203 d14 (D-07): **the render matrix**, a grid of sources (tracks, groups, master) against regions whose ticked cells fill the same queue (ADR-0071), beside the form and the AI; REAPER-style abilities, Cubase-style design, P2 |
| **An album made of several songs**, each its own project, placed on one album timeline | neither | P2 | — | ADR-0275 d10: a later addition, a sheet first (ADR-0243). The Export page's album cuts one song at its locators (ADR-0273 d10) |
| **The Export page: Cubase's Export Audio Mixdown and REAPER's Render in one page, laid out better, with the AI filling the form** — channel batch export, cycle-marker and region batches, Effects Inside/Outside/Dry, the naming scheme editor and wildcards, the queue (add/update/remove/start), format presets, split channels, BWF/iXML/marker chunks, RF64, After Export (new project / audio track / pool), realtime export; REAPER's region render matrix, stems pre-fader, multichannel files, normalize to LUFS-I/RMS-I/true peak with a brickwall per file or together, 2nd pass for tails, dither, render presets, the batch converter, silently incremented names, open folder, add rendered items; normalising is a choice, never the default | Cubase + REAPER | P1 queue, batch and stems; P2 the grid, cycle-marker batch, After Export, batch converter | — | ADR-0205 d9 (the director: "our export page with REAPER and Cubase abilities, better laid out, with automatic and AI functions"); ADR-0071 d1, d3: everything is a property of a job, the AI fills the form, the user presses render |
| **Visual Story Director and the `.adiviz` telemetry bundle**: natural-language visual rules bound to buses, stems and channels on the Export page; the agent writes a story arc and ~8-second scene scripts; the offline pass writes per-frame DSP telemetry (three tiers, two video-generation modes) into sharded scene files beside the stems | neither | P2 | — | **ADR-0205, the director's specification approved as written: `docs/EXPORT-VISUAL-STORY.md`.** Reads the strips' taps (ADR-0175) inside the export job's pass (ADR-0071); stems and telemetry come out of one pass
| **OTIO and AAF import and export** (OpenTimelineIO; AAF Edit Protocol with embedded or separate WAV/AIFF and handles): structure, clips with source offsets, markers, clip gain and keyframes → event volume (ADR-0115), media by hash; OMF read later | Cubase (the industry's handoff; FilmCraft exports and imports both) | P2 (OMF read P3) | — | ADR-0206 d4, d5; extends ADR-0127 d7 and README commitment 7. Useful without any bridge; `.fcproj` and `.scraft` are never read or written |
| **Export LUFS targeting**, retaining "0 dB peak"; default no normalising, as Live's export dialog | neither | P1 | — | ADR-0203 d14 (D-04 a): −14 LUFS / −1 dB true peak as the editable defaults on the Settings Export page; a property of each export job |
| **Live's "Reduced Latency When Monitoring"** switch, and the 10 ms recording threshold (R-12) off by default | Ableton | P1 | — | ADR-0203 d4 (A7-15). Live's Delay Compensation on/off switch too (Options menu); Track Delay unavailable while it is off |
| **Save As** (a new `.adi`, carry on in it; Ctrl+Shift+S) and **Save a Copy**; **Collect All and Save** as the plain command, the ZIP export beside it | Ableton | P1 | — | ADR-0203 d6 (B5-25, the reach-back of 2026-10-05). Ctrl+S is Take Snapshot (ADR-0203 d13) |
| **Save as Default Audio/MIDI Track** | Ableton | P2 | — | ADR-0203 d11: replaces the "New track" settings page, which is dropped |
| **Every file type the director asked for imports and converts**, AAC and M4A included | both | P1 | — | ADR-0203 d18 (B2-11). Sound Designer II P3. A file may play before its decoding has finished, as Live |

## 9. Session and workspace

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Restore zoom, scroll, selection, playhead | partially | P1 | ✅ | `ui_view`, `session_state` |
| Restore plugin windows *with monitor identity* | neither, well | P1 | ✅ | `window_state` — SPEC §8.4 |
| **One installer with tiers**: base DAW · + tools · + ADI plug-ins · + local AI features · + the AI features on another PC or server | neither | P1 | — | ADR-0204 d2, the director's end goal; Windows first, macOS and Linux immediately after (ADR-0203 d23); "portability first" (ADR-0109) is the agents' means to it |
| **Cancelled (ADR-0234).** ~~The ArtCraft bridge~~ (FilmCraft, SoundCraft): attach to a running Craft app over its loopback control channel; **Send to ADI** (its AAF or OTIO plus media through ADI's converters, a link row per clip with the remote's ticks verbatim); **Return to FilmCraft** as an After Export action (the render written over the files its linked clips reference, then `media.refreshChanged`); **ADI as transport master** (`ui.playback`, `playhead.set` at frame resolution) | neither (Adobe's Dynamic Link is the idea) | P2 | 🔶 | ADR-0206 d1, d4: a client of ADI's own control API (ADR-0181 d2) on one side and the Craft app's channel on the other; ADI's core knows no Craft app. **P3 until storytold adds a push channel:** ADI following FilmCraft (poll-only, MTC-class), sample-locked sync, merging into an existing FilmCraft sequence (ADR-0206 d5). Design: `docs/INTEROP-ARTCRAFT.md` |
| **Persistent undo across restarts** | neither | P1 | ✅ | `ops` |
| **Branching undo tree** | neither | P2 | ✅ | `op_branches` |
| Project-scoped controller maps | partially | P2 | ✅ | `controller_maps` |
| **External control surfaces, the Stream Deck + XL first**: dials, keys and touch strips with feedback | Bitwig, Live | P2 | ✅ | ADR-0181. A relative tick resolves to a value at the input and a turn coalesces into one absolute `device.setParam`; the log never holds deltas, because a clamped delta has no inverse. A surface is a client of the loopback control API (ADR-0039): paired once, an `Origin` check, an allow-list of ops applied at once as the user's own (`actor_detail = surface:<name>`). Mackie, HUI and OSC go through `controller_maps`. The Elgato plug-in is not built now. **Acceleration:** ticks under 30 ms apart multiply the step by 4^((30 − Δt)/30), at most 4×. **Follow or pin:** the page follows the selection unless the surface's Pin key locks it to a device or channel. **Contention:** last touched wins; a non-owning absolute control catches up by Takeover Mode (ADR-0188 d4). **Reference, not a base:** the director's Studio OS plug-in (`tools/elgato_stream_deck_plugins/adi_studio_os`), built for Ableton and Rekordbox on the same 36 keys and 6 dials as the + XL. ADI's plug-in is new; what carries over: **Its navigation:** a stack of screens whose root cannot be popped, so Back always ends at home (`js/core/nav.js`). **Its timing lesson:** the plug-in's hidden page throttles its own timers (a 500 ms long-press measured 1187 ms), so real delays run in a Worker (`js/core/timing.js`). **Its tempo-delay calculator:** 60000/BPM, times 4/denominator, dotted x3/2, triplet x2/3, kept as exact fractions until they are shown (`js/modules/console.js`). ADI's reads the tempo map instead of a typed BPM. **Its local WebSocket service** (`service/ws-server.js`, 127.0.0.1) has the shape of ADR-0181's client, but it has no `Origin` check, which ADR-0181 requires. **The per-plug-in VST controllers** (`adi_ableton_vst_controller`, copied into Studio OS's `js/ableton/`) are a reference in the same way: they drive plug-ins through Ableton today, and ADI's will drive them through adi-daw, over the control API and the parameter feed. They are not refined yet; the best-working are the two Analog Obsession ones, dBComp and Indeq (`docs/DBCOMP.md`, `docs/INDEQ.md`). |
| **One parameter feed** for the UI and every surface: name, stored and playing value, the plug-in's text, the automation state | neither | P1 | — | ADR-0181 d3. Built with step 7's UI on the one UI clock; the audio thread publishes into lock-free slots and never calls an observer |
| **The device strip grows taller than Live's, never shorter** | neither | P1 | — | ADR-0184: a dated departure from Live (ADR-0108), whose Clip View grows and whose Device View does not. The floor is Live's default device area, 169 logical pixels by the director's figure, checked against Live (ADR-0188 d6). Views that declare they scale (a Pd analyser, the scope) fill the height; the DAW-drawn panel top-aligns; plug-in windows float. The height is `ui_view` state; no schema change |
| **Visual array streams for surfaces with screens**: spectrum, meters, correlation, scope windows | neither | P2 | — | ADR-0184 d4. Opt-in per stream on the control API; built from the slots the UI reads, display-ready and no faster than the UI clock. Raw audio is a separate, capped stream, marked while held. **Wire format** (ADR-0188 d6): WebSocket binary frames, a 16-byte little-endian header (u16 stream id, u16 channel count, u32 frame size, u64 timestamp), then float32 values. **Names:** `track.<id>.meter`, `track.<id>.spectrum`, `master.correlation`, `device.<id>.scope` |
| **OSCQuery**: the parameter tree served to OSCQuery clients (checked with ossia score and Vidvox's browser; TouchOSC and Lemur are not confirmed OSCQuery clients), discovered on the network | OSC | P2 | — | ADR-0185 d4. The one parameter feed as OSCQuery JSON, found over DNS-SD; values as OSC 32-bit floats. OSC has no authentication, so it is off by default. Turning it on opens read and write, after a warning to use it only on trusted networks; an interface the user picks and an optional client list stay. An in-process responder on nlohmann/json, no web-server library (ADR-0188 d7) |
| **TUIO** touch sources: tables, IR overlays, network surfaces, and macOS | TUIO | P3 | — | ADR-0185 d6. Not needed for Windows touch screens, where JUCE already delivers native multi-touch. TUIO 1.1 over OSC (UDP 3333) joins the same input path, off until opened |
| Templates | both | P1 | — | a `.adi` with a flag |
| **Third-party sample stores and cloud packs** reached from inside ADI, as Live's Cloud and Packs | Ableton, others | P3 | — | ADR-0204 d5 (A6-23's wish): allowed, the long tail |
| **Swap the docked side of browser and mixer** | Bitwig/Cubase muscle memory | P2 | ✅ | `ui_view` — ADR-0080; width follows the panel, not the side |
| Named view filters, AI view groups, far/close scaling, collapsible mixer and device strips | Bitwig | P2 | ✅ | `ui_view`; a `view.*` op family (ADR-0112) |
| App-scoped sample library and the floating palette (**Ctrl+P / Cmd+P**, ADR-0203 d6; Cmd+I is Live's Insert Silence), usable with no project open | neither | P1 | — | an app-level SQLite store; a preview path in the engine (ADR-0104) |
| Open a historical undo node in a silent, read-only tab | neither | P2 | — | a materialised copy by replay; paste back is the ordinary transaction (ADR-0111) |
| **Live's Edit Info Text** on tracks, clips and devices, shown in the Info View, copied with its object | Ableton | P1 | ❌ | RE-03; a side table and one op; never merged with remarks |
| **Project tabs**: several projects open, one active, paste between them as one undo | REAPER | P2 | — | PD-15, ADR-0068; the historical read-only tab is its read-only case |
| **Live's Second Window** (Ctrl/Cmd+Shift+W) | Ableton | P2 | — | WIN-08, after Session View |

## 10. What none of these DAWs has — the actual reason to build this

| Feature | P | Fmt | Notes |
|---|---|---|---|
| **Open, documented, reimplementable format** | P0 | ✅ | the whole premise |
| **Every mutation is a typed, attributed op** | P0 | ✅ | SPEC §8.1 |
| **AI agent that can only act through ops** | P2 | ✅ | [AI-AGENT.md](AI-AGENT.md). The Propose engine half is built (#100); the review panel and the control API are open (AGT-01, AGT-05, the CTL rows) |
| Agent changes previewable as a diff before commit | P2 | ✅ | |
| **Agent runtime, `adi-agent`**: pi-mono's loop in a sidecar, three tools over the RPC boundary | P2 | — | ADR-0168. It takes OpenClaw's loop and ideas, not a fork of OpenClaw (**approved** by the director). It needs, in order: the registry's JSON Schema export, with field descriptions; the loopback RPC server (ADR-0039); the sidecar; the Browser's AI label and its pane (ADR-0261). Its tools are `project_read`, `ops_describe` and `changeset_propose`. |
| **An AI companion that learns the user's habits**: repeated op sequences recognised on-device, the completion offered as a Propose changeset (one undo), off until asked for | neither | P2 (Track S, wave 6) | — | ruled by ADR-0254 d7: plain statistics, one readable local file, off by default (PLAN AGT-11); ADR-0205 d7, the director's note of 2026-10-25; the op log (ADR-0003) is the record it learns from; learning never leaves the machine (ADR-0064) |
| **A scope built in**: any two tracks compared (overlay, stacked, difference, sum), with correlation and offset, aligned by delay compensation, on the grid, true peak | P1 | — | ADR-0167. OScope and PsyScope need routing, and cannot see another track's latency. A measured offset is fixed with `mixer.setDelay` (registered and playing, ADR-0172). It adds a second audio-to-UI path, which amends ADR-0050 d4. **Engine side built** (ADR-0175): `Session::openScope` taps, stamped with when each frame is heard; BS.1770-4 true peak; `correlation` and `bestOffset`. The panel is mac's. |
| **The AI Mix Radar** in the Mix View: fighting channels (ERB masking, destructive correlation between ★ Kick and ★ Bass), sub-bass build-up against the aligned reference, true-peak overs, crushed dynamics per CTZ group; a click isolates the channels and offers [Propose Fix], a single-undo Propose changeset | P2 | — | ADR-0209 d6, d11; the agent's `analyze.*` tools |
| Undo that survives a reboot | P1 | ✅ | |
| Undo you can *branch*, so exploring costs nothing | P2 | ✅ | |
| Text projection for version control | P2 | — | ADR-0007 |
| **Multiplayer Remote Sync (CRDT op-based)**: several people editing one project over the internet, Excel or Figma style | P3 | 🔶 | The op log is the substrate. Since schema 1.6 every op carries its client and a Lamport clock (`op_clocks`, ADR-0161). Still to decide, in SPEC §12 item 6: server-ordered as Figma and Excel are, or peer CRDT; row ids from two clients; concurrent reordering; shared undo. Media and plug-in state travel by BLAKE3 hash already. No network or UI code before it is scheduled. **Its shape is decided in ADR-0182.** |
| Scripting API identical to the agent's op vocabulary | P2 | ✅ | one API, not two. ADR-0203 d11 (A7-05): a Settings Scripts page at P2 lists installed scripts and how much each may do |
| **Settings as named profiles**, saved and loaded; settings changes logged by default, with a switch | P2 | — | ADR-0203 d11 (A6-20); an extension of ADR-0125 d3's bundle |
| **Local-only projects**, with the full branching history and no network | P0 | ✅ | today's behaviour; collaboration is opt-in per project (ADR-0182 d1) |
| **Back up project to cloud**: a consistent copy plus its media, into a Google Drive, iCloud Drive, OneDrive, Dropbox or IDrive folder | P2 | — | ADR-0182 d3. The SQLite backup API or `VACUUM INTO`, never a copy of the live file, and Collect and Export's ZIP for the audio. A drive is never a project's home |
| **Collaborative projects**: ops streamed to the user's own S3-compatible bucket; media chosen by the author and stored by hash; incoming changes previewed, then applied; collisions resolved per object; summaries from the ops, AI prose optional | **P2** (ADR-0203 d13, d17; was P3) | — | ADR-0182. Not Git of the text projection, which leaves out eight tables. A collision needs each batch's base, a version vector: Lamport clocks alone cannot tell concurrent from sequential. **Keep both everywhere two can be held** (the director's revision): a clip becomes a take; continuous data (automation, event volume, tempo) keeps the collaborator's region as an inactive ghost, colour-coded, resolved one region at a time by default (Accept All and Reject All exist in the sync panel's menu, never suggested, one op each) by Keep Mine, Adopt Theirs or Combine, a 0 to 100% weighted blend in the lane's own domain, never a forced 50/50; discrete lanes do not blend (ADR-0182 d9) |
| **Sync, in detail**: batches named `batch_<lamport>_<client_id>.cbor`, the Lamport number zero-padded to 20 digits; a `sync_vectors` version-vector table; undoing a synced batch appends a compensating batch; remarks anchored to ranges and ops through `remark_anchors` | P2 | — | ADR-0188 d5. Both tables land with sync's schema minor |

---

### The mix suite additions (ADR-0254)

Taken on 25 November from the director's four proposals (`docs/MIX-SUITE-INTAKE.md`). None starts
before 3 December; each is a row on the plan's Track S unless marked.

| Feature | P | Plan row |
|---|---|---|
| The Throw: an effect opened over a time range, on a send or on a device's own mix | P2 | AU-10 |
| A band dragged between channels' EQs on the Stack, as a copy or an inverted copy | P2 | MX-37 |
| Hear Difference on any device | P2 | MX-38 |
| A Duck control inside Reverb and Delay, as Echo's | P2 | DEV-33 |
| Clip to instrument: one command, and a sample dropped on a MIDI track | P2 | DEV-34 |
| Preview through the selected track's devices | P2 | MX-40 |
| The capture range strip (Capture itself is P1: CT-06, at M3) | P2 | CT-07 |
| Similarity Search and Similar Sample Swapping (Live 12's), by measured descriptors | P2 | TM-MD-07 |
| Fits: samples that complement a loop | P2 | TM-MD-08 |
| Clip prep: a rider, faded gaps and trimmed breaths, written into the clip volume curve | P2 | AU-11 |
| Preverb: a reverse-reverb swell rendered into a clip | P2 | TM-FC-05 |
| The Browser's preview in time and key; a drop that lands as heard while Sync is on | P2 | TM-MD-06 |
| The soundstage: a Mix View page of pan across and level up | P2 | MX-41 |
| EQ sketch; bands that follow MIDI notes | P2 | MX-42 |
| A Mid/Side rack made by one command | P2 | DEV-35 |
| The map of the samples | P2 | TM-MD-09 |
| The agent's write scope, and its named undo step | P2 | AGT-12 |
| A REAPER key preset | P2 | WIN-11 (the P2 tail) |

## 10.5 Native DSP nodes, and asynchronous AI

Two blocks of the director's blueprint (2026-09-20). The **decisions** are
ADR-0058 to ADR-0064; this is the backlog they govern.

**Measured, not asserted:** the engine's callback cost per project and block size lives in [`BENCHMARKS.md`](BENCHMARKS.md) (ADR-0102 d3): how to run the headless benchmark, the eight-size matrix, and the recorded tables before and after the sleeping-node fixes (#60, #65).

### Native DSP nodes (ADR-0062)

Built into the graph rather than hosted, for transport access, the full-
resolution event stream, and sidechain-as-an-edge — **not** for zero latency,
which is a property of the algorithm and not of where it is compiled.

| Node | P | Latency | Notes |
|---|---|---|---|
| Sub-sample phase utility | P2 | polarity **0**, nudge ~0 | polarity inversion is exactly free; a fractional delay is not. The polarity switches are **part of Utility** (ADR-0169), which stays exactly Live's; **the sub-sample nudge is not in Utility**: a fine step on Track Delay, and the Scope's compare view applies the measured offset in one click; arrives with Audio Alignment (ADR-0203 d4, A4-12) |
| Audio-rate envelope follower | P1 | 0 | a modulator under ADR-0046; first real consumer of ADR-0052's `PARAM_MOD` problem |
| Grid-locked volume shaper | P1 | 0 | reads the tempo map directly — the reason it is native |
| Transient shaper | P2 | 0 | built on the envelope follower above, not on the hitpoint detector: shaping is a real-time gain, detection is peak picking with look-ahead (ADR-0176 d4) Reference: the p0p `trainsient` (GPL-3.0) (ADR-0187 d3). |
| Frequency shifter | P2 | Hilbert transform is not free | ring-mod / Hilbert, sample-accurate linear shift. **Part of Shifter** (ADR-0169) |
| Vocoder | P2 | filter-bank dependent | sidechain via `Bus::Sidechain`, no user wiring |
| Multiband graph splitter | P2 | **thousands of samples in linear phase** | **blocked on N-bus outputs** (ADR-0056). Declares its latency; a minimum-phase mode is a user choice, not a silent default |

### The DSP plugin line — future (ADR-0093)

Started with ADR-0166: RMSC is built as a CLAP, and ZL Equalizer 2 builds as
the equalizer's baseline. The rest are prepared for, with references in
`reference/`. Working titles only — shipped names are ours (ADR-0093 d4).

| Goal | Form | P | Needs first |
|---|---|---|---|
| ~~Dynamic EQ (ZL Equalizer 2's DSP)~~ **ADI-Q, ~~the channel EQ:~~ the director's Pro-Q 4 behaviour clone, as an ordinary plug-in** (the channel EQ was withdrawn on 5 November, ADR-0212 d1; its source is the Mix View's EQ function, ADR-0236 d1, ADR-0237 d2), built from measurements with Codex; matched and linear phase, dynamic bands, EQ Match, the masking highlight, the multi-track analyser overlay | native, and a CLAP for the suite | P1 | **ADR-0204 d1: the ZL-based Dynamic EQ is retired and removed; its gesture table and features carry over as behaviour targets.** **EQ Match is now Match, a tool of the Mix View's Focus page (ADR-0244 d17; DF-M54)**; the channel EQ it lived in was withdrawn on 5 November (§2). The earlier row, for the record — ADR-0195 d1, d2: adapted ZL Equalizer 2's DSP directly (ADR-0138), so the plug-in was AGPLv3. The graph takes Pro-Q 3's node gestures, per its manual: drag for frequency and gain (Q on filters with no gain); wheel or Ctrl/Cmd + vertical drag for Q; Alt + drag locks an axis; Shift for fine. ZL's panel dials leave the main view. **The baseline builds:** ZL Equalizer 2 as CLAP, unchanged (ADR-0166). "Pro-Q3 clone" is a description, never a name |
| True-peak limiter: lookahead, oversampling, modes — **ADI-L, the director's Pro-L 2 behaviour clone**, as an ordinary plug-in (the per-channel instances and the cascade's end were withdrawn on 5 November); export's true-peak brickwall is ADI's own `LookaheadLimiter` (EX-05) | CLAP, native | P1 | ADR-0204 d1 (was P3 on the LSP maths); built from measurements with Codex |
| **The director's other clones, joining the suite when handed over**: **ADI Still** (soothe2-class resonance suppressor); **ADI Prism** (Serum 2-class wavetable synth) | CLAP | P2 | ADR-0204 d1, d3: built from measurements, his own code, names and interfaces; measurement clones are always welcome (`OPEN_SOURCE_POLICY.md` §4a). *[ADR-0318 d6: ADI Prism comes perhaps later, after the director's own subtractive synthesizer, step 6 of `docs/ROAD.md`]* |
| Lookahead brickwall limiter, 1.5 / 3 / 6 ms | Pd | P3 | **A Pd patch able to declare its latency** (ADR-0035 has no such thing), and pinned DSP sort order |
| Eight-band parametric EQ | Pd | P3 | Pd's inverted `biquad~` feedback signs; four biquads for a 48 dB/oct cut |
| ADAA clipper, adjustable knee, up to 4x oversampling | CLAP | P3 | Plugin-line licence decided (the chowdsp waveshapers are GPLv3) |
| Ring-modulation sidechain ducker (RMSC) | Pd, **CLAP ✅** | P2 (the sidechain slot it was to be the default mode of, ADR-0209 d3, d11, was withdrawn on 5 November; what a Kick button engages waits for his list); P3 as a Pd device | Judged as amplitude modulation, which is what it is. **ADI RMSC is built** (ADR-0166, `plugins/rmsc`): CLAP, VST3 and standalone; stereo main and sidechain; threshold, release, depth, Merge AUX; a scope of the applied gain. The engine's own DSP, extended with the threshold and the release |
| **Pd devices from Surge's effects**: Shifter, Redux, Delay and Reverb first, then the rest of the 31 | Pd | P2 | ADR-0187 d1, d2; ADR-0188 d8: vanilla Pd where the DSP is small; where it is large, an ADI external wrapping Surge's C++, compiled into the engine and registered with libpd as a built-in. No external is ever loaded from disk. Until then Surge XT Effects, built by the fork, hosts every Surge effect as one plug-in |
| **A DJ filter** (a device, and ADiJ's) | Pd, native | P2 | ADR-0187 d3: Mixxx's filter effect (GPL-2.0-or-later) as the behaviour, JUCE's `StateVariableTPTFilter` as the core |
| **OTT-style multiband**, harmonic and percussive split first | native | P3 | ADR-0187 d3: ANATOMY's cos² split and three-band upward and downward compression, cloned as behaviour; its code is AGPL-3.0, so copying it makes the receiver AGPLv3 |
| **A drum rack tab, with beatbox-to-MIDI** | native | P3 | ADR-0187 d3: `d33p` (GPL-3.0) as the reference; beatbox-to-MIDI runs natively only under ADR-0186's rules |
| **Chord Comb** (working name): six tuned combs for color bass, Saw and Square modes, Decay as a T60, Color in the loop, eight stored chord States | Pd | P2 | ADR-0192 d2: `[adi.combchord~]` compiled in, DSP in `src/adi/dsp/`; Surge's Combulator (GPL-3.0-or-later) as the reference. MIDI tuning once MIDI reaches Pd devices. win_codex |
| **Color Cab** (working name): a time-stripped formant filter built from a dropped sample, zero latency | Pd | P2 | ADR-0192 d3, d4: `[adi.colorcab~]`; a minimum-phase FIR from the sample's smoothed, flattened spectrum, swapped by crossfade; the sample through `[adi.sample]`. win_codex |
| **The guitar suite**: neural amps, pedals, cabinets | sibling CLAP | P3, next year | ADR-0186 d6: RTNeural, NeuralAmpModelerCore, AIDA-X, Proteus, AmpForge, Soundshed Guitar (AGPL-3.0), ToobAmp. Not scheduled |

Four of the six carry latency, which makes them the first plugins able to test
ADR-0079/0085/0092 with source we can read instead of borrowing FabFilter's.

### Open-source plug-ins built as CLAP (ADR-0166)

Upstream code, unchanged, each its own binary under its own licence
(`plugins/README.md`). All scan and play in the DAW.

| Plug-in | Upstream licence → our build | CLAP id | Status |
|---|---|---|---|
| Smartelectronix: Smexoscope and ten more | GPL-3.0 → AGPLv3 (JUCE 8) | `com.adi.smartelectronix.*` | ✅ |
| ChowTapeModel | GPL-3.0 → GPLv3 | `org.chowdsp.CHOWTapeModel`, theirs | ✅ |
| ChowCentaur | BSD-3 → GPLv3 (JUCE 6) | `com.adi.chowdsp.chowcentaur` | ✅ |
| ZL Equalizer 2 | AGPL-3.0 → AGPLv3 | `com.adi.zlaudio.zlequalizer2` | ✅ |
| Dragonfly Hall, Room, Plate, Early Reflections | GPL-3.0 → GPLv3 | `michaelwillis.dragonfly.*`, theirs | ✅ |
| **ADI Airwindows**: 160 of 524 by the director's five rules (ADR-0170), in eleven suite plug-ins (Color among them) with the algorithm chosen inside, a 5 ms crossfade and auto gain (ADR-0171, ADR-0173); ~~the GUI is mac's~~ the GUI was mac's (ADR-0171 d6), and mac is retired (ADR-0202). Its window is win's to hand out, built by win_codex on win's missions as the rest of step 7's UI is (ADR-0202 d1; win's placement, to strike if wrong); until then a host draws the parameters. The console systems are the mixer's | MIT → GPLv3 | `com.adi.airwindows.<suite>` | ✅ |
| **Host-side auto gain** for any plug-in, reusing `dsp::AutoGain` | — | P2 | ADR-0203 d8 (A4-14): ruled in at P2; needs a per-device flag, which is a schema change |

### Time-stretch (ADR-0061)

| Engine | P | Job |
|---|---|---|
| Bungee (MPL-2.0, pinned) | P1 | scrubbing, varispeed, zero and negative speed |
| libsamplerate (BSD-2-Clause, pinned) | P1 | Re-Pitch: variable-ratio resampling, speed and pitch together (ADR-0188 d2) |
| Rubber Band (GPL-2.0-**or-later**) | P1 | high-quality warp and pitch-shift. The licence is pre-authorised (`OPEN_SOURCE_POLICY.md` §3); confirm the "or later" wording at the pinned commit. Built offline: all six warp modes render on main (ADR-0188 d2); real-time players wait (TM-WT-04), and Audio Alignment waits on them (ADR-0176) |

**Which engine plays each warp mode** (ADR-0188 d2, closing ADR-0176 d8):

| Live mode | Engine | Parity note |
|---|---|---|
| Beats | a native slice player on the hitpoint detector | loop modes and Transient Envelope as per-segment envelopes |
| Tones | Rubber Band R3 | Grain Size maps onto R3's window option: a named gap |
| Texture | a native granular player | Fluctuation is random grain jitter |
| Re-Pitch | libsamplerate, variable-ratio resampling | exact: tape and turntable varispeed |
| Complex | Rubber Band R3 | |
| Complex Pro | Rubber Band R3, formants preserved when transposed | Envelope has no Rubber Band counterpart: a named gap |

Listening tests against Live gate each mode (ADR-0108). No SoundTouch.

### Freezing and racks

| Feature | From | P | Fmt | Notes |
|---|---|---|---|---|
| Track freeze | both | P1 | ✅ | `tracks.frozen`, `freeze_media_id` — present since the first draft |
| **Group** freeze | neither (Live cannot freeze a group) | P1 | ✅ | ADR-0203 d16: two commands, Freeze All Channels and Freeze Group (see §2); the summed-bus render is Freeze Group, with its warning (ADR-0059) |
| Freeze fingerprint | neither | **P1** | ✅ | an unfreeze against a changed chain is silently stale audio, which sounds fine and is wrong (ADR-0059) |
| Racks with 8–16 macros | Ableton | P1 (ADR-0249 d3) | ✅ | a rack is a node owning a nested graph; a macro is a modulator (ADR-0060) |

### Asynchronous AI (ADR-0064)

**Remote APIs only. No bundled Python, no model weights.** One exception, by ADR-0203 d8: stem
separation is built in, with its model in a process of its own (PLAN AGT-10). Offline these grey
out and recording, VST3 hosting, graph processing and saving are untouched —
guaranteed structurally, because nothing in `adi_core` may link an AI path.

**Real-time inference is DSP, not AI** (ADR-0186, amending ADR-0064). A network that runs on the CPU, allocates nothing on the audio thread, and needs no Python and no GPU may run inside the binary as a node: neural amps are the first case. A model is data, loaded like an impulse response, with its own licence. Everything generative stays remote.

Every one of these lands as **ops** in one `txn_id`, so each is one Ctrl-Z.

| Workflow | Upstream | P | What it emits |
|---|---|---|---|
| Stem splitting | Demucs | P1 | a group folder and N tracks, phase-aligned. Built in, not a remote service (ADR-0203 d8; PLAN AGT-10); a service only for more stems or other models |
| Audio → MIDI | Basic Pitch | P1 | notes onto a hybrid track |
| Intelligent sample management | Essentia / CLAP | P1 | BPM, key and text-searchable tags in the browser |
| Reference matching | Matchering | P2 | a native EQ curve, not a rendered file |
| Vocal chopping | Whisper | P2 | clip splits at word transients from speech timestamps |
| Drum humanisation | Magenta | P2 | micro-timing and velocity edits to existing notes |
| De-reverberation | DeepFilterNet | P2 | new media; the original survives |
| Super-resolution | AudioSR | P2 | new media; the original survives |
| Timbre transfer | IRCAM RAVE | P3 | new media; the original survives |
| Neural morphing | NSynth | P3 | new media |
| Text → audio | Stable Audio Open / AudioGen | P3 | new media on a new clip |
| Infilling and looping | VampNet / AudioLDM 2 | P3 | new media over an erased range |
| Pitch-tracking synthesis | DDSP | P3 | notes plus expression from humming |
| Spoken word | Coqui XTTS | P3 | new media |
| YouTube subtitle search | yt-dlp + transcript API | **P3, legal review first** | see below |

> **The YouTube scraper is not like the others.** Importing the audio is a
> download YouTube's terms prohibit, of somebody's copyrighted recording.
> `yt-dlp` is a legitimate tool and this is not a refusal — but shipping it as a
> built-in feature of a distributed DAW is a different act from a user running
> it themselves. ADR-0064 recommends building the **timestamp search** against a
> URL the user supplies and making the import an explicit action on material the
> user asserts they may use.

## 10.6 ADiJ, the DJ application (ADR-0105, ADR-0133, ADR-0191)

Built after the DAW, on the same engine (roadmap step 13). The rows are its
backlog; the priorities are within ADiJ.

| Feature | App | P | Notes |
|---|---|---|---|
| **USB export for CDJs**: `export.pdb`, the ANLZ files (grid, cues, waveforms) and the settings files, written by ADiJ | ADiJ | P2 | ADR-0191 d2. From crate-digger's Kaitai specs under MPL-2.0 (ADR-0189); rekordcrate (MPL-2.0) and Vynull (GPL-3.0) as references. Before it is called complete, each target player is checked for whether it reads `export.pdb` or the encrypted Device Library Plus (`exportLibrary.db`); writing the latter needs a key, which is the director's question |
| **Rekordbox XML**, written and read | ADiJ | P2 | ADR-0191 d2. The desktop application's own interchange: tracks, playlists, cues, grids. Reading it brings a Rekordbox library in with no database key |
| **A source on Pro DJ Link**: CDJs browse and load ADiJ's tracks over Ethernet, with waveforms, grids and cues, no USB stick | ADiJ | **P1** (ADR-0205 d8, the director, 2026-10-25: ADiJ is the stem-enabled laptop CDJs need; was P2) | ADR-0191 d3. Announcements on UDP 50000–50002, a database server, an NFS v2 file server; the rekordbox mode first (no privileged port 111). Its own threads, off by default, read only; a network fault never stops a deck. Amends ADR-0105 d4's "no network path". Vynull (GPL-3.0) as the reference |
| **Stems on a deck**: four stems with a level, a mute and a filter each | ADiJ | **P1** (ADR-0205 d8; was P2) | ADR-0191 d4. From NI Stems files (`.stem.mp4`: a master and up to four stereo stems, one codec, one rate; Mixxx's `soundsourcestem.cpp`) or from separation at analysis time, behind the RPC boundary and cached by BLAKE3 hash (ADR-0186 d2 keeps Demucs in Tier 2) |
| **AAC and M4A decoding**: an MP4 demuxer of our own, AAC through the platform decoders | both | **P1** (ADR-0203 d18; was P2) | ADR-0191 d4. ADI decodes WAV, AIFF, FLAC, MP3 and Ogg today; a DJ library is full of M4A, so this comes first for ADiJ. Linux's decoder is decided with the Linux DJ app |
| **Importing an NI Stems file** as a group with one track per stem, time-aligned | ADI | **P1** (ADR-0205 d8; was P2) | ADR-0191 d4. Splitting a clip into stems is already P1 (ADR-0064) |
| **Exporting stems as an NI Stems file** (`.stem.mp4`: a master and up to four stems, a JSON manifest) | ADI | **P1** (ADR-0205 d8; was P3) | ADR-0191 d4. A job of the export queue; AAC from Media Foundation / Core Audio, FFmpeg's libavcodec on Linux (ADR-0204 d5). No Pioneer player plays a stem file from USB today (the CDJ-3000X manual has no stems; rekordbox 7's `.rbsc` stems cannot be USB-exported): AWAITING row 17 watches for a container; meanwhile ADiJ's USB export writes a stems playlist (P2) |
| **A small DAW side, automation anchored to the beat grid**: a few automation lanes per deck, drawn on its waveform and set in advance; a point sits on the track's grid ("bar 33, beat 1"), so pitch, tempo, sync, keylock and a moved downbeat move it with the music. A deck's audio, its stems and its automation stay cheap and never glitch | ADiJ | with the Mini DAW mode (no priority ruled) | ADR-0235 d3 to d6; ADR-0105 d4's Mini DAW mode is the whole of it. The grid and the automation are a record in ADiJ's library keyed by the audio's hash; nothing is written into the audio file. One engine with ADI. Not in ADiJ: the Mix View and the unified built-in feature (d1); CLAP and VST3 are hosted (d2) |

## 10.7 ADI Mobile, iOS and Android (ADR-0200)

Built last: roadmap step 15, after the Linux desktop. The same engine and the same `.adi` projects. What the
desktop must do **now** so the phone never needs a rewrite is ADR-0200 d5; the rows below are the phone's own
backlog.

| Feature | P | Notes |
|---|---|---|
| Opens desktop projects as themselves, shared as SPEC §10.4's ZIP | P3 (step 15) | ADI's own devices, the Pd tier and native devices play; a third-party plug-in is a placeholder that keeps its state and plays its freeze render (ADR-0200 d3) |
| **Arrangement mode** (BandLab-style) | P3 (step 15) | ADI's arrangement on a phone |
| **Session mode** (Ableton Note-style) | P3 (step 15) | ADI's Session view (step 12) on a phone |
| **Loop/Focus mode**: one instrument or sample, deep | P3 (step 15) | The layout is mobile-only; its abilities are engine features the desktop also gets (ADR-0200 d6) |
| Audio clip through a sampler device, the result printed to new clips | P3 | ADR-0200 d6 |
| Loop take comping with swipe gestures | P3 | Take lanes are FEATURES §3's comping; the swipe is the phone's gesture table |
| Synth controls beside a piano roll, playing live | P3 | |
| Microphone straight into a device's sample slot | P3 | Into `[adi.sample]` (ADR-0192) or the native sampler; the take lands in a clip as well |
| Freeze-before-share on the desktop, for third-party plug-ins | P3 | ADR-0200 d3 |
| iOS through alternative app marketplaces only (e.g. the EU's), never the Apple App Store | P3 (step 15) | The director's decision (ADR-0200 d7): the App Store's terms conflict with GPLv3/AGPLv3; ADI's licences stay as they are. Android through Google Play and others |

## 11. Deliberately out of scope

Saying no now is cheaper than saying no later.

- **Notation-first workflow.** Dorico and MuseScore exist. We carry enough
  engraving data to not destroy it (P3), and stop there. Scale-aware editing,
  microtonal scales included, is in (ADR-0103); an engraving editor is not.
- **Mastering suite, spectral repair.** Plugins do this.
- **Sample library management beyond the app-scoped library index** (ADR-0104).
- ~~**Being a live-performance instrument.**~~ Reversed by ADR-0101 and
  ADR-0105: the clip launcher returns as a secondary window, built last. The
  separate **ADI Live** app was dropped by ADR-0190: live performance is ADI's
  own Session view.
  Neither is on the path to the first release.
- **Audio Units and VST2 hosting.** VST3, and CLAP when we write it. A
  project that references an AU still opens, with the device preserved as a
  bypassed placeholder — never dropped. (ADR-0041, ADR-0011)
- **Mobile, before the desktop is genuinely good.** ADI Mobile is designed now and built last, as roadmap step 15 (ADR-0200, §10.7).

---

## 12. What this tells the format

The audit above produces five gaps that must be closed before the matching
feature can be built. **Three are listed as open items in SPEC §12; two are
not** — groove templates and VariAudio-class editing appear only here, which is
exactly the kind of drift between two documents that leaves a gap owned by
neither:

1. **Chord track events** — `key_map` anchors it, chord events have no table.
2. **Expression Maps / articulations** — no schema at all.
3. **Score/engraving data** — not derivable from MIDI, no schema.
4. **Groove pool / groove templates** — shared, project-scoped, no table.
   *Not in SPEC §12.*
5. **VariAudio-class pitch-segment editing** — no model. *Not in SPEC §12.*
7. **Cancelled (ADR-0234), never built.** ~~Linked external sessions — `external_sessions` and `external_links` (an app, its
   document, its units per second, the remote ids and verbatim tick ranges, a link state),
   two whole tables in an additive minor (ADR-0206 d3, ADR-0144); nothing writes them until
   the ArtCraft bridge (P2).~~ No bridge and no link tables (ADR-0234). *Not in SPEC §12.*
6. **Tuning systems and microtonal scale membership** — `scale_mask` is 12
   bits; a maqam is not a subset of 12-TET (ADR-0103). **Closed in schema 1.8**
   (ADR-0178); the other five stay on the backlog at the director's word.

None of them is P0 or P1. That is the useful result: **the v1.0 schema is
sufficient for everything in P0 and P1**, which means we can start building
without a format migration hanging over the first release.

Two small Layer 1 additions are taken while nothing has shipped, and belong in
the same schema PR: `scenes` and `clip_slots` return (ADR-0101), and `markers`
gains `note` and `prompt` (ADR-0115).

## 13. Verification — behavioural parity and the side-by-side gate (ADR-0108)

Copying the look of a reference is not the feature; the behaviour is.

- Every feature that copies Ableton, Cubase, Bitwig or REAPER names its manual
  chapter and carries a **parity checklist** written from that chapter before
  the feature: gestures, modifier keys (Alt/Cmd drags, snapping), outcomes.
- The checklist is run **side by side against a live instance of the reference
  DAW**, by the developer, and Adi signs the session. A roadmap step is
  "verified", not "done", when that has happened.
- Every deviation is a **defect** unless Adi approved it (dated, in the
  checklist) or an ADR explicitly rejects it (ADR-0047 for the Inspector; the
  director's deviations are listed in ADR-0203 d12). ADR-0072's rejection of
  sends is reversed (ADR-0203 d3).
- Enhancements layer on top of parity, never instead of it.

## 14. Decided in the Settings review (ADR-0125 to ADR-0135)

The Settings Reference's checklist (R-01 to R-27) is ruled, and the director's
review notes added these. Status is the decision's; nothing below is built yet
unless it says so.

| Feature | From | P | Decision |
|---|---|---|---|
| Settings window: page list, Find box, scope badges, presets, bundles, Safe Mode | Live + REAPER + Cubase | P1 | ADR-0125 |
| The agent may change UI and workflow settings only, through its own logged pipeline | neither | P2 | ADR-0125 d1-d3 |
| Hebrew and RTL text; the timeline stays left-to-right | — | P1 | ADR-0125 d4 |
| LAN audio streaming node (from SonoBus), jitter buffer declared as latency | SonoBus | P2 | ADR-0126 |
| Media never embedded; **Collect and Export to ZIP** with BLAKE3 checks | — | P0 | ADR-0127 (supersedes SPEC §10.4) |
| DAWproject import and export | Bitwig | P1 | ADR-0127 d7 |
| History as a snapshot tree: named milestones, revert without loss, read-only tabs | ESXi | P1 | ADR-0128 |
| Live 12's navigation and zoom gestures, verified against the manual | Ableton | P0 | ADR-0129 |
| Per-window UI scaling; plugin windows never scaled by us | — | P1 | ADR-0129 d3-d4 |
| Master Focus Dial: hover for native controls, touch for plugins, lock, HUD, fine mode | Steinberg / REAPER + | P1 | ADR-0130 |
| Info View and delayed tooltips | Ableton | P0 | ADR-0131 |
| Remarks anchored to tracks, clips, devices, parameters; agent remarks marked | Word | P2 | ADR-0131. **ADR-0203 d17 (D-08): as Word's comments: on any object, note, marker or time range; threads, resolve, authors, a Remarks panel** |
| Recording 32-bit float, WAV promoted to RF64 at 4 GiB; `bext` and iXML | Cubase | P0 | ADR-0132 d1-d2 |
| Import of every common format through one decoder, decoded into the cache | — | P1 | ADR-0132 d3-d4 |
| Import defaults: no warp, no fade (deviations from Live, approved); Warp = Auto-Warp on demand | Ableton + Bitwig | P0 | ADR-0132 d6-d7; confirmed by name, ADR-0203 d12. Warp then detects tempo changes (a marker on the first beat of each bar), as Live's Auto-Warp |
| Rec-Q toggle on the MIDI track header; quantize is its own undo step | Bitwig + Ableton | P1 | ADR-0132 d8 |
| Retrospective capture: MIDI always, audio 30 s ring per armed or monitored input | Ableton + Cubase | P1 | ADR-0132 d9; ADR-0203 d7 |
| Settings window takes Live's ten tab names and order; ADI's pages after them; no New track page; an Export page; Find matches related words, the AI can help | Ableton | P1 | ADR-0203 d11 |
| History: 2000 undo steps or 1000 MB; Ctrl+S = Take Snapshot; a daily snapshot; 10,000 snapshots (100,000 in collaboration) | — | P1 | ADR-0203 d13 (D-01) |
| Keys: function keys do functions (F3 Session View, F7 offline processing), Tab switches views, Ctrl+P palette, Ctrl+I as Live | — | P0 | ADR-0203 d6; the F-keys are the director's deviation |
| Zoom exactly Live's (around the selection); interface zoom per window; the device strip's minimum height is Live's | Ableton | P0 | ADR-0203 d7 (reverses ADR-0145 d2; amends ADR-0112) |
| No added delay anywhere: built-in Pd devices run their DSP directly; a bypassed device keeps its delay in the compensation; AudioGridder the one exception | Ableton | P0 | ADR-0203 d4 (amends ADR-0057 d6, ADR-0183 d12) |
| Analysis files in one "analysed" folder in ADI's data folder, one per sample; warp markers and clip settings saved with a sample live in the library | — | P1 | ADR-0203 d18 |
| Mac and Linux builds immediately after Windows works | — | roadmap | ADR-0203 d23 (D-09) |
| Control room | Cubase | **v2** | deferred, ADR-0125 d5 |
| Play-Q: live input released on the grid, late forgiveness, amber warning | — | P2 | ADR-0133 d4 |
| Inactive tabs offline; buses allocated on demand | — | P1 | ADR-0134 d1-d2 |
| AudioGridder: local fallback, placeholder, Remap Remote Host | — | P1 | ADR-0134 d3 |
| **ASIO on Windows**: built (JUCE's bundled headers, GPL-3.0); the audio probe fails CI without it; not yet heard on a real ASIO driver | all | **P0** | ADR-0134 d5, ADR-0137 |
| Plugin capabilities registry; the chosen expression route stored in the project. **Built**: the registry, the route op, the session applying it (VST3) | — | P1 | ADR-0134 d7, ADR-0149 |
| Plug-in panel exactly as Live: 64 or fewer parameters shown, more opens empty; Configure, temporary entries, recording and mapping add them (compact blocks withdrawn) | Ableton | P0 | ADR-0145 d1, ADR-0150 d1-d2 |
| Parameter List: a searchable list of every declared parameter, beside Configure. **Built** (core): `panel::search`; the panel is project state, `device.setPanel` | — | P1 | ADR-0150 d3, ADR-0154 |
| "Zoom on Selection" setting restores Live's wheel-zoom anchor | Ableton | P1 | ADR-0145 d2 |
| Sample-rate mismatch bar: Switch Hardware / Resample Temporarily, "Don't ask me again" | — | P1 | ADR-0145 d3 |
| Buffer sizes 64 to 4096 by hand; ASIO through JUCE only, no raw bypass | — | P0 | ADR-0145 d5 |
| Sample rates 44.1 kHz to 768 kHz (lower-rate files play, converted up) | — | P0 | ADR-0157 |
| AudioGridder: mDNS discovery; server plugin lists cached per application | AudioGridder | P1 | ADR-0145 d6 |
| PTP grandmaster whitelist by IP and MAC | — | P1 | ADR-0145 d7 |
| "Edit in Pd": vanilla Pd's editor attached to the running device, edits heard at once; the agent proposes, the user approves in Pd's editor, Save is the op (was: an editor built on plugdata) | Max for Live | P1 (M7) | ADR-0215 (the director's Q-K1 answer A of 5 November; reverses ADR-0145 d8) |
| Objects ADI cannot create draw dashed in Pd's editor (ADI's externals are built in; ELSE and cyclone objects only where compiled in) | — | P1 | ADR-0188 d8, met natively (ADR-0215 d1) |
| `[adi.transport $0]`: playing, BPM, time signature, bar, beat, and ticks within the quarter note (exact in Pd's 32-bit floats) | Max for Live | P1 | ADR-0188 d3 |
| Pd parameters: a range change keeps the real value; modulation evaluated by the DAW and sent once per Pd block | — | P1 | ADR-0188 d3 |
| Propose tier: a queued changeset the user applies | — | P1 | ADR-0145 d9 |
| Library metadata sync as JSON keyed by BLAKE3 hash; drives recognised by volume | — | P2 | ADR-0145 d11 |
