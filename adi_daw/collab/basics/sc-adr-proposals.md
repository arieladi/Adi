# ADR proposals in full: SC-562, SC-607, SC-628 (14 December)

Full revised proposals behind the summaries in sc-research-log.md. Each was drafted read-only against main ff98a3dc0, checked by a skeptic, then revised. The file:line citations refer to that commit. Proposals only: nothing is coded. For win.


## SC-562 (docs/SANITY-CHECK.md:816) asks for two things. Rec-Q

### row
SC-562 (docs/SANITY-CHECK.md:816) asks for two things. Rec-Q, and the Settings default that new tracks inherit, should offer Live's nine Record Quantization choices: No Quantization, 1/4, 1/8, 1/8T, 1/8 + 1/8T, 1/16, 1/16T, 1/16 + 1/16T and 1/32 (docs/LIVE-REFERENCE.md:412-413, Live 12 manual ch. 19). Proposed as ADR-0286, the next free number (collab/RESERVATIONS.md:50). The ADR also adds its line to docs/DECIDED.md (tools/validate_schema.py:705-725, check 8b) and its row to collab/README.md "Reserved ADR numbers" (README.md:131, check 8).

Today the four grids are a CHECK on a shipped table. record_grid has CHECK (record_grid IN ('1/4','1/8','1/16','1/32')) at docs/format/schema.sql:261, and play_grid has the same CHECK at :263. Widening it changes the DDL of an existing table, which ADR-0144 d3 does not allow "without a different mechanism and its own ADR" (docs/DECISIONS.md:9328-9333). validate_schema.py check 9 fails on any DDL change except the 1.9 sample-rate default (tools/validate_schema.py:766-781). The ADRs also refuse to widen a CHECK within a minor (DECISIONS.md:11901, 12747).

The smallest change leaves that CHECK alone. It adds the triplet part as one whole new table in an additive minor, so no existing value needs mapping.

Rejected options:
- **Widen the CHECK.** This needs a 1.9-style rebuild of the table (docs/format/SPEC.md:1658-1664) and a new exception in check 9. An older build would also read '1/8T' in a column it knows. Its trackRecordingGridTicks returns 0 for an unknown token (src/adi/track_recording.cpp:195-201), so Rec-Q would silently stop working, against SPEC §11's rule that an unknown enum value falls back to the default (SPEC.md:1622).
- **ALTER ADD COLUMN.** A minor adds only whole objects (DECISIONS.md:11981, 12068).
- **A track-scoped `extensions` row.** It has no foreign key, and track delete captures extension rows only for clips (src/adi/track_image.cpp:215-224). An older build would leave an orphan that `check` reports (src/adi/check.cpp:64).
- **session_state.** That holds performance state, not authored state (src/adi/track_recording.hpp:15-16).

Meaning of the two mixed choices. ADI already ships 1/8 + 1/8T and 1/16 + 1/16T in Clip View's Quantize as the union of the two grids (src/juce/ui_clipview.hpp:641-642). A note goes to the nearest straight or triplet line, and an exact tie goes to the later line (src/adi/note_transforms.cpp:146-168). For 1/8 + 1/8T the lines are at 0, 1/3, 1/2 and 2/3 of a beat. For 1/16 + 1/16T they are at 0, 1/6, 1/4, 1/3, 1/2, 2/3, 3/4 and 5/6. kPPQ divides exactly by 2, 3, 4, 6 and 8. Rec-Q adopts the same rule. What Live itself does is open question 1.

### stored
**Minor and number.** Main is at 1.24 (src/adi/store.hpp:55; RESERVATIONS.md:19). 1.25 to 1.31 are reserved and 1.32 is free (RESERVATIONS.md:25-33). The proposal reserves 1.32 and ships under it. It is staged like the other pending minors:
- docs/format/pending/track-record-quantize-1.32.{md,sql}, beside clip-pitch-edits-1.27 and track-routing-1.31.
- A constant `kRecordQuantizeSchemaUserVersion = 1032` beside store.hpp:57-59.
- A guarded migration step `if constexpr (kUserVersion >= 1032)` adding {"track_record_quantize_triplets"}, in the pattern of src/adi/store.cpp:563-575.
- It is switched on only when 1.25 to 1.31 are all on main: check 9 needs a frozen history/schema-1.N.sql for every lower minor (validate_schema.py:752-757; RESERVATIONS.md:19, 37).

**If it is ready earlier.** Ready basics work does not wait behind a number; win lands or renumbers (RESERVATIONS.md:19, 37). There are two possible renumbers:
- **(a) 1.26, after Session View. Win's call.** 1.26 to 1.31 move up by one. That moves the staged constants 1028→1029 and 1031→1032 (store.hpp:58-59), the pending file names (midi-output-1.28, track-routing-1.31; pitch 1.27 too), and routing's marker min_reader 1031→1032 (docs/format/pending/track-routing-1.31.md:13-14).
- **(b) 1.25, ahead of Session View.** This crosses ADR-0278 d9 ("Session View takes 1.25", DECISIONS.md:22164) and ADR-0272 d8 (DECISIONS.md:21505), the director's answer H that Session View takes the next step of the stored format. It is the director's decision, not win's. If he allows it, both ADRs are amended, and Session's 1025 constant also moves.

Whatever number it ships under, the predecessor's schema is frozen first. history/ currently ends at schema-1.23.sql, so bumping past 1.24 needs history/schema-1.24.sql (validate_schema.py:752-757).

**What is stored.** One STRICT table with no trigger and at most one row per track:
```
CREATE TABLE track_record_quantize_triplets (
  track_id INTEGER PRIMARY KEY REFERENCES track_recording_options(track_id) ON DELETE CASCADE,
  grid TEXT NOT NULL CHECK (grid IN ('1/8T','1/8+1/8T','1/16T','1/16+1/16T'))
) STRICT;
```
- track_recording_options.record_grid always holds the straight base, so the unchanged CHECK holds: 1/8T and 1/8+1/8T store '1/8'; 1/16T and 1/16+1/16T store '1/16'.
- The effective choice is:
  - record_enabled=0 gives No Quantization, shown as "Free" (src/adi/ui/recording_edits.hpp:52).
  - Otherwise, a triplet row whose base equals record_grid gives the row's grid.
  - Otherwise, record_grid.
- A row whose base does not match (only an older build can cause that) is ignored.
- The foreign key goes to the options row, so deleting the track cascades tracks → options → triplets. track.restoreRecording deleting the options row also removes the triplet row (track_recording.cpp:30-38).
- The table has a primary key and no trigger, so the generic FK closure captures it for track delete, Undo and duplicate (track_image.cpp:52-102, 162-205). It is not in the duplicate ignore list (track_image.cpp:127-130).

**Ops.** track.setRecordQuantize {id,on,grid?} (docs/OPS.md:489-492) gains `triplets`, which has three states and follows `grid`:
- **grid absent or null:** record_grid and the triplet row are both kept. This is the documented retain rule (OPS.md:492; docs/ENGINE-TRACK-RECORDING.md:12-13). So {on:false} then {on:true} on a 1/8T track gives 1/8T again. `triplets` without `grid` is refused.
- **grid present, `triplets` absent or "none":** the straight grid, and the row is deleted. An old-shape op that names a grid (a 1.24 op log, or an agent using the 1.14 contract) means the straight grid. This is also how 1/8T becomes straight 1/8.
- **grid present, `triplets` "only" or "with":** the base grid plus the row. This is valid only with grid 1/8 or 1/16, and is refused otherwise.

track.setPlayQuantize does not declare `triplets`, so it ignores the field (tests/test_track_recording.cpp:54-59).

The inverse, track.restoreRecording {id,row?} (OPS.md:494), gains `triplets`, which the new build always writes:
- null restores absence.
- An object restores the row.
- Absent (an inverse written by a pre-1.32 build) leaves the row alone.

It stays one op and one Undo step, "Change Record Quantization" (recording_edits.hpp:66-67).

**Grid validation stays separate.** trackRecordingGridTicks and gridValid stay at the four straight grids (track_recording.cpp:17, 195-201). They validate `grid` for both Rec-Q and Play-Q (:45-47), and Play-Q's engine reads them (src/adi/engine/session.cpp:1905-1906). So '1/8T' passed as `grid` to either op is refused cleanly before any write, never as a raw CHECK error. A new resolver, `recordQuantizeGrids(options) -> {grid, alternate}`, serves only Rec-Q, replacing the call at src/adi/ui/project_document.cpp:4303 and in recording_commands.cpp:2182-2230.

TrackRecordingOptions gains `recordTriplets`, read by a LEFT JOIN in store_rows.cpp:301-309 and in readTrackRecordingOptions (track_recording.cpp:203-213), and exposed in the snapshot. A helper returns the effective token, which the UI's no-edit check uses (recording_edits.hpp:61-62).

Play-Q, play_grid and its CHECK are not changed. SC-562 concerns Record Quantization only (SANITY-CHECK.md:816).

**No essential marker and no min_reader.** Rec-Q acts only when a take lands (recording_edits.hpp:48-49), never on playback. The Auto Fades precedent is at SPEC.md:1783-1785. Compare routing's marker, which exists because routing changes playback (track-routing-1.31.md:13-15).

