# Background jobs: the seven stops against the code, and two checks of fact

Written 28 November 2026, from the local repository only (GitHub closed, nothing built or run).
Code read on **origin/main at `411b3a5ca`** unless a line says otherwise. ADR-0270 and ADR-0271 read on
**origin/win/adr-0269**. One branch not yet on main matters here and is named where it does:
**origin/basics/export-chain at `e7623bee3`** (four SC-479 commits, with a test file).
"Read in the code" means I saw it on that branch at that line. "My inference" means I reasoned it and
did not see it proved.

## Summary for the director

1. Today the Export does **not** stop the song and does not block editing. Nothing of ADR-0270 d1 is built.
2. Two of the review seat's three alarms are true on main: an edit made while a several-track export runs
   reaches the later files, and a plug-in that will not load a second time is left out of the file without a word.
3. The second one is worse than the review said: **Bounce Track in Place and Bounce to New Track have the same hole**,
   and I believe Bounce in Place then removes the plug-in from the track. Freeze is safe: it refuses.
4. Hardware MIDI outputs and live inputs render as silence in an export, and nothing says so.
5. A branch not yet on main (basics/export-chain) already fixes the first two for Export, with tests.
6. Nothing lowers the render's priority, and loading its plug-ins holds the window in one piece.
7. Freeze and Bounce: one at a time, refused while recording, refused if the song changed. But no progress and no Cancel.
8. Check (a), the timed backup: **No**, it does not copy the open file. It uses SQLite's own backup from a pinned read, and checks the copy (a quick check).
9. Check (b), recording: **neither**. When the disk is too slow the take **stops** there, keeps what came before, and says so. No gap is written and recording does not go on, so ADR-0271 d13 is not built.
10. Your choices are at the end: four of them, each with my recommendation.

---

## Part 1. The seven stops, and the user's Export

### What runs in the background today (read in the code)

| Job | Where it starts | Thread | Engine | How the result lands |
|---|---|---|---|---|
| User Export (one file, or one file per track) | `src/juce/ui_main.cpp:799-859` (`chooseExportFile`), `:860-940` (`startRender`) | `render_`, a plain `std::thread` (`:896`) | a second `engine::Session` per job (`src/adi/render/queue.cpp:481-508`) | a file published in the chosen folder (`queue.cpp:687`) |
| Freeze Track | `src/adi/ui/project_document.cpp:1521-1523` → `startTrackRender` `:1562-1673` | a `std::jthread` (`:1664`) | a second Session on a private copy of the song (`src/adi/render/freeze_capture.cpp:237-280`) | applied as one Undo step when ready (`project_document.cpp:1697-1701`) |
| Bounce to New Track, Bounce Track in Place | same `startTrackRender`; `src/adi/bounce_commands.cpp:222, 331` → `src/adi/material_commands.cpp:378-398` (`prepareBounce`) | same jthread | `render::renderWav` on a snapshot copy (`material_commands.cpp:386-391`) | applied as one Undo step (`project_document.cpp:1704-1709`) |
| Stem separation into tracks | `src/adi/control/stem_jobs.cpp:36-60` | none in the app | none | `finishStemJob` commits the stems straight away when the inputs still match |
| A render watched by the job book | `src/adi/control/render_jobs.cpp:18-69` (`TrackedRenderQueue`) | none in the app | | |

The last two have **no caller in the app** (read in the code: `git grep` finds `TrackedRenderQueue` and
`finishStemJob` only in their own files and in `tests/`). The only producer of `JobBook` jobs in the app is
the agent runtime (`src/adi/control/agent_runtime.cpp:165, 201, 234`). So the "proposal" jobs of ADR-0270
d3 do not exist yet. The seven stops apply today to Export, and through d6 to Freeze and the bounces.

The edit-proposal queue already behaves as d3 asks for edits (read in the code,
`src/adi/control/changeset_queue.hpp:1-11`): nothing applies by itself, Apply is the user's act, and a
stale changeset is refused, never rebased. My inference: a rendered proposal should ride on this
queue rather than on a new mechanism.

### The user's Export, which must now stop the song (ADR-0270 d1, d2)

**Today (read in the code).**
- Playback goes on. `chooseExportFile` and `startRender` never touch the transport (`ui_main.cpp:799-940`).
- Editing goes on. The Export window is an ordinary dialog (`ui_main.cpp:784-791`), not a modal one, and no
  edit path checks `render_`. `render_.joinable()` is checked only by the Export page itself (`:752, 777, 800`)
  and by `confirmExportInterruption` for open, new, quit and restore (`:953-976`; callers `:1357, 1603, 2423`).
