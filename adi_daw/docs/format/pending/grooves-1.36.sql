-- MI-05. The pattern is a clip-local ANOT stream. A missing assignment
-- means None. A missing global row means 100 percent.
CREATE TABLE groove_pool (
    id INTEGER PRIMARY KEY CHECK (id>0),
    name TEXT NOT NULL CHECK (length(name)>0),
    length_ticks INTEGER NOT NULL CHECK (length_ticks>0),
    base_ticks INTEGER NOT NULL CHECK (base_ticks>0),
    quantize REAL NOT NULL DEFAULT 0 CHECK (quantize BETWEEN 0 AND 100),
    timing REAL NOT NULL DEFAULT 100 CHECK (timing BETWEEN 0 AND 100),
    random REAL NOT NULL DEFAULT 0 CHECK (random BETWEEN 0 AND 100),
    velocity REAL NOT NULL DEFAULT 0 CHECK (velocity BETWEEN -100 AND 100),
    data BLOB NOT NULL
) STRICT;

CREATE TABLE clip_grooves (
    clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,
    groove_id INTEGER NOT NULL REFERENCES groove_pool(id) ON DELETE CASCADE
) STRICT;

CREATE TABLE groove_global (
    id INTEGER PRIMARY KEY CHECK (id=1),
    amount REAL NOT NULL CHECK (amount BETWEEN 0 AND 130)
) STRICT;

INSERT INTO extensions(ns,key,criticality,min_reader)
VALUES('org.adidaw.grooves','pool','essential',1036)
ON CONFLICT(ns,key,scope_kind,IFNULL(scope_id,-1)) DO UPDATE SET
    criticality=excluded.criticality,min_reader=max(extensions.min_reader,excluded.min_reader);