**Settings default (settings.json, not the song).** The `record.quantize` list grows from {off,1/4,1/8,1/16,1/32} (src/adi/settings/registry.cpp:943-946) to the nine values. The default stays 1/16 (ADR-0132 d8, DECISIONS.md:8823-8826), and kSettingsSchema is unchanged. trackRecordingDefaults (track_recording.cpp:214-222) emits the base grid plus `triplets`. The New-project seed, which inserts directly (src/adi/store.cpp:846-850), also inserts the triplet rows for tracks 2-5.

### olderSongOnLoad
An older song loads with every Rec-Q choice it had. No stored value maps to anything new, and no recorded note moves.

**Opening a 1.0-1.31 file:**
- **Writable:** it is upgraded in one transaction under ADR-0144 d1 (DECISIONS.md:9316-9323; store.cpp:585-640), which creates the empty triplet table. No row is written.
- **No safety copy possible:** it opens read-only instead (ADR-0278 d4; tests/test_migrate.cpp:490-496).
- **Read-only:** the table reads as an empty TEMP table (ADR-0144 d4, DECISIONS.md:9334-9341).

**Per track:**
- record_enabled=0 → No Quantization, shown "Free".
- record_enabled=1 with '1/4', '1/8', '1/16' or '1/32' → that same choice.
- No options row (this includes every pre-1.14 file) → 1/16, on. These are the fixed defaults (track_recording.hpp:27-33; SPEC.md:1642-1646).
- No old value becomes a triplet or mixed choice.

**Unchanged:** play_grid and Play-Q values; the notes of earlier takes (Rec-Q applies only to a landing take, as its own Undo step: recording_edits.hpp:48; LIVE-REFERENCE.md:55).

**Settings file:** a stored off, 1/4, 1/8, 1/16 or 1/32 keeps its meaning. A missing key gives 1/16 (registry.cpp:946; src/adi/settings/store.cpp:213-221). The file is not rewritten, because save merges only changed keys (settings/store.cpp:276-284).

### olderBuildWithNewerSong
**The rules.** SPEC §11: when schema_minor is greater than the reader's, the reader opens read-write and preserves unknown tables and columns (SPEC.md:1617). Only a newer major opens read-only (:1616). A newer minor is never upgraded, downgraded or re-versioned (SPEC.md:1672-1673; ADR-0144 d5, DECISIONS.md:9342-9345).

**What a pre-1.32 build does, by open path:**
- **Interactive Store::open (exclusive=false, store.cpp:955-957):** read-write, and it degrades. It does not know the triplet table and reads only record_grid, which always holds a valid straight base. A 1/8T or 1/8+1/8T track records at straight 1/8, and a 1/16T or 1/16+1/16T track at straight 1/16. Its header shows that straight grid. Playback, render and export are identical, because Rec-Q changes only takes recorded in that build, so no marker is needed. SPEC's unknown-enum rule (SPEC.md:1622) never applies, because no known column holds an unknown value.
- **Headless apply (Store::openForHeadlessApply, store.cpp:960-961, used by `apply` at src/main.cpp:320):** it refuses with SchemaTooNew, as it already does for any newer minor (store.cpp:1061-1064; tested at tests/test_store.cpp:765-767).

**Rows in the unknown table.** The older build never drops, recreates or re-DDLs the table. That is SPEC.md:1618's "leave untouched", which concerns the object. Rows can still change, and that is accepted precedent for owner-keyed additive tables:
- SQLite's ON DELETE CASCADE removes a track's triplet row when that build deletes the track or its options row.
- The generic track capture removes and restores it on delete and Undo, and copies it on duplicate (track_image.cpp:52-102, 162-205).
- The same holds already for group_summing (1.7, schema.sql:320-321) and auto_fade_settings ("Deleting a track removes its row", SPEC.md:1777).

**Limits of the degrade, written in the ADR:**
1. **Grid moved away and back** (1/8 → 1/4 → 1/8): the stale row becomes valid again, so the newer build shows 1/8T again.
2. **Rec-Q turned off and on:** the older build updates only record_enabled (track_recording.cpp:55-58) and the row stays, so the newer build shows 1/8T again.
3. **Undo of a newer build's triplet-only step:** the step is a no-op in the file, because the older build's restore ignores `triplets` and the options row is the same (track_recording.cpp:30-38).
   - Undoing straight 1/8 → 1/8T leaves the row, and the newer build shows 1/8T.
   - Undoing 1/8T → straight 1/8 does not bring the row back, and the newer build shows straight 1/8.
4. **Settings:** an older build reads a stored "1/8T" as its default 1/16 (settings/store.cpp:213-221) and keeps the text on save (:276-284). New tracks it creates get 1/16.
5. **A Settings preset or bundle carrying record.quantize "1/8T"**, applied in an older build: the key is skipped and reported in `skipped` (settings/store.cpp:397-411).

### tests
**A. Failing first** (each must fail on main before any code)

adi_track_recording_tests (tests/test_track_recording.cpp):
- `nineChoices`: {grid:'1/8',triplets:'only'} reads back as the effective 1/8T. The stored record_grid is '1/8' and the row is '1/8T'. Undo removes the row and restores the prior options; Redo restores both. Same for 'with', and for '1/16' with 'only' and 'with'.
- `tripletRefusals`, extending :60-64. Each case is refused atomically with the journal count unchanged:
  - triplets with grid 1/4 or 1/32;
  - an unknown triplets value;
  - triplets without grid;
  - setRecordQuantize {grid:'1/8T'};
  - setPlayQuantize {grid:'1/8T'}.
