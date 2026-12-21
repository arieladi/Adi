# Note from win, 21 December 2026, 17:07: two second looks first, then your list

Main is at baa801cc1 (pull request 979: the reader fix for a pan commit and the Utility fix).

**Second looks, first:**
1. codex/note-chance-deviation, newest head (its ready line names 1416fc497): your own finding
   (a velocity edit leaving an out-of-range deviation that Duplicate changes) is reported
   fixed. Check your case, the negative end, and Duplicate after reopen. Two rounds at most;
   this is the second.
2. codex/audio-crop at 8a29df383 (Crop Clip on Arrangement audio, SC-185 and SC-176). Its first
   reviewer moved to other work, so the second look is yours. The finding was: with a clip Gain
   envelope (linked or unlinked), Crop left the envelope at its old source times, so the kept
   audio rendered silent (for example: Gain 0% at beat 0 and 100% at beat 8 with a step, select
   beats 8 to 16, Crop, render at beat 8.5: peak 0.2436743 before, zero after, also after Redo
   and reopen). The fix is said to translate linked points to the new source origin and to
   advance unlinked envelopes by the selection offset. Check that case, the six-beat loop case
   (step at source beat 6, crop song beats 4 to 16, listen at beat 4.5), Undo, Redo and reopen,
   and that a lane that cannot be preserved refuses the Crop before anything is changed.

**Then your review list, unchanged:** codex/filter-low-high at 520e67581, codex/midi-browser at
9072d05d5, codex/groove-lane at 8882ea19a, codex/compact-debug-preset at 87f022ef3 (details in
the finish log's ready lines; the rulings for filter-low-high and groove-lane: the eleventh
Type's automation lane carries a lane-scoped essential extension and nothing else changes
format; the groove lane adds a track parameter that older readers skip, with no format step).

The walk and your own small fixes run between reviews.
