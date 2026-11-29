# Landing conflict map, 28 November (GitHub closed)

## Summary for the director

1. Tonight's chains do collide, but most of it is small. I merged them one by one onto the twelfth landing stack (`land/basics-1128d`) and fixed the small conflicts myself in a scratch copy. 17 of the 22 chains then go in.
2. Five chains need their own authors, because two pieces of work rewrote the same code in different ways: OneShot against Sampler, Window, Mix View, Engine and Engine-win.
3. The export chain should not land as it is. It makes "export while the song plays" work, and your ADR-0270 of today says an export stops the song. Its parts are still useful for background jobs. This is choice A below.
4. Three chains each added a new command at the end of the same list: Audio Engine on the stack, Browser Back/Forward and Chase MIDI Notes. The fix is plain: put them one after another.
5. Two pieces of work were built twice by different seats: the OneShot filter and pitch envelopes, and the cache folder. One version of each has to go.
6. No chain carries build output, private paths or machine names. No chain throws away another's work.
7. Proposed order: the stack, then 4 bundles of the basics now, then 5 bundles of the held chains once the hold ends.
8. Nothing was built or run. A clean merge only means git saw no clash in the text, not that the code works.

---

## How this was made (for the engineers)

- **Branches read:** every ref named in the task, as the remote-tracking refs stood tonight. The base is `origin/land/basics-1128d` at `74e4ba256`. `origin/main` is at `411b3a5ca`.
- **Line numbers:** they are given as `branch:path:line` and come from `git grep -n` on that branch. Hunk positions come from the conflict headers.
- **Three runs, all in my worktree.** Nothing was pushed and the main checkout was not touched.
  1. **Alone:** each chain merged onto the stack by itself (`merge --no-commit --no-ff`, then abort).
  2. **Pairs:** `git merge-tree --write-tree` for every pair of chains, the stack included. This shows which chains clash with each other, apart from the stack.
  3. **Cumulative:** the chains merged in the order below. Each clean merge was committed. Each small conflict was resolved by hand and committed. The large ones were recorded and aborted.
- **The result is kept** as the local branch `scratch-land` (tip `d2e8ef85a`). It is not pushed. Its commits named "(resolved)" show my exact resolutions, ready to be copied or checked.
- **No compiler.** Every "clean" or "resolved" below is about text only. Each bundle still needs its CI run.
- **What is what:** "read in the code" means I read the lines myself. "My inference" means I judged it without building or running anything.

### Background facts