- `tripletToStraight`: on a 1/8T track, {on:true,grid:'1/8'} with no `triplets` (and again with 'none') gives straight 1/8 in one undoable step. Undo gives 1/8T back.
- `retainOnToggle`: {on:false} then {on:true} on a 1/8T track gives 1/8T. {on:true} with no grid keeps the row.
- `staleTripletIgnored`: after a raw UPDATE record_grid='1/16' under a '1/8T' row (an older build's setter, simulated), the effective choice is 1/16. Setting back to '1/8' shows 1/8T. This pins limit 1.
- `olderUndoSimulated`: track.restoreRecording with only `row` and no `triplets` (a pre-1.32 inverse) leaves the triplet row alone (limit 3).
- `tripletFollowsTrack`: track delete cascades the row, Undo restores it, duplicate copies it, and restoreRecording with no row removes it.
- `rootDefaults` / `inheritedDefaultsAndLegacy` extended:
  - createNewProject with "1/16T" seeds triplet rows for tracks 2-5.
  - trackRecordingDefaults("1/8+1/8T") emits grid 1/8 plus triplets 'with'.

adi_migrate_tests (tests/test_migrate.cpp):
- New `testRecordQuantizeTriplets`, in the style of testFadeMigration (:702). A file at the predecessor minor, with options rows '1/4', '1/8', '1/16', '1/32' and off, upgrades to the same values plus an empty table. Its sqlite_master matches a fresh file.

adi_recording_commands_tests (tests/test_recording_commands.cpp; near midiOverdub :295):
- New `recordQuantizeTriplets`, where x is a note's position within a beat:
  - under 1/8+1/8T, 0.30 → 1/3 and 0.45 → 1/2;
  - under 1/8T, 0.45 → 1/3;
  - an exact tie goes to the later line.

adi_ui_document tests (tests/test_ui_document.cpp, arrangementMidiRecord :5848):
- On 1/16T and 1/16+1/16T tracks, a linear take and a loop pass (project_document.cpp:155-170) land on triplet and union positions. Rec-Q is its own Undo step.

adi_settings_tests (tests/test_settings.cpp, testRulings :193):
- record.quantize offers exactly the nine values, default 1/16.
- A preset carrying '1/8T' applies.

UI shell (tests/test_ui_shell.cpp, recordingOptions :28331):
- The Rec-Q menu lists Free plus eight grids.
- Picking "1/8 + 1/8T" is one "Change Record Quantization" step.
- Picking 1/8 on a 1/8T track is one step to straight 1/8.

adi_textproj_store tests:
- recGrid projects the effective token.
- The coverage manifest lists the new table (textproj_store.cpp:190).

**B. Regression guards** (they pass today and must keep passing)
- validate_schema.py check 9, with history/schema-1.24.sql frozen.
- The Play-Q menu is still Off plus four (ui_arrangement.cpp:5352; recording_edits.hpp:50).
- A setting outside the list falls back to 1/16 (settings/store.cpp:213-221).
- A preset value outside the registry list is skipped and reported (settings/store.cpp:397-411). This stands in for limit 5, since no old registry exists in-tree.
- Ops ignore fields outside their contract (test_track_recording.cpp:54-59).
- The take-bounds rule (recording_commands.cpp:2210-2218).
- A read-only open of an older file exposes its values (test_track_recording.cpp:91-94).
- testUpgradeEachMinor (:156), testReadOnlyNeverWrites (:244), and testNewerMinorUntouched (:270), which leaves a newer-minor file byte-identical.
- The newer-minor headless refusal (test_store.cpp:765-767).

No in-tree test can run an older build. Section A simulates it with raw SQL for the older setter and a `triplets`-less restore for the older Undo.

### amends
**ADR-0144 d3 (DECISIONS.md:9328-9333): not amended.** The minor stays additive. The ADR records why the CHECK is not widened.

**Records, does not amend:**
- **ADR-0132 d8 (DECISIONS.md:8823-8826):** the Settings default and Rec-Q offer Live's nine choices, and the default stays 1/16. d8 names no grid set.
- **ADR-0133 d3 (DECISIONS.md:8853-8854):** names no grids, so there is nothing to amend.

**Only on a renumber:**
- Under (a), 1.26: RESERVATIONS.md rows 1.26 to 1.31 move up by one; this is win's call.
- Under (b), 1.25: ADR-0278 d9 (DECISIONS.md:22164) and ADR-0272 d8 (DECISIONS.md:21505, the director's H, his to decide).

**Docs whose text changes:**
- docs/format/SPEC.md §11.1 (:1627-1673): a paragraph "Schema 1.32 adds only track_record_quantize_triplets ..." in the style of the 1.14 paragraph (:1642-1649). It states the straight-base rule, the stale-row rule, that there is no marker, and the limits of the degrade. SPEC §11's table is unchanged.
- docs/format/schema.sql: the header version, and the table after track_recording_options (:255-265). It is staged first in docs/format/pending/.
- docs/format/history/schema-1.24.sql frozen before the bump (validate_schema.py:752-757).
- docs/OPS.md:489-495: the grid set at :491, the `triplets` three states, and its inverse.
- docs/ENGINE-TRACK-RECORDING.md:10-14: "Grids are 1/4, 1/8, 1/16 and 1/32".
- docs/DECIDED.md: the line for ADR-0286 (check 8b).
- collab/README.md: ADR-0286's row (check 8).
- collab/RESERVATIONS.md:33: 1.32 reserved for SC-562.
- docs/SANITY-CHECK.md:816: the row's status.

**Code comments and lists:**
- src/adi/store.hpp:55-60: the comment and the constant.
- src/adi/textproj_store.cpp:190: the coverage manifest.
- src/adi/engine/gesture_preview.cpp:33, 129: the table lists.

ADR-0283 makes no ruling on SC-562 (DECISIONS.md:22596-22665). SC-562 is a basics fix under ADR-0257.

### openQuestions
[
 "What Live 12's '1/8 with triplets' and '1/16 with triplets' do to a played note. Is it the nearest line of the union of straight and triplet positions, as ADI's Clip View Quantize already does (src/juce/ui_clipview.hpp:641-642; src/adi/note_transforms.cpp:146-168)? Which line wins an exact tie? The repo only names the choices and gives no snapping rule (docs/LIVE-REFERENCE.md:412-413). To measure in Live 12: notes at 0.30, 0.40, 0.45 and 0.50 of a beat under 1/8 + 1/8T, and a note exactly between two lines.",
 "The exact item labels in Live 12's Edit > Record Quantization menu, for example '1/8T' versus '1/8 Triplets', and '1/8 + 1/8T' versus '1/8 and Triplets'. The repo records only the manual's prose names (LIVE-REFERENCE.md:412-413). This affects the menu text only, not the stored tokens."
]

### expectedSize
Small to medium, one pull request.

**Product code: about 300-400 lines in about 12 files.**
- track_recording.{hpp,cpp}: the `recordTriplets` field, the effective-choice helper, the separate Rec-Q resolver, the three-state `triplets` field and its inverse and restore, and the LEFT JOIN read.
- store_rows.cpp:301-309.
- store.cpp: the seed at :846-850 and the guarded step at :563-575.
- store.hpp: the constant.
- recording_commands.cpp:2182-2230: the alternate grid.
- project_document.cpp:155-170 and :4303.
- recording_edits.hpp:50-68: a nine-entry Rec-Q list, separate from Play-Q's four.
- ui_arrangement.cpp:5339-5357: the menu.
- settings/registry.cpp:943-946.
- textproj_store.cpp:190 and its recGrid projection.
- engine/gesture_preview.cpp:33, 129.

**Format docs: about 40-60 lines.** The table, the pending .md/.sql, the SPEC §11.1 paragraph, OPS.md, ENGINE-TRACK-RECORDING.md, DECIDED.md, the README ADR row and RESERVATIONS, plus the frozen history/schema-1.24.sql, which is a copy of the 1.24 schema.

**Tests: about 300 lines across 7 suites.**

**No engine, playback or audio-thread change.** Play-Q and session.cpp:1905-1906 are untouched.

**Renumbering is extra.**
- Under (a): 2 staged constants, 3 pending file names and routing's min_reader. About 10-20 lines, plus the RESERVATIONS rows.
- Under (b): the same plus Session's constant, and the director's ruling.



## SC-607 (adi_daw/docs/SANITY-CHECK.md:861). This proposes ADR

### row
SC-607 (adi_daw/docs/SANITY-CHECK.md:861). This proposes ADR-0286, the next free number (DECISIONS.md:22830). It is a proposal for win to reserve; nothing was edited. Revised after the skeptic's review: 10 problems fixed, 1 rejected, and 2 narrowed after checking the code (the reasons are in the evidence list).

STATE ON MAIN (ff98a3dc0)
- The 'disabled' half of the row is done.
  - The Utility card greys Width and Mid/Side in Left and Right. It goes by the Channel label, not the index (src/juce/builtin_cards/utility.hpp:33-49; commits ef6d3322f, b88d41d7b).
  - test_ui_shell.cpp:23700-23708 checks this under both menu orders.
  - The DSP already ignores Width and Mid/Side in those modes (src/adi/dsp/utility.cpp:42-49).
- The order is what remains wrong.
  - pd/devices/Utility.pd:9 declares `menu Channel Left Right Swap Stereo` with default 3.
  - The DSP codes are 0 Left, 1 Right, 2 Swap, 3 Stereo (utility.cpp:41-51), and the default is 3 (utility.hpp:31).
  - Live's order is Left, Stereo, Right, Swap.

HOW VALUES ARE STORED TODAY
Every stored value is a position from 0 to 1 over that declaration, and index = round(3 x position) (src/juce/builtin_values.cpp:12-33). That covers:
- plugin_params normalized_value and real_value (schema.sql:738-748);
- the state CBOR `params` and `real` (builtin_host.cpp:635-642);
- normalized automation, including clip envelopes;
- macro ranges;
- device.setParam ops;
- presets (device_presets.cpp:127-147).

The reorder is a permutation (0→0, 1→2, 2→3, 3→1), not a scale and offset. So rewriting stored values cannot keep the sound of a ramp or a macro range.

RECOMMENDATION
A per-device parameter version, using the mechanism main already has: BuiltinInfo::parameterVersion (builtin_catalog.hpp:29-30), first used for Auto Filter's Slope reorder (62eda69c6).
- An old instance keeps its old menu (builtin_host.cpp:293-299).
- It is remapped where the value goes to the DSP (builtin_host.cpp:781-787).
- On top of that, one essential project marker, written by the existing pluginRef.register op.
- No schema minor, no DDL, and no stored row is rewritten.

THREE CHOICES FOR WIN
The ADR states each one as a decision, not as 'Live's way'.
- D1. Marker or no marker. Recommended: a marker.
  - With it, every older build refuses to open a song that has a v2 Utility ref.
  - Without it, older builds silently play every default Utility as Right, and save v2 states as unversioned presets.
  - Auto Filter and Reverb v2 shipped without a marker.
- D2. Older songs keep ADI's order for new Utilities. Recommended: yes, and this differs from Live.
- D3. The marker belongs to the ref and lasts as long as the song. Recommended: yes.

### stored
(1) WHAT IS STORED, WHERE, AND IN WHICH MINOR

a) The device version: plugin_refs.version, an existing TEXT column (schema.sql:609).
- A new internal 'org.adidaw.builtin.utility' ref gets '2'. This comes from `.parameterVersion="2"` on the catalogue entry (builtin_catalog.cpp:43), which builtin_insert.cpp:313 already copies into the ref.
- For Utility only, '' and '1' both mean v1. No v2 Utility has ever existed, so '' cannot be v2.
- This is not generalised. Auto Filter and Reverb treat only "1" as legacy (builtin_host.cpp:293, 301), and saveState writes parameterVersion 2 for a '' ref (builtin_host.cpp:637). upgradeBuiltinRanges does the opposite and reads '' as v1 (store.cpp:302).
- So the Utility code must normalise '' to v1 before line 637. The inconsistency for Auto Filter and Reverb is flagged to win, not changed here.

b) The declaration.
- Parameter id "3" keeps its id and its range 0 to 3. Utility.pd:9 becomes `adi.param $0 3 0 3 1 - menu Channel Left Stereo Right Swap`.
- The DSP codes follow (utility.cpp:41-51); the default becomes 1 (utility.hpp:31). The native path reads the same canvas (native_devices.cpp:525).

