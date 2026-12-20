-- SC-242. No row means All Keys. Only live MIDI input uses this layout.
CREATE TABLE track_controller_layouts (
    track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    layout   TEXT NOT NULL CHECK (layout IN ('black','white','closest'))
) STRICT;
