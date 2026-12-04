-- SC-277 migration DDL for reserved minor 1.31.

CREATE TABLE track_inputs (
    track_id        INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    -- The receiver owns the row. A source deletion removes its listeners in
    -- the captured edit, so a generic copy only walks the receiver's FK.
    source_track_id INTEGER NOT NULL REFERENCES tracks(id),
    tap             TEXT NOT NULL CHECK (tap IN ('pre_fx','post_fx','post_mixer')),
    CHECK (track_id <> source_track_id)
) STRICT;

CREATE INDEX track_inputs_source ON track_inputs(source_track_id);
CREATE TABLE track_outputs (
    track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    mode     TEXT NOT NULL CHECK (mode IN ('sends_only','no_output'))
) STRICT;

-- The tables affect playback. Keep the marker for the life of the schema.
INSERT INTO extensions(ns,key,criticality,min_reader)
VALUES('org.adidaw.track-routing','audio_routes','essential',1031)
ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET
    criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader);
