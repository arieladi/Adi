# Rack chain levels and panning (SC-303)

Format 1.43 is reserved. Apply [the pending SQL](rack-chain-mix-1.43.sql)
once at that step. The current format and its creation script stay unchanged.

A rack chain can have one row in `rack_chain_mix`. Its key is the chain ID.
Deleting the chain also removes the row. An absent row or table plays at
0 dB with pan centred. The table starts empty, including on migration.
Editing a level or pan requires the table. Muting and soloing continue to
use `device_chains.muted` and `device_chains.soloed` in earlier songs.

| Field | Unit and range | Default |
| --- | --- | --- |
| `volume_db` | dB from −150 (silence) through +6 | 0 |
| `pan` | −1 (left) through +1 (right) | 0 |

Both controls act at the chain output before the rack sums its branches.
Playback uses the track pan law pending a chain measurement (DF-E73).
A selector fade attenuates the result independently of the stored volume.
The mixer and Chain List address the same chain ID. Folding either a track
or a nested chain changes only that window's view.
