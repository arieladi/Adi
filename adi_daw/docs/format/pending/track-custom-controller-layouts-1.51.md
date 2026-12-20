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

## Limits of the 20 December 2026 reading

The Configure MIDI Layout controls were read with 19-EDO. Reset pins key
60 to octave 2, pitch class 0. It selects All Keys, Skip Every 1, Octave
Every 12 and Silence. The measured ranges are 0 through 6 for octave,
0 through 18 for pitch class, 1 through 18 for skip and 1 through 19 for
the octave interval. These limits may depend on the tuning. The editor
currently requires one distinct tuning on the key map, with the 19 equal
degrees of a 1200-cent octave. The format does not impose these upper
limits on other tunings.

The reading verifies the editor and per-track storage. Key-to-pitch
examples are still needed for the custom mapping on incoming MIDI.
Keep this step staged until that path is verified.
