# Claude work seat · log

Newest entry on top. The mission is `adi_daw/collab/win/next/claude-work.md` on `win/next`.

---

## 2026-12-20 22:18 UTC · Review: `codex/slider-snap-rounding` at `70afb2363`

**Verdict: LAND.** No finding. No register row is named; the work is "Slider rounding" in finish.md.

- **What was run:**
  - Built every target that links the shell library on Linux: GCC, Debug, Pd on, warnings as errors.
  - These pass: adi_ui_shell_tests (10,884 checks), adi_ui_appearance_settings_tests, adi_ui_shared_spectrum_tests, adi_ui_mix_functions_tests and adi_ui_eq_pages_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** with only the rounding removed (the new tests call the new functions, so a plain revert does not compile), two checks fail for the stated reason, on Linux too: "SC-458: the send's custom travel still snaps to hundredths" and "SC-295: the rack send snaps to a single decimal before its change callback". Without the rounding, -9.1 is stored as -9.099999999999994.
- **Probed** (temporary, reverted): 18 slider setups at 400,001 drag positions each.
  - The setups are every range the branch touches, plus steps of 0.25, 0.05, 2.5 and 1/3, skewed Hz and ms ranges, and cents.
  - Every snapped value equals its own decimal text, none leaves its range, and none is further than 1e-9 from the framework's own snap.
  - Typed values with fine and plain arrow steps stay exact.
  - An old song holding the off-by-digits form, such as -9.099999999999994, shows the same text and is not written back on open: no Undo step and no change mark.
  - Sliders without a step (Settings, pan, the vertical fader, device knobs) and integer steps are unchanged.
- **Information, already on main and not made worse:** a level typed into the Metronome menu's Cue Volume or Metronome row is stored as typed, for example -3.456 rather than -3.46 (`ui_controlbar.cpp` `MetronomeVolumeRow::finishEntry`, around line 184). Both values read "-3.5 dB" and cannot be told apart by ear. The fix is one line: snap through the slider's range.

For win: review of codex/slider-snap-rounding at 70afb2363: LAND

## 2026-12-20 22:18 UTC · Review: `codex/midi-destinations` at `8999826d5` (SC-277 staged 1.47, SC-406 staged 1.48)

**Verdict: LAND AFTER FIXES.** One Medium and two Low findings. Judged against your rulings for SC-277 and SC-406.

- **What was run:**
  - Built at `8999826d5` (base main `de6714d05`) on Linux: GCC, Debug, Pd on, warnings as errors.
  - These pass: mpe_output, clap, clap_block_wire, device_copy, device_presets, freeze_fingerprint, midi_clips, session, track_delete, vst3_key, plan, mixer, gesture, gesture_graph, library, graph, ops, ops_schema, store and ui_shell (127 s).
  - The six validators are clean. It merges into main `08ea02466` with no conflict.
  - **Not run:** Windows, macOS, and real MIDI hardware.
- **Regression checks:** with only the product change reverted, the guards fail for the rows' reasons. Five suites no longer compile against the old API, and these fail at run time:
  - adi_midi_clips_tests: 6 checks, for example "two MIDI To tracks feed one instrument on separate channels" and "muting one source releases only its own voice";
  - adi_device_copy_tests: 5 checks, for example "a copied plug-in carries its upper zone and three member channels";
  - adi_freeze_fingerprint_tests: 3 checks, for example "changing the MIDI channel invalidates the instrument render";
  - adi_track_delete_tests: "unknown op: routing.setMidiTrackOutput".
- **Correct in probes** (temporary, reverted):
  - Live changes:
    - changing the destination mid-note releases the old receiver and chases the note on the new one;
    - changing the channel mid-note re-strikes the note on the new channel;
    - deleting the receiver mid-note does not crash, and Undo and Redo restore and clear the route;
    - deleting a group that holds the receiver behaves the same, with the foreign keys intact.
  - Routing:
    - a chain A to B to C arrives on C's channel;
    - the receiver's Solo keeps the notes;
    - a cycle A to B to C to A is refused;
    - the sender and receiver code allocates nothing and takes no lock.
  - The required staged/plain transfers, each with Undo:
    - a sender imported alone into a song with a matching track id gets no false route, and a receiver alone gets none either;
    - a group goes staged to plain with no staged table created, and staged to staged with the route and zone remapped;
    - a clip from a sender goes into plain and staged songs with no route and no new table;
    - a rack preset and a device preset with zone upper/3 go staged to plain (zone dropped, no table) and staged to staged (zone kept);
    - a device paste between songs is refused, as it is on main;
    - a plain song shows neither the MIDI To track entries nor the Output Zone menu.
