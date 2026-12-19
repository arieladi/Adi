-- SC-56, reserved minor 1.33. NULL means no message for this selector.
CREATE TABLE midi_clip_programs (
    clip_id  INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
    bank     INTEGER CHECK (bank BETWEEN 1 AND 128),
    sub_bank INTEGER CHECK (sub_bank BETWEEN 1 AND 128),
    program  INTEGER CHECK (program BETWEEN 1 AND 128),
    CHECK (bank IS NOT NULL OR sub_bank IS NOT NULL OR program IS NOT NULL)
) STRICT;
