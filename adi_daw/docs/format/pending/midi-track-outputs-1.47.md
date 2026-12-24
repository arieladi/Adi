# MIDI To another track (SC-277)

Staged for 1.47. Apply the companion SQL to a fixture to exercise this step.
The released schema and reader version stay unchanged.

A MIDI or instrument track may send to one other MIDI or instrument track.
The channel is 1 through 16. The route replaces a hardware MIDI To selection
in one edit. It carries events into the receiving chain and leaves audio
routing alone. The sender owns the row. Absence means no track destination.

Deleting a receiver clears its incoming rows in the same undoable edit.
A copied group remaps internal destinations. A copy within the project may
retain an external receiver. A transfer to another project drops external
references, and a destination without this table omits the staged rows.