c) v2 positions: Left 0, Stereo 1/3, Right 2/3, Swap 1.
- plugin_params holds the position in normalized_value and the index in real_value.
- The state CBOR holds the same and carries `parameterVersion: 2` (already written for any built-in whose catalogue version is not "1", builtin_host.cpp:637).
- Automation, macro ranges and op payloads stay plain positions, read against the device's own ref version. No new field.

d) v1 devices.
- The host keeps the v1 declaration (Left, Right, Swap, Stereo; default 3), as for Auto Filter (builtin_host.cpp:293-299).
- It remaps at send(): 0→0, 1→2, 2→3, 3→1 (pattern of builtin_host.cpp:781-787).

e) The marker: one row in the existing `extensions` table (schema.sql:1109-1121).
- Values: ns 'org.adidaw.builtin.utility', key 'parameter_version', scope_kind 'project', scope_id NULL, criticality 'essential', min_reader 0, data NULL.
- How it is written: registerApply (builtin_insert.cpp:131-136) runs INSERT OR IGNORE for this row when the restored row is format 'internal', uid utility, version '2'. unregisterApply (builtin_insert.cpp:140-146) deletes it in the same case.
- This is how ops already write extension rows inside apply: the arranger loop (ops_catalog.cpp:1360-1372) and clip scale memory (clip_property_ops.cpp:36-46).
- So the following all add the marker: insert, Redo, op-log replay, and a register inside a captured track or device image. Undo of the register removes the ref and the marker together.
- No new op, so OPS.md's unimplemented extension.write (OPS.md:2214-2215) is not needed. No trigger, so no DDL.
- idx_ext (schema.sql:1121) keeps it to one row. idx_plugin_uid (schema.sql:617, with IFNULL on shell_id) keeps one Utility ref per song.
- D3: nothing ever deletes a plugin_refs row except the inverse of register (builtin_insert.cpp:140-142, 157-158); device.remove does not. So the ref, and with it the marker, lasts as long as the song.
  - Example: insert a Utility, then delete it (not Undo). The song keeps the v2 ref and the marker, and older builds still refuse it.
  - Tying the marker to existing v2 devices instead means hooking every path that removes or restores a device: device remove, track delete, chain delete, hot-swap, and their inverses.
  - The fade markers do this with triggers (SPEC.md:1761-1764), which are DDL. This is not proposed.
- min_reader 0 is a deliberate departure from SPEC §9.1 rule 4 (SPEC.md:1483-1484; schema.sql:1117 'min user_version that can interpret').
  - No schema version can interpret this row: every 1.24 build before the change has the same user_version as one after it.
  - The marker is accepted by name only, in inspectEssentialExtensions (store.cpp:450-490).
  - With min_reader 0 the refusal names the marker but adds no '(minimum reader ...)' hint (store.cpp:485-487). A hint of 1.24 would mislead users of 1.24 builds without the change.
  - Precedent: only SPEC §9.1 and ADR-0012 (DECISIONS.md:216-226). The fade markers' min_reader 0 rests on the table being present (SPEC.md:1762-1763; store.cpp:470-483), which does not apply here. ADR-0278 d16 is about trigger stamps and is not cited.

f) Minor version: none. The file stays 1.24 (store.hpp:55; RESERVATIONS.md:20).
- Nothing is added to the schema, so ADR-0144 d3 (DECISIONS.md:9328-9334) and validate_schema check 9 (tools/validate_schema.py:42-48) are not engaged.
- A minor would not protect older builds: they open a newer minor read-write (SPEC.md:1617).
- The next free minor is 1.32 (RESERVATIONS.md:34). Minors land in order with no gap (RESERVATIONS.md:20, 40), and 1.25-1.31 are staged, not landed.
- How pending minors work: they are reserved in collab/RESERVATIONS.md:18-34, staged as docs/format/pending/<name>-1.NN.md/.sql (1.27, 1.28 and 1.31 are there now), and given constants in store.hpp:57-59.

ROUTES REJECTED
- Rewriting Utility rows at open, as upgradeBuiltinRanges does (store.cpp:293-363). It goes against SPEC.md:1666 and ADR-0144 d5 (DECISIONS.md:9342-9346), and a permutation is not a BuiltinRange (builtin_catalog.hpp:16).
- A remap keyed on the song's minor. The first writable open upgrades the minor in place (SPEC.md:1636; ADR-0144 d1, DECISIONS.md:9316).
- A second Channel parameter id. Live has one.
- A new UID. SPEC.md:1087-1090.
- Adding version to idx_plugin_uid. That changes an existing table's DDL, which needs its own ADR (ADR-0144 d3).

### olderSongOnLoad
(2) WHAT AN OLDER SONG BECOMES ON LOAD

Nothing in the file changes. There is no migration step, no write, and user_version is untouched; a read-only open is the same.
- Its Utility ref has version '1': builtin_insert.cpp:313 writes it, and wrote it before December too (f5f34d206^:builtin_insert.cpp:313). A '' ref is read as v1 for Utility.

Its Utilities keep the v1 menu (Left, Right, Swap, Stereo) and play exactly as before:
- plugin_params "3" = 1.0 still plays Stereo;
- a lane from 0 to 1 passes Left, Right, Swap, Stereo;
- macro ranges sweep the same modes;
- clip envelopes, Undo/Redo, op-log replay and checkpoints read the same positions.
- Width and Mid/Side already grey out by label (utility.hpp:33-49).

D2: new Utilities in that song stay v1, unlike Live.
- The insert reuses the song's existing ref, matched by format, uid and shell_id (builtin_insert.cpp:171-174).
- That ref is never removed when its devices go (builtin_insert.cpp:140-142, 157-158). So any song that has ever held a Utility keeps ADI's old order for every Utility inserted later, even after the last one was deleted. It writes no marker and stays openable by older builds.
- Live's order arrives only in songs whose first Utility ref is registered by a build with the change.
- This is a deviation from Live for win to accept. The Auto Filter and Reverb v1 behaviour (62eda69c6, 5f0fbf843) is the same, but it has no ADR to inherit from.
- Alternative for win: when the song's v1 Utility ref has no devices, the insert changes that ref's version to '2' in the same captured batch, and adds the marker. That edits an existing row as a user action, not at load. Cost:
  - a new op, or a capture of the plugin_refs row;
  - Undo order across an earlier device.remove must restore v1 before the removed device comes back;
  - about 30 more lines.
- Not recommended for the first pass.

Templates (files.startTemplate, settings/registry.cpp:427-428; read at ui_main.cpp:2426).
- A new song is a whole-file copy of the template: Store::open(template, readOnly) then createFromTemplate (project_document.cpp:823-826; project_files.cpp:965-983).
- A template whose plugin_refs holds a v1 Utility ref therefore gives every new song ADI's old order (D2).
- A template saved by a build with the change, holding a v2 ref, gives new songs v2 and copies the marker.
- The built-in Set, with no template, gets v2 on its first Utility.

Presets: the version is the state's `parameterVersion`. A built-in whose catalogue version is not "1" always writes it, as 1 or 2 (builtin_host.cpp:637); when it is absent, the preset is v1.
- A v1 preset into a v2 device:
  - the state (loadState) and `parameters["3"]` are both converted: 0→0, 1/3→2/3, 2/3→1, 1→1/3;
  - the `parameters` entry matters because it is applied as device.setParam after the state (project_document.cpp:2839-2842).
- A v2 preset into a v1 device: the inverse (0→0, 1/3→1, 2/3→1/3, 1→2/3).
- Default presets follow the same rule. readDefault looks in the song's Defaults folder first, then the User Library (project_document.cpp:2876-2884).
- Preset files are never rewritten.
- Known limit: a preset is labelled v1 when it has no version. The only way an unversioned v2 state can arise is an older build saving one. No build in this history can do that while the marker is present, because preset capture needs a loaded session with the device attached (param_ops.cpp:2063-2080), and older builds refuse to load the session (see 3). Without the marker (D1 option b), they could, and a v2 Stereo would be saved as an unversioned Right preset. This is one of the reasons for D1.

Copy and paste cannot mix versions. Paste from another project is refused (device_copy.cpp:178-179; clip_commands.cpp:736, 1621), and within one song every Utility shares the one ref.

### olderBuildWithNewerSong
(3) WHAT A BUILD WITHOUT THE CHANGE DOES WITH A NEWER SONG

This applies only to songs that hold a v2 Utility ref. A newer song whose only Utility ref is v1 has no marker and opens normally. Under D3, a song that ever held a v2 Utility keeps the marker even after the last Utility is deleted.

The rule: SPEC §9.1 rules 1-3 (SPEC.md:1477-1482) and ADR-0012 (DECISIONS.md:216-226). The row is preserved, a warning names it, and no audio is produced that leaves it out. There is no minor bump, so SPEC §11's 'newer minor' row (SPEC.md:1617, 1672) does not apply.

