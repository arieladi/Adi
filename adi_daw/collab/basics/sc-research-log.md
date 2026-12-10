# SC-520–SC-673 research check

## codex/sc-research-2

- SC-538 — Imported clips receive 4 ms fades at both edges. Tested with 192 samples at 48 kHz in adi_material_commands_tests.
- SC-539 — Both fades retain their 4 ms duration across a tempo change. Tested in adi_material_commands_tests.
- SC-540 — The fade-in and fade-out use the S curve. Tested in adi_material_commands_tests.
- SC-541 — Create Fades on Clip Edges writes short curved fades on import. Tested in adi_material_commands_tests.
- SC-542 — The saved default curve on each imported edge is S-shaped. Tested in adi_material_commands_tests.
- SC-559 — Beats starts in Ping-Pong mode for prepared and streaming audio. Tested in adi_warp_tests and adi_streaming_warp_rates_tests.
- SC-593 — Loop-off MIDI crop trims a note crossing the start and preserves its release and velocity. Tested in adi_ui_note_edits_tests.
- SC-597 — A note on the same key retriggers the imported MIDI note across channels. Tested in adi_smf_tests.
- SC-599 — A note-off from another channel ends the active imported key. Tested in adi_smf_tests.
- SC-673 — MIDI clip export writes its track name and effective time signature at tick zero. Tested in adi_smf_tests.

## Skipped or deferred

- SC-522 — Skipped. The history label follows Save As in the reserved save path. Test not run.
- SC-523 — Skipped. The combined Undo label row includes automation breakpoint gestures. Test not run.
- SC-528 — Skipped. Automation Undo labels. Test not run.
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
- SC-580 — Skipped. Select All with a single automation breakpoint. Test not run.
- SC-596 — Skipped. Adding channel pressure to MIDI clip envelope lanes overlaps the lane work. Test not run.
- SC-598 — Skipped. Cropping MIDI controller envelopes requires editing their breakpoints. Test not run.
- SC-602 — Deferred. Live shows three collection colors, but the register calls for a reading of which three it picks. Test not run.
- SC-607 — Deferred. Preserving existing Utility channel modes and saved sweeps needs a migration across presets, project parameters and automation. Test not run.
- SC-609 — Deferred. ADR-0283 d14 leaves Warp off on load. The short/long threshold for choosing one-shot or loop still needs the Live reading specified in the register. Test not run.
- SC-610 — Skipped. New-project track recording defaults also go through the reserved store.cpp. Test not run.
- SC-615 — Deferred (>100 product lines estimated). Per-track hardware destinations are ignored by the graph, and Main loses its right channel on a mono device. Both the physical bus and the stereo-to-mono mix are required. Test not run.
- SC-618 — Skipped. Opening a new automation lane from a mixer control. Test not run.
- SC-619 — Skipped. The one-block return feedback path from ADR-0283 d16 needs the reserved mixer.cpp. Test not run.
- SC-622 — Skipped. The inactive group’s meter requires the signal before gain in the reserved mixer.cpp. Test not run.
- SC-624 — Deferred (>100 product lines estimated). Main and Cue need saved output width, active mono channel choices and stereo-to-mono rendering for reference audio, click and preview. Test not run.
- SC-628 — Deferred (>100 product lines estimated). Ext. Out needs per-track hardware buses, channel mapping and saved routing. ADR-0283 d11 removes No Output when the chooser is complete. Test not run.
- SC-629 — Deferred (>100 product lines estimated). Same single-output requirement as SC-624. Adding menu entries alone would lose the right channel and leave Cue preview on a stereo pair. Test not run.
- SC-635 — Skipped. A manually named return and an automatically named return can save identical text. Preserving the distinction across device edits and Undo needs a migration in the reserved store.cpp. Test not run.
- SC-652 — Skipped. Removing plug-in controls with automation data. Test not run.
- SC-656 — Skipped. Automated control and override indicators. Test not run.
- SC-660 — Skipped. The register gives no behavior or acceptance criterion. Test not run.
- SC-661 — Skipped. The register gives no behavior or acceptance criterion. Test not run.
- SC-662 — Skipped. ADR-0283 d12 requires further color samples in Live before changing the selection rule. Test not run.
- SC-663 — Skipped. Automation marks on mixer controls. Test not run.
- SC-668 — Deferred (>100 product lines estimated). Device defaults exist, but track templates have no persisted preset or insertion path. Project-local lookup alone would leave the track behavior missing. Test not run.
- SC-670 — Skipped. Clamping the persisted MIDI port delay needs the reserved settings/store.cpp. Test not run.
