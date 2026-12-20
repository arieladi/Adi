-- SC-277. A MIDI To selection belongs to the sending track. On deletion,
-- track_image captures incoming rows too, so Undo can restore the exact routes.
CREATE TABLE midi_track_outputs (
    track_id             INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    destination_track_id INTEGER NOT NULL REFERENCES tracks(id),
    channel              INTEGER NOT NULL CHECK (channel BETWEEN 1 AND 16),
    CHECK (track_id <> destination_track_id)
) STRICT;
CREATE INDEX midi_track_outputs_destination ON midi_track_outputs(destination_track_id);
