-- DEV-04, staged. No change to existing songs until the reserved format step.
CREATE TABLE rack_drum_chains (
    chain_id INTEGER PRIMARY KEY REFERENCES device_chains(id) ON DELETE CASCADE,
    receive_note INTEGER CHECK (receive_note BETWEEN 0 AND 127),
    play_note INTEGER CHECK (play_note BETWEEN 0 AND 127),
    choke_group INTEGER CHECK (choke_group BETWEEN 1 AND 16),
    is_return INTEGER NOT NULL DEFAULT 0 CHECK (is_return IN (0,1)),
    CHECK (is_return = 0 OR receive_note IS NULL),
    CHECK (receive_note IS NOT NULL OR (play_note IS NULL AND choke_group IS NULL))
) STRICT;

CREATE TABLE rack_chain_sends (
    id INTEGER PRIMARY KEY,
    chain_id INTEGER NOT NULL REFERENCES rack_drum_chains(chain_id) ON DELETE CASCADE,
    return_chain_id INTEGER REFERENCES rack_drum_chains(chain_id) ON DELETE CASCADE,
    return_track_id INTEGER REFERENCES tracks(id) ON DELETE CASCADE,
    gain_db REAL NOT NULL DEFAULT 0.0 CHECK (gain_db BETWEEN -150.0 AND 6.0),
    CHECK ((return_chain_id IS NULL) <> (return_track_id IS NULL)),
    CHECK (chain_id <> return_chain_id),
    UNIQUE (chain_id, return_chain_id),
    UNIQUE (chain_id, return_track_id)
) STRICT;