- **Finding 1, Medium: after Bounce in Place or Flatten turns the receiving track into audio, a hidden MIDI To row stays.**
  - Steps (op probe), staged song:
    1. MIDI track 11 sends MIDI To track 12 (instrument), channel 3.
    2. Bounce track 12 in place, which replaces its devices in the app (`project_document.cpp:2448`), or Flatten it.
  - Seen:
    - Track 12 becomes audio, but the `midi_track_outputs` row 11→12 stays.
    - The mixer shows "No Output" for 11, and choosing a hardware MIDI To is refused: "Disconnect the MIDI track destination first."
    - Choosing "No Output" sends nothing, because it is already ticked.
    - If 12 later becomes a MIDI track again, the old route comes back unasked.
  - Expected: the conversion clears the routes in the same undoable edit, as a kind change and a track delete already do.
  - Cause:
    - `src/adi/freeze_commands.cpp:360` (`audioTrackConversion`, used by Flatten at :433 and Bounce in Place at `bounce_commands.cpp:490`) recreates the incoming rows that the deletion image captured (`track_image.cpp:241`).
    - Three readers then disagree about that row:
      - `store_rows.cpp:186-188` hides it;
      - `ops_catalog.cpp:1021` reads it raw (the refusal is at :1117);
      - `ui_shell.cpp:6110` compares against the filtered model.
  - Fix, small: drop the converted track's incoming and outgoing `midi_track_outputs` rows in `audioTrackConversion`, as `kindChangeFor` does.
- **Finding 2, Low: Hot-Swap of a preset saved at the default MPE zone keeps the device's previous zone.**
  - Steps: a staged song with a hosted CLAP set to upper/3. Hot-Swap, in place, a preset of the same plug-in saved at the default zone.
  - Seen: the device stays at upper/3. Expected by your ruling and the 1.48 format text ("no row means … lower … 15"): lower/15.
  - Cause: `project_document.cpp:3439` (`appendDevicePreset`) sends `device.setMpeZone` only when the preset carries a zone. The capture writes none for the default zone, and the in-place load keeps the old row.
  - Fix, small: clear the zone on an in-place load into a staged song when the preset has none, or always write the zone when saving from a staged song.
- **Finding 3, Low: the Audio To and MIDI To choosers each ignore the other kind of link, so they offer a choice that is then refused.**
  - Steps (shell probe): sender A, an instrument-kind track with no instrument, sends MIDI To receiver B.
  - Seen:
    - B's Audio To menu lists A, and choosing it is refused: "That Audio To destination would create a routing loop".
    - The reverse case, with B Audio To A, is the same: A's MIDI To menu lists B, and choosing it is refused.
    - Nothing changes in the song, but the menu offers something that does nothing.
  - Cause: `ui_shell.cpp:107-124` (`audioTrackLinks` has no MIDI To edges) and `ui_mixer.cpp:1628-1636` (the MIDI To walk ignores audio routes). `plan.cpp` counts both. On main the two agreed.
  - Fix, small: add MIDI To edges to `audioTrackLinks`, and test the MIDI To candidate against the plan with the route applied.
- **Information, already on main for hardware MIDI To and not made worse:**
  - An instrument inserted on a MIDI track that has a MIDI To set gets no notes. The MIDI To stage sits ahead of it and consumes the events (`session.cpp` `graphTrackChain`), and the strip's chooser switches to Audio To, so the MIDI To can no longer be seen or cleared.
  - In Live 12 the instrument plays. The new track destination behaves exactly as hardware MIDI To does on main. It is worth one fix for both: clear MIDI To when an instrument is inserted (`ops_catalog.cpp:2836` `deviceInsertApply`).
  - A related case, reproduced only by editing the store directly: a note held by the sender's own instrument when a route starts never gets its note-off.

For win: review of codex/midi-destinations at 8999826d5: LAND AFTER FIXES (Finding 1, Medium: Bounce in Place or Flatten of the receiver leaves a hidden MIDI To row; Finding 2, Low: Hot-Swap keeps a non-default MPE zone; Finding 3, Low: the choosers offer a refused loop)

## 2026-12-20 22:13 UTC · Job 2: three tests that failed by chance, branch `claude-work/steady-tests` at `fb12201c7`

Made from main `08ea02466`. Only tests change, in eight files. **No product race was found** in any of the three; the evidence is below.

### 1. `adi_tracked_render_queue_tests`: "the live edit commits while the render worker waits to load"

- **Cause:** a tight wall-clock deadline. The owner gave the worker 10 s to reach its pause (`started.wait_for(10 s)`, and `resume.wait_for(10 s)` on the worker side). The worker first lowers itself to background priority, and macOS throttles that hard on a busy runner.
  - The 20 Dec failure (PR 966, run 50603896914, macOS) took 20.14 s in a parallel ctest: the 10 s wait ran out, and the worker reached its pause only afterwards.
  - The product does what it should. The pause comes after the pinned snapshot, and the live edit is free to commit.
