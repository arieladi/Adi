# SC-520–SC-673 research check

Each row appears once. Branch results below report the last recorded run before work stopped.

## codex/sc-research-1

`44d1e42`. Focused row checks passed. The application built with warnings as errors. A complete UI shell suite pass was not recorded for this commit.

- SC-533 — Passed. Rectangular dither spans one PCM step in each direction at 16 and 24 bit. Tested in adi_wav_file_tests.
- SC-535 — Passed. A fresh Export dialog starts with Triangular dither and respects a saved No Dither choice. Tested in adi_settings_tests and adi_ui_shell_tests (exportPreferences).
- SC-536 — Passed. Render Start and Render Length allow independent bar, beat and sixteenth entry and dragging. Tested across a change from 4/4 to 3/8 in adi_ui_shell_tests (exportTimeParts).
- SC-569 — Passed. A click in an Arrangement lane puts the insert marker on the nearest grid line. Tested on both sides of the beat in adi_ui_shell_tests (splitAndRangeEdits).
- SC-571 — Passed. Time-selection duration and insert time show milliseconds, and off-grid insert positions carry a plus. Tested in adi_ui_shell_tests (selectionDurationAcrossTempo).
- SC-572 — Passed. Off-grid insert markers show both their plus sign and millisecond position. Tested in adi_ui_shell_tests (selectionDurationAcrossTempo).
- SC-581 — Passed. Alt+= and Alt+- resize the selected track or the tracks of all selected clips by 17 pixels. Tested in adi_ui_shell_tests (clipCopyDrag).
- SC-584 — Passed. Tempo drags use whole BPM steps at three pixels per BPM from either part of the field. Tested through the persisted tempo in adi_ui_shell_tests (controlBarAdjustments).
- SC-585 — Passed. A tap interval longer than 1.14 seconds starts a new run, between the measured 1.03- and 1.25-second cases. Tested in adi_ui_seams_tests.
- SC-587 — Passed. Alt+Shift+F switches Follow, and Ctrl/Cmd+Shift+F belongs to Note Editor search. Tested in the shortcut fixtures and adi_ui_shell_tests.
- SC-594 — Passed. The computer MIDI keyboard shows the octave range or velocity after Z/X or C/V. Tested in adi_ui_shell_tests (computerMidiKeyboard).

## codex/sc-research-2

`7497749`. All seven touched suites passed with warnings as errors, including the streaming playback suite on its isolated rerun. The numbered branch also contains a later CI commit with the same file tree. The exact local commit is on `codex/sc-research-2-checkpoint`.

- SC-538 — Passed. Imported clips receive 4 ms fades at both edges. Tested with 192 samples at 48 kHz in adi_material_commands_tests.
- SC-539 — Passed. Both fades retain their 4 ms duration across a tempo change. Tested in adi_material_commands_tests.
- SC-540 — Passed. The fade-in and fade-out use the S curve. Tested in adi_material_commands_tests.
- SC-541 — Passed. Create Fades on Clip Edges writes short curved fades on import. Tested in adi_material_commands_tests.
- SC-542 — Passed. The saved default curve on each imported edge is S-shaped. Tested in adi_material_commands_tests.
- SC-559 — Passed. Beats starts in Ping-Pong mode for prepared and streaming audio. Tested in adi_warp_tests and adi_streaming_warp_rates_tests.
- SC-593 — Passed. Loop-off MIDI crop trims a note crossing the start and preserves its release and velocity. Tested in adi_ui_note_edits_tests.
- SC-597 — Passed. A note on the same key retriggers the imported MIDI note across channels. Tested in adi_smf_tests.
- SC-599 — Passed. A note-off from another channel ends the active imported key. Tested in adi_smf_tests.
- SC-673 — Passed. MIDI clip export writes its track name and effective time signature at tick zero. Tested in adi_smf_tests.

## codex/sc-research-3

`dd0fd95`. Two of three touched suites passed. The UI shell suite reported six failures across group routing, Track Delay and frame allocations. The sample-step assertion for SC-616 failed.

- SC-524 — Implemented. Pan drags write Change "Track Panning" to Undo. Tested in adi_ui_shell_tests (mixerDragLive).
- SC-525 — Implemented. Track Delay edits write Change Value to Undo. Tested in adi_ui_seams_tests and adi_ui_shell_tests.
- SC-526 — Implemented. Changing Audio From writes Change "Routing" to Undo. Tested in adi_ui_shell_tests (externalAudioInputMenus).
- SC-611 — Implemented. Send knobs interpolate between Live's measured travel and dB pairs. Tested in adi_ui_shell_tests (sendKnobs).
- SC-614 — The new Audio To checks for nested and renamed groups passed. The existing group-routing display check in groupTracks still failed.
- SC-616 — Not finished. The millisecond step passed, but the one-sample Up step failed in sendKnobs.
- SC-617 — Implemented. Track Delay drags keep the first pixel stationary and change whole milliseconds at half a millisecond per pixel. Tested in adi_ui_shell_tests (sendKnobs).
- SC-625 — Implemented. A single stereo output pair disables cue switching and restores Solo if the extra pair disappears. Tested in adi_ui_shell_tests (sendKnobs).
- SC-631 — Implemented. Track Delay displays two decimals below 100 ms, one from 100 ms, and none at 1000 ms. Tested in adi_ui_shell_tests (sendKnobs).
- SC-634 — Implemented. Device title help hides latency while Delay Compensation is off. Tested in adi_ui_shell_tests (deviceOutputMeters).
- SC-637 — Implemented. Pan travels from center to either extreme in 63 arrow presses. Tested at 25 and 63 presses in adi_ui_shell_tests (mixerDragLive).

## codex/sc-research-4

`2dbf9cb`. All 14 headless suites passed, as did the separate settings suite. UI verification was partial. The native Save a Copy check for SC-667 failed.

- SC-534 — Implemented. Bounce Track in Place replaces Flatten and produces a named bounced clip plus a separate tail. Coverage with reopening and Undo in adi_freeze_commands_tests, adi_ui_document_tests and adi_ui_shell_tests (trackRenderMenu).
- SC-560 — Implemented. Warping a short sample fits a power-of-two beat span using analyzed tempo or the fallback tempo. Coverage in adi_short_sample_warp_tests and adi_sample_analysis_tests.
- SC-561 — Implemented. Loop Warp estimates tempo from the audio and disregards ACID tempo metadata. Coverage in adi_sample_analysis_tests and adi_short_sample_warp_tests.
- SC-564 — Implemented. Take lanes use Lane, and their recorded clips use the track name. Coverage in adi_recording_commands_tests and adi_ui_document_tests.
- SC-586 — Implemented. With tap-to-start enabled, a bar of taps starts transport on the following beat at the tapped tempo. Coverage in adi_settings_tests and adi_ui_shell_tests (tapTempoPlayback).
- SC-595 — Implemented. A note spanning the loop stays on the same voice at wrap, then Stop sends Note Off and All Notes Off. Coverage in adi_midi_clips_tests.
- SC-603 — Implemented. Shifter reports half the Pitch window as latency for compensation under ADR-0283 d13. Coverage in adi_shifter_tests and adi_shifter_pd_tests.
- SC-604 — Implemented. Hybrid Reverb reports zero latency and delivers the direct signal without delay. Coverage in adi_hybrid_reverb_tests and adi_hybrid_reverb_pd_tests.
- SC-605 — Implemented. Utility disables Width and Bass Mono while Mono is on. Coverage in adi_ui_shell_tests (foldedBuiltinCardLook).
- SC-606 — Implemented. A flat Hi-Quality EQ Eight passes samples unchanged. Coverage in adi_eq_eight_tests and adi_pd_zero_delay_tests.
- SC-667 — Not finished. Only the native regression was added. Accepting the suggested filename still fails to create the sibling copy in adi_ui_save_copy_tests.

## codex/sc-research-5

`d0d2583`. Four of five touched suites passed. The UI shell suite reported one failure in the SC-658 status readout.

- SC-583 — Implemented. Interface zoom steps by one percent between 50 and 500 percent, and the Status Bar briefly shows the new zoom. Tested in adi_settings_tests and adi_ui_shell_tests.
- SC-588 — Implemented. Scrolling during playback darkens Follow until playback following resumes. Tested in adi_ui_shell_tests.
- SC-600 — Implemented. The scale root menu and its selected value show both enharmonic spellings for black keys. Tested in adi_ui_shell_tests (clipViewTools).
- SC-601 — Implemented. Frozen clips tint Clip View controls and the editor blue. Thawing restores their colours. Tested in adi_ui_shell_tests (clipViewTools).
- SC-655 — Implemented. The main window scales its minimum dimensions with interface zoom and caps them at the available display size. Tested in adi_ui_shell_tests.
- SC-657 — Implemented. Hovering volume, pan, a send or preview volume shows the control name and current value in the Status Bar. Tested in adi_ui_shell_tests (sendKnobs).
- SC-658 — Not finished. The device readout was implemented, but the name and latency assertion failed in deviceOutputMeters.
- SC-659 — Implemented. Time signature changes show the outlined five-pixel red plus in the Control Bar. Tested in adi_ui_shell_tests (groupTracks).
- SC-666 — Implemented. Settings centres on the main window each time it opens, retaining the saved size after relaunch. Tested in adi_ui_shell_tests (windowPlaces) under Xvfb.
- SC-671 — Implemented. Multi-track MIDI imports use each track’s name and place parts on successive existing MIDI tracks, skipping metadata-only tracks. Tested in adi_smf_tests and adi_ui_shell_tests (midiFileDrop).
- SC-672 — Implemented. An unnamed MIDI track imports as Track 0 and its clip covers the last note’s bar using the destination meter. Tested in adi_smf_tests and adi_ui_shell_tests (midiFileDrop).

## codex/sc-research-6

`93b922f`. Six of seven touched suites passed. The UI shell suite reported one failure in the existing coarse tempo-drag check.

- SC-520 — Implemented. Send drags name the destination return in Undo. Tested in adi_ui_seams_tests and adi_ui_shell_tests.
- SC-527 — Implemented. Dragging a clip writes Drop Clip(s), and inserting or moving warp markers writes the corresponding Warp Marker(s) label. Tested in adi_warp_actions_tests and adi_ui_shell_tests.
- SC-529 — Implemented. Track and device renames use their quoted names in Undo, and clip renames use Change Value. Tested in adi_ui_document_tests and adi_ui_shell_tests.
- SC-530 — Implemented. Control Bar tempo drags and numerator edits name Song Tempo and Time Signature Numerator in Undo. Tested in adi_ui_seams_tests and adi_ui_shell_tests (controlBarAdjustments).
- SC-531 — Implemented. Copying a take or part of a take to the main lane writes Copy Selection to Main Lane. Tested in adi_clip_edit_tests and adi_edit_plan_tests.
- SC-568 — Implemented. Default track names follow their sample or instrument, including after moving material or reopening the set. Tested in adi_project_view_tests and adi_ui_document_tests.
- SC-620 — Implemented. Insert Return Track inserts directly after the selected return and selects the new return. Tested in adi_ui_seams_tests and adi_ui_shell_tests (firstSendDragHeard).
- SC-649 — Implemented. VST3 and CLAP defaults restore the configured panel controls while leaving the factory patch in place. Tested with new and legacy defaults in adi_ui_document_tests.
- SC-653 — Implemented. A new editor opens seven pixels right and twelve down from the previous open editor. Tested in adi_ui_shell_tests (pluginWindows).
- SC-654 — Implemented. Editor titles show the plug-in followed by its track and update on a rename. Tested in adi_ui_shell_tests (pluginWindows).

