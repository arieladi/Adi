# Reserved 1.32 Record Quantization with triplets

`track_record_quantize_triplets` contains one optional triplet row per track
(ADR-0286 d5). The row holds `1/8T`, `1/8+1/8T`, `1/16T` or `1/16+1/16T`.
The track's `track_recording_options` row owns it. Deleting the options row
or the track cascades to the row. The table has no trigger, so the generic
track capture removes it on delete, restores it on Undo and copies it on
duplicate.

`track_recording_options.record_grid` always holds the straight base: `1/8`
for the two 1/8 choices and `1/16` for the two 1/16 choices. Its CHECK is not
widened (ADR-0144 d3). The effective Rec-Q choice is:

- `record_enabled=0`: No Quantization;
- otherwise a triplet row whose base equals `record_grid`: the row's grid;
- otherwise `record_grid`.

A row whose base does not match `record_grid` is ignored. Only an older build
can leave such a row.

The migration writes no row and installs no marker (ADR-0286 d7). Rec-Q acts
only when a take lands, never on playback. An older build reads only
`record_grid`, so it records a triplet track on its straight grid, 1/8 or
1/16. It plays, renders and exports the song as a newer build does.

The degrade has these limits (ADR-0286 d8):

- (a) In an older build, a grid moved away and back brings the triplet
  choice back.
- (b) Undo in an older build of a step that changed only the triplet part
  changes nothing in the file.
- (c) An older build reads a stored `1/8T` Settings default as 1/16. It skips
  the value in a Settings preset and reports it.
- (d) An older build cannot make a triplet track straight with Rec-Q or with
  the op. The triplet part goes only with the track's options row: when the
  track is deleted, or when an older build undoes the step that first created
  that row.

While 1.32 is staged, no song has the table, so a triplet Settings default
gives New and every new track its straight base (`recordQuantizeDefaultFor`),
as an older build records it. New seeds no triplet row.

To activate, fold the DDL into `schema.sql` after the reserved predecessors.
Freeze the actual predecessor, enable the guarded step in
`Store::migrationSteps`, and update the schema minor, `SPEC.md` §11.1 and the
schema validator version together. Move these rules and limits into SPEC
§11.1. Add the table to the text projection coverage manifest when the
native schema includes it. Make `Store::createNewProject` seed the triplet
rows for its four tracks from a triplet default. [Reservations](../../../collab/RESERVATIONS.md)
