-- SC-406. Optional per instance, independent of the track's hardware MIDI To.
CREATE TABLE device_mpe_zones (
    device_id INTEGER PRIMARY KEY REFERENCES devices(id) ON DELETE CASCADE,
    zone      TEXT NOT NULL CHECK (zone IN ('lower','upper')),
    members   INTEGER NOT NULL CHECK (members BETWEEN 1 AND 15)
) STRICT;
