-- SC-326, staged for 1.46. An axis belongs to a hosted device, including one
-- still showing its default panel. Unassigned axes have no parameter ID.
CREATE TABLE device_panel_axes (
    device_id INTEGER PRIMARY KEY REFERENCES devices(id) ON DELETE CASCADE,
    x_param_id TEXT CHECK (length(x_param_id) > 0),
    y_param_id TEXT CHECK (length(y_param_id) > 0),
    CHECK (x_param_id IS NOT NULL OR y_param_id IS NOT NULL),
    CHECK (x_param_id <> y_param_id)
);
