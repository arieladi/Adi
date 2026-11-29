# Declared reads: the inventory behind ADR-0269 decision 10

*"No undoable operation reads a value that is outside the journal."* What every operation reads and writes today, which ones break the rule, how to make the rule impossible to get wrong, the work list for an engine seat, and the fuzz test that proves it.

Written 28 November 2026, from reading only. Nothing was built or run: there is no compiler on this machine tonight.

## Summary

1. ADI has 159 registered operations. 141 can be undone, 17 cannot (the transport, cue and main-output controls), and 1 is internal (`history.root`).
2. Only **one** undoable operation reads a value outside the journal: `arranger.splice` (Insert Silence, Delete Time and the other time edits). It reads and writes the loop, which the Loop switch changes with no Undo step. This is the fault the review found (F1). On main it is still unfixed. The review's chain makes Undo tolerate it, but the operation still reads the loop. Decision 9 removes the cause: once the loop's positions are Undo steps, the time edit changes them like any other part of the song.
3. Five operations depend on a plug-in's live state, which the journal only sees when it is captured: change a parameter, load a state, remove a device, delete a track, delete a chain. They hold up today because the program captures the plug-in first. Decision 8 (the plug-in window's step) is the lasting fix.
4. One trap is waiting: Freeze and Unfreeze check the track's arm switch. If arm leaves Undo (decision 13), Undo of a Freeze will refuse for good in exactly the way F1 did. Freeze has to change before arm does.
5. Today nothing enforces the rule except code review. The replay test that should catch a breach varies only the selection, the playhead and the zoom, which no operation reads. It does not vary the loop, so it could never have caught F1.
6. The fix I propose is a safety net, not a rewrite. Every operation lists the tables it reads and writes. During tests, SQLite itself refuses any read or write that is not on the list. A fuzz test then mixes edits, Undo, Redo, the switches that make no step, and a save and reopen, and compares the stored song at every point.
7. Size: one operation's code changes now. All 158 operations that change anything get a one-line declaration. There are about a dozen small items in total, in the order given in part 3.
8. Two choices are yours, at the end. **A** is the arm switch after an Undo of a Freeze. **B** is what the released program does when the net catches something.

---

## What I read

| What | Where | Branch and commit |
|---|---|---|
| Decisions to ADR-0266 | `adi_daw/docs/DECISIONS.md` | `origin/main` at `411b3a5ca` (28 Nov 20:36) |
| ADR-0267 to ADR-0271, d10 at line 21288 | `adi_daw/docs/DECISIONS.md` | `origin/win/adr-0269` |
| The operation registry, rules §6, §7, §10 | `adi_daw/docs/OPS.md` | `origin/main` |
| Every descriptor and the handlers named below | `adi_daw/src/adi/ops_catalog.cpp` and 20 other op files | `origin/main` |
| The journal and replay | `ops.cpp`, `ops.hpp`, `history.cpp`, `op_transaction_resources.*`, `edit_rows.cpp`, `digest.cpp`, `freeze_state.cpp`, `freeze_groups.cpp`, `engine/gesture_preview.cpp` | `origin/main` |
| The Undo review | `adi_daw/collab/basics/review-undo.md` | `origin/basics/review-undo-log` |
| The F1 fix | `git diff origin/main origin/basics/review-undo-chain -- adi_daw/src/adi/clip_edit_ops.cpp` | chain head `6245622ae`; F1 fix `c590fab36` is **not** in main |

Unless a reference names another branch, every file and line reference below is on `origin/main` at `411b3a5ca`.

How I read the code. I read every descriptor table. I read in full the handlers of `ops.cpp`, `clip_edit_ops.cpp`, `edit_rows.cpp`, `op_transaction_resources.cpp`, `freeze_state.cpp`, the media handlers, and about half of `ops_catalog.cpp`. For the other op files I listed every table their SQL names (`FROM`, `JOIN`, `INTO`, `UPDATE`). I also searched every op file for the session layer, the clock, random numbers, the file system, settings and the engine. For a module I read only by table list, the table below says "table list". That marks it as read at that depth, not handler by handler.

---

## Part 1. The inventory

### 1.1 What "outside the journal" means here

These are the stored things that change with no Undo step, or that no Undo can restore:

- **The session layer.** The tables `session_state`, `ui_view` and `window_state` hold the loop, the metronome, the count-in, the punch, the song start, the cue controls, the selection and stale-plug-in marks (read in the code: `docs/format/schema.sql`, LAYER 3). The digest leaves these tables out on purpose (`src/adi/digest.cpp:21-28`). So every "compare every stored row" proof in the review is blind to them.
- **`adi_meta` and `session_lock`.** Excluded by the same digest list.
- **A plug-in's live state.** That is what the plug-in holds in memory. The journal has only the last captured copy (`plugin_params`, `plugin_state`, `state_blobs`).
- **The clock, random numbers, the file system, application settings, and hardware.**
- **Code tables.** These are the built-in catalogue, the summing flavours and the default monitor mode. They are constants of a build. I count them as safe, provided a later build never removes an entry that an old log names (my inference).

The journal is the only writer of the project's tables. That is what makes "only journal reads" enough for Undo and Redo: if every read is of journaled state, then Undo and Redo put that state back exactly, and the handler sees what it saw the first time. I checked this by search. Outside the handlers, the only writers of project tables in `src/adi` are these (read in the code):

- Schema migrations.
- Save As or a move of the project. This rewrites media paths in `media_files` and, together with them, in every logged media payload (`project_files.cpp:227-285`, `visitPaths`). It keeps history consistent on purpose.
- Copies used for freeze capture and NI Stems (`render/freeze_capture.cpp:100-162`, `render/ni_stems.cpp:81`), which write to a copy and not to the open project.

`src/adi/engine`, `src/adi/ui` and `src/juce` write no project table directly, apart from a probe tool (`src/juce/vst3_probe.cpp`).

