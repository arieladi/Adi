# Export and background render safety

28 November 2026. The implementation is on `basics/export-safety-chain` and follows ADR-0270 decisions 1–7. The baseline includes the export session’s pinned-project and named second-instance work through `e7623bee3`. The earlier export fixtures supply that evidence. The focused tests below were written against the 28 November review claims. [Export session log](https://github.com/arieladi/Adi/blob/basics/export-log/adi_daw/collab/basics/export.md) · [ADR-0270](https://github.com/arieladi/Adi/blob/2454a3e70/adi_daw/docs/DECISIONS.md#L21325) · [Review and proposed reproducers](https://github.com/arieladi/Adi/blob/dd80908a2/adi_daw/collab/gemini.md#L84-L103)

## Job A · Audio Export

- Export requests Stop and waits for the driver to acknowledge it. The document and operation journal hold the export boundary until delivery or cancellation cleanup. The Export page owns input and shows progress and Cancel. The Status Bar names a delivered file and offers Show File.
- The confirmed destination is backed up and sent to the Trash before rendering. Cancellation discards the staged batch and restores the replaced file. If another program changes the destination in the meantime, the verified backup is retained and named.
- Capture of live plug-in state is best-effort. Configured but unavailable devices are warned by name before audio is written. A failed second load refuses the render by name. A hardware MIDI destination or external audio route in the selected mix is refused by track name before reporting progress.
- The baseline UI probe failed 2 of 53 checks. It let commands and Export settings bypass the lock. The baseline destination probe lost the replaced file at its original path after cancellation. A real callback fixture also emitted one hardware MIDI event and 128 live-monitor samples, while the two corresponding offline renders both succeeded silently.

## Job B · Background rendering

- A tracked batch uses one private database image per project. Stale output is caught before publication. The stem-result gateway offers a proposal and checks the source again at explicit acceptance. Acceptance is one Undo step. A failed or cancelled worker cannot apply a proposal.
- Freeze and both Bounce commands pin their start revision, apply automatically in one Undo step, and report rejection if the project changed. A read-only worker avoids a checkpoint that the owner would otherwise mistake for an outside edit. Actual external database edits still trip the staleness check.
- Named refusals cover devices that fail to load and tracks that require hardware MIDI, external audio, or live input monitoring. One process slot covers Export, Freeze, Bounces, tracked rendering and stem work. The Status Bar shows the slot’s progress and can cancel it. Cancellation retains the slot through cleanup.
- Further limits cover a held fader or automation edit, a recording or take landing, and projected output disk use. The disk admission checks budget two hours including preroll, 4 GiB of concurrent staging, 16 GiB of estimated writes, and 512 MiB left on the output volume. The dedicated fixture went from seven failed checks to nine passed checks. The staged loader’s Debug test went from 20 plug-ins in one 174.02 ms owner turn to 20 turns with an 8.16 ms maximum. Cancelling after load four now leaves the other 16 untouched. The baseline cancel loaded all 20.

### Playback deadline measurement

Linux Release, four pinned logical CPUs, a paced headless driver, a 12-track project, 256 frames at 48 kHz, 220,000 synthetic DSP iterations per node, and 240 callbacks per run. Each cell shows the late count in its own playback-only control and then with a real overlapping render. The priority candidate ran at lowered OS priority and yielded between audio blocks. It executed over 2,000 offline device blocks per overlap, with zero clip-underrun frames.

| Render | Before priority changes | Lowered-priority candidate |
|---|---:|---:|
| Proposal render | 13 → 92 | 6 → 10 |
| Freeze | 65 → 166 | 1 → 33 |
| Bounce Track in Place | 8 → 99 | 3 → 8 |
| Bounce to New Track | 32 → 9 | 5 → 11 |

Scheduling varied between runs. The candidate also falsely rejected the three unchanged track results after measurement. That was traced separately to its writable worker connection checkpointing the live database. The measurements count the callbacks while the jobs ran, before that check.

The candidate increased late callbacks for all four jobs in the isolated comparison. The chain therefore requires acknowledged Stop before starting these jobs and blocks playback and recording until cleanup completes. Freeze publishes while stopped, so the live track does not change sound under an audible callback.

### Scope on this stack

One individual in-process plug-in SDK call can still delay its owner turn. Staged loading puts a cancellation point between devices. Cancellation within one SDK call, active shared Warp work, and third-party sampler memory headroom remain unverified. The stack has a stem result gateway and a tracked render utility. Its built-in separation inference process and the Browser’s audition and review panel belong to existing follow-up work. The deadline proof uses Linux headless callbacks with synthetic devices. Windows and physical audio-device testing are pending.

## Verification

| Work | Tested chain head | Evidence | State |
|---|---|---|---|
| Job A | `e1e3aea56` | Export UI 63/63, destination 31/31 and the real document’s Stop, edit, Save As, recording and render gates | Linux passed |
| Job B | `e1e3aea56` | Pinned and stale results, named refusal, staged loading, proposal acceptance and Undo, automatic track results and Undo, and 100 admission races | Linux passed with stopped transport |

The GCC Debug build included the app, JUCE and Pd with warnings treated as errors. With `DISPLAY` unset, `ctest -LE performance` passed 307/307 in 286.93 seconds. A separate `ctest -R '^adi_ui_'` passed 18/18 in 50.65 seconds.

The final paced-driver fixture attempted all four jobs during audible playback and observed zero offline device blocks. It then verified that each completed after an acknowledged Stop. The 240-callback Debug controls and refused attempts were 15/32 for proposal, 7/5 for Freeze, 38/3 for Bounce in Place, and 0/0 for Bounce to New Track. Those pairs show scheduling variation across runs without an overlapping render. The Release overlap measurements above establish the reason for the limit.

The last delivery test requested cancellation during the final destination sync. The old implementation failed three checks. The final fixture passed all 31, restoring the old bytes and timestamp and clearing staging. The document test also reproduced a fresh-state capture failure after device release and verified that Export can continue from stored state.

## 29 November 2026 · Main integration

Merged `origin/main` at `2c25924b5` into the chain. The merge preserves Session launch and remote-device handling, staged offline loading, the Audio Engine switch outside Export, and the landed Show File checks. The merged shortcut fixture uses a single declaration and exercises both normal and export-locked dispatch.

| Work | Chain head | Evidence | State |
|---|---|---|---|
| Job A · Audio Export | `ee65ef2bc` | Full Linux Debug build and headless suite, including the Export and document lock checks | PR requested |
| Job B · Background render safety | `ee65ef2bc` | Full headless suite and the paced-driver stopped-transport checks for proposals, Freeze and both Bounces | PR requested |

The Linux Debug build used warnings as errors with JUCE and Pd. With `DISPLAY` unset, `ctest -LE performance` passed 382/382 in 530.19 seconds. The separate window run passed 18/18 in 61.75 seconds. The paced-driver fixture observed no offline device blocks during playback and all four jobs completed after Stop. Windows validation is with Win.

The production stem inference and Browser audition work, and in-process isolation within an individual SDK call, remain outside the verified path.

The active Debug build at `/workspace/g` is about 20 GiB. It remains available for headless verification and contains test evidence. Relocating future build output to a separate data drive would free the largest portion of the system drive.

The one-time cleanup removed 621 reproducible build files and increased available space by 689,086,464 bytes (657 MiB). Repositories, worktrees, recordings, measurement files, build logs, and scratch sources were kept.

## SC-377 · Export and a pending audio drop

The headless app probe holds the owner callback after reading a WAV, then confirms a real Export destination. The test-only revision `f27394734` reproduced the failure. Export took the edit lock and the original drop failed to land. With `8a6b8b589`, Export reports that the import must finish, the first drop adds one clip, and retrying Export succeeds. The focused run passed the new probe and the existing Collect and Export quit test with `DISPLAY` unset.

| Work | Chain head | Evidence | State |
|---|---|---|---|
| SC-377 · Complete an admitted drop before accepting Export | `93b320aca` | Linux Debug with `DISPLAY` unset. Full `ctest -LE performance` passed 383/383 in 501.24 seconds. | PR requested |

The full run used `8a6b8b589`. The final merge from `origin/main` at `4cd64a9be` brought in documentation and export design proposals. Production and test inputs are identical between the tested revision and the pushed head.

The full run covers Freeze disarming the track in the same Undo step and Undo restoring Arm. ADR-0271 d10's separate requirement to retain input files for the lifetime of a running job remains open. The verified snapshot and input-hash checks cover project revision and file identity.

## 29 November 2026 · Review of #849

The remote `gemini/log` ended at the 28 November entry when fetched. These checks use the claims supplied for the 29 November review and the merged #849 code at `be815bcd4`.

### Item 1 · Edit and file operations during Export

- The peerless hosted-editor fixture reproduced five failures in ten checks. Export now hides and disables existing plug-in editors, refuses new show and focus requests, and restores the same editor instances with their visibility preferences after the modal state exits.
- The app probe reproduced three blocked-workflow failures in eight checks. Audio Export took the edit lock while a Save dialog, a timed backup, or Collect and Export was active. The two opposite-direction checks passed on the baseline. Audio Export already refused a new Collect and Export and kept a due timed backup queued.
- Direct project-file tests reproduced nine failures in eighteen checks. The save gate now follows native file identity within the process. Save a Copy, staged saves, and both backup paths share it across connections and aliases. Export refuses a file operation already running, and a prepared copy can retry after Export releases the gate.
- The preset fixture reproduced two failures. Save Preset entered the plug-in SDK and wrote into the User Library while Export was locked. Save Preset and Save Default share the early refusal before state capture or file writes. The positive control saved a preset after Export.

Item 1 is **PR requested** at `2b99a171c`. The Linux Debug build compiled with warnings as errors. Focused runs passed 10/10 hosted-editor checks, 8/8 app-admission checks, the document gate and preset fixture, and 19/19 project-file checks. The complete `ctest -LE performance` run was 383/384 with `DISPLAY` unset. The Link playback fixture hit three timing checks under parallel load and passed its isolated rerun on the same build.

### Item 2 · Named refusals before the render writes audio

- The renderer reproduced three failures in ten checks. Foreground Export now names a track with live Monitor In, armed Auto, or an enabled authored hardware audio output. The controls covered internal resampling, unarmed Auto, a disabled hardware route, and exact PCM for an unrelated stem.
- The app probe reproduced seven failures in twenty checks. All and Selected preserve the tracks requested for admission. PCM jobs use only the audio stems. A hardware-only selection shows the track's name on the Export page. The final destination confirmation checks the same membership against current routing, including a route added while choosing the destination.
- Direct foreground Freeze reproduced one failure in thirty-three checks. It now checks admission against the pinned project before creating render stages or loading devices. The independent Plain track still passes its exact PCM check.
- The saved-state allocation fixture reproduced two failures in sixty checks. Export and Freeze now name the plug-in when allocating memory for restoreState or its saved blob fails. The fixture checks that the device never processes PCM and no output is published.

Item 2 is **PR requested** at `e446bcd2a`. The five focused headless suites passed. The routing probe passed 10/10, batch admission 20/20, direct Freeze 33/33, and saved-state restore 60/60. The complete Linux Debug build compiled with warnings as errors. With `DISPLAY` unset, `ctest -LE performance` passed 385/385 in 435.36 seconds, including the window suites.

### Item 3 · Cancel, rollback, and the settled result

The test-only baseline at `e446bcd2a` ran as an unprivileged Linux user with `DISPLAY` unset. The destination suite reproduced five failures in 44 checks. An exception after final rename and an exception while preparing the completion both left the replacement behind. A reader stranded the first output of a failed batch. The next export left an ordinary abandoned stage and abandoned render data in a recovery stage. The app probe reproduced two failures in ten checks. A cancelled owner action still moved the former file, and stopping after an actual delivery reported cancellation.

- Delivery now binds ownership to a native file handle before any output becomes visible. All output paths stay reversible while the app prepares the completion. A late failure or cancellation clears the batch, restores the former export when its destination is still available, and preserves a foreign replacement.
- The owner rechecks Cancel immediately before calling Trash. The normal timer and the forced stop path consume the same worker completion. Once delivery settles, the status keeps the delivered filename and the Show File action.
- A later export claims abandoned marked stages before sweeping disposable render files. The subprocess fixture preserves an active stage, a foreign same-prefix folder, and former output bytes. Markerless stages from older builds stay untouched because an older process could still own them.

The focused Linux Debug run at `e727360df` passed all nine suites, including 53/53 destination checks and 10/10 app admission, cancellation, and status checks. The Windows-only native reader case awaits Win validation.

Item 3 is **PR requested** at `e727360df`. The complete Linux Debug build compiled with warnings as errors. With `DISPLAY` unset, `ctest -LE performance` passed 384/385 in 615.75 seconds, including all 21 window suites. The Link playback fixture's Complex Warp preparation missed the deadline in the parallel run at 1,563.72 ms and on its first isolated run at 1,005.12 ms. The isolated prior-revision control at `e446bcd2a` passed 157/157 checks at 609.01 ms. Restoring the final revision reproduced the original Link binary byte for byte. Its isolated rerun passed 157/157 checks at 835.52 ms.

### Item 4 · Playback while Freeze renders

Measured on 28 November. Overlap failed the deadline check. The matched Linux Release runs used four pinned logical CPUs, 12 tracks, 48 kHz audio in 256-frame blocks, 220,000 synthetic DSP iterations per node, and 240 callbacks per run. A callback counted late when it completed after the next absolute block deadline. The gate required overlap to match or beat its playback-only late count.

| Freeze build | Late callbacks with playback alone | Late callbacks with Freeze running |
|---|---:|---:|
| Stock, `e7623bee32` | 65/240 | 166/240 |
| Lowered-priority and yielding candidate, `bf6bfae14` | 1/240 | 33/240 |

The stock and candidate runs processed 1,906 and 2,061 offline device blocks during playback, with zero clip-underrun frames. Scheduling varied between the playback-only controls. Each within-build comparison exceeded its own control. The candidate's later Freeze publication hit a false-stale error after the measured interval. The read-only worker fix addressed that database checkpoint separately.

The historical [overlap fixture](https://github.com/arieladi/Adi/blob/bf6bfae145e4d3c5bda72ffc599a5ce42eb1fd42/adi_daw/tests/test_background_render_budget.cpp) precedes the [stopped-transport policy](https://github.com/arieladi/Adi/commit/40593a09d5e3299f1afd1e06136b03828377af9b). The current fixture exercises refusal during playback and completion after Stop. [Original measurement report](https://github.com/arieladi/Adi/blob/023615f8f065be067fe93ff013c1374cc5fa38a9/adi_daw/collab/basics/export-safety.md#L19-L32)

The stopped-transport fixture passed on `e727360df`, including its 100 admission races. That is the chain head for this review.
