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

## For win

(Questions and items to be parked here)

---

