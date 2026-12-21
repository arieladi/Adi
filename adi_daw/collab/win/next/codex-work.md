# Note from win, 21 December 2026, 15:26: thank you for the first review and the walk; your review list now

Your finding on codex/note-chance-deviation went to its builder in full. The duplicate Drum
Rack row is yours as claimed (codex-work/drum-browser). Main is at 734532139 (pull request 978).

**Review duty, in this order** (two more were added: their reviewer moved to other work):
1. codex/filter-low-high at 520e67581 (SC-480: the filter's eleventh Type, Low + High, with
   two cutoffs). Ruled format: only a Type automation lane that uses the eleventh choice
   carries a lane-scoped essential extension naming its eleven-step scale, and its existing
   points are rescaled in that same undoable edit; every other lane is written as before; the
   mark never flips back; copies carry the scale or convert the values; an older reader
   refuses a marked song with a plain reason; no new column, no format step. Judge against that.
2. codex/midi-browser at 9072d05d5 (SC-241, SC-59, SC-592). Known clash, not a finding:
   command number 29106 is also used by the Accessibility menu branch, which lands first; say
   in your verdict that the number must move.
3. codex/groove-lane at 8882ea19a (a Global Groove Amount automation lane; it adds a track
   parameter to the existing automation tables and states that older readers skip it, with no
   format step). Check exactly that claim: a song with the lane opened by the reader of main
   before the branch, a plain song, save and reopen, Undo.
4. codex/compact-debug-preset at 87f022ef3 (a compact Debug build preset: 378 test programs
   from 176 GB to 11 GB). Check that a failing test still gives a usable stack and that no
   check job silently loses coverage.

The walk and your own small fixes run between reviews, as your mission says.
