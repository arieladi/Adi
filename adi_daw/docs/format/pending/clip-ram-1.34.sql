-- SC-219, staged for 1.34 after the Session tables.
-- The launch row stays readable by Session projects predating this column.
ALTER TABLE audio_clips ADD COLUMN ram_mode INTEGER NOT NULL DEFAULT 0 CHECK (ram_mode IN (0,1));
UPDATE audio_clips SET ram_mode=1 WHERE clip_id IN (SELECT clip_id FROM clip_launch WHERE ram_mode=1);
