# Reserved 1.31 track audio routing

`track_inputs` contains one optional Audio From row per receiving track. The
row names the source track and its `pre_fx`, `post_fx`, or `post_mixer` tap.
For ADR-0292 a fourth tap, `plugin_output`, requires both
`source_device_id` (the hosted instrument instance on the source track)
and `output_index` (the VST3 audio output bus index or CLAP output port ID).
The three track taps leave both fields NULL. Removing the device removes
the route in the same captured edit. An unavailable output stays silent.
The receiver owns the row. Deleting the receiver cascades to the row. A
source is a reference. The captured track deletion removes its listeners'
input rows and restores them on Undo. A generic copy of the source therefore
follows no foreign-key ownership edge into other tracks.

`track_outputs` contains one optional Audio To mode per track (ADR-0288).
The track owns the row. With no row, the track feeds its saved destination
or its parent or Main. Both `sends_only` and `ext_out` bypass that destination
and keep the sends. Only `ext_out` has an `output_ref`. Its grammar is in
SPEC §6.7. The editor accepts stereo pairs. Until SC-615 a mono reference
reads as an unavailable output. Missing outputs remain stored and silent.
An offline Main render includes the returns fed by the sends.

The earlier preview used `audio_routes` and allowed `no_output`. No released
schema wrote either. The marker name distinguishes the two previews because
both have minimum reader 1031. An older reader seeing the new marker opens
read-only and refuses playback and rendering.

The migration installs the project-wide essential marker
`org.adidaw.track-routing/audio_io` with minimum reader `1031`.
Readers without that support refuse to play the project. The marker stays
for the life of the schema. A build that understands 1.31 requires both
routing tables to recognize the marker.