What main's code does, by path:
- Store layer, builds from 1530d3dd3 (9 Dec). Store::open reports 'Unsupported essential project extension org.adidaw.builtin.utility/parameter_version' and reopens the file read-only (store.cpp:1102-1118).
- The UI refuses to open the song, naming the marker. Session::beginLoad calls readPlayback (session.cpp:2840), which throws on the essential problem (session.cpp:2448-2455). OpenJob::fail then discards the document (project_document.cpp:799-800, 862-865). The song is not shown read-only; the open fails with the message. Nothing is written, so every row survives.
- As a start-up template: createFromTemplate needs a writable copy, and fails with 'could only open read-only' (project_files.cpp:974-979). The build reports the problem and starts the built-in Set (project_document.cpp:801-809).
- Renders and freeze: they open read-only (render/queue.cpp:998, 1542; render/freeze_capture.cpp:268, 293), and their session load refuses. Scene and performance capture also refuse (engine/capture_scene.cpp:143; src/adi/session_performance_capture.cpp:827).
- Headless `adi apply`: this is the only exclusive open (openForHeadlessApply, store.cpp:960-962; main.cpp:320). It returns SchemaTooNew and refuses the file (store.cpp:1104-1107). That is a refusal to open, which is stricter than rule 2 (SPEC.md:1479) but the same as today for any unknown essential marker. Read-only `adi` commands (main.cpp:320, readOnly) open the file.
- Builds 771bc61ef to 1530d3dd3^ (30 Nov to 9 Dec): the Store opens read-write and only records the problem (1530d3dd3^:store.cpp:977). The UI still fails at readPlayback, which refuses in every build in this history (for example 771bc61ef:session.cpp:2104, in readPlayback). So no UI edit is possible. Only a headless `adi apply` changeset run by such a build could write v1 positions under the v2 ref, for example a new Utility at 1.0, which v2 reads as Swap. This window is accepted as lost.

Why refusal and not degrade (D1):
- A v2 default Stereo is stored as position 1/3 with real value 1. An older build prefers the real value for menus (builtin_values.cpp:55-61) and plays index 1, which is Right.
- Every default Utility would collapse to the right channel, silently. SPEC §1 goal 3 (SPEC.md:20-22) and §9.1 rule 3 forbid that.
- The placeholder path is not available: older builds never compare plugin_refs.version for Utility; only Auto Filter and Reverb do (builtin_host.cpp:293, 301).
- The cost, for win: Utility is common, so in all older and seat builds most songs made with the change will not open. Auto Filter and Reverb v2 took the other choice (no marker).

### tests
(4) TESTS. [F] means it fails on main today, written first. [G] means a guard that passes today and must stay green.

adi_utility_tests (tests/test_utility.cpp; cmake/devices/utility.cmake:3)
- [F] routing(): set(Channel,1) gives exact stereo unity (today 1 is Right).
- [F] routing(): set(Channel,2) gives Right and bypasses Width and Mid/Side.
- [F] routing(): set(Channel,3) swaps the channels.
- [F] New 'default Channel is code 1': the untouched output equals the output after set(Channel,1). Today the default 3 (Stereo) differs from 1 (Right).
- [F] New channelSweep(): set 0, 1, 2, 3 in turn with L != R, and check the order Left, Stereo, Right, Swap.
- [G] 'default exact stereo unity' (test_utility.cpp:70).
- [G] switches() unchanged (test_utility.cpp:50-60). Target 2 changes the route under both orders (Swap (-.1,.5) today; Right (-.1,-.1) after).

adi_utility_pd_tests (tests/test_utility_pd.cpp)
- [F] The declaration's items are {Left, Stereo, Right, Swap} and its def is 1.
- [F] sendParameter(3,1) gives a stereo pass.

adi_builtin_devices_tests (tests/test_builtin_devices.cpp; it needs a v2 reference helper beside reference() at :45-47, which is version "1")
- [F] v2: paramText("3",1/3)=="Stereo", paramText("3",1)=="Swap", default position 1/3.
- [G] v1: line 312, "Stereo" at 1.0.
- [G] v1: paramText("3",1/3)=="Right".
- [F] A '' Utility ref behaves as v1: paramText("3",1)=="Stereo", and saveState writes parameterVersion 1. Today Utility writes no parameterVersion.
- [F] 'a v1 Stereo preset stays Stereo': v1 saveState, then v2 loadState, gives 1/3. The inverse, v2 Swap into v1, gives 2/3.
- [F] insertionAndHistory:
  - a fresh insert records version '2' and exactly one marker;
  - Undo removes both, and Redo restores both;
  - op-log replay of pluginRef.register writes the marker;
  - a second insert adds no second marker;
  - a song with a v1 ref reuses it: version '1', no marker;
  - deleting the last Utility with device.remove (not Undo) leaves the ref and the marker (D3, documented).
- [F] New utilityReopen(): a copy of reopenLanes (:757-799) for Utility with distinct L and R, which returns both channels.
  - reopenLanes cannot be used as it is: it duplicates the mono input into both channels (:768-769) and returns only left (:797).
  - The fresh-insert version-2 check (:763) fails for Utility today.
  - Within it, the v1 lane at 1.0 plays the Stereo pair and the v1 lane at 1/3 plays (R,R). These hold before and after the change, as guards on the v1 path.
  - [F] the v2 lane at 1/3 plays Stereo.

adi_store_tests (tests/test_store.cpp; CMakeLists.txt:829)
- [F] With the marker present, essentialExtensionProblem() is empty and the song opens read-write.
- [G] An unknown sibling key (org.adidaw.builtin.utility/parameter_version_3) is reported and opened read-only (store.cpp:479-487, 1102-1118; template test_track_delete.cpp:270-274).
- [G] An unknown sibling key with openForHeadlessApply gives SchemaTooNew (store.cpp:1104-1107).

adi_migrate_tests (tests/test_migrate.cpp; CMakeLists.txt:1073)
- [G] A 1.24 song with a v1 Utility (a Channel lane and a macro mapping) opens for writing byte-identical, and read-only stays byte-identical.

adi_ui_document_tests (tests/test_ui_document.cpp; src/juce/ui_shell.cmake:42)
- [F] loadDevicePreset: a v1 Utility preset at Stereo onto a new v2 Utility gives 1/3.
- [F] The same through the default-preset path, the song's Defaults folder first (SC-668).
- [G] A new song from a template that holds a v1 Utility ref: a new Utility is version '1' and there is no marker (D2, documented).
- [F] A new song from a template that holds a v2 ref: the new song has the v2 ref and the marker.

adi_ui_shell_tests
- [G] The SC-607 enabled-state check (test_ui_shell.cpp:23700-23708).

### amends
WHAT THE ADR AMENDS

ADR-0169, the Utility row (DECISIONS.md:11689): 'Channel Mode (Left, Right, Swap, Stereo)' becomes Live's 'Left, Stereo, Right, Swap', with v1 refs keeping the old order.

ADR-0188 d3 (DECISIONS.md:13467-13478) and ENGINE-BUILTINS.md:33, narrowed. The rule 'a re-declared parameter keeps its real value' does not apply across a parameter version. builtin_values.cpp:55-61 prefers the real value for menus, so under that rule a v1 Stereo (3) would become Swap. Instead, a menu permutation is versioned per ref and converted only for presets.

SPEC §7.4 (docs/format/SPEC.md:1082-1110): a new subsection, 'Built-in parameter versions'.
- plugin_refs.version on an internal ref names the declaration version, and how '' is read is stated per device: Utility reads '' as v1; Auto Filter and Reverb read '' as v2 today (builtin_host.cpp:293, 301, 637).
- A song holds one ref per uid, so the whole song keeps that version, including new instances (D2), and templates carry it.
- The state carries `parameterVersion`.
- Presets are converted on load, both state and parameters, in both directions.
- Utility v2 writes the essential marker through pluginRef.register, and it lasts with the ref (D3).
- Auto Filter v2 and Reverb v2 are described there too (builtin_catalog.cpp:23-24, 37-38).

SPEC §9.1 rule 4 (SPEC.md:1483-1484): add that built-in parameter-version markers carry min_reader 0 and are recognised by name, because no schema version can interpret them.

SPEC §13 (SPEC.md:1759-1771): name the marker beside the fade markers.

SPEC §11.1: no change. Nothing is rewritten, so SPEC.md:1666 and ADR-0144 d3 and d5 are confirmed.

ENGINE-BUILTINS.md:27: the state may carry `parameterVersion`.

LIVE-REFERENCE.md, near line 753: record Channel Mode's order (Left, Stereo, Right, Swap), and that Width and Mid/Side are disabled in Left and Right.

OPS.md: no change. The marker is written inside pluginRef.register and pluginRef.unregister, so no new op is needed.

ADR-0012: applied as written. ADR-0278 d16 is not cited.

ADR-0283 (DECISIONS.md:22596-22603): not affected. SC-607 is a plain Live's-way fix (ADR-0257 d1).

collab/RESERVATIONS.md: ADR 0286 used, and the marker name recorded. No minor is reserved.

SANITY-CHECK SC-607: note that the 'disabled' half is on main (ef6d3322f, b88d41d7b).

For win, outside this ADR:
- upgradeBuiltinRanges (store.cpp:293-363, commit 13f576eaa) rewrites rows at open, against SPEC.md:1666 and ADR-0144 d5, with no ADR.
- Auto Filter and Reverb v2 have no marker, so older builds play their v2 positions silently.
- '' is read inconsistently: builtin_host.cpp:293/301/637 against store.cpp:302.

