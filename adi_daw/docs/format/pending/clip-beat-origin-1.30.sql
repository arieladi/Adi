-- SC-210, staged with the clip Warp settings in 1.30.
-- Source tick that reads 1.1.1. An absent row means zero. The source anchors,
-- loop and clip placement keep their original coordinates, including pickups.
CREATE TABLE clip_beat_origins (
    clip_id INTEGER PRIMARY KEY REFERENCES audio_clips(clip_id) ON DELETE CASCADE,
    origin_ticks INTEGER NOT NULL CHECK (origin_ticks BETWEEN 0 AND 1125899906842624)
) STRICT;
