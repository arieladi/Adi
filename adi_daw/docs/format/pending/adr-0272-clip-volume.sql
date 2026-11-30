-- ADR-0272 Clip Volume, reserved schema 1.29.
-- Apply with the Auto Fades fragment after the released 1.28 schema.
--
-- One versioned CBOR record per clip with authored points. Gain is in dB;
-- increasing fractional frame coordinates refer to the forward original
-- file. Trim, placement and Warp changes keep those file coordinates,
-- including when Auto-Warp changes the playback window. An absent row means
-- unit gain. The development fixtures leave the production version unchanged.
--
-- The project marker tells older readers that ignoring these rows would
-- change playback. Side-table triggers cover captured row edits, Undo/Redo
-- and cascade deletes as well as direct set-volume operations.
CREATE TABLE clip_volume_envelopes (
    clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
    data BLOB NOT NULL
) STRICT;

CREATE TRIGGER clip_volume_mark_essential
AFTER INSERT ON clip_volume_envelopes
BEGIN
    INSERT INTO extensions(ns,key,criticality)
    VALUES('org.adidaw.clip-volume','envelopes','essential')
    ON CONFLICT DO UPDATE SET criticality=excluded.criticality
    WHERE extensions.criticality<>excluded.criticality;
END;

CREATE TRIGGER clip_volume_unmark_essential
AFTER DELETE ON clip_volume_envelopes
WHEN NOT EXISTS (SELECT 1 FROM clip_volume_envelopes)
BEGIN
    DELETE FROM extensions
    WHERE ns='org.adidaw.clip-volume' AND key='envelopes' AND scope_kind='project' AND scope_id IS NULL;
END;