- **Change:** the owner waits until the worker pauses, or ends without pausing, with no deadline. ctest's own timeout still catches a hang. A guard releases the worker however the owner thread leaves, so its future cannot wait forever.
- **Proof** (temporary, reverted):
  - A sleep of 11 s put in the worker before `queue.run` makes the old test fail with exactly the CI message. The new test passes.
  - With the worker skipping `queue.run` entirely, the new test fails at once with the same message, and does not hang.
  - Under load:
    - new test: 20 of 20 pass with 24 busy loops on 4 cores (up to 48 s per run), and 10 of 10 with 12 loops;
    - old test: it also passed 10 of 10 with 12 loops and 4 of 4 with 48 loops. Linux's scheduler does not throttle a background thread as macOS does, so load alone does not reproduce the failure here.
  - mac-probe run 50685992340, Apple clang, hardened, warnings as errors: passed in 2.90 s.

### 2. `adi_ui_document_tests`: SC-417 "idle tick cost tracks plug-in count…"

- **Cause:** the two shapes were timed one after the other, each in its own song. A spell of load during only one of them read as parameter cost.
  - 19 Dec, run 50481681743, macOS zero-warnings leg: 20 devices gave 0.166 ms with 2 parameters but 0.616 ms with 700 (3.71x).
  - In the same run, 40 devices gave 0.321 ms against 0.319 ms (0.99x).
- **Change:** both songs are open at once. Their timed ticks alternate, with the order swapped each tick, so load falls on both alike. Unchanged: the 3x bound, 80 timed ticks per shape, the medians and the other checks (pumps, no parameter reads, the lane chooser reads).
- **Proof:**
  - **Still catches the fault:** with a per-parameter cost put into each idle pump (temporary, reverted), it fails every time: 4.84x to 4.96x at 700 parameters and 11.85x to 13.14x at 2,000.
  - **Steadier:** under bursty load (8 busy loops on and off at random), both the old and the new version passed 40 of 40. The highest ratio was 1.15x for the old and 1.05x for the new. This load does not reproduce the macOS spell either.
  - The full adi_ui_document_tests passes. mac-probe passed it in 83.39 s.

### 3. `adi_play_render_tests`: SCANNER_READINESS case 16, file lock on hosted Windows

- **Cause:** 19 Dec, run 50527307304, job 155905817896. Removing the private scanner copy failed with "remove: The process cannot access the file because it is being used by another process" (error 32, sharing violation).
  - This is not a product race. `launch` waits for the scanner without a limit and closes every handle before `probe` returns (`src/adi/scan_process.cpp:217-219`).
  - What still holds the new program open is the machine itself, most likely the virus scanner or the indexer.
- **Change:** a test helper, `removeFinishedFile` in `tests/temp_directory.hpp`.
  - It retries only the sharing violation (32) and the lock violation (33), every 50 ms for up to 30 s.
  - Any other error fails at once as before, including the access denial a program that is still running gives. So the proof that the scanner has gone is kept.
  - Case 16 now records the error text in its receipt. The six other places in the same test program that delete the scanner copy use the helper too, because they have the same cause.
- **Not run:** Windows; this host has none. On Linux and macOS the helper is a plain `remove`. adi_play_render_tests passes here.
- **Not changed:** `tests/test_scan_catalogue.cpp:66` deletes its scanner copy the same way, in another test program. No failure of it is on record.

The worktree is clean, and the stress load was stopped.

For win: claude-work/steady-tests at fb12201c7 is ready: three tests made steady, tests only, no product race found. Its Windows half (case 16) can only be proven by a Windows run, such as the pull request's full check.

## 2026-12-20 19:21 UTC · Review: `codex/scope-sweep-check` at `d5bd374ad` (SC-464)

**Verdict: LAND.** No finding. The branch changes tests only.

- **What was run:**
  - Built at `d5bd374ad` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. These pass: adi_ui_shared_spectrum_tests (643 checks), adi_ui_shared_analysis_tests and adi_ui_triggered_scope_tests. The six validators are clean. It merges into main with no conflict.
  - Steadiness: 20 runs with six busy loops on four cores, 20 of 20 pass. The test uses no wall clock: the broker is pumped by hand and the renderer is software.
  - **Not run:** Windows and macOS. The changed lines were read for the known portability faults, and none was found.
- **Does the test catch faults?** Three product faults were put in one at a time, then removed:
  - a sweep that depends on callback size gives 3 failures, all in the new test, and no older check catches it;
  - trace columns drawn at twice their x gives 10 failures;
  - a changed Time slope with the same factory point gives 1 failure, in the new test only.
- **For your judgement, not a finding:** the test records the factory sweep: about 2.3 s per full sweep, 5.4 columns per cycle of a 50 Hz tone. It does not change that speed. Whether this answers the row's "readable speed" complaint is still yours or the director's to judge. The test drives the scope panel at its native size. It does not go through the Analysers page view and its scaling.