- Freeze, Bounce and recording can start during an export. `startTrackRender` checks its own
  `trackRender_` but not `render_` (`project_document.cpp:1564-1569`). `root->startRecording` does not check it
  either (`ui_main.cpp:2241-2256`). An export can also start while a take records: `chooseExportFile` has no
  recording check, unlike `startTrackRender` (`project_document.cpp:1568`).
- A second export is refused while one runs (`ui_main.cpp:752, 800`; `queue.cpp:881`). This part is right.
- Cancel exists (`ui_main.cpp:776-780` sets the stop). A cancelled render leaves no partial file. It writes into
  a private `.adi-render-*` folder in the output folder (`queue.cpp:152-169, 572-573`), which is removed
  (`:381-391`), and publishes atomically only at the end (`:687`). This already meets ADR-0271 d12.
- **But a replaced file is lost on Cancel.** When the user picks an existing file, it goes to the trash
  *before* the render (`ui_main.cpp:847-852`) and is never put back if the export fails or is cancelled.
  d1 asks for the opposite.
- The end message names the file ("Exported X.", `:911-912, 936`), but there is no button to show it in its
  folder. I found no `revealToUser` in the Export path (it exists in `ui_browser.cpp:1697` and
  `ui_devices.cpp:342`). This is SC-470.
- State capture before Export is best effort. `capturePluginState()` with no device runs with
  `bestEffort = true` (`project_document.cpp:1272-1273`), so `Policy::UseStoredOnCaptureFailure` (`:1309`).
  A plug-in whose state cannot be read exports with its last stored state and only a warning
  (`ui_main.cpp:842, 857, 867-868`). Freeze and Bounce use the strict `requirePluginState()` (`:1275-1276, 1570`).
- The Export's loader is not the guarded one. Opening a song wraps the loader in `holdingOff(...)`
  (`ui_main.cpp:1392, 1752`), and so Freeze and Bounce get the guarded loader (`project_document.cpp:686`).
  Export passes a bare `loader_.fn()` (`ui_main.cpp:897`). So a plug-in held off after a crash *is* loaded
  for an export. My inference: that can crash ADI again in the middle of an export.

**Smallest change (my design, nothing built).**
1. In `chooseExportFile`, before `startRender`: refuse if `document_->recording() || document_->landingTake()`,
   with "Stop recording before exporting." (the same words as `project_document.cpp:1569`). If the transport
   plays, stop it with `AppCommands::Stop`. Only when it plays: on a stopped transport Stop returns to the
   start (`src/juce/ui_shell.cpp:6411-6416`), and the playhead must not move.
2. While `render_` runs, make the Export window modal (`enterModalState`), and refuse edits that do not come
   through the window. The agent bridge (`src/juce/app_control.cpp`) is one such path. A `busy` reason in
   the document's submit path is the smallest single gate (my inference: I did not trace every edit path).
3. `startTrackRender` and `startRecording` refuse while an export runs (one flag the document can read).
4. Replace the trash step: rename the old file aside to a hidden name in the same folder, restore it on
   Cancel or failure, and delete it only after a successful publish. (`Collision::Replace` in `queue.cpp:328-350`
   would do it without a rename, but it needs POSIX rename semantics, which the review seat reports missing
   on FAT, exFAT and SMB. I did not verify that.)
5. Use `holdingOff(loader_.fn(), ...)` for the export loader, as `ui_main.cpp:1392` does.
6. d2 (name before the export starts): see stops 5 and 6 below. Both checks run inside `renderWavPrepared` after
   the load (`queue.cpp:509-514`), which is before any audio is written, so "before it starts" holds for the file.

**Tests.** In `tests/test_ui_shell.cpp` (the page tests are there): a playing transport is stopped by
Export and its position kept; an edit command during a gated render is refused; Freeze and Record are refused
during a render; Cancel after choosing an existing file leaves that file in place with the same bytes; a
held-off plug-in is refused by name in an export.

### Stop 1. One pinned snapshot for a job, across all its tracks

**Today on main (read in the code).** Inside one job the snapshot holds. `renderWavPrepared` opens its own
read-only connection (`queue.cpp:471`), opens a transaction (`:491`), and pins it with the first `SELECT` (`:497`).
It loads the devices and reads the names inside it, then commits (`:536`). After that it reads nothing more
from the database. Media files are checked by BLAKE3 at the start (`:233-262`, called at `:552`) and again before
publication (`:263-281`, `:419`).