## codex/sc-research-7

`a3f0893`. The warnings-as-errors build passed. The UI shell run for generating reference images reported two failures in short Mixer layouts. An ordinary full-suite pass was not recorded.

- SC-521 — Implemented. Undo History opens at the right of the main window and closes with its x. Coverage in adi_ui_shell_tests (undoHistoryWindow).
- SC-574 — Implemented. Arrangement Select All rounds the clip range outward to the current grid. Coverage on one- and two-bar grids in adi_ui_shell_tests (audioDrop).
- SC-638 — Implemented. A meter warms from green through yellow and orange over its upper 15 dB. Coverage with rendered pixels in adi_ui_shell_tests.
- SC-639 — Implemented. Restarting playback clears held peaks, and clicking the peak clears it and selects the track. Coverage in adi_ui_shell_tests.
- SC-640 — Implemented. The bright meter bar rises over 200 ms and reaches a steady sine's peak, with a dim peak region above RMS. Coverage with level steps and rendered pixels in adi_ui_shell_tests.
- SC-641 — Implemented. Levels fall 20 dB per second. Peak lines hold for two seconds and then fall 75 dB per second. Coverage with a controlled clock in adi_ui_shell_tests.
- SC-642 — Implemented. Meter and fader use equal six-dB heights through −30 dB and compress the lower taper. Coverage with fader round trips in adi_ui_shell_tests.
- SC-643 — Implemented. The Mixer opens at 323 px, stops at 260 px and resizes in 18 px steps. Coverage in adi_ui_shell_tests and adi_ui_window_state_tests.
- SC-644 — Implemented. Over-zero peaks light a red segment and display their positive value in orange. Coverage with rendered pixels in adi_ui_shell_tests.
- SC-646 — Implemented. Stereo meters draw two six-pixel channels with a one-pixel gap and an overload segment. Coverage with rendered pixels in adi_ui_shell_tests.
- SC-647 — Implemented. The numeric fader field appears at 342 px. Coverage at 341 and 342 px in adi_ui_shell_tests.

## codex/sc-research-8

`c8b5e55`. The full UI shell suite passed with warnings as errors.

- SC-576 — Passed. A single file drag shows the snapped insert position. A multi-file drag shows the separate-track modifier on an orange Status Bar. Tested in audioDrop.
- SC-613 — Passed. Ctrl/Cmd+Alt+S and Ctrl/Cmd+Alt+I follow the visible Mixer or Arrangement controls. Tested in sendKnobs.
- SC-621 — Passed. Soloing a track with Solo in Place off greys the inaudible return activators. Tested in adi_ui_shell_tests.
- SC-626 — Passed. Arrangement Track Controls lists In/Out, Volume, Track Options and Return Tracks. Tested in the View menu checks in adi_ui_shell_tests.
- SC-627 — Passed. Arrangement send boxes stay visible when Mixer Sends is off. Tested in sendKnobs.
- SC-632 — Passed. Choosing Sends from View > Mixer Controls opens the Mixer. Tested in sendKnobs.
- SC-633 — Passed. Hovering mixer controls and routing fields shows their Live titles in Info View. Tested in sendKnobs.
- SC-636 — Passed. Post lights yellow and Pre lights cyan when the return switch is clicked. Tested in adi_ui_shell_tests.

## codex/sc-research-9

`bb69daa`. Focused checks ran. The plain drag onto a return is unfinished, and the count-in and CPU feedback rerun crashed. A full branch suite result was not recorded.

- SC-573 — Time-signature markers offer Select, Loop and Delete All with the corresponding marker edits. All eight researchSignatureMenu checks passed.
- SC-575 — Not finished. A plain clip drag onto a return still fails the track, selection and Undo check in researchReturnClipMove. The other six checks in that fixture passed.
- SC-582 — The metronome offers Classic, Click and Wood and all ten Live rhythms. All 74 checks in adi_metronome_clicks_tests passed.
- SC-589 — Settings Tab and Shift+Tab wrap or stop at the page chooser according to the navigation preference. The focused settingsInfoView run passed on branch 10.
- SC-591 — Implemented the teal count-in field, dark blue digits and pulsing Play button. The controlBarFeedback rerun crashed before confirming the fix.
- SC-608 — Loading a device from the Browser shows the actual saved or factory default preset name in the Status Bar. Five focused Browser checks passed.
- SC-650 — Escape leaves the plug-in editor open from either the editor or the main window. The focused pluginWindows run passed on branch 10.
- SC-665 — Restore Don’t Show Again Warnings restores the import warning and preserves other settings. All four researchRestoreWarnings checks passed.
- SC-669 — Implemented the saved, default-off CPU overload warning and the Audio Engine On and Configure Audio menu entries. The controlBarFeedback rerun crashed before confirming the fix.

## codex/sc-research-10

`519b9e0`. This is the separate Settings navigation and plug-in Escape branch. Its 72 focused checks passed. Both changes also appear on branch 9, where SC-589 and SC-650 are listed.

## Skipped or deferred

- SC-522 — Skipped. The history label follows Save As in the reserved save path. Test not run.
- SC-523 — Skipped. The combined Undo label row includes automation breakpoint gestures. Test not run.
- SC-528 — Skipped. Automation Undo labels. Test not run.
- SC-532 — Deferred (>100 product lines estimated). The renderer accepts one whole track or time span. Bouncing picked clips needs isolation across tracks and gaps plus partial-clip source edits. Test not run.
- SC-537 — Deferred (>100 product lines estimated). Applying the preference to every new edge requires carrying it through recording, split and replacement edits, preserving outer fade handles and restoring default fades on Delete. Test not run.
- SC-543 — Skipped. Session automation recorded into the Arrangement. Test not run.
- SC-544 — Skipped. Overridden Arrangement envelopes. Test not run.
- SC-545 — Skipped. Deleting automation breakpoints with Lock Envelopes off. Test not run.
- SC-546 — Skipped. Recording control movements as automation breakpoints. Test not run.
- SC-547 — Skipped. Main automation chooser lanes. Test not run.
- SC-548 — Skipped. Application-wide Automation Arm. Test not run.
- SC-549 — Skipped. Session clip automation overrides. Test not run.
- SC-550 — Skipped. Freehand automation curves. Test not run.
- SC-551 — Skipped. Fine automation breakpoint dragging. Test not run.
- SC-552 — Skipped. Stretching a range of automation. Test not run.
- SC-553 — Skipped. Automation device and lane chooser. Test not run.
- SC-554 — Skipped. Automation and override indicators. Test not run.
- SC-555 — Skipped. Automation control context menu and lanes. Test not run.
- SC-556 — Skipped. Duplicate Time with Lock Envelopes on. Test not run.
- SC-557 — Skipped. Automation override indicator. Test not run.
- SC-558 — Skipped. Automated knob indicators. Test not run.
- SC-562 — Deferred (>100 product lines estimated). Existing files constrain Record Quantize to straight divisions, and recording snaps to one interval. Mixed straight/triplet choices need a schema migration and a two-grid quantizer. Test not run.
- SC-563 — Deferred (>100 product lines estimated). Arrangement and Session recording need pre-start note identities, source ports and velocities across count-in, punch and late releases. Test not run.
- SC-565 — Deferred (>100 product lines). Held note IDs must survive pass changes, and overdub must retain the full main note while committing trimmed take notes with controller data and per-pass Undo. Test not run.
- SC-566 — Skipped. Select All includes automation breakpoints. Test not run.
- SC-567 — Deferred (110–150 product lines estimated). Reversible conversion needs a track-kind operation, emptiness checks for clips, takes, Session slots and devices, and atomic MIDI, audio and multi-clip drop paths. Test not run.
- SC-570 — Skipped. Select All includes automation breakpoints. Test not run.
- SC-577 — Deferred pending a Live reading. The register records the grid divisions at five zoom steps but leaves the corresponding zoom positions for comparison in Live. Test not run.
- SC-578 — Deferred pending a Live reading. Live disables triplets at one and two bars. Its manual describes eighth-note triplets, but the adaptive-grid cutoff between them remains unmeasured. Test not run.
- SC-579 — Deferred (>100 product lines estimated). A working Ctrl+B depends on the selection-aware bounce in SC-532. Paste Bounced Audio has no command producer yet. Test not run.
- SC-580 — Skipped. Select All with a single automation breakpoint. Test not run.
- SC-590 — Deferred (>100 product lines estimated). The three locator buttons, track titles and input choosers lack individual keyboard focus targets. Forward and reverse traversal must follow the selected track and visible controls. Test not run.
- SC-592 — Deferred (>100 product lines). The Control Bar has no Session View selector or separate Sample Rate field. Supplying the missing Session workspace exceeds the cap. Test not run.
- SC-596 — Skipped. Adding channel pressure to MIDI clip envelope lanes overlaps the lane work. Test not run.
- SC-598 — Skipped. Cropping MIDI controller envelopes requires editing their breakpoints. Test not run.
- SC-602 — Deferred. Live shows three collection colors, but the register calls for a reading of which three it picks. Test not run.
- SC-607 — Deferred. Preserving existing Utility channel modes and saved sweeps needs a migration across presets, project parameters and automation. Test not run.
- SC-609 — Deferred. ADR-0283 d14 leaves Warp off on load. The short/long threshold for choosing one-shot or loop still needs the Live reading specified in the register. Test not run.
- SC-610 — Skipped. New-project track recording defaults also go through the reserved store.cpp. Test not run.
- SC-612 — Skipped. Generated return letters and user-entered prefixes share the saved track name. Preserving an authored prefix after deletion or reorder needs a migration in the reserved store.cpp. Test not run.
- SC-615 — Deferred (>100 product lines estimated). Per-track hardware destinations are ignored by the graph, and Main loses its right channel on a mono device. Both the physical bus and the stereo-to-mono mix are required. Test not run.
- SC-618 — Skipped. Opening a new automation lane from a mixer control. Test not run.
- SC-619 — Skipped. The one-block return feedback path from ADR-0283 d16 needs the reserved mixer.cpp. Test not run.
- SC-622 — Skipped. The inactive group’s meter requires the signal before gain in the reserved mixer.cpp. Test not run.
- SC-623 — Skipped. Main’s Edit Info Text needs the RE-03 property and a migration in the reserved store.cpp. The existing command only edits locator notes. Test not run.
- SC-624 — Deferred (>100 product lines estimated). Main and Cue need saved output width, active mono channel choices and stereo-to-mono rendering for reference audio, click and preview. Test not run.
- SC-628 — Deferred (>100 product lines estimated). Ext. Out needs per-track hardware buses, channel mapping and saved routing. ADR-0283 d11 removes No Output when the chooser is complete. Test not run.
- SC-629 — Deferred (>100 product lines estimated). Same single-output requirement as SC-624. Adding menu entries alone would lose the right channel and leave Cue preview on a stereo pair. Test not run.
- SC-630 — Deferred pending a Live reading. A uniform 78-step sweep would put the twentieth press above the measured −35 dB quarter-travel point. Live measured about −50 dB there. The intermediate keyboard increments remain unknown. Test not run.
- SC-635 — Skipped. A manually named return and an automatically named return can save identical text. Preserving the distinction across device edits and Undo needs a migration in the reserved store.cpp. Test not run.
- SC-645 — Deferred (105–135 product lines estimated). Clip and live-input MIDI take separate paths. Bare armed tracks need controller and pressure activity, note retriggers and dot decay in both meter layouts. Test not run.
- SC-648 — Deferred pending Live measurements. The label sets are recorded, but only the transition near 324 px has a measured height. The activation heights for 12, 36, 30, 42 and 54 dB are missing. Test not run.
- SC-651 — Deferred (110–135 product lines estimated). The parallel scanner publishes counts. Naming its active plug-ins, canceling queued refreshes and synchronizing Settings controls requires changes across scan progress and the UI. Test not run.
- SC-652 — Skipped. Removing plug-in controls with automation data. Test not run.
- SC-656 — Skipped. Automated control and override indicators. Test not run.
- SC-660 — Skipped. The register gives no behavior or acceptance criterion. Test not run.
- SC-661 — Skipped. The register gives no behavior or acceptance criterion. Test not run.
- SC-662 — Skipped. ADR-0283 d12 requires further color samples in Live before changing the selection rule. Test not run.
- SC-663 — Skipped. Automation marks on mixer controls. Test not run.
- SC-664 — Deferred (>100 product lines estimated). A working GPU switch requires renderer support on the main, Settings and detached windows. Multiple-instance policy must also read its setting before the application starts. Test not run.
- SC-668 — Deferred (>100 product lines estimated). Device defaults exist, but track templates have no persisted preset or insertion path. Project-local lookup alone would leave the track behavior missing. Test not run.
- SC-670 — Skipped. Clamping the persisted MIDI port delay needs the reserved settings/store.cpp. Test not run.

