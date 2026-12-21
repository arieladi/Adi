-- SC-305. Per-rack display preference. The default follows the rack kind.
CREATE TABLE rack_auto_select (
    device_id INTEGER PRIMARY KEY REFERENCES devices(id) ON DELETE CASCADE,
    enabled INTEGER NOT NULL CHECK (enabled IN (0, 1))
);
