# Drum Rack chains and sends (DEV-04)

The [pending migration](rack-drums-1.44.sql) belongs to format 1.44.
The active creation script and song version stay unchanged.

A drum chain has one mapping keyed to its device chain. Receive selects a
MIDI key. A null Receive means All Notes and disables translation and choke.
A null Play preserves the incoming key. Choke groups run from 1 to 16.
A return is an audio branch and has no Receive, Play or choke.

Each send has one source and one destination. An ordinary drum chain sends
post-fader to a return in its rack. A return mixes into the rack output
unless routed to a song return. Deleting either endpoint removes the send.
The journal captures these dependencies with the chain for Undo.

Pad order follows Receive. Rearranging pads changes the mappings while
the clips keep their original notes.