For win: review of codex/scope-sweep-check at d5bd374ad: LAND

## 2026-12-20 19:21 UTC · Review: `codex/native-export-check` at `dc8332f98` (SC-506)

**Verdict: LAND.** No finding that holds up. One optional hardening is noted below.

- **What was run:**
  - Built adi_app and adi_ui_document_tests at `dc8332f98` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. Both pass, and so do the four existing Export probes, whose cmake runner this branch changes (20 of 20 each under full load). The six validators are clean. It merges into main with no conflict, and the merged ui.yml still requires exactly five Export tests.
  - **Not run: the new test itself.** It is Windows only, and this host has no Windows. No CI run exists for `dc8332f98`. To check the rest, I made temporary changes: the probe code compiled on Linux, and the native dialog was replaced by setting the destination directly. That walk passes 20 of 20 under load and writes a two-second stereo 24-bit WAV with sound in it. It fails, as it should, when the render is allowed to start before Stop ("Export did not queue Stop before rendering").
  - Nothing a user meets changes. The probe flag is parsed only on Windows. It also needs the headless-probe switches and a fixture project in an export-probe folder next to `ADI_HOME`.
- **Hardening, refuted as a fault:** the driver presses Save once, with a posted BM_CLICK, and never presses again (`tests/native_export_dialog.cpp:28-29, 59-60`). The check that tried to refute this showed the dialog runs modally on the chooser's own thread, so the press is not lost for lack of activation. No failure of the current driver is on record; the stall in the builder's log came before the driver was given its process and desktop filter. If the test ever stalls at "native Save is still open", the fix is about 3 lines: send `WM_COMMAND` for IDOK to the dialog, or keep pressing until the dialog is gone.
- **Information:** the row asked for the real-window script to drive the dialog. This branch uses its own small C++ driver instead, and it clicks only the Save dialog for real. The page's Choose and Export buttons are pressed in code, and there is no audio device.

For win: review of codex/native-export-check at dc8332f98: LAND

## 2026-12-20 19:21 UTC · Review: `codex/window-test-assertions` at `49589ef23`

**Verdict: LAND.** No finding. The branch changes tests only: `tests/test_ui_shell.cpp` and `tests/ui_test_hygiene.hpp`.

- **What was run:**
  - Built adi_ui_shell_tests at `49589ef23` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. It passes, and the six validators are clean. It merges into main with no conflict.
  - Steadiness: 20 runs, two at a time with their own `ADI_HOME`, with four busy loops on four cores. 20 of 20 pass, with 10,880 checks and 0 failures each.
  - **Not run:** Windows. Every new check is Windows only. I read those checks against the vendored framework source:
    - The ignored assertion is matched exactly, at line 482 of the Direct2D window file (the `swap.resize` check in `setSize`). It is ignored only when running as a service.
    - Any other line, or an interactive session, still fails the run. If the framework moves that line, the run fails loudly; the check cannot pass with nothing tested.
  - The new `<windows.h>` include in the hygiene header exposes no fixture header to a clashing Windows macro.
- **Does the new peer check catch the fault?** Yes. I turned the shutdown block on for Linux for a moment and ran it under a virtual display. Before the release, three windows were still open (two dismissed callouts and one menu); after it, none. So without the release, the new "no windows left" check would fail.

For win: review of codex/window-test-assertions at 49589ef23: LAND

## 2026-12-20 19:21 UTC · Review: `codex/rack-chain-info` at `10c03e113` (SC-308, staged 1.41)

**Verdict: LAND AFTER FIXES.** One Medium finding.

- **What was run:**
  - Built at `10c03e113` (base main `0f534e472`) on Linux: GCC, Debug, warnings as errors. These pass: adi_ui_shell_tests (twice), adi_remarks_tests, adi_device_copy_tests, adi_device_presets_tests, adi_snapshot_remarks_tests and adi_ui_document_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS. The changed lines were read for the known portability faults, and none was found.
