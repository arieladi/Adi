-- SC-211. Staged with 1.30. NULL keeps each mode's measured default.
CREATE TABLE clip_warp_settings (
    clip_id INTEGER PRIMARY KEY REFERENCES audio_clips(clip_id) ON DELETE CASCADE,
    preserve INTEGER CHECK (preserve IN (0,1,2,4,8,16,32)),
    loop_mode INTEGER CHECK (loop_mode IN (0,1,2)),
    transient_envelope INTEGER CHECK (transient_envelope BETWEEN 0 AND 100),
    tones_grain REAL CHECK (tones_grain BETWEEN 1 AND 1000),
    texture_grain REAL CHECK (texture_grain BETWEEN 1 AND 1000),
    fluctuation REAL CHECK (fluctuation BETWEEN 0 AND 100),
    formants REAL CHECK (formants BETWEEN 0 AND 100),
    envelope INTEGER CHECK (envelope BETWEEN 8 AND 256),
    seed INTEGER CHECK (seed >= 0)
) STRICT;

-- A reader which ignores these parameters would play a different sound.
INSERT INTO extensions(ns,key,criticality,min_reader)
VALUES('org.adidaw.clip-warp','settings','essential',1030)
ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET
    criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader);