### openQuestions
[
 "Where Live puts the switch points when automation or a macro sweeps Channel Mode continuously. ADI rounds, so the modes change at 1/6, 1/2 and 5/6 (src/juce/builtin_values.cpp:21). SC-607 measured only the order. The format does not depend on the answer.",
 "Whether Live's greyed Width and Mid/Side still show their value in Left and Right, as Width does under Mono (SC-605, docs/SANITY-CHECK.md:859). This is a look question only."
]

### expectedSize
Small: one pull request, with no schema, SQL, migration or new op.

Product code: about 110-130 lines across 8 files.
- pd/devices/Utility.pd: 1 line.
- src/adi/dsp/utility.cpp: about 6 lines; utility.hpp: 1.
- builtin_catalog.cpp: 1.
- builtin_host.cpp: about 40 (the v1 declaration override, the remap at send(), state rebase in both directions, '' normalised to v1 for Utility before line 637).
- builtin_insert.cpp: about 25 (INSERT OR IGNORE and DELETE of the marker inside registerApply and unregisterApply for a v2 Utility row).
- store.cpp: about 6 (accept the marker by name in inspectEssentialExtensions).
- project_document.cpp: about 20 (convert a preset's parameters["3"] by the preset's version).
- If win picks D2's alternative (bump an unused v1 ref): about 30 more lines.

Tests: about 200-250 lines across 7 suites, including the new utilityReopen harness with distinct L and R.

Docs: about 90 lines (the ADR; SPEC §7.4, §9.1 and §13; ADR-0169 and ADR-0188 notes; ENGINE-BUILTINS; LIVE-REFERENCE; RESERVATIONS).



## SC-628: ADR proposal, revised after the skeptic's review. It

### row
SC-628: ADR proposal, revised after the skeptic's review. It becomes ADR-0286, which must be reserved in collab/README.md's "Reserved ADR numbers" table because check 8 reads that table (RESERVATIONS.md:46-47; the last row is 0285 at collab/README.md:374). RESERVATIONS.md:50 only says 0286 is next.

DESIGN (Live 12, measured): Audio To lists Ext. Out, Configure..., Main, the other tracks and Sends Only, with no "No Output" (LIVE-REFERENCE.md:829-830). ADR-0283 d11 removes No Output (DECISIONS.md:22625-22626).

THE FORMAT CHANGE goes into the reserved, unreleased minor 1.31. No new minor is needed.
- Main is at 1.24 (src/adi/store.hpp:55; docs/format/schema.sql:27,44).
- 1.31 is only staged: its constant is store.hpp:59 and its step sits behind `if constexpr (kUserVersion >= kTrackRoutingSchemaUserVersion)` (src/adi/store.cpp:574-576). Its reservation row says "none yet" (RESERVATIONS.md:33). The newest frozen schema is history/schema-1.23.sql.
- The next free minor is 1.32 (RESERVATIONS.md:34).

How pending minors work:
- Win reserves the number in RESERVATIONS.md.
- The DDL is staged as docs/format/pending/<name>-1.NN.sql and .md, with a kXxxSchemaUserVersion constant (store.hpp:57-59).
- The step is switched on only when every lower minor is on main, with no gaps. Check 9 needs a frozen history file for each lower minor (RESERVATIONS.md:20,40).
- Tests exec the staged DDL through ADI_TRACK_ROUTING_SCHEMA in adi_track_delete_tests (CMakeLists.txt:853), adi_session_tests (CMakeLists.txt:1445), adi_ui_document_tests (src/juce/ui_shell.cmake:44) and adi_ui_shell_tests (ui_shell.cmake:137-138).
- validate_schema.py [9e] checks the staged file (tools/validate_schema.py:995-1050).

Bookkeeping:
- The 1.31 row belongs to "the routing session (engine, lent)" (RESERVATIONS.md:33). Win and that seat record the scope change in RESERVATIONS.md:33 and collab/win.md.
- 1.31 lands only after 1.25-1.30, unless win renumbers it, as ADR-0278 did (RESERVATIONS.md:38-40).

SCOPE:
- Mono destinations stay with SC-615. SC-628 stores the width but plays only stereo pairs; details under stored and expectedSize.
- Main Out and Cue Out to a mono output are SC-615's, outside this ADR.

### stored
WHAT AND WHERE. Only the staged 1.31 file changes: docs/format/pending/track-routing-1.31.sql and its .md. Track_outputs stays one optional row per track, owned by the track and cascading on delete (track-routing-1.31.sql:13-16).

(a) MODE. The CHECK becomes mode IN ('sends_only','ext_out'), so 'no_output' leaves (.sql:15). NoOutput also leaves:
- rows::TrackAudioOutputMode and kTrackAudioOutputModeKeys (src/adi/store_rows.hpp:104-105);
- both readers (src/adi/store_rows.cpp:288-299; src/adi/engine/snapshot.cpp:522-529);
- the send-dropping branch of the plan (src/adi/engine/plan.cpp:272-273);
- the menu and the strip label (src/juce/ui_mixer.cpp:1471,1537).
Normal stays "no row" (src/adi/track_audio_output.cpp:42-45).

(b) ONE NEW NULLABLE TEXT COLUMN, output_ref.
- Two table CHECKs. First, (mode='ext_out') = (output_ref IS NOT NULL). Second, output_ref is NULL, or it is 'ext:stereo:L' or 'ext:mono:N', where L and N are decimal digits with no leading zero and at least 1, and nothing follows them.
- The numbers are 1-based physical channel numbers. 'ext:stereo:L' is the pair L/L+1, with any L, including an even one.
- This is exactly the grammar tracks.input_ref already uses for Ext. In (src/juce/app_audio_page.cpp:115-128; src/adi/ui/recording_edits.hpp:18-33; schema.sql:247). It is also exactly what Settings' Output Config can name: any channel from 1 up, and a stereo pair on any left channel (src/adi/settings/channel_config.cpp:28,38-39).
- The format sets no upper limit. A channel the device or the engine cannot address is an unavailable choice, not an error. That includes anything at or above 64, since OutputChannelMap::packedPair returns -1 there (src/adi/engine/process.hpp:36-49).
- Precedent only: PLAN.md:1270 (MX-25) puts external INPUTS in input_ref's grammar and says nothing about outputs. SPEC never wrote the ext: grammar down (no input_ref in docs/format/SPEC.md), so the §6.7 amendment defines it for both columns.
- Main Out and Cue Out are different: they are stored as an even, 0-based first channel with no width, in session_state 'cue.controls' JSON (src/adi/cue_settings.cpp:9,82-86; SPEC.md:1354-1356). Tracks use one convention (ext:, 1-based) and the cue settings keep theirs. The ADR says so; it does not merge them.

Unknown and unusable values:
- The CHECKs make a malformed ref or an unknown mode unwritable in 1.31, and STRICT forbids other types.
- A well-formed ref whose channels the current device or Output Config lacks (absent, disabled, above 64) is kept: the row is never rewritten (SPEC.md:1666). The track plays nowhere, which means not to Main, and no problem is reported. That is the rule for a hardware endpoint that fails to resolve (SPEC.md:797-803; schema.sql:337-342) and the Ext. In rule (recording_edits.hpp:26-33: a stored ref that is unresolved means no input).
- The reader keeps today's handling of a row it cannot use: it reports the row in model.problems and leaves it on disk (store_rows.cpp:294-296).
- 'ext:mono:N' is valid in the format now, so SC-615 needs no minor for tracks. Until SC-615 builds the L+R sum (LIVE-REFERENCE.md:871-873), the op refuses mono refs, the menu lists only Output Config's enabled stereo pairs, and the engine treats a mono ref as unavailable (silent, kept).

(c) THE ESSENTIAL MARKER: a constant rename, no triggers. The staged step's constant project marker is renamed from org.adidaw.track-routing/audio_routes to org.adidaw.track-routing/audio_io (essential, min_reader 1031, project scope). The rename touches .sql:18-22, .md:13-17, the step's marker insert (store.cpp:661-670) and the acceptance test (store.cpp:466-472, which keeps the "both tables present" condition).
- Why it is enough: builds from the SC-277 staging up to this change accept exactly 'audio_routes' at reader version 1031 (store.cpp:466-472; store.hpp:61-62). So every 1.31 song becomes unknown to them, whatever its content.
- No real file holds audio_routes. The step was never switched on (store.cpp:574), and schema.sql has no track_outputs, so the key exists only in test fixtures that exec the staged DDL.
- This replaces the earlier draft's three mark/unmark triggers. Those would also have needed captured-edit and cascade coverage, and would have changed [9e]'s object set.
- min_reader stays 1031. A pre-change build that reads staged 1.31 will say "minimum reader 1.31" (store.cpp:487-492). SPEC §9.1 rule 4 (SPEC.md:1485-1486) cannot separate two staged revisions of one unreleased minor; the key name does. The format 1.31 is what is frozen as history/schema-1.31.sql when it is switched on (RESERVATIONS.md:20). The kPlaybackSchemaUserVersion of 1031 in earlier builds was a staging preview for tests (store.hpp:60 comment). The 1.31 .md records this.