- **Regression check:** with only the product change reverted (`ui_devices.cpp`), adi_ui_shell_tests fails for the row's reason: "SC-308: a rack chain offers Edit Info Text".
- **Covered and correct:** a plain song offers no Edit Info Text. In a staged song the chain's text commits, reopens and cancels with Escape, and one Undo removes only the note. A track duplicate and a chain delete with Undo keep the note. A plain-origin preset recalled into a staged song invents no note.
- **Finding 1, Medium: a chain saved as a preset loses its Info Text.**
  - Steps, staged 1.41 song:
    1. Make an Audio Effect Rack with a chain called "Bright".
    2. Chain menu > Edit Info Text, type "Keep me", commit. `object_info` now holds the row.
    3. Chain menu > Save Preset….
       - Expected: the 475-byte file holds the text.
       - Seen: the file does not contain "Keep me".
    4. Recall the preset from the Browser into the same song.
       - Expected: both chains carry the note.
       - Seen: only the source chain has it.
  - A second probe gave a child device inside a chain its own note and saved the chain as a preset. The file held neither the chain's note nor the child's. Rack presets go through the same capture code, so they lose both too; that path was read, not run.
  - Why a user meets it now: the chain preset is the only way to take a chain into another song. The device clipboard refuses racks that have chains, and it refuses pastes between projects. ADR-0228 d1 keeps Info Text in presets. SC-308 covers both the chain's Info Text and the chain saved as a preset. Main has the same gap, but there a chain note could be set only by an op. This branch adds the first way to type one, so the user now types a note and loses it silently.
  - Cause:
    - `src/adi/device_presets.cpp:384-391`: `captureChain` never reads `object_info`, for the chain or for its child devices.
    - `device_presets.hpp:42-48`: `preset::RackChain` has no Info Text field.
    - `device_presets.cpp:171-186` and `:268-292`: the chain row is encoded and decoded without one.
    - `src/adi/builtin_insert.cpp:470-484`: `prepareChain` sends no `info.setText` after `chain.create`.
  - Fix, about 30-50 lines plus a test:
    - Add an optional Info Text to the saved chain.
    - Read it, and each child device's, when `object_info` exists.
    - Encode and decode it.
    - Send an `info.setText` (kind chain) only when the destination has `object_info`, so a plain song drops it without a word.
    - Extend browserDevices to check the file and the recalled chain.

For win: review of codex/rack-chain-info at 10c03e113: LAND AFTER FIXES (Finding 1, Medium: chain and rack presets drop chain and child Info Text)

## 2026-12-20 19:21 UTC · Review: `codex/hosted-panel-xy` at `13e98f9e5` (SC-326, staged 1.46)

**Verdict: LAND AFTER FIXES.** One Medium and one Low finding.

- **What was run:**
  - Built at `13e98f9e5` (base main `0f534e472`) on Linux: GCC, Debug, Pd on, warnings as errors.
    - These pass: adi_clap_tests, adi_device_copy_tests, adi_device_presets_tests, adi_track_delete_tests, adi_vst3_key_tests and adi_ui_shell_tests (`--hosted-xy-only`: 52 checks, 0 failures).
    - The neighbouring suites also pass: ui_document, store, ops, ops_schema, device_ops, param_ops, ui_param_capture, mix_parameter_feed, mix_eq_pipeline, ui_eq_pages, library, clap_block_wire, param_automation and history_stored.
  - The six validators are clean. clang 18 with `-Wextra` raises no missing-field-initializer warning on the brace-built `PendingParam`. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
  - The minor 1.46 was reserved by the lead, and your news names it for this row. Note: `codex/midi-destinations` edits the same "1.47 next minor" line in RESERVATIONS.md, so whichever lands second needs a one-line text fix there.
- **Regression checks:** with only `src` reverted, all six suites fail for the row's reason. Examples: CLAP "both plain values arrive in one block", device copy "Undo and Redo restore the previous chooser values", presets "duplicate X-Y axes are refused", VST3 "X-Y moves both controller parameters" (realtime and offline), and the shell's "both choosers assign a default panel…".
- **The required staged/plain transfers, all probed:**
  - Clip copy:
    - staged to plain: the plain song gets no new table;
    - plain to staged: no axes are invented;
    - staged to staged: the axes row is copied.
    - In each case Undo restores the song exactly and Redo works.
  - Track import works both ways, with Undo.
  - Presets:
    - a staged preset loads into a plain song with its two controls and no table;
    - a plain preset loads into a staged song without axes;
    - a rack preset keeps the child's axes.
  - Other paths:
    - replacing the plug-in gives the new device no axes, and Undo brings the old ones back;
    - an updated plug-in that lost an axis's parameter keeps the choice until the missing control is removed, and then only that axis is cleared;
    - a plain 1.24 song shows no X-Y field.
- **Finding 1, Medium: moving the X-Y field while recording with automation armed records no automation.**
  - Steps (probe, reverted):
    1. Staged song, a CLAP plug-in on a track, axes set to two of its parameters.
    2. Arm automation and start Arrangement Record.
    3. Drag the X-Y point through eight steps, then release.
    4. Stop.
  - Expected: Live 12 writes envelopes for both the X and Y parameters, as one recorded edit.
  - Seen:
    - No automation lane is created. The two parameters are left at their last values as a static edit, and the Undo step is "X-Y".
    - A single knob dragged the same way records a lane, with Undo "Record Automation".
  - Cause:
    - `ProjectDocument::parameterPairGestureExpected` (`src/adi/ui/project_document.cpp:4781-4835`) only sends the pair through `uiParameterPairEvent` and `commitPending`. It lacks the recording path that `parameterGesture` has (`:4712-4725`: prepare, write, then suspend or commit the automation pass).
    - VST3 `setParameterPair` runs inside `HostMutationScope`, so the native observer does not catch the change either.
    - Main has the same gap for EQ Eight's band dot. This branch puts the pair path on every hosted plug-in.
  - Fix, about 60-120 lines plus a test: when recording and armed, open one automation pass per axis at Begin, feed both on each Value, and commit both at End as one "Record Automation" step.
