# Editing day

Build the headless `adi_editing_day` target. From the build directory, run
`ctest -R '^adi_editing_day$' --output-on-failure` for the two fixed 12-step
days (1459 and 44). The same gate runs with no arguments or with `--short`.

```sh
./adi_editing_day 4051 128
./adi_editing_day 4051 128 7200
```

Arguments are a nonzero decimal or hexadecimal seed, edits per song (default
128, range 3 to 1900), and seconds (default 0 for one song). A timed run
finishes its current song, including the final history walk. It prints each
seed before starting work. To replay a reported failure, give that seed and
the original number of edits, with no duration. To play just the steps in
a reduction, append `--replay` and their increasing one-based numbers, for
example `./adi_editing_day 6490922866052438784 128 --replay 96 116`.
Each day starts in a new
temporary directory. A second project receives clipboard tests.

## What constitutes a day

The generator uses the xorshift64 sequence from the history retention corpus.
It seeds two short mono WAVs, a Re-Pitch clip with an interior warp marker,
a second audio track, a MIDI part with a full-width note identity, two takes,
a group, a return with an effect rack, routing, mixer strips, volume points,
tempo and meter changes. The seed affects the samples and notes too. The
root has no journal submissions. It includes the default group summing row
because ADR-0174 specifies that first-use Undo materializes those defaults. Edits use OpJournal and the same prepared
commands as the application. The first and last actions exercise audio and
MIDI paste. A deliberate missing-clip deletion checks refusal. Other edits
can also be refused, for example when a chosen marker was already deleted.

The final inventory walks OpRegistry, including newly registered commands.
Counts come from committed journal rows, including the receiving project.
A single gesture may submit several operations. Replay and setup are excluded.
The inventory distinguishes missing generators, commands never drawn, and
attempts that were only refused. The step count includes refused gestures.
The sequence depends on the available choices. Replay on the same revision.

## Checks

* After each commit, Undo and Redo must restore the previous and new rows.
  After saving, walk every transaction in reverse and forward again, checking
  each intermediate state and both history limits. The short chains stay
  below default retention pressure. The separate history retention corpus
  exercises compaction, snapshots, branches and long-lived history.
* Discover tables in SQLite. Compare complete, sorted rows, column names,
  storage classes, integer values, double bits, text and BLOB bytes. Exclude
  journal and checkpoint bookkeeping, SQLite internals, writer lock, agent
  requests and file metadata from material. A refusal must explain itself,
  preserve material and keep the journal count and head. A prepared command
  that succeeds without any requests must also leave them untouched.
* For seeded checkpoints and the final song, close the live Store to checkpoint
  WAL, reopen, close again and compare the file bytes except SQLite's change
  counter and version-valid-for fields at offsets 24 and 92. Check material
  after both opens. Save a Copy starts a new identity and history. Save As
  switches the writer while retaining identity. Check the relocated rows
  apart from media locator strings, resolve the actual files and compare
  their bytes. Return to the original file to exercise its full journal.
* Compare both channels of fresh offline Session renders, sample bit by
  sample bit, at each of 64 and 512 frames per block. Check the opening
  audio and later placements at 48 kHz. Seek in time order to every main
  audio clip start and process through its end, taking the longer span when
  two clips start together. Compare each size with itself before and after
  selected edits' history walks, saves and the complete rewind and replay.
  Require a non-silent seed song and finite samples. The arrangement uses
  no random device. This does not measure real-time scheduling, live input,
  external instruments, gaps between clips or effect tails after clips.
* Run checkProject, including file verification at save boundaries. Check
  foreign keys, clip and source windows, loop lengths, notes, automation
  and clip volume bounds and warp maps. The generator uses musical placements and separate
  take lanes, with no same-lane overlaps intended. The format can also
  represent intentional overlaps in other workflows.
* Compare source and pasted clip and child rows directly, allowing fresh
  identities, destination and position. Copy pins implicit warped fades to
  source ticks. Derive the expected start and end of each new fade domain
  from the source offset, length and fade durations. Check placement separately.
  Compare linked audio by bytes. Undo and redo the receiving transaction.
  Both projects use the current schema. Cross-version fallback, missing
  target devices, Session launches and hardware are outside this fixture.

## Reproducing failures

A failure stops the run. A second fresh fixture must fail the same check
before reduction. The reducer retains the original operands, step numbers
and checkpoint decisions. It removes chunks, retries individual deletions
and, for up to 32 steps, searches shorter ordered subsequences. It starts
at most 64 trials for those short inputs and 256 for longer ones. After
60 seconds it starts no more trials. A trial already running can finish.
The result is the shortest reproducer found within that budget. The test
reports the seed, command summaries and arguments and rechecks the result.
The fixed-seed gate has a 240-second timeout for slower debug builds.
A zero-step result means setup or a final check alone reproduced the failure.
Crashes and external process termination can leave only the last seed.