### 1.2 Findings, most serious first

| # | Operation or place | What reads outside the journal | Line (main) | Mark |
|---|---|---|---|---|
| 1 | `arranger.splice` | Its handler reads `session_state` key `transport.loop` and refuses if the value is not the loop recorded when the edit was prepared. It then writes the loop. The Loop switch and the brace (`transport.setLoop`, which cannot be undone) write the same value. Undo after a Loop click refuses for good (F1). | `clip_edit_ops.cpp:266-282`; the loop is captured into the payload at `clip_commands.cpp:897-911` (Insert Silence) and `:1031-1045` (Delete Time) | **faulty** on main. On the chain: Undo and Redo go through (`replayedLoop`), but the handler still reads and writes `session_state`, so it still breaks d10. |
| 2 | `device.setParam` | The inverse reads the stored `plugin_params` row (`ops_catalog.cpp:2180-2206`). When there is no row, the inverse says "clear", while the real value before the edit lives in the plug-in. `ParamOps` makes up for this by first writing an "opener" step with the live value (`engine/param_ops.cpp:1998-2014`). | as given | **at risk** (made safe by the caller, not by the operation) |
| 3 | `device.loadState` | The inverse reads the stored `plugin_state` hash (`ops_catalog.cpp:2248-2270`). It is right only if the stored copy equals what the plug-in held before. This is ADR-0269 d8's case, an edit made inside the plug-in's own window. | as given | **at risk** |
| 4 | `device.remove`, `track.delete` (and Copy, Paste and Hot-Swap built on them) | The capture takes the stored parameters and state (`ops_catalog.cpp:2082-2083`, `track_image` through `detail::captureTrack` at `:514`). The document first calls `capturePluginState` (`ui/project_document.cpp:1278-1340`) and commits any change as a step of its own. That is the review's "suspected 1": built on purpose, and exact. | as given | **at risk** (made safe by the caller) |
| 5 | `track.setFreeze`, `group.setFreezeScope` | Both compare the track's `record_armed` with the recorded "before" and refuse if it differs (`freeze_state.cpp:51` and `:170-171`; `freeze_groups.cpp:132` and `:189`). Arm is journaled today (`track.setArm` is an undoable scalar, `ops_catalog.cpp:98`), so this holds. **If decision 13 takes arm out of Undo, this becomes F1 again.** Unfreeze, then arm or disarm the track, then Undo: "captured freeze state is stale", for good. | as given | **safe today, faulty after d13** |
| 6 | The guard on gesture commits (not an operation) | A structural drag commits only if a "presentation image" taken when it began still matches (`op_transaction_resources.cpp:224-234`). That image includes the `session_state` keys for the loop, the metronome, the metronome options and the cue controls (`engine/gesture_preview.cpp:39`, `:51`, `:475-479`). A Loop or metronome click during a drag therefore refuses the drag's commit. Undo is not affected: replay passes no inputs (`ops.cpp:585`). | as given | **at risk** (a refused new edit, not a broken Undo) |
| 7 | The guard table list (not an operation) | Row guards admit only a fixed list of tables (`op_transaction_resources.cpp:123-129`). Eleven names on it are not tables anywhere in the schema: `audio_data`, `note_data`, `clip_takes`, `clip_fades`, `clip_warp`, `clip_warp_markers`, `clip_loop`, `clip_loops`, `midi_data`, `takes`, `layers`. Real tables are missing from it: `event_streams`, `audio_clips`, `lanes`, `markers`, `marker_details`, `clip_playback_details`, `clip_warp_fade_domains`, `media_files` and others. A gesture cannot guard a note stream or a take lane today. | as given | **fault in the net** (not an ambient read) |
| 8 | The replay test (not an operation) | `testReplayUnderDifferentAmbience` sets `selection`, `playhead_ticks`, `grid_ticks` and `zoom_x` (`tests/test_replay.cpp:339-360`). No handler reads any of them. It does not vary `transport.loop` or the other keys a handler could read, and its corpus has no time edit. So it could not catch F1. | as given | **the net has a hole** |

Read and found clean (read in the code): the handlers read the clock nowhere. `ops.cpp:32-35` stamps the log row's time, which is not song state. A remark's time comes from its payload (`ops_catalog.cpp:1051-1072`). No handler uses random numbers or reads settings. The engine is never called from a handler. The media handlers touch no file. Hashing and decoding happen while the import is prepared (`media/media_ops.cpp:318-330`), and the result travels in the payload (`importApply` at `:247` only inserts it). Handlers that reach the `Store` object rather than the database are four. Three of them read journal tables only: `note_transforms.cpp:94-108` for event streams, and `freeze_groups.cpp:178` for `rows::readModel`, whose SQL names only project tables. The fourth reads the session layer and is not undoable: the transport and cue settings (`ops_catalog.cpp:1173`, `:1187`; `cue_settings.cpp:25`).

### 1.3 Two patterns that matter for the design

- **Handlers that act differently when replayed.** About a dozen handlers check `OpContext::replay` (`ops.hpp:134-140`). Most do it to skip a check that only a new edit needs, for example `routing.setEnabled` at `ops_catalog.cpp:206` and `device.insert` at `:1981` and `:1992`. Some do it to take a value derived from state out of the recorded inverse instead of computing it again:
  - the tempo change's unwarped clip lengths (`:780-801`),
  - a new track's monitor mode (`:433-447`),
  - routing (`:900-907`),
  - group moves (`:1643-1679`),
  - old clip moves (`:634-652`).

  This is already "Redo replays what was recorded", done by hand op by op. It reads only the log, which is inside the journal. Safe.
