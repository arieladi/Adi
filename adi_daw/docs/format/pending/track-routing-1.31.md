# Reserved 1.31 track audio routing

`track_inputs` contains one optional Audio From row per receiving track. The
row names the source track and its `pre_fx`, `post_fx`, or `post_mixer` tap.
The receiver owns the row. Deleting the receiver cascades to the row. A
source is a reference. The captured track deletion removes its listeners'
input rows and restores them on Undo. A generic copy of the source therefore
follows no foreign-key ownership edge into other tracks.

`track_outputs` contains one optional Audio To mode per track. `sends_only`
and `no_output` suppress its direct output. The track owns its mode row.

The migration installs the project-wide essential marker
`org.adidaw.track-routing/audio_routes` with minimum reader `1031`.
Readers without that support refuse to play the project. The marker stays
for the life of the schema. A build that understands 1.31 requires both
routing tables to recognize the marker.
