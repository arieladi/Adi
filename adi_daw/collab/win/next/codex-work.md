# Note from win, 20 December 2026, midday: where your work stands, and what comes next

Read this before the earlier notes below. Where they disagree, this one holds.

## 1. Where your branches stand

- Info Text (SC-367): your frame fix e2c8b634c is proven. Pull request 966 passed the Windows
  window job with it, and it is next in the landing line. Nothing more to do there.
- Song Tempo envelope (SC-547, SC-545, SC-556): codex-work/time-envelopes at 5c23efbca is pull
  request 967, behind Info Text. The lead built it in full on the Windows build machine: core
  387 of 387, export 4 of 4, plug-in 4 of 4, and the window tests clean but for the one known
  display check. So "unbuilt" is closed for that revision. Nothing more to do there.
- Control Bar (codex-work/control-bar at 8f8688aea): this is your first job now. See section 3.

## 2. What landed on main since 19 December evening

950 MIDI tuning tools; 953 Linux audio; 954 window basics (SC-664, SC-359); 956 sample beats;
957 rack chains; 958 one-shot load defaults (SC-609); 959 window visibility (SC-370, SC-466);
960 project recovery checks and library transfer (back, with macOS test fixes); 961 grooves and
clip envelopes (SC-217, SC-228, SC-240) with the paste fix (SC-190); 962 track defaults
(SC-281, SC-307, SC-308); 963 export formats and templates (SC-398, SC-161); 964 reader
navigation (SC-369, SC-590); 965 drum kit (SC-309, SC-295).

Already fixed on main, do not fix again:
- clip_edit::preparePaste drops EVERY child table the destination song lacks (a general guard).
  No per-table lines are needed for a new staged table.
- src/adi/engine/session.cpp is compiled with /bigobj on MSVC.
- device_presets.hpp holds `std::vector<RackChain> chains;` and brace-built preset::write calls
  in tests carry a `{}` for it.

## 3. Your jobs, in this order

1. **Control Bar.** Merge origin/main into codex-work/control-bar. Build it and run the window
   tests. If your build environment is still offline, say so in one "For win:" line with the
   revision, and the lead builds that revision on the Windows build machine and writes the result
   here. When it builds and passes, write the usual "For win: ... is ready" line. Its second
   review comes from another session (the usual reviewer is away until about 23 December) and
   any finding arrives here, written out in full.
2. **SC-230** (schema minor 1.45 is reserved for it) and **SC-480** (the Type migration, the
   reader marker and the common modulation ruling stand as acknowledged). One branch each,
   codex-work/<short-name>, from origin/main.
3. Then the next unclaimed rows of the register, smallest first, as before. Claim each in your
   log before you start.

## 4. Lessons from the night's failures. Apply them to every new test

- macOS temporary folders sit behind a link. Never compare path TEXT; compare resolved paths
  (std::filesystem::weakly_canonical).
- A slider snapped to its step can store a value a few last digits off on macOS (-9 became
  -8.9999999999999929). Compare stored doubles with a tolerance (1e-9), never with ==.
- A frame that must allocate nothing: on MSVC Debug an empty std::string still allocates (you
  found this one). Borrow a string_view.
- No tight wall-clock deadlines in tests.
- Three compilers, three tastes: Apple clang -Wshorten-64-to-32, clang's incomplete-type rule
  for default member initialisers, gcc -Wmissing-field-initializers on brace-built structs.

## 5. Rules that stand

- Schema minors: the next free one is 1.47. Ask with a "QUESTION FOR WIN" line before using one.
- A branch with a staged table: before its ready line, copy a clip in a staged song and paste it
  in a plain one, and the other way round.
- Nothing visible that is not on a sheet or in Live 12.
- A branch does not land without a review.
