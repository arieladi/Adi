-- SC-562 migration DDL for reserved minor 1.32 (ADR-0286 d5 to d7).

CREATE TABLE track_record_quantize_triplets (
    -- The options row owns the row. track_recording_options.record_grid keeps
    -- the straight base, so its CHECK is unchanged (ADR-0144 d3).
    track_id INTEGER PRIMARY KEY REFERENCES track_recording_options(track_id) ON DELETE CASCADE,
    grid     TEXT NOT NULL CHECK (grid IN ('1/8T','1/8+1/8T','1/16T','1/16+1/16T'))
) STRICT;

-- No marker: Rec-Q acts only when a take lands, never on playback.