- **Finding 2, Low: a preset Hot-Swap in a staged song changes the panel or the X-Y choices, depending on whether the preset carries axes.**
  - Steps (probe, reverted):
    - (a) Set the device's panel to one control. Hot-Swap a preset with no panel and with axes. The user's panel is reset to the default. The same preset without axes leaves the panel alone.
    - (b) Choose axes on a device. Hot-Swap a preset saved in a plain song, whose panel holds both parameters. The X-Y choices are wiped, although both parameters are still on the panel.
    - Undo restores both cases.
  - Expected: as on main, a field the preset lacks leaves the device's setting alone.
  - Cause: `ProjectDocument::appendDevicePreset` (`project_document.cpp:3435-3441`).
    - Axes in the preset always send `params:null`, which means "reset to default".
    - A panel in the preset always sends empty axes, which means "clear both". An empty list cannot tell "none chosen" from "a preset from a plain song".
  - Fix, about 10-20 lines: leave the panel alone when the preset has none. Send axes only when the preset carries a choice, otherwise prune the existing choices against the new panel with the existing prune path.
- **Refuted:** a suspicion that the X-Y field shows for network-hosted plug-ins, where a drag cannot work. The app never creates such a device, because no authorised connection is ever passed (`ui_main.cpp:1485, 2234, 2654`).

For win: review of codex/hosted-panel-xy at 13e98f9e5: LAND AFTER FIXES (Finding 1, Medium: X-Y drag records no automation; Finding 2, Low: preset Hot-Swap changes panel or axes)

## 2026-12-20 14:22 UTC · Review: `codex/record-through-gaps` at `876a870f5` (SC-503, under win's ruling)

**Verdict: LAND.** No finding.

- **What was run:**
  - Built at `876a870f5` (its base is main `0f534e472`) on Linux: GCC, Debug, Pd on, warnings as errors. These pass: adi_audio_recording_tests (288 checks), adi_ui_document_tests, adi_device_tests, adi_wasapi_input_loss_tests, adi_track_recording_tests, adi_recording_commands_tests, adi_slot_recording_tests and adi_automation_recording_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS. The changed lines were read for the known portability faults, and nothing was found. The removed `RecordingFailure::UnmeasuredInputGap` is neither stored nor used anywhere.
- **Regression checks:** with only the product change reverted, five checks fail for the row's reason, because the take is cut at the loss ("The last verified audio ends at take frame 1024"):
  - adi_audio_recording_tests: "both measured and unmeasured input loss leave gaps without cutting the take short", "silence only the flagged physical frames and keep Main resampling exact", and "a flagged block without input counts its engine frames and the same take resumes";
  - `adi_ui_document_tests --refused-block-only`: "the message gives the gap's length and position" and "the same clip holds silence and the later click at its engine frame".
- **Probed beyond the tests** (temporary, reverted). Every case gives one take, sample-exact WAVs and correct gaps:
  - two tracks, one stereo and one mono, with flagged blocks at the start, in the middle (two adjacent blocks merged), per frame, and at the end, two of them with no input buffer at all;
  - loop recording across two flagged blocks;
  - punch-in and punch-out through a flagged callback;
  - MIDI recorded at the same time, which stays at its engine position.
  - The recording callback allocates nothing and does no file I/O.
- **Note, not a finding:** the buffer delivered in the callback that carries the "unmeasured loss" flag is written as silence, and the notice gives that buffer's length as the frames lost ("64 frames of audio lost at take frame 1984…"). Main also dropped that buffer, so this branch loses nothing more, and your ruling says the gap is silence with the existing gap mark. If the notice should not name a length when the length is unknown, that is a small change to the wording in `recordingGapNotice` (`project_document.cpp:5668-5675`).

For win: review of codex/record-through-gaps at 876a870f5: LAND

## 2026-12-20 14:22 UTC · Review: `codex/drum-return-automated-mute` at `2bcc1f724` (SC-295 follow-up)

**Verdict: LAND.** One Low note that a user of a shipped build does not meet.

- **What was run:**
  - Built at `2bcc1f724` (its base is main `cef66b4a3`) on Linux: GCC, Debug, Pd on, warnings as errors. These pass: adi_ui_document_tests (including `--drum-kit-only`, 46 checks), adi_mixer_tests, adi_group_summing_tests, adi_return_send_tap_tests, adi_cue_monitor_tests, adi_session_tests, the three gesture suites, adi_send_automation_tests, adi_automation_tests, adi_freeze_group_tests, adi_link_session_tests, adi_graph_tests, adi_device_ops_tests and adi_ui_shell_tests. The six validators are clean. It merges into main with no conflict.
  - **Not run:** Windows and macOS.
