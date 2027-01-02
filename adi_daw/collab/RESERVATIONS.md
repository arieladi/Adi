# Reservations: the numbers in flight

Win keeps this file (ADR-0248 d5). A seat reserves here before it numbers a schema minor, an ADR, a
register row, a SANITY-CHECK row or a PLAN row: it asks in its log, win writes the row on main, and only
then does the number go into a branch. A PLAN row lent to a seat other than its owner also reserves its
paths here (ADR-0252 d4).
On 19 November two seats that numbered alone both took schema 1.22, and four pull requests wrote the
same "212 ops" headline.

**The rule.**
- Ask in your log ("Reserve: schema minor for …", "Reserve: two DF-E rows for …"). Win writes the row
  here on main within the day and answers in `collab/win.md`.
- Use the number only after its row is on main. A number given up is marked `burned` and never reused.
- When the work lands, win marks the row `landed` with the pull request.
- Whoever lands second recounts what is counted (OPS.md's headline, the README's entry count) against
  current main.

## Schema minors (`src/adi/store.hpp`, `kSchemaMinor`)

Main is at 1.30 (`kSchemaMinor = 30`, `kUserVersion = 1030` in `src/adi/store.hpp`; `1.25`, `1.28` and `1.30` have landed on `main`, and `1.31` is next). PLAN PD-10's register of pending minors is this table. Minors land in numeric order; the numbers that ADR-0318 d12 leaves empty are passed over. Check 9 of `tools/validate_schema.py` needs a frozen `docs/format/history/schema-1.N.sql` for every other lower minor. An empty number has no frozen file: it stands below as "stays empty (ADR-0318 d12)" and in one short list that check 9 passes over, which the branch that lands 1.25 brings. *[26 December: the list is `EMPTY_MINORS` in `tools/validate_schema.py`, on `claude-work/schema-1.25-session`.]* *[26 December: since step 1.28 the migration passes over the same list, `kEmptySchemaMinors` in `src/adi/store.hpp`, on `claude-work/schema-1.28-midi-mpe`. Check 9h and `adi_migrate_tests` compare both lists with this table.]* ~~If work lands before a lower reserved minor, it takes that number, and the rows it passes move up by one.~~ *[24 December, ADR-0318 d12: what still has to be built takes its number when it lands, the lowest number above the highest one then used; finished steps that wait on their branches keep theirs.]* Win records each change here and in `collab/win.md`.