Two leaks remain, as the review seat said. Both confirmed:
- **Across tracks.** "All Individual Tracks" makes one job per track (`src/adi/ui/export_choices.hpp:180-197`).
  `Queue::run` renders them one after another (`queue.cpp:904-947`), and each job opens its own snapshot when
  it starts ("sampled when this job starts, never when it is queued", `:489-490`). An edit made during track 1
  reaches tracks 2 to N.
- **Before the worker starts.** The range is computed from the window's tempo map when Export is pressed
  (`ui_main.cpp:853, 857`; `export_choices.hpp:163-164`). The snapshot is taken later, on the worker. An edit in
  between, a tempo change for example, renders a different song over a range computed from the old one.

Freeze is already right: it takes a SQLite backup of the song inside a read transaction
(`freeze_capture.cpp:238-243`, the backup at `:64-71`) and copies the audio it needs into a private folder
(`:150-166`). The bounces render from a snapshot copy too (`material_commands.cpp:383-391`). All of them start
by checking that the head of the journal has not moved (`project_document.cpp:1641-1642`;
`material_commands.cpp:385`).

**On basics/export-chain (read in the code, not on main).** `render::PinnedProject::capture` takes one SQLite
backup of the song on the message thread when Export is pressed (branch `src/adi/render/queue.cpp`, new
lines after `:711`), and every job of the export renders that one copy (branch `src/juce/ui_main.cpp:858-885`).
Tests: `tests/test_export_while_playing.cpp` `editDuringExport` (`:197-242`) and `staleCopies` (`:248-267`).
I could not see whether its checks have run.

**Still missing after that branch (my inference).**
- The range is still computed from the window's tempo map, not from the copy. Take the copy first and
  compute the range from it, or check that the copy's journal head equals the head the window shows.
- ADR-0271 d10 asks that a job also hold the files it reads. Export verifies hashes instead (it fails if a file
  changed). Freeze copies them. A future "remove unused files" pass must count running jobs as references.
- The copy is a hidden file beside the song (`.adi-export-*.adi`). In a synced folder it will be uploaded
  each time (ADR-0271 d7 allows such folders). See Open questions.

**Smallest change.** Land the branch, then move the range computation into the job, from the pinned copy.
**Test.** The branch's `editDuringExport`, plus: change the tempo between pressing Export and the worker's
start (hold the worker with a gated loader), and assert that the file's length matches the old song.

### Stop 2. A result never enters the project by itself; applying it is one step of Undo

**Today (read in the code).** Export never writes the project. It opens the song read-only (`queue.cpp:471`).
Freeze and the bounces apply in one `ops_.commitPrepared` call each (`project_document.cpp:1699-1701, 1707-1709`),
which is one Undo step. That is my inference from the name `commitPrepared`; I did not open it. d6 says they
apply when ready, so this is right for them.

What breaks the rule is a seam, not a running feature: `finishStemJob` publishes the stems inside
`JobBook::complete` as soon as the inputs match (`stem_jobs.cpp:46-60`; `jobs.cpp:155-199`). It has no caller
today. When stem separation gets a button, it must end as a proposal (heard, then applied or dropped) and
publish only from the user's Apply.

