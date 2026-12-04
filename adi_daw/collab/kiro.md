# Kiro Log

**Chain:** Audit leftovers from PR #859 (merge 21e5aaab6)

---

## Item 1: ad23a12f8 - Sub-tick loop recording

**Claim:** Loop-recording passes shorter than one tick are stored as time-based clips.

**Verification:** CORRECT. Code inspection of `src/adi/recording_commands.cpp:recordedImage()` (lines 348-397) confirms:
- When `exactRecordingTick()` returns `nullopt` for either boundary (sample cannot be represented exactly on the tick grid)
- Or when both boundaries are representable but don't form a valid interval (`*firstTick<*lastTick` fails)
- The clip uses `time_base=1` with `pos_ns`/`length_ns` (time-based)
- Otherwise: `time_base=0` with `pos_ticks`/`length_ticks` (tick-based, musical)

**Existing test:** `test_recording_commands.cpp:recoverSubTickLoopTail()` line ~2027 already validates this:
```cpp
check(committed.ok && db.execAndGet("SELECT count(*) FROM clips c JOIN audio_clips a ON a.clip_id=c.id "
      "WHERE c.lane_id IS NOT NULL AND c.time_base=1 AND a.src_start_frames=131 AND a.src_len_frames=1").getInt()==1,
      "F3: a recovered one-frame corrected tail fits exactly in a linear take lane");
```

**Conclusion:** Behavior is correct. Sub-tick passes correctly become time-based clips to preserve exact sample positions. No fix needed.

---

## Item 2: e3cc7d153 - MIDI mappings after Undo of Delete Clip

**Claim:** After Undo of Delete Clip, nothing visibly refreshes the live MIDI mappings.

**Investigation:** Commit e3cc7d153 added code to capture/restore `controller_maps` rows with `target_kind='clip'` during clip delete/undo (`clip_image.cpp`). The database state is correctly handled.

**Question for win:** The claim suggests runtime state doesn't refresh. This requires testing with:
1. Create a clip with a MIDI CC mapping to one of its parameters
2. Delete the clip
3. Undo the deletion
4. Test if the MIDI CC still controls the parameter

Without the UI running, I cannot verify whether the live mappings actually go stale. The database restoration is correct, but there may be a missing refresh call to reload the mapping state in the engine/UI after undo.

**Status:** Needs UI testing to confirm whether fix is required. Parked for win.

---

## For win

(Questions and items to be parked here)

---