- **Regression checks:** with only the product change reverted, five of the 46 drum-kit checks fail with the leak the earlier report gave (wet peak 0.125593 where 0 is expected): "automated Group mute silences the Drum Return", "Group automation can open a statically muted Group", "an automated mute two Groups up silences the Drum Return", "Solo-in-Place cannot bypass the outer Group's automated mute" and "Solo-in-Place keeps the Return until the outer mute point inside the note".
- **Probed beyond the tests** (temporary, reverted). The wet path always agrees with the dry path through the Group strip:
  - an overridden lane, then Re-Enable Automation;
  - clicking the Group's mute on and off;
  - starting playback in the middle of the song;
  - nested Groups with a static mute and an overridden lane;
  - a loop wrapping from a muted region back into an unmuted note;
  - soloing the Song Return, the muted Group or the outer Group;
  - moving the drum track out of the Group.
- **Low, Windows Debug builds only, not reproduced** (there is no MSVC here):
  - **Cause:** `StripNode::desired()` (`adi_daw/src/adi/engine/mixer.cpp:174`) loops over `lanes->groupMutes` with a range-for on the audio thread. In MSVC Debug, making and destroying vector iterators takes the C runtime's debug lock, even when the vector is empty.
  - The code already avoids exactly this elsewhere: the comment at `mixer.cpp:57`, and commit `846bfa5bc`.
  - Release builds, GCC and clang are not affected, and nothing changes in sound or data.
  - **Fix size:** about 3 lines, to loop by index.

For win: review of codex/drum-return-automated-mute at 2bcc1f724: LAND

## 2026-12-20 13:11 UTC · Review, second look: `codex-work/control-bar` at `8f8688aea` (SC-361, SC-362; staged 1.38 and 1.39)

**Verdict: LAND AFTER FIXES.** Original Finding 2 is cured and guarded. Original Finding 1 is cured with Scale Mode on, but not with Scale Mode off. A new Low finding needs a decision first.

### What was run

- Built at `8f8688aea` (merge-base with main `7ce8acf56`) on Linux: GCC, Debug, JUCE, Pd on, warnings as errors.
- `adi_catalog_tests`, `adi_ui_seams_tests` and `adi_ui_shell_tests` pass (the last includes `controlBarScale` and `timeRulerMenu`). All six `tools/validate_*.py` are clean.
- For each original finding, only that fix's product change was reverted, the guarding test rebuilt and run, and then the source restored.
- The other probes were temporary additions to `tests/test_catalog.cpp` and `tests/test_ui_shell.cpp`, plus a stand-alone program for the Time Ruler. Everything was reverted; the branch is untouched.
- **Not run:** macOS and Windows builds. The changed lines were read for Apple clang `-Wshorten-64-to-32` and MSVC C4456–C4459, and nothing was found. There is no Browser track import at this base, and device presets carry no clips, so the preset and track-import round trips did not apply.

### The two findings of the first verdict (`gemini.md`, 19 December, `dc42a92f6`)

1. **SC-362, Consolidate in a staged 1.39 Set: cured only while Scale Mode is on** (see finding A).
   - With Scale Mode on, two new MIDI clips consolidate. The result keeps C Major (0/major/2741), and Undo, Redo, a second Undo and reopening all keep it.
   - Clips with different scales, or one clip with no scale beside a scaled one, are refused with "Consolidate cannot combine clips with different scales." Neither the register row nor the Live readings say what Live 12 does here, so this is not a finding.
   - Muted, aliased, end-marked and time-signature rows are still refused as before. A plain 1.24 Set is unchanged.
   - **Regression check:** `testSongScale` (`tests/test_catalog.cpp`), "SC-362: Consolidate keeps C Major and Undo restores both clips". With `d295c671b`'s product change reverted it fails ("Consolidate cannot yet combine muted, linked or specially configured clips.", 129 checks, 1 failure).
2. **SC-361, 29.97 Drop Frame: cured.**
   - The ruler and the Status Bar agree at every one of 72,001 points, every 0.1 s up to 2 h. No dropped label is ever shown, and nothing drifts: 600 s reads 00:10:00:00 (was 00:10:00:18) and 3600 s reads 01:00:00:00 (was 01:00:03:18).
   - The 18 December reading's points (00:01:00:02 at 60 s, 00:00:50:00 at 50 s, 00:00:10:20 at 10.667 s) match. 24, 25 and 30 fps match with no drift, and 29.97 NDF matches all eight ruler points of the reading.
   - **Regression check:** `timeRulerFormat` (`tests/test_ui_seams.cpp`). With `798a25308`'s product change reverted it fails: "ruler and status agree across the first drop-frame minute" and "drop-frame time stays aligned at ten minutes and one hour" (713 checks, 2 failures).

