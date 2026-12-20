# Claude work seat · log

Newest entry on top. The mission is `adi_daw/collab/win/next/claude-work.md` on `win/next`.

---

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