**Smallest change.** None for Export, Freeze or Bounce. For proposals: a job's result is held outside the
project (a staged folder, like the freeze stage), listed with an Apply and a Drop, and Apply calls the
`publish` step of `JobBook::complete`.
**Test.** In `tests/test_jobs.cpp` (it already proves "a changed declared input fails with conflict before
publication", `:108-110`): a finished proposal job leaves the journal head unchanged until Apply, and Apply
adds exactly one Undo step.

### Stop 3. If what it read has changed, the result is marked stale or refused, never applied quietly

**Today (read in the code).**
- Freeze and the bounces: refused if anything in the song changed. `pollTrackRender` compares the connection,
  the document generation and the journal head with the values taken at start (`project_document.cpp:1688-1692`),
  and says "<label> stopped because the project changed." This is safe but coarse: any edit on another track
  drops the freeze. See choice C.
- Export: nothing is applied, so "stale" means "the file is not the song the user now hears". With d1 nobody
  can edit during an export, so this case goes away.
- The job book has the right tool: `StableUntilCompletion` jobs declare a read set at start (`jobs.cpp:128-140`)
  and are refused with `conflict` if it changed (`:166-185`). Renders use `CheckAtStartOnly`
  (`render_jobs.cpp:24`), so no check at the end.

**The review seat's claim that the stem read set is too narrow** (gemini log, review 1, row 9): refuted for
stems. A separation depends only on its source audio, and its read set holds that file's hash, range, rate and
channels (`stem_jobs.cpp:14-32`). The claim does hold for any future job that renders the *mix*. That job depends
on tempo, routing, sends, groups and automation, and a narrow key would miss them.

**Smallest change.** Any job that renders the mix declares the journal head as its read set (what Freeze does
today). A narrower set is an optimisation for later, with its own proof.
**Test.** Start a proposal render, commit an edit on another track's send that feeds it, finish: the state
is Failed with `conflict`, or the proposal is marked stale, and nothing is published.

### Stop 4. Playback comes first: the job runs at a lowered priority and gives way

**Today (read in the code).** Nothing lowers anything.
- `render_` is a plain `std::thread` (`ui_main.cpp:896`). The freeze worker is a plain `std::jthread`
  (`project_document.cpp:1664`). No priority call exists in `src/` except the library scanner's
  `adi::library::lowerWorkerPriority()` (`src/adi/library/platform.cpp:17-25`: Windows background mode, macOS
  background QoS, Linux nice 10).
- The render runs flat out. The block loop (`queue.cpp:638-672`) never waits.
- **Each block makes a round trip to the message thread.** `service()` (`queue.cpp:623-636`) is called for every
  block (`:639`) and runs `session.tick` through `onHost`. In the app, `onHost` posts to the message thread and waits
  (`ui_main.cpp:876-880`; `src/adi/render/host_dispatch.hpp:18-36`). A block is 512 frames by default
  (`src/adi/engine/session.hpp:98`), so that is about 94 trips per second of song at 48 kHz. My inference: at
  offline speed that is many hundreds of trips per second of wall time, all queued behind the window's own work.
- The review's other points I can confirm only as structure, not as harm: shared plug-in binaries
  (`src/juce/vst3_host.cpp`, `src/juce/clap_host.cpp`), the shared decode service when
  `progressiveDecoder == nullptr` (`session.hpp:106-108`), and plug-ins' own worker threads. None of them is measured.

**Smallest change.** Call `adi::library::lowerWorkerPriority()` first thing in the `render_` lambda and in the
freeze jthread. Tick the render Session through `onHost` at most every N milliseconds of wall time instead of
every block. Then measure as d5 says.

**The measurement (d5).** `adi_play` already counts the driver's xruns at the start and the stop
(`src/juce/play.cpp:741, 801-802`) and times callbacks (`:739-740`). My inference: it is the nearest base. Run a
heavy song through a real device for a fixed time, once alone and once while a job renders the same song.
Report late callbacks (a callback longer than its buffer period), driver xruns, and the window's longest stall.
If the second run is worse, d5's fallback applies: jobs only while stopped.

**Test.** The measurement above, kept as a script with its numbers in the log. A unit test that the worker's
priority call happened is weak, but cheap: return its result in the job's report.

### Stop 5. A plug-in that will not load a second time stops the job, by name

**Today on main (read in the code). Confirmed, and wider than reported.**
- When the loader returns nothing, `Session::resolveOne` puts in a bypassed placeholder and counts it
  (`src/adi/engine/session.cpp:611-619, 629`).
- `exportBlockingProblems()` leaves placeholders out (`session.cpp:1577-1579`, the `includeUnavailable` branch
  `:1593-1597`), and `renderWavPrepared` checks only `stats().skipped` and those problems (`queue.cpp:509-514`).
  So the export completes with that plug-in missing, and nothing names it.
- This was done on purpose for SC-395: a plug-in missing in the playing song too is silent in the file, as in
  playback (`docs/SANITY-CHECK.md:544`). The fault is that the code cannot tell "missing in both" from
  "plays now, refused a second copy".
- **New: the bounces go through the same `renderWav`** (`material_commands.cpp:391`). So Bounce to New Track
  and Bounce Track in Place render without that plug-in and say nothing. Bounce in Place runs with
  `replaceDevices = true` (`project_document.cpp:1626`). From the option's name, I infer that the plug-in is then
  removed from the track; I did not read that branch of `prepareBounceInPlace`. Undo would bring it back, but the
  user has no reason to look.
- Freeze is right: it refuses any placeholder, skipped row or problem (`freeze_capture.cpp:281-286`).
- Running out of memory while loading surfaces as a bare "std::bad_alloc" with no name (my inference from
  `queue.cpp:694-695`: an exception's `what()` becomes the error).

**On basics/export-chain (read in the code).** The window passes the list of devices the playing engine has
loaded (branch `ui_main.cpp:874-880`). The export refuses any of them that became a placeholder, naming it:
"<name> plays in the song but could not be loaded a second time for the export" (branch `queue.cpp:511-520`).
`resolveOne` turns `bad_alloc` into "<name>: there is not enough memory to load it for the export" (branch
`session.cpp:612-624`). Tests: `secondInstance` (`tests/test_export_while_playing.cpp:271-301`) and `secondSetMemory`
(`:444-468`).

**Still missing after that branch.** The bounces build their jobs in `bounce_commands.cpp`, not in the window,
so `playingDevices` stays empty there and the hole stays open for them.
**Smallest change.** Fill `job.playingDevices` from `session_` in `startTrackRender` (`project_document.cpp:1584-1588`)
before the job is copied into `newTrack.job` or `inPlace.job`.
**Test.** In `tests/test_ui_document.cpp`: a track with one device whose loader succeeds once and then returns
nothing. Bounce in Place fails with the device's name, and the track keeps its device.

### Stop 6. A track that needs real time is refused by name

**Today (read in the code). Confirmed: it exports silence, with no word.**
- Hardware MIDI out: `MidiHardwareNode::sendMidi` returns at once when `io.exporting` (`session.cpp:857`). The
  render block passes no MIDI sink (`:3253`).
- Live inputs and monitoring: `prepareInputMonitors` and `prepareMidiInput` return at once when exporting
  (`session.cpp:1000, 1222`). The render passes no input (`queue.cpp:645-651`).
- Neither `exportRefusals` (`export_choices.hpp:86-97`) nor the session's problems name any of this. I found no
  "hardware", "external" or "real time" check in `export_choices.hpp` or `queue.cpp`.
- There is no External Instrument device yet (the review seat read `src/adi/builtin_catalog.cpp:15-40`; I did not).

**Smallest change.** A function in the session that lists, from the model it loaded, every track that (a) sends
to an enabled MIDI hardware output route, (b) monitors an input (`monitorMode == 1`, or armed with Auto), or
(c) receives from a hardware input route. Each is named "<track>: plays through <port>; it can only be heard in
real time". The function is called next to `exportBlockingProblems()` at `queue.cpp:509`, and the window shows
the same list before it starts (d2). Whether a track that only monitors should block, or be warned and left
silent, is part of choice A.
**Test.** In `tests/test_render_queue.cpp`: (1) a MIDI track with a clip and an enabled hardware output route;
(2) an audio track with Monitor In. Both renders fail and name the track.

### Stop 7. One heavy job at a time, seen and cancellable; loading never holds the window

**Today (read in the code).**
- One at a time *within each kind*: one export (`ui_main.cpp:800`, `queue.cpp:881`) and one track render
  (`project_document.cpp:1564`). But the two kinds can run together. The branch even proves this harmless
  (`freezeDuringExport`, `tests/test_export_while_playing.cpp:386-438`). d1 forbids it for the user's Export.
  For background jobs, d4 asks for one heavy job across all kinds.
- Seen and cancellable: Export yes (progress `ui_main.cpp:881-895`, Cancel `:776-780`). **Freeze and Bounce no.**
  There is no progress: `startTrackRender` sets no `control.progress` (`project_document.cpp:1643-1650`). The only
  status is a "Freezing track..." line (`ui_shell.cpp:3884-3885`). And no Cancel: `stopTrackRender` is called
  only by the destructor and by Save As (`project_document.cpp:559, 784`).
- **Loading holds the window.** The whole `session.load` runs in one `onHost` call (`queue.cpp:505-508`; freeze
  `freeze_capture.cpp:277-280`), so every plug-in and every sample is loaded in one turn of the message thread.
  The staged API exists and is public: `beginLoad`, `loadNextDevice`, `finishLoad` (`session.hpp:214-217`). The
  document's open already uses it (`project_document.cpp:687`). Destroying the render Session (`queue.cpp:477-479`)
  also runs in one turn.
- A batch of N tracks loads and destroys the whole song N times (`queue.cpp:946` per job). With the pinned copy
  each job still loads its own Session (my reading of the branch).

**Smallest change.** (1) In `renderWavPrepared` and `captureFreezeAudio`: `beginLoad` in one `onHost`, then one
`onHost` per `loadNextDevice` with a cancellation check between, then `finishLoad`. (2) One app-wide "heavy job"
slot that Export, Freeze, Bounce and any proposal job take and give back. (3) Pass `control.progress` from
`startTrackRender` and give Freeze and Bounce a Cancel that calls `stopTrackRender`. Where it is shown is for a
picture (ADR-0270, "What is not settled").
**Test.** A `DeviceLoader` of ten devices, each taking 50 ms. Assert that no single `onHost` turn is longer than
about 60 ms, and that a stop after device 2 ends the load before device 10. A second test: start Freeze while an
export holds the slot, and assert it is refused by name.

### Other ways a background render can still harm the song, the file, the plug-ins or the user's work

Each is read in the code unless marked.

| # | What | Where | Harm | Smallest stop |
|---|---|---|---|---|
| H1 | Synced or network folders use a rollback journal, so a reader blocks writers | `src/adi/store.cpp:122-126, 426-431` | The export holds its read transaction across the whole plug-in load (`queue.cpp:491-536`), and Freeze holds it while it copies every audio file of the track (`freeze_capture.cpp:239-242` around `:150-166`). With `busy_timeout = 5000` (`store.cpp:426`), my inference is that the user's edits stall up to 5 s and then fail. ADR-0271 d7 lets songs live there. | Take the snapshot copy first and end the read at once; copy the media after `read.commit()`. The branch's pinned copy does this for Export. |
| H2 | The pinned copy is taken on the message thread by one `executeStep()` of the whole file | basics/export-chain, `PinnedProject::capture` | My inference: a song with a long journal and large plug-in states stalls the window while it copies. | Copy in steps, as `backUpDatabase` does (`project_files.cpp:839-860`), or on the worker from a pinned read (`prepareFileSave`'s way, `:619-629`). |
| H3 | No free-space check before a render writes | `queue.cpp:110-151` (no bound on length), `:572-580` (a normalised export first writes 64-bit floats, `capture.f64`); `freeze_capture.cpp:150-166` (private copies of every source) | A long or normalised render can fill the disk that a take is being written to. ADR-0271 d13 checks space only for recording. | Estimate the bytes (frames x channels x 8, plus copies) and refuse below a margin. Check again between blocks. |
| H4 | Stage folders left behind after a crash | `.adi-render-*` (`queue.cpp:159`), `.adi-freeze-*` (`freeze_capture.cpp:46`) | Hidden folders full of audio. The branch sweeps only `.adi-export-*`. | Sweep all three at open, under the same lease rule as the branch's `sweepPinnedCopies`. |
| H5 | The export's plug-ins are offline, so built-in Mix devices switch to their export quality | `queue.cpp:501-504`; the review seat cites `mix_function_host.cpp:522, 527` and `mix/clip/Core.cpp:13-16` (I did not read them) | For a proposal heard against the playing song, my inference is that the two can differ. For a user Export this is the intended quality. | A proposal job renders with the playing engine's quality unless it is a delivery. |
| H6 | Export and Freeze ignore the Delay Compensation choice | `session.hpp:104-105` default `true`; `export_choices.hpp:151-178` never sets it; `startTrackRender` never sets it (`project_document.cpp:1584-1588`) | With Delay Compensation off, the file differs from what plays. Whether Live honours that switch when it renders, I could not check here: Open question. | Copy the app's value into `job.session.delayCompensation` if Live does. |
| H7 | A Save As while an export runs | Save As is not among the `confirmExportInterruption` callers (`ui_main.cpp:1357, 1603, 2423`) | For an untitled song whose temporary file goes away at the first save, my inference is that later batch jobs open a missing file. I did not trace the first-save path. With d1 this cannot happen for Export; it can for a background job. | The heavy-job slot (stop 7) refuses or cancels on Save As, with the same prompt. |
| H8 | The render opens a read-write connection for Freeze and Bounce | `project_document.cpp:1638` (`Store::open(path, problem, false)`, refused if read-only) | My inference: a second writer on the song from a worker. I did not check whether opening writes anything. | Open read-only, as Export does (`queue.cpp:471`), unless a reason is found. |
| H9 | Two copies of every sampler in memory | `session.cpp:611-623`; ADR-0270 d7 | Known and accepted by d7. The branch measures it (`secondSetMemory`). My inference: paging can reach the audio thread before `bad_alloc` is thrown. | The measurement of stop 4 with a large sampler song. |

**Review seat claims I refuted or limited.**
- "`HostDispatch::invoke` deadlocks on shutdown" (review 1, row 12): not with today's callers. Both stops drain
  the mailbox before they join: `stopRender` calls `renderHost_->wait(renderDone_)` (`ui_main.cpp:945`), and
  `stopTrackRender` calls `host->wait(completion)` (`project_document.cpp:1724`). It is a trap only for a future caller.
- "`TrackedRenderQueue` hides names behind 'render failed'" and "128 pending jobs block everyone": both true
  (`render_jobs.cpp:56-57`; `jobs.cpp:109-118` evicts only finished entries). But neither runs in the app today.
  They matter when proposals are built.
- "A held-off plug-in is loaded unguarded": true for Export (`ui_main.cpp:897`), false for Freeze and Bounce
  (`project_document.cpp:686`).

---

## Part 2. Two checks of fact

### (a) The timed backup of an open project

**Does it copy the database file while it is open, so that changes in the write-ahead file can be missing? No.**
Read in the code. Neither path copies the file as bytes. Both read through SQLite's online backup API on a
connection of their own, and that API reads the committed state, write-ahead part included.

- A song in a local folder (the usual case). `pollProjectBackups` (`src/juce/ui_main.cpp:1112-1179`) calls
  `backup::prepare` on the message thread (`:1151-1153`; `src/adi/project_files.cpp:1035-1065`). That calls
  `Store::prepareFileSave` (`:561-640`), which opens a private read-only connection (`:621-622`), runs
  `BEGIN DEFERRED` (`:623`), and reads the schema to pin one snapshot (`:627-628`). It then checks that the song
  did not change while it pinned (`:630-632`). The worker copies that pinned snapshot with `SQLite::Backup`
  (`StoreFileSave::write`, `:651-667`) and releases it (`:669`).
- A song in a synced or network folder, or one closed before the job ran. `Store::writeProjectBackup`
  (`:892-925`) opens the song read-only (`:896`) and copies with `backUpDatabase` (`:839-860`). There is no long
  read here: each step takes a short lock, SQLite restarts the copy if someone writes between steps, and it gives
  up after 30 s without progress (`:844-857`). Such songs have no write-ahead file at all, because they run with a
  rollback journal (`store.cpp:122-126, 427-428`). So this question does not arise for them.
- Backups are not taken while a take records or lands, or while a song opens or saves (`ui_main.cpp:1137-1139`).

**Is the copy checked? Yes, partly.** `stampBackupImage` (`project_files.cpp:787-800`) writes the backup's marks
and then runs `verifyBackupImage` (`:781-785`): `PRAGMA quick_check(1)`, which must answer exactly "ok". For the
local path the call is at `:1173`; for the other path it is inside the copy step at `:915`.
What it does not do:
- `quick_check` is not `integrity_check`. It does not compare indexes with their tables, and it does not check
  foreign keys (that is SQLite's documented difference; I did not test it here).
- On the synced path the check runs before `rebaseHistory` (`:1169`). On both paths it runs before the checkpoint
  and the change of journal mode (`:1198-1199`) and before the file is published (`:1221`). The file as published
  is not opened again.

The review seat's fact check (gemini log, 28 November, at `629a4834`) says the same. I confirmed it line by line
on `411b3a5ca`.

### (b) Recording when the disk is too slow

**Is the gap written into the take and shown? No. Are samples dropped with no trace? Also no, for this case.**
The take *stops* where the ring overflowed, keeps what came before, and says so. Read in the code:

- The ring holds max(2 s, 8 blocks) (`src/adi/ui/project_document.cpp:3593`). When a callback would not fit, the
  recorder fails with `Overflow` (`src/adi/engine/audio_recording.cpp:418-419`). Every later callback returns at
  once (`:366`), so nothing after that point is ever captured.
- The writer drains what is already in the ring and closes the files (`run`, `:315-357`). A take that failed this way
  keeps its prefix if the writing itself succeeded (`hasAttachableAudio`, `:101-112`; `finalized`, `:354`).
- The user is told in the Status Bar: "Kept the audio recorded before the interruption: the input came faster than
  it could be written, and the take was stopped." (`project_document.cpp:3761, 3793`).

So ADR-0271 d13 ("a gap caused by a slow disk is written into the take and shown") **is not built**. Today the
recording ends instead.

**Two other ways a take loses audio with no trace** (from the recording review and the review seat; both confirmed
on main):
- A driver that skips a cycle. ADI's stream clock counts only the frames it was handed: `streamTime_ += frames`
  (`src/juce/device_core.cpp:144`). The bridge ignores the driver's time stamp: the callback context is unnamed
  and unused (`src/juce/device_bridge.hpp:107-113`). I found no read of `getXRunCount` in the app, only in the
  `adi_play` tool (`src/juce/play.cpp:741, 801`). So the take goes on with a piece missing and "Recorded one take."
  This matches the director's cut take (SC-447). The recording review could not reproduce it headless.
- An oversized driver block. `DeviceCore::process` refuses it and returns *before* the clock moves
  (`device_core.cpp:126-130`), so the recorder sees no gap. Two fixes exist on branches that are not on main:
  `379ed46fc` on basics/review-recording-chain, and `9c9947fbf` on basics/test-chain-2. They collide; the recording
  review recommends keeping `9c9947fbf` (origin/basics/review-recording-log, `collab/basics/review-recording.md`,
  "For win, when merging the chains").

**Smallest change toward d13 (my design).** On overflow, do not fail. Count the frames that did not fit, advance the
ring's write position by that count as silence the writer will write, record the gap (stream sample, length) in the
take's record, and go on. When the take lands, say "The disk was too slow: N gaps, the longest X ms, at <bar>". The
same record serves a driver that skipped a cycle, once the bridge reads the driver's time.
**Test.** `tests/test_audio_recording.cpp` has a bounded-overflow case (the review seat cites `boundedOverflow`,
`:663-683`; I did not open it). Extend it: blocks A, B, C, D with the writer held during C. The take holds A, B,
silence of C's length, then D, and its record holds one gap at C's position.

---

## For the director

Only the real choices. Each has a letter so you can answer in one line.

**A. A track that can only be heard in real time (a hardware synth, a live input) in an Export.**
- A1: refuse the export and name the track (what ADR-0270 d2 and stop 6 say).
- A2: render the song in real time, as I believe Live does when such devices are in the song. I could not check
  this here, so treat it as unverified.
- My recommendation: **A1 now**, and A2 as a plan row. Cost of A1: a song with a hardware synth cannot be exported
  until its part is recorded to audio. Cost of A2: a new real-time export path, about as large as the export itself.

**B. A plug-in that refuses a second copy, in the user's Export.**
- B1: refuse and name it (ADR-0270 d2; the export branch does this).
- B2: since Export now stops the song anyway, render on the playing engine's own plug-ins (the remedy SC-479 weighed).
- My recommendation: **B1 now.** Cost: a song with a single-copy plug-in (some licensed ones) cannot be exported at
  all until B2 exists. B2 means switching live plug-ins to offline and back, which is real work and its own risk.

**C. Freeze or Bounce while the song plays and you keep working: what counts as "the track changed".**
- C1: any edit anywhere drops the result and tells you (what the code does today).
- C2: only edits that reach that track's sound drop it.
- My recommendation: **C1.** Cost: if you tweak another track while a freeze runs, the freeze is dropped and you start
  it again. C2 needs a proof that every path into a track is counted (sends, sidechains, groups, tempo, automation).
  The review seat showed how easily one is missed.

**D. Telling you when the audio device dropped input during a take** (the recording review's open question).
- D1: yes. ADI compares the driver's own time between callbacks and, when a cycle was skipped, says so when the take
  lands, and marks the place (the same record as ADR-0271 d13).
- D2: not now.
- My recommendation: **D1.** Cost: one Status Bar sentence and a mark on the take. My inference: on some Windows
  drivers JUCE cannot tell, and then ADI can say nothing.

The rest follows from decisions you have already made, and engineers can do it without you: land the export branch;
stop the song, block edits and put a replaced file back on Cancel; the bounce hole; lower the priority; load the
plug-ins in steps; one heavy-job slot; progress and Cancel for Freeze.

## Open questions

1. Does Live 12 render in real time when a song has an External Instrument or External Audio Effect? (Choice A.)
2. Does Live 12's Export honour the Delay Compensation switch? (H6.)
3. Is the pinned export copy in the song's own folder right for synced folders, or should it go to a local
   temporary folder? Media are found relative to the song's folder, which is why the branch puts it there.
4. Have basics/export-chain's tests run anywhere? I could not see it with GitHub closed.
5. Does `Store::open(path, ..., false)` on the freeze worker (`project_document.cpp:1638`) write anything when it opens? (H8.)
6. Does `ops_.commitPrepared` make exactly one Undo step for a freeze and a bounce? I inferred it from the name.
7. How much does the per-block message-thread round trip (`queue.cpp:623-639`) cost the window? Only the d5
   measurement can say.
