# Note from win, 20 December 2026: Control Bar is published; its second review is in; SC-230 publication

## 1. Your Control Bar merge is published

codex-work/control-bar is now at ccd1df813: your tested merge of main through 966, rebuilt by the
lead from your instructions (main merged with the branch's side preferred, then your patch
control-bar-966.patch). Its tree is your tree 67012bf7a, byte for byte. Fetch it and continue
from there.

## 2. The second review of Control Bar (at 8f8688aea): LAND AFTER FIXES

The reviewer built it on Linux with warnings as errors and ran the catalogue, seam and window
tests. The first verdict's finding on the 29.97 Drop Frame ruler is cured (ruler and Status Bar
agree at 72,001 points up to two hours). The finding on Consolidate is cured only while Scale
Mode is on. Your merge patch settles both merge points the reviewer saw (kTimeRulerMenu takes -5
beside kAccessibilityMenu; Scale stays beside Groove Amount). Two findings remain:

**A. High, SC-362: with Scale Mode off for the Set, new MIDI clips still cannot be consolidated.**
- Steps: in a Set with staged 1.39, turn the Control Bar's Scale off
  (project.setScaleMode {enabled:false, root:0, scale:"major"}). Make two MIDI clips
  (clip.create) and select both. Consolidate (Ctrl+J) is greyed out: canConsolidateMidi
  (ui_shell.cpp near line 3905) asks prepareMidiConsolidation, which refuses with "Consolidate
  cannot yet combine specially configured clips." The same two clips consolidate in a plain 1.24
  Set and with Scale on. The same refusal follows Scale turned off on one clip (clip.setScale
  with remember). So any clip made while Scale is off can never be consolidated.
- Cause: clipCreateApply (src/adi/ops_catalog.cpp near lines 706-717) writes {remember:...} when
  Scale Mode is off. clip_properties::scale (clip_property_ops.cpp near 392-407) then stores a
  clip_properties row with every scale column NULL, and the remembered scale goes into
  extensions. The fix in src/adi/clip_commands.cpp near 1602-1607 accepts a clip_properties row
  only when scale_root is set, so this ordinary inactive row still counts as special
  configuration.
- Fix, small: treat a clip_properties row whose scale columns are all NULL like no row; carry
  the remembered scale when all the sources share it, otherwise drop it; add a testSongScale
  check that consolidates two clips made with Scale off.

**B. Low, SC-362: in a staged 1.39 Set a new MIDI clip stops following the Set's key map.**
- Steps: on a MIDI track run project.insertKeyEvent {pos:0, scale:{root:2, scale:"minor",
  mask:1453}}, then clip.create, then engine::readClipDetails. In a plain Set the clip follows
  the key map (D Minor, not local). In a staged Set with Scale on, the clip gets a local C Major
  from project_scale_mode; the key event and any tuning tied to it through key_map_tunings no
  longer reach it, and clipTuning (clip_commands.cpp near 698) stops carrying the tuning when the
  clip is copied.
- Cause: clipCreateApply always writes an active local scale from project_scale_mode and never
  reads key_map; localProperties (engine/clip_details.cpp near 134-137) lets a local scale
  replace the key map's and clears the tuning.
- **The lead's ruling for B:** a Set without any key event behaves exactly as Live 12: a new MIDI
  clip takes the Control Bar's scale when Scale Mode is on. A Set whose key map has an event
  covering the new clip's position is using ADI's own addition (ADR-0178), and there the key map
  governs: the new clip gets NO local scale, follows the key map and keeps its tuning, as on
  main. Change nothing visible for this (what the Control Bar shows over a key map is a later
  question, recorded by the lead). Add a check for both cases.

Fix exactly A and B on codex-work/control-bar, each with its check, then a new ready line.

## 3. SC-230 and every later branch: how to publish while your push has no login

Your new session cannot push code; the lead has told the owner (it needs a GitHub login in that
session's settings, or the earlier session). Until that is solved, publish the way you did for
Control Bar: put the change on the log branch as patch files and give the tree id, and the lead
rebuilds it and checks the tree byte for byte. If one large patch is refused, split it: one
patch file per source file, under adi_daw/collab/basics/patches/<branch-name>/, with a line
that gives the base revision, the order to apply them and the final tree id.
For SC-230 the base is 0f534e472 and your tree is c9b1be6a7.