| Minor | Seat | What | Pull request | Status |
|---|---|---|---|---|
| 1.22 | mixview | the device key taps, `routing_key_taps` (DEV-05, MX-24, DF-M11) | #651 (#674 carried the same) | landed (#651) |
| 1.23 | engine | the send taps, `routing_send_taps` (DF-E22, ADR-0245 d10) | #677 (#665 closed, superseded) | landed (#677) |
| 1.24 | the tracks seat (engine, lent); switched on by win | the fade system's stored part: the clip-owned volume envelope, the project's and each track's Auto Fades settings, and the authored fade shapes (`clip_volume_envelopes`, `auto_fade_settings`, `clip_fade_shapes`; ADR-0272 d1, ADR-0273 d6, d8, d9; AU-07; DF-W63). Reserved as 1.29 on 29 November; took 1.24 on 30 November (ADR-0278) | `basics/fades-format-on` | switched on 30 November (ADR-0278); win marks it landed with its pull request |
| 1.25 | the session seat (engine, lent); fitted to main by the Claude work seat (job 11) | Session View's data: `scenes`, `clip_slots`, `clip_launch` and the essential extension `org.adidaw.session` (TM-SV-02, ADR-0101 d2, d4); slot clips stay out of the Arrangement's accessor and its SQL readers | `claude-work/schema-1.25-session` (from `76baa905f` on `seats/session-chain`, fitted to the main of 26 December, `c86bfbfc0`) | landed on main (frozen in `docs/format/history/schema-1.25.sql`; ADR-0278 d9, ADR-0272 d8) |
| 1.26 | engine | the modulation route side tables (source, target device and parameter, depth, curve points, mode, bipolar, enable), persisted and undoable; outputs never persist (DEV-07, ADR-0230 d4, XC-16) | none yet: engine queue item 12 | stays empty (ADR-0318 d12); the tables take their number when they land, after DEV-06 (ADR-0249 d3) |
| 1.27 | the pitch seat (engine, lent) | the Pitch Editor's clip-owned edit rows: stable note identities against the source's hash and the analysis version, authored edits in the project because ADIA is evictable (`docs/CLIP-VIEW-ADDITIONS.md` C1; plan row TM-PE-01, owed under DF-R3); with them, in the same minor, the marker `clip_pitch_extractions` owned by an extraction's output clip, which outlives the audio source | none yet: `seats/pitch-chain` | stays empty (ADR-0318 d12); the tables, reserved here on 27 November, take their number when they land |
| 1.28 | the basics routing session (engine, lent); switched on by the Claude work seat (job 11) | SC-404, a MIDI track's own output: one optional row per track holding the endpoint's identifier, its saved name and a MIDI channel 1 to 16; it goes with the track on delete, Undo and duplicate; with it SC-406, the MPE zone and channel range sent to an output (reserved 2 December) *[26 December: SC-404's output is the hardware `routing` row on main (#830, #1004) and needs no step. 1.28 holds SC-406's zone as the optional keys `mpeZone` and `mpeMembers` of that row's `channel_map` (ADR-0309 d6): no table, no row rewritten.]* | `claude-work/schema-1.28-midi-mpe` (stacked on `claude-work/schema-1.25-session`) | landed on main (frozen in `docs/format/history/schema-1.28.sql`; `docs/format/pending/midi-output-1.28.md` removed) |
| 1.29 | engine | the rack macro side tables: the saved chain selector and its settings, macro settings, enabled mappings, mapping breakpoint curves and authored target caps, keyed by (device, parameter id) (DEV-06, ADR-0060 d3-d5, ADR-0203 d15) | none yet: `engine/dev06-rack-macros` plays the macros without it | stays empty (ADR-0318 d12); the tables take their number when they land, after DEV-03 (ADR-0249 d3); the saved selector waits for DEV-02 |
| 1.30 | the clips queue (engine, lent), or the stretcher seat if it reaches the row first; switched on by the Claude work seat (job 11) | TM-WT-02's minor: each clip's own Warp mode settings (SC-211; the modes of ADR-0273 d14 need them) and a clip origin for Set 1.1.1 Here (SC-210), as a field of its own so that pickups stay addressable and the existing marker stream stays readable (the queue's recommendation, taken). Asked in `basics/clips-log` on 28 November *[27 December: `clip_beat_origins` and `clip_warp_settings`, as staged, and the essential project marker `org.adidaw.clip-warp/settings` at minimum reader 1030, which every 1.30 song carries, as staged; the upgrade writes it into an older song, under row id 0, which no allocator hands out, so that it never takes an id an older edit's Undo puts back and changes no id an edit gets.]* | `claude-work/schema-1.30-clip-warp` (stacked on `claude-work/schema-1.28-midi-mpe`) | reserved 29 November; finished step, on `claude-work/schema-1.30-clip-warp`, first stacked on `claude-work/schema-1.28-midi-mpe`, then merged with main once 1.25 and 1.28 landed (27 December); landed with #1019 on 29 December |
| 1.31 | the routing session (engine, lent) | SC-277, a track's input from and output to another track, with the tap it takes (pre or post its effects), so a submix, a resampled track and an instrument recorded as audio work (MX-24, MX-25); with it, from ADR-0288 d7 to d9, Ext. Out: `track_outputs` takes mode `sends_only` or `ext_out` (`no_output` leaves) and the column `output_ref` in the `ext:` grammar of `tracks.input_ref`, mono refs refused by the op until SC-615, and the marker renamed from `org.adidaw.track-routing/audio_routes` to `org.adidaw.track-routing/audio_io` (14 December). ADR-0291 on `codex/mixer-basics` adds Main Out and Cue Out to the same 1.31 reservation. `cue.controls` stores `main_output_ref` and `output_ref` in the `ext:stereo:L` / `ext:mono:N` grammar and still reads the legacy pair indices *[27 December: `track_inputs`, `track_inputs_source` and `track_outputs` as staged, and the essential project marker `org.adidaw.track-routing/audio_io` at minimum reader 1031, which every 1.31 song carries; the upgrade writes it into an older song under row id -1031, below the 1.30 marker at 0, so it changes no id an edit gets. SC-615 landed with landing 33, so the op takes mono refs. Main Out and Cue Out need no object: they were on main (#939) and take `ext:` refs once a song has the tables.]* | `claude-work/schema-1.31-track-routing` (from main `b9c064597`, which holds 1.30) | reserved 2 December; finished step, on `claude-work/schema-1.31-track-routing`, stacked on `claude-work/schema-1.30-clip-warp` (27 December), then merged with main `a191e7a88` once 1.30 landed (29 December), with main `8492db653` (30 December) with main `1d85573d6`, landing 39, with main `ab05b07d4`, landing 40 (31 December), and with main `b9c064597`, landing 41 (1 January); ready; win marks it landed with its pull request |
| 1.31 | SC-331 (Codex, plug-ins) | ADR-0292 · Audio From may select `plugin_output` in `track_inputs` with `source_device_id` and `output_index` (VST3 audio output bus index or CLAP output port ID). Receiver owns the route. Deleting the source track or device clears it with Undo. *[27 December: the tap is in `track_inputs` as staged; SC-331 is on main (#942).]* | `claude-work/schema-1.31-track-routing` (from main `b9c064597`, which holds 1.30) | reserved 18 December; finished step, on `claude-work/schema-1.31-track-routing`, stacked on `claude-work/schema-1.30-clip-warp` (27 December), then merged with main `a191e7a88` once 1.30 landed (29 December), with main `8492db653` (30 December) with main `1d85573d6`, landing 39, with main `ab05b07d4`, landing 40 (31 December), and with main `b9c064597`, landing 41 (1 January); ready; win marks it landed with its pull request |
| 1.32 | the basics queue that builds SC-562 | SC-562's Record Quantization with triplets: the table `track_record_quantize_triplets`, one row per track beside `track_recording_options`, no marker (ADR-0286 d5 to d7). Staged under 1.32 (ADR-0286 d6) | none yet | staged 14 December (ADR-0286); the table takes its number when it lands: the lowest above the highest one then used; 1.32 stays empty (ADR-0318 d12) |
| 1.33 | assigned by the lead; switched on by the Claude work seat (job 11) | SC-56: an optional Bank, Sub-Bank and Program per MIDI clip, each unset or 1 to 128 (Live 12 manual, 8.3.2); one staged row per clip, absent when all three are unset *[2 January 2027: `midi_clip_programs` as staged, and no marker, as staged: the upgrade writes no row. The step passes over the empty 1.32; SC-562's triplet table stays staged under that number (DF-E136).]* | `claude-work/schema-1.33-midi-program` (stacked on `claude-work/schema-1.31-track-routing` at `82368a866`, which holds main `b9c064597`) | reserved 18 December; finished step, on `claude-work/schema-1.33-midi-program`, stacked on `claude-work/schema-1.31-track-routing` (2 January 2027); ready; win marks it landed with its pull request |
| 1.34 | assigned by the lead; switched on by the Claude work seat (job 11) | SC-219: a clip's RAM flag, in a new side table keyed to `audio_clips`, one optional row per clip, absent when off (ADR-0144 d3: a minor only adds) *[2 January 2027: `clip_ram` as staged, and no marker, as staged: a reader without the table streams the same sound from disk. The upgrade copies the RAM mode of each Session audio clip from `clip_launch.ram_mode` into it, as the staged file did, and writes nothing else.]* | `claude-work/schema-1.34-clip-ram` (stacked on `claude-work/schema-1.33-midi-program` at `66a85303d`, which holds main `b9c064597`) | reserved 18 December; finished step, on `claude-work/schema-1.34-clip-ram`, stacked on `claude-work/schema-1.33-midi-program` (2 January 2027); ready; win marks it landed with its pull request |
| 1.35 | assigned by the lead | SC-217: the relative clip envelopes on an audio clip (Gain, Transpose, Sample Offset) as plan row AU-06 and ADR-0230 d4 rule them, breakpoints in the clip's beat time; the case of Warp switched off waits for a reading of Live | none yet | reserved 18 December |
| 1.36 | assigned by the lead | SC-228 and SC-240 together: the groove pool (plan row MI-05) | none yet | reserved 18 December |
| 1.37 | assigned by the lead | SC-242: the controller layout per MIDI track, with its custom mapping to follow the reading of the dialog (Live 12 manual, 15.3.2 and ADR-0178 d5) | `track_controller_layouts` | reserved 18 December |
| 1.38 | Codex work seat | SC-361, Time Ruler Format saved with the Set in `project_time_ruler` | none | reserved 19 December |
| 1.39 | Codex work seat | SC-362, Scale Mode for the Set in `project_scale_mode`. MIDI clips reuse `clip_properties` and the existing inactive scale memory | none | reserved 19 December |
| 1.40 | released by the lead | SC-243 uses app memory for tool parameters. They clear on restart. | none | released 20 December; stays empty (ADR-0318 d12) |
| 1.41 | Codex work seat | SC-367, object Info Text in `object_info`, including rack chains | none | reserved 19 December |
| 1.42 | Codex Pro DAW builder | SC-308: a rack chain’s colour, one optional palette index in `device_chain_colors` keyed to `device_chains` | none | reserved by the lead 18 December |
| 1.43 | Codex Pro DAW builder | SC-303: chain volume and pan, one optional row per rack chain keyed to `device_chains` (ADR-0253 d8, DF-E73). Mute and solo stay on the chain. | none | reserved by the lead 19 December |
| 1.44 | Codex Pro DAW builder | SC-295 and SC-309, DEV-04. Drum chain Receive, Play, choke group, return identity and post-fader sends to rack and song returns. | none | reserved by the lead 19 December |
| 1.45 | assigned by the lead | SC-230: a note's velocity deviation and optional probability group in a side table, `note_variations` (plan row MI-09); a note's chance and the velocity range as Live 12 has them (ADR-0305) | `codex/note-chance-deviation` | reserved by the lead 19 December |
| 1.46 | Codex Pro recorder | SC-326: `device_panel_axes`, an optional pair of parameter IDs per hosted device, independent of the configured panel list (ADR-0150 d2, ADR-0154) | `codex/hosted-panel-xy` | reserved 19 December |
| 1.47 | assigned by the lead | SC-277's MIDI half: one MIDI To per MIDI track, a hardware port or another track with a channel, in `midi_track_outputs` (ADR-0309) | `codex/midi-destinations` | reserved by the lead 20 December |
| 1.48 | assigned by the lead | SC-406: a device's MPE zone, lower or upper with 1 to 15 member channels, saved in the song and carried by presets and copies, in `device_mpe_zones` (ADR-0309) | `codex/midi-destinations` | reserved by the lead 20 December |
| 1.49 | — | held by the lead on 20 December for DF-W83's Global Groove Amount lane, if its storage needed a table; it needs none (21 December, ADR-0310 d1) | — | stays empty (ADR-0318 d12) |
| 1.50 | assigned by the lead | SC-305: a rack's Auto Select, saved per rack with the song as Live 12 keeps it with the Set, in `rack_auto_select` (ADR-0301 d1; replaces the ruling of 19 December that it was view state) | `codex/rack-auto-select` | reserved by the lead 20 December |
| 1.51 | Codex Pro inspector | SC-242, Custom Controller Layout per MIDI track. Store the choice and pinned key, octave, pitch class, key subset, skip, octave interval and unfilled-note policy. The signed octave lists, pitch classes and count limits were measured for 7-EDO and 19-EDO only. The four fixed layouts stay at 1.37. | `track_custom_controller_layouts` | reserved by the lead 20 December |
| 1.52 | — | the next minor, by reservation here | — | free |

**Changed on 29 November (ADR-0272 d8).** By the director's word Session View takes the next step and does not wait for racks: its minor became 1.24, the rack macro tables moved to 1.25 and the modulation routes to 1.26. Nothing was on main under any of the three numbers, so nothing is burned. The next note moved two of the three again.

**Changed on 30 November 2026 (ADR-0278).** The fade system (the clip's volume curve, Auto Fades, authored fade shapes) was on main with its button and its key, but its tables were staged for 1.29, behind 1.24 to 1.28, none of which is on main. So in every real song its edits were refused. The basics come first (ADR-0257), and the lead lands or renumbers: the fade system took the next number, **1.24**, and is on main. Session View, promised the next step of the stored format (ADR-0272 d8), takes **1.25** when its seat brings its branch up to main. The rack macro tables move to the number the fades left, **1.29**. Modulation (1.26), pitch (1.27), routing (1.28) and TM-WT-02 (1.30) keep their numbers. Nothing was on main under 1.24, 1.25 or 1.29, so nothing is burned. The table is in the order the minors must land, which is the order of their numbers.

**The order of the minors.** The file on main is at 1.30 (`kSchemaMinor = 30`, `kUserVersion = 1030` in `src/adi/store.hpp`). Session View's 1.25, MIDI output MPE's 1.28 and TM-WT-02's 1.30 have landed on main, passing over the empty numbers 1.26, 1.27 and 1.29 (ADR-0318 d12). A later minor is staged under its number and switched on only when every minor below it is on main, the empty numbers of ADR-0318 d12 passed over. Track routing's 1.31 is next, and so on in the order of the table. When work is ready and a lower number is not, win lands or renumbers, as on 30 November: ready work for the basics does not wait behind a number.

**Changed on 24 December (ADR-0318 d12, the lead's ruling).** The steps go on one after the other without waiting for a window that shows them. 1.25 is next, on a branch of its own, fitted to the main of the day. The numbers 1.26, 1.27, 1.29, 1.32, 1.40 and 1.49 stay empty. Modulation, the Pitch Editor's tables, the rack macros and SC-562's table take their numbers when they land: the lowest number above the highest one then used. So does the full identity of a VST3 (ADR-0318 d13). Finished steps that wait on their branches keep their numbers.

Known to want a minor and not yet reserved: DF-W6, the `tracks.role` column (win); chain volume and pan, a side table (DF-E73, ADR-0253 d8); the linked overlap bounds of a crossfade (SC-196: 1.24 is released without it, so it takes a minor of its own, and waits for a Live reading where one side has no hidden audio); engine-win queue item 8, only if the device ref must store the VST3 class ID. From ADR-0254, each reserved when its row starts: MX-39's per-device gain-match flag and fixed gain; TM-FC-05's lane kind that plays along with the main lane; AGT-12, only if a request's scope needs a new object beside `agent_requests`. (SC-217 took 1.35 and SC-219 took 1.34 on 18 December.) Since 18 December a seat does not pick a minor: it asks, and the lead assigns it.

## ADR numbers

The reservation table stays in `collab/README.md` ("Reserved ADR numbers"), where check 8 of
`tools/validate_schema.py` reads it. #210, win's earlier fix that makes check 8 catch stray and missing
rows, is kept open and folded into this work.

Next free: **ADR-0319** (ADR-0278 and ADR-0279 used on 30 November, ADR-0280 on 2 December, ADR-0281 on 3 December, ADR-0282, ADR-0283 and ADR-0284 on 6 December, ADR-0285 on 9 December, ADR-0286 to ADR-0289 on 14 December, ADR-0290 on 16 December, ADR-0291 to ADR-0295 on 18 December, ADR-0296 to ADR-0317 on 23 December for the rulings of 18 to 23 December, ADR-0318 on 24 December). The three proposals of 14 December for SC-562, SC-607 and SC-628 each named ADR-0286; they became ADR-0286, ADR-0287 and ADR-0288.

## Register ids (`docs/DEFERRED.md`)

| Prefix | Section | Who numbers in it | Last used | Next free |
|---|---|---|---|---|
| DF-C | Control | the control seat, through win | DF-C14 | DF-C15 |
| DF-M | Mix View | the Mix View seat, through win | DF-M83 | DF-M84 |
| DF-W | Window | the window lane and win | DF-W90 | DF-W91 |
| DF-E | Engine | the engine seat, engine-win and the devices lane; the row's owner column says which | DF-E157 | DF-E158 |
| DF-R | Repository | win | DF-R18 | DF-R19 |

Three seats share DF-E, so each DF-E id is reserved here first.

## SANITY-CHECK rows (`docs/SANITY-CHECK.md`)

| Rows | Highest on main | Next free | Reserved by |
|---|---|---|---|
| SC-694 to SC-696 | SC-786 | SC-787 | `claude-work/slow-device-tests` (landed in #1010) |
| SC-697 to SC-701 | SC-786 | SC-787 | Job 10: `claude-work/f18-drum-rack-bounce`, `claude-work/f19-envelope-selection`, `claude-work/f20-status-refusal`, `claude-work/f15-auto-arm`, `claude-work/f21-one-arm` (landed in #1010) |
| SC-702 | SC-786 | SC-787 | Job 10b: `claude-work/sc702-device-automation` (landed in #1011, #1018) |
| SC-703 to SC-786 | SC-786 | SC-787 | records patch of 30 December 2026 (`SC-703` to `SC-756` late-December code-truth audit; `SC-757` to `SC-786` Live 12 manual parity check) |

## PLAN rows (`docs/PLAN.md`)

| Prefix | Highest on main | Next free | Reserved by |
|---|---|---|---|
| AGT | AGT-14 | AGT-15 | — |
| AU | AU-11 | AU-12 | — |
| CO | CO-05 | CO-06 | — |
| CT | CT-09 | CT-10 | — |
| CTL | CTL-09 | CTL-10 | — |
| DEV | DEV-44 | DEV-45 | — |
| DRM | DRM-04 | DRM-05 | — |
| ED | ED-14 | ED-15 | — |
| EX | EX-14 | EX-15 | — |
| G | G-1 | G-2 | — |
| HI | HI-11 | HI-12 | — |
| IC | IC-03 | IC-04 | — |
| MI | MI-12 | MI-13 | — |
| MX | MX-54 | MX-55 | — |
| P | P-10 | P-11 | — |
| PD | PD-18 | PD-19 | — |
| RE | RE-03 | RE-04 | — |
| REL | REL-03 | REL-04 | — |
| SRF | SRF-18 | SRF-19 | — |
| TM-FC | TM-FC-07 | TM-FC-08 | — |
| TM-IC | TM-IC-05 | TM-IC-06 | — |
| TM-LS | TM-LS-04 | TM-LS-05 | — |
| TM-MD | TM-MD-16 | TM-MD-17 | — |
| TM-PE | TM-PE-01 | TM-PE-02 | — |
| TM-SV | TM-SV-06 | TM-SV-07 | — |
| TM-TT | TM-TT-01 | TM-TT-02 | — |
| TM-WT | TM-WT-11 | TM-WT-12 | — |
| TU | TU-04 | TU-05 | — |
| WIN | WIN-15 | WIN-16 | — |
| WT | WT-6 | WT-7 | — |
| WTS | WTS-11 | WTS-12 | — |

SC-674 to SC-676, DEV-39 and DEV-40 are on main; the 30 December 2026 records patch assigns `SC-703` to `SC-786` and `DEV-41` to `DEV-44`, `MI-11` to `MI-12`, `MX-52` to `MX-54`, `REL-03`, `SRF-18`, `TM-MD-11` to `TM-MD-16`, `TM-SV-06` and `WIN-15`.

## Op names (`docs/OPS.md`)

Claimed by open pull requests, or reserved for a named PLAN row before its pull request opens. A landed op keeps its row, marked.

| Op | Pull request(s) | Seat |
|---|---|---|
| `audioClip.setEnvelope` | SC-217, staged with 1.35 | Codex Pro recorder |
| `groove.set`, `clip.setGroove`, `groove.setAmount` | SC-228 and SC-240, staged with 1.36 | Codex Pro recorder |
| `audioClip.setRam` | SC-219, staged with 1.34 *[2 January 2027: switched on with step 1.34, on `claude-work/schema-1.34-clip-ram`]* | Codex Pro recorder |
| `audioClip.setWarpSettings` | SC-211; its table is schema 1.30, landed with #1019 | Codex Pro recorder |
| `routing.setKeyTap` | #651 (landed), #674 (landed, carried the same) | mixview |
| `routing.setSendTap` | #677 (landed); #665 closed | engine |
| `lane.restore` | #662 (landed) | engine-win |
| `noteExpression.write` | none yet: MI-08, engine queue item 19; inside `note.applyDiff`, exact Undo over the `note_expression` AEXP rows; DF-W12's gain (3) and pan (4) are existing dimensions | engine |
| `scene.create`, `scene.delete`, `scene.reorder`, `scene.rename`, `scene.setTempo`, `session.setSlotClip`, `session.clearSlot`, `session.setLaunchMode`, `session.setLaunchQuant`, `session.setFollowAction` (edits); `session.launchClip`, `session.launchScene`, `session.stopTrack`, `session.stopAll` (ephemeral); `transport.setLaunchQuantization` (TM-SV-01) and `capture.sessionPerformance` (TM-SV-04) | none yet: `seats/session-chain`. Further names (a scene's signature and enable, the Stop button, clip settings, a scene's cancel, slot record) keep the `scene.` and `session.` prefixes and are listed in the seat's report as they are added | the session seat |
| `view.applyFilter`, `view.clearFilter` | none yet: `control/agent-chain`. The agent's view operations of ADR-0257 d6, through one `view_filter` tool at Propose or Apply: they change what the session shows (track order, clip highlighting), are written to the agent's log with actor and source, and touch neither the Store, routing, Undo nor the user's saved filters; no schema minor. The plan rows for ADR-0257 d4 to d6 are owed under DF-R2 | the agent seat |
| `clip.setPitchEdits` | none yet: `seats/pitch-chain`; one batch replaces a clip's edit rows and captures the previous rows for Undo | the pitch seat |
| `clip.splitPitchSegment`, `clip.mergePitchSegments` | none yet: `seats/pitch-chain`; each carries the resolved source-bound edit image, so Undo, Redo and replay use captured bytes | the pitch seat |
| `scene.setSignature`, `scene.setEnabled`, `session.setStopButton`, `session.setLaunchSettings`, `session.cancelSceneLaunch`, `session.backToArrangement`, `session.setFollowActionsEnabled` | none yet: `seats/session-chain` | the session seat |
| `noteExpression.clear` | none yet: MI-08, engine queue item 19; inside `note.applyDiff`, exact Undo over the same rows | engine |
| `clip.setVolumeEnvelope`, `arranger.setAutoFades` | landed with the tracks chain; stored in real projects since minor 1.24 (`basics/fades-format-on`, ADR-0278); the fade system's new authored data. Manual fades, their removal, paste, repeat and explicit crossfades stay on `clip.setFades` in a batch; Write Fades into Audio uses the existing media import and source replacement | the tracks seat |

**Recorded at a seat's ask, nothing reserved.** Take lanes and comping (CT-01 to CT-05, `basics/takes-chain`): no schema minor and no new op. The existing lanes, `clips.lane_id`, audio source windows and main-lane clips hold the takes and the saved comp; a take choice, a drag or a swipe is one captured `arranger.splice`; audition is live session state (asked in `basics/takes-log`, 29 November). The Foundry's first step (`basics/foundry-chain`): no schema minor and no new Store op; its command ids for Start, Cancel and Discard are reserved when its window work starts, and its plan row is written with the rows owed under DF-R2.

## PLAN rows on loan (ADR-0252)

A row of `docs/PLAN.md` taken by a seat that is not its owner. The owner lends the row's paths, named
below, for that row only, and reviews the branch before "PR requested". Each row's paths, test and order
are in the seat's queue (`collab/prompts/2026-11-22-gemini-queue.md` for gemini).

| Row | Owner | Seat | Paths lent | Lands | Status |
|---|---|---|---|---|---|
| SRF-09, OSC: the core | engine | gemini | `src/adi/osc_codec.*`, `src/adi/osc_namespace.*`, their tests and the fuzz harness `tests/fuzz_osc_codec.cpp`, their lines in `CMakeLists.txt` | after 3 December | reserved |
| SRF-10, OSCQuery v1: the core | engine | gemini | `src/adi/oscquery.*`, its tests and `tests/fuzz_oscquery.cpp`, their lines in `CMakeLists.txt`; stacked on SRF-09 | after 3 December | reserved |
| PD-15, paste between projects: the engine half | engine | gemini | `src/adi/project_paste.*`, `tests/test_project_paste.cpp`, its lines in `CMakeLists.txt` | after 3 December | reserved |
| CO-01, the collaboration core | engine | gemini | `src/adi/collab/**` (new), `tests/test_collab_*.cpp`, their lines in `CMakeLists.txt`; its schema minor, if a slice needs one, reserved in the table above first | after 3 December | reserved |
| the rows of `docs/SANITY-CHECK.md` (fixes; ADR-0257 d2) | each row's owner seat | the six basics sessions (`collab/prompts/2026-11-27-basics-*.md`) | the files each queue names, for its own rows only | now, in win's stacks | lent 27 November, until the owner seat next runs |
| DF-E89, the Release warnings (a fix) | engine, engine-win and devices | gemini | the 54 units its sweep named, for those warnings only (`collab/prompts/2026-11-27-gemini-basics.md`) | now | lent 27 November |
| TM-WT-04, the stretcher that follows tempo | engine | the stretcher seat | new files for the streaming players and the real-time stretcher, their tests; small changes in the shared session and graph, named in its report | after the basics, as one bundle | lent 27 November by the director's word (`collab/prompts/2026-11-27-engine-seats.md`) |
| TM-SV-02, TM-SV-03, TM-SV-04, Session View's engine | engine | the session seat | new files for the tables, ops and launch engine, their tests; schema minor 1.25 (1.26 when lent, 1.24 from 29 November, 1.25 from 30 November) | after the basics, as one bundle | lent 27 November |
| TM-PE-01, the Pitch Editor's engine (row owed, DF-R3); TM-WT-09's note finder | engine | the pitch seat | new files for the analysis, the edits and the render, their tests; schema minor 1.27 *[24 December, ADR-0318 d12: 1.27 stays empty; the tables take their number when they land]*; the optional ADIA section `PNOT` for a source's pitch notes | after the basics, as one bundle | lent 27 November |
| TM-MD-04, TM-MD-07, TM-WT-01 and TM-WT-05's analysis, and the query service of ADR-0261 d12 | engine | the library seat | the library's analysis worker, descriptors, classifier and query, their tests | after the basics, as one bundle | lent 27 November |
| DF-E92 and DEV-27's engine half, the plug-in server | engine, with win for `third_party/` | the server seat | `docs/ENGINE-PLUGIN-SERVER.md`, the latency probe, the client behind the device contract, their tests | after the basics, as one bundle | lent 27 November |
| N76 and DF-E82, the preview player (with SC-123) | engine | the basics browser session (`collab/prompts/2026-11-27-basics-browser.md`) | the preview source and its cue path, the Browser's preview row, their tests | now, in win's stacks | lent 27 November (ADR-0261 d14) |
| the analyser files (fixes; `collab/prompts/2026-11-27-basics-analysers.md`) | mixview | the basics analysers session | `src/juce/ui_analysis.*`, `src/juce/ui_mix_analysers.cpp`, `src/adi/ui/shared_analysis*`, the loudness meter under `src/adi/mix/`, their tests | now, in win's stacks | lent by the director's word of 27 November, until the Mix View seat next runs |
| the audio device and file rows (SC-376 to SC-391, SC-405, SC-428; `collab/prompts/2026-11-27-basics-device.md`) | each row's owner seat | the Windows 10 walk session | the files its queue names, for its own rows only | now, in win's stacks | lent 27 November |

| DF-M34, a device told each skipped segment's length (a fix, not a PLAN row) | engine | mixview | the device backend's interface in `src/juce/device_model.hpp` (one hook taking each skipped segment's exact frame count, beside `didSuspend`) and the graph's skip site that already calls `Node::silenceTaps` (`src/adi/engine/graph.*`), with a test in the engine's graph suite | before 3 December | lent by win 25 November, the engine seat being out; the engine reviews it when back |
| DF-E76, a symlinked VST3 bundle resolves to its module (a fix) | engine-win | window-fn | `src/juce/juce_device_loader.cpp` (the canonical module identity) and `tests/test_play_render.cpp` | when proved | lent by win 25 November (first to the Codex work seat, which is out until 29 November) |
| DF-E36's tests (code done) | devices | devices (its own row; no loan needed) | the Pd engine's tests (`tests/test_pd_*.cpp`) and their CMake lines | when proved | the devices lane takes it, 25 November |
| DF-E67 (b), the Pd canvas leak | devices | window-fn | the Pd tier's canvas load and close (`src/juce/pd_engine.cpp` and the vendored libpd file the row names, by a patch the vendoring rules allow) and the Pd suites | when proved | lent by win 25 November (first to the Codex work seat, which is out until 29 November) |
| DF-E12, the POSIX project lease | engine-win | window-fn | the project lease (`src/adi/project_lock*` or the file the row names) and its tests | when proved | lent by win 25 November (first to the Codex work seat, which is out until 29 November) |
| DF-E78, two unused test functions | engine-win | window-fn | `tests/test_render_queue.cpp` on `engine-win/export-profile-validation` only | with the export stack, after 3 December | lent by win 25 November (first to the Codex work seat, which is out until 29 November) |
| DF-E77, a sign conversion in a test | devices | devices (its own row; no loan needed) | `tests/test_vinyl_distortion.cpp` on `devices/vinyl-distortion` only | with the DEV-22 stack, after 3 December | the devices lane takes it, 25 November |
None of the four needs a schema minor, an op name or a register id today.

## The window's needs-table numbers (`collab/window.md`)

| N | What | Owner |
|---|---|---|
| N57 | the insert of a third-party plug-in (`preparePluginInsert`, `insertPlugin`), from the Mix View's 668e05c9 core with Live's placement rules | engine |
| N58 | one catalogue API off the message thread: a startup scan service, Rescan, a default worker count, each VST3's kind with the instrument flag | engine-win |
| N59 | a distinct scan state for "the scanner helper could not start" (`HelperCouldNotStart`) | engine-win; **met on main** (#694) |
| N60 | live MIDI input to the armed track's instrument, taking the window's per-port rings (`MidiPortEvent`) on the audio thread | engine's seam on main (#685, `Session::enqueueMidiInput`); the drain from the window's rings into it is the window's (window-fn) |
| N61 | a `midi.port.name` settings row, so a port's record heals by name when its identifier changes | engine-win; **met on main** (`settings/registry.cpp`); the healing by name is the window's |
| N62 | the render worker's contract for plug-ins (instances made and given state on the message thread, processing on the worker, `serviceHost` marshalled), so Export renders a project with plug-ins | engine-win (EX-11's engine half) |
| N63 | `notes::prepareBatch(snapshot, ops)`: one prepared `note.applyDiff` whose effects are the legacy note ops applied in turn, one undo step | engine (`note_diff*`, MI-01) |
| N64 | the snapshot's recording fields `TrackNode::recordArmed`, `monitorMode`, `inputRef` | engine (`engine/snapshot.*`) |
| N65 | the input-monitor node of MX-09, heard per `monitor_mode` | engine; **met on main** (#685, `Session::setAudioMonitorInputs`); wiring it is the window's |
| N66 | a failed capture's audio kept up to the failure (a locate or an overflow after minutes of good audio is lost whole today) | engine-win (recording, ADR-0248 d7) |
| N67 | Live's monitoring default for a new track: Auto, where New and `track.create` store 0 (Off) | **ruled by win (ADR-0203 d1): Auto, as Live**; the engine's `track.create` default and New's tracks |
| N68 | after a discovery job, a project open still probes a plug-in's saved path when the catalogue lacks it, as before any job (`managedDiscovery_`, `juce_device_loader.cpp` 450) | engine-win (N58) |
| N69 | a device parameter whose automation lane goes (its last point deleted, the lane deleted or disabled) returns to its stored value, as a mixer control does (`Session::rebuild`, `bindDeviceAutomation`; DF-W37) | engine |
| N70 | ~~a distinct `scan::State` for "the scanner helper could not start"~~ **withdrawn by win, 25 November: a duplicate of N59, which is met on main (#694, `HelperCouldNotStart`).** The window-fn seat reads that state in place of matching the probe's words (DF-W34 (b)) | — |
| N71 | `Session::refresh` re-reads the project's identity (`recordingProject_`), so recording after a Save As keeps its take (PD06-SAVEAS-GUARD) | engine (`engine/session.cpp`) |
| N72 | a dropped audio file clears what it lands on, as a move, Paste and Duplicate do (DF-W28): the import placed through the planner (`PlacementBatch::clear`), one prepared edit with the window's batch | engine (`material_commands.cpp`, `edit_plan*`) |
| N73 | a loop recording keeps the passes it has when it ends early (a tempo change, Tap Tempo, a loop edit, running out of passes) | engine (`engine/audio_recording.*`, `recording_commands.*`) |
| N74 | Live's undo for a loop recording: one step for the whole recording, or one per pass as `prepareLoopCommit` commits today. A reading of Live 12 first (the devices lane's ONE list); until it, the window follows the engine, a step per pass | engine and win (a ruling after the reading) |
| N75 | MX-07's registry half: `mixing.soloInFront`, `mixing.soloInFrontDb` and `mixing.soloBus` labelled "not built", and Live's Options rows `preFollowsSolo` and `keepAllReturns` (they change only on readings, AWAITING 5) | engine-win (`settings/registry.cpp`) |
| N76 | the engine's preview path: a source that exists with no project open (ADR-0104 d2), heard on Cue Out; the Browser's preview row calls it (MX-08, DF-E82, ADR-0254 d24); lent to the basics browser queue with SC-123 (ADR-0261 d14): one player, built once, with three callers (the Browser's row, the floating search, the map) | engine |

Next free: **N77**. The project key and scale take the next free one if they need an engine field. N69 to N75 were the window-fn seat's unnumbered needs, numbered by win on 24 November in the order of its needs table.
