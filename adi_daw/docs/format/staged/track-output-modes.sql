-- SC-277 staged additive format change. The canonical schema and migration
-- version are assigned together when this is accepted.

CREATE TABLE track_outputs (
    track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    mode     TEXT NOT NULL CHECK (mode IN ('sends_only','no_output'))
) STRICT;