UNCHANGED:
- Main and a group stay "no row" (ADR-0065; plan.cpp:214-240).
- Another track stays a routing track→track main row.
- Sends Only stays 'sends_only'.
- Configure... stores nothing.
- Sends keep feeding returns under Ext. Out. This is ADI's choice, since the plan drops sends only for NoOutput (plan.cpp:272-273), and Live's behaviour is an open question.
- Hidden saved route. Like Sends Only, the mode row leaves a saved track→track main row in place, and the plan suppresses it while the mode is not Normal (plan.cpp:182-183,220; OPS.md:1924-1927, "Both modes preserve the saved routing rows"). Removing the mode row with op mode 'normal' restores THAT saved track route, not Main (tests/test_session.cpp:961-963: routing id=10, dst_id=3, the Receiver track).
- Why this is acceptable against Live's single choice: it is invisible in the UI. Picking any destination in Audio To resets the mode and disconnects the previous track route (src/juce/ui_shell.cpp:5512-5520), so what the user sees and hears is one choice, as in Live. Only Undo, which restores the exact prior state anyway, and an agent's 'normal' op can reach the saved row. Dropping the row at Ext. Out would add op and inverse code for no audible difference.

REJECTED:
1. Reusing routing track→hw_out rows (SPEC.md:778-803).
- An audio track→hw_out row is already writable at 1.24 (src/adi/ops_catalog.cpp:1556-1557, routing.connect accepts hw_out) and exists in fixtures (tests/test_ui_shell.cpp:31264-31265,31318). Giving it a meaning would change the audio of older songs.
- A routing row does not make Audio To one exclusive choice; track_outputs' primary key does.
- The earlier claim that a trigger could not see such a row is withdrawn: dst_kind, dst_id and kind are plain columns (schema.sql:349-353). Only the width would sit in CBOR.
2. Triggers that mark only songs holding Ext. Out (the earlier draft): bigger, as explained under (c).
3. A second constant key next to audio_routes: two markers with one meaning. The rename costs the same edits.

### olderSongOnLoad
AN OLDER SONG has any minor up to 1.30. Today every real song is 1.24 or older, and none has track_outputs.

Opened for writing, the song is upgraded in one transaction (SPEC.md:1627-1637; ADR-0144 d1, DECISIONS.md:9316-9322):
- the empty track_inputs and track_outputs tables and the source index are created;
- the audio_io marker is inserted (store.cpp:661-670, renamed);
- no existing row is rewritten (SPEC.md:1666; ADR-0144 d5, DECISIONS.md:9342).
Opened read-only, the missing tables read as empty (SPEC.md:1637; ADR-0144 d4).

What the user gets:
- Every track's Audio To and audio are exactly what they were. A track with no main row plays to its group or Main (plan.cpp:214-240). A track with a track→track main row plays to that track.
- No track becomes Ext. Out or Sends Only.
- Legacy audio track→hw_out routing rows keep both of today's meanings:
  - The plan skips them, so they make no sound and are not read or shown as Ext. Out (plan.cpp:144-149).
  - An ENABLED one still makes offline render refuse that track as "sends audio to hardware and needs real-time rendering" (src/adi/render/queue.cpp:509-517,565-578). A disabled one, like the fixture's enabled=0 row, is ignored.
  - Both meanings come from older builds and are left as they are.

A STORED 'no_output': no song holds one, so no conversion is written. Outcome (a) of the review.
- No production path creates track_outputs:
  - the 1.31 step is off (store.cpp:574-576);
  - schema.sql has no such table;
  - the op refuses any non-Normal mode without the table (track_audio_output.cpp:31-32,98-99);
  - the menu offers modes only when the table exists (ui_mixer.cpp:1463).
- 'no_output' exists only in disposable test fixtures that exec the staged DDL into a 1.24 file at test time (tests/test_session.cpp:911-917; tests/test_track_delete.cpp:213-216; validate_schema.py:1020). After the change the staged DDL forbids it, so no fixture can make one again.
- If a hand-made file of that kind existed, here is what it would do. These results are accepted because no real song can hold one:
  - In a build with the change, the reader skips the row, so the track plays as Normal, to Main or to its saved track route (snapshot.cpp:526-528; plan.cpp:214-240).
  - The reader reports "track_outputs#N: invalid track or output mode" (store_rows.cpp:294-296), which blocks export, because collectProblems starts from model_.problems (src/adi/engine/session.cpp:2358-2370).
  - Once 1.31 is switched on, opening such a file for writing fails with MigrationFailed and leaves the file unchanged. The step's CREATE TABLE meets the existing track_outputs and rolls everything back (store.cpp:628-637,682-685; ADR-0144 d1).
  - An ops row in such a file whose payload says mode 'no_output' is refused if replayed ("Unknown audio output mode", track_audio_output.cpp:35-37).
- The earlier argument for "Main + Track Activator off" is dropped. No conversion is adopted.

### olderBuildWithNewerSong
THE EXISTING RULES:
- A newer minor opens read-write and keeps unknown tables and columns (SPEC.md:1617-1620).
- An unknown essential extension overrides that: the reader MUST warn and MUST NOT silently produce audio that omits it (SPEC §9.1 rule 3, SPEC.md:1479-1481).
- The code opens such a file read-only (OPEN_READONLY) and refuses to play or render it. Read-only happens at src/adi/store.cpp:1101-1118, using kPlaybackSchemaUserVersion. Playback is refused at src/adi/engine/session.cpp:2454-2455.

THE RESULT: every build without this change opens ANY 1.31 song written with it read-only, and does not play or render it. Save As is offered, as for any read-only open. The song may or may not hold Ext. Out.

(1) Builds from the SC-277 staging to this change, which includes today's main:
- Their inspectEssentialExtensions accepts only org.adidaw.track-routing/audio_routes (store.cpp:466-472). So audio_io gives "Unsupported essential project extension org.adidaw.track-routing/audio_io (minimum reader 1.31)" (store.cpp:487-492).
- Nothing can be written. A write would fail on the read-only connection before reaching track_outputs. So the problem the review found cannot arise: such a build offers No Output (ui_mixer.cpp:1463-1471), its op accepts 'no_output' (track_audio_output.cpp:35-37), and its INSERT/UPSERT (track_audio_output.cpp:47-50) would break the new CHECK with a raw SQLite constraint error.
- The cost: these unreleased dev builds also cannot play a 1.31 song that holds only Sends Only or Audio From. No such song exists in the field, because no build can write 1.31 until the step is switched on (store.cpp:574-576).

(2) Builds older than the SC-277 staging: audio_io is unknown to them too, with the same read-only, no-playback result. They have no track_outputs code at all.

Why refuse rather than degrade:
- The only possible degraded result is wrong audio. The old reader drops the unknown 'ext_out' mode (snapshot.cpp:526-528) and reports it (store_rows.cpp:294-296).
- The problem blocks export but not playback, because problems_ is only a list (session.cpp:2355).
- So live playback would send the Ext. Out track to Main, or to its saved track route (plan.cpp:182-183,214-240). That is the silent wrong audio §9.1 rule 3 forbids.

After the change, the CHECKs make an unknown mode or a malformed ref unwritable in 1.31. A later minor that adds a mode must rebuild the table, which needs its own ADR (ADR-0144 d3, DECISIONS.md:9328-9333), and must bring its own marker.

### tests
FAIL FIRST (red on main, green with the change):

1) tools/validate_schema.py [9e] (validate_schema.py:995-1050):
- marker_query looks for audio_io with ('essential',1031,'project',NULL), and audio_routes must be absent.
- The positional `INSERT INTO track_outputs VALUES (1,'sends_only'),(2,'no_output')` at :1018-1020 becomes named-column inserts. It already breaks with the new column.
- Writes that must raise IntegrityError: mode 'no_output'; 'ext_out' with no output_ref; 'sends_only' with a ref; the refs 'ext:mono:0', 'ext:stereo:', 'ext:mono:03', 'ext:mono:3x' and 'hw:1'.
- Writes that must be accepted: 'ext:stereo:4' (an even left channel) and 'ext:mono:65' (the grammar is wider than the device).
- The ext_out row cascades when its track is deleted.
- The ok/fail texts at :1006,:1012,:1050 name the new column and marker. The `wanted` object set at :1005 is unchanged, since no triggers are added.

2) adi_plan_tests testTrackOutputModes (tests/test_plan.cpp:102-121): the NoOutput case (:111,:116-117) becomes "Ext. Out removes the explicit main edge and keeps the send and the sidechain". It no longer compiles until ExtOut exists.

3) adi_session_tests testTrackAudioOutputModes (tests/test_session.cpp:881-990):
- the No Output setup and checks (:905-920, :950-951) become Ext. Out;
- the Undo sequence (:964-971, "the next Undo restores No Output" at :969) restores Ext. Out.
New testTrackExternalOutput:
- 'ext:stereo:3' plays the tone at full level on physical 3/4, through OutputChannelMap packing (process.hpp:36-49), and nothing on Main 1/2;
- 'ext:stereo:4' plays on 4/5 when Settings enables that pair;
- with an absent or disabled pair the track is silent, the row is kept, nothing reaches Main and no problem is reported;
- the op refuses 'ext:mono:3' until SC-615;
- undoing Ext. Out restores the saved route, id 10 to track 3 (as at :961-963);
- the send still feeds its return. This is ADI's choice, pending open question 3.

