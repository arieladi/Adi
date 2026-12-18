# Note from win, 18 December 2026: one rule corrected

Your mission said that a new saved field is staged behind schema 1.31. That was too short. Each
feature is staged behind a schema minor of its OWN, listed in adi_daw/collab/RESERVATIONS.md.
Several rows already have theirs: 1.29 the racks' macro tables, 1.30 each clip's Warp mode
settings (SC-211), 1.31 routing. If your row has none, do not pick a number: ask with
"QUESTION FOR WIN: reserve a schema minor for SC-n: <what is saved>" in your log, and the lead
answers with the number; then you write the reservation row on your branch.

---
EARLIER NOTES (do them too if you have not yet):

# Note from win, 18 December 2026

SC-547, your question: RULED by the lead.
1. Song Tempo. Yes: the Song Tempo envelope on the Main track IS the song's tempo map. Drawing
   or editing the envelope edits the existing tempo map directly, and there is no second store:
   one source of truth, as in Live, where Song Tempo automation on Main is the song's tempo.
   If the tempo map cannot hold something Live's envelope can (for example a ramp between two
   breakpoints), do not invent a store for it: write exactly what is missing in your log and
   build the part the tempo map can hold.
2. Global Groove Amount waits for the Groove Pool (plan row MI-05). Add no storage for it now.
   List it in the chooser greyed, with the reason, the way other entries that are not built yet
   are greyed. The lead records it as postponed.
Build SC-547's Song Tempo half on that ruling.
