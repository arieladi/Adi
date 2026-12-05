# MIDI output MPE in reserved minor 1.28

SC-406 uses the hardware output row that SC-404 already writes. Its
`routing.channel_map` CBOR retains `midiPort` and `midiChannel` and accepts an
optional pair of keys. `mpeZone` is `lower` or `upper`. `mpeMembers` is an
integer from 1 to 15. Rows without the pair retain their conventional channel.
Audio channel maps are untouched.

The migration step adds no SQLite objects and rewrites no existing rows. The
operation and the mixer enable the new pair at 1.28. A store below 1.28
continues to read the conventional MIDI route. Enable the step after its
predecessors are released and freeze the actual 1.27 schema as usual.
