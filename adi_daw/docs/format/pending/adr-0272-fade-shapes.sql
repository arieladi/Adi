-- SPDX-License-Identifier: AGPL-3.0-or-later
-- ADR-0272 manual fade shapes, reserved schema 1.29.
-- Apply after the released 1.28 schema with the Auto Fades and Clip Volume
-- fragments. No un-authored shape needs a row, and either side can keep using
-- the legacy fade law while the opposite side has its own shape.
--
-- The essential marker warns readers that would omit custom fade shapes.
-- It follows the rows through captured edits and cascaded clip deletion as
-- well as direct fades. If either side remains on any clip, keep the marker.
CREATE TABLE clip_fade_shapes (
    clip_id   INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
    in_shape  BLOB,
    out_shape BLOB,
    CHECK(in_shape IS NOT NULL OR out_shape IS NOT NULL)
) STRICT;

CREATE TRIGGER clip_fade_shapes_mark_essential
AFTER INSERT ON clip_fade_shapes
BEGIN
    INSERT INTO extensions(ns,key,criticality)
    VALUES('org.adidaw.clip-fade-shapes','shapes','essential')
    ON CONFLICT DO UPDATE SET criticality=excluded.criticality
    WHERE extensions.criticality<>excluded.criticality;
END;

CREATE TRIGGER clip_fade_shapes_unmark_essential
AFTER DELETE ON clip_fade_shapes
WHEN NOT EXISTS (SELECT 1 FROM clip_fade_shapes)
BEGIN
    DELETE FROM extensions
    WHERE ns='org.adidaw.clip-fade-shapes' AND key='shapes' AND scope_kind='project' AND scope_id IS NULL;
END;
