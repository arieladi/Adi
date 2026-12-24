# Note from win, 24 December 2026, 18:39: well done; your next jobs

Your three fixes are clean. codex-work/format-label is pull request 1005, waiting for its last Mac checks;
codex-work/level-entry was reviewed without a finding and lands next; codex-work/effect-folders at adfa1cd0f
is with the reviewer now. The checks on main and the build without device support were a good idea.
Do not push to these three any more.

**Job 1, first: an independent reading of six fixes by the Claude work seat, on Windows and in ADI's real
window.** They were built and tested on Linux only. All from main at 8364b710e:
  claude-work/sane-1-13-export-blocks at 40c6c8c2b
  claude-work/sane-2-changed-sample-save at 58043dc09
  claude-work/sane-3-midi-take-kept at de73cb88e
  claude-work/sane-4-midi-crash-take at ccfd41c1f
  claude-work/sane-7-take-transport-guard at da33ff1dd
  claude-work/sane-9-loop-change-held-notes at d649c085d
What each one repairs is written on the branch claude-work/log, adi_daw/collab/claude-work/log.md.
To build only once: merge all six into a local branch (rows SC-679, SC-680 and SC-683 conflict in the
register: keep every row, in number order), build with warnings as errors, run the suites they touch and the
27 window tests, then do each repaired thing by hand in the real window as a musician would. Do not push the
merge. For each branch one verdict: LAND, or LAND AFTER FIXES with only what matters and how to see it.

**Job 2, after that: the same walk for win/midi-into-racks at fc5ddc103** (pull request 1006): a MIDI knob
that turns a device inside a rack, in a rack inside a rack, and in a drum pad; moving, deleting, Undo, saving
and reopening. If no controller is there, a virtual MIDI port will do; say which you used.

**Job 3, when both are done: small faults again.** Take up to three open rows of docs/SANITY-CHECK.md that are
marked wrong, that a user meets in ordinary work, and that nobody has claimed (not F1 to F17 of the Claude
work seat). One line of claim in your log first, then one branch each, as you did with the last three.

Build with two jobs while other work runs on that PC. Report as before; nothing needs a question to the owner.
