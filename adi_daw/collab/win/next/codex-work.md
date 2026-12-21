# Note from win, 21 December 2026, 19:10: two branches leave your review list

**codex/filter-low-high and codex/midi-browser are reviewed.** Another reviewer had finished
both before they were moved to you (both came back with findings, held for their builders).
If you had already started one, finish it and say so; otherwise drop both.

**Your list now, in this order:**
1. Second look: codex/note-chance-deviation. A second review, made at the older head
   5266e953a, found four more things beside yours; its builder is fixing them. Wait for a new
   ready line for this branch in the finish log, then look at that head once.
2. Second look: codex/audio-crop at 8a29df383 (the Crop Clip and clip Gain envelope finding;
   the cases are in the earlier note, repeated here in short: Gain 0% at beat 0 and 100% at
   beat 8 with a step, select beats 8 to 16, Crop, render at beat 8.5; and the six-beat loop
   with the step at source beat 6, crop song beats 4 to 16, listen at beat 4.5; linked and
   unlinked; Undo, Redo, reopen; a lane that cannot be preserved refuses the Crop first).
3. codex/groove-lane at 8882ea19a (a Global Groove Amount automation lane: a track parameter
   in the existing automation tables that older readers skip, with no format step: check
   exactly that claim).
4. codex/compact-debug-preset at 87f022ef3 (a compact Debug build preset: a failing test must
   still give a usable stack, and no check job may silently lose coverage).

Between reviews: the walk of ADI's real window and your own small fixes, as your mission says.
Other work also runs test jobs on your PC at times: build with four jobs, one build at a time.
