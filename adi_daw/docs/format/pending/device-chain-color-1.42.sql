-- SC-308, reserved 1.42. No row means the chain has no custom colour.
CREATE TABLE device_chain_colors (
    chain_id INTEGER PRIMARY KEY REFERENCES device_chains(id) ON DELETE CASCADE,
    color INTEGER NOT NULL CHECK (color BETWEEN 0 AND 69)
) STRICT;