- **The stack is ahead of main.** It holds 383 commits main lacks, and main holds 2 the stack lacks (#847: docs, 3 files). Main merges onto the stack cleanly.
- **What the chains are based on.** Every basics chain and every held chain branches from main at `629a48341` (#845). That is why so many of them clash with the stack. `win/adr-0269` is the exception: it branches from the stack at `bd60f9a51`, two commits behind its tip.
- **Two held chains already contain part of the stack.** `held/session-window-chain` holds 56 of the stack's commits and `held/server-chain` holds 39. They came in through the same seat branches the stack merged, so this does no harm. It does make their raw diffs against main look bigger than they are: session-window really adds 8 files, server 15.
- **No two chains share commits.** No commit was cherry-picked twice either: `rev-list --cherry-mark` finds none equivalent to a stack commit.
- **`basics/clips-chain` is empty.** Its tip is main's #845 merge, so there is nothing to land.

---

## 1. Chain by chain, each merged alone onto the stack

"Commits" is the count of commits not on the stack, with the non-merge commits in brackets. "Files / lines" is the size of the merge onto the stack (`git diff --cached --stat`).

| Chain | Commits | Files / lines | Merges alone | Conflicting files |
|---|---|---|---|---|
| origin/main | 2 (1) | 3 / +7 −2 | yes | – |
| win/adr-0269 | 4 (4) | 4 / +226 −2 | yes | – |
| basics/review-recording-chain | 10 (9) | 12 / +647 −70 | **no** | `tests/test_midi_clips.cpp` |
| basics/review-undo-chain | 11 (10) | 6 / +211 −4 | **no** | `tests/test_material_commands.cpp` |
| basics/review-saving-chain | 6 (5) | 8 / +389 −47 | yes | – |
| basics/browser-chain | 7 (6) | 8 / +655 −74 | **no** | `src/juce/ui_shell.cpp`, `ui_shell.hpp`, `tests/fixtures/ui/keymap-{live,cubase,bitwig}-pc.txt`, `tests/test_ui_shell.cpp` |
| basics/midi-chain | 9 (8) | 15 / +876 −67 | **no** | `src/adi/engine/midi_clips.cpp`, `src/juce/ui_shell.cpp`, `ui_shell.hpp`, the three keymap fixtures |
| basics/automation-chain | 2 (1) | 2 / +26 −1 | yes | – |
| basics/clips-chain | 0 | – | (already on main) | – |
| basics/export-chain | 4 (4) | 4 / +605 −1 | **no** | `src/adi/engine/session.cpp`, `src/juce/ui_main.cpp` |
| basics/project-chain | 2 (2) | 6 / +104 −33 | yes | – |
| basics/shaper-chain | 68 (47) | 38 / +10374 −298 | yes | – |
| basics/sampler-chain | 10 (9) | 10 / +1579 −114 | yes | – |
| basics/oneshot-chain | 13 (11) | 9 / +1622 −55 | **no** | `src/adi/sample_slots.hpp` (and, once sampler is in, `src/adi/dsp/oneshot.cpp`, `oneshot.hpp`) |
| held/mixview-chain | 129 (103) | 66 / +13859 −450 | **no** | `src/juce/ui_analysis.cpp` |
| held/devices-chain | 302 (110) | 187 / +21635 −117 | yes | – (clashes with suite-s2, see §2) |
| held/engine-chain | 81 (53) | 143 / +11479 −667 | **no** | 9 files: `engine/midi_clips.cpp`, `engine/param_automation.cpp/.hpp`, `engine/session.cpp/.hpp`, `media/analysis_cache.cpp`, `tests/test_decode.cpp`, `test_session.cpp`, `test_warp.cpp` |
| held/engine-win-chain | 132 (79) | 165 / +14109 −789 | **no** | 5 files: `audio/decode.cpp`, `media/analysis_cache.cpp`, `settings/store.cpp`, `tests/test_decode.cpp`, `test_settings.cpp` |
| held/window-chain | 40 (20) | 12 / +843 −6 | **no** | `src/juce/ui_mixer.cpp/.hpp`, `ui_shell.cpp`, `tests/test_ui_shell.cpp` |
| held/session-window-chain | 9 (6) | 7 / +3533 | **no** | `CMakeLists.txt` |
| held/server-chain | 7 (5) | 14 / +1252 −12 | **no** | `src/juce/ui_main.cpp` |
| held/agent-chain | 13 (12) | 25 / +1534 −29 | yes | – (clashes with browser, see §2) |
| held/suite-s2-chain | 8 (7) | 34 / +1242 −28 | yes | – (clashes with devices, see §2) |

All paths are under `adi_daw/`.

## 2. Chains that collide with each other (apart from the stack)

These come from `git merge-tree` on each pair (read in the code). A pair can clash on its own even when each half merges cleanly onto the stack.

| Pair | Files |
|---|---|
| review-recording × midi | `src/adi/ui/project_document.cpp` (in `landTake`) |
| review-undo × session-window | `tests/test_material_commands.cpp` (this goes away once the stack is in: same `main()` line) |
| review-saving × engine | `tests/test_project_files.cpp` |
| review-saving × engine-win | `src/adi/store.cpp`, `tests/test_project_files.cpp` |
| browser × midi | `ui_shell.cpp`, `ui_shell.hpp`, the three keymap fixtures (both add the next command id) |
| browser × agent | `src/juce/ui_browser.cpp`, `ui_browser.hpp`, `tests/test_ui_shell.cpp` |
| midi × engine | `src/adi/engine/midi_clips.cpp` |
| midi × session-window | `src/adi/engine/midi_clips.cpp` (this goes away once the stack is in) |
| export × engine-win | `CMakeLists.txt`, `src/adi/render/queue.cpp`, `queue.hpp` |
| export × server | `src/adi/engine/session.cpp`, `src/juce/ui_main.cpp` |
| project × engine-win | `src/juce/ui_settings.cpp`, `tests/test_ui_shell.cpp` |
| sampler × oneshot | `src/adi/dsp/oneshot.cpp`, `oneshot.hpp` |
| mixview × engine | `tests/test_graph.cpp` |
| devices × suite-s2 | `tests/test_pd_native_devices.cpp` |
| engine × engine-win | `tests/test_decode.cpp`, `tests/test_project_files.cpp` |
| engine × session-window | `engine/midi_clips.cpp`, `engine/session.cpp/.hpp`, `tests/test_warp.cpp` |
| engine × server | `engine/param_automation.cpp/.hpp`, `engine/session.cpp` |

## 3. The cumulative run, in order (on `scratch-land`)

The order was: main, adr-0269, the three reviews, the basics queues, the device streams, then the held chains from smallest to largest.

| Step | Chain | Result |
|---|---|---|
| 1 | origin/main | clean |
| 2 | win/adr-0269 | clean (`collab/RESERVATIONS.md` merges to "Next free ADR-0272", DF-E next free DF-E96: correct) |
| 3 | review-saving | clean |
| 4 | automation, project | clean |
| 5 | review-recording | 1 hunk, **resolved** (R1) |
| 6 | review-undo | 1 hunk, **resolved** (R2) |
| 7 | browser | 6 files, **resolved** (R3) |
| 8 | midi | 7 files, **resolved** (R3, R4, R5) |
| 9 | export | 2 files, **resolved in text** (R6). Do not land it: see §6 and choice A |
| 10 | shaper, sampler | clean |
| 11 | session-window | 1 hunk, **resolved** (R7) |
| 12 | server | 1 hunk, **resolved** (R8) |
| 13 | agent | 3 files, **resolved** (R9). Clean onto the stack alone, it clashes once browser is in |
| 14 | suite-s2 | clean |
| 15 | devices | 1 file, **resolved** (R10) |
| – | oneshot | **stopped:** 12 hunks in `dsp/oneshot.cpp/.hpp` against sampler, plus 1 trivial hunk in `sample_slots.hpp` |
| – | window | **stopped:** 4 files, 4 hunks |
| – | mixview | **stopped:** `ui_analysis.cpp`, 2 hunks |
| – | engine | **stopped:** 10 files, 23 hunks (the 9 from §1 plus `tests/test_project_files.cpp` from review-saving) |
| – | engine-win | **stopped:** 12 files, 18 hunks (the 5 from §1 plus `CMakeLists.txt` and `render/queue.cpp/.hpp` from export, `store.cpp` and `tests/test_project_files.cpp` from review-saving, `ui_settings.cpp` and `tests/test_ui_shell.cpp` from project) |

In total, `scratch-land` against the stack is 363 files, +45755 −911, with no conflict markers left (`git grep` for the markers finds none).

### The small conflicts and how I resolved them (read in the code on both sides)

- **R1. `tests/test_midi_clips.cpp`.** The stack (`land/basics-1128d:2449`) adds the `tempo-ramp` case, and review-recording (`:2191`) adds the second `driver-capture` case (`midiCaptureOutlastsAStalledOwner`) at the same place in `main()`. Fix: keep both `try` lines, each with its own `catch`.
- **R2. `tests/test_material_commands.cpp`.** The stack's `main()` (`land:315`) calls `dropsIgnoreSessionSlots()`, and review-undo's (`review-undo-chain:313`) calls `dropReplacesCovered()`. Fix: one `main()` that calls both, in the order `…batchImports(); dropReplacesCovered(); batchReplacement(); dropsIgnoreSessionSlots(); bounce(); …`.
- **R3. Command ids (browser, then midi).** Three chains each make their command the last `AppCommands` id:
  - Audio Engine, on the stack: `land:src/juce/ui_shell.hpp:218-219`, `ui_shell.cpp:420`;
  - Browser Back and Browser Forward: `browser-chain:ui_shell.hpp:217-219`, `ui_shell.cpp:419`;
  - Chase MIDI Notes: `midi-chain:ui_shell.hpp:217-218`, `ui_shell.cpp:420`.

  Fix: `AudioEngine, BrowserBack, BrowserForward, ChaseMidiNotes, LastId = ChaseMidiNotes`, in the same order in the stable-id table and in the `names[]` array. The keymap fixtures become 29082 Audio Engine On/Off, 29083 Browser Back, 29084 Browser Forward, 29085 Chase MIDI Notes. The tail check in `test_ui_shell.cpp` (`land:32182`) becomes one chain of `==` ending `C::LastId == C::ChaseMidiNotes`, and its message names all four.

  Renumbering is safe for users. Read in the code: shortcut overrides are saved by the stable string (`AppCommands::stableId` / `commandFor`, `ui_shell.cpp:452-462` on the merged tree), not by number. The fixtures are generated listings.
- **R4. `engine/midi_clips.cpp` (midi against the stack).** The textual clash is just two sets of members added at the same spot in `TrackState`:
  - the stack adds the Session launch members and `launchRevision()` / `launchClip()` (`land:137-150`);
  - midi adds `chaseNotes` (`midi-chain:131`).

  Fix: keep both. The rest merged by itself, including `frame > 0` becoming `frame > begin` with midi's `located = true`. **My inference:** midi's chase rule (`midi-chain:508`, `:570`) now runs only in `scheduleArrangement`. Session clips launched through `launched->render` do not consult it. Whether they should is an open question.
- **R5. `ui/project_document.cpp`, `landTake` (review-recording against midi).** The textual clash is two declarations at the same spot:
  - review-recording adds `heardPasses` and `lastHeardPass` (`review-recording-chain:3990-3996`);
  - midi adds `landMidi` (`midi-chain:4223`).

  Fix: keep both. **My inference:** after the merge, audio lands only the passes that were heard (`scratch-land:4408`), while MIDI lands every pass it recorded (`:4415`). The two seats should confirm that this is what they mean.
- **R6. Export (text only).** In `engine/session.cpp`, keep the stack's `rq.offline` and `rq.project` (`land:700`) before export's `bad_alloc` guard (`export-chain:620`). In `ui_main.cpp`, keep the stack's `ExportCompletion completion;` (`land:898`) and add export's `pinned` capture and `pinned.reset()` (`export-chain:923`, `:950`).
- **R7. `CMakeLists.txt`.** The stack's three Session Warp test targets (`land:2097-2105`) and session-window's `session_view_*` sources and test (`session-window-chain:2003-2009`) were written at the same spot. Fix: keep both blocks.
- **R8. `ui_main.cpp`, the render thread's capture list.** Combine server's `loader_.fn(hosting_.loader())` (`server-chain:898`), export's `pinned = std::move(pinned)` and the stack's `ExportCompletion`. Read in the code: every other `loader_.fn(` call on the merged tree already passes `hosting_.loader()` (`scratch-land:ui_main.cpp:1425`, `:1785`).
- **R9. Browser against agent, in `ui_browser.cpp/.hpp` and `test_ui_shell.cpp`.**
  - Paint: keep agent's `litAi` tint, and keep browser's dim for missing places (`hotSwap_ || e.missing`, `browser-chain:ui_browser.cpp:1817`; agent `:1582-1583`).
  - `mouseDown`: use browser's `headerClick(e)` (`browser-chain:1965`, the SC-138 columns), with agent's "the AI mode's head line sorts nothing" guard put in front of it.
  - Header: keep both private blocks, browser's `Visit` history and agent's `agentMode_`.
  - Tests: keep both test functions and both `trace` lines.
- **R10. `tests/test_pd_native_devices.cpp` (devices against suite-s2).** Take devices' 44 rows, including its changed first Delay row `{13, 2400}` (`devices-chain:62`). Add suite-s2's two DEV-33 Duck rows (`suite-s2-chain:62-64`). The array becomes `std::array<Fixture, 46>`; I counted the 46 rows. Read in the code: devices does not edit `Delay.pd` or `Reverb.pd` (suite-s2 does), so the Duck parameter numbers 28-30 and 32-34 stand.
- **Trivial, not yet applied (oneshot is stopped):** `sample_slots.hpp` keeps both includes, `<string_view>` from the stack (`land:6`) and `<span>` from oneshot (`oneshot-chain:6`).

## 4. Conflicts that need the author

- **oneshot against sampler, `dsp/oneshot.cpp/.hpp`, 12 hunks.** Two seats built envelopes into the same `OneShot` class.
  - sampler (SC-483): `EnvelopeState::advance` and `cubic` (`sampler-chain:oneshot.cpp:319`, `:342`), Travel envelopes, and the sustain and release loops.
  - oneshot (SC-482): `Filter::stage`, `runCircuit` and `runMorph` (`oneshot-chain:oneshot.cpp:432`, `:469`), its own filter and pitch envelopes, and Glide (`:557`).

  Both start voices in `noteOn` and both change `processSample`'s per-block state. One envelope design has to stay. My recommendation: land sampler first, because its sound is pinned by its test (26 probes within 1e-6, commit `536b20062`), and the oneshot seat rebases its Simpler additions onto it. Who owns the file is win's call under ADR-0248 (path ownership).
- **window against the stack, `ui_mixer.cpp` `panMenuItems`.**
  - The stack (`land:2198`) keeps "Split Stereo Pan" greyed out and moved the automation items into `addMixerAutomationItems`. It also added `followSendAutomation` (`land:2034`).
  - window (`window-chain:2246`) makes Split Stereo Pan work through `mixer.setPanMode`, which the engine already has on the stack (`land:src/adi/split_pan_ops.cpp`), and adds `setSendPan` (`:2134`).

  The fix is window's menu body with the stack's `addMixerAutomationItems` for the stereo pan. The split halves' automation targets need the window lane. The other three hunks are plain, keep both: the includes, the `.hpp` declarations, and the `redoShortcut` and `shortcutSets` tests.
- **mixview against the stack, `ui_analysis.cpp` `SharedSpectrumView::paint`.** The conflict is at land line 1421 and mixview line 2302. The stack reworked the compact branch (`bounds`, no heading in compact mode). mixview added `analysisArea()` and a range-checked `names` array. These are two rewrites of the same function, so the Mix View seat decides.
- **engine against the stack, 10 files, 23 hunks.** These are the rack macros (DEV-01/03/06), the event transforms (DEV-17/18) and the warp markers, against the stack's Session engine. The changes are in `param_automation` (4 hunks), `session.cpp` (12 hunks) and `midi_clips.cpp` (5 hunks), so the engine seat has to do it.
- **engine-win against the stack, 12 files, 18 hunks.** The main clash is **the cache folder, built twice**:
  - the stack uses `appdata::processCacheRoot()` and an application budget (`land:audio/decode.cpp:811-812`, `media/analysis_cache.cpp:496`);
  - engine-win uses `setDefaultMediaCacheRoot` / `defaultMediaCacheRoot` (TM-MD-05; `engine-win-chain:decode.cpp:780-807`, `analysis_cache.cpp:225`).

  One design has to stay. Live has one Decoding Cache folder with size and free-space limits, so either design must come out as that. engine-win's export-profile work (EX-02..EX-12) also collides with export's render queue in `render/queue.cpp`, in 2 hunks of about 400 lines. That waits on choice A.

## 5. Proposed landing order (one CI check per bundle)

| Bundle | Contents | Size (files) | Waits for |
|---|---|---|---|
| 0 | `land/basics-1128d` (the stack) | as planned | – |
| 1 | win/adr-0269, review-saving, review-recording (R1), review-undo (R2), automation, project | ~40 | – |
| 2 | browser (R3), midi (R3–R5) | ~23 | bundle 1 (R5 needs review-recording in) |
| 3 | shaper, alone (10k lines) | 38 | – |
| 4 | sampler, then oneshot rebased on it | ~19 | the oneshot author |
| – | export | 4 | choice A |
| *after the hold ends* (ADR-0255 d1, ADR-0248 d2: the proof in the real window, or 3 December) | | | |
| 5 | session-window (R7), server (R8), suite-s2, agent (R9) | ~80 | bundle 2 (agent needs browser in) |
| 6 | devices (R10) | 187 | bundle 5 (suite-s2 in) |
| 7 | window, mixview | ~78 | their authors |
| 8 | engine | 143 | its author; land it before engine-win |
| 9 | engine-win | 165 | engine in; choice A settled (render queue) |

`origin/main`'s #847 needs nothing: it is docs only and merges cleanly whatever comes first.

## 6. Chains that look wrong at a glance

- **export-chain contradicts ADR-0270** (read in the code: its commit messages and `export-chain:ui_main.cpp:923`). The chain makes the user's Export run while the song plays, as SC-479 asked. ADR-0270 d1 replaces that: an export stops the song, and the ADR "closes SC-479 as not pursued". Its parts do match ADR-0270 d4 and d6: the pinned copy, a plug-in that cannot load twice named, the cleanup of stale copies, and the proof of Freeze running beside an export.
- **midi-chain's own tail check is stale** (read in the code). `midi-chain:tests/test_ui_shell.cpp:30576` still asserts `C::LastId == C::ConsolidateMidi`, while its `ui_shell.hpp:218` makes `ChaseMidiNotes` the last. **My inference:** that check fails on the chain alone. R3 fixes it in the merge.
- **basics/clips-chain is empty.** Its tip `629a48341` is main's #845 merge. Either the queue's work is still on another branch or there was none tonight. `basics/clips-log` should say which.
- **held/engine-win-chain edits `.github/workflows/ci.yml`**, the one file any chain touches outside `adi_daw/`. Around line 1067, the research self-tests (CLAP, VST3, time probe) now run on every OS, not only Windows. Its probe self-tests were rewritten off Win32 calls (`CreateFileMappingW` and others removed) to make that possible. Win should confirm that this file is the seat's to change.
- **Removed `check(` lines.** I counted them in every chain: engine-win 28, engine 17, mixview 7, midi 6, shaper 6, devices 5, sampler 4, review-saving 3, the rest 0–2. Each one I read is a rewrite, not a test thrown away:
  - one-line `main()`s rewritten;
  - `test_store.cpp` renaming `small` to `shortened`;
  - `test_analysis_cache.cpp` made stricter;
  - Legato's expectation changed on purpose for SC-236;
  - `test_session.cpp`'s "rack not realised" messages gone now that racks are realised (DEV-06).

  I did not read all 76.
- **Nothing private.** No build output, binary files, `CMakeCache`, private paths (`C:\Users`, `D:\…`, `/Users/`) or machine names turned up in any chain's added lines (grep of `git diff` over all 22). The test IPs `192.168.1.12/13` in `tests/test_plugin_server_catalogue.cpp` are already on the stack; they are made-up test addresses.
- **Two clean merges that still need a build, because two chains changed the same file** (my inference):
  - devices and suite-s2 both edit `pd_builtins/native_devices.cpp`;
  - review-saving and the stack both edit `src/adi/store.cpp`.

## For the director

**A. The export chain, now that an export stops the song (ADR-0270).**
- (a) **Recommended.** Hold it. Its seat changes the user's Export to stop the song and block edits (d1). It keeps the pinned copy, the named plug-in failure and the Freeze proof for background jobs (d4, d6), then it lands. Cost: about one seat session, and this chain and engine-win's render queue land a day later.
- (b) Land it as it is now, and add the stop on top afterwards. This is faster, but for that time ADI exports while playing, which is against your ruling of today.
- (c) Drop it. Nothing to merge, but it throws away the proofs that d4 and d6 need, and they would have to be written again.

The rest is for win and the seats to settle, with no choice of yours in it.

## Open questions

- **Chase MIDI Notes and Session clips.** Does Live's Chase MIDI Notes also cover Session clips launched mid-way? After the merge, ADI's switch covers only the Arrangement (R4). This needs a Live reading.
- **MIDI against audio in a loop recording.** With an audio track and a MIDI track armed together, should MIDI keep only the passes the audio keeps (R5)? The recording and MIDI seats should say.
- **Browser history and the AI label.** A Browser history entry can point at the "AI" label after that label has gone (R9). What should Back do then? This is for the browser and agent seats.
- **devices' Delay row.** Why did devices change Delay's first fixture row from `{3, 1}` to `{13, 2400}` (`devices-chain:62`)? I kept its version without knowing the reason.
- **engine-win's sync-folder detection** (`settings/project_sync_folder.hpp`, PD-08). Nothing calls it yet. Under ADR-0271 d7 it may only lead to a warning when there is a real fault, never to a refusal. Worth saying to the seat before it is wired in.
- **Whether every bundle builds.** Nothing was compiled. The command-id renumbering and the merged `landTake` are the first things to watch in bundle 2's check.
