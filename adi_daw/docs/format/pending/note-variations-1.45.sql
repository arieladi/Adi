-- SC-230 / MI-09. Chance already lives in ANOT, in hundredths of a percent.
-- The signed SQL note_id retains the ANOT bit pattern, as in note_expression.
CREATE TABLE note_variations (
    id INTEGER PRIMARY KEY,
    clip_id INTEGER NOT NULL REFERENCES clips(id) ON DELETE CASCADE,
    note_id INTEGER NOT NULL CHECK (note_id <> 0),
    deviation INTEGER NOT NULL DEFAULT 0 CHECK (deviation BETWEEN -126 AND 126),
    group_id INTEGER CHECK (group_id > 0),
    mode TEXT CHECK (mode IN ('all', 'one')),
    CHECK ((group_id IS NULL) = (mode IS NULL)),
    CHECK (deviation <> 0 OR group_id IS NOT NULL),
    UNIQUE (clip_id, note_id)
) STRICT;
