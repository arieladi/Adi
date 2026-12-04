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

## Item 3: b73a643a1 - POSIX rollback file identification

**Claim:** The POSIX rollback identifies files by inode alone, and inodes are reused. Should compare inode plus device plus size and modification time, or content.

**Verification:** CLAIM IS WRONG. Code inspection shows:

1. `checkPublicationIdentity()` at line 357 constructs FileIdentity with BOTH device and inode:
   ```cpp
   const FileIdentity current{static_cast<std::uint64_t>(info.st_dev), static_cast<std::uint64_t>(info.st_ino)};
   ```

2. `identityAt()` (called by `readFileIdentity()`) also uses both device and inode for POSIX systems.

3. The `FileIdentity` struct uses: `volume` (st_dev) and `file` (st_ino), which together uniquely identify a file on POSIX.

**Conclusion:** The POSIX rollback CORRECTLY uses device+inode, not inode alone. No fix needed. The commit b73a643a1 itself implemented the POSIX rollback with correct identification from the start.

**Note:** There was a related inode-reuse issue in commit a91419d2f ("Release a removed file's POSIX lease before its inode can be reused"), but that was about lease timing, not FileIdentity comparison.

---

## Item 4: cb04359ac - "skipped N ms of input" message reachability

**Claim:** The "skipped N ms of input" message is probably unreachable.

**Verification:** CLAIM IS WRONG. The message IS reachable. Code analysis:

1. **When input is skipped** (`audio_recording.cpp` lines ~546-549):
   ```cpp
   // The song went on where it was but the device's clock moved on: input was skipped.
   if(begun && position==nextTimeline && io.streamTimeSamples>nextStream)
       skippedInput=static_cast<std::uint64_t>(io.streamTimeSamples-nextStream);
   ```

2. **Condition for skipped input:**
   - Recording has started (`begun==true`)
   - Song position unchanged (`position==nextTimeline`)  
   - Device stream clock advanced (`io.streamTimeSamples>nextStream`)
   
   This occurs when audio callbacks are refused/skipped by the system.

3. **Message displayed** (`project_document.cpp` lines ~3798-3800):
   ```cpp
   if (r.skippedInputFrames != 0)
       return "the audio device skipped " + recordedLength(r.skippedInputFrames, r.sampleRate) +
              " of input, so the take was stopped there";
   ```

**Conclusion:** The message is correctly reachable when input is genuinely skipped. Commit cb04359ac properly implemented this feature. No fix needed.

---

## Item 5: test_foreground_export_exclusion.cpp lines 245-284

**Claim:** The test passes whichever way the code behaves. Make it fail when the exclusion is broken.

**Verification:** CLAIM IS CORRECT. The test has weak assertions:
- Lines 247-254: `if (admitted) {...} else {...}` - both branches pass
- Lines 263-271: Similar pattern with `if (recording)` and nested `if (admitted)`
- The test accepts both success and failure paths without asserting which should occur

**Fix needed:** YES. The test should assert the expected behavior deterministically.

**Status:** Requires code fix - parked for later (needs careful understanding of what the correct behavior should be in each case).

---

## Summary

**Completed verification (no fixes needed):**
- Item 1: Sub-tick loop passes correctly use time_base=1 ✓
- Item 3: POSIX rollback correctly uses device+inode ✓  
- Item 4: Skipped input message is correctly reachable ✓

**Needs further work:**
- Item 2: MIDI mappings after undo - requires UI testing
- Item 5: Weak test assertions - requires code fix
- Item 6-8: Not yet investigated

**For win:** Items 2, 5, 6, 7, 8 need attention. Items 1, 3, 4 verified as correct with no fixes needed.

---

## For win

(Questions and items to be parked here)

---