### Findings

**A. High · SC-362: with Scale Mode off for the Set, new MIDI clips still cannot be consolidated** (the original Finding 1, behind the Scale switch).
- **Steps:**
  1. In a Set with staged 1.39, turn the Control Bar's Scale off (`project.setScaleMode {enabled:false, root:0, scale:"major"}`).
  2. Make two MIDI clips (`clip.create`) and select both.
  3. Consolidate (Ctrl+J) is greyed out, because `canConsolidateMidi` (`ui_shell.cpp:3905`) asks `prepareMidiConsolidation`, which refuses: "Consolidate cannot yet combine specially configured clips."
  4. The same two clips consolidate in a plain 1.24 Set and with Scale on.
- The same refusal follows Scale turned off on one clip (`clip.setScale` with remember). Any clip made while Scale is off can never be consolidated.
- **Cause:** `clipCreateApply` (`adi_daw/src/adi/ops_catalog.cpp:706-717`) writes `{remember:…}` when Scale Mode is off. `clip_properties::scale` (`clip_property_ops.cpp:392-407`) then stores a `clip_properties` row with every scale column NULL, and the remembered scale goes into `extensions`. The fix in `adi_daw/src/adi/clip_commands.cpp:1602-1607` accepts a `clip_properties` row only when `scale_root` is set, so this ordinary inactive row still counts as special configuration.
- **Fix size:** small. Treat an all-NULL `clip_properties` row like no row, carry the remembered scale when all the sources share it (or drop it), and add a `testSongScale` check consolidating two clips made with Scale off.

**B. Low · SC-362: in a staged 1.39 Set a new MIDI clip stops following the Set's key map** (ADR-0178 key and scale events with their tuning).
- **Steps:**
  1. On a MIDI track run `project.insertKeyEvent {pos:0, scale:{root:2, scale:"minor", mask:1453}}`, then `clip.create`, then `engine::readClipDetails`.
  2. In a plain Set the clip follows the key map: D Minor, not local.
  3. In a staged Set with Scale on, the clip gets a local C Major (from `project_scale_mode`). The key event and any tuning tied to it through `key_map_tunings` no longer reach it, and `clipTuning` (`clip_commands.cpp:698`) stops carrying the tuning when the clip is copied.
  4. The Control Bar shows C Major while the key map says D Minor. With Scale off the clip still follows the key map.
- **Cause:** `clipCreateApply` (`ops_catalog.cpp:706-717`) always writes an active local scale from `project_scale_mode` (`songScale`, `ops_catalog.cpp:429-435`) and never reads `key_map`. `localProperties` (`engine/clip_details.cpp:134-137`) lets a local scale replace the key map's and clears the tuning ("a local Live scale is 12-TET").
- **Fix size:** small to medium, after a decision (question below).

### For the landing

The branch no longer merges cleanly with today's main (`0f534e472`). Six files conflict: `store.cpp`, `ui_clipview.cpp`, `ui_controlbar.cpp`, `ui_look.hpp`, `ui_shell.cpp` and `test_ui_shell.cpp`. Most are side by side. Two need care:
- In `ui_shell.cpp`, main's `kAccessibilityMenu` and the branch's `kTimeRulerMenu` both take the value −4. Keeping both names with one value would open the Time Ruler submenu for Accessibility, so `kTimeRulerMenu` must take −5.
- In `ui_controlbar.cpp`, main's Groove slot sits where the branch puts Scale. Live's order is Groove, Metronome, Quantization, then Scale.

The merge already in the branch (main through #955) was checked and is right.

The builder's later merge patch (`basics/finish-log` `d61e4d0b2`, `control-bar-966.patch`) was read, not applied: I do not push to another seat's branch. It settles both points above: `kTimeRulerMenu = -5`, and Scale is kept beside Groove Amount. It adds `testControlBarPaste` (staged to plain and back). It does not touch finding A, which stays open with or without the patch.

QUESTION FOR WIN: in a staged 1.39 Set, should a new MIDI clip take its scale from the Control Bar's Scale Mode (`project_scale_mode`, as built), or from the key map's event at its position, with that event's tuning (as on main)? No decision covers how the two Set-level scales relate (searched DECIDED.md and DECISIONS.md for Scale Mode, `project_scale_mode` and SC-362; ADR-0178 and ADR-0203 d7 do not say). Finding B waits on this. Finding A does not.

For win: review of codex-work/control-bar at 8f8688aea: LAND AFTER FIXES (A High: Consolidate still refused for clips made with Scale Mode off; B Low: new clips stop following the key map, needs your answer above).
