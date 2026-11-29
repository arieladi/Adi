# The design files of the night of 28 November, as evidence

On the night of 28 November 2026 win's sessions read the code and the record and wrote these files.
ADR-0272 rests on ten of them ("wrote ten files of design and gaps"), and its decision 5 relies on the
inventory of the 141 undoable operations. Until the audit of 29 November they existed only on the lead's
machine, in no repository, and no record named them. They are committed so that the seats that build from
ADR-0269 to ADR-0273 can read them.

**Read them as evidence, not as rules.** They were written before the director answered the choices they
put. His answers are ADR-0272 (decisions 1 to 10) and ADR-0273. Where a file and a decision disagree, the
decision wins. Known cases:

- `take-lanes-spec.md` proposes a 4 ms fade at every edge a comp makes "if choice A is a". He answered the
  other way: nothing fades by itself (ADR-0272 d1, ADR-0273 d5). Its part B8 describes "MIDI passes as
  today" under its choice D; he chose loop recording as Live does (ADR-0272 d4).
- `mixview-chain-place-spec.md` writes its rules R1 to R5 for one block of functions with one place, under
  its choice A. He chose the other: the functions stay ordinary devices, each movable, and "one place" is
  only where a new one is put by default (ADR-0272 d7).
- `background-jobs-and-two-checks.md` read the export chain of that night, which kept the song playing
  during an export. That chain was not pursued (ADR-0272); an export stops the song (ADR-0270 d1).
- `landing-conflict-map.md` describes the branches as they stood that night. It is out of date by design.
- `parity-plan-rows-draft.md` is a draft. None of its rows is in `docs/PLAN.md` until win writes them, and
  its seven choices are still the director's.

| File | What it is | Behind which decision |
|---|---|---|
| `declared-reads-inventory.md` | Every undoable operation, what it reads and what it changes; the one that reads outside the journal; the work list and the test for the seat that builds it | ADR-0269 d10, ADR-0272 d5 |
| `take-lanes-spec.md` | Take lanes and comping: what to build and in what order | ADR-0269 d4, ADR-0272 d1, d4; PLAN CT-01 to CT-05 |
| `audio-files-gap-list.md` | A song's audio files: each rule of ADR-0271 against the code | ADR-0271, ADR-0272 d2, d3 |
| `mixview-chain-place-spec.md` | Where the Mix View's processing sits in a track's chain | ADR-0269 d3, ADR-0272 d7 |
| `background-jobs-and-two-checks.md` | The seven stops of a background job against the code, and two checks of fact | ADR-0270 d3 to d6 |
| `zone-model-spec.md` | One sample zone and its mappings, shared by OneShot's slices, Sampler's layers and the Drum Rack | ADR-0272 d9; SC-482, SC-483 |
| `session-view-measures-and-gaps.md` | What stands between the Session View's built parts and a view the director can use | ADR-0269 d1, d2, ADR-0272 d8 |
| `adi-shaper-against-the-chain.md` | ADI-Shaper: what is built on branches and not on main, against its parity list | ADR-0272 d9; SC-481 |
| `review-of-the-three-reviews.md` | A second reading of the three reviews of 28 November: recording, Undo, saving | ADR-0269, ADR-0271, ADR-0272 |
| `landing-conflict-map.md` | Which chains collided with which, that night | none; a landing aid |
| `parity-plan-rows-draft.md` | Plan rows drafted from the three device parity lists, with seven choices | SC-481 to SC-483 ("plan rows owed by win") |
| `devices-and-tools.md` | Every device and tool ADI has or plans, as given to the director's outside panel | none; an inventory of 28 November |
| `streams-account.md` | What the 21 streams of 28 November produced, stream by stream | ADR-0272 d9 |
