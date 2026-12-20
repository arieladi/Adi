-- SC-242. A row selects Custom for that track. Fixed choices still use 1.37.
CREATE TABLE track_custom_controller_layouts (
    track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    pinned_key INTEGER NOT NULL CHECK (pinned_key BETWEEN 0 AND 127),
    play_octave INTEGER NOT NULL CHECK (play_octave >= 0),
    pitch_class INTEGER NOT NULL CHECK (pitch_class >= 0),
    map_to TEXT NOT NULL CHECK (map_to IN ('all','black','white')),
    skip_every INTEGER NOT NULL CHECK (skip_every >= 1),
    octave_every INTEGER NOT NULL CHECK (octave_every >= 1),
    unfilled TEXT NOT NULL CHECK (unfilled IN ('silence','following'))
) STRICT;
