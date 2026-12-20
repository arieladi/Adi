-- SC-367. One owner per note. Deletion and duplication follow the object's foreign key.
CREATE TABLE object_info (
    id INTEGER PRIMARY KEY,
    kind TEXT NOT NULL CHECK (kind IN ('track','clip','device','chain')),
    track_id INTEGER UNIQUE REFERENCES tracks(id) ON DELETE CASCADE,
    clip_id INTEGER UNIQUE REFERENCES clips(id) ON DELETE CASCADE,
    device_id INTEGER UNIQUE REFERENCES devices(id) ON DELETE CASCADE,
    chain_id INTEGER UNIQUE REFERENCES device_chains(id) ON DELETE CASCADE,
    text TEXT NOT NULL CHECK (length(text)>0),
    CHECK ((track_id IS NOT NULL) = (kind='track') AND
           (clip_id IS NOT NULL) = (kind='clip') AND
           (device_id IS NOT NULL) = (kind='device') AND
           (chain_id IS NOT NULL) = (kind='chain'))
) STRICT;
