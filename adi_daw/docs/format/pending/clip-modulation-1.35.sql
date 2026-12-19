-- SC-217, AU-06. One stream of clip-local AAUT points per control.
CREATE TABLE clip_modulation (
    id INTEGER PRIMARY KEY,
    clip_id INTEGER NOT NULL REFERENCES audio_clips(clip_id) ON DELETE CASCADE,
    lane TEXT NOT NULL,
    domain TEXT NOT NULL,
    data BLOB NOT NULL,
    linked INTEGER NOT NULL DEFAULT 1 CHECK (linked IN (0,1)),
    loop_enabled INTEGER NOT NULL DEFAULT 0 CHECK (loop_enabled IN (0,1)),
    start_ticks INTEGER NOT NULL DEFAULT 0 CHECK (start_ticks >= 0),
    end_ticks INTEGER NOT NULL CHECK (end_ticks > start_ticks),
    loop_start_ticks INTEGER NOT NULL DEFAULT 0 CHECK (loop_start_ticks >= 0),
    loop_len_ticks INTEGER NOT NULL CHECK (loop_len_ticks > 0),
    UNIQUE (clip_id,lane),
    CHECK ((lane='gain' AND domain='ratio') OR
           (lane='transpose' AND domain='semitones') OR
           (lane='sample_offset' AND domain='sixteenths'))
) STRICT;

INSERT INTO extensions(ns,key,criticality,min_reader)
VALUES('org.adidaw.clip-modulation','envelopes','essential',1035)
ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET
    criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader);
