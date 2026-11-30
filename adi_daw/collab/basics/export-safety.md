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

## 30 November 2026 · Open claims after #853

The tests started on `787c4ebe3` (main, after #853 and #857). The published review is the 29 November entry at `a5fec5331`. [Review sections 1–5](https://github.com/arieladi/Adi/blob/a5fec5331/adi_daw/collab/gemini.md#L7-L74)

| Claim | Result on the Linux Debug baseline with DISPLAY unset |
|---|---|
| 1.3 · Open MIDI Export chooser | The real chooser path uses the shared admission gate. The peerless probe passed on main. |
| 1.3 · Save As | The probe counted a folder creation attempt before the save was refused. The temporary folder was already removed on failure, so checking only the final layout missed this. |
| 1.4–1.6 · Direct entry points and global playback | 14 failures in 24 checks. Seven direct rendering, Freeze and Bounce calls entered during Export. A second document could keep playing or recording, start Play or Continue, or start a take. Direct native Play also bypassed the gate. The owned render and standalone clock controls passed. |
| 1.5 · Browser audition | The existing audition stopped as Export opened. A direct audition could still start while Export held the edit lock. |
| 2.2 · Windows reader | Main already includes the Windows check with a real reader sharing delete access. For exact `787c4ebe3`, the MSVC x64 Debug job's complete CTest step and the independent Windows GUI shell job passed. [MSVC core job](https://github.com/arieladi/Adi/actions/runs/46399176291/job/141820925718) · [MSVC window job](https://github.com/arieladi/Adi/actions/runs/46399176152/job/141780921292) |
| 2.3(a) · File identity and attributes | 2 failures in 60 destination checks. Copying back lost the original hard link and extended attribute. The symlink control passed. Main already refused a symlink without touching its target. |
| 2.3(b) · Exclusive rename | 1 failure in 3 checks. An unprivileged Linux seccomp launcher refused only the native exclusive rename call. The negative control proved the old primitive refused, and rollback then failed to restore the former bytes. |
| 2.5 · Batch and final publication | 3 failures in 5 direct-queue checks. The earlier member stayed public, the report still showed it delivered, and a direct WAV was committed after Cancel during its final sync. The tracked cancellation probe independently left the first output behind. |
| 3.3 · Hardware MIDI outside PCM routing | 4 failures in 44 renderer checks and one app admission failure. The affected Main and live return omitted the MIDI track name. Independent stems and disabled-route controls passed. |
| 3.5(a) and (b) · Plug-in availability and loader allocation | 3 failures in 69 checks. Both direct WAV and NI Stems wrote without an audible plug-in or a warning observer. Freeze lost the plug-in's name when the loader threw. The native AAC encoder ran. |
| Stop 1 · Project revision | The second of two direct background tracks read the later journal revision after a live edit in the first track's final PCM callback. |
| Stops 1–3 · Stem proposal model | All 67 checks passed on main, including stale-source refusal before offer, Drop blocking later Apply, and explicit Apply in one Undo step. |
| Stop 3 · Tracked render freshness | A raw external SQLite change kept the journal head and still let the complete tracked preview publish. |
| Stop 7 · Heavy job slot | Collect and Export left the slot free, and a timed backup started while another job held it. |
| Stop 7 · Owner turns | Successful and cancelled loads still loaded one plug-in per host turn. Teardown destroyed all 20 or all 4 plug-ins in a single turn. |

The review was wrong on this baseline about the already-open MIDI chooser and symlink replacement. Both passing controls stay. The Windows reader claim was already covered by the native fixture that passed on main.

### Changes on the candidate

- Save As checks the export admission before any directory operation. The shared slot also covers Collect and Export and timed backups. The normal Status Bar Cancel reaches those workers.
- Audio Export reserves stopped playback for all open projects. It can stop its own running transport and waits for that driver's acknowledgement. Another playing or recording project refuses admission, and Play, Continue, recording and Browser audition cannot start during Export. The exact owner lease lets Export's own pinned worker render while direct WAV, NI Stems, Queue, Freeze and Bounce calls are refused.
- Rollback pins the existing output by a same-volume hard link before Trash and can restore its original identity without exclusive rename. A volume that cannot preserve a recovery link refuses the replacement before Trash. Existing symlinks and paths claimed by other writers are preserved.
- A cancelled queue keeps final deliveries private up to the first successful native delivery. Staging discards the intermediate float capture and conversion WAV before the next member. Run-wide Cancel reaches direct calls through the public job lease, including callers supplying a separate token. The tests also cover allowing a settled late delivery to finish, member-specific cancellation, and cancellation after Freeze has prepared but before it applies.
- Main and selected live hardware returns name active hardware MIDI even outside the PCM edge graph. Independent offline stems still render. A participating missing plug-in is named before WAV or NI Stems starts writing PCM, and Freeze names the plug-in if its loader runs out of memory.
- Direct background batches reuse one pinned project revision across their tracks. Tracked previews compare the capture connection's SQLite data version and check it again after staging sync immediately before a native rename. WAV and Freeze release one SDK instance per owner turn on completion or Cancel.

### Admission race found during verification

A test drove the primary project's Stop between reading its reservation and reading the process-wide driver count, while a second project stayed playing. At `cd27b97ed` Export admitted the request and waited on the remaining foreign driver. It never became ready to write. `cab5e7d5f` takes the count atomically when it blocks new starts and then checks its own driver's flag. The forced interleave now refuses and clears the temporary block, and the checked-in regression passes 1,000 primary Stop races and 100 simultaneous Play races.

### Earlier proof on `cd27b97ede2f71faeb2b8d8bec56c429fc196c29`

The Linux GCC 14.2 Debug build completed with `ADI_WERROR=ON`. With `DISPLAY` unset, the focused run passed 21/21, and the exclusive-rename fault injection passed 3/3. The first complete `ctest -LE performance` run finished in 660.35 seconds with 386/387 passing, including all 21 window suites. Complex Warp in the Link playback fixture missed its deadline under three-way test load. The same binary passed its immediate isolated rerun in 10.27 seconds. A second complete run with `--parallel 2 --repeat until-pass:2` passed 387/387 in 868.27 seconds. Every suite passed on its first attempt.

The GitHub-hosted Windows x64 MSVC 19.52.37029 Debug job asserted the same source SHA before building the application and affected targets with `ADI_WERROR=ON`. With `DISPLAY` and `WAYLAND_DISPLAY` unset, the native shared-delete reader ran in `^adi_export_destination_tests$` with 57/57 checks. All 21 `^adi_ui_` suites and 14 affected non-window suites passed. The subsequent full build stopped at `LNK1201` writing `adi_mix_parameter_feed_tests.pdb`, before the full CTest step. [Windows MSVC job](https://github.com/arieladi/Adi/actions/runs/46427006722/job/141876436655)

### Final proof on `cab5e7d5f8a3c1b8b8b89df46d712884f1aa8b12`

**PR requested** for the verified fixes at `cab5e7d5f` on `basics/export-safety-chain`. The remaining ADR work is under **For win**.

The full Linux GCC 14.2 Debug build completed with `ADI_WERROR=ON`. With `DISPLAY` unset, 6/6 focused suites passed, followed by 387/387 in `ctest -LE performance --parallel 2 --repeat until-pass:2` in 918.13 seconds. All 21 window suites passed. Session Warp reported 15/16 attacks in its cold one-shot fixture on the first attempt and passed its immediate retry. The other suites passed on the first attempt. The same build passed all three rollback checks with the native exclusive rename call forced to fail.

The GitHub-hosted Windows x64 MSVC 19.52.37029 Debug job asserted `cab5e7d5f8a3c1b8b8b89df46d712884f1aa8b12` before building the application and affected targets with `ADI_WERROR=ON`. With `DISPLAY` and `WAYLAND_DISPLAY` unset, the destination suite passed 57/57 checks including the native shared-delete reader, all 21 `^adi_ui_` window suites passed, and all 14 affected non-window suites passed. Those suites include the updated heavy-job admission test. The full build in this configuration hit linker PDB limits (`LNK1318`, `LNK1140`) before the full CTest step. [Windows MSVC job](https://github.com/arieladi/Adi/actions/runs/46436834401/job/141910972079)

The follow-up Windows x64 MSVC 19.52.37029 Debug job verified the same source SHA and completed **all** targets with `ADI_WERROR=ON`, `/DEBUG:NONE` and `/INCREMENTAL:NO` at link time. With both display variables unset, its separate native destination, window and affected non-window runs passed 1/1, 21/21 and 14/14. Full `ctest -C Debug -LE performance --parallel 2` passed **392/392** in 1,639.06 seconds. [Full Windows MSVC job and test logs](https://github.com/arieladi/Adi/actions/runs/46439038412/job/141918756689)

### For win

- ADR-0271 d10 source-file retention still needs the media collector to honor a running job's references, and a producer-facing read lease. Freeze privately captures its selected assets. WAV and NI Stems verify input identity and bytes at the start and at publication. The stem job checks the registered source and its bytes at start, offer and Apply. A real producer still needs a handoff of held audio. An unrelated track edit leaves a raw stem result valid under ADR-0222 d2. [File retention ruling](https://github.com/arieladi/Adi/blob/cd27b97ed/adi_daw/docs/DECISIONS.md#L21421)
- A Linux scratch test of the direct stem import gateway reproduced two failures in four checks with rewritten source bytes and an unchanged project head, size and mtime. The proposal controller already catches this source change. An isolated guard passed all four checks, but adds two complete source reads to the controller's Apply path, including one inside the native transaction. Share the verification at that boundary before adding the guard to the chain. There is no application caller of the direct gateway outside the proposal controller today.
- Tracked renders currently deliver a preview to the requested destination. Applying rendered proposals in the app needs a caller and an audition/Apply surface. Reuse the existing explicit proposal and one-Undo contract proved for stems.
- A separate Linux probe against `cab5e7d5f` failed 2/23 checks for SDK activation. Completion called all 20 SDK `prepare()` methods in one owner turn. A Cancel posted at the first turn after four preparations also saw all 20, with zero processing calls and no output. Cancel during construction made zero activation calls. Construction and teardown used one device per turn. Keep a detached graph candidate and split setup, per-device activation and final shape, precision and latency validation. The renderer also synchronizes its owner-side latency and topology checks between blocks. A hanging in-process SDK call needs isolation outside the window process.

## 30 November 2026 · ADR-0043 audible idle suspension

The three headless probes ran against `b93e940e8` with test-only changes first. The final tail and wake fixture failed 32 of 70 checks on that baseline, including the zero-tail and short-tail echoes and the long instrument release in serial and worker traversal at both precisions. The real peerless editor opener failed two of ten checks. An editor's simulated key had no sound on the next callback, and hiding its retained window left the processor asleep. The document probe failed five checks for selected and armed instruments, including selection restoration.

VST3 and CLAP now require 30 consecutive seconds of measured output below −120 dBFS on every channel after the declared tail and compensated inputs have drained. A non-silent input or an event wakes the current block. A CLAP processing request, a queued VST3 panel change, and a transport discontinuity also wake the processor. An open editor keeps its device running, and a selected or armed track keeps its instruments running. Authored Always process and native tail declarations still apply. Hosted devices run throughout offline renders.

A regression on the first candidate found that any graph rebuild reapplied the quiet hold to devices that were already asleep. Compatible graph publications now retain that measured state for the same processor. A fresh SDK activation or state load expires the previous observation. The old mix-seek scope probe now uses a stateless native target to keep exercising the immediate suspended tap through Locate. The hosted probe separately requires a Locate to wake its device.

### Tail measurements

Stereo impulse at 48 kHz in 64-frame blocks, measured through each native device and its embedded Pure Data path on Linux. Both paths reported infinite tails. The Pd path matched the native readings to 0.01 dB with 64 extra frames of latency. The tested Freeze and noise cases justify retaining the infinite-tail declarations. Repeating both probes on `dccc4768` reproduced every measured value from main.

| Built-in | Long setting | Native output |
|---|---|---|
| Delay | 5 s, 95% feedback | First echo at 5 s at 0 dBFS. At 35 s the echo was −2.67 dBFS. |
| Delay | 20 BPM, 16 sixteenths, +33% offset, 95% feedback | Exact silence for 15.96 s before a 0 dBFS echo. Freeze held the 5 s echo at 0 dBFS through 25 s. |
| Echo | 20 BPM, four dotted quarter notes, +33% offset, 95% feedback | Exact silence for 23.94 s before a 0 dBFS echo. At 47.88 s the repeat was −0.45 dBFS. The Noise control also produced −30.59 dBFS with zero input. |
| Reverb | 20 s decay, 250 ms predelay, 400% size | Last sample at or above −100 dBFS at 21.75 s. Freeze peaked at −37.43 dBFS in the final second of a 30 s run. |
| Hybrid Reverb | 20 s decay, 400% size, with long and synced predelays tested | The 2 s predelay case fell below −80 dBFS after 11.73 s. With 12 s synced predelay and 95% feedback, the repeat peaked at −13.12 dBFS in the 24th second. Freeze still peaked at −55.80 dBFS in the final second of a 32 s run. |
| Resonators | One 2 Hz voice, 20 s decay | The related comb resonator still peaked at −20.50 dBFS at 47.5 s. |

The 30-second hold gives the measured 23.94-second Echo gap about six seconds of margin. Audible output starts the quiet count again, so a continuously decaying release can last longer than the hold. An external plug-in with an unreported gap beyond that window can use its processing wake request or Always process.

### Idle callback CPU

A stereo synthetic song used 128 independent CLAP-identified FIR devices with five-sample declared tails. Eight batches per mode at 48 kHz and 256 frames, one pinned Xeon Platinum 8573C vCPU. GCC 14.2 compiled the fixture, Graph and DeviceNode at `-O3 -DNDEBUG` for both revisions and linked the same support archive. Figures are medians of batch means measured as callback thread CPU time. The steady batch was 1,024 callbacks after 31 simulated seconds of silence.

| Mode | Main, µs per callback | Candidate, µs per callback | Plug-ins called before → after |
|---|---:|---:|---:|
| Automatic, first 0.50–3.23 s quiet | 11.136 | 321.724 | 0 → 128 |
| Always process, first 0.50–3.23 s quiet | 328.293 | 320.236 | 128 → 128 |
| Automatic, steady quiet | 11.564 | 11.698 | 0 → 0 |
| Always process, steady quiet | 326.452 | 326.278 | 128 → 128 |

The steady candidate saved 96.4% against its matched Always process control. The automatic steady measurements overlapped across runs. The extra processing cost is paid during the quiet hold. A separate optimized DeviceNode probe passed three checks for compatible publication, in-place reset wake and fresh SDK activation.

### Other DAWs

The Linux workspace did not have the ignored `adi_daw/reference/DOCS` tree. Repository research preserves the supplied manual citations, and the public manuals confirmed the policies below. [Reference research](https://github.com/arieladi/Adi/tree/a1337d50ce39ea3ebdf0d7b4fe6a2cf1f86ff5fd/adi_daw/docs/daws)

- **Bitwig** offers per-device **Never**, **When silent** and **Trust plug-in**. The Inspector's When silent setting checks incoming and outgoing audio. ADI follows that signal-based setting, with the measured hold and explicit awake protections. Bitwig 5.2's local citation is Plug-in Inspector Parameters, p. 445. [Bitwig User Guide](https://www.bitwig.com/userguide/latest/the_unified_modulation_system/#devices_in_the_inspector_panel)
- **REAPER** documents a project dB floor and reported or automatic tail detection, with a per-FX force auto-bypass that can suppress a reverb tail. The guide also exposes a separate offline override. Public 7.86 pp. 33, 225 and 439, and local 7.80 §22.6.8 p. 435. [Cockos User Guide](https://www.reaper.fm/userguide/ReaperUserGuide786c.pdf)
- **Cubase** has a global VST3-only suspension switch, and Steinberg recommends leaving it deactivated. Local Cubase Pro 15.0.30 VST—Plug-ins, p. 1624. ADI keeps per-device protection and automatic measured suspension. [Cubase 15 Preferences](https://www.steinberg.help/r/cubase-pro/15.0/en/cubase_nuendo/topics/preferences/preferences_vst_plugins_r.html)

### Verification on `dccc4768993cc3adb708e322d5c30045ba3e166a`

Linux GCC 14.2 Debug compiled all targets with `ADI_WERROR=ON`. The headless graph probe passed 73/73, the peerless editor probe passed 15/15, the selected and armed document probe passed, and the eight focused CTest suites passed. With `DISPLAY` and `WAYLAND_DISPLAY` unset, full `ctest -LE performance --parallel 2 --repeat until-pass:2` passed 386/386 in 1,020.23 seconds. Every suite passed on its first attempt, including all 21 window suites and both acceptance suites.

GitHub-hosted Windows x64 MSVC 19.52.37029 Debug asserted the same source SHA and built all targets with `ADI_WERROR=ON`. The verification build used `/DEBUG:NONE` and `/INCREMENTAL:NO` to avoid the runner's linker symbol database limit. With both display variables unset, the hosted-device engine suites passed 10/10 and the window suites passed 21/21. Full `ctest -C Debug -LE performance --parallel 2 --repeat until-pass:2` passed 391/391 in 2,024.28 seconds on the first attempt. [Windows MSVC job and logs](https://github.com/arieladi/Adi/actions/runs/46504590898/job/142151332979)

**PR requested** for `basics/idle-suspension-chain` at `dccc4768993cc3adb708e322d5c30045ba3e166a`.