## Finished by the Claude work seat (10 December)

- SC-575 — Passed, on `codex/sc-research-9` @ `bd3a24d75`. The product already did it: a plain move onto a return lands on a new audio track, selects the clip and undoes in one step. The fixture took the clip's title position once, and the first refused drag scrolls the lanes, so later presses missed the clip. Each drag now finds it again (`544666383`, test only). The branch's full suite also showed SC-608 leaving an earlier status standing after a load with no device to name (adi_ui_mix_functions_tests); that case clears it again (`bd3a24d75`, 9 product lines). Full headless suite 374 of 377 (check 6b without Pd, the root-only read-only save probe, and — before `bd3a24d75` — the mix functions check); adi_ui_shell_tests 7370 checks, only the two root-only projects-folder lines; the count-in and CPU feedback checks (SC-591, SC-669) ran without the crash. **For win: `codex/sc-research-9` is ready.**
- SC-616 — Passed, on `codex/sc-research-3` @ `17f3e4e79`. The product already stepped one sample in sample units: the test's click on the ms/smp box carried no mouse button, which the strip ignores, so the unit never switched (test only). The branch's other failures were its own: SC-616's two sample nudges were left on the Undo list, so a later "undo the 10 ms" missed (test); SC-614 names a grouped track's group, and groupTracks still expected the fixed word "Group" (test); and the new Track Delay text was rewritten in every frame, which broke the three zero-allocation checks (`538a2963a`, 4 product lines: rewrite it only on a change of unit). Full headless suite 375 of 377 (check 6b without Pd, the root-only read-only save probe); adi_ui_shell_tests 7386 checks, only the two root-only projects-folder lines. **For win: `codex/sc-research-3` is ready.**
- SC-658 — Passed, on `codex/sc-research-5` @ `27cb6ab8c`. The product already showed "<name> --- Latency: N samples (M ms)" when a device is selected: the test's click on the device title carried no mouse button, so nothing was selected (test only). Full headless suite 375 of 377 (check 6b without Pd, the root-only read-only save probe); adi_ui_shell_tests 7340 checks, only the two root-only projects-folder lines. **For win: `codex/sc-research-5` is ready.**
- SC-667 — Passed, on `codex/sc-research-4` @ `60b6fa4b2`. Save a Copy's chooser offered the song's own file name; it now suggests "<name> Copy.adi" beside the song, so Enter makes the copy and the song stays open (`db5f907e7`, one expression in the Save a Copy handler of ui_main.cpp, not the Quit or Save As code). adi_ui_save_copy_tests failed before at "did not create Song.v1 Copy.adi" and passes after; it watches window pixels, so it needs a screen the window fits on (on xvfb-run's default screen it cannot see the chooser), and the UI workflow now runs it beside the read-only save probe under a 1600x1000x24 screen. The branch's full suite also showed adi_link_playback_tests still expecting the release and re-strike at each loop wrap that SC-595 (this branch) takes away; it now expects the held note to keep sounding (test only). Full headless suite 375 of 377 (check 6b without Pd, the root-only read-only save probe); adi_ui_shell_tests 7336 checks, only the two root-only projects-folder lines. **For win: `codex/sc-research-4` is ready.**

## Gemini's review of the Codex branches (`gemini/log` @ `4dcf85e8`), its findings fixed (11 December)

- `codex/sc-research-1` @ `a56f4b566` — the arrangement and devices reference pictures failed: their last time selection was pressed past halfway to the next grid line, and SC-569's nearest-line snap moved its start 18 px. The press is made nearer the line the pictures start on; the pictures stand (test only). Before: "FAIL arrangement", "FAIL devices"; after: adi_ui_shell_tests 7339 checks, only the two root-only projects-folder lines; all six validators pass. **For win: `codex/sc-research-1` is ready.**
- `codex/sc-research-6` @ `d7656ec82` — the coarse tempo drag check still expected "Change Tempo"; SC-530 names it Change "Song Tempo" (test only). adi_ui_shell_tests 7325 checks, only the two root-only projects-folder lines; all six validators pass. **For win: `codex/sc-research-6` is ready.**
- `codex/sc-research-7` @ `cbebd4e96` — a real fault: the bright meter bar was drawn at RMS x sqrt 2 unclamped, so on a squarer wave it rose past the peak and into the overload area without clipping; it now stops at the peak (`954fc02e7`, 1 product line; test: a 0.9 square wave lights nothing above its peak, failed before). The two short-strip checks resized the Mixer View to 200 px, which SC-643 holds at 260 px; each now checks the stop and a strip 60 px shorter. The mixer and mixer-view pictures are written again for the 323 px Mixer View and warmed meter; no other picture changed (`cbebd4e96`). Full headless suite 375 of 377 (check 6b without Pd, the root-only read-only save probe); adi_ui_shell_tests 7337 checks, only the two root-only projects-folder lines; all six validators pass. **For win: `codex/sc-research-7` is ready.**
- `codex/sc-research-8` @ `52adcb575` — a real fault: a return's Pre switch is lit cyan, but its word took the pale text of an unlit button (about 1.5:1); a return's switch now takes the lit ink in both states (1 product line; test: Pre's picture has dark ink and no pale text, failed before). Full headless suite 375 of 377 (check 6b without Pd, the root-only read-only save probe); adi_ui_shell_tests 7337 checks, only the two root-only projects-folder lines. **For win: `codex/sc-research-8` is ready.**
- `codex/sc-research-9` @ `78818b5f3` — SC-608: a load with no device to name cleared the Status Bar and with it a placeholder plug-in's own reason; now only an older message is cleared (`2db29354d`, 2 product lines; test in adi_ui_mix_functions_tests, failed before). Under ADI_WITH_PD browserDevices still failed: its project had no device loader, so Auto Filter loaded as a placeholder and named no preset; the fixture now opens with the built-in loader and attaches its document, as the application does, and its two placeholder checks expect that loader's reason (`78818b5f3`, test only). SC-650: the Escape check's `[P:7.5-floating#13]` tag is back, and parity row 13 now says what SC-650 built (Esc leaves a plug-in's window open); validate_parity.py is clean. With Pd on, the full headless suite passes 400 of 401 (only the root-only read-only save probe; check 6b passes); all six validators pass. Supersedes `codex/sc-research-10`, which carries the same two rows and is dropped. **For win: `codex/sc-research-9` is ready.**
- `codex/sc-research-4` @ `4ab388309` — the UI workflow's save step now installs imagemagick, which the Save a Copy probe needs for its window pixels (`364ba7e9e`). Its first run then showed the macOS build stopping on this branch's SC-534 code: clang's -Wimplicit-int-float-conversion rejects the int64 sample rate mixed into long double arithmetic in freeze_commands.cpp (macOS's long double cannot hold every int64; Linux hides it); the rate is cast explicitly (`4ab388309`, 2 lines). UI workflow run 48801691456 at `4ab388309`: Ubuntu (both save probes pass), macOS and Windows green. **For win: `codex/sc-research-4` is ready.**

## Step 2: rows skipped only while another seat changed their files (`claude/sc-research-11`, from main `81542ae39`, after #886)

