-- SC-277 staged additive format change. The canonical schema and migration
-- version are assigned together when this is accepted.

CREATE TABLE track_inputs (
    track_id        INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    source_track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
    tap             TEXT NOT NULL CHECK (tap IN ('pre_fx','post_fx','post_mixer','post_midi_fx')),
    CHECK (track_id <> source_track_id)
) STRICT;

CREATE INDEX track_inputs_source ON track_inputs(source_track_id);

CREATE TABLE track_outputs (
    track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    mode     TEXT NOT NULL CHECK (mode IN ('sends_only','no_output'))
) STRICT;
