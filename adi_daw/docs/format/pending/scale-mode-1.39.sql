-- SC-362. A missing singleton means Scale Mode on in C Major.
CREATE TABLE project_scale_mode (
    project_id INTEGER PRIMARY KEY REFERENCES project(id) ON DELETE CASCADE,
    enabled INTEGER NOT NULL CHECK (enabled IN (0,1)),
    root INTEGER NOT NULL CHECK (root BETWEEN 0 AND 11),
    scale_id TEXT NOT NULL CHECK (length(scale_id) > 0)
) STRICT;
