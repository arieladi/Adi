-- SC-361. No row means Time. The display format never changes the transport clock.
CREATE TABLE project_time_ruler (
    project_id INTEGER PRIMARY KEY REFERENCES project(id) ON DELETE CASCADE,
    format INTEGER NOT NULL CHECK (format BETWEEN 1 AND 5)
) STRICT;