- SC-619 — Done (`8c4096823`). Two returns may feed each other, one audio block a pass (ADR-0283 d16; Live's comes one sample a pass): the planner plans the row that closes the ring as a feedback edge, as a return's loop into itself already is, and its loop walk no longer follows feedback edges; the engine already played any feedback edge (plan.cpp, 9 product lines and two comments). Tests: adi_plan_tests and adi_mixer_tests' new testTheReturnRing (each pass a block later, trip 512, blocks of 512, 64 and 100) failed before; the older check that pinned the refusal now checks that the ring plays.
- SC-522 — Done (`d5013ae86`). After Save As, or a new song's first save, the Undo History's last row names the file the project is now saved as; its verb stays (ui_history, ui_main.cpp, 11 product lines). Test (undoHistoryWindow) failed before; the two calls in ui_main.cpp have no headless seam, and adi_app builds with them.
- SC-622 — Waits for #891: its grey meter for a switched-off group needs ui_mixer.cpp, which #891 changes (plan: about 45 product lines in mixer.hpp/.cpp and ui_mixer.cpp).
- SC-610, SC-612, SC-623, SC-635, SC-670 — Wait for #884 (store.cpp).
- Branch: with Pd on, the full headless suite passes 400 of 401 (only the root-only read-only save probe); adi_ui_shell_tests 7418 checks, only the two root-only projects-folder lines; all six validators pass. **For win: `claude/sc-research-11` is ready (SC-619, SC-522).**

## Rows deferred for size, built one per branch (`claude/sc-big-<row>`, from the newest main)

### SC-563 — plan
- Live: a note already held when recording starts is kept, placed at the clip's start with the part held after it; notes released before the start are dropped.
- ADI: every note-on before the take is dropped (no capture before Record; `midi_input_capture.cpp:189` drops what is scheduled before the start; `project_document.cpp:242` drops an unmonitored note-on played before it), so its later release finds nothing and the note is lost.
- Change: `live_midi_input` keeps a fixed table of held input notes (128, no allocation on the audio thread, cleared on an input epoch change) and seeds them into the capture at the take's first frame; `midi_input_capture` gains the seed; `project_document.cpp` clamps such a note to the clip start and drops one released before the start.
- Files: `live_midi_input.{hpp,cpp}`, `midi_input_capture.{hpp,cpp}`, `ui/project_document.cpp`; tests in `test_midi_clips.cpp`, `test_ui_document.cpp`. No schema change; no open PR touches these files.
- Expected size: about 75 product lines (60-90). Session View slot recording is not built, so only the Arrangement is in scope.
- Risk: the real-time MIDI input path every played note takes (no allocation; event order at frame 0; a lost release must not plant a stale note in the next take). Monitoring, Capture MIDI and audio takes are untouched. SC-565 edits the same owner code; whichever lands second merges by hand.
- SC-563 — Done, on `claude/sc-big-563` @ `fc8acb845` (from main `565325618`). **Planned about 75 product lines; final 71** (68 added, 3 removed, against main). A key held when Record starts the take is recorded at the clip's start with its velocity, and lasts to its release; a key released before the start is dropped. The live MIDI input keeps a fixed table of held keys (128, no allocation on the audio thread, cleared on an input epoch change) and seeds them into the capture at the take's first frame (`0e7083d99`); the owner drops a held note whose release was played before the take's first sample, whatever order the packets come in (`fc8acb845`, after an independent review found two ways a key released just before the start became a 1-tick note). A take that waited for Punch-In does not seed held keys (whether Live keeps a key held through a punch-in is not measured; Record started at or past the punch-in does seed them). Tests failed first: adi_midi_clips_tests (midiCaptureKeepsANoteHeldAtTheStart), adi_ui_document_tests (arrangementMidiRecordHeldNote, five keys incl. a bend), adi_audio_recording_tests (punchInKeepsHeldKeysOnlyAtRecord); three older capture checks that never released their keys now release them. Full headless suite with Pd: every test passes except the root-only read-only save probe; all six validators pass; UI workflow run 48949924479 (MSVC `/W4 /WX`, macOS, Ubuntu) green. **For win: `claude/sc-big-563` is ready.**
- SC-622 — Done, on `claude/sc-research-12` @ `6d83c9da3` (from main `34dc3f7ae`, after #891). A group switched off with its activator still meters, in grey (`look::mutedClip`), the level its tracks would give at its fader and pan, and its peak box reads, as in Live; plain tracks, returns and solo-silenced strips still read nothing. The audio is unchanged: the would-be level is measured inside the gain loop on its control grid, with no extra pow or sin per block. The control API, the stack row meter and the channel browser go on reading a switched-off group as silent, so the post-fader contract holds (81 product lines in mixer, ui_mixer, telemetry; `03f326b1d`, then `6d83c9da3` after an independent review confirmed five defects). Tests failed first: adi_strip_meter_tests (groupOff), adi_control_mcp_tests, adi_ui_shell_tests. Full headless suite with Pd: every test passes except the root-only read-only save probe; all six validators pass. **For win: `claude/sc-research-12` is ready.**

### SC-651 — plan
- Live: during a plug-in Rescan, Settings shows a spinner and a Cancel button and greys the other Plug-Ins controls; the Status Bar names the plug-in being scanned ("Scanning plug-ins (2/5): VST3: name").
- ADI: Rescan only writes a help line; the scan cannot be stopped from the window; the status counts files without naming them (`pluginScanStatus`, `plugin_scan.hpp`); nothing publishes which file is being probed.
- Change: the scanner publishes the name of the next file it probes (after its count, so name and count agree); the loader and the catalogue carry it with its format; the Status Bar's line names it; the catalogue gains a user Cancel (not the quit path: a later Rescan still runs, no queued refresh follows); Settings swaps Rescan for Cancel and a small spinner and greys the page's other controls while a scan runs, kept across page changes and search.
- Files: `plugin_scanner.hpp`, `scan_batch.hpp`, `vst3_host.cpp`, `clap_host.cpp`, `juce_device_loader.{hpp,cpp}`, `ui/plugin_scan.hpp`, `ui_main.cpp`, `ui_settings.{hpp,cpp}`; tests in `test_ui_shell.cpp`, `scanner_discovery.hpp`. No schema or op change; no open PR touches these files.
- Expected size: about 135 product lines.
- Risk: one new piece of cross-thread state (a guarded name the scan worker writes and the message thread reads); the Browser's Plug-Ins heading shares the status line, so it keeps today's wording and only the Status Bar names the file; the spinner's timer stops when hidden. The name is the file or bundle stem (the plug-in's own name is not known before its probe), and the count restarts for the CLAP pass.
- SC-651 — Done, on `claude/sc-big-651` @ `0b81c8ace` (from main `5bc679c71`). **Planned about 135 product lines; final 210 changed (183 added, 27 removed)**, over the plan. The first build was 180 (the Settings greying had to be re-applied on every page change and search, and the catalogue's user Cancel had to override its internal quiet cancel and stop a stale job's re-run); an independent review then confirmed four defects whose fixes added the rest: choosing Plug-Ins in the Browser during a scan stopped the Status Bar's line updating, a noexcept read could now throw, the scanned name and its count could be read out of step, and the spinner's timer kept running with the Settings window closed. During a Rescan, Settings now shows a spinner and Cancel in Rescan's place and greys the Plug-Ins page; Cancel stops the scan (a later Rescan still runs); the Status Bar says "Scanning plug-ins (N/M): VST3: name", the name being the file's stem (a plug-in's own name is not known before its probe); the Browser's heading keeps its wording. Tests failed first in adi_ui_shell_tests (the catalogue fixture, four cancel cases, settingsPluginScan) and adi_play_render_tests (progress names the held candidate). Full headless suite with Pd: every test passes except the root-only read-only save probe and adi_ui_shell_tests' run-wide "no JUCE assertion" check (see the correction of 13 December below: that came from this machine's stale JUCE, not from main); all six validators pass. **For win: `claude/sc-big-651` is ready.**

### SC-668 — plan
- Live: a Defaults folder kept in a song's own folder gives that song its own device and track defaults, ahead of the User Library's; Save as Default still writes to the User Library.
- ADI: `ProjectDocument::finishInsert` reads a device default only from the User Library (`preset::readDefault(library, identity)`), and only when a library is set; a song's own Defaults folder is ignored. Track defaults do not exist at all (Save as Default Audio/MIDI Track is SC-281, P2, not built).
- Change (device half): `finishInsert` looks in `<song folder>/Defaults` first (skipped for a song with no folder), then the User Library; the first default found is used as today. Writes stay with the User Library. The layout inside the song's Defaults folder is ADI's own (`Defaults/Devices/<key>`, as in the User Library), not Live's category folders.
- Track half: needs SC-281's reader, which must look in the song folder first; this row records that and leaves it to SC-281 (a dropped sample's instrument default goes through another path, `sample_slots.cpp`, and is SC-281's too).
- Files: `ui/project_document.cpp`, the comment in `device_presets.hpp`; test in `test_ui_document.cpp` (deviceDefaultPresets). No schema change; no open PR touches these files. `codex/sc-research-6` (SC-649) edits the same lines and is not on main: whichever lands second merges by hand.
- Expected size: about 15 product lines. Risk: one extra file check per device insert; a stray `Defaults` file in a song's folder is refused with the same message as in the User Library.
- SC-668 — Device half done, on `claude/sc-big-668` @ `a83c0250e` (from main `cd33b55ed`). **Planned about 15 product lines; final 25 changed (16 added, 9 removed).** A Defaults folder in the song's own folder now gives that song its own device defaults ahead of the User Library's (a song with no folder skips it); Save as Default still writes to the User Library. Test (adi_ui_document_tests, songFolderDevicePresets): the song's own default comes first and applies with no library set (both failed before); with it removed the library's applies again. The track half waits for SC-281 (Save as Default track templates, not built), whose reader must take the same order; a dropped sample's instrument default (`sample_slots.cpp`) is SC-281's too. `codex/sc-research-6` (SC-649) edits the same lines: whichever lands second merges by hand. Full headless suite with Pd: every test passes except the root-only read-only save probe and the window suite's run-wide X11 assertion check (this machine's stale JUCE; see the correction below). **For win: `claude/sc-big-668` is ready.**

### SC-567 — plan
- Live (and ADR-0283 d2): a MIDI file or clip dropped on an empty audio track turns it MIDI; an audio file dropped, or an audio clip moved or copied, onto an empty MIDI track turns it audio; a track of the other kind that holds anything refuses; one Undo reverts the drop and the change together. A dropped sample still becomes an instrument on a MIDI track that already has one, and a Browser load still does (SC-283).
- ADI: nothing converts and no op changes `tracks.kind` (the schema already allows both kinds); a MIDI drop on an audio track and a move across kinds are refused; an audio drop on an empty MIDI track makes an instrument.
- Change: a new op `track.setKind` (inverse restores the old kind) that refuses outside replay unless the track has no clip (any lane or slot) and no device; a helper beside `canTakeClip` that says when an empty track of the other kind takes the content and builds the ops, first clearing what the old kind's routing leaves invalid (an Audio From route; a MIDI To hardware route; the input) so that one batch holds it all; the MIDI and audio drop paths, the import batch, clip move and copy, and their drag previews use it. Header and Mixer drops keep today's behaviour.
- Files: `ops_catalog.cpp`, `ui/midi_tracks.hpp`, `ui/range_edits.hpp`, `ui/audio_drop.hpp`, `ui/project_document.cpp`, `ui_shell.{hpp,cpp}`, `ui_arrangement.cpp`, `docs/OPS.md`; tests in `test_ui_shell.cpp`, `test_ui_seams.cpp`, `test_ops.cpp`. No schema change. #884 does not touch these files.
- Expected size: about 165 product lines (130-200).
- Risk: SC-283's drop half changes on purpose (an empty MIDI track no longer makes an instrument from a dropped sample; a Browser load still does); four commit paths must each carry the kind op in the same batch; the graph rebuilds when a track's kind changes.
- SC-567 — Done, on `claude/sc-big-567` @ `453e29405` (from main `cd33b55ed`). **Planned about 165 product lines; final 220 changed (199 added, 21 removed)**, over the plan: the first build was 194, and an independent review confirmed two defects whose fixes added the rest (the new op could be submitted alone and leave the old kind's routing behind; the several-clip drag judged an "empty" track from the snapshot, which carries no devices or Session clips, so its preview and its drop disagreed). A MIDI file or clip landing on an empty audio track turns it MIDI; an audio file dropped on an Arrangement lane, or an audio clip moved or copied, turns an empty MIDI track audio; a track of the other kind that holds anything refuses; one Undo, under the drop's or move's own label, reverts both. A new op, `track.setKind` (in OPS.md), refuses outside Undo/Redo unless the track holds no clip and no device and its old kind's routes (Audio From, MIDI To, input) are cleared first, which the conversion does in the same batch. Header, Mixer, Browser and Device View loads, and a MIDI track holding a device, keep making an instrument from a sample (SC-283, ADR-0283 d2). Tests failed first in adi_ops_tests, adi_ui_seams_tests and adi_ui_shell_tests (audio drop, MIDI file drop, clipToTrack incl. routed tracks and a several-clip drag); one seam check the row makes wrong was changed. Full headless suite with Pd: every test passes except the root-only read-only save probe and the window suite's run-wide X11 assertion check (this machine's stale JUCE; see the correction below); validate_ops.py and validate_schema.py pass. **For win: `claude/sc-big-567` is ready.**
- Windows: the UI workflow (MSVC `/W4 /WX`, macOS, Ubuntu) is green on `claude/sc-research-12` (SC-622), `claude/sc-big-651` and `claude/sc-big-668`; `claude/sc-big-567`'s run is dispatched.

