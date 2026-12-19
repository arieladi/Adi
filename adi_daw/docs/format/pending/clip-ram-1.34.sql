-- SC-219, staged for 1.34. A missing row means normal disk playback.
CREATE TABLE clip_ram (
    clip_id INTEGER PRIMARY KEY REFERENCES audio_clips(clip_id) ON DELETE CASCADE
) STRICT;

-- Preserve RAM mode on existing Session clips.
INSERT INTO clip_ram(clip_id)
SELECT l.clip_id FROM clip_launch l JOIN audio_clips a ON a.clip_id=l.clip_id
WHERE l.ram_mode=1;
