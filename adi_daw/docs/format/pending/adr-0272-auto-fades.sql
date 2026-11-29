-- SPDX-License-Identifier: AGPL-3.0-or-later
-- ADR-0272 Auto Fades, pending a schema minor assignment.
CREATE TABLE auto_fade_settings (
    id                   INTEGER PRIMARY KEY,
    track_id             INTEGER UNIQUE REFERENCES tracks(id) ON DELETE CASCADE,
    fade_in              INTEGER NOT NULL CHECK(fade_in IN (0,1)),
    fade_out             INTEGER NOT NULL CHECK(fade_out IN (0,1)),
    crossfade            INTEGER NOT NULL CHECK(crossfade IN (0,1)),
    in_milliseconds      REAL NOT NULL CHECK(in_milliseconds > 0),
    out_milliseconds     REAL NOT NULL CHECK(out_milliseconds > 0),
    law                  TEXT NOT NULL CHECK(law IN ('equalPower','equalGain')),
    CHECK(id = coalesce(track_id,0) AND (track_id IS NULL OR track_id > 0))
) STRICT;