### The rest of the rows deferred for size (13 December)
- Waiting for #884 (`store.cpp`, `recording_commands.cpp`, `session.cpp`, `snapshot.cpp`, `store_rows.cpp`): SC-565 (about 35 product lines once it can start), SC-537 (about 225; also after #892's import fades), SC-562 and SC-607 (each also needs an ADR before any schema change: SC-562 changes an existing table's DDL under ADR-0144 d3; SC-607 rewrites stored Utility rows, against SPEC §11.1), SC-628 (about 380; also after SC-277 and SC-615).
- Owed a Live reading the row does not give, so left alone: SC-532 (which clips a bounce leaves out), SC-590 (the Tab order across the controls), SC-592 (where the Session selector and Sample Rate field stand), SC-624 and SC-629 (Main's and Cue's mono choices), SC-645 (an armed MIDI track's meter), SC-664 (whether the GPU and multiple-instance switches exist on macOS, their defaults, and when they apply; and the director's word on two running copies).
- After another row: SC-579 (Paste Bounced Audio) after SC-532; SC-615 after SC-628.
- So nothing more of this job can start until #884 lands or a Live reading comes. **For win:** the branches above are ready; SC-565 starts as soon as #884 is on main.

### Correction (13 December): main's window suite has no headless fault
- I reported that main's adi_ui_shell_tests fails its "no JUCE assertion" check with no display. It does not. #885 moved JUCE to 9.0.7 and moved the harness's allowance for the known no-display assertion (a cursor shown on no window) from juce_XWindowSystem_linux.cpp:2703 to :2713, where 9.0.7 has it. This machine's build folder still had JUCE 9.0.5, whose assertion sits at :2703, so the harness rightly counted it. With the pinned JUCE fetched (`tools/fetch_external.sh --with-juce`), main `cd33b55ed` passes the window suite headless (7455 checks, 0 failures) and under a 1600x1000 virtual display (7471 checks, 0 failures). Nothing to fix; no branch `claude/headless-assert` was pushed.
- So on `claude/sc-big-651`, `claude/sc-big-668` and `claude/sc-big-567` that one failed check was this machine's, not the branch's or main's; their UI workflow runs, which fetch the pinned JUCE, are green for 651 and 668, and 567's is running. From here the local runs use JUCE 9.0.7.