4) adi_track_delete_tests:
- outputModeFollowsTrackLifecycle (tests/test_track_delete.cpp:205-243): an ext_out row with ref 'ext:stereo:3' is copied by duplicate (as :234), cascades on delete, and comes back with its ref on reopen and Undo.
- audioInputFollowsReceiverLifecycle (:244, assertion :269-274): the older-reader problem names org.adidaw.track-routing/audio_io with "minimum reader 1.31" at kSessionSchemaUserVersion, and is empty at kPlaybackSchemaUserVersion.

5) adi_store_tests (tests/test_store.cpp), two new cases:
- "a staged 1.31 file with an ext_out row and the audio_io marker opens read-write for the build that knows audio_io";
- "the retired staged key audio_routes is now an unsupported essential extension: read-only, named in lastError". Main accepts it at store.cpp:466-472, so this fails first.
Together they stand for the forward-compatibility property, because an old reader cannot be built in a test.

6) adi_ui_shell_tests, selectedAudioOutputs (tests/test_ui_shell.cpp:31258) plus a new audioToAsLive:
- with the staged schema, Audio To lists Ext. Out, Configure..., Main, the tracks and Sends Only, in that order, with no "No Output" (LIVE-REFERENCE.md:829-830);
- Ext. Out lists Output Config's enabled stereo pairs ("3/4");
- the strip label reads "Ext. Out";
- picking a track after Ext. Out clears ext_out in one Undo step;
- Configure... calls the same handler as Audio From's (ui_mixer.cpp:1164).
- ADI's choice, pending open question 1: a stored ref the device lacks is shown greyed, ticked and kept.

7) adi_render_queue_tests offlineAdmissionError: an enabled ext_out track is refused as "sends audio to hardware and needs real-time rendering". This extends ADI's existing rule for hardware audio routes (render/queue.cpp:509-517,565-578). It is ADI's choice; Live's export is open question 4.

GUARDS (already pass on main and must keep passing; not fail-first):
- test_store.cpp:1033-1050: a generic unknown essential key opens read-only.
- validate_schema [9e]: the production user_version is unchanged (:1007-1008).
- test_plan.cpp:118-119: Sends Only keeps the send.
- MIDI To's own "No Output" (test_ui_shell.cpp:3404-3405,31195-31196).
- The hardware MIDI route is independent of the audio mode (test_session.cpp:951, kept).
- The other suites that exec the staged DDL but do not touch output modes: adi_ui_document_tests (tests/test_ui_document.cpp:3636) and adi_ui_shell_tests (test_ui_shell.cpp:18005,31356).
- adi_migrate_tests: legacy audio track→hw_out rows are untouched and outside the plan (plan.cpp:144-149). The real 1.31 upgrade case can only be written when the step is switched on.

DROPPED from the draft:
- the marker-trigger cases (no triggers now);
- the text-projection case (TEXT-PROJECTION.md does not print output modes today; no change);
- the mono -6 dB case (moves to SC-615).

### amends
- docs/format/pending/track-routing-1.31.sql and .md: the mode CHECK, output_ref and its CHECKs, the marker renamed to audio_io, and the note that min_reader cannot tell staged revisions apart (the key does). These files are staged, not frozen, so ADR-0144 d3 (DECISIONS.md:9328-9333) does not apply: check 9 compares only history/, whose newest file is schema-1.23.sql.
- SPEC §6.7 Routing (docs/format/SPEC.md:778-803) and the routing comment in schema.sql (:327-344), amended explicitly:
  - "One routing table for every signal connection" gains a stated exception. A track's hardware AUDIO output (Ext. Out) lives in track_outputs as a 1-based text ref, not a port index. External inputs already live outside it, in tracks.input_ref (schema.sql:247).
  - Audio To is exclusive, as in Live, so the Direct Routing argument (SPEC.md:790-791) does not govern it. MIDI hardware output stays a routing hw_out row (SPEC.md:780-785).
  - It defines the ext:mono:N / ext:stereo:L grammar for both input_ref and output_ref.
  - An unresolvable channel is normal: silent and kept.
  - Legacy audio track→hw_out rows remain outside the plan.
- SPEC §9.1 (SPEC.md:1474-1486) and §11/§11.1 (SPEC.md:1610-1673): cited, not changed.
- ADR-0203 d3 (DECISIONS.md:15956-15957), which refines ADR-0065 (DECISIONS.md:3469): Audio To's states become the ADR-0065 default or a track route, Sends Only, and Ext. Out with its channel. No Output is gone, per ADR-0283 d11, which this ADR carries without amending.
- docs/OPS.md:1924-1928 routing.setTrackAudioOutputMode: the payload becomes {id, mode, ref}; ref is required exactly for 'ext_out'; 'no_output' is gone; mono refs are refused until SC-615. Payloads live in every saved ops row (OPS.md:76-81), and no shipped ops row can hold 'no_output'.
- No ADR records 1.31 today, so ADR-0286 becomes the 1.31 routing ADR.
- PLAN.md:1270 (MX-25): "Sends Only and No Output as an output state in a side table" becomes "Sends Only and Ext. Out (with its channel) as an output state in a side table".
- collab/README.md: reserve ADR-0286. RESERVATIONS.md:33 (recorded by win and the routing seat): add Ext. Out, output_ref and the audio_io rename, with no new minor. RESERVATIONS.md:50: next free ADR-0287. collab/win.md: the scope change.
- tools/validate_schema.py [9e].
- docs/SANITY-CHECK.md:882 (SC-628) when it lands. SANITY-CHECK.md:869 (SC-615) notes that the per-track width is carried by 1.31 and that the mono sum and mono Main/Cue Out remain its own. The cue.controls key and whether it needs a minor are SC-615's ADR, by the 1.28 precedent (pending/midi-output-1.28.md:1-12; store.cpp:568-571) and SPEC.md:1358-1359 ("Missing/malformed values use defaults").
- docs/LIVE-REFERENCE.md after the readings below.

### openQuestions
[
 "Live 12 with a stored Ext. Out channel that the current device or Output Config lacks: is the choice shown greyed and kept? Is the track silent or sent elsewhere? ADI's choice is to keep it, show it greyed and play the track silent, as Ext. In does (recording_edits.hpp:26-33) and as Main Out does with a missing pair (cue_monitor.cpp:349-366). Test 6's greyed case depends on this reading.",
 "Live 12 after Output Config splits a stored stereo pair into its two monos, or joins two monos into a pair: is the stored choice kept as unavailable, or remapped? ADI keeps it and does not remap.",
 "Live 12 with Ext. Out: do the track's sends still feed their returns? LIVE-REFERENCE.md:829-830 measures this only for Sends Only. ADI keeps the sends.",
 "Live 12 export with a track on Ext. Out: is that track left out of the Main export, and does Live render in real time or refuse? ADI leaves it out of Main and refuses offline render, by its existing hardware-audio rule (render/queue.cpp:565-578).",
 "Live 12: what does Configure... in Audio To open? (Not recorded. ADI reuses Audio From's handler, Settings > Audio, ui_main.cpp:3006-3009.)",
 "Live 12 on grouping: does Ext. Out, or Sends Only, count as the 'custom destination' that grouping keeps (LIVE-REFERENCE.md:874-875)?",
 "For SC-615, not this row: is the mono sum exactly x0.5 (-6.02 dB) or 6.0 dB? LIVE-REFERENCE.md:871-873 says only 'attenuated by 6 dB'."
]

### expectedSize
One pull request, medium size: about 850-1,000 lines including tests, roughly 45% tests.
- Format: about 45 lines. The staged DDL (column, two CHECKs, marker rename), the .md (about 15), the SPEC §6.7 amendment and the schema.sql comment (about 15), and validate_schema [9e] (about 30).
- Store, reader and op: about 120 lines.
  - The enum: NoOutput becomes ExtOut, plus a ref.
  - The store_rows and snapshot readers.
  - The op payload and its inverse, with grammar validation and mono refused.
  - The marker key renamed at store.cpp:466-472 and 661-670.
- Engine: about 150-220 lines. A per-track hardware output writes the track's post-mixer signal to its physical stereo pair through OutputChannelMap::packedPair. It stays out of Main and out of export, and is silent when the pair is unavailable. The plan's NoOutput branch is removed. The mono sum (x0.5 or 6 dB) is NOT built here; it is SC-615's.
- UI: about 100-120 lines. Audio To in Live's order, the Ext. Out pair sub-list, Configure... reusing Audio From's handler, a greyed unavailable choice, the "Ext. Out" label, and No Output removed.
- Offline admission: about 15 lines.
- Docs: about 60 lines (ADR-0286, the ADR-0203 d3 note, OPS.md, PLAN, RESERVATIONS, README).
- Tests: about 350-450 lines.
- No migration code beyond the staged step, no load-time conversion, no triggers and no text-projection change.

