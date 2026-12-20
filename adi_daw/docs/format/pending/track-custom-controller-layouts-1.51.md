# Custom Controller Layout (SC-242)

Stage the adjacent SQL at 1.51 after the fixed layouts at 1.37. No backfill
is needed. A row in `track_custom_controller_layouts` selects Custom for
that MIDI or instrument track. The pinned key is a MIDI key number. Octave
and pitch class identify the note to play. The other four fields hold the
key subset, skip interval, octave interval and unfilled-note policy.

`track.setControllerLayout` stores one choice in a single undo step. A
custom edit replaces any fixed row. Selecting a fixed layout clears the
custom row. All Keys has no row in either table. Removing a tuning hides
the controls and preserves the track preference.

## Measured controls, 20 and 21 December 2026

The editor recognizes one distinct tuning on the key map, with seven or
nineteen equally spaced degrees in a 1200-cent octave. The octave limits
are measured lists. Limits for other tunings remain unknown.

| Control | 7-EDO | 19-EDO |
|---|---|---|
| Play octave | -7 through 12 | 0 through 6 |
| Pitch class | numbered steps 0 through 6 | 19 named degrees |
| Skip Every | 1 through 6 | 1 through 18 |
| Octave Every | 1 through 12 | 1 through 19 |
| Octave Every on first use | 12 | 12 |
| Octave Every after Reset | 7 | 19 |

Both start and reset at key 60, octave 2, the first pitch class, All
Keys, Skip Every 1 and Silence. Accepting a typed count writes a separate
undo step. Cancel after Reset keeps those previously entered counts.
Changing the tuning leaves the track preference in place.

The editor and per-track persistence were observed. The four input runs
could not be recorded. This step leaves incoming MIDI processing unchanged
until key-to-pitch and silence examples are available.