### After #884 landed (13 December)
- Windows: `claude/sc-big-567`'s UI workflow run (MSVC `/W4 /WX`, macOS, Ubuntu) is green too.
- SC-610 — Not built, waiting on a decision. The row (research check of 6 December) says a new audio track starts with Keep Latency off and a new MIDI track with it on, in Live 12. But `docs/LIVE-REFERENCE.md:428` comes from the same research commit (f2166c0f9), and it says Keep Monitoring Latency is on by default for In and Auto with no audio/MIDI split, and that it is a per-track button, not a Settings option. ADR-0132 d10 and ADR-0203 d19 ("defaults on") agree with the reference, and ADI shows a Settings switch (`audio.keepMonitoringLatency`) that the reference says Live does not have. Building the row would mean picking one of two conflicting measured readings and quietly narrowing a setting. The fix itself is small (about 8 product lines in `track_edits.hpp`, `store.cpp` and the setting's text). **For win:** which reading stands? If it is the row's, the same change must correct LIVE-REFERENCE.md:428 and note it under ADR-0132 d10 and ADR-0203 d19.
- SC-635 — Still waiting: it builds on SC-568's automatic track names, which are on `codex/sc-research-6` and not yet on main (that branch has no PR).

### SC-565 — plan
- Live: when MIDI is loop-recorded, a key held over the loop end keeps its full played length and its release velocity in the recorded clip. A key still down at Stop closes at Stop.
- ADI: `MidiRecording::nextPass` (ui/project_document.cpp) closes held notes at the loop end and clears the held table, so the NoteOff that comes after the wrap is dropped. And `recordedMidiImage` (recording_commands.cpp) refuses a note longer than its pass.
- Change: held entries remember the pass that owns them and survive the wrap. A NoteOff or expression after the wrap is unwrapped by the loop length and written to the owning pass, with the release velocity kept. The preview end stays at the loop end for earlier passes. Only the loop-pass path lets a stored note run past its pass. There is still one clip per take under ADR-0272 d4, and no take lane per pass.
- Files: `ui/project_document.cpp`, `recording_commands.{hpp,cpp}`. Tests go in `test_ui_document.cpp` (arrangementMidiLoopRecord) and `test_recording_commands.cpp`. No schema change.
- Expected size: about 35 product lines.
- Risk: a held note from an earlier pass now sounds into an overdubbed clip past the loop end, which is the row's ask. The linear path must keep its bound. `claude/sc-big-563` (not on main) edits the same held table, and its `dropNote` must then renumber only the current pass's entries: whichever lands second merges by hand.

### `claude/sc-research-13` (13 December, from main `bbbb067bd`; none of its files is one #884 changed)
- SC-670 — Half done (`78c28c67a`, 10 product lines). Live holds a port's MIDI Clock Sync Delay between -300 and +300 ms. ADI's `midi.port.clockSyncDelayMs` had no range, so any delay was stored. The setting now has min -300 and max 300, and validate() and AppSettings::set refuse a delay outside them, naming the range. Nothing visible changes: ADI has nowhere to type the delay yet, because MIDI clock sync is not built. So Live's clamp of a typed value belongs with the future Sync field. Test (adi_settings_tests) failed first five times.
- SC-623 — Done, except one entry (`c7ebc517a`, 11 product lines). Right-clicking Main's name in the Mixer now gives Live's short menu: Insert Audio Track, Insert MIDI Track, Insert Return Track (the Create menu's command), then the colours. Before, it gave the whole track menu. Edit Info Text is left out, not greyed, because ADI has no track info text yet (SC-367). The Arrangement header menu of Main is unchanged. Test (adi_ui_shell_tests) failed first three times.
- SC-612 — Done (`c4296e461` and `ef72c54e3`, 101 product lines changed, 83 added and 18 removed; at the cap). A return's name now starts with its current letter, as in Live: after Return A is deleted, B Delay shows as A Delay, and the letters follow the returns when they are moved. A group's returns follow the group's letter (GA, GB; KA after renaming the group Keys). The rename field holds the name without the letter. The stored name is not rewritten (no migration), so an older file's "Reverb" shows as "A Reverb". The review found that a rename left unchanged added an Undo step and could lose a stored prefix; the second commit fixes this, and failing tests came first. Tests failed first in adi_ui_seams_tests, adi_ui_shell_tests and adi_ui_stack_model_tests.
- Full headless suite with Pd and JUCE 9.0.7: every test passes except the root-only read-only save probe. The UI workflow is dispatched. **For win: `claude/sc-research-13` is ready** (it has 3 rows: SC-610 waits on the decision above, and SC-635 waits on `codex/sc-research-6`).

### SC-537 — plan
- Live (ADR-0283 d9, SC-538/539): with Create Fades on Clip Edges switched on, every new audio clip edge, a split included, gets the 4 ms S-curve declicking fade (at most half a short clip), and Delete on a selected fade puts that fade back. Off by default.
- ADI: the switch acts only on import (#892's rule in `material_commands.cpp`). A split, range Delete or Cut, Insert Silence, Delete Time, an overlap trim, clipboard pieces and recorded passes all leave new edges at 0, and Delete on a fade sets 0.
- Change: `EditPolicy.edgeFades` is read from `record.importEdgeFades`. Each new audio edge gets one `clip.setFades` op appended to the same edit, which clears that side's stale clocks, shape and tension, with #892's 4 ms/half-length rule measured where the piece ends up, and one Undo. Delete on a fade commits the default fade when the switch is on. Clipboard pieces and recorded passes get the fade in their images. MIDI clips are skipped. The setting's text changes to "new clip edges".
- Files: `edit_plan.{hpp,cpp}`, `edit_policy.cpp`, `clip_commands.{hpp,cpp}`, `fade_commands.{hpp,cpp}`, `recording_commands.cpp`, `session_performance_capture.cpp`, `settings/registry.cpp`, `ui_shell.cpp`, `ui_arrangement.cpp`, `ui_clipview.cpp`. Tests go in `test_clip_edit.cpp`, `test_edit_plan.cpp`, `test_recording_commands.cpp` and the window suite. No schema change.
- Expected size: about 230 product lines (185 for splits, trims, Insert Silence, Delete Time and Delete on a fade; about 45 for clipboard pieces and recording).
- Risk: with the switch on, a split leaves two fades meeting at the cut (ADR-0273 d7, no automatic crossfade). But `LIVE-REFERENCE.md:179-180` says Live gives touching clips a 4 ms crossfade, and `:190` that a split is an audio identity. The build follows the ADR. **For win:** that conflict is the director's to settle. Other risks: stale fade clocks on split pieces, a refused split inside Split Clips, the split count shown in the status line, and punch recording's single-splice check.
- SC-565 — Done, on `claude/sc-big-565` @ `294885ee8` (from main `76a640094`, after #884). **Planned about 35 product lines; final 76 changed (60 added, 16 removed).** The first build was 51 lines: three small helpers and an overflow bound. An independent review then confirmed one defect, whose fix added 27. When MIDI is loop-recorded, a key held over the loop end now keeps its whole played length, its release velocity and its expression in the recorded clip, and a key still down at Stop closes at Stop. The held table keeps each note's pass across the wrap, and the NoteOff is unwrapped by the loop length. Only the loop-pass commit lets a stored note run past its pass, with a bound kept; the linear path keeps its check. The defect: when the passes merge into an existing longer clip, the held tail was written into that clip past the loop braces, where it would sound. That path now still ends the note, and its expression, at the loop end, as before. A new clip or a take-lane clip keeps the whole length, and the tail stays hidden past the clip end. Tests failed first in adi_ui_document_tests (arrangementMidiLoopRecord) and adi_recording_commands_tests (midiLoopHeldNoteKeepsLength, midiLoopMergeEndsHeldNoteAtLoopEnd). One measured line added to LIVE-REFERENCE.md. Full headless suite with Pd, JUCE 9.0.7 and the pinned SQLite 3.55.0: every test passes except the root-only read-only save probe. **For win: `claude/sc-big-565` is ready.** Open for win: Live's own behaviour when a loop overdub merges into a longer clip has not been read; the merge path keeps ADI's old cut until it is. Merge with `claude/sc-big-563`, whichever lands second: SC-563's drop branch must also check `held->second.pass == track.completed.size()`, and renumber only the held entries of that pass.
- Environment: since #884 the build needs the pinned SQLite from www.sqlite.org, which this session's network refused. The session now runs on a personal environment, "Adi", that allows that one host.

### SC-537 and the Windows runs (14 December)
- Windows: the UI workflow (MSVC `/W4 /WX`, macOS, Ubuntu) is green on `claude/sc-research-13` at `77bd57bc8` (now on main as #899). The first run had failed on MSVC C4456 because two locals in the SC-623 test hid outer ones; `77bd57bc8` renames them. It is also green on `claude/sc-big-565` at `294885ee8`.
- SC-537 — Mostly done, stopped at the size limit, on `claude/sc-big-537` @ `0e0084cff` (from main `5c46551d4`). **Planned about 230 product lines; final 305 changed (244 added, 61 removed)**, in three commits: `6c735a705` (184), `9f4b9ee56` (116) and `0e0084cff` (45). With Create Fades on Clip Edges switched on, each of these now gives the new audio edge #892's 4 ms S-curve (curve 4, at most half the piece, measured in time where the piece lands), in the same Undo step as the edit:
  - a split (Split, Split at the cursor, two-point split in Clip View)
  - range Delete and Cut, and the trims made by a move, paste, duplicate or import
  - Insert Silence, Delete Time, and Reverse with a range
  - a paste of clipboard pieces. The fade is written when the piece is pasted, on the destination's tempo, and only if the switch is on then.
  - linear, punch and loop recording, including the clips a pass cuts and the take-lane passes
  - Copy Take to Main Lane and Choose Take
  - Delete on a selected fade, which puts the default fade back; on a fade that already is the default it changes nothing, and still consumes the key
  
  With the switch off, every path writes what main wrote; MIDI clips never get a fade. The Settings text now says "new clip edges". A punch neighbour with a handle keeps its 10 ms crossfade. Tests failed first in adi_clip_edit_tests, adi_edit_plan_tests, adi_recording_commands_tests, adi_ui_document_tests and adi_ui_shell_tests. Three reviewers, each from a different angle, and a refuter checked parts 1 and 2. They confirmed nine defects: a fade fixed at copy time, a fade measured at the source's tempo, a fade measured across a tempo ramp, bare edges from loop recording and takes, and the Time commands. `0e0084cff` fixes all but the last. A second review of that commit found nothing. Full headless suite with Pd, JUCE 9.0.7 and the pinned SQLite: every test passes except the root-only read-only save probe. The UI workflow is dispatched.
- Not covered, and why the row stopped: Cut Time, Paste Time, Duplicate Time and a range paste that inserts time still leave new edges bare. This is about 45 more lines (to about 350, half again over plan); the pieces it needs (cut-edge marks on copied images, the re-measure after a tempo edit) are already on the branch. Also not covered: Session-to-Arrangement capture (its packet keeps only the front splice), Complete Fragmentary Bar, and takes recovered after a crash, which get no setting. Fades measured at the cut are 46127 ticks before a cut and 46126 after it at 120 BPM, by #892's own rounding.
- **For win:** `claude/sc-big-537` is ready as it stands. Shall I finish the Time commands on the same branch (about 45 lines)? Still open: ADR-0283 d9 and ADR-0273 d7 (two separate fades at a split, no crossfade), which the build follows, against `LIVE-REFERENCE.md:179-180` (a 4 ms crossfade where clips touch). The reference is unchanged.
- SC-628 — Not started; it needs a format decision first. SC-277's routing is on main now (Sends Only, track taps), so what is left is Ext. Out with a channel pair per track, Configure..., and removing No Output (ADR-0283 d11). Storing a hardware destination per track means a new `track_outputs` mode and channel columns in schema 1.31 (`docs/format/pending/track-routing-1.31.sql`, whose CHECK allows only `sends_only` and `no_output`), and dropping No Output means saying what a stored `no_output` becomes on load. Both are schema changes, so like SC-562 and SC-607 the row needs an ADR before code. SC-615 builds on the same per-track hardware bus. **For win:** with that, every big row left waits on a decision (SC-610, SC-537's crossfade, SC-562, SC-607, SC-628), on another branch (SC-635 on `codex/sc-research-6`; SC-615 on SC-628; SC-579 on SC-532), or on a Live reading.
- Windows: the UI workflow (MSVC `/W4 /WX`, macOS, Ubuntu) is green on `claude/sc-big-537` at `0e0084cff`.

### Win's answers of 14 December, and what follows
- SC-537: finish the Time commands on `claude/sc-big-537`, about 350 lines in all. The crossfade question is settled by ADR-0273 d7: a split leaves two separate fades meeting at the cut, as built. LIVE-REFERENCE.md stays as it is. SC-610 stays parked until a new Live reading. SC-562, SC-607 and SC-628 get an ADR proposal each in this log before any code.
- SC-537, Time commands — plan. Live: with the switch on, Cut Time, Paste Time, Duplicate Time and a range paste that inserts time give every new audio edge the 4 ms S-curve, like Delete Time and Insert Silence. ADI: `prepareCutTime`, `preparePasteTime`, `prepareDuplicateTime` and `preparePasteRange(..., insertTime)` take only a rate, so their cuts stay bare. Change: a trailing `bool edgeFades=false` on each; Cut Time goes through the policy form of Delete Time; Paste Time and the insert-time paste fade the clips `prepareInsertion` cuts and the pasted pieces' marked cut edges, measured with `appendPlannedFades` after the edit; `ui_shell`'s `timeCommand` passes `capturePolicy(...)`. Files: `clip_commands.{hpp,cpp}`, `ui_shell.cpp`; tests in `test_clip_edit.cpp` and the window suite. Expected size: about 45 product lines (branch about 350). Risk: Paste Time's merge of two prepared edits (mergePrepared) must keep the fade ops in order and in one Undo; with the switch off nothing may change.

### ADR proposals for SC-562, SC-607 and SC-628 (14 December) — For win
Drafted read-only against main `ff98a3dc0`. A skeptic checked each draft against the code and the format rules (11, 12 and 14 problems found), and each was revised after that. Each proposal uses Live 12's behaviour as the design and the smallest format change that carries it. All three would take the next free ADR number (0286 by RESERVATIONS.md:50), so they would be 0286, 0287 and 0288 in the order win reserves them. Nothing is coded.

#### SC-562 — Record Quantization's nine choices
- **Why it needs an ADR:** today's grids are a CHECK on a shipped table: `track_recording_options.record_grid IN ('1/4','1/8','1/16','1/32')` (schema.sql:261). Widening it changes existing DDL (ADR-0144 d3; validate_schema check 9). It would also break older builds: their `trackRecordingGridTicks` gives 0 for an unknown token, so Rec-Q would silently stop working.
- **Stored, in minor 1.32 (the next free one; 1.25–1.31 are reserved):** one new STRICT table `track_record_quantize_triplets(track_id PRIMARY KEY REFERENCES track_recording_options(track_id) ON DELETE CASCADE, grid CHECK IN ('1/8T','1/8+1/8T','1/16T','1/16+1/16T'))`, with no trigger.
  - `record_grid` always keeps the straight base ('1/8' or '1/16'), so its CHECK is untouched.
  - The effective choice is: Off if record_enabled=0; otherwise the triplet row when its base matches record_grid; otherwise record_grid. A row whose base does not match is ignored.
  - `track.setRecordQuantize` gains an optional `triplets: "only"|"with"`, and its inverse gains the row. It is still one op and one Undo step.
  - No essential marker: Rec-Q acts only when a take lands, never on playback (the Auto Fades precedent, SPEC.md:1785).
  - The Settings list `record.quantize` grows to the nine values, default still 1/16. It is the settings file, not the song.
- **An older song on load:** unchanged. 1/4, 1/8, 1/16 and 1/32 stay themselves, off stays Free, and a missing options row stays 1/16 on. No value maps to a triplet choice and no note moves. A writable open adds the empty table; a read-only open sees it as empty.
- **A build without the change, with a newer song:** it opens read-write, as SPEC §11 says for any newer minor, and keeps the unknown table. It degrades only Rec-Q: a 1/8T or 1/8+1/8T track records at straight 1/8 there, and 1/16T or 1/16+1/16T at straight 1/16. Playback and export are identical. Headless `apply` refuses, as for any newer minor.
  - Limits written into the ADR: a stale row comes back if that build moves the grid away and back, or turns Rec-Q off and on. An older build's Undo of a triplet-only step does nothing to the row.
- **Tests (failing first):**
  - adi_track_recording_tests: nineChoices, tripletRefusals, tripletToStraight, retainOnToggle, staleTripletIgnored, olderUndoSimulated, tripletFollowsTrack, defaults.
  - adi_migrate_tests: an older file upgrades to the same values plus an empty table.
  - adi_recording_commands_tests: notes land on the triplet and union positions.
  - adi_ui_document_tests: a linear take and a loop pass on triplet grids.
  - adi_settings_tests: the nine values.
  - Window suite: the Rec-Q menu shows Free plus eight grids, one Undo step each.
  - Guards: validate_schema check 9, Play-Q still Off plus four, and the newer-minor tests.
- **Size:** about 300–400 product lines, about 300 test lines.
- **Ordering:** 1.32 lands only after 1.25–1.31, which need frozen history files. If it must land sooner, renumbering it 1.26 is win's call, and 1.25 is the director's because of ADR-0278 d9.
- **Open (a Live reading):**
  - What "1/8 + 1/8T" does to a played note. The ADR adopts ADI's Clip View rule: the nearest line of the union of the straight and triplet grids, with an exact tie going to the later line.
  - Live's exact menu labels.

#### SC-607 — Utility's Channel Mode order
- **State on main:** the "disabled" half is done. Width and Mid/Side grey out in Left and Right (ef6d3322f, b88d41d7b). Only the order is wrong: Utility.pd declares Left, Right, Swap, Stereo, default 3.
- **Why it needs an ADR:** every stored value is a position from 0 to 1 over that list: plugin_params, the device state, automation and clip envelopes, macro ranges, ops and presets. The reorder is a permutation (0→0, 1→2, 2→3, 3→1), so rewriting stored values cannot keep a ramp or a macro range sounding the same. Rewriting them also breaks SPEC.md:1666 and ADR-0144 d5.
- **Stored, with no schema minor and no DDL:** a per-device parameter version, using the mechanism main already has for Auto Filter's Slope (`BuiltinInfo::parameterVersion`, 62eda69c6).
  - A new Utility ref gets `plugin_refs.version = '2'` and Live's order: Left 0, Stereo 1/3, Right 2/3, Swap 1, default Stereo.
  - A ref with version '1' or '' stays v1. The host keeps the old list for it and remaps at the DSP.
  - The state carries `parameterVersion`.
  - One essential project marker, `org.adidaw.builtin.utility/parameter_version`, is written and removed inside the existing pluginRef.register op and its inverse, in the `extensions` table. Its min_reader is 0, accepted by name. That departs from SPEC §9.1 rule 4 and is recorded, because no schema version can interpret it.
- **An older song on load:** the file is untouched. Its Utilities keep the old list and sound exactly as before, including lanes, macros, envelopes, Undo and replay.
  - Presets carry over by their version. A v1 preset loaded into a v2 Utility is converted (Stereo stays Stereo), and the reverse too. Preset files are never rewritten.
- **A build without the change, with a newer song:** a song that holds a v2 Utility ref carries the marker. Older builds open it read-only and refuse to play or render it, naming the marker. Headless `apply` refuses.
  - The reason: without the marker, an older build reads the v2 default Stereo (position 1/3, real value 1) as Right. Every default Utility would silently play only the right channel.
- **Decisions for win:**
  - D1 — marker or no marker. Recommended: a marker. Auto Filter and Reverb v2 shipped without one.
  - D2 — new Utilities in an older song (or a template) that already has a v1 ref stay v1, unlike Live. That is because a song holds one ref per device type. Alternative: bump an unused v1 ref to v2 on insert, about 30 more lines.
  - D3 — the marker lasts as long as the ref, that is the life of the song, even after the last Utility is deleted.
- **Tests (failing first):**
  - adi_utility_tests: the new codes and default, and a sweep giving Left, Stereo, Right, Swap.
  - adi_utility_pd_tests: the declaration and default.
  - adi_builtin_devices_tests: v2 text and default; '' read as v1; presets converted both ways; insert, Undo and Redo writing and removing one marker; a reused v1 ref writing none; a new utilityReopen with distinct L and R.
  - adi_store_tests: the marker accepted, an unknown sibling refused.
  - adi_ui_document_tests: preset and default-preset conversion, templates holding v1 or v2.
  - Guards: v1 sound unchanged, and a 1.24 song byte-identical.
- **Size:** about 110–130 product lines, about 200–250 test lines.
- **Also for win, outside this row:**
  - upgradeBuiltinRanges (store.cpp:293-363) rewrites rows at open with no ADR.
  - Auto Filter and Reverb v2 have no marker.
  - A '' version is read inconsistently: builtin_host.cpp:293/301/637 against store.cpp:302.

#### SC-628 — Audio To as Live's (Ext. Out, no No Output)
- **Stored:** no new minor. The change folds into the staged, unreleased 1.31 (`docs/format/pending/track-routing-1.31.sql`). Its step was never switched on, so no real file holds `track_outputs`. Because 1.31 is staged, not frozen, ADR-0144 d3 does not apply.
  - `track_outputs.mode` CHECK becomes `IN ('sends_only','ext_out')`.
  - A new nullable `output_ref` holds `ext:stereo:L` or `ext:mono:N`: 1-based physical channels, the same grammar Ext. In already uses in `tracks.input_ref`. Two CHECKs: the ref is set exactly for ext_out, and it is well formed.
  - The staged essential marker is renamed `audio_routes` → `audio_io` (still min_reader 1031). That way the dev builds that know the old key treat every new 1.31 song as unknown. No triggers.
  - NoOutput leaves the enum, the readers, the plan's send-dropping branch and the menu. Normal stays "no row". Configure... stores nothing. Sends keep feeding returns under Ext. Out (open question).
  - SPEC §6.7 gets a stated exception: a track's hardware audio output lives in track_outputs, not in routing. Legacy audio track→hw_out routing rows stay outside the plan, so older songs do not change sound.
- **What a stored No Output becomes:** no song holds one. No production path can write track_outputs (the step is off), so no conversion is written. A hand-made fixture with one would load as Normal and report a problem. The earlier idea, "Main with the track deactivated", is dropped.
  - An older song (1.30 or older; every real song is 1.24 or older) upgrades to empty tables plus the marker, and every track's Audio To and sound are exactly as before.
- **A build without the change, with a newer song:** every older build, including today's main, finds the unknown essential `audio_io`, opens the song read-only, and refuses to play or render it (SPEC §9.1 rule 3).
  - Degrading would be wrong audio: the old reader would drop `ext_out` and send the track to Main.
  - A later minor that adds a mode must rebuild the table under its own ADR.
- **Ext. Out channels:** a stored pair the device or Output Config lacks (including above 64) is kept, shown greyed, and the track is silent, not sent to Main. That is the Ext. In and hardware-endpoint rule.
  - Mono refs are valid in the format, so SC-615 needs no minor for tracks. Until SC-615 builds the L+R sum at −6 dB, the op refuses them and the menu lists only enabled stereo pairs.
- **Tests (failing first):**
  - validate_schema [9e]: the new CHECKs, the marker and the cascade.
  - adi_plan_tests: Ext. Out drops the main edge and keeps the send.
  - adi_session_tests: Ext. Out in the Undo sequence. A new testTrackExternalOutput: the tone on 3/4 and nothing on Main, an even pair, an absent pair silent and kept, mono refused, Undo back to the saved route.
  - adi_track_delete_tests: duplicate, delete and reopen; the older-reader problem names audio_io.
  - adi_store_tests: audio_io read-write; the retired key read-only.
  - Window suite: Audio To in Live's order with no No Output, the Ext. Out pair list, the label, and one Undo step.
  - adi_render_queue_tests: an Ext. Out track refused offline, by ADI's existing hardware-audio rule.
- **Size:** about 850–1,000 lines with tests, about 45% of them tests. The engine's per-track hardware output is the largest part, about 150–220.
- **Bookkeeping:** 1.31 belongs to the routing seat (RESERVATIONS.md:33), so win and that seat record the scope change.
- **Open (Live readings):**
  - A stored Ext. Out pair the device lacks: greyed and kept, and silent?
  - Output Config splitting or joining a pair.
  - Whether sends still feed returns under Ext. Out.
  - Export with a track on Ext. Out.
  - What Configure... opens.
  - Whether Ext. Out counts as a custom destination that grouping keeps.
  - For SC-615: whether the mono sum is ×0.5 or exactly −6 dB.
- The full proposals, with every citation, are in `adi_daw/collab/basics/sc-adr-proposals.md`.
- SC-537: `a87b75581` (Cut, Paste and Duplicate Time) is pushed to `claude/sc-big-537`; its review found nothing, and the full headless suite is still running. **Not ready yet**: wait for the next line here before landing the branch.
- SC-537 — Done, on `claude/sc-big-537` @ `a87b75581`. **Planned about 230 product lines, then about 350 with the Time commands, as win accepted; final 360 changed.** The Time commands added 59 lines against an estimate of 45. The extra came from Paste Time adding tempo points, which the fade measurement now reads.
  - With Create Fades on Clip Edges switched on, Cut Time, Paste Time (the time copy and a range pasted with its time) and Duplicate Time now give every new audio edge the 4 ms S-curve, in one Undo step. That covers the clips cut at the insert point or the range edges, and the pasted pieces' cut edges. A pasted piece is measured on the tempo it brought.
  - With the switch off, nothing changes. MIDI clips get nothing.
  - Tests failed first: adi_clip_edit_tests (edgeFadesOnTimeEdits) and the window suite (clipFades). The three-angle review found nothing.
  - Full headless suite with Pd, JUCE 9.0.7 and the pinned SQLite: every test passes except the root-only read-only save probe. `adi_project_files_tests` failed once under the batch's parallel load ("file worker writes the pinned project") and passed 5 times out of 5 alone. The branch touches no project-file code.
  - Not wired: Duplicate Range with time inserted, which no UI path calls.
  - The UI workflow is dispatched. **For win: `claude/sc-big-537` is ready.**
- Windows: the UI workflow (MSVC `/W4 /WX`, macOS, Ubuntu) is green on `claude/sc-big-537` at `a87b75581`.

## Automation lanes in the Arrangement (claude/sc-auto-lanes)

Branch `claude/sc-auto-lanes` from `origin/land/second-13-December-2026` @ `a9b78bdc6` (main plus PR 900). Six row commits and one review-fix commit; head `19bd5324d`. The red automation dot on knobs is untouched.

- SC-551 — Passed: test_ui_shell `automationBreakpointModifiers` (the Shift move must lie between 1/30 and 1/20 of the normal one; it was 1/10). Shift now scales breakpoint, selection and segment value drags by 1/25. Draw Mode's Shift and the transform handles keep 1/10, because Live was not measured there.
- SC-552 — Passed: test_ui_shell `automationShiftStretch`, and test_automation_splice_store `rangeTransforms` (the push and pull blocks). With Shift on a side handle, the automation after the selection moves by the change of the selection's end, curves kept, and nothing is cut. A shortening stretch pulls it in and leaves nothing at the old end. Without Shift the stretch still cuts at the new edge. Open: Shift on the left handle moves no end, so it pushes nothing; Live was not measured for that handle.
- SC-550 — Passed: test_ui_shell `automationFreehandCurve`. With the grid off, a freehand stroke is stored as two breakpoints and one Bezier bend. The bend is fitted from the stroke's area (ADI's Bezier has area 1/2 − t/3), on the fader scale for Volume and send lanes. A stroke that does not run one way (an arch) becomes one segment, as Live's one-segment rule makes it. A fitted bend under 0.001 is stored straight; that threshold is mine, not from a design sheet.
- SC-544 + the lane half of SC-554 — Passed: test_ui_shell `overriddenEnvelopeDashed`. An overridden lane's envelope is drawn dashed in the grey the mixer already uses, and solid red (or the inactive colour) again once re-enabled.
- SC-553 — Passed: test_ui_shell `automationChooserControls`. The Device chooser reads None, the track's devices in chain order, Mixer, then a ticked "Show Automated Parameters Only". With it on, both choosers list only what has automation, and a device opens its first automated parameter. Mixer opens Track Volume. The toggle lasts for the session and is not saved.
- SC-547 — Partly. Passed for names and order: test_ui_shell `mixerShowsAutomation`, `automationParameterDemand` (run with `--automation-demand-only`) and the "1 MIDI's chooser" check. The Mixer reads Speaker On (not on Main), Track Panning, Track Volume, and each send by its return, e.g. "A-Reverb". A send's own lane follows a return's rename. Not built:
  - **Song Tempo:** would need a tempo-map envelope and a tempo branch in every automation edit gesture, about 30 sites and an estimated 400–600 lines.
  - **Global Groove Amount:** needs a schema column, a migration and an engine groove amount. None exist, so it needs an ADR first.
- Review (three angles, then a refuter): 11 findings, 7 confirmed, 4 refuted. The confirmed ones are fixed in `19bd5324d`, each with a test that failed first except one gap that only tightened a test:
  - the SC-552 shortening stretch;
  - the SC-550 fader-lane fit;
  - the SC-553 narrowed device opening;
  - Mixer opening Speaker On;
  - stale extra send-lane names;
  - one SC-553 test gap.
- **Lines: planned 124 product lines (4 + 40 + 30 + 14 + 24 + 12); final +164 / −33 product lines.** Per row: 3, 33, 31, 15, 12, 18, then 54 for the review fixes. Tests: +497.
- Checks:
  - GCC `-Wshadow=local` on all six changed .cpp files: nothing on added lines. The five warnings are older and already present at `a9b78bdc6`.
  - Full headless suite with Pd, JUCE 9.0.7 and the pinned SQLite: every test passes except the root-only read-only save probe.
  - `adi_ui_save_copy_tests` failed in the batch run because its helper binary had been deleted by an earlier batch. Under Xvfb it failed once on the first cold launch, then passed 5 of 5 at the head and 2 of 2 at the base.
- Pushed. The UI workflow is dispatched; "For win" follows once it is green.
- UI workflow on `claude/sc-auto-lanes` @ `19bd5324d` (run 49398555529): Windows (MSVC `/W4 /WX`) and Ubuntu are green. The macOS job got no runner and was cancelled after 17 minutes without running a step, the same Mac shortage PR 900 is waiting on. Its re-run is queued. **For win: `claude/sc-auto-lanes` is ready** (SC-547 partly, as above); the Mac check is still to come from the re-run.
- macOS green too: the re-run of UI run 49398555529 on `claude/sc-auto-lanes` @ `19bd5324d` passed, so Windows, Ubuntu and macOS are all green.

## SC-537 pre-landing fixes (claude/sc-big-537)

- `origin/main` is merged into `claude/sc-big-537` and pushed. The fixes for the review's three faults are being built on top. **Not ready yet**: wait for the "For win" line below.
- The review's three faults (gemini/log, 14 December, part 3) are fixed on `claude/sc-big-537`, head `1f605d2af`, on top of the merge `055117d92`:
  - **Delete on a fade of no length** — Passed: window suite `clipFades` ("a fade of no length becomes the 4 ms default in one Delete Fade step; the clip stays"). With the switch on, Delete gives the fade the 4 ms S-curve in one Delete Fade step instead of deleting the clip. With the switch off, a fade of no length still falls through to Delete as on main. `9da680584`, +4 −2.
  - **Complete Fragmentary Bar** — Passed:
    - adi_clip_edit_tests `edgeFadesOnTimeEdits`: both split edges get the fade; MIDI stays bare; one Undo.
    - window suite `clipFades` ("Complete Fragmentary Bar fades both edges of the clip it splits"), run from the scrub area's menu. This check fails when only the window's call passes `false`.
    - `prepareCompleteFragmentaryBar` takes `edgeFades` and the scrub area passes the switch. `7b7fd7464`, +6 −6.
  - **`preparePasteRange` without its time** — its one line; Passed: adi_clip_edit_tests `edgeFadesOnNewClips` (one check). `b2cd567ba`, +1 −1.
- The merge with main broke one of the branch's own checks: "Choose Take puts the whole pass down with its fades" looked for `Take 1`, and main now names an unnamed pass after its track. The check now finds the take by its own name (test only, `1f605d2af`).
- **Lines: planned about 10 product lines for the three fixes; final +11 −9.** The branch's whole product diff, measured against main before the merge, stays as the review counted it, plus these 11 added lines.
- Checks:
  - The two-angle review and the refuter found no defect. The one gap they named, that no window test reached Complete Fragmentary Bar with the switch on, is closed above.
  - The review's suites pass: adi_recording_commands_tests, adi_clip_edit_tests, adi_edit_plan_tests, adi_ui_document_tests and adi_ui_shell_tests. All six `tools/validate_*.py` are clean.
  - GCC `-Wshadow=local`: nothing on added lines.
- Pushed. The UI workflow is dispatched. **For win: `claude/sc-big-537` is ready for a second look.**
- Windows: the UI workflow (MSVC `/W4 /WX`, Ubuntu and macOS) is green on `claude/sc-big-537` at `1f605d2af` (run 49515407459).

## SC-562 (claude/sc-562, ADR-0286)

- Work in progress on `claude/sc-562` from `origin/main` @ `eb316151f`. The pushed commits are the first pieces only. **Not ready yet**: wait for the "For win" line below.
- SC-562 is built from ADR-0286 on `claude/sc-562`, head `de2fc0c2f`, in five pieces. Each piece's test failed first.
  - **Staged minor 1.32 and the degrade limits (d5 to d8):**
    - Passed: `tools/validate_schema.py` section [9f] "reserved record quantize 1.32".
    - New `docs/format/pending/track-record-quantize-1.32.sql`: one STRICT table `track_record_quantize_triplets`, one row per track. It is owned by the options row with ON DELETE CASCADE, and its CHECK allows the four triplet grids. There is no marker.
    - New `track-record-quantize-1.32.md` holds the effective-choice rule, d7, limits (a) to (d) and the switch-on steps.
    - The guarded migration step stays inactive; `schema.sql` stays at 1.24. `8a88fd353`, +3 −0.
  - **`track.setRecordQuantize` gains `triplets` (d5):**
    - Passed: adi_track_recording_tests `tripletChoices`, covering the nine choices, the refusals, back to straight, the retain rule, a stale row ignored, an older Undo simulated, and the row following the track on delete, Undo and duplicate.
    - The three states are none, only and with. The inverse restores the row. Readers keep a row only when its base matches `record_grid`.
    - In a song without the staged table, only/with are refused atomically, as the routing precedent refuses. OPS.md and ENGINE-TRACK-RECORDING.md are updated. `7af938bc3`, +68 −13.
  - **One helper for both Rec-Q paths (d2, d4):**
    - Passed: adi_ui_document_tests `arrangementMidiRecordTriplets`, run for a linear take and for a loop pass.
    - The cases: 0.30 → 1/3 and 0.45 → 1/2; the tie at 5/12 goes to the later line; 1/8T; 1/16+1/16T; a nearest line before the take moves the note to the next line; no line inside the take leaves the note where it was played.
    - Rec-Q does not use `note_transforms`. `985864afb`, +51 −29.
  - **Settings `record.quantize` lists the nine values (d1, d5):**
    - Passed: adi_settings_tests `testRulings`; adi_track_recording_tests `rootDefaults` and `tripletDefaults`; adi_ui_document_tests (New, and a device dropped, with a triplet default).
    - The default stays 1/16. `5408b0665`, +36 −8.
  - **The Rec-Q menu in Live's words, in Live's order; the header keeps short labels (d1, d3):**
    - Passed: window suite `recordingOptions`.
    - The four new header labels are 1/8T, 1/8 + 1/8T, 1/16T and 1/16 + 1/16T, the proposal's labels, which Clip View's Quantize menu already shows.
    - One "Change Record Quantization" step. Play-Q is unchanged. `de2fc0c2f`, +50 −6.
- **Lines: planned about 220 product lines (6 + 85 + 55 + 25 + 50; the proposal said 300–400, because the switch-on work waits); final +208 / −56.** Tests: +353.
- Checks:
  - Review from three angles, then a refuter: one finding, refuted (the d8(d) wording; see point 5 below). Nothing to fix.
  - GCC `-Wshadow=local` on all changed .cpp files: nothing on added lines.
  - Full headless suite with Pd, JUCE 9.0.7 and the pinned SQLite: every test passes except the root-only read-only save probe.
  - The four export probes failed in the batch because I had deleted the app binary to free disk. Rebuilt, they pass under Xvfb. The save-copy probe failed on its first cold launch, as on `claude/sc-big-537`, then passed 3 of 3.
  - The UI workflow is dispatched.
- **For win, choices made where ADR-0286 is silent (each is yours to strike):**
  1. **While 1.32 is staged, no song has the table.** So the Rec-Q menu shows the five straight choices in a real song, and the four triplet choices appear only where the table exists. That hides them, as the staged routing choices are hidden (`ui_mixer.cpp:1519`). The other option is to show them greyed.
  2. **A triplet Settings default in a song without the table gives the straight base** (1/8T and 1/8+1/8T give 1/8; the 1/16 pair gives 1/16), the same as d7's older build. Passing the triplet through would have broken Insert Track and New in every real song. New seeds no triplet row until the switch-on.
  3. **The Settings chooser shows the raw tokens** (`1/8+1/8T`). d3 rules on the Rec-Q menu and the header only. Should it use Live's words or the header's short labels?
  4. **A loop pass's Rec-Q stays inside the pass's own Undo step, as today; only a linear take has its own "Record Quantize" step.** The proposal's test wanted both separate, and ADR-0286 does not rule on it.
  5. **d8(d) is slightly too strong.** Consider a track that had no `track_recording_options` row before a newer build set a triplet choice. An older build's Undo of that first step deletes the options row, and the cascade removes the triplet row with it, while the track stays. The note carries d8(d) word for word. If you amend the ADR, the note follows.
  6. **What waits for the switch-on:** `schema.sql`, SPEC §11.1, the text-projection coverage entry, the migration test, and seeding the triplet rows on New. These are listed in the note's switch-on steps.
- **For win: `claude/sc-562` is ready** for review, with the six points above.
- SC-562, win's answers of 15 December, on `claude/sc-562` (new head `2690f7ac8`). Points 1, 2 and 4 are accepted as built, and nothing of point 6 is built.
  - **Point 3, the Settings chooser:**
    - Passed: window suite `settingsAvailabilityAndTestTone`, with the checks "Settings Record Quantize lists the Rec-Q menu's words in Live's order, only the five straight choices while 1.32 is staged", "picking Eighth-Note Quantization stores the token 1/8", "the key still takes a triplet token", and "a stored triplet default reads as its straight base".
    - It shows the Rec-Q menu's words, taken from the same table. While 1.32 is staged (the store's own compile-time guard) it lists the five straight choices; the key still accepts all nine.
    - A stored triplet value reads as its straight base, which is what a new track takes while staged, and is left stored until the user picks.
    - `f2f4716a9`, +19 −2.
  - **Review fix:** a stored triplet shown as its base could not be replaced by picking that same base, because JUCE sends no change for the item already selected.
    - Passed: "picking the straight base a stored triplet reads as stores that straight token".
    - The chooser now selects no item and writes the base's words into its own label. This uses how JUCE 9.0.7 (pinned) builds a ComboBox, and the check would catch a change there.
    - `29e2cfedd`, +8 −2.
  - **Point 5:** limit (d) in `docs/format/pending/track-record-quantize-1.32.md` now has your words (`d44b4395a`, docs only).
  - **The UI workflow at `de2fc0c2f` was red on all three systems.** One check, "a device dropped with a 1/8+1/8T default", dropped OneShot. Every built-in instrument needs Pd, and the workflow builds without it. The check is now guarded as the file's other OneShot test is; New with a triplet default is still checked everywhere. `2690f7ac8`, test only.
  - **Lines: planned about 20; final +27 −4 product lines** (all in `ui_settings.cpp`).
  - Checks: adi_ui_shell_tests, adi_settings_tests, adi_track_recording_tests and adi_ui_document_tests pass. The six validators are clean. GCC `-Wshadow=local`: nothing on added lines.
  - The UI workflow is re-dispatched. **Not ready yet**: the "For win" line follows when it is green.

## Automation lanes pre-landing fixes (claude/sc-auto-lanes)

- `origin/main` is merged into `claude/sc-auto-lanes` (`5d1477efb`) and pushed; the review's three faults are being fixed on top. **Not ready yet**: wait for the "For win" line below.
- The UI workflow (MSVC `/W4 /WX`, Ubuntu, macOS) is green on `claude/sc-562` at `2690f7ac8` (run 49546027585). **For win: `claude/sc-562` is ready for review at `2690f7ac8`.**
