-- SC-277 migration DDL for reserved minor 1.31.

CREATE TABLE track_inputs (
    track_id        INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    -- The receiver owns the row. A source deletion removes its listeners in
    -- the captured edit, so a generic copy only walks the receiver's FK.
    source_track_id INTEGER NOT NULL REFERENCES tracks(id),
    tap             TEXT NOT NULL CHECK (tap IN ('pre_fx','post_fx','post_mixer','plugin_output')),
    source_device_id INTEGER REFERENCES devices(id) ON DELETE CASCADE,
    output_index     INTEGER CHECK (output_index BETWEEN 0 AND 4294967294),
    CHECK ((tap='plugin_output') = (source_device_id IS NOT NULL)),
    CHECK ((tap='plugin_output') = (output_index IS NOT NULL)),
    CHECK (track_id <> source_track_id)
) STRICT;

CREATE INDEX track_inputs_source ON track_inputs(source_track_id);
CREATE TABLE track_outputs (
    track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    mode     TEXT NOT NULL CHECK (mode IN ('sends_only','ext_out')),
    output_ref TEXT,
    CHECK ((mode='ext_out') = (output_ref IS NOT NULL)),
    CHECK (output_ref IS NULL OR (instr(output_ref, char(0))=0 AND (
        (output_ref GLOB 'ext:stereo:[1-9]*' AND substr(output_ref,12) NOT GLOB '*[^0-9]*') OR
        (output_ref GLOB 'ext:mono:[1-9]*' AND substr(output_ref,10) NOT GLOB '*[^0-9]*')
    )))
) STRICT;

-- The tables affect playback. Keep the marker for the life of the schema.
INSERT INTO extensions(ns,key,criticality,min_reader)
VALUES('org.adidaw.track-routing','audio_io','essential',1031)
ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET
    criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader);
