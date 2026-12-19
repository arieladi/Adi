# MIDI controller layouts (SC-242)

Apply the adjacent SQL at 1.37. No backfill or playback marker is needed.
The layout affects incoming keys only. It does not change the tuning,
the project key map or recorded note data.

A MIDI or instrument track without a row uses All Keys. The other fixed
choices are Black Keys Only, White Keys Only and Closest in Pitch to
Keyboard (Live 12, 15.3.2). Removing a tuning leaves the preference
intact. The selector needs both storage and a tuning on the key map.
