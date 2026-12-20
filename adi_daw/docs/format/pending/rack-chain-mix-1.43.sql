-- SC-303. Reserved 1.43 migration, deliberately absent from new 1.24 songs.
CREATE TABLE rack_chain_mix (
    chain_id INTEGER PRIMARY KEY REFERENCES device_chains(id) ON DELETE CASCADE,
    volume_db REAL NOT NULL DEFAULT 0.0 CHECK (volume_db BETWEEN -150.0 AND 6.0),
    pan REAL NOT NULL DEFAULT 0.0 CHECK (pan BETWEEN -1.0 AND 1.0)
) STRICT;
