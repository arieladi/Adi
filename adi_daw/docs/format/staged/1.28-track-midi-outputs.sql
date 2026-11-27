-- SPDX-License-Identifier: GPL-3.0-or-later
-- SC-404. Reserved 1.28 fragment. Apply when minors 1.24 through 1.27 have landed.
-- A track with no row has no external MIDI output. The destination identifies
-- a MIDI Ports Settings output by its identifier and keeps its original name.

CREATE TABLE track_midi_outputs (
    track_id  INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,
    port_id   TEXT    NOT NULL CHECK (substr(port_id, 1, 4) = 'out:' AND length(port_id) > 4
                                      AND instr(port_id, char(0)) = 0),
    port_name TEXT    NOT NULL CHECK (instr(port_name, char(0)) = 0),
    channel   INTEGER NOT NULL CHECK (channel BETWEEN 1 AND 16),
    mpe_upper   INTEGER CHECK (mpe_upper IN (0, 1)),
    mpe_members INTEGER CHECK (mpe_members BETWEEN 1 AND 15),
    CHECK ((mpe_upper IS NULL) = (mpe_members IS NULL))
) STRICT;