- **Row-captured operations.** These are `arranger.splice`, `clip.split`, `clip.join`, `clip.duplicate`, `audioClip.setSource`, `clip.delete`, the `lane.*` operations, `clip.setLane`, the note diff, and the material image restore. Their payload *is* the list of written rows, each with its before and after images. `edit::applyRows` refuses any row whose current value is not the recorded "before" (`edit_rows.cpp:86-88`). Undo swaps before and after (`:271-280`). This is the write half of the transaction object the decision asks for. The read half is missing: rows a preparation read in order to decide, without writing them, are not recorded.

### 1.4 Every operation

Key: **Inv** is how the inverse is built. *sym* means the same operation with the old value. *pair* means a named opposite. *cap* means a captured image. *rows* means captured before/after rows. *—* means the operation cannot be undone. **Out?** says whether anything read lives outside the journal. Lines are where the descriptor sits, on main.

#### Scalar setters, one column on one row (30; generated from one table)

Handlers: `scalarApply` at `ops_catalog.cpp:202-226`, `scalarInverse` at `:229-244`. Each reads the target row's column by id to build its inverse and writes that one column. Read in the code.

| Operation | Table.column | Extra reads | Inv | Out? | Mark | Line |
|---|---|---|---|---|---|---|
| track.rename | tracks.name | — | sym | no | safe | 90 |
| track.setMute | tracks.muted | — | sym | no | safe | 92 |
| track.setSolo | tracks.soloed | — | sym | no | safe | 94 |
| track.setSoloDefeat | tracks.solo_defeat | — | sym | no | safe | 96 |
| track.setArm | tracks.record_armed | — | sym | no | safe; if d13 makes it non-undoable, finding 5 applies | 98 |
| track.setMonitorMode | tracks.monitor_mode | — | sym | no | safe | 100 |
| track.setInput | tracks.input_ref | — | sym | no (stores a port name; reads no hardware) | safe | 102 |
| track.setTimeBase | tracks.time_base | — | sym | no | safe | 104 |
| track.setColor | tracks.color | — | sym | no | safe | 106 |
| track.setLocked | tracks.locked | — | sym | no | safe | 108 |
| track.setAutomationMode | tracks.automation_mode | — | sym | no | safe | 110 |
| track.reorder | tracks.index_in_parent | — | sym | no | safe | 112 |
| device.setEnabled | devices.enabled | — | sym | no | safe | 120 |
| device.rename | devices.name | — | sym | no | safe | 122 |
| device.setLatency | devices.latency_samples | — | sym | no (the plug-in's reported latency is session state and is not read here) | safe | 128 |
| clip.setName | clips.name | — | sym | no | safe | 131 |
| clip.setMute | clips.muted | — | sym | no | safe | 133 |
| clip.setGain | clips.gain_db | — | sym | no | safe | 135 |
| audioClip.setTranspose | audio_clips.transpose_semis | range check on new edits only (`:215-217`) | sym | no | safe | 137 |
| clip.setColor | clips.color | — | sym | no | safe | 139 |
| mixer.setVolume | mixer_strip.volume_db | — | sym | no | safe | 143 |
| mixer.setPan | mixer_strip.pan | — | sym | no | safe | 145 |
| mixer.setWidth | mixer_strip.width | — | sym | no | safe | 147 |
| mixer.setInputGain | mixer_strip.input_gain_db | — | sym | no | safe | 149 |
| mixer.setPhaseInvert | mixer_strip.phase_invert | — | sym | no | safe | 151 |
| mixer.setDelay | mixer_strip.delay_samples | — | sym | no | safe | 157 |
| routing.setGain | routing.gain_db | — | sym | no | safe | 161 |
| routing.setPan | routing.pan | — | sym | no | safe | 163 |
| routing.setEnabled | routing.enabled | routing: another main output, on new edits only (`:205-213`) | sym | no | safe | 165 |
| routing.setPreFader | routing.pre_fader | send taps (`allowSendEdgeTapEdit`, `:232-233`) | sym | no | safe | 167 |

#### Hand-written in `ops_catalog.cpp` (60 undoable)

| Operation | Reads to decide | Writes | Inv | Out? | Mark | Line |
|---|---|---|---|---|---|---|
| controller.bind | controller_maps, automation_lanes (table list, `controller_maps.cpp`) | controller_maps | sym | no | safe | 2374 |
| controller.unbind | controller_maps | controller_maps | pair | no | safe | 2376 |
| media.import | nothing; the row comes from the payload (`media_ops.cpp:247-265`) | media_files | pair | no; the file was read during preparation and the result recorded | safe | 2378 |
| media.unlink | audio_clips, tracks (reference counts), media_files (`:269-286`) | media_files | pair | no | safe | 2380 |
| media.relink | media_files (hash identity) (`:287-318`) | media_files paths and the missing flag, from the payload | sym | no; paths and the missing flag came from the file system during preparation, are recorded, and are rewritten consistently by Save As | safe | 2382 |
| project.setName | project | project | sym | no | safe | 2384 |
| group.setSumming | tracks.kind, group_summing (`:295-341`) | group_summing | sym | no | safe | 2389 |
| group.setSummingFlavor | the same, plus a code table (`findSummingFlavor`) | group_summing | sym | no (code constant) | safe | 2391 |
| group.setSummingDrive | the same | group_summing | sym | no | safe | 2393 |
| group.setFreezeScope | frozen_groups, member tracks incl. record_armed (`freeze_groups.cpp:132`, `:189`) | frozen_groups, tracks.record_armed | sym (captures swapped) | no today | **safe today, faulty after d13** | 2396 |
| track.setFreeze | tracks.record_armed/frozen/freeze_media_id, frozen_renders (`freeze_state.cpp:51`, `:170-171`) | the same | sym (captures swapped) | no today | **safe today, faulty after d13** | 2398 |
| track.create | the payload; on a new edit the monitor mode comes from a code table, on replay from the recorded inverse (`:433-447`) | tracks, mixer_strip; or the full subtree from `contents` | pair | no | safe | 2400 |
| track.setRole | tracks.kind, tracks.role, schema (`:394-428`) | tracks.role | sym | no | safe | 2402 |
| track.delete | the whole subtree, via `captureTrack` (`:498-517`) | deletes the subtree | cap | stored plug-in rows only (finding 4) | **at risk** | 2404 |
| track.setParent | tracks tree, routing; the recorded scope on replay (`:1615-1700`) | tracks, routing | sym (with companions) | no | safe | 2406 |
| clip.create | the payload; `restoreDeleted` when it carries a row (`:557-576`) | clips, audio_clips | pair | no | safe | 2410 |
| clip.delete | the captured clip image (`:584-594`) | rows via `applyRows` | cap | no | safe | 2412 |
| clip.attachAudio | clips.kind, media_files.frames (`:596-611`) | audio_clips | pair | no | safe | 2414 |
| clip.detachAudio | audio_clips (untouched only) (`:612-625`) | audio_clips | pair | no | safe | 2416 |
| clip.move | clips placement, lanes, tempo_map for linear clips; legacy logs use the recorded inverse (`:627-717`) | clips | cap (`_placement`) | no | safe | 2418 |
| clip.resize | the same, plus fades (`:645-713`) | clips | cap | no | safe | 2420 |
| note.insert, note.delete, note.move, note.resize, note.setVelocity | event_streams, note_expression via the note-diff kernel (table list) | the same | pair or sym | no | safe | 2423-2432 |
| note.setMute | clips, event_streams (`note_flags_ops.cpp`, table list) | event_streams | sym | no | safe | 2433 |
| project.insertTempoEvent | tempo_map, plus clips and audio_clips for unwarped lengths on new edits; the recorded lengths on replay (`:738-823`) | tempo_map, clips.length_ticks | pair (plus `_unwarpedLengths`) | no; when no id is given SQLite picks one, which is derived from journaled state | safe | 2436 |
| project.removeTempoEvent | the same | the same | pair | no | safe | 2438 |
| project.insertTimeSignature | time_signature_map | the same | pair | no | safe | 2440 |
| project.removeTimeSignature | the same | the same | pair | no | safe | 2442 |
| chain.create | device_chains | device_chains | pair | no | safe | 2445 |
| chain.delete | device_chains and its contents | the same | pair | stored plug-in rows of the devices in it (as finding 4) | **at risk** | 2447 |
| device.insert | device_chains and tracks, on new edits only (`:1976-2037`) | devices, plugin_params, plugin_state, panels, route | pair | no | safe | 2450 |
| device.remove | devices plus stored params, state, panel, route (`:2051-2096`) | deletes them | pair (with `contents`) | stored plug-in rows (finding 4) | **at risk** | 2452 |
| device.move | devices.chain_id/ord | the same | sym | no | safe | 2454 |
| device.setParam | plugin_params (`:2128-2206`) | plugin_params | sym | plug-in live value (finding 2) | **at risk** | 2458 |
| device.loadState | plugin_state; state_blobs installed in the same transaction (`op_transaction_resources.cpp:235-271`) | plugin_state | sym | plug-in live state (finding 3) | **at risk** | 2460 |
| device.setPanel | device_panels, device_panel_params (`:1960-1970`, `:2275-2300`) | the same | sym | no | safe | 2465 |
| device.setExpressionRoute | device_expression_routes (`:2301-2335`) | the same | sym | no | safe | 2467 |
| device.setPreset | devices.preset_name (`:2344-2365`) | the same | sym | no | safe | 2469 |
| routing.connect | routing, tracks; the recorded inverse on replay (`:909-1008`) | routing (+ taps) | pair | no (MIDI port names are stored text) | safe | 2472 |
| routing.disconnect | routing (whole row) (`:1010-1050`) | routing | pair | no | safe | 2474 |
| remark.add | the payload, including `created` (`:1051-1083`) | remarks | pair | no | safe | 2479 |
| remark.remove | remarks | remarks | pair | no | safe | 2481 |
| remark.edit | remarks.text | the same | sym | no | safe | 2483 |
| remark.resolve | remarks.resolved | the same | sym | no | safe | 2485 |
| marker.create, marker.delete, marker.move, marker.rename, marker.setColor, marker.resize, marker.setNote, marker.setPrompt | markers, marker_details (`marker_ops.cpp`, table list) | the same | pair, sym or row | no | safe | 2488-2495 |
| clip.setStartMarker, clip.setEndMarker, clip.setLoop, clip.setTimeSignature, clip.setScale | clips, clip_properties, audio_clips, clip_playback_details, tempo_map, schema (`clip_property_ops.cpp`, table list) | clip_properties and the like | cap (one shared inverse) | no | safe | 2512-2516 |

#### Other op modules (51 undoable)

| Operation(s) | Reads to decide | Writes | Inv | Out? | Mark | Descriptor line |
|---|---|---|---|---|---|---|
| arranger.splice | captured rows; **session_state `transport.loop`** | rows via `applyRows`; **session_state** | rows (+ the loop swapped) | **yes** | **faulty** (finding 1) | `clip_edit_ops.cpp:336` |
| clip.split / clip.join | captured rows, checked (`:201-263`) | rows | pair | no | safe | `:337-338` |
| clip.duplicate | captured rows | rows | pair (clip.delete) | no | safe | `:339` |
| audioClip.setSource | captured row; media_files on new edits only (`:308-327`) | audio_clips | rows | no | safe | `:340` |
| clip.setFades | clips, tempo_map, clip_playback_details, clip_warp_fade_domains (`:22-179`) | the same | cap (`_restore`) | no | safe | `:341` |
| lane.create, lane.delete, lane.reorder, lane.rename, lane.setMute, clip.setLane, lane.restore | clips, lanes (table list; `allowedState` at `take_lane_ops.cpp:134`) | rows via `applyRows` | rows (`lane.restore`) | no | safe; see the note on auditioning below | `take_lane_ops.cpp:156-162` |
| automation.writePoints, automation.deletePoints, automation.movePoints, automation.setCurve, automation.restoreData | automation_lanes, automation_data, clips (table list) | automation_data, segment ranges | cap | no | safe | `automation_edits.cpp:391-399` |
| automation.createLane, automation.deleteLane, automation.clearLane, automation.setLaneEnabled, automation.setLaneVisible, automation.setDefaultValue, automation.restoreLane | automation_lanes, automation_data (table list) | the same | cap (`restoreLane`) | no | safe | `automation_lanes.cpp:228-234` |
| cc.write, cc.delete, cc.restoreStream | clips, event_streams (table list) | event_streams | cap | no | safe | `controller_lanes.cpp:346-350` |
| capture.createMidi | clips, event_streams, note_expression, tracks (`midi_capture.cpp:126-219`) | the same | cap | no | safe | `midi_capture.cpp:396` |
| note.applyDiff | event_streams, note_expression, schema (table list) | the same, via `applyRows` | cap | no | safe | `note_diff.cpp:870` |
| note.quantize, note.transpose, note.restoreNotes | clips; event streams through `Store::getEventStream` (`note_transforms.cpp:94-108`); the grid comes from the payload | event_streams | cap (`restoreNotes`) | no | safe | `note_transforms.cpp:273-277` |
| mixer.setPanMode, mixer.setPanLeft, mixer.setPanRight | mixer_strip, mixer_pan_settings | the same | sym | no | safe | `split_pan_ops.cpp:61-63` |
| return.setSendTap, routing.setSendTap | tracks, routing, return_send_taps, routing_send_taps | the taps | sym | no | safe | `return_send_tap.cpp:344-345` |
| routing.setKeyTap | devices, routing, routing_key_taps, tracks | routing_key_taps | sym | no | safe | `device_key_routes.cpp:58` |
| pluginRef.register, pluginRef.unregister | the payload's row; plugin_refs (`builtin_insert.cpp:131-150`) | plugin_refs | pair | no | safe | `builtin_insert.cpp:157-158` |
| track.setRecordQuantize, track.setPlayQuantize, track.setKeepMonitoringLatency, track.restoreRecording | tracks, track_recording_options, schema | track_recording_options | cap (`restoreRecording`) | no | safe; no other undoable op reads these, so SC-280 can take them out of Undo without harm (by table list) | `track_recording.cpp:73-76` |
| tuning.create, tuning.delete, tuning.replace, project.insertKeyEvent, project.removeKeyEvent, project.setKeyScale | tuning and key_map tables | the same | pair or cap | no | safe | `tuning_ops.cpp:151-156` |

#### Not undoable (17) and internal (1)

| Operation(s) | Reads | Writes | Mark | Line |
|---|---|---|---|---|
| cue.setMode, cue.setOutput, cue.setVolume, cue.setTrack, cue.setReference, mixer.setMainOutput, mixer.setSoloInPlace | session `cue.controls`; tracks.kind (`cue_settings.cpp:25-64`) | session_state `cue.controls` | fine: the session may read the journal, never the reverse | `ops_catalog.cpp:2497-2510` |
| transport.play, transport.stop, transport.seek, transport.setRecord | nothing | nothing (one log row, outside the tree) | fine | `:2519-2535` |
| transport.setLoop, transport.setMetronome, transport.setMetronomeOptions, transport.setCountIn, transport.setPunch, transport.setSongStart | the previous session value (`:1169-1237`) | session_state | fine. But `transport.setLoop` writes the value that `arranger.splice` reads (finding 1). | `:2525-2540` |
| history.root | — (Read scope, no handler) | — | fine | `history_roots.cpp:12` |

**Totals.** 141 undoable: 1 faulty, 5 at risk, 2 that become faulty after d13, and 133 safe. The 5 at risk all depend on a plug-in's live state: `device.setParam`, `device.loadState`, `device.remove`, `track.delete` and `chain.delete`. No operation reads the clock, random numbers, the file system or settings.

**A forward note for take lanes (ADR-0269 d4).** Which lane is being listened to is held in memory only: `auditionedTakeLanes_`, cited in this folder's `take-lanes-spec.md`, which I did not re-check. No operation reads it today. The comp itself is clips on the main lane and is journaled. Under d10, no future comping operation may read the auditioned lane. It has to be passed in the payload, the way §7.2 of OPS.md already requires for the selection.

---

## Part 2. Making it impossible to get wrong

### 2.1 Why "journal only" is enough

There are three windows in which a read could go stale:

1. **Inside one commit.** A handler runs inside the commit's single SQLite transaction (`ops.cpp:576`), on the owner thread. Nothing can change between its read and its write. No versions are needed here.
2. **Between preparing an edit and committing it.** This covers a gesture, an agent's proposal, or a built-in insert prepared off the owner path. Here a recorded read must be checked at commit. Today there are three coarse or partial checks for this (2.2).
3. **Across time: Undo, Redo, and moves in the history list.** History restores journaled state exactly. So if every read is of journaled state, the handler sees the same values again and does the same thing. Any read of a value that changes without a step can differ, and then the replay either refuses or does something new. That is F1. The rule in d10 is exactly what makes window 3 safe. Checks during replay then only detect bugs; they should never fire.

The undo head is already a version stamp of the whole journaled state. Only the journal writes project tables (1.1). Operations that cannot be undone do not move the head (`ops.cpp:730`, `:762`). So "the head has not moved" proves that no journaled row has changed. It proves nothing about `session_state`. That is why reading the session layer from an undoable operation is unversioned by construction.

### 2.2 What today's commit path already does

| Piece | What it records or checks | Where | Covers |
|---|---|---|---|
| `CommitOptions::expectHead` | refuses unless the head is as the preparer saw it; checked inside the transaction | `ops.cpp:582-584` | all journaled reads at once (coarse but exact). Used by agent changesets, gestures, device copy/remove, hot-swap, built-in insert (`changeset.cpp:506`, `ui/project_document.cpp:1849`, `:2148`, `builtin_insert.cpp:170`) |
| `OpRowGuard`, `OpRowSetGuard` | an exact typed row (or its absence), or an exact row set, must still match | `op_transaction_resources.cpp:195-223` | gestures only. The callers declare the guards by hand. The table list is wrong (finding 7). |
| Presentation image | the whole material image must match | `op_transaction_resources.cpp:224-234` | gestures. It includes four session keys (finding 6). |
| Captured rows (`edit_rows`) | the **write set** with before and after images; refuses if current ≠ before; Undo swaps the images | `edit_rows.cpp:70-99`, `:179-280` | row-captured operations, on a new commit and on replay |
| Inverse built before apply | the state about to be overwritten, in the same transaction | `ops.cpp:692-710`; OPS.md §6.1 | every undoable operation |
| Replay metadata | lets a handler use recorded values instead of deriving them again | `ops.hpp:118-140`; `history.cpp:119-123` | about a dozen handlers, by hand |
| Freeze validation | refuses a commit that leaves frozen tracks inconsistent | `ops.cpp:798-806`; `freeze_state.cpp:56-109` | reads journaled tables only |

What does **not** exist:

- **No read set.** The rows a preparation reads to decide, without writing them, are not recorded. Examples are the tempo map used to place a linear clip, a lane's owner, and "does this track already have a main output". On the window's synchronous path this is fine. On a delayed path only `expectHead` covers them.
- **No declaration.** A descriptor (`ops.hpp:142-170`) says nothing about which tables it may touch. `OpRegistry::selfCheck` (`ops.cpp:157-217`) has nothing to check.
- **No net.** A handler receives the whole `Store` and the raw `SQLite::Database` (`ops.hpp:134-140`; `ops.cpp:570`; `history.cpp:120`) and can query any table. Enforcement is "code review plus the replay test" (OPS.md §7.4), and the replay test has a hole (finding 8).
- **Redo runs the handler again.** `history.cpp:119-123` calls `apply` on the logged payload. For row-captured operations the payload *is* the write set, so that is a replay of recorded writes. For the rest (scalars, the note kernel, automation, clip moves) the handler derives its writes again from state. This is correct only while the rule holds, and nothing compares the result with what happened the first time.

### 2.3 The design

One idea in four layers. Each layer works without the next.

**Layer 1. Declared tables on every descriptor.** Add `reads` and `writes`, as spans of table names, to `OpDescriptor`. Extend `OpRegistry::selfCheck` so that the process refuses to start when any of these holds:

- an undoable operation declares a read or a write of an out-of-journal table (`session_state`, `ui_view`, `window_state`, `adi_meta`, `session_lock`, the `ops`/`op_*`/`history_*` tables);
- an operation that cannot be undone declares a write to a journaled table;
- a declared name is not a table in `schema.sql`. A generated list, so the stale names of finding 7 cannot recur.

Part 1.4 is the first draft of every declaration.

**Layer 2. A runtime net in SQLite itself.** Around each `buildInverse` and `apply` call, in `ops.cpp:697-711` and in `history.cpp` `applyOne` at `:119-123`, install `sqlite3_set_authorizer` on the connection. Also install it in the scratch run of gesture previews. The callback sees every table and column a statement reads and every insert, update and delete, at the moment the statement is prepared. It returns:

- **deny** for any table outside the descriptor's declared lists;
- **deny always** for the out-of-journal tables;
- **deny** for `PRAGMA database_list` (it exposes the file path).

The tests already use the authorizer (`tests/test_history_compaction.cpp:481-484`), so it is compiled in (read in the code). A denied statement fails at prepare. The handler returns an error, and the commit or the replay rolls back with a message that names the operation, the table and the action. This is d10's "a test fails when an operation reads something it did not state", at table level. It costs one callback per statement prepared, and nothing per row (my inference about the cost).

**Layer 3. A transaction object for the delayed path.** This is where "keys and versions on reads" pays off. `edit::RowEdits` (`edit_rows.cpp:281-303`) is already the one object through which a time edit, a split or a comp *plans* its writes. Every read in such a plan goes through `RowEdits::currentKey` (`:284-286`). Make that object record, for each key it reads, the exact row image. The image is the version: no schema change, and the same exact typed comparison `validateOpRowGuards` already does. Then emit `OpRowGuard`s for read-but-not-written rows automatically, beside the before-images it already writes. Commit then refuses a stale read set by the existing code path (`ops.cpp:585-590`).

- For non-row reads in a plan (a whole tempo map, a row set), record an `OpRowSetGuard` the same way.
- Fix the guard table list (finding 7) first.
- Take the session keys out of the presentation guard (finding 6). Keep them in the image that is *shown*, `viewBytes` at `gesture_preview.cpp:118`, and drop them from the bytes that are *compared*.

**Layer 4. Redo checks what it repeats.** At the first apply, record a digest of the write set in the op's log row. That is the hash of every row's after-image the operation touched, about 32 bytes. Redo runs the handler as today and compares. A mismatch means the handler read something that changed. In tests that is a failure. In the released program the Redo is refused with a name, never carried out differently.

How to collect the write set:

- the SQLite session extension, which PLAN row C2 already proposes enabling for touch sets (`docs/PLAN.md:1506`);
- or, for tests only, temporary triggers that log writes.

Note that freeze validation looks for triggers on `tracks`, `mixer_strip` and `project` (`ops.cpp:802-805`). Test triggers would push it off its fast path. That is harmless but slower (read in the code). Replaying recorded after-images for *every* operation, instead of a digest, would make Redo purely mechanical. It would also grow the log by a full row image per step. Note streams and device states are the large ones (my inference). A digest gets the same safety for the cost of a hash.

### 2.4 A compile-time wall: what it would need, and whether it is realistic

A full wall would need three things:

1. Handlers that cannot name an out-of-journal table.
2. No way to reach `Store` or the session layer from a handler.
3. No reachable mutable globals, clock, random numbers or files.

The first is not reachable in C++ here. Handlers write SQL as strings, and the compiler cannot see a table name inside a string (read in the code: every handler builds `SQLite::Statement` from text). Rewriting about 140 handlers onto a typed table API is out of proportion. Part of the wall is realistic:

- **Take `Store&` out of `OpContext` for undoable operations.** Only two places in undoable handlers use it: `note_transforms.cpp:94-108` (three calls) and `freeze_groups.cpp:178` (one). Give them database-level overloads. The ephemeral transport and cue handlers get a separate `SessionOpContext`. After that, `readTransportSettings(const Store&)` and `readCueSettings(const Store&)` cannot be called from an undoable handler: it is a compile error.
- **A source check for C++ ambient reads.** A short script in CI forbids `<chrono>`, `<random>`, `<filesystem>`, `settings/`, `engine/session.hpp` and `ui/` in handler-only files. This needs one split first: `media/media_ops.cpp` mixes handlers (`:247-318`) with import preparation that reads files (`:318-`), so the handlers move to their own file. `clip_commands.cpp` is preparation, not handlers, and is not covered by the check.
- **The globals that remain are constants** (the registry, the built-in catalogue, the summing flavours) and one thread-local guard (`audio::onAudioThread`). They are allowed.

So: the authorizer net (layer 2) plus the narrower context and the source check. That is realistic. A true compile-time wall over SQL is not.

---

## Part 3. The work, as a list an engine seat can take

In order. Each item is independent of the ones after it unless stated.

| # | Item | Files | Operations touched | Size |
|---|---|---|---|---|
| W1 | Merge the review chain's F1 fix (`c590fab36`, `c6129be8e`) with its test `loopSetAfterTimeEdit`. It is the stopgap until W6. | `clip_edit_ops.cpp`, `tests/test_clip_edit.cpp` | arranger.splice | merge only |
| W2 | Close the replay test's hole. Vary `transport.loop`, `transport.metronome`, `transport.metronomeOptions`, `transport.countIn`, `transport.punch`, `transport.songStart`, `cue.controls` and `devices.reported_latency` between the two projects. Add a time edit over a loop to the corpus. Today it should fail on main (my inference: the second project refuses the time edit or ends with a different loop). | `tests/test_replay.cpp:339-360`, `:108` | none | small |
| W3 | Fix the guard table list: generate it from the real schema, drop the 11 names that are not tables, and add the missing tables. | `op_transaction_resources.cpp:123-129` | none | small |
| W4 | Compare the presentation guard without the session keys, and keep them in the shown image. | `engine/gesture_preview.cpp:39`, `:51`, `:479`; `op_transaction_resources.cpp:224-234` | none (gestures) | small |
| W5 | Declare `reads` and `writes` on every descriptor, and add the selfCheck rules (2.3, layer 1). Mechanical, one line per operation, from part 1.4. | `ops.hpp:142-170`, `ops.cpp:157-217`, all 21 op files | 158 declarations (141 undoable, 17 not) | medium, mechanical |
| W6 | Decision 9 itself. The loop's and the punch's positions move to a journaled project row; the on/off switches stay in `session_state`. `arranger.splice` loses its `loop` field: the time edits write the new row through `RowEdits` like any other (`clip_commands.cpp:897-911`, `:1031-1045`). Old logs that carry `loop`: rewrite them at open into ordinary row changes. Save As already rewrites logged media payloads (`project_files.cpp:262-285`), so there is a precedent. The chain's `replayedLoop` then goes. | schema and migration, `clip_edit_ops.cpp:264-291`, `clip_commands.cpp`, `transport_settings.cpp`, `ops_catalog.cpp:1169-1181` | arranger.splice (code); transport.setLoop and transport.setPunch (their positions become undoable operations) | medium |
| W7 | The authorizer net (2.3, layer 2) in the journal, in history replay and in the preview scratch run. On in every test. Your choice **B** decides the released program. | `ops.cpp:697-711`, `history.cpp:119-123`, the gesture preview run | none (the net) | small to medium |
| W8 | The narrower context: no `Store&` for undoable handlers, a `SessionOpContext` for the 17 ephemeral ones, and the source check in CI. First split the handlers out of `media/media_ops.cpp`. | `ops.hpp:134-140`, `note_transforms.cpp:94-108`, `freeze_groups.cpp:178`, `cue_settings.cpp`, `ops_catalog.cpp:1167-1239` | 2 places in undoable handlers, 17 ephemeral handlers | small to medium |
| W9 | The fuzz test (part 4). | new `tests/test_undo_fuzz.cpp` | none | medium |
| W10 | The read set in `RowEdits` (2.3, layer 3): record read keys with their row images and emit guards automatically. | `edit_rows.cpp:281-303`, `edit_plan.cpp` | the row-captured operations' producers | medium |
| W11 | The write digest checked on Redo (2.3, layer 4). Tests first, through temporary triggers. The released program waits on PLAN C2 (the session extension). | `ops.cpp`, `history.cpp`, the schema (one column, or a tag) | none | medium |
| W12 | Before decision 13 lands, Freeze must stop depending on arm. Answer **A** decides how. | `freeze_state.cpp:51`, `:170-181`; `freeze_groups.cpp:132`, `:187-195` | track.setFreeze, group.setFreezeScope, track.setArm | small to medium; blocked on the Live reading of SC-280 |
| W13 | Decision 8 (the plug-in window's step) closes findings 2 to 4 at their source. The handlers stay. The work is in the document and window lifecycle. | `ui/project_document.cpp:1272-1340`, `engine/param_ops.cpp` | device.setParam, device.loadState, device.remove, track.delete, chain.delete (callers) | large; its own queue |

Count: handler code changes now in **one** operation (W6), with two more after the arm decision (W12). One-line declarations in all **158** operations that change anything (W5). About eight small to medium items around them.

---

## Part 4. The fuzz test

**File.** A new `tests/test_undo_fuzz.cpp`, built like `tests/test_history_retention_fuzz.cpp`. That file already has a seeded xorshift generator (`struct Random`, about lines 33-45) and an independent collector of typed rows that does not use the digest code (`material`, from line 51). The collector must be widened to every journaled table, from W5's list. After W6 that includes the new loop-position row.

**Fixture.** A small song:

- three tracks (audio, MIDI, a group with a return);
- an audio clip on a short test sample, Warp on and off;
- a MIDI clip with notes and a pitch-wheel lane;
- two tempo changes and a 3/4 bar;
- two locators;
- a loop set over bar 2 to 4;
- a device with stored parameters and a state blob;
- a small Undo budget, so compaction runs too.

**Steps.** For each seed, about 200 steps, each drawn at random. Real producers are used for the edits, so the payloads are the ones the window makes.

| Kind | Drawn from |
|---|---|
| An edit (one Undo step) | Insert Silence and Delete Time across and beside the loop; split; duplicate; move and resize (musical and linear); a note diff; quantize; a tempo insert or remove; a marker create, move or delete; an automation write or move; volume and pan; track create, delete or duplicate; device insert, remove or parameter; a take-lane copy to the main lane |
| A control with no step | Loop on/off and the brace moved; metronome and its options; count-in; punch; song start; each `cue.*`; main output; solo-in-place; play, stop, seek |
| A history move | Undo 1 to 3; Redo 1 to 3; a move to a random point in the history list; a new edit right after an Undo (a fork) |
| Save and reopen | Close and open the same file. Every tenth time, Save As into another folder and open that, which exercises the rewrite of media paths |

**The oracle.** Keep a map from each history point (the head) to the collected material at that point.

- After an edit: store the material under the new head.
- After a control with no step: the material and the head are unchanged. Only that control's session value changed, and it equals what was set.
- After any history move to point P: the material equals the stored material at P exactly. That means byte for byte, with typed values, REAL compared as bits, and blobs byte by byte. The values of the controls with no step are unchanged by the move: the loop switch stays as set, as F1's fix and d9 intend. Undo and Redo must not refuse. The only exceptions are the named fences of an open gesture (OPS.md §6.4). Any other refusal is a failure, because that is F1's symptom.
- After save and reopen: the material, the head, the branches and the session values are all as before the save. Undo and Redo then reach every point they reached before.
- At the end: replay the logged edits onto a blank project whose session values are all different, and compare the digests (the W2 test, on random input).

**Running it.** The authorizer net (W7) stays on throughout, so an undeclared read fails at once and names the operation. A failure prints the seed, the step number and the last ten actions. In the ordinary suite: 20 fixed seeds × 200 steps. A long run with more seeds goes under its own label. Before W6 the test is expected to fail on main at the first "time edit, Loop click, Undo" sequence. That proves it can see F1.

**Pictures.** This work designs no surface, so no picture has to settle anything. The wording of the message when an edit is refused under choice B is copy for the window, to be agreed with the rest of its text.

---

## For the director

**A. The arm switch when you undo a Freeze.** This only applies if Live 12 keeps arm out of Undo, which SC-280's reading decides.

Freezing disarms a track. Suppose you then arm or disarm it, and press Undo.

- **(a) Recommended.** Undo brings back the freeze state and leaves the arm switch as you last set it. This is the same rule as the loop switch in F1: Undo never throws away a switch you set after the edit. Cost: two operations change (W12), a small job.
- **(b)** Undo also puts the arm switch back as it was when you froze. Cost: arm then sits half in and half out of Undo, and the trap of finding 5 has to be guarded in its own way.

Reply "A a" or "A b".

**B. What the released program does when the safety net finds an edit that reads something outside Undo.**

In tests it always fails, either way.

- **(a) Recommended.** The edit is refused with a short message and nothing changes. Cost: a case the tests missed shows up as a refused edit you have to report.
- **(b)** The edit goes through and the program only logs it. Cost: that step may later refuse to undo, which is exactly what F1 did to you, and you would find out only then.

Reply "B a" or "B b".

## Open questions

1. Is SQLite's session extension (or its pre-update hook) compiled into the vendored amalgamation? PLAN row C2 (`docs/PLAN.md:1506`) proposes turning it on. I did not check the build flags. It decides how W11 collects the write set in the released program.
2. Does SQLite call the authorizer for the child rows a foreign-key cascade deletes? My inference is yes, since cascades run as internal triggers. I did not verify it. A ten-line test settles it before W7 relies on it for `track.delete` and `clip.delete`.
3. The review's last full-suite run at the chain head `6245622ae` was started on 28 November at about 20:30 and not waited for. Its result is not in the log.
4. How many saved projects already hold `arranger.splice` rows with a `loop` field? Any time edit made while a loop existed wrote one. W6's rewrite at open has to handle them. I cannot count them by reading.
5. A Loop click (an operation that cannot be undone) runs history compaction. Only play, stop and seek skip it (`ops.cpp:773-787`). It changes nothing in the song, but the fuzz test should expect compaction at those moments too.
6. I read 12 of the op modules by their table lists rather than handler by handler (marked "table list" in 1.4). A seat filling in W5 will read each handler anyway, and should note anything that disagrees with this inventory.
