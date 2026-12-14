# gemini — log

Permanent verification seat (`ADR-0252`): Linux environment (from 25 November: fresh Ubuntu 24.04 VM, GCC 12.4.0, Clang 14.0.6 + libstdc++ 12 via `--gcc-toolchain`, CMake 3.28.3, Ninja, 8 GB RAM / 2 vCPUs; 22–24 November entries were Debian 12, GCC 12.2.0, Clang 14.0.6, CMake 3.25.1). One branch per item (`gemini/<topic>`) cut from `main`, logged here on `gemini/log` for `win` to review and land. Only the `gemini` seat writes to this file. Newest entry at the top.

---

## 2026-12-14 — `gemini/df-e121` (DF-E121: POSIX rollback and Untitled cleanup digest verification)

- **For win:** `gemini/df-e121` (`f9e63b7c4`, branched from `origin/main` at `6dfd156a`) is pushed and ready for review. No PR opened, not merged. Nothing visible changes.
- **Design built (addressing `adi_daw/docs/DEFERRED.md` DF-E121 and every finding from the 4/5 Dec reviews of `basics/kiro-audit-859` and PR #873):**
  - `adi_daw/src/adi/media/publish_file.{hpp,cpp}`:
    - Added `blake3FileNoBlock()` (`O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK` + `S_ISREG` on POSIX; `FILE_FLAG_OPEN_REPARSE_POINT` + `rejectReparse` on Windows; refuses `audio::onAudioThread`).
    - Added 3-arg `removePublishedFile(path, expected, expectedDigest)` (refuses empty digest on POSIX; delegates to exclusive `DELETE` handle on Windows). On POSIX, `removePublishedPosix` opens `directory/leaf` directly with `O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK` (no preceding `fstatat` short-circuit, so FIFOs genuinely hit `O_NONBLOCK`), verifies `S_ISREG`, identity, and BLAKE3 **before** creating `.adi-rollback-*` or moving the entry (zero displacement of an inode-reusing or replaced file), keeps that single local `precheck` descriptor open only across `renameExclusiveAt` into `.adi-rollback-*` (pinning the inode against recycling during capture; zero descriptors held after return), checks `checkPublicationIdentity(stage)` and `st_size`/`st_mtim` unchanged (re-hashing inside `stage` with `O_NONBLOCK | O_NOFOLLOW` only if modified), then unlinks.
    - Verified published destinations in `publishedResult()` via `identityAtNoFollow()` (`::lstat` on POSIX; `FILE_FLAG_OPEN_REPARSE_POINT` + bounded `transientRename` retries on Windows), failing only on definitive mismatch/symlink/missing file (preserving `PublishStatus::published` with `durabilityConfirmed = false` and warning if a Windows sharing error persists).
    - Added opt-in `digest` / `captureDigest` / `expectedDigest` on `PublishHooks`/`ReplaceHooks`/`PublishResult` so callers with an existing BLAKE3 do zero extra publish hashing, and POSIX `RetryOwnCopy` clears its prior copy via 3-arg `removePublishedFile`.
  - `adi_daw/src/adi/media/published_rollback.hpp`, `collect_export.cpp`, `recording_commands.cpp`, `project_files.cpp`:
    - Stored BLAKE3 digests in `PublishedRollback::File`, `UntitledMedia::Publication`, and `Store::CopyState::OriginalMedia`; all media publishers pass their already-computed BLAKE3 via `hooks.digest` (zero extra publish hashing).
    - Fixed `UntitledMedia::~UntitledMedia()` and `Store::switchToCopy()`'s `Untitled` `originalMedia` cleanup to use 3-arg `removePublishedFile` on POSIX; definitively refused (`state_not_recoverable`) Untitled entries are erased from the retry map so `ProjectDocument::tick()` never spins re-hashing them.
    - Captured `CopyState::digest` only on POSIX `saveAs`/`firstSave` inside `writeFileCopy` (off the UI thread; zero dead hashing on `Save a Copy`, `Backup`, `sessionCopy`, `templateInstance`, or Windows), and checked `pending` source revision under `writerGate` ahead of `Store::open(output)` in `switchToCopy` so a stale copy is not rewritten by a WAL toggle before `RetryOwnCopy`.
  - `adi_daw/src/adi/store.hpp`, `project_files.cpp`, `ui/project_document.cpp`:
    - Moved `Untitled` cleanup off the UI thread into `ProjectDocument::advanceSave()`'s existing `SaveJob::retirement` background worker via `Store::takeUntitledCleanup()` / `Store::restoreUntitledCleanup()`.
- **Failing-first and mutation proof (zero skipped or hollow tests):**
  - On unmodified `origin/main` (`6dfd156a`), the new tests reached every case with zero `NOTE:` skips and failed: `adi_collect_export_tests` (`4` failures: `inodeReuseDuringCollectRollback` x2, `swapAfterRenameIsRefused` regular swap + symlink-to-moved-original swap) and `adi_project_replace_tests` (`3` failures: `untitledCleanupUsesDigest` inode reuse + symlink after calling `finishUntitledSave()`, `untitledRollbackUsesDigest` `~UntitledMedia` inode reuse).
  - `digestRemovalAndFifo` (forked child + `alarm(2)` watchdog with the FIFO's real `lstat` `(st_dev, st_ino)`): temporary mutation removing `O_NONBLOCK` from `removePublishedPosix` failed in 2 s (`exit=1`), and removing `O_NONBLOCK` from `blake3FileNoBlock` also failed in 2 s (`exit=1`).
  - `collectUnderLowFdLimit` exercises both 80-file Collect and Save success and 80-file full rollback under `RLIMIT_NOFILE = 64`.
- **Large-song benchmark (16 x 16 MiB = 256 MiB audio, 300 clips, RelWithDebInfo `-O2` Clang 18 ASan/UBSan, back-to-back median of 3):**
  - Async First Save (`ProjectDocument::startSave`): UI total `214.5 ms -> 199.8 ms`, UI max tick `122.0 ms -> 124.2 ms` (zero 256 MiB hashing on UI thread), wall `1284.7 ms -> 1480.0 ms` (+195.3 ms on background retirement worker).
  - Async Save As (`ProjectDocument::startSave`): UI total `132.7 ms -> 124.9 ms`, UI max tick `120.6 ms -> 116.3 ms`, wall `264.8 ms -> 245.2 ms`.
  - Sync First Save (`Store::saveUntitledAs` + `finishUntitledSave`): save `2378.5 ms -> 2355.4 ms`, `finishUntitledSave` `18.8 ms -> 232.6 ms` (1-pass 256 MiB BLAKE3 verification, run off the UI thread in async First Save).
  - Sync Save As (`Store::saveAs`): `159.6 ms -> 156.0 ms`.
- **Verification (`-DADI_WERROR=ON` on Clang 18 and GCC 13, `-Wshadow` clean across all 7 modified TUs):**
  - Clang 18 ASan/UBSan (`adi_daw/build-sanitize`): `adi_collect_export_tests` (`179/179`), `adi_project_replace_tests` (`73/73`), `adi_project_files_tests`, `adi_recording_commands_tests`, `adi_store_tests`, `adi_settings_tests`, `adi_render_queue_tests`, `adi_ui_document_tests` all PASS; `bash adi_daw/tools/run_sanitizers.sh` `30/30` PASS (`16.65s`).
  - GCC 13 (`adi_daw/build-ui`): all `8/8` suites above PASS (`adi_collect_export_tests` `179/179`, `adi_project_replace_tests` `73/73`).
  - Validators: all `6/6` `adi_daw/tools/validate_*.py` PASS (`0` problems).

---

## 2026-12-14 — Pre-landing reviews: PR #900 (`land/second-13-December-2026`), `codex/device-cards` (4 cards), `claude/sc-big-565`

Verification build environment (Linux x86_64):
- `arieladi/Adi`: GCC 13.3.0, `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=ON` (and headless `-DADI_WERROR=ON -DADI_WITH_PD=ON` for `claude/sc-big-565`), Xvfb headless UI tests + standalone C++ DSP/recording probes + GitHub Actions CI inspection.

### 1. `arieladi/Adi` — PR #900 (`land/second-13-December-2026`, reviewed at `b685f160f` since `273cbfd29`; follow-up `a9b78bdc6` also checked)

- **Verdict:** **LAND AFTER FIXES** at `b685f160f`; **LAND** at `a9b78bdc6` (which fixes the one blocker below, pending completion of its Windows CI leg).
- **Build & tests (`-DADI_WERROR=ON`, at `b685f160f`):** `adi_ops_tests` (`3.34s`), `adi_strip_meter_tests` (`0.34s`), `adi_mixer_tests` (`26.03s`), `adi_ui_seams_tests` (`17.53s`), `adi_ui_document_tests` (`132.68s`), `adi_ui_shell_tests` (`161.73s`, `7,854` checks / `0` failures via `ctest` under Xvfb), and `6/6` `adi_daw/tools/validate_*.py` (`0` problems) all PASS locally. CI on `b685f160f`: `GUI shell / ubuntu-latest`, `GUI shell / macos-latest`, `sanitizer suites (clang · ASan + UBSan)`, `operator new suites (gcc · ASan)`, `zero warnings + hardened libstdc++ (gcc & clang)`, `ubuntu x86_64` (gcc & clang), `ubuntu arm64`, `ubuntu i386`, `s390x`, `Windows research acceptance fixtures`, and all validator legs PASS; `GUI shell / windows-latest` (job `151598432599`, run `49273726551`) FAILED in `test_ui_shell.cpp` only (`adi_ui_shell.lib` itself built with `0` warnings under MSVC `/W4 /WX`).
- **Finding at `b685f160f` (High — breaks Windows MSVC `/W4 /WX` build; fixed in `a9b78bdc6`):**
  1. `adi_daw/tests/test_ui_shell.cpp:3823` (`for (int x = 0; ...)` hides `const int x` at `:3674`) and `adi_daw/tests/test_ui_shell.cpp:47345` (`engine::Transport driver;` hides `engine::Transport driver;` at `:43838`): MSVC `/W4 /WX` fails with `C4456` / `C2220`. Confirmed in job `151598432599` logs. Commit `a9b78bdc6` renames them to `px` and `restartDriver` inside their own blocks with no other change.
- **Verified both sides' behaviour survived across all 6 merged files (`c5fb64019` + `b685f160f`):**
  - `adi_daw/src/adi/ui/project_document.cpp:2873-2900` (`finishInsert`): keeps both `SC-668` song-folder-first `Defaults` search and non-internal default preset `parameters`/`state` clearing.
  - `adi_daw/src/juce/ui_arrangement.cpp:756-856, 10703-10729, 12384-12407, 12474-12477`: `b685f160f` removes the shadowed `safe` in `ScrubArea::menu` (`:841`), reusing outer `safe` (`:775`); `mouseDrag` keeps both `SC-575` `moveOntoReturn` and `SC-567` `takesContent` / `clipsAcross`; `previewSampleDrop` and `filesDropped` keep both `SC-567` empty-track conversion and mixed audio+MIDI drops.
  - `adi_daw/src/juce/ui_mixer.cpp:1661-1698` (`paintMeter`): combines `SC-640`/`SC-644` two-tone peak + clamped `RMS * sqrt(2)` gradient and red clip cap with `SC-622` switched-off group grey metering (no red clip cap when `off`).
  - `adi_daw/src/juce/ui_settings.cpp:464-490, 596-597, 637-638, 652-664, 814-818`: keeps `restoreWarnings` (`Display & Input`) alongside `SC-651` `cancelPluginScan` and `pluginScanSpinner` (`Plug-Ins`).
  - `adi_daw/src/juce/ui_shell.cpp:2295-2308, 4846-4988`: `frame()` keeps both `tapPlayAtMs_` and `hasSeparateCueOutput`. The one new product change in `dropMidiFiles` (`:4878`: `first->id == existingTrack ||`) safely allows a single- or multi-track MIDI drop onto an empty audio track: non-empty audio / return / group / master tracks are rejected by `kindChangeFor` at `:4854`, valid empty audio tracks prepend `kindChange` before clip creation at `:4968` inside one atomic Undo step (`"Import MIDI File"`), subsequent SMF tracks land on following MIDI tracks (skipping other audio tracks) or new MIDI tracks via `newTrack()`, and multi-file `separate` drops clear `destinations` for `fileIndex > 0`.
  - `adi_daw/tests/test_ui_shell.cpp`: keeps both `SC-671` + `SC-567` in `midiFileDrop`, `SC-574` + `SC-567` in `audioDrop`, `SC-567` `"Drop Clip(s)"` in `clipToTrack`, `SC-622` + `SC-640/644` in mixer meters, and `juce::SoftwareImageType{}` on the Vocoder meter.

---

### 2. `arieladi/Adi` — `codex/device-cards` (4 commits `8f142ed8e..c57d84109` on `641aa917b`; Multiband Dynamics left out) — **LAND AFTER FIXES**

- **Per-card verdicts:**
  - **Reverb (`8f142ed8e`) — LAND**
  - **Saturator (`888e2c2eb`) — LAND**
  - **Auto Filter (`eb62b566b`) — LAND AFTER FIXES**
  - **Delay (`c57d84109`) — LAND**
- **Sound path & legacy parity:** `git diff 641aa917..c57d8410 -- adi_daw/src/adi/ adi_daw/pd/` is empty (`0` lines changed; only 7 UI/test files touched), so audio output is byte-identical before and after on all four devices.
- **Build & tests (`-DADI_WERROR=ON`):** All `11/11` device/host suites PASS (`adi_auto_filter_tests`, `adi_auto_filter_pd_tests`, `adi_delay_tests`, `adi_delay_pd_tests`, `adi_reverb_tests`, `adi_reverb_pd_tests`, `adi_saturator_tests`, `adi_saturator_pd_tests`, `adi_builtin_devices_tests`, `adi_builtin_value_tests`, `adi_pd_native_devices_tests`), `adi_ui_shell_tests` PASS (`153.12s` via `ctest` under Xvfb), `6/6` `validate_*.py` PASS (`0` problems); GitHub Actions `adi_daw` (`49244468000`) and `Step 7 UI` (`49244462687`, macOS/Windows/Ubuntu) all green.
- **Verified clean:**
  - **Reverb (`8f142ed8e`, `adi_daw/src/juce/builtin_cards/reverb.hpp`):** All 32 `Reverb.pd` parameters reachable with zero overlap; three paired gesture pads (Input Low/High Cut, Spin Rate/Amount, Diffusion Low/High Shelf) invert drag axes cleanly; `Freeze` + `Flat` disables and flattens both shelves; v1 `separateEdges` (`LowCut`/`HighCut` independent frequency lanes) preserved with 5 handles (`all=5`, `loOnly=4`, `hiOnly=4` verified by probe).
  - **Saturator (`888e2c2eb`, `adi_daw/src/juce/builtin_cards/saturator.hpp`):** All 19 `Saturator.pd` parameters reachable across all 8 curves; `Bass Shaper` reveals `Threshold`, `Waveshaper` reveals the 6 shaper controls while narrowing the Colour row; `Colour` gates `Base`/`Freq`/`Width`/`Depth`; `DC` and `HQ` follow the existing card convention for context-menu toggles; transfer curve stays in `[0, 1]` across all 24 `(curve x post-clip)` combinations.
  - **Delay (`c57d84109`, `adi_daw/src/juce/builtin_cards/delay.hpp`, `ui_builtin_cards.{hpp,cpp}`):** All 27 `Delay.pd` parameters reachable across all 8 `{Link, LSync, RSync}` states and all 6 `RateMode`s; `L Offset` and `R Offset` stay independent when linked; sparse `positions` (`0, 1/15..5/15, 7/15, 1`) expose the 8 standard beat buttons (`1,2,3,4,5,6,8,16`) while preserving older songs' 16-step wire scale (e.g. `7` sixteenths `6/15` keeps playing and lights no wrong button); `Morph` disables on `S&H` and `Wander`; `Filter` off disables `Freq`/`Width`/`Filter Mod` and removes the drag handle; filter drag inversion exact (`< 1e-5`).
- **Auto Filter (`eb62b566b`) findings (all reproduced via standalone probe against `auto_filter.hpp` and `AutoFilterPath`):**
  1. **High — `Vowel` mode hides `Morph` (`"5"`) completely and binds the display handle's Y axis to `Res` (`"4"`) instead of `Formant` (`"8"`):**
     - `adi_daw/src/juce/builtin_cards/auto_filter.hpp:61-65` (`filter_card::resolve`) omits `Filter::Vowel` from the `id == "5"` condition (`if (id == "5" && t != Filter::MorphFilter && t != Filter::NotchLP && t != Filter::Comb) return {};`), while `face.complete = true` suppresses the fallback dial strip. In `Vowel` mode (`Type = 9`), `Morph` (`"5"`) is unreachable on both tabs (`VOWEL_MORPH_REACHABLE: 0`), and `Res` (`"4"`) + `Formant` (`"8"`) are shown instead of `Formant` + `Morph`. Yet `AutoFilterPath` actively uses `Morph` in Vowel mode to normalize formant gain (`adi_daw/src/adi/dsp/auto_filter.cpp:173-185`: `weight * (1 - m) + m / 3`; measured on an `800 Hz + 2900 Hz` input at Formant `0`: `rms(Morph=0%) = 0.848092` vs `rms(Morph=100%) = 0.713459`, `diff = 0.134633`), matching the reference manual where `Vowel` replaces `Resonance` with `Formant` and includes `Morph`.
     - `adi_daw/src/juce/builtin_cards/auto_filter.hpp:82-86` (`filter_card::handles`) binds Y to `"4"` (`Resonance`) for every type except `Resampling`, so in `Vowel` mode dragging the display point vertically edits `Res` instead of `Formant` (`VOWEL_HANDLE: x='7' y='4'`). In the reference device, Vowel's handle drags `Pitch` and `Formant`.
     - **Fix:** In `Vowel` mode (`t == Filter::Vowel`), bind the two right-of-Pitch slots to `Formant` (`"8"`) and `Morph` (`"5"`) (instead of `Res` and `Formant`), and set the handle's Y parameter to `"8"` (`Formant`).
  2. **High — Sidechain tab has no `Audio From` source selector on the card:**
     - `adi_daw/src/juce/builtin_cards/auto_filter.hpp:25-35` and `adi_daw/src/juce/ui_builtin_cards.cpp:447-490`: `card.sidechain` (`Audio From` popup button opening `sidechainMenu()`) is only built and placed inside `if (card.profile == &builtin_card::multibandDynamics)`. Auto Filter declares `.inputs = 4` (`adi_daw/src/adi/builtin_catalog.cpp:24`) and presents a `Sidechain` tab with `External` (`"33"`), `Listen`, `Mix`, `Gain`, `Mono`, and sidechain EQ, but turning `External` ON shows no source chooser or active-source readout on the card (reachable only through the title-bar right-click menu).
     - **Fix:** Expose the `Audio From` sidechain selector button on Auto Filter's Sidechain tab (`s.index[0] == 1`), enabled when `External` (`"33"`) is on.
  3. **Medium — Inactive modulation and sidechain controls stay enabled despite having zero effect in DSP:**
     - `adi_daw/src/juce/builtin_cards/auto_filter.hpp:70-80` (`filter_card::enabled`): `Spin` (`"19"`) stays enabled when `LfoWave` (`"15"`) is `Wander` or `S&H`, and `Shape` (`"16"`) stays enabled on `Wander`, even though `adi_daw/src/adi/dsp/auto_filter.cpp:76, 85, 114, 290` ignores them completely (`dspDiff = 0.000000000` across `0%` vs `100%`; the reference manual notes `Spin` is greyed out on `Wander`/`S&H`, and `Shape` becomes `Smooth` on `S&H`). Likewise `SCGain` (`"35"`) stays enabled when `External` (`"33"`) is off, even though `adi_daw/src/adi/dsp/auto_filter.cpp:259-262` multiplies `scGain` by `external = 0` (`dspMaxDiff = 0.000000000` between `-24 dB` and `+24 dB`).
     - **Fix:** In `filter_card::enabled`, disable `"19"` when `wave >= 6`, disable `"16"` when `wave == 6`, and disable `"35"` when `value(d, "33") < .5`.

---

### 3. `arieladi/Adi` — `claude/sc-big-565` (`294885ee8`, on `76a640094`) — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_recording_commands_tests` (`17.42s`), `adi_ui_document_tests` (`93.42s`), and `6/6` `adi_daw/tools/validate_*.py` (`0` problems) all PASS locally; GitHub Actions `Step 7 UI` (`49142262237`, macOS/Ubuntu/Windows) green.
- **Verified (`SC-565`):**
  - `adi_daw/src/adi/ui/project_document.cpp:96, 144-166, 191-194, 258-282` and `adi_daw/src/adi/recording_commands.cpp:423, 438-440, 814-844, 936`: `Track::Held::pass` preserves held-note ownership across wraps; `owner`, `shownIndex`, and `unwrap` compute exact played duration, release velocity, and post-wrap expression timestamps across one or multiple wraps; `recordedMidiImage(..., loopPass = true)` relaxes only the loop-pass upper bound while keeping linear takes strictly bounded; `addLoopMidiNotes` trims duration and filters post-end `note_expression` points to `take.length - note.start` whenever `landing.clip != take.clip` (merged into an existing clip).
  - Standalone adversarial probe against `ProjectDocument` + `Session` verified all 6 cases:
    1. Multi-wrap hold across 2 loop passes (`0.8` beat onset, pass-2 `0.1` expression, pass-2 `0.2` release): recorded `clipLen = 1.0`, `start = 0.8`, `dur = 1.4` beats, `relVel = 64`, `expr0_t = 1.3` beats.
    2. Playback before and after clip extension: unextended clip cuts cleanly at sample `24000` (`1.0` beat); after turning clip loop off and resizing to `3.0` beats, playback sounds onset at `19200` and releases at exact sample `52800` (`2.2` beats) with `relVel = 0.504` (`64/127`).
    3. Stop while still held in pass 1 (`1.2667` beats): closed at Stop (`dur = 0.4667` beats, `relVel = 0`, `expr0_t = 0.3`).
    4. Record Quantize (`1/16`) + wrap: onset snapped to `0.75`, full played duration `0.40` and expression `0.30` preserved.
    5. Pre-loop start (`0`, loop `[1, 2]`, onset `0.5`, release `0.2` into pass 1): `clipLen = 2.0`, `dur = 1.7` beats, `relVel = 64`.
    6. Merge into existing same-length clip: duration clipped to `0.2` beats and post-wrap expression dropped (`exprCurves = 0`); linear `prepareMidiLinearCommit` still rejects overlong notes (`"MIDI recorded note lies outside the take"`).

---

## 2026-12-14 — `gemini/replace-test-chance` (`adi_project_replace_tests` DF-E12 (c) flake)

**For win.** Pushed `gemini/replace-test-chance` @ `0acc7145` (from `origin/main` @ `6dfd156a`; no PR, no merge).

- **Reproduced before fix (overlayfs over ext4 `/tmp`; `/dev/shm` tmpfs uses monotonic inodes and skips DF-E12 cleanly with `63/63`):**
  - Unmodified `adi_project_replace_tests` alone: `0/15` failures on Clang 18 ASan/UBSan (`5.8–6.3 s`), `0/10` on GCC 13 non-ASan (`5.4–6.3 s`).
  - Unmodified binary under load: **`3/15` failures** on Clang 18 ASan/UBSan (`4` CPU + `4 x 1 MB` `fsync` + `2` concurrent `adi_project_files_tests`), and **`1/10` failures** on GCC 13 non-ASan (`4` CPU + `8 x 2 MB` `fsync`, zero other ADI processes), all tripping `"a project created on the inode number a replace's rename freed opens at once, during its folder sync"`.
  - Isolated diagnostic probe separating `Store::create` open status vs elapsed time vs direct `ProjectFileLease::createShared` (`210` iterations across alone, CPU+`fsync` only, concurrent `adi_project_files_tests` only, and combined load): `Store::create` on the freed inode had **`0` open failures** (`186/186` reused attempts opened with `StoreError::Ok`), while **`22` attempts exceeded `500 ms`** (`502–726 ms`, including `1/40` with CPU+`fsync` only and `21/84` under combined load). Direct `ProjectFileLease::createShared` on the freed inode during `syncDirectory` succeeded `206/206` times with **`0` failures and `max = 0 ms`**.
  - Matches both CI logs: Dec 9 (`48304961283` attempt 1, `gcc`) took `4.59 s` vs `3.68 s` (`+0.91 s`, ruling out a `2 s` lease wait timeout) while `adi_project_files_tests` slowed `6.81 s -> 15.08 s`; Dec 14 (`49248054966` attempt 1, hardened `clang`) took `7.78 s` vs `4.34 s` while `adi_project_files_tests` slowed `8.49 s -> 12.98 s`.
- **Verdict & fix (test only — product is sound):** `media::replaceFile` (`publish_file.cpp:975`) already releases the freed inode's exclusive lease before `syncDirectory`, and no real song fails to open. Only the test's `< 500 ms` wall-clock assertion on full `Store::create()` (which executes 72-table `schema.sql` DDL + journal/WAL `fsync`s) was wrong. Updated `adi_daw/tests/test_project_replace.cpp` (`createDuringSync` / `recycledInodes`) to probe the freed inode's existing `.lock` file directly with non-blocking `flock(LOCK_EX | LOCK_NB)` (without `O_CREAT`, so it cannot steal the freed inode) at entry to `syncDirectory` before `Store::create()`, asserting `createDuringSyncLeaseFree && createDuringSyncOpened`.
- **Verification (`-DADI_WERROR=ON`, pinned SQLite 3.55.0):**
  - Mutation check: temporarily disabling `lease.reset()` at `publish_file.cpp:975` still fails the exact check immediately (`FAIL -- 66 checks, 1 failure(s)`).
  - Post-fix stress: **`20/20` PASS** (`0` failures, all 66 checks) on Clang 18 ASan/UBSan under the exact load that failed `3/15`; **`15/15` PASS** (`0` failures, all 66 checks) on GCC 13 non-ASan under the exact `fsync` load that failed `1/10`; clean on `/dev/shm` tmpfs (`63/63`).
  - Compiles with zero warnings on Clang 18 (`-DADI_WERROR=ON` + `-Wshadow`) and GCC 13 (`-DADI_WERROR=ON`); `adi_project_replace_tests` + `adi_project_files_tests` PASS on both; `run_sanitizers.sh` `30/30` PASS; `6/6` `validate_*.py` PASS (`0` problems).

---

## 2026-12-14 — Merged `origin/main` into `land/second-13-December-2026` (PR #900)

**For win.** Normal-pushed `land/second-13-December-2026` @ `c5fb6401` (merged `origin/main` @ `ff98a3dc` — carrying PR #898, PR #899, and PR #893 — into `273cbfd2`; no force push, no merge).

- **Conflict & semantic resolutions (both sides' behaviour and tests kept):**
  1. `adi_daw/src/adi/ui/project_document.cpp` (`finishInsert`): kept `SC-668` song-folder-first `Defaults` search alongside clearing saved `parameters`/`state` for non-internal default presets.
  2. `adi_daw/src/juce/ui_arrangement.cpp` (`previewSampleDrop`): kept `SC-567` `(existingTrackOnly || !view.root.takesContent(track->id, false))` check alongside mixed-drop `files - midiFiles == 1`.
  3. `adi_daw/src/juce/ui_mixer.cpp` (`paintMeter`): combined two-tone peak + `RMS * sqrt(2)` gradient metering and red clip cap with `SC-622` switched-off group grey metering.
  4. `adi_daw/src/juce/ui_settings.cpp`: kept `restoreWarnings` button (Display & Input) alongside `SC-651` plugin scan spinner and Cancel button.
  5. `adi_daw/src/juce/ui_shell.cpp` (`dropMidiFiles`): included `first->id == existingTrack` in `destinations` so an empty audio track converted via `SC-567` `kindChange` receives the dropped MIDI clip while preserving `SC-671` multitrack MIDI placement on subsequent tracks.
  6. `adi_daw/tests/test_ui_shell.cpp`: kept both `SC-671` + `SC-567` checks in `midiFileDrop`, both `SC-574` + `SC-567` checks in `audioDrop`, and aligned the three `SC-567` `clipToTrack` undo-label checks with Live 12's `"Drop Clip(s)"` label from `4bd93829`.
- **Landing fixes preserved from `main`:** `[[maybe_unused]]` on `builtinVocoderMeters` (`adi_daw/src/juce/builtin_host.cpp:912`) and `juce::SoftwareImageType{}` in the Vocoder meter check (`adi_daw/tests/test_ui_shell.cpp:30636`).
- **Checks (`-DADI_WERROR=ON`, pinned SQLite 3.55.0):**
  - `77/77` device, Pd, migration, automation, store, SMF, `sc-research`, and PR #899/#893 headless suites PASS under Clang 18 ASan/UBSan (`0` failures).
  - `adi_daw/tools/run_sanitizers.sh`: `30/30` PASS.
  - JUCE build (`-DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`): `adi_app` built clean; `11/11` headless UI & play-render suites PASS (`adi_ui_shell_tests` — all 7,835 checks, `0` failures — `adi_ui_appearance_settings_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `adi_ui_stack_model_tests`, `adi_ui_mix_functions_tests`, `adi_ui_seams_tests`, `adi_ui_shared_spectrum_tests`, `adi_ui_eq_pages_tests`, `adi_ui_triggered_scope_tests`, `adi_play_render_tests`); `6/6` Linux Xvfb real-window save & export probes PASS (`adi_ui_read_only_save_tests`, `adi_ui_save_copy_tests`, `adi_ui_quit_export_tests`, `adi_ui_export_drop_tests`, `adi_ui_export_doors_tests`, `adi_ui_export_batch_midi_tests`).
  - All `6/6` `adi_daw/tools/validate_*.py` PASS (`0` problems); `0` conflict markers.

---

## 2026-12-14 — Pre-landing reviews: `codex/eq-eight-click`, `codex/multiband-dynamics-card`, `gemini/preset-bar`, PR #900 (`land/second-13-December-2026`)

Verification build environment (Linux x86_64):
- `arieladi/Adi`: GCC 13.3.0, `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=ON` (pinned SQLite 3.55.0 for PR #900), Xvfb headless UI tests + standalone C++ DSP probes (`-Wall -Wextra -Wconversion -Wshadow -Wunused-parameter -Werror -ffp-contract=off`).
- `arieladi/Audio-Plugins`: GCC 13.3.0, `MinSizeRel` (`-Os -Werror`), Xvfb test execution + standalone C++ `PresetBar` probe + GitHub Actions CI run checks.

### 1. `arieladi/Adi` — `codex/eq-eight-click` (`ec594c5ae`, on `0facde6c`) — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_eq_eight_tests` (`89/0`), `adi_eq_eight_pd_tests` (`101/0`), `adi_pd_zero_delay_tests` (`102/0`), `adi_pd_native_devices_tests` (`291/0`, `EQEight.pd max-error 0`). Compiles cleanly under strict `-Wall -Wextra -Wconversion -Wshadow -Wunused-parameter -Werror -ffp-contract=off`.
- **Verified:**
  - `adi_daw/src/adi/dsp/eq_eight.hpp:33`, `eq_eight.cpp:95-118, 129-131, 179-188, 275`: `Band::steep` triggers a 5 ms bank crossfade whenever an active band switches between a four-section steep cut (`LowCut48`/`HighCut48`) and a one-section type, keeping unrelated bands' states intact and offsetting `fade_` by `-double(delay / 2) / (.005 * rate_)` in `HQ = 1` so the new filter reaches the half-band decimator's center tap before blending begins.
  - Standalone click sweep (`220 Hz` and `1000 Hz`, `HQ 0/1`, `Stereo`/`L-R`/`M-S`, `Q = 0.71` and `Q = 10` with a second active band, and rapid 2 ms mid-fade toggles): every `LowCut48`/`HighCut48` transition stays within `0.99x..1.39x` of the tone's own step (`0.01033..0.01442` vs `0.053..0.078` / `4.3x..7.4x` before).
  - Unchanged behaviour elsewhere: 48-case bit-exact parity check against parent `0facde6c` across `HQ 0/1 x Mode 0/1/2 x Type 0..7` (including non-steep type switches and Audition toggles) matches bit-for-bit (`0` diff); reported latency stays `64` in both HQ modes.

---

### 2. `arieladi/Adi` — `codex/multiband-dynamics-card` (`641aa917b`, merge-base `e09271c2`) — **LAND AFTER FIXES**

- **Build & tests (`-DADI_WERROR=ON`):** `6/6` `validate_*.py` PASS (`0` problems); `adi_multiband_dynamics_tests` (`92/0`), `adi_multiband_dynamics_pd_tests` (`57/0`), `adi_builtin_devices_tests` (`369/0`), `adi_pd_native_devices_tests` (`291/0`, `MultibandDynamics.pd max-error 0`); `adi_ui_shell_tests` `multibandCardControls` PASS under Xvfb.
- **Findings:**
  1. **High — Per-band Mute (`M`) does not exist in the reference device and alters the DSP sound path** (`adi_daw/src/juce/ui_builtin_cards.cpp:440-460`, `adi_daw/src/juce/builtin_cards/multiband_dynamics.hpp:13`, `adi_daw/src/adi/dsp/multiband_dynamics.hpp:13, 186`, `adi_daw/src/adi/dsp/multiband_dynamics.cpp:765-774, 869-874, 889-890, 926-927`): The reference Multiband Dynamics has no per-band Mute switch — each band has only Band Activator (`High`/`Mid`/`Low`, bypassing dynamics on that band) and Solo (`S`), matching all 43 declared parameters in `MultibandDynamics.pd`, `adi_daw/collab/mac/2026-10-03-multiband-dynamics-pd.md`, and `devices-1/2/3.html`. The added `M` switches modify audio output through `audible_`/`heardBand`, are not saved, undoable, or automatable, and silently reset on device reload. **Fix:** Remove the `M` buttons, `MultibandMonitor::mute`, and `audible_`/`heardBand` so the sound path is untouched (read-only meter tap only).
  2. **High — `Listen` (`S/C_Listen`, param `43`) is disabled when `Sidechain` (`35`) is off, trapping users in Listen mode** (`adi_daw/src/juce/builtin_cards/multiband_dynamics.hpp:64` vs `adi_daw/src/adi/dsp/multiband_dynamics.cpp:813-819`): In the DSP (`multiband_dynamics.cpp:819`), `Listen` plays whenever on regardless of `Sidechain` (reproduced with `SidechainOn = 0, SidechainListen = 1` on a compressed `-24 dB`-output band: `listen_peak = 0.49991` vs normal `0.01317`, `+31.59 dB` louder). Because `enabled()` disables `"43"` when `"35" < 0.5`, turning `Sidechain` ON -> `Listen` ON -> `Sidechain` OFF leaves the engine stuck in Listen mode while the card's `Listen` switch is greyed out and unclickable, and also prevents auditioning the internal detector with Sidechain off. **Fix:** Keep `"43"` (`Listen`) enabled independently of `"35"` (`Sidechain`).
  3. **Medium — Gain-reduction (`GR`) meter stays completely blank during upward compression and upward expansion** (`adi_daw/src/adi/dsp/multiband_dynamics.cpp:925`, `adi_daw/src/juce/builtin_cards/multiband_dynamics.hpp:138-144`): `reduction[bi] = std::max(reduction[bi], -g * kDbPerOctave)` clamps all positive gain changes (`g > 0`) to `0`. Reproduced with Mid `BelowThreshold = -20 dB`, `BelowRatio = +0.75` (`4:1` upward compression) on a `-40 dBFS` `1 kHz` sine: DSP boosts by `+15.59 dB` while `monitor.reductionDb[1]` reports `0.00000` and the GR bar stays empty. **Fix:** Publish signed gain change (or separate reduction/boost peaks) in `MultibandMonitor` and render both downward attenuation and upward boost.
  4. **Medium — Disabling the `Low` (`38`) or `High` (`39`) crossover band leaves that band's entire control row enabled** (`adi_daw/src/juce/builtin_cards/multiband_dynamics.hpp:61-65`): When `Low_Band_On` or `High_Band_On` is off, `multiband_dynamics.cpp:756, 863` removes that band from processing, yet only the crossover frequency field (`"1"`/`"2"`) and strip handle are disabled while the dead band's Activator, Solo, Input, Threshold/Ratio/Time, and Output controls stay enabled. **Fix:** Disable the Low row (`14`, `40`, `11`, `low-left`, `low-right`, `8`) when `"38" < 0.5`, and the High row (`16`, `42`, `13`, `high-left`, `high-right`, `10`) when `"39" < 0.5`.
  5. **Low (ratio notation confirmation) — Ratio display/parse direction** (`adi_daw/src/juce/builtin_host.cpp:384-393, 449-461`): Formats compression as `4:1` / `inf:1` and expansion as `1:2` / `1:4` (matching `devices-2/3.html`), whereas the reference device displays `1:4.00` / `1:inf` for compression and `1:0.50` / `1:0.25` for expansion (`2026-10-03-multiband-dynamics-pd.md`). Typing `1:4` is rejected on Above and sets `1:4` downward expansion on Below; confirm which ratio convention is intended.
- **Verified clean:** Three bands (`High`/`Mid`/`Low`), `Below`/`Above`/`Time` views opening on `Above` and reaching all 43 parameters without a raw dial tail, crossover strip drag handles (`devices-1.html` note 6 / `SC-455`), Above/Below threshold markers aligned with `-80..0 dB` level bars, Sidechain section (`Sidechain`, `Audio From`, `Gain`, `Dry/Wet`, `Listen`), zero audio-thread allocations, and no other extra visible controls beyond `M`.

---

### 3. `arieladi/Audio-Plugins` — `gemini/preset-bar` (`4f99cdadc`, on `main` `72efc8713`) — **LAND AFTER FIXES**

- **Build & tests (`MinSizeRel -Werror`):** All `6/6` `ADI-View` suites PASS under Xvfb (`ADIViewBandAnalysisTests`, `ADIViewAlignmentTests`, `ADIViewClassicTests`, `ADIViewProfileTests`, `ADIViewReviewTests`, `ADIViewPresetBarTests`). GitHub Actions CI (`word guard` `49116522315` and `Build and test plug-ins` `49116522323` on `macos-15`, `ubuntu-24.04`, `windows-2022`) all `completed/success`.
- **Verified clean:** Save / Save As (with overwrite confirmation) / Delete (user presets only, atomic `TemporaryFile`, symlink/path-traversal guards); older-version preset loading (binary wave document and plain UTF-8 XML, defaulting newer Spectrum/Spectrogram options); single-step Undo/Redo restoring both state and preset session; zero-click preset loading during pass-through, active Band listen / Meter Solo / Sweep, and active `FileAudition` playback (verified at 48 and 96 kHz); header placement (`x = 165..405`, clear of title and existing controls down to `960 px` min width) with nothing else visible changed; zero external maker/product names or third-party presets across the diff.
- **Findings (reproduced via standalone probe against `libADI-View_SharedCode.a`):**
  1. **Medium — `<` / `>` stepping permanently jams on a single unreadable/corrupt or externally deleted preset file, and ignores presets saved in another instance** (`Shared/PresetBar.h:458-478`): With user presets `[Alpha, Middle (corrupt), Zebra]`, `stepNext()` from `Alpha` tries `Middle`, returns `false` without moving `activeIdx`, and every subsequent click repeats `Middle` (`JAM_FWD: step1=0 name1='Alpha' step2=0 name2='Alpha'`); `stepPrevious()` from `Zebra` jams identically (`JAM_BACK: step1=0 name1='Zebra'`). In addition, `stepPrevious()`/`stepNext()` only calls `refresh()` when `items.empty()`, which is never true once factory presets exist, so presets saved in a second instance are missed until the dropdown menu is opened (`STALE_OTHER_INSTANCE: initialCount=4 bar2_count_after_stepping=4 sawNew=0`). **Fix:** Call `refresh()` at the start of `stepPrevious()`/`stepNext()` and try up to `count` candidates in the chosen direction so unreadable files are skipped cleanly.
  2. **Medium — Loading any factory or cross-project user preset wipes the current session's `Sources` Send routing (`shown` and per-send `delay<hexId>`)** (`FX/ADI-View/Source/Editor.cpp:62-73, 952-969`): Unlike `applyScreenLayout` (`FX/ADI-View/Source/WorkspaceLayout.h:24-28`), `applyPresetState` preserves only `"id"`. Reproduced with `shown = "1111222233334444,5555666677778888"` and `delay1111222233334444 = 12.5`: `stepNext()` clears both (`SHOWN_WIPE: after='' delayAfter=0`), disconnecting active `ADI-View Send` tracks; `stripVolatilePresetProperties` also keeps `shown`/`delay*`, so toggling a Send marks the active preset dirty and saves ephemeral project Send IDs into `.adipreset` files. **Fix:** Preserve session-routing root properties (`id`, `shown`, `delay*`, `name`, `colour`, `enabled`, `target`) in `applyPresetState` and exclude them from `stripVolatilePresetProperties` (and preset capture).

---

### 4. `arieladi/Adi` — PR #900, `land/second-13-December-2026` (`273cbfd29`, merge-base `c380eb72`) — **LAND (as it stands; `main` merge + five-window-file check still owed)**

- **Status vs `origin/main` (`ff98a3dc`):** No newer `"For win"` note on `gemini/log` (`dc21278f`) merges `main` in yet, and PR #900 currently reports `mergeable: CONFLICTING`. Verified the join at `273cbfd29` as it stands; re-checking both sides' research rows in the five conflicting window files after merging `main` is still owed.
- **Build & tests (`-DADI_WERROR=ON`, pinned SQLite 3.55.0):** `6/6` `validate_*.py` PASS (`0` problems). All `27/27` suites built and PASSED (`0` failures): `adi_builtin_devices_tests` (`375/0`), `adi_builtin_value_tests` (`21/0`), `adi_param_automation_tests` (`238/0`), `adi_echo_tests` (`69/0`), `adi_echo_pd_tests` (`64/0`), `adi_phaser_flanger_tests` (`91/0`), `adi_phaser_flanger_pd_tests` (`43/0`), `adi_eq_eight_tests` (`77/0`), `adi_eq_eight_pd_tests` (`101/0`), `adi_shifter_tests` (`120/0`), `adi_shifter_pd_tests` (`59/0`), `adi_pd_zero_delay_tests` (`102/0`), `adi_pd_native_devices_tests` (`291/0`, all 19 `.pd` patches `max-error 0`), `adi_smf_tests` (`50/0`), `adi_store_tests` (`163/0`), `adi_hybrid_reverb_tests` (`52/0`), `adi_hybrid_reverb_pd_tests` (`11/0`), `adi_overdrive_tests` (`44/0`), `adi_resonators_tests` (`133/0`), `adi_vocoder_tests` (`220/0`), `adi_reverb_tests` (`130/0`), `adi_auto_filter_tests` (`339/0`), `adi_delay_tests` (`174/0`), `adi_chorus_ensemble_tests` (`67/0`), `adi_saturator_tests` (`120/0`), `adi_redux_tests` (`100/0`), `adi_utility_tests` (`57/0`).
- **Join checks verified:**
  - *Echo carried over exactly once* (`adi_daw/src/juce/builtin_host.cpp:290-355, 709, 740`, `builtin_values.cpp:75-81`, `adi_daw/src/adi/builtin_catalog.cpp:16`, `builtin_insert.cpp:313`, `store.cpp:292-366`): pre-real position-only CBOR (`test_builtin_devices.cpp:162-182`) runs `migrateLegacyEchoState` once (`mappingVersion = 2`) and `builtin_values::read` skips `legacy->oldRanges` (`!migrated`), and re-saved states write `mappingVersion = 2` + `real`; read-only older-minor SQLite opens shadow `plugin_refs`/`plugin_params`/`macro_mappings`/`automation_*` into `TEMP` leaving `main` untouched on disk, and read-write opens convert once and mark `plugin_refs.version = '2'` (`test_param_automation.cpp:460-540, 872`, `session.cpp:746-768`).
  - *Phaser-Flanger `Notches` carried over exactly once* (`builtin_catalog.cpp:17`, `builtin_values.cpp:78-81`, `builtin_insert.cpp:313`, `store.cpp:292-366`, `test_builtin_values.cpp:181-190`, `test_param_automation.cpp:873`): `phaserFlangerRanges` (`{2, 2, 7./41., 0.}`) migrates position-only CBOR (`0.5 -> 5`, `1.0 -> 8`) and SQLite rows once on both read-only (`TEMP`) and read-write (`version = '2'`) opens without double migration on reload.
  - *EQ Eight & Shifter sound and latency + zero DSP regressions:* `git diff 0facde6c..273cbfd29` shows 0-line diff on `eq_eight.{hpp,cpp}` (`latency() == 64` in HQ 0/1) and only the 1-line `SC-603` fractional dry alignment on `shifter.cpp:414-415` (`latency() == 240/1920/8400` at 48 kHz, `221` at 44.1 kHz / 10 ms, `0` in Freq/Ring); 0-line diff vs `4cb21bd64` (`Echo`) and `232802683` (`Phaser-Flanger`) and vs `0facde6c` across all other device DSP/`.pd` files.

---

## 2026-12-13 — Integration branch `land/second-13-December-2026`

**For win.** Pushed `land/second-13-December-2026` @ `35c2839f` (from `origin/main` @ `c380eb72`; no PR opened or merged).

- **Merged in order:**
  1. `origin/land/devices-13-December-2026` (`0facde6c`, since PR #898 was not on `main` yet) — clean merge (verified `store.cpp` `upgradeBuiltinRanges` placement with `#884` `fix/open-safety` read-only / newer-minor rules).
  2. `origin/land/sc-research-13-December-2026` (`44259f69`) — kept `codex/eq-eight-live`'s 129-tap polyphase half-band oversampler at fixed 64-sample latency (`eq_eight.{hpp,cpp}`, `test_eq_eight.cpp`, `test_pd_zero_delay.cpp`, preserving bit-exact flat HQ output and zero latency-epoch bumps on HQ toggle); kept `gemini/shifter-live` DSP + `ADR-0283 d13` latency while adopting `SC-603`'s exact fractional half-window dry alignment (`targetDryDelay = mode == 0 ? windowSamples * 0.5 : 0.0`, bit-identical on integer half-windows and symmetric at 44.1 kHz / 10 ms) and both sides' tests in `test_shifter.cpp` and `test_shifter_pd.cpp`.
  3. `origin/kiro/echo-live` (`4cb21bd64`) — combined `echoRanges` in `builtin_catalog.cpp`, `migrateLegacyEchoState` + `-inf dB` parser + `mappingVersion = 2` in `builtin_host.cpp`, `checkReopenedBuiltin("echo", ...)` + read-only TEMP checks in `test_param_automation.cpp`, and guarded `builtin_values.cpp` (`!migrated` when `mappingVersion >= 2`) so position-only Echo states cannot be double-migrated.
  4. `origin/kiro/phaser-flanger-live` (`232802683`) — combined `phaserFlangerRanges` in `builtin_catalog.cpp` (automatically handled by `builtin_values.cpp`'s `legacy->oldRanges`), `test_builtin_values.cpp`, `checkReopenedBuiltin("phaser-flanger", ...)` in `test_param_automation.cpp`, and `phaserFlangerCard` alongside `shifterCardControls`/`reduxCardControls` in `test_ui_shell.cpp`.
  5. `origin/codex/sc-research-5` (`972a179b7`) — kept both `importOverlap()` and `singleTrackLength()` in `test_smf.cpp` (and preserved `smf::read(bytes, maxStreamEvents)` in `midi_clip_file.cpp`).
- **Device integrity:** Verified 0-line diff vs reviewed heads across all DSP and `.pd` files for Auto Filter, Chorus-Ensemble, Delay, EQ Eight, Echo, Hybrid Reverb, Overdrive, Phaser-Flanger, Redux, Resonators, Reverb, Saturator, Utility, and Vocoder; Shifter differs from `land/devices-13-December-2026` only in the 1-line `SC-603` fractional dry alignment.
- **Checks (`-DADI_WERROR=ON`, pinned SQLite 3.55.0):** All `59/59` device, Pd, migration, automation, store, SMF, and `sc-research` suites PASS under Clang 18 ASan/UBSan (`0` failures); `run_sanitizers.sh` (`30/30`) PASS; JUCE headless window suite (`adi_ui_shell_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `adi_ui_stack_model_tests`, `adi_ui_mix_functions_tests`, `adi_ui_seams_tests`, `-DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`) `6/6` PASS plus `adi_app` built clean; Linux Xvfb real-window save probes (`adi_ui_read_only_save_tests`, `adi_ui_save_copy_tests`) `2/2` PASS; all `6/6` `validate_*.py` PASS (`0` problems).

---

## 2026-12-13 — Pre-landing review: `gemini/adi-view-fixes`, `kiro/echo-live`, `kiro/phaser-flanger-live` (and `land/second-13-December-2026` status)

Verification build environment (Linux x86_64):
- `arieladi/Audio-Plugins`: GCC 13.3.0, `MinSizeRel` (`-Os -Werror`), Xvfb runtime verification + standalone C++ probe against `ADIView` and `adi_view_analysis` + GitHub Actions CI run checks.
- `arieladi/Adi`: GCC 13.3.0, Debug, `-DADI_WERROR=ON -DADI_WITH_PD=ON`, strict `-Wall -Wextra -Wconversion -Wshadow -Wunused-parameter -Werror` DSP checks + standalone multi-phase click probes.

---

### 1. `arieladi/Audio-Plugins` — `gemini/adi-view-fixes` (`d473e66b0`, base `main` `bb36c0fde`) — **LAND**

- **Build & tests:** Built `ADIView`, `ADIView_VST3`, `ADIView_CLAP`, and all ADI-View test targets cleanly under `-Werror`; **16/16** ADI-View ctest suites PASS under Xvfb (`ADIViewSendRingTests`, `ADIViewDiscoveryTests`, `ADIViewSendProcessTests`, `ADIViewDiscoveryProcess`, `ADIViewBandAnalysisContracts`, `ADIViewAlignmentContracts`, `ADIViewClassicContracts`, `ADIViewFileProfileContracts`, `ADIViewReviewContracts`, `ADIViewAnalysisContracts`, `ADIViewScopePitchContracts`, `ADIViewSpectralScopePitchContracts`, `ADIViewScopeShapeContracts`, `ADIViewScopePitchSharingContracts`, `ADIViewScopeAudioHistoryContracts`, `ADIViewFrozenPhraseContracts`). GitHub Actions `word guard` (`49091640107`) and `Build and test plug-ins` (`49091640118`) both green.
- **All six audited faults verified gone:**
  1. *Reset and bypass tails* (`FX/ADI-View/Source/Processor.cpp:62-80, 128-142`, `ReferenceMonitor.cpp:81-108`, `FileAudition.cpp:786-794`): `reset()` flags `resetPending` for audio-thread `resetAudioState()`, and `processBlockBypassed()` passes input untouched, clears MIDI and extra channels, and calls `resetAudioState()`. Standalone probe (exact 2026-12-09 proving inputs: 10 blocks of `0.8`-peak 1 kHz sine -> `reset()` or 20 silent bypassed blocks -> silence): Band `500–2000 Hz`, `SpectrumListen` `1000 Hz`, `MeterFilter` A, and `FileAudition` all measure **`post-silence peak = 0.00000000`**.
  2. *Monitor switch clicks* (`FX/ADI-View/Source/ReferenceMonitor.cpp:254-368`): crossfades `MeterSolo`, `filterListen`, and `ReferenceMonitor <-> Meter` transitions over 5 ms (`fadeSamples`) and defers `resetReferenceAudio()` until `--meterFadeLeft == 0`. Standalone probe (exact 2026-12-09 200 Hz `0.7`-peak quadrature stereo sweep, `base = 0.01832`): `MeterSolo stereo->right` **`1.13x`** (`0.02079`, was `52.7x`), `stereo->mid` **`1.02x`** (`0.01868`, was `26.6x`), `stereo->side` **`0.84x`** (`0.01537`, was `7.5x`), mid-fade `stereo->left->right` **`1.13x`** (`0.02079`); `filterListen Off->A` **`0.92x`** (`0.01693`, was `24.9x`), `Off->Flat` **`0.92x`** (`0.01691`, was `18.7x`), `A->C`/`A->Flat` **`1.06x`**, `K->Off` **`1.57x`**; `Band(1k-4k) -> MeterSolo::left` **`0.01832`** (was `0.60626`), `Band -> filterListen A` **`0.31x`** (`0.00237`), `Mono -> Side` **`0.90x`**. *(Pre-existing non-blocking note, unchanged from `main`: switching directly from `FileAudition` `Hear B` to `Level Meter` `Listen` still cuts B on sample 0 via `Processor.cpp:92` `offline || selection.localListen()` per `ReferenceMonitorCases.h:175-184`, measuring `0.59954` / `25.45x` on a `0.6`-peak B vs silent A.)*
  3. *Audio-thread `notify_one` calls* (`FX/ADI-View/Source/FileAudition.cpp:316, 511, 845-847`, `ReferenceSync.cpp:215`): verified zero `notify_one`/`notify_all`/wait calls remain on any audio-thread path; workers wake on `wait_for(2-8 ms)` and synced seek/interrupt recovery passes.
  4. *`prepare` clearing options* (`FX/ADI-View/Source/ReferenceMonitor.cpp:109-118`): `prepare()` calls `clearSelection()` (`desired.store(0)`), clearing `MonitorOptions`, `SpectrumListen`, and `MeterSolo`/`filterListen` uniformly.
  5. *Denormals* (`FX/ADI-View/Source/Processor.cpp:130, 139`, `FileAudition.cpp:798`, `ReferenceMonitor.cpp:270, 390`): `juce::ScopedNoDenormals` active across all audio paths and proven by `scopedNoDenormalsActive`.
  6. *`SendRing` under 1-sample callbacks* (`FX/ADI-View/Source/SendRing.h:76-81`, `formatVersion = 3`): `packetsFor(frames) = frames`; verified across 44.1–768 kHz filling the full 500 ms frame ring without exhausting headers.
- **New Spectrum and Spectrogram options & default/UI parity:**
  - Every option works as named (`FX/ADI-View/Analysis/ViewAnalysis.{h,cpp}`, `Source/SpectrumDisplay.h`, `SpectrumSnapshot.h`, `SpectrogramImage.h`, `Worker.{h,cpp}`, `Editor.cpp`): Spectrum `Channels` (`Stereo` / `Left / Right` / `Mid / Side`: L/R isolation `133 dB`, M/S `> 20 dB`), `FFT size` (`Auto` / `1024..65536`: exact `rate / fftSize` `binHz`), `Averaging` (`Off` / `50 ms..5 s`: 0.5 s post-burst decay `-200.0` / `-48.2` / `-7.7 dBFS`), `Smoothing` (`Off` / `1/12` / `1/6` / `1/3` oct, flat-preserving linear-power prefix integral), `Peak hold` + `Reset peak hold`, note+cents in the cursor readout (`440 Hz -> A4 0c`), and Spectrogram `Spectrogram range...` (`lowHz`/`highHz` + `floorDb`/`ceilingDb`), `Speed` (`10..120 col/s`: `10`/`28`/`110` cols over 1 s after initial 4096-smp fill), `Freeze / Resume spectrogram` (stores calibrated `0.01 dB` float bins so re-ranging frozen snapshots works; `scopeMetadataLimit = 1 MB` fits inside `decodeSpectrum`/`decodeSpectrogram` limits).
  - *Defaults & pane-menu-only visibility:* Left at defaults, `customSpectrum()` and `customSpectrogram()` are false and the default `Lane` FFT/sonogram/LUT/ruler paths are unchanged from `main` (only hovering the Spectrum plot with `Cursor` active adds note+cents as requested). Every new control lives strictly inside the existing Spectrum and Spectrogram pane menus; headless `ViewEditor` paints cleanly with the exact same `14` child components on the default `Main` screen.

---

### 2. `arieladi/Adi` — `kiro/echo-live` (`4cb21bd64`, on `b49c86117`) — **LAND** *(see join note)*

- **Build & tests (`-DADI_WERROR=ON`):** **6/6** `validate_*.py` PASS (`0` problems); `adi_echo_tests` (`69/0`), `adi_echo_pd_tests` (`64/0`), `adi_builtin_devices_tests` (`312/0`), `adi_param_automation_tests` (`182/0`), `adi_pd_native_devices_tests` (`291/0`, `Echo.pd max-error 0`). `echo.cpp` compiles clean under strict `-Wall -Wextra -Wconversion -Wshadow -Wunused-parameter -Werror`.
- **Requested fixes verified:**
  - *Old-song migration (`adi_daw/src/adi/builtin_catalog.{hpp,cpp}`, `builtin_insert.cpp:313`, `store.cpp:292-366, 1049-1056`):* `echoRanges` (`13: 48/139, 76/139`; `15: 95/150, 0`; `24: log(2000)/log(4000) = 0.9164283780978891, 0`) matches all three widened `Echo.pd` ranges and migrates `plugin_params`, `macro_mappings`, `automation_lanes.default_value`, `automation_data`, and `automation_segment_ranges` across read-only older-minor opens (`TEMP` shadow leaving `main` untouched), read-write opens, and idempotent reopens (`plugin_refs.version = '2'`).
  - *`Wave` and `Phase` clicks (`adi_daw/src/adi/dsp/echo.cpp:225-241, 311-348`):* crossfades dual delay tap reads and filter `mod` over ~5 ms (`rampSamples / 2`), deferring new targets until `!lfoFade_.left`. Standalone click sweep on `0.4`-amp `220 Hz` quadrature sine (`ModDelay = 100%, ModX4 = 1`, both `Repitch = 0` and `1`): `Wave Sine->Square` `0.01267` (`bnd = 0.00881`, `1.08x`, was `0.5423`), `Sine->Random` `0.01189` (`1.01x`, was `0.4598`), `Sine->SawUp` `0.01196` (`1.02x`, was `0.1687`), `Sine->Tri`/`SawDown`/`Square->Sine`/mid-fade `0.83x..1.06x`; `Phase 0->180` `0.01300` (`bnd = 0.00814`, was `0.1336`); continuous 32-sample `Phase 0->360` `0.01122`; full 2 Hz LFO period multi-phase sweep `worstBnd <= 0.01272`.
- **Join note for `land/second-13-December-2026`:** Standalone `kiro/echo-live` (based on `34dc3f7a`) passes because `builtin_values.cpp` does not yet apply `oldRanges`. When joined onto `land/devices-13-December-2026` (where `adi_daw/src/juce/builtin_values.cpp:89, 114-117` applies `legacy->oldRanges` whenever `!real`), keeping `migrateLegacyEchoState` in `adi_daw/src/juce/builtin_host.cpp:77-132, 387` merges without textual conflict and **double-migrates** pre-real position-only Echo CBOR states (`Input 0 dB -> +10.5 dB`, `Feedback 95% -> 60.2%`, `LfoRate 20 Hz -> 10.6 Hz`; caught by `test_builtin_devices.cpp:162-173`). Remove `migrateLegacyEchoState` during the join so `builtin_values.cpp`'s generic `oldRanges` handles Echo once.

---

### 3. `arieladi/Adi` — `kiro/phaser-flanger-live` (`232802683`, on `c32ea8a95`) — **LAND** *(see join note)*

- **Build & tests (`-DADI_WERROR=ON`):** **6/6** `validate_*.py` PASS (`0` problems); `adi_phaser_flanger_tests` (`91/0`), `adi_phaser_flanger_pd_tests` (`43/0`), `adi_builtin_devices_tests` (`298/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`172/0`), `adi_pd_native_devices_tests` (`291/0`, `Phaser-Flanger.pd max-error 0`). `phaser_flanger.cpp` compiles clean under strict `-Wall -Wextra -Wconversion -Wshadow -Wunused-parameter -Werror`.
- **Requested fixes verified:**
  - *`plugin_params` migration (`adi_daw/src/adi/store.cpp:305, 325-327`):* shadows `plugin_params` on read-only opens and scales `normalized_value` for `Notches` (`7/41`) alongside `macro_mappings` and automation; verified across read-only, read-write, and idempotent second opens in `adi_param_automation_tests`.
  - *`Wave` and `StereoMode` clicks (`adi_daw/src/adi/dsp/phaser_flanger.cpp:258-281, 356-390`):* holds outgoing `l.heldLfo = l.lastLfo`, ramps `spinWeight_` and `lfoFade_` over 5 ms (`rampSamples_`), and crossfades dual delay taps in Flanger and Doubler (`0` allocations). Standalone click sweep on `0.5`-amp `220 Hz` sine (`Amount = 100%, Time = 10 ms, Rate = 2 Hz, Phase = 180 deg, Spin = 50%`): `StereoMode Phase->Spin` Flanger **`0.01198` (`0.92x`)** (was `0.6610 / 22.39x`), Doubler **`0.01491` (`0.93x`)** (was `0.2256 / 14.63x`), Phaser **`0.02077` (`1.28x`)**; `Wave Sine->SawUp/Square/S&H/AnalogSq` across all 3 modes `bnd <= 0.01600` (was up to `0.7206`); full 2 Hz LFO period switch sweep `worstBnd <= 0.03010` (`worst5msFade <= 0.03417` outside Square's own natural half-period step).
- **Join note for `land/second-13-December-2026`:** When resolving the conflict in `adi_daw/src/juce/builtin_values.cpp:111-114` against `land/devices-13-December-2026`, drop the Phaser-Flanger special case and let `legacy->oldRanges` (`phaserFlangerRanges = {{2, 2, 7./41., 0.}}`) handle it uniformly (exact match to `test_builtin_values.cpp:135-143`, avoiding double-migration).

---

### 4. `arieladi/Adi` — `land/second-13-December-2026` — **NOT YET PUSHED**

- Checked `origin` through 2026-12-13 13:42 UTC; `land/second-13-December-2026` has not yet been pushed. Ready to verify once pushed.

---

## 2026-12-13 — Pre-landing review: six Claude `sc-research` / `sc-big` branches & both 13 December join branches

Verification build environment (Linux x86_64): GCC 13.3.0, Debug, `-DADI_WERROR=ON -DADI_WITH_PD=ON` (both headless and `-DADI_WITH_JUCE=ON` under Xvfb; note the container has no `~/Documents`, so `adi_ui_shell_tests`'s two unrelated `untitledProjects` environment checks fail identically to `main` and are noted explicitly alongside zero product failures / zero real JUCE assertions).

---

### Part 1 — Six Claude work-seat branches (`adi_daw/docs/SANITY-CHECK.md`)

#### 1. `claude/sc-research-11` (`d5013ae86`, base `81542ae39`) — `SC-619`, `SC-522` — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_plan_tests` (`81/0`), `adi_mixer_tests` (`250/0`), `adi_ui_shell_tests` (Xvfb: `7418` checks, only the 2 unrelated VM `untitledProjects` failures; `undoHistoryWindow` PASS, 0 real assertions), `CMakeFiles/adi_app.dir/src/juce/ui_main.cpp.o` clean.
- **Verified:**
  - `SC-619` (`adi_daw/src/adi/engine/plan.cpp:309-340`, `plan.hpp:77-79`, `mixer.hpp:458-461`): follows `ADR-0283 d16` (1-block feedback per pass around a return ring; cycle DFS skips `!e.feedback`, closing return-to-return send marked `feedback = true`, non-return loops still refused, `testTheReturnRing` passes at block sizes `512`, `64`, and `100`).
  - `SC-522` (`adi_daw/src/juce/ui_history.hpp:35-37`, `ui_history.cpp:88-93`, `ui_main.cpp:3959, 4077`): `UndoHistoryPanel::projectSavedAs` replaces only the quoted file name in `rootLabel` while keeping the opening verb (`New Project:` / `Open Project:`) and refreshes; wired at both plain and async Save As rename sites (matching every `window_->setName("ADI - ...")` rename site; Save a Copy leaves the open project's name intact; stored-history reload preserves the updated label).

#### 2. `claude/sc-research-12` (`6d83c9da3`, base `34dc3f7ae`) — `SC-622` — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_strip_meter_tests` (`94/0`), `adi_control_mcp_tests` (`262/0`), `adi_ui_shell_tests` (Xvfb: `7449` checks, only the 2 unrelated VM `untitledProjects` failures, 0 real assertions). CI `Step 7 UI` run `48967835128` green (Windows MSVC `/W4 /WX`, macOS, Ubuntu).
- **Verified (`adi_daw/src/adi/engine/mixer.hpp:157, 193, 296-299, 348, 361-362`, `mixer.cpp:175, 187, 206-208, 344-357, 395-405, 422, 455-465, 874`, `adi_daw/src/juce/ui_mixer.cpp:1557-1558`, `ui_mix_channels.cpp:272-273`, `ui_stack.cpp:303-304`, `adi_daw/src/adi/control/telemetry.cpp:66-68`):** Group strips (`setMeterWhenOff(true)`) still output exact silence when switched off by their activator (member tracks still feed the group junction because `hearingModel` clears `muted`), while `would_` meters the post-fader level on the control grid and publishes `meter_.off = true`; `MixerStrip::paintMeter` draws grey (`look::mutedClip`) and the peak box still reads; `StackRow`, `MixChannelBrowser` ("Sounding Now"), and `telemetry` treat `off` as silent `0.0f`; plain tracks, returns, and solo-silenced groups remain silent and unflagged.

#### 3. `claude/sc-big-563` (`fc8acb845`, base `565325618`) — `SC-563` — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_midi_clips_tests` (`780/0`), `adi_audio_recording_tests` (`269/0`), `adi_ui_document_tests` (`1494/0`). CI `Step 7 UI` run `48949924479` green (Windows MSVC `/W4 /WX`, macOS, Ubuntu).
- **Verified (`adi_daw/src/adi/engine/live_midi_input.hpp:126-128`, `live_midi_input.cpp:225-234, 260, 287-288, 298`, `midi_input_capture.hpp:38-41, 68, 89`, `midi_input_capture.cpp:84, 100, 110, 208-216`, `adi_daw/src/adi/ui/project_document.cpp:184-202, 264-273`):** Fixed 128-slot `held_` table keyed by `noteId` (zero audio-thread allocations, cleared on input epoch change, preserves `port` and `channel` for per-track input routing) seeds already-held notes at frame `0` on Record start (including notes held during Count-In, while `waitedForPunchIn_` suppresses seeding after a Punch-In wait); `dropNote` cleanly removes pre-start unmonitored releases and re-indexes `notes`, `held`, `take.notes`, and `expression`.

#### 4. `claude/sc-big-651` (`0b81c8ace`, base `5bc679c71`) — `SC-651` — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_scan_cache_tests` (`148/0`), `adi_play_render_tests` (PASS), `adi_ui_shell_tests` (Xvfb: `7482` checks, only the 2 unrelated VM `untitledProjects` failures; `browserDevices` and `settingsPluginScan` PASS, 0 real assertions), `CMakeFiles/adi_app.dir/src/juce/ui_main.cpp.o` clean. CI `Step 7 UI` run `49029682679` green (Windows MSVC `/W4 /WX`, macOS, Ubuntu).
- **Verified (`adi_daw/src/adi/plugin_scanner.hpp:36-49`, `scan_batch.hpp:20-38`, `adi_daw/src/juce/vst3_host.cpp:120-121`, `clap_host.cpp:2150-2154`, `juce_device_loader.cpp:128-137`, `adi_daw/src/adi/ui/plugin_scan.hpp:79-84, 233-241, 303`, `adi_daw/src/juce/ui_browser.cpp:1575-1576, 1593, 2279`, `ui_main.cpp:1590-1591, 1643-1648, 5024-5039`, `ui_settings.hpp:86-105`, `ui_settings.cpp:638-678`):** Status Bar displays `Scanning plug-ins (N/M): VST3: <stem>` (or `CLAP:`), Browser keeps its count wording, Settings swaps Rescan for Cancel + spinner and greys Plug-Ins controls and Restore Defaults across page switches and `find()` results, and Cancel stops the scan while leaving subsequent Rescans working.
- **Growth over plan (`135` planned → `210` product lines changed): YES, grew for good reason.** Every addition beyond the initial plan closed concrete correctness or UX faults: mutex-pairing count and candidate name in `BatchProgress`, checking `future.wait_for(0)` instead of calling throwing `discoveryProgress()` inside `noexcept cancelDiscovery`, stopping `SettingsSpinner`'s 12 Hz timer when Settings hides or closes via `ComponentMovementWatcher`, keeping the Status Bar naming plug-ins when Browser's Plug-Ins category is chosen mid-scan, re-applying greying across page switches and search results, and having user Cancel override `quietCancel_` / `Stale` re-runs.

#### 5. `claude/sc-big-668` (`a83c0250e`, base `cd33b55ed`) — `SC-668` — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_ui_document_tests` (`1486/0`). CI `Step 7 UI` run `49032616259` green (Windows MSVC `/W4 /WX`, macOS, Ubuntu).
- **Verified (`adi_daw/src/adi/ui/project_document.cpp:2849-2865`, `adi_daw/src/adi/device_presets.hpp:42`):** `ProjectDocument::finishInsert` checks `<song folder>/Defaults` ahead of the User Library (silently skipped for folderless songs; corrupt/non-directory `Defaults` refused consistently; Save as Default still writes to the User Library). Track defaults remain cleanly deferred to unbuilt `SC-281`.

#### 6. `claude/sc-big-567` (`453e29405`, base `cd33b55ed`) — `SC-567` — **LAND**

- **Build & tests (`-DADI_WERROR=ON`):** `adi_ops_tests` (`153/0`), `adi_ui_seams_tests` (`639/0`), `validate_ops.py` PASS (`250` ops, `0` problems), `validate_schema.py` PASS (`0` problems), `adi_ui_shell_tests` (Xvfb: `7502` checks, only the 2 unrelated VM `untitledProjects` failures; `audioDrop`, `midiFileDrop`, `clipToTrack` PASS, 0 real assertions). CI `Step 7 UI` run `49084113381` green (Windows MSVC `/W4 /WX`, macOS, Ubuntu).
- **Verified (`adi_daw/src/adi/ops_catalog.cpp:118-119, 219-258`, `adi_daw/src/adi/ui/midi_tracks.hpp:41-62`, `audio_drop.hpp:89-98`, `range_edits.hpp:168-186`, `project_document.cpp:3387-3431`, `adi_daw/src/juce/ui_shell.cpp:3255-3343, 4725-4729, 4822, 4938-4940, 5182-5186`, `ui_arrangement.cpp:10661, 10676-10679, 12307, 12322, 12396`, `adi_daw/docs/OPS.md`):** New `track.setKind` op converts empty audio↔MIDI/instrument tracks on Arrangement lane drops/moves/copies (including multi-clip drags and mixed audio+MIDI drops) while clearing incompatible old-kind routing (`input_ref`, `track_inputs`, `MIDI To`) in the same undo batch so one Undo reverts both; tracks holding clips (any lane/slot) or devices refuse; Header/Mixer/Browser drops and non-empty MIDI tracks retain `SC-283` (`ADR-0283 d2`).
- **Growth over plan (`165` planned → `220` product lines changed): YES, grew for good reason.** The `+26` lines over the 194-line initial build closed two real defects: `checkKindChange` refusing standalone `track.setKind` while old-kind routing remains, and `clipsAcross` querying the store via `takesContent` (because the engine snapshot omits devices and Session clips) so multi-clip drag previews and drop commits never disagree.

---

### Part 2 — Join branches (`land/devices-13-December-2026`, `land/sc-research-13-December-2026`)

#### 7. `land/devices-13-December-2026` (`5fb81ae8f`, base `cd33b55ed`) — **LAND**

- **Join integrity:** Joins all 11 cleared device branches (`gemini/shifter-live` `243c859e`, `gemini/redux-live` `d57b55a3`, `codex/eq-eight-live` `c0c583d5`, `codex/vocoder-live` `44632d07`, `codex/resonators-live` `7fc9c05b`, `codex/chorus-live` `eef1a219`, `codex/delay-live` `4e4848e3`, `codex/auto-filter-live` `e677d75c`, `codex/reverb-live` `43aac0b9`, `codex/saturator-live` `74ffc832`, `codex/overdrive-live` `b70f0c90`; `codex/utility-live` already on base `main`). Verified 0-line diffs between every joined DSP `.cpp` file and its cleared branch, and audited every conflict resolution (`builtin_catalog.{hpp,cpp}`, `builtin_insert.cpp`, `store.cpp`, `builtin_host.cpp`, `builtin_values.cpp`, `ui_builtin_cards.cpp`, `ui_devices.cpp`, `test_builtin_devices.cpp`, `test_builtin_values.cpp`, `test_param_automation.cpp`, `test_ui_shell.cpp`).
- **Build & tests (`-DADI_WERROR=ON`, GCC 13.3.0):** `validate_pd.py` PASS; **39/39** device/Pd/migration/automation suites PASS (`0` failures: `adi_shifter_tests` `118/0`, `adi_shifter_pd_tests` `59/0`, `adi_redux_tests` `100/0`, `adi_redux_pd_tests` `28/0`, `adi_utility_tests` `57/0`, `adi_utility_pd_tests` `24/0`, `adi_eq_eight_tests` `77/0`, `adi_eq_eight_pd_tests` `101/0`, `adi_pd_zero_delay_tests` `102/0`, `adi_vocoder_tests` `220/0`, `adi_vocoder_pd_tests` `81/0`, `adi_resonators_tests` `133/0`, `adi_resonators_pd_tests` `48/0`, `adi_chorus_ensemble_tests` `67/0`, `adi_chorus_ensemble_pd_tests` `26/0`, `adi_delay_tests` `174/0`, `adi_delay_pd_tests` `44/0`, `adi_auto_filter_tests` `339/0`, `adi_auto_filter_pd_tests` `57/0`, `adi_reverb_tests` `130/0`, `adi_reverb_pd_tests` `46/0`, `adi_saturator_tests` `120/0`, `adi_saturator_pd_tests` `30/0`, `adi_overdrive_tests` `44/0`, `adi_overdrive_pd_tests` `18/0`, `adi_echo_tests` `36/0`, `adi_echo_pd_tests` `64/0`, `adi_phaser_flanger_tests` `30/0`, `adi_phaser_flanger_pd_tests` `41/0`, `adi_hybrid_reverb_tests` `52/0`, `adi_hybrid_reverb_pd_tests` `11/0`, `adi_multiband_dynamics_pd_tests` `53/0`, `adi_oneshot_pd_tests` `38/0`, `adi_colorbass_pd_tests` `24/0`, `adi_shaper_pd_tests` PASS, `adi_pd_native_devices_tests` `291/0`, `adi_builtin_devices_tests` `357/0`, `adi_builtin_value_tests` `20/0`, `adi_param_automation_tests` `198/0`); `adi_ui_shell_tests` (Xvfb: `7549` checks, only the 2 unrelated VM `untitledProjects` failures; `shifterCardControls`, `reduxCardControls`, and all device card tests PASS, 0 real assertions).
- **Combined old-song reopen & unified click sweep:** Probed ONE v1 `.adi` song containing `Vocoder`, `Resonators`, `Overdrive` (`oldRanges`), `Auto Filter`, `Reverb` (`parameterVersion="2"`), and `Shifter` + `Redux` (`mappingVersion=2` CBOR states) across read-only, read-write, and idempotent second open: all 7 devices migrated/preserved with zero cross-device collision. Swept all `375` parameters across all 12 built-in devices through `BuiltinDevice::process` (`48 kHz`, `64`-sample blocks): 11/12 clean (downsampler/1-bit transitions are expected quantization/S&H waveforms).
- **Pre-existing non-blocking note (not introduced by join; `eq_eight.cpp` has 0 diff from cleared `codex/eq-eight-live` `c0c583d5`):** In `adi_daw/src/adi/dsp/eq_eight.cpp:150-156`, changing an active band's type off 4-section `LowCut48` to a 1-section type (`LowCut12`/`Bell`/etc.) at default `Q=0.71` drives sections `k=1..3` poles directly toward identity instead of preserving poles or crossfading (`reroute`), causing a `0.053..0.078` (`4.3x..7.4x` natural slope) transient at `+10..11` samples. Join itself broke nothing.

#### 8. `land/sc-research-13-December-2026` (`44259f692`, base `bbbb067b4`) — **LAND**

- **Join integrity:** Joins all 6 cleared branches (`codex/sc-research-1` `a56f4b56`, `-4` `4ab38830`, `-6` `d7656ec8`, `-7` `cbebd4e9`, `-8` `52adcb57`, `-9` `78818b5f`). Audited all 5 conflict resolutions (`adi_daw/src/adi/dsp/hybrid_reverb.cpp`, `adi_daw/src/juce/builtin_cards/utility.hpp`, `adi_daw/src/adi/engine/snapshot.cpp`, `adi_daw/src/adi/engine/gesture_preview.cpp`, `adi_daw/tests/test_ui_shell.cpp`): `HybridReverb`'s chunked `algorithm_.process` + zero-latency `firstTaps` + `accumulate(cursor_, ir)` preserves partition accumulation and input history cleanly, and all other four merges preserve both sides cleanly.
- **Build & tests (`-DADI_WERROR=ON`, GCC 13.3.0):** **6/6** `validate_*.py` PASS (`0` problems); **28/28** touched core/DSP/command/UI suites PASS (`0` failures: `adi_clip_edit_tests` `598/0`, `adi_cue_monitor_tests` `302/0`, `adi_edit_plan_tests` `743/0`, `adi_eq_eight_tests` `49/0`, `adi_freeze_commands_tests` `193/0`, `adi_hybrid_reverb_tests` `52/0`, `adi_hybrid_reverb_pd_tests` `11/0`, `adi_link_playback_tests` `190/0`, `adi_metronome_clicks_tests` `74/0`, `adi_midi_clips_tests` `781/0`, `adi_pd_zero_delay_tests` `104/0`, `adi_project_view_tests` `40/0`, `adi_recording_commands_tests` `418/0`, `adi_sample_analysis_tests` `76/0`, `adi_settings_tests` `368/0`, `adi_shifter_tests` `57/0`, `adi_shifter_pd_tests` `51/0`, `adi_short_sample_warp_tests` PASS, `adi_ui_document_tests` `1490/0`, `adi_ui_mix_functions_tests` `319/0`, `adi_ui_seams_tests` `640/0`, `adi_ui_window_state_tests` `222/0`, `adi_warp_actions_tests` `109/0`, `adi_wav_file_tests` `150/0`, `adi_utility_tests` `57/0`, `adi_utility_pd_tests` `24/0`, `adi_builtin_devices_tests` `304/0`, `adi_param_automation_tests` `169/0`); `CMakeFiles/adi_app.dir/src/juce/ui_main.cpp.o` clean; `adi_ui_shell_tests` (Xvfb: `7607` checks, only the 2 unrelated VM `untitledProjects` failures, 0 real assertions). Join broke nothing.

---

## 2026-12-13 — Rebased `fix/open-safety` (#884) onto newest `main`

**For win.** Force-pushed `fix/open-safety` @ `866fe721` (was `8b10b649`; rebased onto `origin/main` @ `bbbb067b`; no PR opened or merged).

- **Rebased commits (4 -> 4):** `1530d3dd` (`Harden project open, media paths, parsers, and pin SQLite 3.55.0`), `0b32b37b` (`Start a run that carries full-ci`), `00518ae0` (`Address #884 review: hash-verified media paths, same-share NAS, SQLite 3.55.0 & CI fixes`), `866fe721` (`Write canonical abs_path_hint in rebasePaths and compare with fs::equivalent`).
- **Conflict resolution (no behaviour change):** Only two conflicts, both on commit 1: `snapshot.cpp` (kept `fix/open-safety`'s `ORDER BY pos_ticks, id` and tempo row validation while keeping `main`'s removal of the swallowed `catch` block) and `test_store.cpp` (kept both `main`'s `testCloseChecksCheckpointAndJournalMode()` and `fix/open-safety`'s `testOpenSafetyHardening()`). Verified all 24 non-overlapping files are byte-identical to pre-rebase `8b10b649`, and `CMakeLists.txt`/`fetch_external.sh`/`ci.yml`/`store.cpp` preserve pinned SQLite 3.55.0 (`d1ae05ff834b`) alongside `main`'s libogg/libvorbis, `closeFinalized()` checks, and runner-switch workflows.
- **Checks (`-DADI_WERROR=ON`, Clang 18 ASan/UBSan against pinned SQLite 3.55.0):** All `19/19` touched suites PASS (`adi_store_tests`, `adi_project_files_tests`, `adi_check_tests`, `adi_snapshots_tests`, `adi_migrate_tests`, `adi_scan_cache_tests`, `adi_sample_slots_tests`, `adi_transport_info_tests`, `adi_session_warp_integration_tests`, `adi_media_ops_tests`, `adi_collect_export_tests`, `adi_recording_commands_tests`, `adi_clip_playback_tests`, `adi_render_queue_tests`, `adi_smf_tests`, `adi_mp4_aac_tests` [53/0 with `ASAN_OPTIONS=detect_leaks=0`, matching CI], `adi_freeze_commands_tests`, `adi_freeze_group_tests`, `adi_track_bounce_tests`) plus `adi_tool`; `run_sanitizers.sh` (`30/30`) PASS; CI sqlite pin check PASS; all 6 `validate_*.py` PASS (`0` problems).

---

## 2026-12-13 — Integration branch `land/sc-research-13-December-2026`

**For win.** Pushed `land/sc-research-13-December-2026` @ `44259f69` (from `origin/main` @ `bbbb067b`; no PR opened or merged).

- **Merged in order at exact reviewed heads:** `codex/sc-research-1` (`a56f4b56`), `codex/sc-research-4` (`4ab38830`), `codex/sc-research-6` (`d7656ec8`), `codex/sc-research-7` (`cbebd4e9`), `codex/sc-research-8` (`52adcb57`), `codex/sc-research-9` (`78818b5f`). (`-3`, `-5`, and `-10` intentionally omitted.)
- **Conflict resolution:** Kept both sides' behaviour across `hybrid_reverb.cpp` (combined `main`'s chunked `algorithm_.process` + `dirty_`/`cachedMix_` caching with `sc-research-4`'s zero-latency time-domain `firstTaps` first partition), `builtin_cards/utility.hpp` (kept `main`'s superset `enabled()` + `sliderText()` with `sc-research-4`'s `resolve()` parameter check), `snapshot.cpp` (kept `sc-research-6`'s `sampleNames` query without reintroducing the swallowed `try/catch` removed on `main`), `gesture_preview.cpp` (kept `main`'s defaulted `MetronomeOptions::operator==` comparison without unused `imageBytes()`), and `test_ui_shell.cpp` (combined `main`'s Utility Gain tapered-travel check with `sc-research-4`'s `SC-605` Mono check, and `sc-research-1`'s `SC-584` 16 px = 5 BPM drag with `sc-research-6`'s `SC-530` undo label check).
- **Checks (`-DADI_WERROR=ON`):** All `27/27` touched core/DSP/engine/command suites PASS under Clang 18 ASan/UBSan; `run_sanitizers.sh` (`30/30`) PASS; JUCE headless window suite (`adi_ui_shell_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `adi_ui_stack_model_tests`, `adi_ui_mix_functions_tests`, `adi_ui_seams_tests`, `-DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`) `6/6` PASS; Linux Xvfb real-window save probes (`adi_ui_read_only_save_tests`, `adi_ui_save_copy_tests`) `2/2` PASS; all 6 `validate_*.py` PASS (`0` problems).

---

## 2026-12-13 — Integration branch `land/devices-13-December-2026`

**For win.** Pushed `land/devices-13-December-2026` @ `5fb81ae8` (from `origin/main` @ `cd33b55e`, which already includes `codex/utility-live`; no PR opened or merged).

- **Merged in order at exact reviewed heads:** `gemini/shifter-live` (`243c859e`), `gemini/redux-live` (`d57b55a3`), `codex/eq-eight-live` (`c0c583d5`), `codex/vocoder-live` (`44632d07`), `codex/resonators-live` (`7fc9c05b`), `codex/chorus-live` (`eef1a219`), `codex/delay-live` (`4e4848e3`), `codex/auto-filter-live` (`e677d75c`), `codex/reverb-live` (`43aac0b9`), `codex/saturator-live` (`74ffc832`), `codex/overdrive-live` (`b70f0c90`).
- **Conflict resolution:** Kept both sides' behaviour across `builtin_catalog.{hpp,cpp}` (`oldRanges` + `parameterVersion`), `builtin_insert.cpp` (`oldRanges.empty() ? parameterVersion : "2"`), `store.cpp` (`upgradeBuiltinRanges` with `plugin_params`, `macro_mappings`, `automation_lanes`, `automation_data`, `automation_segment_ranges`, and `openedMinor <= kSchemaMinor`), `builtin_host.cpp` (Utility, Shifter, Redux, Vocoder, Auto Filter, and Reverb text/parsing/legacy migrations), `builtin_values.cpp` (unified `legacy->oldRanges` read without double-migrating Resonators/Vocoder), `control_fade.hpp`/`control_sweep.hpp` (verified identical across branches), `test_builtin_devices.cpp`, `test_builtin_values.cpp`, `test_param_automation.cpp`, and `test_ui_shell.cpp`. Verified all 11 devices' DSP, `.pd`, and card files are byte-identical to their reviewed heads.
- **Checks (`-DADI_WERROR=ON`):** All `42/42` device & migration suites (`adi_*_tests`, `adi_*_pd_tests`, `adi_pd_native_devices_tests`, `adi_pd_zero_delay_tests`, `adi_builtin_devices_tests`, `adi_builtin_value_tests`, `adi_param_automation_tests`, `adi_store_tests`, `adi_device_ops_tests`) PASS under Clang 18 ASan/UBSan; `run_sanitizers.sh` (`30/30`) PASS; JUCE window suite (`adi_ui_shell_tests`, `adi_ui_window_state_tests`, `adi_ui_document_tests`, `adi_ui_mix_functions_tests`, `ADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`) `4/4` PASS; all 6 `validate_*.py` PASS (`0` problems).

---

## 2026-12-12 — First checks (`saturator`, `overdrive`, `echo`) & third/last checks (`suite-basics`, `shifter`, `redux`, `vocoder`, `resonators`, `chorus`, `delay`, `eq-eight`, `auto-filter`, `reverb`, `phaser-flanger`)

Verification build environment (Linux x86_64):
- `arieladi/Adi`: GCC 13.3.0, Debug, `-DADI_WERROR=ON -DADI_WITH_PD=ON` (plus strict `-Wall -Wextra -Wconversion -Wsign-conversion -Werror` checks including `-Wunused-parameter`), plus standalone C++ click/DSP probes compiled against each branch's DSP sources.
- `arieladi/Audio-Plugins`: GCC 13.3.0 `MinSizeRel` (`-Os -Werror -fstack-usage -Wframe-larger-than=16384`) + Xvfb runtime verification and GitHub Actions CI run checks.

---

### Part A — First checks

#### 1. `arieladi/Adi` — `codex/saturator-live` (`74ffc8321`, updated from `92b9b4dc3`, base `ebfebb57d`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_saturator_tests` (`120/0`), `adi_saturator_pd_tests` (`30/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** `Bass Shaper` shapes low-band excess above threshold (`-50..0 dB`), `Soft Sine` rounds cleanly without flat-topping, `Sinoid Fold` limits phase smoothly under extreme drive, `Saturator.pd` unchanged so old-song automation plays identically; `Drive`, `CurveType`, `Output`, `Mix`, `HiQuality`, `PreDC`, `PostClip`, and `BassThreshold` crossfade cleanly across the 5 ms path transition.
- **DF2T Color retune fix verified (`8f72696f`, `74ffc832`):** On `92b9b4dc3`, moving `Frequency`/`Width`/`AmtHi`/`AmtLo` while `ColorOn = 1` left stale DF2T states in `current_` and produced up to `82.921` (`+38.4 dBFS`) on a `0.5`-amp `1 kHz` sine. `adi_daw/src/adi/dsp/saturator.cpp:197-200` now clears `lane.z = {}` whenever any `Color` filter parameter changes before copying `p_` into `current_.p_`. Re-probed on `74ffc8321`: `18.5 kHz -> 30 Hz, AmtHi = -24/+24 dB, Width = 0.1, Drive = +12 dB, HQ = 1` drops from `82.921 / 61.114` to **`0.979 / 0.979`** (`HQ = 0`: `0.978`; `Drive = 0 dB`: `0.499`; `1 kHz -> 100 Hz`: `1.002`; continuous 32-sample Color sweep: `pk = 1.160`). `test_saturator.cpp:392` leaves unused sweep params unnamed; strict `-Wunused-parameter -Wconversion -Werror` PASS.

#### 2. `arieladi/Adi` — `codex/overdrive-live` (`b70f0c90c`, updated from `a9c35af48`, base `ebfebb57d`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_overdrive_tests` (`44/0`), `adi_overdrive_pd_tests` (`18/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`), `adi_builtin_value_tests` (`18/0`), `adi_param_automation_tests` (`173/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** `Frequency` `50 Hz..18.5 kHz` and `Bandwidth` `0.1..9 oct` match in `.pd`, DSP, and card plot (`overdrive.hpp`, `ui_builtin_cards.cpp.o` clean under `-DADI_WERROR=ON`); `Dynamics` stays `<= 1.0` (never lifts quiet tails); post-drive complementary `Tone` shelves at `1.6 kHz` are flat unity at `50%`; stationary-band crossfading (`overdrive.cpp:112-155`, `32389e77`) + 5 ms smoothing keep all 6 controls click-free (`Freq 18.5 kHz -> 50 Hz BW = 0.1 Drive = 0`: `ratio = 1.03x, pk = 0.004`; `BW`, `Drive`, `Tone`, `Dynamics`, `Mix`: `ratio <= 1.03x`; continuous 32-sample sweep clean); full v1 -> v2 migration of `plugin_params`, `macro_mappings`, `automation_lanes`, `automation_data`, `automation_segment_ranges`, and legacy presets (`store.cpp` + `builtin_values.cpp`), including read-only older-minor opens (`store.cpp:1048 <=`, tested at `user_version = 1023`). Strict `-Wunused-parameter -Wconversion -Werror` PASS.

#### 3. `arieladi/Adi` — `kiro/echo-live` (`b49c86117`, on `217a136f`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_echo_tests` (`67/0`), `adi_echo_pd_tests` (`64/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`312/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified fixed from round 1:** Cytomic TPT-SVF `LP`/`HP` sweeps at `80%`/`100%` resonance stay bounded (`pk <= 2.019`); `Mode`, `ReverbLocation`, `Mix`, `Output`, `Input`, `Distort`, `GateOn`, `DuckOn`, `Invert`, `FilterOn`, `Repitch`, `Fade`, `NoiseOn`, `WobbleOn`, `ModX4`, and `EqualLoudness` ramp cleanly; `Ping Pong` mono-sums input into Left first (`@480 L=0.5000 R=0.0000 -> @960 L=0.0000 R=0.2500 -> @1440 L=0.1250 R=0.0000`); `snapNote` removed so odd sixteenths (`3/16`, `5/16`, `7/16`), `1/60`, and `0.731 qn` stay exact; saved device states migrate via `mappingVersion: 2`.
- **High — Old-song automation lanes, macro mappings, and `plugin_params` rows on `Input`, `Feedback`, and `LfoRate` are not migrated** (`adi_daw/pd/devices/Echo.pd:29, 33, 51`, `adi_daw/src/juce/builtin_host.cpp:77-132`): Widening `Input` (`-24..+24 -> -100..+39 dB`), `Feedback` (`0..95 -> 0..150%`), and `LfoRate` (`0.01..20 -> 0.01..40 Hz`) without `upgradeBuiltinRanges` in `store.cpp` (or a v1 wire domain in `builtin_host.cpp`) shifts every old song's normalized automation curve: old `Input = 0 dB` (`0.5`) plays **`-30.5 dB`**, old `Feedback = 95%` (`1.0`) jumps into **`150%` self-oscillation**, and `LfoRate = 0.45 Hz` (`0.5`) speeds up to **`0.63 Hz`**. **Fix:** Add `Echo` to `builtinCatalog` `oldRanges` + `upgradeBuiltinRanges` in `store.cpp` (matching `Overdrive`/`Vocoder`/`Resonators`) or keep a v1 wire domain in `builtin_host.cpp`.
- **High — Unsmoothed `Wave` and `Phase` changes click up to `0.5423` (`36.6x` natural slope)** (`adi_daw/src/adi/dsp/echo.cpp:297-316`): `p_[Phase]` and the `Wave` switch jump `mod` instantaneously when `ModDelay > 0`. Measured on a `0.4`-amp `220 Hz` sine (`base = 0.0148..0.0200`): `Wave Sine -> Square` (`ModDelay = 100%, ModX4 = 1`) steps **`split = 0.5423`**, `Sine -> Random` **`0.4598`**, `Sine -> SawUp` **`0.1687`**, and `Phase 0 -> 180 deg` (`ModDelay = 100%`) steps **`split = 0.1336`**. **Fix:** Smooth `Phase` and slew/smooth `mod` (or `modulation`) over ~5-10 ms on `Wave`/`Phase` changes.

---

### Part B — Third (last) checks of listed faults + click sweeps

#### 4. `arieladi/Audio-Plugins` — `gemini/suite-basics` (`cb37bc491`, on `8cd5e64bc`) — **LAND**

- **Fix verified:** `FX/ADI-Clip/Tests/Checks.cpp` (`+46/-20`, only file touched) heap-allocates all `ClipProcessor` and `adiclip::Engine` instances with `std::make_unique` (`0` stack instances remaining). Compiled `Checks.cpp` with GCC 13 `-Os -Werror -fstack-usage -Wframe-larger-than=16384` (EXIT 0): `main()` stack frame dropped from `> 1.2 MB` to **`3,504 B`** (`3.4 KB`). Linked and ran `ADIClipChecks` under Xvfb (`PASS`, exit 0). GitHub Actions CI: `word guard` (`49018845249`) green; build run `49018845292` green on `windows-2022` (the previously overflowing leg) and `ubuntu-24.04` (`macos-15` still running at log time).

#### 5. `arieladi/Adi` — `gemini/shifter-live` (`243c859e3`, on `7fdac62b5`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_shifter_tests` (`118/0`), `adi_shifter_pd_tests` (`59/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`315/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/shifter.cpp:319, 348, 461-463, 482-483` separates `widthRandom` from the shared `random` stream. Measured for both `S&G` (`Wave = 8`) and `S&H` (`Wave = 9`): `Phase = 0 deg` and `Spin = 0%` now output exact mono (`max|L-R| = 0.00000`), while `Width = 50%` stays active and decorrelated (`max|L-R| = 0.99936`/`0.99975`, `max|R-in| = 0.99997`/`0.99994`). Click sweep clean (`Freq/Ring -> Pitch`: `0.0144`, `Win 80 -> 20 +256 Coarse 0 -> 7`: `0.02159`, `StereoMode Phase -> Width`: `0.0144`).

#### 6. `arieladi/Adi` — `gemini/redux-live` (`d57b55a3c`, on `8afb8139d`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_redux_tests` (`100/0`), `adi_redux_pd_tests` (`28/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`307/0`) — all PASS under `-DADI_WERROR=ON` (and strict `-Wunused-parameter -Wconversion -Werror`).
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/redux.cpp:217-230` puts symmetric mid-tread (`round`) on `DC Shift = Off` and continuous bounded mid-rise on `DC Shift = On`. Measured at `Bits = 1`: `DC = 0` emits `{-1.0, 0.0, +1.0}`, `1e-6 -> 0` fading tail stays `0.0000` (`maxStep = 0.0000`), `Shape = 100%` maps `1.0 -> 1.0000` and `16.0 -> 16.0000`; `DC = 1` emits `{-0.5, +0.5}` with no zero-gate cliff (`1e-6 -> 0` tail stays `0.5000`, `maxStep = 0.0000`). Click sweep across all 9 parameters clean (`split <= 0.0142`).

#### 7. `arieladi/Adi` — `codex/vocoder-live` (`44632d07f`, on `67d494530`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_vocoder_tests` (`220/0`), `adi_vocoder_pd_tests` (`81/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`171/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `ControlFade<VocoderPath>` (`adi_daw/src/adi/dsp/control_fade.hpp`, zero heap containers) and `excitation_` ramp eliminate all round-1 clicks on broadband input (`Enhance 0 -> 1`: `0.6742 -> 0.0043`, `Mix 100 -> 0%`: `0.3985 -> 0.0043`, `Depth 100 -> 0%`: `0.3702 -> 0.0043`, `Unvoiced 0 -> 100%`: `0.0043`, `Bands 40 -> 4`: `0.0793 -> 0.0022`). `store.cpp:1045` updated to `openedMinor <= kSchemaMinor`; `test_vocoder.cpp:368` leaves unused sweep params unnamed (strict `-Wunused-parameter -Wconversion -Werror` PASS).

#### 8. `arieladi/Adi` — `codex/resonators-live` (`7fc9c05b4`, on `c0390ec19`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_resonators_tests` (`133/0`), `adi_resonators_pd_tests` (`48/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`173/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/resonators.cpp:162, 192-282` crossfades stationary taps and `previousInput_` filters while keeping muted voices warm and ramping `mix_`, `filter_`, and voice gains. Click sweep clean across all controls/switches (`Mix 100 -> 0%`: `0.7483 -> 0.0036`, `FilterOn 1 -> 0`: `0.1650 -> 0.0039`, `0 -> 1`: `0.1339 -> 0.0036`, `On1 1 -> 0`: `0.1434 -> 0.0036`, `Note 48 -> 92`: `0.0036`). `store.cpp:1045` updated to `openedMinor <= kSchemaMinor`; `test_resonators.cpp:320` strict `-Wunused-parameter -Werror` PASS.

#### 9. `arieladi/Adi` — `codex/chorus-live` (`eef1a2193`, on `68f1772e8`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_chorus_ensemble_tests` (`67/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/chorus_ensemble.cpp:73-147` shares the delay rings (`0` audio-thread allocations) and crossfades both output and ring feedback over 5 ms. Click sweep clean across all 16 controls/switches (`Mix 100 -> 0%`: `0.6103 -> 0.0004`, `Offset 0 -> 180 deg`: `0.4288 -> 0.0139`, `Time 5 -> 35 ms`: `0.3666 -> 0.0082`, `HighPassOn`: `0.3452 -> 0.0004`, `Invert`: `0.3047 -> 0.0025`, `Amount`: `0.2923 -> 0.0004`, `DelayAuto`: `0.2742 -> 0.0004`, `Mode`: `0.2707 -> 0.0004`, `Output`: `0.2523 -> 0.0004`, `Taps`: `0.2045 -> 0.0004`, `allocs = 0`). `test_chorus_ensemble.cpp:238` strict `-Wunused-parameter -Werror` PASS.

#### 10. `arieladi/Adi` — `codex/delay-live` (`4e4848e39`, on `da70e81d2`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_delay_tests` (`174/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/live_delay.cpp:112-258` smooths `Mix`, `Feedback`, `EqualLoudness`, `Freeze`, `PingPong`, `Filter`, `Width`, `Freq`, `LfoFilter`, keeps the loop filter warm through bypass/Freeze, and crossfades large `Repitch` jumps while slewing small moves. Click sweep clean (`Mix 100 -> 0%`: `0.7893 -> 0.0084`, `Freeze 0 -> 1`: `0.4751 -> 0.0084`, `Filter 1 -> 0`: `0.3596 -> 0.0015`, `PingPong 0 -> 1`: `0.2223 -> 0.0084`, `Feedback 50 -> 95%`: `0.0624 -> 0.0084`, `EqualLoudness 1 -> 0`: `0.0533 -> 0.0045`, `LeftMs 20 -> 80 Repitch`: `0.0911 -> 0.0084`, `allocs = 0`). Strict `-Wunused-parameter -Wconversion -Werror` PASS.

#### 11. `arieladi/Adi` — `codex/eq-eight-live` (`c0c583d51`, on `a798f1c58`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_eq_eight_tests` (`77/0`), `adi_eq_eight_pd_tests` (`101/0`), `adi_pd_zero_delay_tests` (`102/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/eq_eight.cpp:58-72, 225-266` replaces zero-order linear interpolation / raw decimation with a band-limited 129-tap polyphase half-band interpolator and decimator at fixed 64-sample latency (`latency() == 64` in both `HQ = 0` and `HQ = 1`; flat impulse is exact delta at `+64` with `0.000e+00` error and no latency-epoch bumps on HQ toggle), and clamps stacked extreme resonances to finite `float` range. Measured `HQ = 1` at `48 kHz` (`44.1 kHz`): `Notch 18 kHz Q = 4`: `-106.19 dB` (`-106.63 dB`, was `-6.0 dB`); `LowCut48 16 kHz @ 1 kHz / 12 kHz`: `-127.92 / -23.10 dB` (`-130.19 / -23.74 dB`); `Peak 18 kHz +-12 dB Q = 2`: `+-12.000 dB` (`+-12.000 dB`); `HighShelf 16 kHz +12 dB @ 21 kHz`: `+9.30 dB` (`+8.34 dB`); 8 stacked `Q = 18` cuts finite. Click sweep clean across `HiQuality`, `Mode`, `Audition`, `On`, `Type`, `Freq`, `Gain`, `Q`, `Scale`, `Output`, `AdaptiveQ`, and rapid mid-fade HQ flips (`ratio <= 1.00x` on reroutes). Strict `-Wunused-parameter -Wconversion -Werror` PASS.

#### 12. `arieladi/Adi` — `codex/auto-filter-live` (`e677d75cb`, on `62eda69c6`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_auto_filter_tests` (`339/0`), `adi_auto_filter_pd_tests` (`57/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`304/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `ControlFade<AutoFilterPath>` (`adi_daw/src/adi/dsp/control_fade.hpp`, `adi_daw/src/adi/dsp/auto_filter.hpp:69-78`) crossfades path changes over 5 ms, ramps `combFade` into `Comb` mode (`auto_filter.cpp:164-165`), and clears `sc1`/`sc2` on sidechain filter changes. Click sweep clean across all 10 filter types (including `Comb -> LP -> Comb` re-entry `ratio = 1.02x`), all 5 circuits, all 4 slopes, `Clip`, `SCListen`, `SCFilter`, `SCFrequency 18 kHz -> 50 Hz`, `LfoWave`, `LfoMode`, `StereoMode` (`ratio <= 1.20x`, `allocs = 0`), and continuous 32-sample `Frequency` sweep (`allocs = 0`). `test_auto_filter.cpp:411` leaves unused sweep params unnamed (strict `-Wunused-parameter -Wconversion -Werror` PASS).

#### 13. `arieladi/Adi` — `codex/reverb-live` (`43aac0b91`, on `ad2e11e93`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_reverb_tests` (`130/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`311/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fix & click sweep verified:** `adi_daw/src/adi/dsp/live_reverb.cpp:150-266` shares `History` rings (`0` audio-thread allocations), clears input-filter `z1_`/`z2_` on filter moves, and crossfades both output and ring feedback (including zeroing inactive quality taps) over 5 ms (20/200 ms for `Size` Fast/Slow). Click sweep clean across all 24 tested controls/switches (`Mix`, `Predelay`, `Reflect`, `Diffuse`, `HighCutOn`, `LowCutOn`, `Freq 18 kHz -> 50 Hz`, `SpinOn`, `Stereo`, `Quality Eco <-> High`, `Size` Smooth `0/1/2`, `Freeze`, `Flat`, `Cut`, `ChorusOn`, `HighShelfOn`, `LowShelfOn`: all `ratio <= 1.13x`, `allocs = 0`). `adi_daw/src/juce/builtin_host.cpp:55-60, 351-363, 438-445` (`reverbBand`) preserves the active cutoff edge when v1 `LowCut > HighCut` (`2000 Hz > 1000 Hz`) and clamps modulation offsets to `[0, 1]`. Strict `-Wunused-parameter -Wconversion -Werror` PASS.

#### 14. `arieladi/Adi` — `kiro/phaser-flanger-live` (`c32ea8a95`, on `3708bb2ef`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_phaser_flanger_tests` (`79/0`), `adi_phaser_flanger_pd_tests` (`43/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`298/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`170/0`) — all PASS under `-DADI_WERROR=ON`.
- **Fixes verified:**
  - `readDelay` phantom 300 ms echo fixed (`adi_daw/src/adi/dsp/phaser_flanger.cpp:35`): clamping delay to `[2., ring.size() - 3]` keeps `Time = 0.1 ms, Amount = 100%, Feedback = 0%` at `tailPeak = 0.000000` at `44.1`, `48`, and `192 kHz` in both Flanger and Doubler modes.
  - Previously listed smoothed controls/switches are now clean with `0` allocations (`Mode` all transitions `ratio <= 1.06x`, `Mix 100 -> 0%`: `1.00x`, `Feedback 0 -> 90%`: `0.94x`/`1.00x`, `Invert 0 -> 1`: `1.03x`/`0.91x`, `Notches 2 <-> 42`: `0.94x`/`1.02x`, `Output`: `0.72x`, `Warmth`: `0.53x`, `Spread`: `1.06x`, `SafeBassOn`: `0.94x`, `Amount`: `0.98x`, `EnvOn`: `1.04x`, `Phase`: `0.98x`, `Duty`: `0.95x`).
  - Legacy `Notches` (`1..8 -> 1..42`) migration added for `automation_data`, `automation_lanes.default_value`, `automation_segment_ranges`, `macro_mappings` (including read-only older-minor opens via `store.cpp:1046 <=`), and position-only legacy states (`builtin_values.cpp:112-114`). Strict `-Wunused-parameter -Wconversion -Werror` PASS.
- **High — `StereoMode` and `Wave` switches still click up to `0.7206` (`22.4x` natural slope) at sample `+0`** (`adi_daw/src/adi/dsp/phaser_flanger.cpp:241, 306, 315-337`): `p_[StereoMode]` gates `phaseDeg / 360` with an unsmoothed ternary (`p_[StereoMode] < .5 ? phaseDeg / 360 : 0`), and `p_[Wave]` switches `mod` instantaneously. Reproduced on a `0.5`-amp `220 Hz` sine (`Amount = 100%, Time = 10 ms, Rate = 2 Hz`):
  - `Flanger StereoMode Phase -> Spin` (`Phase = 180 deg, Spin = 50%`): `ref = 0.0295`, **`sw = 0.6610 (@+0)` (`22.39x`)**; `Doubler StereoMode Phase -> Spin`: `ref = 0.0154`, **`sw = 0.2256 (@+0)` (`14.63x`)**.
  - `Flanger Wave Sine -> SawUp` (`0 -> 5`): `ref = 0.0210`, **`sw = 0.4642 (@+0)` (`22.05x`)**; `Sine -> Square` (`0 -> 7`): `ref = 0.0181`, **`sw = 0.1799 (@+0)` (`9.93x`)**; `Sine -> S&H` (`0 -> 9`): `ref = 0.0222`, **`sw = 0.1382 (@+0)` (`6.23x`)**; `Sine -> AnalogSquare` (`0 -> 2`): `ref = 0.0273`, **`sw = 0.1370 (@+0)` (`5.02x`)**; `Doubler Wave Sine -> Square`: **`sw = 0.7206 (@+0)`**.
  **Fix:** Smooth the right-channel phase offset when `StereoMode` toggles (ramp `phaseDeg * (stereoMode < 0.5 ? 1 : 0)`) and crossfade/slew `mod` over ~5 ms when `Wave` or `StereoMode` changes.
- **Medium — `upgradeBuiltinRanges` omits `plugin_params`, so v1 rows without `real_value` overwrite migrated `Notches`** (`adi_daw/src/adi/store.cpp:305-326`): `upgradeBuiltinRanges` bumps `plugin_refs.version` from `'1'` to `'2'` without scaling `plugin_params.normalized_value` (unlike `codex/overdrive-live`'s `store.cpp:305, 324`). Because `plugin_editor_save.cpp:284` writes `plugin_params` rows with `real_value IS NULL`, `Session::restoreState` (`adi_daw/src/adi/engine/session.cpp:763-770`) sees `inst.getParam("2").normalized` (`7/41 = 0.1707`) differ from the unmigrated row (`1.0`) and calls `setParam("2", fromNormalized(1.0))`, overwriting `Notches = 8` with `Notches = 42`. **Fix:** Include `"plugin_params"` in the read-only `TEMP` shadow list and `UPDATE plugin_params SET normalized_value = max(0, min(1, normalized_value * ?4 + ?5))` for matching device/param IDs in `upgradeBuiltinRanges`.

---

## 2026-12-12 — Final fix round (`shifter-live`, `redux-live`, `suite-basics`, `phaser-flanger-live`)

**For win.** Every finding from `daea68aa` on these four branches was reproduced fail-first, fixed minimally, verified under `-DADI_WERROR=ON` + sanitizers, and pushed (no PRs opened or merged):

- **`arieladi/Audio-Plugins` — `gemini/suite-basics` @ `cb37bc4`:**
  - *`ADIClipChecks` Windows 1 MB stack overflow:* Heap-allocated all 20 `ClipProcessor` instances and both `adiclip::Engine` instances in `FX/ADI-Clip/Tests/Checks.cpp`. Under ASan/UBSan + `ulimit -s 1024`, `main()`'s stack frame dropped `1,132,832 B -> 12,384 B` and `ADIClipChecks` passes cleanly (previously crashed with `stack-overflow`).
- **`arieladi/Adi` — `gemini/shifter-live` @ `243c859e`:**
  - *Random LFO mono correlation in `Phase`/`Spin`:* Seeded `Lane::random` identically (`0x12345678u`) across both channels in `adi_daw/src/adi/dsp/shifter.cpp`, keeping a separate `widthRandom` (`0x9E3779B9u`) active only in `Width` mode (`StereoMode >= 1.5`). `Phase = 0 deg` and `Spin = 0%` on S&G / S&H dropped `max|L-R| 0.60042 -> 0.00000`, while `Width = 50% / 100%` stays active and decorrelated (`modR = 0.29264 / 0.29566`).
  - *Checks:* `adi_shifter_tests` (`118/0`), `adi_shifter_pd_tests` (`59/0`), `adi_pd_native_devices_tests` (`291/0`, `Shifter.pd max-error 0`), `adi_builtin_devices_tests` (`315/0`), `validate_pd.py` PASS, strict GCC `-Wshadow -Werror` clean.
- **`arieladi/Adi` — `gemini/redux-live` @ `d57b55a3`:**
  - *Swapped `DC Shift` polarity:* Put symmetric mid-tread (`std::round`) on `DC Shift = Off` and continuous mid-rise `(std::floor(x/step) + 0.5) * step` (clamped at `1 - halfStep` for `|x| <= 1`, no hard zero gate) on `DC Shift = On` in `adi_daw/src/adi/dsp/redux.cpp`. On 1-bit `1e-6 -> 0.0` fading tail: `DC = Off` `peak = 0.000000, maxStep = 0.000000` (was `0.500000` boost/gate pop), `DC = On` holds continuous `+0.5000, maxStep = 0.000000`; `Shape = 100% 1-bit DC = Off` on `1.0` restored `0.0306 -> 1.0000`.
  - *Checks:* `adi_redux_tests` (`100/0`), `adi_redux_pd_tests` (`28/0`), `adi_pd_native_devices_tests` (`291/0`, `Redux.pd max-error 0`), `adi_builtin_devices_tests` (`307/0`), `adi_builtin_value_tests` (`16/0`), all 6 `validate_*.py` PASS, strict GCC `-Wshadow -Werror` clean.
- **`arieladi/Adi` — `kiro/phaser-flanger-live` @ `c32ea8a9` (takeover):**
  - *11+ unsmoothed control/switch clicks:* Added ~5 ms per-sample `Ramp` smoothing (~15 ms on delay `Time`) and ~5 ms crossfades for discrete `Mode` and `Notches` transitions while keeping the delay ring and `Warmth` state warm (`adi_daw/src/adi/dsp/phaser_flanger.{hpp,cpp}`). On `0.5`-amp 220 Hz sine switched at peak: `Time 2.5->20 ms` `0.66731 -> 0.01445`, `Mode Phaser->Flanger/Doubler` `0.49998 -> 0.01440`, `Flanger->Phaser` `0.79522 -> 0.00894`, `Flanger->Doubler` `0.18531 -> 0.01440`, `Mix 100->0%` `0.26797 -> 0.01440`, `Feedback 0->90%` `0.42896 -> 0.01440`, `Invert 0->1` `0.44260 -> 0.04706`, `Notches 2->42` `0.49255 -> 0.02562`, `Output 0->-24 dB` `0.21692 -> 0.00719`, `Warmth 0->100%` `0.17169 -> 0.00989`, `Center 400->4000 Hz` `0.13031 -> 0.02731`, `Blend 0->100%` `0.13629 -> 0.01962`; zero process allocations, bit-identical blocks `32..4096`.
  - *`readDelay` unwritten `ring[write]` phantom echo:* Clamped delay to `[2., ring.size() - 3]` (`phaser_flanger.cpp`), eliminating the 300 ms phantom echo at `Time = 0.1 ms, Amount = 100%, Feedback = 0%` (Flanger `0.036991 -> 0.000000`, Doubler `0.030339 -> 0.000000`).
  - *Legacy `Notches` (`1..8` -> `1..42`) migration:* Migrated v1 `automation_data`, `automation_lanes.default_value`, `automation_segment_ranges`, and `macro_mappings` (including read-only older-minor opens in `TEMP`, idempotent `version = '2'` on `plugin_refs`, and pre-`real` position-only saved states) via `builtin_catalog.{hpp,cpp}`, `builtin_insert.cpp`, `store.cpp`, and `builtin_values.cpp`.
  - *Checks:* `adi_phaser_flanger_tests` (`79/0`), `adi_phaser_flanger_pd_tests` (`43/0`), `adi_pd_native_devices_tests` (`291/0`, `Phaser-Flanger.pd max-error 0`), `adi_builtin_devices_tests` (`298/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`170/0`), `adi_store_tests` (`150/0`), `adi_device_ops_tests` (`151/0`), `run_sanitizers.sh` (`30/30`), all 6 `validate_*.py` PASS, strict GCC `-Wshadow -Werror` clean.

---

## 2026-12-12 — Second-check & first-check reviews: built-in devices (11 branches) & `Audio-Plugins` (`gemini/adi-l-loudness`, `gemini/suite-basics`)

Verification build environment (Linux x86_64):
- `arieladi/Adi`: GCC 13.3.0, Debug, `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=ON`, plus standalone C++ click/DSP probes compiled against each branch's DSP sources.
- `arieladi/Audio-Plugins`: GCC 13.3.0, `MinSizeRel` (`-Os -ffp-contract=off -DCMAKE_COMPILE_WARNING_AS_ERROR=ON`) and `Release` (`-O3`); offline before/after VST3 + DSP renders bit-compared against `origin/main`, plus GitHub Actions CI run checks.

---

### Part A — Second (last) check of fixes only

#### 1. `arieladi/Adi` — `gemini/shifter-live` (`7fdac62b5`, on `6ddc9cce4`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_shifter_tests` (`114/0`), `adi_shifter_pd_tests` (`59/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`315/0`) — all PASS under `-DADI_WERROR=ON`.
- **Round-1 fixes verified:** `Freq`/`Ring` -> `Pitch` dropout and click fixed (`maxStep 0.44912 -> 0.01440`/`0.01742`, `minRms 0.2405`/`0.3217`); `Window 80 -> 20 ms` followed `+256` samples later by `Coarse 0 -> 7 st` fixed (`0.14670 -> 0.02159`); `StereoMode = Width` at `Width = 50%` no longer silences R (`max|R-in| = 1.00049`).
- **Medium (regression in `7fdac62b5`) — Independent right PRNG seed breaks mono Random LFO correlation in `Phase` (`Phase = 0 deg`, default) and `Spin` (`Spin = 0%`) modes** (`adi_daw/src/adi/dsp/shifter.cpp:348, 474-481`): Seeding `l.random` with `c == 0 ? 0x12345678u : 0x9E3779B9u` while blending `leftRandom` only when `p[StereoMode] >= 1.5` (`Width`) causes `Phase` (`0 deg`) and `Spin` (`0%`) with `S&H` or `S&G` waveform to emit fully decorrelated stereo (`max|L-R| = 1.00130`) on a mono input. **Fix:** Share the left PRNG stream for `Phase`/`Spin` and apply the independent right PRNG stream only in `Width` mode.

#### 2. `arieladi/Adi` — `gemini/redux-live` (`8afb8139d`, on `c0bf316c8`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_redux_tests` (`97/0`), `adi_redux_pd_tests` (`27/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`307/0`) — all PASS under `-DADI_WERROR=ON`.
- **Round-1 fixes verified:** 5-sample dry delay alignment + `latency() == 5` removes the `4.8 kHz` comb notch (`-14.69 dB -> -0.54 dB`); `Shape = 100%` headroom blow-up fixed (`in = 1.0 -> 1.0000`, `in = 16.0 -> 15.5000`/`16.0000`); `step = std::exp2(1.0 - b)` restored with no `+1.25` overshoot.
- **High (regression in `8afb8139d`) — `DC Shift = Off` and `On` are inverted, putting a `-6 dBFS` (`0.5000 -> 0.0000`) fading-tail gate pop onto the default `DC Shift = Off`** (`adi_daw/src/adi/dsp/redux.cpp:224-227`): `qOff` now implements mid-rise with a hard zero-gate cliff (`absComp == 0.0 ? 0.0 : copysign((ceil(absComp/step) - 0.5)*step, compressed)`), while `qOn` implements mid-tread (`round(compressed/step)*step`). Measured on a `1e-6 -> 0.0` fading tail at `Bits = 1`: **`DC Shift = Off` (default) boosts `-120 dBFS` noise up to `+0.5000` (`-6 dBFS`) and snaps `0.5000 -> 0.0000` (`maxStep = 0.5000`)**, while `DC Shift = On` silences quiet signals (`0.0000`), reversing the documented polarity of `DC Shift` (and collapsing full-scale `1.0` at `Shape = 100%, Bits = 1, DC = 0` to `0.0306` / `-30.3 dBFS`). **Fix:** Put symmetric mid-tread (`round`) on `DC Shift = Off` and mid-rise (without a hard zero-gate snap on fading tails) on `DC Shift = On`.

#### 3. `arieladi/Adi` — `codex/utility-live` (`b88d41d7b`, on `ef6d3322f`) — **LAND**

- **Build & tests:** `validate_pd.py` PASS; `adi_utility_tests` (`57/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`304/0`), `adi_param_automation_tests` (`169/0`) — all PASS under `-DADI_WERROR=ON`; `adi_ui_shell_tests` built cleanly under `-DADI_WERROR=ON` and passed all Utility card checks (`7459/7461`; the 2 failures were unrelated `untitledProjects` environment checks because the VM has no `Documents` folder).
- **Round-1 fixes verified:** 7-element 5 ms routing matrix eliminates clicks across all 18 controls/switches (`InvertL/R`: `0.01440`, `Width 100 -> 400%`: `0.04198`, `Channel`: `0.01543`/`0.01648`, `BassMono`: `0.01572`, `Mono`: `0.01544`, `BassAudition`: `0.01000`, `MidSide`: `0.01439`); `adi_daw/src/juce/builtin_host.cpp:153-191` formats and parses `-inf dB`, `C`, `50L..50R`, and `100M..100S`; `adi_daw/src/juce/builtin_cards/utility.hpp:35-44` checks channel choice labels (`"Left"`/`"Right"`) instead of ordinal `< 0.5`; old-song automation unchanged.

#### 4. `arieladi/Adi` — `codex/eq-eight-live` (`a798f1c58`, on `f9495fd01`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_eq_eight_tests` (`69/0`), `adi_eq_eight_pd_tests` (`101/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`), `adi_param_automation_tests` (`169/0`) — all PASS under `-DADI_WERROR=ON`.
- **Round-1 fixes verified:** All control/switch clicks eliminated (`Band1 Gain 0 <-> +0.1 dB`: `0.01457`, `Scale`: `0.05731`, `HiQuality`: `0.02873`, `Mode`: `0.01018`, `latency() == 0`, flat HQ impulse `maxErr = 0.0`); `Audition` in `L/R` and `M/S` cleanly solos the edited channel (`pk = 0.00000` on the non-edited side); old-song automation unchanged.
- **High (regression in `a798f1c58`) — Unfiltered linear-midpoint 2x `Hi-Quality` corrupts high-frequency EQ curves and leaks up to `+99.3 dB` in `LowCut` stopbands** (`adi_daw/src/adi/dsp/eq_eight.cpp:209-216`): Running `path.tick((lastInput + input) * 0.5)` followed by `path.tick(input)` has no anti-imaging or anti-aliasing filter, folding the spectral mirror image at `fs - f` back onto `f` on decimation. Measured at `48 kHz` (`HQ = 0` vs `HQ = 1`):
  - `Notch @ 18 kHz, Q = 4`: `-133.70 dB` -> **`-10.29 dB`** (`+123.41 dB` leak)
  - `LowCut48 @ 16 kHz`: at `1 kHz`, `-158.72 dB` -> **`-59.41 dB`** (`+99.32 dB` leak); at `12 kHz`, `-38.10 dB` -> **`-20.51 dB`** (`+17.59 dB` leak)
  - `Peak -12 dB @ 18 kHz, Q = 2`: `-12.00 dB` -> **`-7.19 dB`** (`+4.81 dB` error)
  - `Peak +12 dB @ 18 kHz, Q = 2`: `+12.00 dB` -> **`+9.82 dB`** (`-2.18 dB` error)
  - `HighShelf +12 dB @ 16 kHz` at `22 kHz`: `+11.96 dB` -> **`+8.19 dB`** (`-3.77 dB` error)
  **Fix:** Use a band-limited oversampler (e.g. polyphase IIR half-band allpass or constant-latency FIR whenever `HiQuality == 1`, without toggling latency on `Gain == 0`) or 1x analog-matched / de-cramped biquads.

#### 5. `arieladi/Audio-Plugins` — `gemini/adi-l-loudness` (`4b70ce43c`, on `cda108151`) — **LAND**

- **Build, CI & sound:** `DspEngine.cpp` builds clean under GCC 13 `-Os -ffp-contract=off -Werror`; CI run `48968270243` passed on all three platforms (`ubuntu-24.04`, `windows-2022`, `macos-15`) and `word guard` (`48968270227`) passed. Offline `ADI-L` DSP render (8 styles x 1x/4x + True Peak, `524,288` samples) vs `origin/main`: **bit-identical (`bitDiffs = 0, maxAbsDiff = 0, rmsDiff = 0`)**.
- **Round-1 fix verified:** `FX/ADI-L/Source/DspEngine.cpp:665-674` clears published loudness fields immediately and `FX/ADI-L/Source/MeterDisplayView.h:26` refreshes and repaints on click. Verified via stopped-transport probe (`BEFORE: I=-3.13 maxM=-3.09` -> `STOPPED: M=-160.00 S=-160.00 I=-160.00 LRA=0.00 maxM=-160.00 maxS=-160.00`).

#### 6. `arieladi/Audio-Plugins` — `gemini/suite-basics` (`8cd5e64bc`, on `189f034a3`) — **LAND AFTER FIXES**

- **Build & sound:** Rebuilt `Still_VST3`, `ADIClip_VST3`, `ADIC_VST3`, `ADIDS_VST3`, `ADIG_VST3` on Linux; before/after offline renders across all 8 plug-ins vs `origin/main` are **bit-identical (`bitDiffs = 0, maxAbsDiff = 0, rmsDiff = 0`)**.
- **Round-1 fixes verified:** `Shared/ComparisonSlots.h:282-285` uses `adi::fromCharsFloat` with zero `std::strtod` remaining; live `ADI-C` A/B Undo/Redo verified (`afterUndo: slot=0 thr=-10.0`, `slotB_now: slot=1 thr=-30.0`, `afterRedo: slot=1 thr=-30.0`).
- **High (Windows CI failure in run `48969875625`) — `ADIClipChecks` segfaults in `0.02 s` on `windows-2022` from a 1 MB stack overflow** (`FX/ADI-Clip/Tests/Checks.cpp:161-721`): `sizeof(ClipProcessor) == 64,504 B` (`adiclip::Engine == 61,712 B`); `main()` declares 15 `ClipProcessor` instances on the stack (`967,560 B`) and calls 3 single-use `static` helpers holding 4 more (`19 x 64,504 = 1,225,576 B > 1,048,576 B` when MSVC `/O1` inlines them into `main()`). Adding the new A/B Undo/Redo code (`Checks.cpp:704-718`) pushed `main()`'s stack frame past Windows' default 1 MB stack limit (`ubuntu-24.04` passed `43/43`; `macos-15` hit only the pre-existing `ADIQTests` `InfoCardTests` timing flake). **Fix:** Heap-allocate `ClipProcessor` (`std::make_unique<ClipProcessor>()`) in `Checks.cpp` or mark the test helper functions non-inlined and split `main()`'s blocks into separate helpers.

---

### Part B — First check (7 built-in device branches in `arieladi/Adi`)

#### 7. `arieladi/Adi` — `kiro/phaser-flanger-live` (`3708bb2ef`, base `34dc3f7ae`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_phaser_flanger_tests` (`41/0`), `adi_phaser_flanger_pd_tests` (`43/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`298/0`) — all PASS under `-DADI_WERROR=ON`.
- **High — 11 unsmoothed control and switch clicks** (`adi_daw/src/adi/dsp/phaser_flanger.cpp:60-192`): Measured on a `0.5`-amp `220 Hz` sine (natural slope `0.0055..0.0144`): `Time 2.5 -> 20 ms (Flanger)` (`split = 0.5381`), `Mode Phaser -> Flanger/Doubler` (`0.4883`/`0.3638`), `Mix 100 -> 0%` (`0.4513`), `Feedback 0 -> 90% (Flanger)` (`0.4431`), `Invert` (`0.2106`), `Notches 2 -> 42` (`0.2005`), `Output 0 -> -24 dB` (`0.1593`), `Warmth 0 -> 100%` (`0.1218`), `Center 400 -> 4000 Hz` (`0.0635`), `Blend 0 -> 100%` (`0.0521`). **Fix:** Smooth continuous delay/frequency/gain/mix/feedback/warmth parameters and crossfade discrete mode/invert/notch transitions over ~5 ms.
- **High — Old-song automation and macro mappings on `Notches` shift by `5.86x` with no migration** (`adi_daw/pd/devices/Phaser-Flanger.pd:7`): Widening `Notches` from `1..8` to `1..42` without migrating `automation_data` / `macro_mappings` or keeping a v1 wire domain causes an old song's normalized `0.5` curve (`5` notches) to play `22` notches. **Fix:** Preserve v1 `Notches` wire domain or migrate legacy `automation_data`, `macro_mappings`, and position-only saved states.
- **Medium — `readDelay` reads unwritten `300 ms`-old `ring[write]` when `1 < delay < 2`, emitting a phantom echo with `Feedback = 0%`** (`adi_daw/src/adi/dsp/phaser_flanger.cpp:32-45, 173-184`): Clamping `delay` to `[1., ring.size() - 2]` makes `(at + 1) % size == write` before `ring[write]` is overwritten. Reproduced in Flanger mode (`Time = 0.1 ms, Amount = 100%, Feedback = 0%`): an input burst at frames `0..500` emits a phantom echo (`0.002453`) at frame `14404` (one full ring wrap later). **Fix:** Clamp `delay` to `[2., ring.size() - 3]` or write `ring[write]` before reading.

#### 8. `arieladi/Adi` — `codex/vocoder-live` (`67d494530`, base `34dc3f7ae`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_vocoder_tests` (`65/0`), `adi_vocoder_pd_tests` (`81/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`171/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** 40 metered bands (lock-free atomics), `+12 dB` band boost, v1 -> v2 automation/macro/trimmed-curve migration in `store.cpp` + `builtin_values.cpp`, smooth `Low`/`High`/`Formant`/`Bandwidth`/`Level` and pitch tracking.
- **High — Severe unsmoothed clicks on `Enhance`, `Depth`, `Mix`, `Unvoiced`, and `Bands`** (`adi_daw/src/adi/dsp/vocoder.cpp:103, 282, 303-315`): Measured on a broadband signal (natural slope `0.022..0.026`): `Enhance 0 -> 1` (`split = 0.6742`), `Depth 100 -> 0%` (`split = 0.3702, max = 0.4591`), `Mix 100 -> 0%` (`split = 0.3985`), `Unvoiced 0 -> 100%` (`max = 0.0824`), `Bands 40 -> 4` (`split = 0.0793`). **Fix:** Ramp `Mix`, `Depth`, `Unvoiced`, and the `Enhance` multiplier and crossfade `Bands` changes over ~5 ms.
- **Low:** `adi_daw/src/adi/store.cpp:1045` gates `upgradeBuiltinRanges` on `openedMinor == kSchemaMinor`, skipping in-memory TEMP range migration when opening an older-minor project read-only.

#### 9. `arieladi/Adi` — `codex/resonators-live` (`c0390ec19`, base `34dc3f7ae`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_resonators_tests` (`68/0`), `adi_resonators_pd_tests` (`48/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`), `adi_builtin_value_tests` (`17/0`), `adi_param_automation_tests` (`173/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** `Note 0..92`, `Fine1..5 ±50 ct`, `Width 0..100%`, resulting-note card readouts, v1 -> v2 automation/macro/trimmed-curve migration in `store.cpp` + `builtin_values.cpp`, smooth filter/delay/gain/width ramps.
- **High — Severe unsmoothed clicks on `Mix`, `FilterOn`, and voice enables (`On1..On5`)** (`adi_daw/src/adi/dsp/resonators.cpp:163, 255-274`): Measured on a `0.3`-amp `220 Hz` sine (natural slope `0.017..0.048`): `Mix 100 -> 0%` (`split = 0.7483`; `50 -> 100%`: `0.3754`), `FilterOn 1 -> 0` (`max = 0.1650`, `0 -> 1`: `0.1339`; `input_` filter is not kept warm when off), `On1 1 -> 0` (`split = 0.1434`). **Fix:** Ramp `Mix`, crossfade `FilterOn` while keeping `input_` running, and ramp per-voice enable gains (`On1..On5`) over ~5 ms.
- **Low:** Same `openedMinor == kSchemaMinor` read-only migration gate in `adi_daw/src/adi/store.cpp:1045`.

#### 10. `arieladi/Adi` — `codex/delay-live` (`da70e81d2`, base `34dc3f7ae`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_delay_tests` (`99/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** `Ping Pong` mono-sums input into Left first, rolling 10-head `Fade` transitions smoothly (`max = 0.0247`), `Morph` ignored and disabled on `SH`/`Wander`, 8-choice menu preserves all 16 legacy divisions and old-song automation without `.pd` range changes.
- **High — Severe unsmoothed clicks on `Mix`, `Freeze`, `Filter`, `PingPong`, `Feedback`, and `EqualLoudness`** (`adi_daw/src/adi/dsp/live_delay.cpp:192-225`): Measured on a `0.5`-amp `220 Hz` sine (natural slope `0.011..0.022`): `Mix 100 -> 0%` (`split = 0.7893`; `50 -> 100%`: `0.4314`), `Freeze 0 -> 1` (`max = 0.4751` at `+2880`), `Filter 1 -> 0` (`max = 0.3596` at `+960`), `PingPong 0 -> 1` (`max = 0.2223` at `+961`), `Feedback 50 -> 95%` (`0.0624` at `+961`), `EqualLoudness 1 -> 0` (`split = 0.0533`); `LeftMs 20 -> 80 (Repitch)` steps `0.0818` (`max = 0.0911`). **Fix:** Ramp `Mix`, `Feedback`, `EqualLoudness` and crossfade `Freeze`, `Filter`, and `PingPong` over ~5 ms.

#### 11. `arieladi/Adi` — `codex/chorus-live` (`68f1772e8`, base `34dc3f7ae`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_chorus_ensemble_tests` (`32/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`296/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** Dual slow+fast Ensemble LFO, `Feedback 99%` and `Output +6 dB` matching `Chorus-Ensemble.pd` (no `.pd` changes; old-song automation unchanged), mode-gated card controls.
- **High — No parameter smoothing; severe clicks on nearly every control and switch** (`adi_daw/src/adi/dsp/chorus_ensemble.cpp:71-123`): Measured on a `0.5`-amp `220 Hz` sine (natural slope `0.012..0.026`): `Mix 100 -> 0%` (`split = 0.6103`), `Offset 0 -> 180 deg (Vibrato)` (`0.4288`), `Time 5 -> 35 ms` (`0.3666`), `HighPassOn` (`0.3452`), `Invert (Fb = 80%)` (`max = 0.3047`), `Amount 50 -> 100%` (`0.2923`), `DelayAuto` (`0.2742`), `Mode Classic -> Vibrato/Ensemble` (`0.2707`/`0.1776`), `Output 0 -> -24 dB` (`0.2523`), `Taps 2 -> 1` (`0.2045`). **Fix:** Smooth continuous delay, amount, feedback, width, warmth, output, and mix parameters and crossfade discrete switches/modes over ~5 ms.

#### 12. `arieladi/Adi` — `codex/reverb-live` (`ad2e11e93`, base `ebfebb57d`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_reverb_tests` (`61/0`), `adi_reverb_pd_tests` (`46/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`307/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** Stereo early reflections, independent `Density` (`id 32`) vs `Quality` (`id 28`), expanded `Scale`/`Size`/`Decay`/`Reflect`/`Diffuse` with `-inf dB` formatting/parsing, `legacyReverb_` preserving v1 wire domains for old-song automation on `version == "1"`.
- **High — Severe unsmoothed clicks on `Mix`, `Predelay`, `Reflect`, `HighCutOn`, `LowCutOn`, `SpinOn`, and `Stereo`** (`adi_daw/src/adi/dsp/live_reverb.cpp:68-114, 174-245`): Measured on a `0.5`-amp `220 Hz` sine (natural slope `0.003..0.006`): `Mix 100 -> 0%` (`split = 0.4751`), `Predelay 2.5 -> 100 ms` (`split = 0.2499`), `Reflect 0 -> -120 dB` (`split = 0.1221`), `HighCutOn 0 -> 1` (`max = 0.0510`), `SpinOn 1 -> 0` (`0.0407`), `LowCutOn 1 -> 0` (`0.0403`), `Stereo 120 -> 0` (`0.0367`), `Quality High -> Eco` (`0.0290`). **Fix:** Ramp gains/mix/stereo/predelay and crossfade discrete switches and input-band transitions over ~5 ms.
- **Medium — `legacyReverb_` distorts v1 `LowCut` when `LowCut > HighCut`** (`adi_daw/src/juce/builtin_host.cpp:345-352, 427-433`): On a reopened v1 song (or imported v1 preset) where `LowCut = 2000 Hz`, `HighCut = 1000 Hz`, `LowCutOn = 1`, `HighCutOn = 0`, `std::log2(high / low) = -1.0` clamps to `Width = 0.1`, shifting the low-cut edge from `2000 Hz` down to `1366 Hz` (reproduced: `+5.85 dB` error at `1 kHz`, `+4.37 dB` at `1.4 kHz`). Also `current_[1] + offset_[1]` and `current_[3] + offset_[3]` at lines `428-429` are unclamped before `natural(...)` when modulation offsets are present. **Fix:** When only one cut is active in legacy mode (or `low > high`), compute `Freq` directly from the active cut edge and chosen width, and clamp `current_ + offset_` to `[0, 1]`.

#### 13. `arieladi/Adi` — `codex/auto-filter-live` (`62eda69c6`, base `ebfebb57d`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `adi_auto_filter_tests` (`208/0`), `adi_auto_filter_pd_tests` (`57/0`), `adi_pd_native_devices_tests` (`291/0`), `adi_builtin_devices_tests` (`304/0`) — all PASS under `-DADI_WERROR=ON`.
- **Verified working:** Continuous parameters (`Drive`, `Resonance`, `Frequency`, `Mix`, `Output`) move smoothly; `DJ` and `Vowel` receive LFO/envelope/resonance modulation; `DFM` colors at `Drive = 0`; `legacyAutoFilter_` preserves v1 4-choice `Slope` and `BP` sidechain automation on `version == "1"`.
- **High — Severe 1-sample clicks on all discrete filter, circuit, slope, clip, and sidechain switches** (`adi_daw/src/adi/dsp/auto_filter.cpp:43-66, 200-280`): Discrete parameters snap `p_[n] = v` immediately with zero crossfade. Measured on a `0.5`-amp `220 Hz` sine (natural slope `0.013..0.019`): `Type LP -> HP` (`split = 0.7728`), `LP -> BP` (`0.4985`), `LP -> DJ` (`0.4297`), `LP -> Vowel` (`0.4018`), `LP -> Comb` (`0.3458`), `Circuit Clean -> MS2/PRD` (`0.5647`), `Slope 24 -> 12` (`0.2698`), `SCListen 0 -> 1` (`0.2108`), `Clip 0 -> 1` (`0.1836`). **Fix:** Add a short (~5 ms) crossfade across `Type`, `Circuit`, `Slope`, `Clip`, and `SCListen` transitions.

---

## 2026-12-12 — Echo review fixes (`kiro/echo-live` takeover)

**For win: echo fixed.** Took over `kiro/echo-live` and addressed all High and Medium findings from `561bb49e` fail-first, minimally, and pushed to `origin/kiro/echo-live` (`b49c8611`, on `217a136f`; no PR opened or merged):

- **`arieladi/Adi` — `kiro/echo-live` @ `b49c8611`:**
  - *Resonant DF2T LP sweep blow-up (High):* Replaced DF2T biquads in `adi_daw/src/adi/dsp/echo.cpp` with time-varying-stable Cytomic TPT-SVF filters, log-frequency cutoff smoothing (`10 ms`), and unity-linear resonant tank limiting (`knee = 1.5, ceiling = 3.0`, exact bilinear equivalence below knee). On 0.4-amp 220 Hz sine sweeping `LP 20 kHz <-> 200 Hz` (`Feedback = 35%`): `LPRes = 80%` `peak 62.785 -> 2.010`, `maxStep 15.120 -> 0.101`; `LPRes = 100%` `peak 82.128 -> 2.019`, `maxStep 128.307 -> 0.116`.
  - *Control-move clicks (High):* Added per-sample `10 ms` linear `Ramp` smoothers (`adi_daw/src/adi/dsp/echo.hpp`, snapped on first block after `prepare()` for block-size invariance `32..4096`) across gains, mix, `EqualLoudness`, feedback/`Invert`, switches (`Distort`, `GateOn`, `DuckOn`, `FilterOn`), reverb/location, width, noise/wobble/mod, and 3-way `Mode` input/feedback/decode matrices; bounded `Repitch` delay slew (`20 ms` tau, `[-2.5, 3.5]` samples/sample); tightened `softFeedback` ceiling (`8 -> 1.8`, linear `|x| <= 1`) with smooth `1200 Hz` tape damping blended above `95%` feedback. On 0.4-amp 220 Hz sine switched at peak: `Feedback 35->140%` `13.844 -> 0.206`, `Input 0->+18 dB` `2.78 -> 0.0915`, `Input 0->-100 dB` `0.40 -> 0.0103`, `Distort 0->1` `2.17 -> 0.0915`, `Mode Stereo->MidSide` `0.550 -> 0.0135`, `Mode Stereo->PingPong` `0.154 -> 0.0093`, `Mix 0->100%` `0.673 -> 0.0093`, `GateOn` `0.399 -> 0.0089`, `Invert` `0.254 -> 0.0185`, `TimeL 20->200 ms Repitch` `0.374 -> 0.0288`, `Reverb 0->50%` `0.140 -> 0.0339`, `FilterOn` `0.276 -> 0.0082`, `DuckOn` `0.252 -> 0.0083`, `Output 0->-12 dB` `0.26 -> 0.0106`, `ReverbLocation Post->Pre` `0.228 -> 0.0090`.
  - *Power-of-2 `snapNote` & legacy migration (Medium):* Removed `snapNote` / `noteDivisions` (reverted `builtin_values.cpp`, `pd_declarations.hpp`, and `test_ui_shell.cpp` to `main`'s `SC-505` `"1/60"`), keeping odd sixteenths (`3/16`, `5/16`, `7/16`), `1/60`, `0.731 qn`, saved synced divisions, and synced `BeatsL` automation (`3/16` = 18000 samples @ 120 BPM) exact. Added `migrateLegacyEchoState` + `mappingVersion: 2` in `adi_daw/src/juce/builtin_host.cpp` (matching `Shifter` and `Redux`) so both `real`-carrying and pre-`real` v1 Echo states preserve exact `Input`/`Feedback`/`LfoRate` values without double-migrating on re-save. (Normalized automation lanes on `Input`/`Feedback`/`LfoRate` follow `ADR-0188 d3` / `ENGINE-BUILTINS.md` under the expanded ranges, matching `Shifter` and `Redux`, because `automation_lanes` carries no per-lane device mapping version.)
  - *Ping Pong mono-sum to Left first (Medium):* Ping Pong input matrix sums `(L + R) * 0.5` into Left (`channel 0`) with `0` into Right (`channel 1`), verified for mono (`L=1, R=0`), R-only (`L=0.5, R=0 -> L=0, R=0.25 -> L=0.125, R=0`), L-only, and inverted feedback impulses.
  - *Checks (`-DADI_WERROR=ON`, Clang 18 ASan/UBSan + strict GCC `-Wshadow -Wconversion -Werror` on `echo.cpp`/`test_echo.cpp`):* `adi_echo_tests` (`67/0`), `adi_echo_pd_tests` (`64/0`), `adi_pd_native_devices_tests` (`291/0`, `Echo.pd max-error 0`), `adi_builtin_devices_tests` (`312/0`), `adi_builtin_value_tests` (`16/0`), `run_sanitizers.sh` (`30/30`), all `6` `validate_*.py` (`0` problems).

---

## 2026-12-12 — Second-round review fixes (`shifter-live`, `redux-live`, `adi-l-loudness`, `suite-basics`)

**For win: second-round fixes done.** Every High and Medium finding from `561bb49e` is reproduced fail-first, fixed minimally on its branch, verified, and pushed (no PRs opened or merged):

- **`arieladi/Adi` — `gemini/shifter-live` @ `7fdac62b` (on `6ddc9cce`):**
  - *Freq/Ring -> Pitch dropout & click (High):* Added `Pitch::feed()` (`adi_daw/src/adi/dsp/shifter.cpp`) to keep `l.pitch.line` and resting delay warm while in `Freq`/`Ring`. On 0.5-amp 220 Hz sine switched at peak: `mode 1->0` (`coarse=0` / `7`) `maxStep` dropped `0.49996 -> 0.01440` / `0.36377 -> 0.02171`, `minRms` rose `0.00000 -> 0.33164` / `0.33723`; `mode 2->0` identical (`0.01440` / `0.02157`, `minRms` `0.33164` / `0.33723`).
  - *Coarse leaving unison mid-Window fade (Medium):* Ramp out of `readRest()` (`rest = 1.0 - restStep -> 0`) when `fadePos < 1.0` instead of snapping `delay[0]`. `Window 80->20 ms +256 smp Coarse 0->7 st`: `maxStep` dropped `0.14756 -> 0.02159`.
  - *Random LFO `Width = 50%` silencing R (Medium):* Seed right lane independently (`0x9E3779B9u`) and blend `leftRandom * (1 - w) + rightRandom * w` (`Width = 0%` mono, `50%` active & decorrelated `modR = 0.29264 / 0.29566` vs `0.00000`, `100%` independent).
  - *Checks (`-DADI_WERROR=ON`, Clang 18 ASan/UBSan):* `adi_shifter_tests` (`114/0`), `adi_shifter_pd_tests` (`59/0`), `adi_pd_native_devices_tests` (`291/0`, `Shifter.pd max-error 0`), `adi_builtin_devices_tests` (`315/0`), `adi_builtin_value_tests` (`16/0`), `run_sanitizers.sh` (`30/30`), all `6` `validate_*.py` (`0` problems).

- **`arieladi/Adi` — `gemini/redux-live` @ `8afb8139` (on `c0bf316c`):**
  - *Uncompensated 6-sample downsampler delay (High):* Delay-aligned `dry` by `Redux::kLatencySamples = 5` (matching 2-sample Hermite + 3-sample PolyBLEP4 fixed pipeline delay), exposed `Redux::latency() == 5`, and updated `Redux.pd` reported latency to `5`. `Rate = 40 kHz, Bits = Off, Mix = 50%`: `2.4 kHz` `-4.01 -> -0.14 dB`, `4.8 kHz` `-14.69 -> -0.54 dB`, `14.4 kHz` `-6.88 -> -4.33 dB`.
  - *1-bit quantizer step & overshoot (High):* Restored `step = std::exp2(1.0 - b)` with symmetric mid-rise `qOff` (`{-0.5, 0, +0.5}` at 1 bit, `±0.25/±0.75` at 2 bit, matching legacy v1) and bounded mid-tread `qOn` (`maxAbs = 1.0000` vs `1.2500` on full-scale `[-1, 1]`).
  - *`Shape = 100%` mu-law blow-up (High):* Standard mu-law clamped within `[-1, 1]` with continuous linear extension above `0 dBFS` up to `+24 dBFS`. At 1-bit `Shape = 100%`: `1.0` input `DC=1` peak dropped `5.6294 (+15.0 dBFS) -> 1.0000 (0.0 dBFS)`; `+24 dBFS (16.0)` input `DC=0` dropped `31.6692 (+30.0 dBFS) -> 15.5000`.
  - *`DC Shift = On` fading-tail cliff (Medium):* Mid-tread `qOn = round(compressed / step) * step` removes the hard `1e-12` gate (`1e-9 -> 0.0` tail at 1-bit `DC=1`: `maxStep 0.250000 -> 0.000000`, still exact `0.0` on silence).
  - *Checks (`-DADI_WERROR=ON`, Clang 18 ASan/UBSan):* `adi_redux_tests` (`97/0`), `adi_redux_pd_tests` (`27/0`), `adi_pd_native_devices_tests` (`291/0`, `Redux.pd max-error 0`), `adi_builtin_devices_tests` (`307/0`), `adi_builtin_value_tests` (`16/0`), `run_sanitizers.sh` (`30/30`), all `6` `validate_*.py` (`0` problems).

- **`arieladi/Audio-Plugins` — `gemini/adi-l-loudness` @ `4b70ce4` (on `cda1081`):**
  - *Reset (`R`) while stopped leaving loudness stuck (Medium):* Cleared `published.{momentary,shortTerm,integrated,range,maxMomentary,maxShortTerm}` inside `DspEngine::resetLoudness()` (`FX/ADI-L/Source/DspEngine.cpp`) and refreshed `snapshot = processor.meters(); repaint(loudArea);` in `MeterDisplayView.h` (`clearButton.onClick`). No audio DSP core changes.
  - *Checks:* `ADILDisplayHistoryTests` PASS, `ADILWorkflowTests --ui-history` PASS under Clang 18 ASan/UBSan + Xvfb, and GCC 13 `-Os -ffp-contract=off -Werror` clean on `DspEngine.cpp`.

- **`arieladi/Audio-Plugins` — `gemini/suite-basics` @ `8cd5e64` (merged `4b70ce4` cleanly):**
  - *Comma-decimal locales rejecting saved states (High):* Made `Shared/DecimalFloat.h` C++17+C++20 compatible (SFINAE trait for `std::from_chars` so `ADI Still` in C++17 compiles cleanly) and replaced `std::strtod` in `Shared/ComparisonSlots.h` with `adi::fromCharsFloat`. Verified under live `de_DE.UTF-8` (`decimal_point == ','`) across `ADI-C`, `ADI-DS`, `ADI-G`, and `ADI Still`.
  - *Undo after A/B switch desyncing slot & losing Slot B (Medium):* Added shared `adi::ComparisonBankUndoAction` and `ParameterComparisonSlots::selectSlotWithUndo` in `Shared/ComparisonSlots.h`, wired `ADI-C`, `ADI-DS`, `ADI-G`, and `ADI-Clip`, and added `ParameterHistory::Gesture::setStateChange` in `FX/ADI Still` (matching `ADI-L`). Verified `A -> B -> Undo -> B` and `Undo -> Redo` preserve both active slot and Slot B across all six plug-ins. No `ADI-Q` or DSP core changes.
  - *Checks:* All six plug-ins (`ADICParameterTests` `0 failures`, `ADIDSDisplayTests`, `ADIGMidiTests`, `ADIClipChecks`, `ADILDisplayHistoryTests`, `ADILWorkflowTests --ui-history`, `StillDspTests`) PASS under Clang 18 ASan/UBSan + Xvfb with `de_DE.UTF-8` `LC_NUMERIC`; GCC 13 `-Os -ffp-contract=off -Werror` passes on all five modified plug-ins (C++17 on `ADI Still`, C++20 on `C`/`DS`/`G`/`Clip`).

---

## 2026-12-12 — Pre-landing reviews: built-in devices (`shifter`, `redux`, `echo`, `utility`, `eq-eight`) & `Audio-Plugins` (`codex/plugins-ci`, `gemini/adi-l-loudness`, `gemini/suite-basics`)

Verification build environment (Linux x86_64):
- `arieladi/Adi`: GCC 13.3.0, Debug, `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=ON` under Xvfb; standalone C++ click/DSP probes compiled against each branch's DSP sources.
- `arieladi/Audio-Plugins`: GCC 13.3.0, `MinSizeRel` (`-Os -ffp-contract=off -DCMAKE_COMPILE_WARNING_AS_ERROR=ON`) and `Release` (`-O3`); offline before/after VST3 + DSP renders bit-compared against `origin/main` (`c2b5f1cc`).

---

### 1. `arieladi/Adi` — `gemini/shifter-live` (`6ddc9cce`, merge-base `56532561`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `6/6` suites PASS (`adi_shifter_tests`, `adi_shifter_pd_tests`, `adi_pd_native_devices_tests`, `adi_builtin_devices_tests`, `adi_builtin_value_tests`, `adi_ui_shell_tests`).
- **Verified working:** Mode ranges/curves (`Pitch ±24 st`, `Freq ±5 kHz` curved, `Ring 10 Hz..5 kHz` log, `Fine ±50 ct / ±500 Hz`, ascending `DelayTime 1..1000 ms`), `mappingVersion: 2` v1 saved-song migration, `Wide` gating `Spread`, half-Window Pitch latency (`SC-603`/`ADR-0283 d13`), WSOLA grain alignment, inactive-control dimming.
- **High — 40 ms dropout + full-scale click switching `Freq`/`Ring` -> `Pitch`** (`adi_daw/src/adi/dsp/shifter.cpp:494-496`): `l.pitch.line` is not fed while in `Freq` or `Ring` mode, so its buffer stays zero. Switching to `Pitch` on a `0.5`-amp 220 Hz sine crossfades into silence and ~39 ms (`Window/2`, offset `+1861`) later snaps `0.04948 -> 0.49860` (`maxStep = 0.44912`). **Fix:** Keep writing incoming `feed` into `l.pitch.line` in `Freq`/`Ring` (or pre-fill history on mode switch).
- **Medium — Click when `Coarse` leaves unison during an active `Window` crossfade** (`adi_daw/src/adi/dsp/shifter.cpp:271-276`): Sets `delay[0] = fadeFromDelay`, snapping out of the active `fadeToDelay` blend in one sample (reproduced: `Window 80 -> 20 ms`, then `+256` samples `Coarse 0 -> 7 st`, `maxStep = 0.14670`, ~10x natural slope). **Fix:** Ramp out of `readRest()` (`rest = 1.0 -> 0`) instead of snapping `delay[0]`.
- **Medium — Random LFO `Width = 50%` silences right-channel modulation** (`adi_daw/src/adi/dsp/shifter.cpp:467`): `leftRandom * (1 - 2 * Width/100)` evaluates to `0.0` at `Width = 50%` instead of decorrelating L/R with a second independent random generator (`shifter.cpp:338`).

---

### 2. `arieladi/Adi` — `gemini/redux-live` (`c0bf316c`, base `34dc3f7a`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `6/6` suites PASS (`adi_redux_tests`, `adi_redux_pd_tests`, `adi_pd_native_devices_tests`, `adi_builtin_devices_tests`, `adi_builtin_value_tests`, `adi_ui_shell_tests`).
- **Verified working:** PolyBLEP4 fractional resampling removes clock-rounding buzz, `Rate`/`Bits` `Off` states and `+24 dBFS` headroom, 6th-order Butterworth TPT-SVF Pre/Post filters, smooth parameter ramps, `mappingVersion: 2` migration (`48000 Hz -> Off`, `24 bits -> Off`, active rates/bits preserved).
- **High — Uncompensated 6-sample downsampler delay causes a `-14.69 dB` comb-filter notch at `4.8 kHz` on `Dry/Wet = 50%`** (`adi_daw/src/adi/dsp/redux.cpp:281-325, 333-335`, `adi_daw/pd/devices/Redux.pd:24`): `hist` + 4-stage `blep` delays `dsOut` by 6 samples (impulse in at sample 10, peak at sample 16), while `dry[c]` has 0 delay and reported latency is 0. Measured at `Rate = 40 kHz`, `Bits = Off`, `Dry/Wet = 50%`: `-4.01 dB` at `2.4 kHz`, **`-14.69 dB` at `4.8 kHz`**, `-6.82 dB` at `14.4 kHz`. **Fix:** Delay-align `dry` to match the downsampler pipeline (and report latency if non-zero) or remove the fixed pipeline delay.
- **High — Quantizer step size is off by 1 full bit (`exp2(-b)` vs `exp2(1-b)`) and overshoots to `+1.25` with `DC Shift = On`** (`adi_daw/src/adi/dsp/redux.cpp:211-223`): At `Bits = 1`, `DC = 0` emits 5 levels (`-1.0, -0.5, 0.0, 0.5, 1.0`) and `DC = 1` emits 6 levels (`-0.75, -0.25, 0.0, 0.25, 0.75, +1.25`). Every legacy v1 saved song with `Bits = 1..16` plays 1 full bit cleaner (~6 dB less quantization noise) than before and than the spec. **Fix:** Use `step = std::exp2(1.0 - b)` and bound `qOn` within `[-1, 1]` for `|x| <= 1`.
- **High — `Shape = 100%` mu-law expander blows up exponentially to `+15.0 dBFS` (`5.6294`) on a `0.0 dBFS` (`1.0`) input** (`adi_daw/src/adi/dsp/redux.cpp:207-222`): `log1p(mu * |x|) / log1p(mu)` exceeds `1.0` for headroom signals `|x| > 1`, and `qOn` overshoots `1.0 -> 1.25`; inverting via `expm1(|q| * logMuPlus1) / mu` blasts `1.0 -> 5.6294` (`+15.0 dBFS`) at `Bits = 1, DC = 1, Shape = 100%` (and `+30 dBFS` on `+24 dBFS` input with `DC = 0`). **Fix:** Normalize by `kCeilingLinear` (or bound `|q| <= 1` in the companded domain) before mu-law compression/expansion.
- **Medium — `DC Shift = On` hard `1e-12` gate cliff pops `0.2500 -> 0.0000` on fading tails** (`adi_daw/src/adi/dsp/redux.cpp:217-219`): Measured `1e-9 -> 0.0` fade at 1-bit `DC = 1` holds at `+0.2500` (`-12 dBFS`) then snaps to `0.0000` (`maxStep = 0.2500`).

---

### 3. `arieladi/Adi` — `kiro/echo-live` (`217a136f`, base `34dc3f7a`) — **LAND AFTER FIXES**

- **Build & tests:** `validate_pd.py` PASS; `6/6` suites PASS (`adi_echo_tests`, `adi_echo_pd_tests`, `adi_pd_native_devices_tests`, `adi_builtin_devices_tests`, `adi_builtin_value_tests`, `adi_ui_shell_tests`).
- **Verified working:** Extended ranges (`Input -100..+39 dB` with `-inf dB` silence and text parsing, `Feedback 0..150%` soft-limited, `LfoRate 0.01..40 Hz`), smoothed Gate/Ducking threshold crossings.
- **High — Resonant DF2T low-pass sweep explodes to `155.61` (`+44 dBFS`)** (`adi_daw/src/adi/dsp/echo.cpp:259-293`): Even with 5 ms cutoff/Q smoothing, sweeping `LP` from `20 kHz -> 200 Hz` at `LPRes = 80%` on a `0.4`-amp 220 Hz sine blows up the DF2T biquads to `maxStep = 155.61442` (`+44 dBFS`). (`test_echo.cpp:312` only sweeps `4 kHz ± 2 oct`.) **Fix:** Replace DF2T biquads with a time-varying-stable TPT/SVF filter.
- **High — Severe unsmoothed clicks on nearly every control move** (`adi_daw/src/adi/dsp/echo.cpp:150-183, 305-327`): Measured on a `0.4`-amp 220 Hz sine: `Feedback 35 -> 140%` (`9.86`), `Input 0 -> +18 dB` (`2.78`), `Distort 0 -> 1` (`2.17`), `Mode Stereo -> MidSide` (`1.23`), `Mix 0 -> 100%` (`0.67`), `Input 0 -> -100 dB` (`0.40`), `GateOn` (`0.40`), `Invert` (`0.35`), `TimeL 20 -> 200 ms (Repitch=1)` (`0.30`), `Reverb` (`0.28`), `FilterOn` (`0.28`), `DuckOn` (`0.27`), `Output` (`0.26`), `Mode Stereo -> PingPong` (`0.23`). **Fix:** Smooth continuous gains/mix/feedback and crossfade discrete switches/modes.
- **Medium — `snapNote` restricts `BeatsL`/`BeatsR` to powers of 2 only, breaking `Sixteenth` divisions and shifting legacy states** (`adi_daw/src/juce/builtin_values.cpp:16-30`, `adi_daw/src/juce/builtin_host.cpp:84-88`): `Sixteenth` sync mode (`echo.cpp:102`) cannot produce odd sixteenths (`3/16`, `5/16`, `7/16`); older saved songs with non-power-of-2 synced divisions silently snap to another division (which forced editing `test_ui_shell.cpp:4674`), and pre-`real` saved states or normalized automation lanes on `Input`/`Feedback`/`LfoRate` shift without a migration.
- **Medium — `Ping Pong` still does not mono-sum input to Left first** (`adi_daw/src/adi/dsp/echo.cpp:313-315`): R-only impulse outputs `@10 ms L=0.000 R=1.000`, then `@20 ms L=0.500 R=0.000`.

---

### 4. `arieladi/Adi` — `codex/utility-live` (`ef6d3322`, base `34dc3f7a`) — **LAND AFTER FIXES**

- **Build & tests:** `4/4` suites PASS (`adi_utility_tests`, `adi_pd_native_devices_tests`, `adi_builtin_devices_tests`, `adi_ui_shell_tests`).
- **Verified working:** `Gain`, `Mute`, `Balance`, `BassFreq`, and `DC` move without clicks; `Bass Mono` uses a monotonic 2nd-order Butterworth HP on Side (no crossover bump); `Mono` cleanly bypasses `Bass Mono`/`Bass Audition`; `dialCentre = 120/155` centers `0 dB` at 12 o'clock without altering saved dB values.
- **High — Major unsmoothed clicks on routing, width, mid/side, phase, mono, and bass controls** (`adi_daw/src/adi/dsp/utility.cpp:47-80`): Measured on a `0.5`-amp 220 Hz sine (natural slope `0.0144`): `PhaseR` (`1.000`), `Width 100 -> 400%` (`0.750`), `Width 100 -> 0%` (`0.264`), `Channel Stereo -> Swap` (`0.514`), `Channel Stereo -> Left` (`0.500`), `BassMono 0 -> 1` (`0.331`), `BassAudition 0 -> 1` (`0.265`), `Mono 0 -> 1` (`0.264`), `MidSide 0 -> 100%` (`0.250`), `MidSideMode 0 -> 1` (`0.250`). **Fix:** Smooth `Width` and `Mid/Side` and crossfade discrete routing/phase/mono/bass switches over ~5 ms.
- **Medium — `-inf dB`, `50L..C..50R`, and `100M..0..100S` exist only in card display text, not host parsing/formatting** (`adi_daw/src/juce/builtin_cards/utility.hpp:42-53`): Typing `"-inf dB"`, `"25L"`, or `"50M"` into numeric entry is rejected by `builtin_host.cpp::paramValueFromText`, and automation lanes / host readouts still print `"-120 dB"` / `"-100 %"`.
- **Medium (merge hazard with `SC-607`) — `utility_card::enabled` hardcodes `value(data, "3", 1.) < .5`** (`adi_daw/src/juce/builtin_cards/utility.hpp:35`, `test_ui_shell.cpp:22972`): Assumes channel order `Left, Right, Swap, Stereo`. When `SC-607` reorders `Channel` to `Left, Stereo, Right, Swap`, `Stereo` becomes `1/3 < 0.5` and disables `Width` and `Mid/Side` in `Stereo` mode. **Fix:** Match the channel label (`"Left"` / `"Right"`) rather than ordinal `< 0.5`.

---

### 5. `arieladi/Adi` — `codex/eq-eight-live` (`f9495fd0`, base `34dc3f7a`) — **LAND AFTER FIXES**

- **Build & tests:** `5/5` suites PASS (`adi_eq_eight_tests`, `adi_eq_eight_pd_tests`, `adi_pd_native_devices_tests`, `adi_builtin_devices_tests`, `adi_ui_shell_tests`).
- **Verified working:** Flat `Hi-Quality` passes impulses bit-identically at 0 latency (`SC-606`), `Audition` uses a true bandpass centered on the band's frequency and Q, card disables `Gain` for Cut/Notch types.
- **High — Full-scale click + live latency jump (`0 <-> 16` samples) whenever `Gain` leaves or crosses `0.0 dB` (or `Audition`/`Scale=0` toggles) with `Hi-Quality = On`** (`adi_daw/src/adi/dsp/eq_eight.cpp:79-106`): Crossing `0.0 dB` flips `latency()` between `0` and `16` samples and resets `bands_ = {}; up_ = {}; down_ = {}; firPos_ = 0;` in a single sample. Measured on a `0.5`-amp 220 Hz sine: `Band1 Gain 0 -> +0.1 dB` (`maxStep = 0.49979`), `+6 -> 0 dB` (`0.46912`), `Audition 0 -> 1 (HQ=1)` (`0.49979`), `Scale 100 -> 0% (HQ=1)` (`1.25673`), `HiQuality 0 -> 1` (`0.99722`). **Fix:** Do not toggle a 16-sample FIR latency or zero filter states on live gain moves through `0 dB` (use 0-latency oversampling or crossfade without dynamic latency switches).
- **High — `Audition` in `L/R` and `M/S` modes runs on both channels instead of soloing the edited channel** (`adi_daw/src/adi/dsp/eq_eight.cpp:110-114, 224-236`): Reproduced: in `M/S` mode with `Edit = Side` and `Audition = 1`, feeding a pure mono (**Mid-only**) `0.5`-amp 1 kHz sine outputs `outL = 0.5000, outR = 0.5000` instead of `0.0000`; in `L/R` mode with `Edit = R`, feeding L-only outputs `outL = 0.5000`. **Fix:** Mute the non-edited channel (`c != editedCurve`) while `Audition` is active in `L/R` and `M/S` modes.
- **Medium — Unsmoothed `Scale` and `Mode` clicks even with `Hi-Quality = Off`** (`adi_daw/src/adi/dsp/eq_eight.cpp:175-198`): `Scale 100 -> 0%` (`HQ=0, +12 dB @ 220 Hz`) clicks at `maxStep = 0.23303`; `Mode Stereo -> M/S (Audition=1)` clicks at `0.12623`.

---

### 6. `arieladi/Audio-Plugins` — `codex/plugins-ci` (`8ab09212`, base `c2b5f1cc`) — **LAND**

- **Warnings-as-errors:** Verified in generated `build.ninja` (`MinSizeRel`, `-DCMAKE_COMPILE_WARNING_AS_ERROR=ON`): `-Werror` / `/WX` stayed on for all project targets; GCC 13's `-Wno-dangling-reference` is scoped strictly to JUCE's `juce_gui_basics_2.cpp` (`CMakeLists.txt:45-55`). `cmake/SuiteDependencies.cmake:62-66` keeps `-Wall -Wextra -Wpedantic` (+ GCC `-Wno-maybe-uninitialized`, already in JUCE's default) on wrapper targets while DSP component libraries keep `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror`.
- **CI:** Run `48899894576` green on all three platforms (`ubuntu-24.04`, `windows-2022`, `macos-15`); `word guard` (`48899893988`) green. `FX/ADI-View/Source/Processor.cpp` and `FileAudition.cpp` keep `adiview::AtomicSharedPtr` strictly off the audio thread.
- **Before/after audio renders vs `origin/main` (`c2b5f1cc`):** **Bit-identical (`bitDiffs=0, maxAbsDiff=0, rmsDiff=0`) across all 8 plug-ins**:
  - `ADI-L` (8 styles x 1x/4x + True Peak, `524,288` samples): `bitDiffs=0` (both `-Os` and `-O3` vs `main -O3`).
  - `ADI-Q`, `ADI-Clip`, `ADI Still`, `ADI-C`, `ADI-DS` (default + Split-Band exercising `FixedSplitConvolver`), `ADI-G`, `ADI-View` (default + active modes, `96,000` samples each): `bitDiffs=0` on all 14 comparisons.
- **Non-blocking follow-ups:**
  - **Medium (CI timing flake observed on `macos-15` in downstream run `48948538819`):** `FX/ADI-Q/Tests/InfoCardTests.cpp:1122-1134` checks a 150 ms wall-clock fade window (`3000..3150 ms`) inside a `3550 ms` loop and intermittently fails `Idle selected card must fade out without repeatedly reopening` on loaded runners.
  - **Low:** Linux `Release` (`-O3`) with GCC 13 + `-Werror` trips `-Werror=array-bounds` on the dead scalar tail loop in `FX/ADI-L/Source/Dsp/FloatRealTransform.h:43` (`MinSizeRel` `-Os` passes).

---

### 7. `arieladi/Audio-Plugins` — `gemini/adi-l-loudness` (`cda10815`, on `8ab09212`) — **LAND AFTER FIXES**

- **Build, CI & sound:** `DspEngine.cpp` builds clean under GCC 13 `-Os -ffp-contract=off -Werror`; CI run `48948538819` passed `43/43` on `ubuntu-24.04` and `windows-2022` (`macos-15` failed `42/43` only on the unrelated `ADI-Q` `InfoCardTests.cpp:1134` flake; `word guard` `48948538794` passed). Before/after `ADI-L` DSP render (8 styles x 1x/4x + True Peak, `524,288` samples) vs `origin/main` (`c2b5f1cc`): **bit-identical (`bitDiffs=0, maxAbsDiff=0, rmsDiff=0`)**.
- **Medium — Clicking Reset (`R`) on the Loudness meter while transport is stopped leaves `I`, `LRA`, `Max M`, and `Max S` stuck on screen** (`FX/ADI-L/Source/DspEngine.cpp:665`, `FX/ADI-L/Source/MeterDisplayView.h:27`): `resetPeakHold()` (`DspEngine.cpp:666-672`) and `resetGainReductionHold()` (`673-676`) clear `implementation->published` immediately, whereas `resetLoudness()` only sets `clearLoudness` to be processed on the next `process()` audio block. Reproduced directly against `DspEngine`: after measuring a loud pass (`BEFORE: I=-0.53 maxM=-0.51 maxS=-0.51`), calling `resetLoudness()` with transport stopped leaves `meters()` returning `STOPPED: I=-0.53 maxM=-0.51 maxS=-0.51`. **Fix:** Clear `published.{momentary,shortTerm,integrated,range,maxMomentary,maxShortTerm}` inside `resetLoudness()` and refresh `snapshot = processor.meters(); repaint(loudArea);` in `MeterDisplayView.h:27`.

---

### 8. `arieladi/Audio-Plugins` — `gemini/suite-basics` (`189f034a`, on `cda10815`) — **LAND AFTER FIXES**

- **Build, CI & sound:** CI run `48948538888` passed `43/43` on all three platforms (`ubuntu-24.04`, `windows-2022`, `macos-15`); `word guard` (`48948538858`) passed. Rebuilt `Still_VST3`, `ADIClip_VST3`, `ADIC_VST3`, `ADIDS_VST3`, `ADIG_VST3`, and `ADI-L` on Linux and bit-compared all 8 plug-ins vs `origin/main` (`c2b5f1cc`): **bit-identical (`bitDiffs=0, maxAbsDiff=0, rmsDiff=0`)** across every plug-in (`ADI-L` `524,288` samples + all 7 other plug-ins x 2 modes = `96,000` samples each).
- **High — Saved states rejected under comma-decimal system locales** (`Shared/ComparisonSlots.h:138, 172, 225`): `writeToTree` writes dot-decimal floats (`"0.5"`), while `parseNormalisedFloat` parses them with locale-dependent `std::strtod`, which fails at `.` under comma-decimal `LC_NUMERIC` locales (`de_DE`, `fr_FR`, `es_ES`, etc.). Because `ADI-C`, `ADI-DS`, `ADI-G`, and `ADI Still` require `readFromTree(...) == true` inside `restoreState`/`applyState`, those four plug-ins reject their own saved project states on comma-decimal hosts. **Fix:** Replace `std::strtod` with `adi::fromCharsFloat` from `Shared/DecimalFloat.h:112`.
- **Medium — Undo after an A/B slot switch leaves the active slot desynced and destroys Slot B** (`FX/ADI Still/Source/PluginProcessor.cpp:209-225`, `FX/ADI-C/Source/Processor.cpp:412-417`, `FX/ADI-DS/Source/Processor.cpp:207-211`, `FX/ADI-G/Source/Processor.cpp:236-242`, `FX/ADI-Clip/Source/Processor.cpp:225-230`): Switching `A -> B` pushes an `"A/B"` Undo step for parameters without restoring `activeSlot` on Undo/Redo (unlike `ADI-L`'s `FX/ADI-L/Source/PluginProcessor.cpp:319-324`). Reproduced on a live `ADI-C` instance: Slot A `threshold = -10.0 dB`, Slot B `-30.0 dB`; switch `A -> B` (`slot=1, thr=-30.0`), `undo()` (`slot=1, thr=-10.0` — parameters reverted to A while staying on Slot B), then switch `-> A -> B` (`slot=1, thr=-10.0` — Slot B's `-30.0 dB` is overwritten and lost). **Fix:** Restore `comparison`/`banks` slot state inside Undo/Redo (as in `ADI-L`) or exclude slot switching from parameter-only Undo.

---

## 2026-12-12 — Audio-Plugins branches rebased and pushed

**For win:** both branches are now pushed to `arieladi/Audio-Plugins`, rebased cleanly onto `origin/codex/plugins-ci` (`8ab0921`) so CI runs on both:

- `gemini/adi-l-loudness` at `cda1081` (rebased cleanly from `fa99a91` onto `8ab0921`).
- `gemini/suite-basics` at `189f034` (rebased from `c64bb74` onto `cda1081`; resolved the `FX/ADI-L/Source/PluginEditor.cpp` conflict by keeping `Shared/DecimalFloat.h` and `adi::isCommandResetClick(event)`).
- Re-verified after rebase under Clang 18 ASan/UBSan (`ADIClipChecks`, `ADICParameterTests`, `ADIGMidiTests`, `ADIDSDisplayTests` all PASS; `ADI-L` `PluginEditor.cpp`, `PluginProcessor.cpp`, and `UiHistoryTests.cpp` compile with zero new warnings).

---

## 2026-12-12 — Audio-Plugins CI (`codex/plugins-ci`)

**For win: plugins-ci green**

- **Branch:** `codex/plugins-ci` in `arieladi/Audio-Plugins` at `8ab0921` (`8ab092128ecd50f3f60ad74a3ce74993bf8258ef`).
- **CI runs (all green):**
  - `Build and test plug-ins` (`48899894576`): `ubuntu-24.04` (29m41s), `windows-2022` (42m15s), `macos-15` (32m27s) — all builds (VST3 + CLAP) and all CTest suites passed.
  - `word guard` (`48899893988`): passed.
- **Fixes landed on top of `ab4dfec` (no change to any plug-in's sound; `-Werror` kept intact for project code, with JUCE's GCC 13 `-Wno-dangling-reference` exemption scoped to `juce_gui_basics_2.cpp`):**
  - `07eaf6d`: Bit-exact `PeakWindow::finiteMagnitude` in `FX/ADI-L/Source/Dsp/PeakWindow.h` (fixes MSVC `/O1` `MinSizeRel` subnormal flush under DAZ in `ADILFoundationTests`); mutex-backed `adiview::AtomicSharedPtr` in `FX/ADI-View/Analysis/AtomicSharedPtr.h` and C-locale `adi::fromCharsFloat` in `Shared/DecimalFloat.h` for Apple libc++.
  - `80badd3`: Removed unused x86 `<xmmintrin.h>` in `FX/ADI-L/Source/Dsp/ExpandedExp.h`, fixed ARM64 unused-parameter/variable warnings in `FX/ADI-L/Source/Dsp/UpdatingConvolver.h` and `FX/ADI-L/Source/Dsp/BlockEngine.h`, and accepted XNU page-rounded POSIX shm `st_size` under `__APPLE__` in `FX/ADI-View/Source/LocalMapping.cpp`.
  - `7d3f0cb`: Switched the remaining two aliased `std::atomic<std::shared_ptr<...>>` members in `FX/ADI-View/Source/ScopePeakOverviewJobs.h` to `adiview::AtomicSharedPtr`.
  - `8ab0921`: Fixed dangling float plane pointer `p` in `FX/ADI-G/tests/test_mix_gate.cpp` (`ADIGClassicTests` heap-use-after-free abort on macOS), disabled FP contraction (`-ffp-contract=off` on GCC/Clang/AppleClang matching MSVC `/fp:precise`) in `FX/ADI-C/CMakeLists.txt`, `FX/ADI-L/CMakeLists.txt`, and `FX/ADI-Q/CMakeLists.txt` (fixes ARM64 FMA 1-ULP drift in `ADICQualityTests`, `ADICLegacyEnvelopeTests`, `ADICParameterTests`), and switched macOS-colliding `ctrlModifier`/`isCtrlDown()` UI test/reset modifiers to `commandModifier`/`isCommandDown()` in `ADI-L` and `ADI-Q`.

---

## 2026-12-11 — Redux Live 12 parity (`SC-511`, `ADR-0280 d7`): `gemini/redux-live`

**For win:** ready for review and landing at `c0bf316c` on `gemini/redux-live` (branched from `origin/main` `34dc3f7a`, pushed; not merged; 10 files changed).

- **Fail-first TDD before fix:** `adi_redux_tests` (`18` failures), `adi_redux_pd_tests` (`3` failures), `adi_builtin_devices_tests` (`7` failures), `adi_ui_shell_tests` `reduxCardControls` (`5` failures) — covering ZOH buzz at Jitter 0, missing `Rate`/`Bits` `Off` positions, hard-clipping above `0 dBFS`, `-6 dBFS` DC offset on silence at 1 bit with `DC Shift`, weak Pre/Post slopes, per-channel Jitter RNG drift, unsmoothed parameter steps, legacy saved-song migration, and `Octave`/inactive control greying.
- **Fixes (`adi_daw/src/adi/dsp/redux.{hpp,cpp}`, `adi_daw/src/adi/pd_builtins/redux_tilde.cpp`, `adi_daw/pd/devices/Redux.pd`, `adi_daw/src/juce/builtin_host.cpp`, `adi_daw/src/juce/builtin_cards/redux.hpp`):**
  - **Fractional resampling:** 4-point cubic Hermite input interpolation + 4-point cubic B-spline PolyBLEP step reconstruction (`1 kHz @ 11025 Hz` clock-rounding buzz dropped from `0.009447` to `0.000007` while keeping exact aliasing `7 kHz @ 8 kHz -> 1 kHz`, far bin `0.0`).
  - **Live 12 `Rate` / `Bits` ranges & `Off`:** `Rate` `20 Hz..40 kHz` + `Off` (default `Off`), `Bits` `1..16` + `Off` (default `Off`), bypassing downsampler/filters/Jitter and quantizer/Shape/DC Shift cleanly when `Off`. Preserves all parameter IDs (`1..9`) and migrates legacy v1 saved songs (`48000 Hz -> Off`, `24 bits -> Off`, active values preserved) with `mappingVersion: 2`.
  - **Headroom & zero-DC `DC Shift`:** Companding quantizer operates up to `+24 dBFS` headroom ceiling (no hard-clipping on `+12 dBFS` signals); `DC Shift` uses a zero-preserving mid-rise curve (`0.000000` peak on silence at 1 bit).
  - **Steep Pre/Post filters:** 6th-order Butterworth TPT-SVF (`36 dB/oct`, `-37.5 dB` rejection at `7 kHz` for `8 kHz` rate with `0.000 dB` passband droop at `1 kHz`).
  - **Shared-clock Jitter & full smoothing:** Single shared clock and RNG stream across channels with bounded antisymmetric stereo phase offset (`±0.55` samples; mono `440 Hz` corr `0.9996`, `7311 Hz` corr `0.8855`); `5 ms` ramps across all 9 controls plus 2-slot `Shape` output crossfade (every move step `< 0.012`).
  - **Card UI (`redux.hpp`):** Displays `"Off"` / `"40.00 kHz"` / `"16.0 bits"`; greys out `Octave` whenever `Post` is off or `Rate` is `Off`, `Jitter`/`Pre`/`Post` when `Rate` is `Off`, and `Shape`/`DC Shift` when `Bits` is `Off`. Nothing added beyond Live's controls.
- **Verification (Clang 18.1.3, RelWithDebInfo, `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=ON`):**
  - `ctest` (`6/6` passed): `adi_redux_tests` (`86/0`), `adi_redux_pd_tests` (`27/0`), `adi_pd_native_devices_tests` (`291/0`, `Redux.pd max-error 0`), `adi_builtin_devices_tests` (`307/0`), `adi_builtin_value_tests` (`16/0`), `adi_ui_shell_tests` (pass, including `reduxCardControls`).
  - All 6 Python validators (`validate_pd.py`, `validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_schema.py`, `validate_starter_drums.py`): `0` problems.
  - `bash adi_daw/tools/run_sanitizers.sh` (ASan/UBSan/LSan): `30/30` passed (`11.21 s`), plus sanitized `adi_redux_tests` (`86/0`) and `adi_builtin_devices_tests` (`307/0`) passed.

---

## 2026-12-11 — Shifter Live 12 parity (`SC-512`, `SC-603`, `ADR-0280 d7`, `ADR-0283 d13`): `gemini/shifter-live`

**For win:** ready for review and landing at `6ddc9cce` on `gemini/shifter-live` (branched from `origin/main` `56532561`, pushed; not merged; 11 files changed).

- **Fail-first TDD before fix:** `adi_shifter_tests` (`41` failures), `adi_shifter_pd_tests` (`12` failures), `adi_builtin_devices_tests` (`14` failures), `adi_ui_shell_tests` `shifterCardControls` (`8` failures) — covering Pitch/Freq/Ring `Coarse`, `Fine`, `LFO Amount`, and `Env Amount` ranges/curves, reversed unsynced `Delay Time`, `Spread` active with `Wide` off, dual-tap pitch flutter, missing half-Window latency reporting (`ADR-0283 d13`), dry buffer truncation above `8192` samples, unsmoothed control clicks, legacy saved-song migration, and inactive-control greying.
- **Fixes (`adi_daw/src/adi/dsp/shifter.{hpp,cpp}`, `adi_daw/src/adi/pd_builtins/shifter_tilde.cpp`, `adi_daw/pd/devices/Shifter.pd`, `adi_daw/src/juce/builtin_host.cpp`, `adi_daw/src/juce/builtin_cards/shifter.hpp`, `adi_daw/src/juce/ui_builtin_cards.cpp`):**
  - **Live 12 ranges & curves:** `Coarse` Pitch `±24 st`, Freq curved `±5 kHz`, Ring log `10 Hz..5 kHz`; `Fine` Pitch `±50 ct`, Freq/Ring `±500 Hz`; `LFO Amount` / `Env Amount` scaled per mode (no `*1000` blowup in Freq/Ring); unsynced `Delay Time` `1..1000 ms` log (default `250 ms`, ascending left-to-right). Preserves all parameter IDs (`1..33`) and migrates legacy v1 saved songs (`mappingVersion: 2`).
  - **Pitch engine, latency & smoothing:** Correlation-aligned WSOLA dual-grain engine with cubic Hermite interpolation and parabolic sub-sample lag refinement (flutter RMS ratio raised from `0.0598`/`0.1560` to `0.9894`/`0.9864` at `+7`/`+12 st`); exact `Window/2` latency reported in Pitch mode (`0` in Freq/Ring) with properly sized dry alignment buffer; `Wide` gates `Spread` cleanly; shared L/R random LFO seed; `8 ms` scalar smoothing + `20 ms` crossfaded delay/window transitions.
  - **Card UI (`shifter.hpp`, `ui_builtin_cards.cpp`):** Mode selector uses `"Freq"`, displays mode-accurate values/units, and greys out inactive controls across modes and toggle states (including expanded/remainder views). Nothing added beyond Live's controls.
- **Verification (Clang 18.1.3, RelWithDebInfo, `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=ON`):**
  - `ctest` (`6/6` passed): `adi_shifter_tests` (`95/0`), `adi_shifter_pd_tests` (`59/0`), `adi_pd_native_devices_tests` (`291/0`, `Shifter.pd max-error 0`), `adi_builtin_devices_tests` (`315/0`), `adi_builtin_value_tests` (`16/0`), `adi_ui_shell_tests` (pass, including `shifterCardControls`).
  - Python validators (`validate_pd.py`, `validate_ci.py`, `validate_ops.py`): `0` problems.
  - `bash adi_daw/tools/run_sanitizers.sh` (ASan/UBSan/LSan): `30/30` passed (`11.32 s`), plus sanitized `adi_shifter_tests` (`95/0`) and `adi_builtin_devices_tests` (`315/0`) passed.

---

## 2026-12-11 — CI self-hosted runner switch (`gemini/runner-switch`)

**For win: runner switch.**

- **Branch:** `gemini/runner-switch` at `57acaadf` (from `main` `34dc3f7a`, pushed; not merged).
- **Changed (`.github/workflows/ci.yml`, `.github/workflows/ui.yml`; no changes to job steps or matrix OS names):**
  - Switched every macOS job/leg via `vars.MAC_RUNNER == 'self'` (`["self-hosted","macOS","mac-self"]`, default `macos-latest`) and every Windows job/leg via `vars.WIN_RUNNER == 'self'` (`["self-hosted","Windows","salon"]`, default `windows-latest`): `research-assets`, `validators`, `build`, `strict`, `juce` in `ci.yml`, and `shell` in `ui.yml`.
  - Added the fork-PR guard (`github.event_name != 'pull_request' || github.event.pull_request.head.repo.full_name == github.repository`, parenthesized and combined with any existing `if`) to every job that can run on a self-hosted runner.
- **Verification:** `adi_daw/tools/validate_ci.py` (PASS, 0 problems), all 6 `validate_*.py` scripts, `adi_daw/collab/win/tools/test_land_checks.py` (186/186 PASS), `.github/scripts/test_markdown_only.sh` (16/16 PASS), and `yaml.safe_load` parse on both workflow files.

---

## 2026-12-11 — `#890` (`fix/waste`) trimmed; Audio-Plugins push status

**For win: #890 trimmed.**

- **`#890` `fix/waste` (`b00c9956`, pushed):** Reverted all `RemoteDevice` and `ClipPlayback` idle-sleep changes (15 files, including `Session`, `Transport`, `WindowState`, `LaunchPagedAudio`, `DeviceModel`, and both new idle-poll tests) back to merge-base `685817f7`. Kept the remaining four optimizations intact (`21` files vs `685817f7`): Arrangement scroll/zoom write coalescing, WAV writer header flushing, `HybridReverb`/`LiveReverb`/`Saturator` parameter caching, and Re-Pitch sinc tap cap.
- **Verification (`-DADI_WERROR=ON`, Clang ASan/UBSan):** All `14` touched/reverted suites pass (`adi_clip_playback_tests`, `adi_clip_candidate_ready_tests`, `adi_remote_device_tests`, `adi_remote_session_tests`, `adi_session_warp_integration_tests`, `adi_link_playback_tests`, `adi_ui_document_tests`, `adi_wav_file_tests`, `adi_progressive_decode_tests` (`122/0`, `detect_leaks=0` for system `dlopen` FFmpeg), `adi_audio_recording_tests`, `adi_hybrid_reverb_tests`, `adi_reverb_tests`, `adi_saturator_tests`, `adi_streaming_warp_rates_tests`), `adi_daw/tools/run_sanitizers.sh` (`30/30`), and all `6` `validate_*.py` scripts pass.
- **Audio-Plugins push:** `git push -u origin gemini/adi-l-loudness gemini/suite-basics` still refused with HTTP 403 (`Permission to arieladi/Audio-Plugins.git denied to arieladi`); both branches remain ready locally (`fa99a91`, `c64bb74`).

---

## 2026-12-11 — Verification reviews: `#884`, `#885`, `#890`, `codex/sc-research-1/-4/-6/-7/-8/-9`, `Audio-Plugins` (`codex/plugins-ci`)

Single-round checks of the pushed fixes on Linux x86_64 with GCC 13.3.0 (`-DADI_WERROR=ON`, plus `-DADI_WITH_JUCE=ON -DADI_WITH_PD=ON` for GUI shell targets and `-DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_COMPILE_WARNING_AS_ERROR=ON` for `Audio-Plugins`), alongside GitHub Actions CI across Linux, macOS, and Windows. Reporting user-impacting issues and build/test/CI breaks only.

### 1. Builder fix follow-ups (`#884`, `#885`, `#890`)

- **PR #884 (`fix/open-safety` @ `8b10b649`) — LAND**
  - Checked `adi_daw/src/adi/project_files.cpp:352-368` (writes `fs::weakly_canonical` into `paths["abs_path_hint"]`) and `adi_daw/tests/test_media_ops.cpp:747-752` (`fs::equivalent` check).
  - Local GCC 13.3.0 `-DADI_WERROR=ON`: `adi_project_files_tests` (`236/0`), `adi_media_ops_tests` (`159/0`), `adi_collect_export_tests` (`162/0`) pass.
  - CI: `windows x86_64 · msvc · ms stl`, `GUI shell` (all 3 OSes), `JUCE on` (macOS & Windows), `sanitizer suites`, `zero warnings + hardened libstdc++ (clang & gcc)`, `macos`, `ubuntu` gcc/arm64/i386, and all validators pass. (The only red leg, `ubuntu x86_64 · clang · libstdc++`, hit the 60-minute job timeout during `Build` before running tests.)
- **PR #885 (`fix/deps-1209` @ `dd7506ae`) — LAND**
  - Checked `adi_daw/tests/ui_test_hygiene.hpp:29,35` (`juce_XWindowSystem_linux.cpp:2703 -> 2713`).
  - CI: `GUI shell / ubuntu-latest` and every non-infra leg pass (`GUI shell` macOS & Windows, `JUCE on` macOS & Windows, `windows msvc`, `macos`, `ubuntu` gcc/clang/arm64/i386, sanitizers, hardened gcc/clang, validators). (The only red leg, `zero warnings + hardened libc++ (apple clang)`, was `cancelled` with `steps: []` waiting for a macOS runner.)
- **PR #890 (`fix/waste` @ `02f504c8`) — LAND AFTER FIXES**
  - Verified our original 21-trial idle-pause sweep now passes (`0/21` trials with drops, `0` dropped blocks vs `16/21` / `36` dropped before), `adi_session_warp_integration_tests` passes `3/3` consecutive local runs (`138.96 s`, `132.65 s`, `131.55 s`), and `adi_clip_playback_tests`, `adi_remote_session_tests`, `adi_link_playback_tests` pass locally, as do `ubuntu arm64/x86_64 gcc/clang`, `sanitizer suites`, `JUCE on · windows`, and all 3 `GUI shell` CI legs (`JUCE on · macos` and `hardened libc++ (apple clang)` were cancelled with `steps: []` acquiring macOS runners).
  - **Required fixes (1 reproduced user-facing audio-drop regression + 2 Windows/macOS CI failures):**
    1. **Automated `Device On` unbypass drops realtime audio blocks (`adi_daw/src/adi/engine/session.cpp:905, 1059-1060` + `adi_daw/src/juce/remote_device.cpp:146-152`):** When a remote plug-in starts off (`devices.enabled = 0`, so `Session::syncFlags()` calls `node.setBypassed(true)` -> `pipeline_->bypassed = true`) and `Device On` automation switches it on during playback (`DeviceAutomation::selectBypassForBlock` in `adi_daw/src/adi/engine/param_automation.cpp:86-98`, called from `adi_daw/src/adi/engine/graph.cpp:2300` on the audio thread), `pipeline_->bypassed` remains `true`. Because `RemoteDevice::Pipeline::canSleepIdle()` (`remote_device.cpp:147`) checks `if (bypassed.load(...)) return true;` before `driverRolling`, the worker stays in its `20 ms` `wake.wait_for(...)` sleep while transport rolls. Reproduced with a 21-trial 50–90 ms idle sweep (`devices.enabled = 0`, `driverRolling = true`, 256-sample @ 48 kHz blocks): **`17/21` trials drop blocks (`36` dropped blocks total — 10–16 ms of silenced audio right at the automated unbypass)**. *Fix:* Do not mark a remote device's worker as bypassed-sleepable (`inst_->setBypassed(true)`) while that device has an active `Device On` automation lane — let it sleep only when transport is stopped (`sleepWhenStopped && !driverRolling && !ownerStarting`).
    2. **`adi_remote_device_tests` fails `21/21` on Windows & macOS CI and flakes on Linux (`adi_daw/tests/test_remote_device.cpp:590-644`):** On `windows x86_64 · msvc · ms stl` and `macos arm64+x86_64 · apple clang · libc++`, all three 21-trial sweeps fail `21/21` (`240/251/247` dropped blocks on Windows; `207/213/236` on macOS), and on Linux our first `ctest` run failed `unbypass-resume` (`1/21`, `1` dropped block) before passing `5/5` subsequent runs. `sleep_for(50us)` / `sleep_until(start + b * 5333us)` on a non-RT thread cannot meet `5.33 ms` wall-clock deadlines under Windows's default `15.6 ms` timer tick or macOS timer coalescing. Replace the tight `5.33 ms` non-RT wall-clock deadline with a deterministic wakeup/event check (or a non-RT cadence safe under coarse OS timers while still well below a missing-wake stall).
    3. **`adi_clip_playback_tests` fails on Windows & macOS CI (`adi_daw/tests/test_clip_playback.cpp`):** `FAIL active playback keeps ClipPlayback worker brisk instead of sleeping 25 ms` on both `windows x86_64 · msvc · ms stl` (`14` active-transport service polls in `120 ms`) and `macos arm64+x86_64 · apple clang · libc++` (`39` polls in `120 ms`) due to OS timer coarsening of `sleep_for(1ms)` against the fixed wall-clock poll-count floor. Replace the wall-clock poll-count floor with an event/state-based check (or wait-path verification that does not depend on OS timer tick resolution).

### 2. Research-check branch fix follow-ups (`codex/sc-research-1, -4, -6, -7, -8, -9`; branch 10 dropped)

All six branches were rebuilt incrementally with GCC 13.3.0 Debug `-DADI_WERROR=ON -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON`, validated with all six `adi_daw/tools/validate_*.py` scripts, and verified end-to-end:

- **`codex/sc-research-1` @ `a56f4b566` — LAND** (`test_ui_shell.cpp:44102` press adjusted 8 px left onto the intended grid line; all 6 validators + `adi_ui_shell_tests` `7,437/0` pass, including `arrangement.png` and `devices.png`).
- **`codex/sc-research-4` @ `4ab388309` — LAND** (`.github/workflows/ui.yml:135` adds `imagemagick`, `freeze_commands.cpp:465,469` explicit `long double` cast; all 6 validators + `adi_freeze_commands_tests` + `adi_ui_read_only_save_tests` + `adi_ui_save_copy_tests` under `1600x1000x24` Xvfb pass).
- **`codex/sc-research-6` @ `d7656ec82` — LAND** (`test_ui_shell.cpp:2994` updated to `Change "Song Tempo"`; all 6 validators + `adi_ui_shell_tests` `7,423/0` pass).
- **`codex/sc-research-7` @ `cbebd4e96` — LAND** (`ui_mixer.cpp:1586` clamps bright RMS bar to `std::min(level.peak, level.rms * sqrt(2))` with new 0.9 square-wave test, `test_ui_shell.cpp:3487-3491, 3800-3804` updated for 260 px Mixer View floor, `mixer.png` and `mixer-view.png` regenerated; all 6 validators + `adi_ui_window_state_tests` + `adi_ui_shell_tests` `7,435/0` pass).
- **`codex/sc-research-8` @ `52adcb575` — LAND** (`ui_look.cpp:136` uses lit dark ink for `live.returnTap` in both states, verified by new `Pre` pixel check in `test_ui_shell.cpp:3320-3337`; all 6 validators + `adi_ui_shell_tests` `7,435/0` pass).
- **`codex/sc-research-9` @ `78818b5f3` — LAND** (`ui_shell.cpp:2055` only clears `error_` when `error_ == previousMessage` so placeholder load errors stay visible, tested in `test_ui_mix_functions.cpp:647-657`; `browserDevices` opens with `device::withBuiltinDevices()` and attaches track rendering so `#if ADI_WITH_PD` passes; `[P:7.5-floating#13]` restored and `parity-7.5-floating.md` row 13 updated; all 6 validators including `validate_parity.py` + `adi_ui_shell_tests` `7,468/0` under `ADI_WITH_PD=ON` + `adi_ui_mix_functions_tests` `319/0` pass; supersedes dropped branch 10).

### 3. `arieladi/Audio-Plugins`

- **`codex/plugins-ci` @ `c3294e0f` — LAND AFTER FIXES**
  - **Sound check:** Audited every touched source file (`RealFftPlan.cpp`, `ADI-Clip/Source/Editor.cpp`, `ADI-DS/Source/adi/mix/deesser/Core.cpp`, `FixedSplitConvolver.hpp`, `ADI-L/Source/Dsp/{ClearUnpairedEnvelope,EnvelopePrimitives,Multirate}.h`, `ADI-Q/ThirdParty/ZLEqualizer/source/dsp/{lock/spin_lock,vector/highway_import}.hpp`, `ADI-View/Source/Editor.cpp`): compiler-portability/warning fixes only, zero algorithm or sound changes.
  - **Required fixes (all 3 CI OSes currently fail; Linux GCC 13 failure also reproduced locally):**
    1. **Linux CI missing package (`.github/workflows/build-and-test.yml:31`):** `ubuntu-24.04` fails to compile at `juce_gui_basics.h:397: fatal error: X11/extensions/XInput2.h: No such file or directory`. Add `libxi-dev` to the `apt-get install` line.
    2. **Linux GCC 13 `-Werror=dangling-reference` in JUCE (`cmake/SuiteDependencies.cmake:65-66`):** Reproduced locally on Ubuntu 24.04 with `gcc-13`/`g++-13`, `-DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DADI_BUILD_C=ON -DBUILD_TESTING=ON` (with `libxi-dev` installed): fails at `[34/939]` in vendored JUCE `juce_LookAndFeel_V2.cpp:413` (`const auto& button = opt.getButtons().front();` triggers `-Werror=dangling-reference`). Add `$<$<CXX_COMPILER_ID:GNU>:-Wno-dangling-reference>` to `juce_recommended_warning_flags` at `cmake/SuiteDependencies.cmake:66`.
    3. **macOS Apple Clang `-Werror,-Wfloat-conversion` (`FX/ADI-C/Source/adi/mix/key_eq/Core.cpp:197, 245`):** `macos-15` fails to compile on `if (candidate->editableRate || ...)` and `if (!impl_->editableRate)` (`double` implicitly converted to `bool`). Compare explicitly (`!= 0.0` / `== 0.0`).
    4. **Windows `MinSizeRel` `ADILFoundationTests` failure (`.github/workflows/build-and-test.yml:35`, `FX/ADI-L/Tests/PeakWindowTests.cpp:39`):** `windows-2022` passes `43/44` tests and fails `ADILFoundationTests` (`FAIL Peak output must preserve exact window chronology and float bits`) under `MinSizeRel` (`/O1`). Build `Release` in CI (matching `CMakePresets.json`) or fix `PeakWindow` bit-exactness under MSVC `/O1` FTZ/DAZ mode.
- **`gemini/adi-l-loudness` (`fa99a91`) & `gemini/suite-basics` (`c64bb74`):** Not yet pushed to `arieladi/Audio-Plugins` (local on the builder VM per the `51985fe0` HTTP 403 log note); ready to build, render-compare, and review as soon as pushed.

---

## 2026-12-11 — Audio-Plugins: `gemini/suite-basics`

**For win:** ready locally at `c64bb74` on `gemini/suite-basics` (stacked on `gemini/adi-l-loudness` `fa99a91`, based on `origin/main` `c2b5f1c`); `git push` to `arieladi/Audio-Plugins` returned HTTP 403 because this session's scoped GitHub token only includes `arieladi/Adi`.

- **Four shared header-only helpers in `Shared/` (C++17 & C++20 clean, reused once across all six plug-ins; zero edits to `FX/ADI-Q` or any plug-in's DSP sound core):**
  - `Shared/UndoShortcut.h`: unified `Ctrl/Cmd+Z` (undo) and `Ctrl/Cmd+Shift+Z` (redo) handling (`adi::handleUndoRedoShortcut`).
  - `Shared/KnobReset.h`: unified `Ctrl/Cmd+click` knob reset to parameter default (`adi::isCommandResetClick`, `adi::enableCommandClickReset`, `adi::createCommandResetSliderTextBox`).
  - `Shared/PeakReadoutReset.h`: unified meter peak / gain-reduction readout click-reset (`adi::handlePeakReadoutClick`, `adi::peakReadoutZone`) and wait-free `adi::AtomicPeakHold`.
  - `Shared/ComparisonSlots.h`: processor-owned A/B comparison bank (`adi::ComparisonBank`, `adi::ParameterComparisonSlots`) persisted in plug-in state (`<Comparison active="0|1"><SlotA .../><SlotB .../></Comparison>`), with canonical snapped capture, transactional rejection of malformed `<Comparison>` nodes, and full legacy-state compatibility.
- **Wired across all six plug-ins (`ADI-L`, `ADI-Clip`, `ADI-C`, `ADI-DS`, `ADI-G`, `ADI Still`):**
  - `ADI-L` (`FX/ADI-L`): wired all four shared helpers (fixed `Cmd+click` on macOS by switching `isCtrlDown()` to `adi::isCommandResetClick`).
  - `ADI-Clip` (`FX/ADI-Clip`): wired all four shared helpers (lowercase `'z'` shortcut support, `ClipSlider`/`ClipValueLabel` `Ctrl/Cmd+click` reset, immediate meter peak reset while stopped, and POSIX `::link` qualification on Linux).
  - `ADI-C`, `ADI-DS`, `ADI-G`: moved A/B slots from editor-local memory into `Processor` with state persistence; added keyboard focus + `Ctrl/Cmd+Z` / `Ctrl/Cmd+Shift+Z`; wired `Ctrl/Cmd+click` knob reset; added/unified clickable held-peak meter readouts (`ADI-C` & `ADI-G` held peaks + ticks; `ADI-DS` shared click zones).
  - `ADI Still` (`FX/ADI Still`): enabled `EDITOR_WANTS_KEYBOARD_FOCUS TRUE`; added `Ctrl/Cmd+Z` / `Ctrl/Cmd+Shift+Z`; wired `Ctrl/Cmd+click` knob reset (including centered readout labels); added `A`, `B`, `A > B` controls persisted in processor state; added `AtomicPeakHold` peak-hold indicator / held reduction readout with click-reset.
- **Verification (TDD red before fixes; all six suites PASS under Clang 18 ASan/UBSan after final edit, zero new warnings in `Shared/` or touched files, public-repo hygiene clean):**
  - `ADILDisplayHistoryTests` + full `ADILWorkflowTests` (`loudness panel and meter readouts` + `suite basics`): PASS.
  - `ADIClipChecks`: PASS.
  - `ADICParameterTests`: PASS (`0 failures`).
  - `ADIDSDisplayTests` (all 10 sample rates + suite basics): PASS.
  - `ADIGMidiTests` (MIDI learn, byte-exact 48-pass parameter recall, note gate, meter clock, suite basics): PASS.
  - `StillDspTests` (DSP, `PresetStoreTests`, `EditorTests` including `suite basics`): PASS.

---

## 2026-12-11 — Audio-Plugins: `gemini/adi-l-loudness`

**For win:** ready locally at `fa99a91` on `gemini/adi-l-loudness` (based on `origin/main` `c2b5f1c`); `git push` to `arieladi/Audio-Plugins` returned HTTP 403 because this session's scoped GitHub token only includes `arieladi/Adi`.

- **ADI-L (`FX/ADI-L` only; sound core and `FX/ADI-Q` untouched):**
  - Published `LoudnessMeter::Snapshot`'s `maxMomentary` / `maxShortTerm` and held output peak / true peak / gain reduction through `MeterSnapshot` (`DspEngine.{h,cpp}`, `PluginProcessor.h`) with independent instant-reset methods (`resetPeakHold`, `resetGainReductionHold`) that work both during playback and while stopped.
  - `MeterDisplayView.h`: rendered `LRA` (`LU`) and `Max M` / `Max S` in the loudness panel (respecting Absolute vs Relative units); coloured the true-peak readout in three states (`DisplayHistory.h`: `TruePeakState` normal / above ceiling / above 0 dBTP); clicking the peak or gain-reduction readout resets it independently.
  - Tests (`DisplayHistoryChecks.cpp`, `UiHistoryTests.cpp`): failed before the fix (`loudnessPanelAndMeterReadouts`); after fix, `ADILDisplayHistoryTests` and full `ADILWorkflowTests` pass under Clang 18 ASan/UBSan with zero warnings in touched files.

---

## 2026-12-11 — Review fixes: `#884` (`fix/open-safety`), `#885` (`fix/deps-1209`), `#890` (`fix/waste`)

**For win: fixes done.**

- **#884 `fix/open-safety` (`8b10b649`):** `project_files.cpp` writes `canonicalPrimary` (`fs::weakly_canonical`) into `paths["abs_path_hint"]` so Windows 8.3 short names do not survive rebasing, and `test_media_ops.cpp` checks rebased `abs_path_hint` with `fs::equivalent`. Verified under ASan/UBSan (`adi_project_files_tests`, `adi_media_ops_tests`, `adi_collect_export_tests`: 3/3 pass).
- **#885 `fix/deps-1209` (`dd7506ae`):** Updated `ui_test_hygiene.hpp:29,35` for JUCE 9.0.7's shifted headless cursor assertion (`juce_XWindowSystem_linux.cpp:2703` -> `2713`).
- **#890 `fix/waste` (`02f504c8`):**
  - `RemoteDevice` and `ClipPlayback` (including `LaunchPagedAudio` and `LaunchWarpPageBank` via shared `ClipIdleControl`) now enter the 20–25 ms idle wait **only** while transport is stopped or the device is bypassed, waking immediately on owner-thread Play, Continue, Record, PlaySelection, Launch, Locate, and Unbypass (and off-callback `Transport` calls), with zero audio-thread locks or syscalls.
  - **21-trial idle-pause -> 256-sample (`5.33 ms` @ 48 kHz) realtime resume sweeps (`adi_remote_device_tests`, 112 checks, 0 failures):**
    - Before (`a4bedd5c`): `15/21` trials with drops (`31` dropped blocks).
    - After (`02f504c8`): active-idle `0/21` (`0` dropped), unbypass-resume `0/21` (`0` dropped), play-from-stop-resume `0/21` (`0` dropped); bypassed idle `13` voluntary ctx switches/250 ms, stopped-transport idle `14` ctx switches/250 ms.
  - **`ClipPlayback` (`adi_clip_playback_tests` + `adi_session_warp_integration_tests`):** stopped idle `10` service polls/250 ms; active transport `103` service polls/120 ms (was `5` before fix). `adi_session_warp_integration_tests` passed `3/3` consecutive runs under ASan/UBSan; `adi_clip_playback_tests`, `adi_clip_candidate_ready_tests`, `adi_remote_session_tests`, `adi_link_playback_tests`, `adi_ui_document_tests`, `run_sanitizers.sh` (`30/30`), and all `6` `validate_*.py` scripts pass.

---

## 2026-12-10 — Pre-landing reviews: `codex/sc-research-1`, `codex/sc-research-3` through `codex/sc-research-10`

Single-round pre-landing reviews of the nine remaining `codex/sc-research-*` branches (`codex/sc-research-2` / PR #892 was already reviewed above as `LAND`; `codex/sc-research-2-checkpoint` skipped as requested), built and tested on Linux x86_64 with GCC 13.3.0 Debug `-DADI_WERROR=ON -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON`, plus all six `adi_daw/tools/validate_*.py` scripts. Every branch was checked against `adi_daw/docs/SANITY-CHECK.md`, `origin/basics/sc-research-log` (`8a7a9bd1`), and the ~100-product-line-per-row cap (zero rows across all nine branches exceeded ~100 added product lines; the largest single row is `SC-536` on branch 1 at `+93/-22` across `ui_export.{hpp,cpp}` and `ui_controlbar.hpp`). Reporting user-impacting issues and build/test/CI breaks only.

**Status of the four rows previously listed as unfinished (`SC-616`, `SC-667`, `SC-658`, `SC-575`):** All four were completed in follow-up commits before this review (`17f3e4e79`, `60b6fa4b2`, `27cb6ab8c`, `bd3a24d75`). `SC-616` (branch 3) and `SC-658` (branch 5) pass completely and both branches can land as-is. `SC-667` (branch 4) passes once `imagemagick` is installed for its X11 probe (only `.github/workflows/ui.yml:135` needs `imagemagick` added; the other ten rows on branch 4 are also independent and could land without `SC-667`). `SC-575` (branch 9) passes completely; branch 9's required fixes are on `SC-608` and `SC-650`, unrelated to `SC-575`.

### `codex/sc-research-1` @ `44d1e42cc` — **LAND AFTER FIXES**

- **Scope & size:** 11 rows (`SC-533, 535, 536, 569, 571, 572, 581, 584, 585, 587, 594`); `adi_daw/src/` diff `+161/-69` (12 files; largest row `SC-536` `+93/-22`). No changes outside the listed rows; all 11 match `SANITY-CHECK.md`.
- **Built & ran:** All 6 `validate_*.py` pass; `adi_settings_tests` (`367/0`), `adi_wav_file_tests` (`147/0`), `adi_ui_seams_tests` (`634/0`) pass; `adi_ui_shell_tests` **fails** (`7,437 checks, 2 failures`: `FAIL arrangement`, `FAIL devices`).
- **Required fix (CI golden failure):**
  1. `adi_daw/tests/test_ui_shell.cpp:44100-44103` presses past halfway between grid lines (`origin`) before dragging a time selection; `SC-569`'s nearest-grid snap now snaps that press forward by one grid step (`18 px`), leaving a narrower selection rectangle on Track 1 (`bbox=(328,115)-(345,176)`, `852` differing pixels) in both `adi_daw/tests/fixtures/ui/arrangement.png` and `adi_daw/tests/fixtures/ui/devices.png`. Adjust the test click point to land on the intended grid line or regenerate both golden PNGs.

### `codex/sc-research-3` @ `17f3e4e79` — **LAND**

- **Scope & size:** 11 rows (`SC-524, 525, 526, 611, 614, 616, 617, 625, 631, 634, 637`); `adi_daw/src/` diff `+145/-37` (8 files; no row near ~100 lines). Includes `538a2963` (only rewrite Track Delay text in `MixerStrip::showDelay` when the unit changes, preserving zero-allocation frames) and `17f3e4e7` (`SC-616` left-button click + Undo assertions and `SC-614` named-group expectation in `groupTracks`).
- **Built & ran (`3/3` pass + all 6 `validate_*.py`):** `adi_device_host_tests` (`60/0`), `adi_ui_seams_tests` (`634/0`), `adi_ui_shell_tests` (`7,484/0`, 0 failures).
- **Verified:** All 11 rows match `SANITY-CHECK.md`, including `SC-616` (1 ms / 1 sample arrow stepping with individual Undo steps) and `SC-625` (Cue/Solo commands disabled and Cue mode cleared when fewer than two stereo output pairs exist).
- **Findings:** None.

### `codex/sc-research-4` @ `60b6fa4b2` — **LAND AFTER FIXES**

- **Scope & size:** 11 rows (`SC-534, 560, 561, 564, 586, 595, 603, 604, 605, 606, 667`); `adi_daw/src/` diff `+236/-94` (24 files; no row near ~100 lines). Includes `db5f907e` (`SC-667`: Save a Copy suggests `<name> Copy.adi` beside the open project in `ui_main.cpp:4921-4922`, registers `adi_ui_save_copy_tests` in `.github/workflows/ui.yml` under `1600x1000x24` Xvfb) and `60b6fa4b` (`SC-595`: updates `test_link_playback.cpp:625-631` for held notes across short loop wraps).
- **Built & ran:** `adi_app` builds cleanly; all 6 `validate_*.py` pass (including `validate_ci.py`); `adi_midi_clips_tests`, `adi_link_playback_tests`, `adi_eq_eight_tests`, `adi_freeze_commands_tests`, `adi_ui_document_tests`, `adi_ui_shell_tests` all pass (`6/6`, on top of the 8 other unchanged headless suites that passed at `2dbf9cbd`).
- **Required fix (deterministic Ubuntu CI break):**
  1. **`.github/workflows/ui.yml:135` omits `imagemagick`:** `adi_daw/tests/run_save_copy_probe.py:17` invokes ImageMagick's `import` binary to watch window pixels, but `.github/workflows/ui.yml:135` installs only `xvfb xdotool` and `ubuntu-latest` (`ubuntu-24.04`) does not preinstall ImageMagick. Reproduced on Ubuntu 24.04 under `xvfb-run -a -s "-screen 0 1600x1000x24"`: `adi_ui_save_copy_tests` crashes in `0.89 s` with `FileNotFoundError: [Errno 2] No such file or directory: 'import'`. After `sudo apt-get install -y imagemagick`, both `adi_ui_read_only_save_tests` (`0.96 s`) and `adi_ui_save_copy_tests` (`1.50 s`, `PASS SC-667`) pass cleanly. Fix: change `.github/workflows/ui.yml:135` to `sudo apt-get install -y xvfb xdotool imagemagick`.
- **Non-blocking note (`SC-606`):** In `adi_daw/src/adi/dsp/eq_eight.cpp:73-95`, tying Hi-Quality oversampling latency (`0 <-> 16` samples) directly to whether any band has non-zero gain satisfies `SC-606` (unity, 0-latency pass-through when flat), but `rateChanged` clears `bands_`, `up_`, `down_`, and `firPos_` immediately whenever a band gain crosses `0 dB`, causing a step click if automated across `0 dB` with Hi-Quality on (worth smoothing/crossfading in a follow-up).

### `codex/sc-research-5` @ `27cb6ab8c` — **LAND**

- **Scope & size:** 11 rows (`SC-583, 588, 600, 601, 655, 657, 658, 659, 666, 671, 672`); `adi_daw/src/` diff `+229/-57` (17 files; no row near ~100 lines). Includes `27cb6ab8` (`SC-658`: left-button click on device title in `deviceOutputMeters`).
- **Built & ran (`3/3` pass + Xvfb pass + all 6 `validate_*.py`):** `adi_app` builds cleanly; `adi_settings_tests` (`367/0`), `adi_smf_tests` (`42/0`), `adi_ui_shell_tests` headless (`7,438/0`) and under `xvfb-run -a -s "-screen 0 1600x1000x24"` (`7,441/0`, exercising the 3 non-headless `SC-666` Settings centering checks in `windowPlaces`).
- **Verified:** All 11 rows match `SANITY-CHECK.md`, including `SC-658` (Status Bar device name + latency in samples and ms), `SC-666` (Settings centres on main window while keeping saved size), and `SC-671`/`SC-672` (multi-track and single-track MIDI import naming, track placement, and bar-aligned clip length).
- **Findings:** None.

### `codex/sc-research-6` @ `93b922f74` — **LAND AFTER FIXES**

- **Scope & size:** 10 rows (`SC-520, 527, 529, 530, 531, 568, 620, 649, 653, 654`); `adi_daw/src/` diff `+175/-75` (21 files; no row near ~100 lines). All 10 product implementations match `SANITY-CHECK.md`.
- **Built & ran:** All 6 `validate_*.py` pass; `adi_project_view_tests` (`40/0`), `adi_warp_actions_tests` (`109/0`), `adi_clip_edit_tests` (`600/0`), `adi_edit_plan_tests` (`743/0`), `adi_ui_seams_tests` (`638/0`), `adi_ui_document_tests` (`1,481/0`) pass; `adi_ui_shell_tests` **fails** (`7,423 checks, 1 failure`: `FAIL an eight-point coarse drag adds 2 BPM and leaves no text editor`).
- **Required fix (stale test assertion):**
  1. `adi_daw/tests/test_ui_shell.cpp:2994` still asserts `submitter.nextUndo()->label == "Change Tempo"` instead of `R"(Change "Song Tempo")"` after `SC-530`. Update line 2994.

### `codex/sc-research-7` @ `a3f0893c0` — **LAND AFTER FIXES**

- **Scope & size:** 11 rows (`SC-521, 574, 638, 639, 640, 641, 642, 643, 644, 646, 647`); `adi_daw/src/` diff `+122/-76` (10 files; no row near ~100 lines).
- **Built & ran:** `adi_app` builds cleanly; all 6 `validate_*.py` pass; `adi_ui_window_state_tests` (`222/0`) passes; `adi_ui_shell_tests` **fails** (`7,432 checks, 4 failures`: `FAIL mixer`, `FAIL mixer-view`, `FAIL short, the strip shows fewer sends and keeps its mixer`, `FAIL short, the strip leaves its In/Out out to keep the mixer`).
- **Required fixes (1 user-facing meter bug + 2 CI test/fixture breaks):**
  1. **User-facing meter display bug (`SC-640`/`SC-644`, `adi_daw/src/juce/ui_mixer.cpp:1585`):** `paintMeter` draws the bright RMS bar at `depth(level.rms * std::numbers::sqrt2_v<float>)` without clamping to `level.peak`. On low-crest-factor audio (square wave, synth lead, or heavily limited bus where `rms > peak / sqrt(2)`), the bright bar extends past the peak line and paints into the `> 0 dB` overload region even when `level.peak <= 1.0` (not clipping). Fix: clamp to `std::min(level.peak, level.rms * std::numbers::sqrt2_v<float>)`.
  2. **Stale golden fixtures:** Regenerate `adi_daw/tests/fixtures/ui/mixer.png` and `adi_daw/tests/fixtures/ui/mixer-view.png` for the updated meter gradient/scale and 323 px default Mixer height.
  3. **Stale 200 px short-mixer assertions (`adi_daw/tests/test_ui_shell.cpp:3481-3487`, `3789-3793`):** Both call `root.resizeMixerView(200)`, which `SC-643`'s new `WindowState::kMixerViewMinimum = 260` clamps to `260 px`, where sends and In/Out still fit. Update the test expectations/layout fixture for the 260 px minimum.

### `codex/sc-research-8` @ `c8b5e55c8` — **LAND AFTER FIXES**

- **Scope & size:** 8 rows (`SC-576, 613, 621, 626, 627, 632, 633, 636`); `adi_daw/src/` diff `+129/-33` (7 files; no row near ~100 lines).
- **Built & ran:** All 6 `validate_*.py` pass; `adi_ui_shell_tests` passes all `7,432/7,432` real checks.
- **Required fix (1 user-facing readability bug):**
  1. **Unreadable `Pre` return tap button text (`SC-636`, `adi_daw/src/juce/ui_look.cpp:136-141`):** `drawButtonBackground` paints return Pre/Post switches in `Pre` state (`getToggleState() == false`, `live.returnTap == true`) with a bright cyan fill (`look::value`, `#4fc3ea` / `#5ec8ff` across themes), but `drawButtonText` branches only on `else if (b.getToggleState())`, falling into `textColourOffId` (`look::text`, `#dcdcdc` / `#d9d9de` — ~1.5:1 contrast, barely legible) instead of dark `look::ink` (`#1a1a1a`, used on `Post`). Fix: change `ui_look.cpp:136` to `else if (b.getToggleState() || b.getProperties()["live.returnTap"])`.

### `codex/sc-research-9` @ `bd3a24d75` — **LAND AFTER FIXES**

- **Scope & size:** 9 rows (`SC-573, 575, 582, 589, 591, 608, 650, 665, 669`); `adi_daw/src/` diff `+261/-96` (17 files; no single row > ~100 lines). Includes `54466638` (`SC-575` test coordinates) and `bd3a24d7` (`SC-608` status clearing). Carries `SC-589` and `SC-650` verbatim from `codex/sc-research-10`, so landing branch 9 supersedes branch 10.
- **Built & ran:** `adi_app` builds cleanly; `adi_settings_tests` (`367/0`), `adi_cue_monitor_tests` (`302/0`), `adi_metronome_clicks_tests` (`74/0`), `adi_ui_mix_functions_tests` (`318/0`) pass; `researchReturnClipMove` (`SC-575`) and `controlBarFeedback` (`SC-591`/`SC-669`) pass with no crash. **`adi_ui_shell_tests` fails (`7,468 checks, 1 failure`) and `tools/validate_parity.py` fails.**
- **Required fixes (1 user-facing regression + 2 CI breaks):**
  1. **Placeholder plug-in failure message wiped out + `ADI_WITH_PD=ON` test failure (`SC-608`, `adi_daw/src/juce/ui_shell.cpp:2051-2056` introduced in `bd3a24d7`):**
     - **User-facing regression:** When a VST3/CLAP plug-in fails to load from the Browser, `adi_daw/src/juce/ui_main.cpp:2917-2919` sets the Status Bar to `"<name> did not load (<error>); it stays in the chain, bypassed. Undo removes it."` and returns `true` with a placeholder entry. `loadDeviceWithStatus` (`ui_shell.cpp:2053-2055`) immediately hits `if (!entry || entry->placeholder) { say({}); return true; }` and **erases that failure message**, leaving the Status Bar blank so the user never sees why the plug-in failed to load.
     - **CI break (`ADI_WITH_PD=ON`):** `adi_ui_shell_tests` fails `browserDevices` (`adi_daw/tests/test_ui_shell.cpp:6625-6628`, compiled inside `#if ADI_WITH_PD`: `FAIL a successful built-in insertion identifies its default preset in the Status Bar`) because `browserDevices` does not call `root.attachTrackRendering(*document)`, making `added`/`entry` null and causing `ui_shell.cpp:2054` to clear the status instead of showing `"Using Default Preset Auto Filter."`.
     - *Fix:* In `ui_shell.cpp:2053-2056`, only clear stale status if `load()` did not write a new message (`if (error_ == previousMessage) say({});`), preserving `ui_main.cpp:2918`'s placeholder error; and call `root.attachTrackRendering(*document)` in `browserDevices` (`test_ui_shell.cpp:5742`, matching `ui_main.cpp:2543`), so both `browserDevices` (`ADI_WITH_PD=ON`) and `adi_ui_mix_functions_tests` (`test_ui_mix_functions.cpp:645`) pass.
  2. **Parity CI break (`SC-650`, `adi_daw/tests/test_ui_shell.cpp:28865`):** Removing `[P:7.5-floating#13]` makes `adi_daw/tools/validate_parity.py` fail (`145 built rows have no [P:] tag, more than the floor's 144`). Keep `[P:7.5-floating#13]` on the updated Escape check (or update `adi_daw/collab/window/parity-7.5-floating.md` row 13 and the floor together).

### `codex/sc-research-10` @ `519b9e006` — **LAND AFTER FIXES** (or **DROP** if landing `codex/sc-research-9`)

- **Scope & size:** 2 rows (`SC-589, 650`); `adi_daw/src/` diff `+19/-4` (2 files). Both rows are already duplicated verbatim on `codex/sc-research-9`.
- **Built & ran:** `adi_ui_shell_tests` passes all `7,421/7,421` real checks; **`tools/validate_parity.py` fails**.
- **Required fix:** Identical `SC-650` parity CI break (`145 > 144`) from removing `[P:7.5-floating#13]` at `adi_daw/tests/test_ui_shell.cpp:28865`.

---

## 2026-12-10 — Pre-landing reviews: #889 (`fix/undo-known`), #890 (`fix/waste`), #891 (`fix/ui-crashes`), #892 (`codex/sc-research-2`)

Single-round pre-landing reviews against `origin/main` (`e4ca3a52`), built and tested on Linux x86_64 with GCC 13.3.0 `-DADI_WERROR=ON` (Debug for CTest suites; Release `-O3` for `#890` render-compare and CPU measurements), alongside CI across Linux, macOS, and Windows. Reporting user-impacting issues only.

### PR #889 (`fix/undo-known` @ `311682322`) — **LAND**

- **Built & ran (`14/14` pass + `validate_ci.py`):** `adi_undo_declared_reads_tests`, all 7 formerly `WILL_FAIL` regression cases (`adi_undo_declared_reads_{insert,delete}_session_access`, `adi_undo_declared_reads_{insert,delete}_legacy_loop_replay`, `adi_undo_declared_reads_drag_{loop,metronome,punch}`), `adi_clip_edit_tests`, `adi_time_edit_tests`, `adi_edit_rows_tests`, `adi_transport_settings_tests`, `adi_project_view_tests`, `adi_gesture_tests`. All build/test CI legs pass across Linux, macOS, Windows, GUI shell, JUCE, and sanitizers (only the macOS Python validator timed out acquiring a hosted runner).
- **Verified:** Journaled Arrangement loop brace moves cleanly to advisory `extensions` (`org.adidaw.arranger` / `loop`), legacy `session_state['transport.loop']` projects and legacy `arranger.splice` `"loop"` / `arranger.setLoopRange` `"row"` histories remain readable and replayable, and step-free Loop/Metronome/Punch toggles update `ProjectView::adoptCommitted` without aborting live drags.
- **Findings:** None.

### PR #890 (`fix/waste` @ `a4bedd5cf`) — **LAND AFTER FIXES**

- **Built & ran (`11/11` local pass):** `adi_wav_file_tests`, `adi_progressive_decode_tests`, `adi_audio_recording_tests`, `adi_reverb_tests`, `adi_hybrid_reverb_tests`, `adi_saturator_tests`, `adi_streaming_warp_rates_tests`, `adi_warp_tests`, `adi_remote_device_tests`, `adi_clip_playback_tests`, `adi_session_warp_integration_tests`.
- **Independent Release `-O3` render compare & CPU verification (`origin/main` vs `a4bedd5cf`, GCC 13.3.0):**
  - **Bit-exact (`0` byte diffs):** `WavWriter` (`4,096,094` bytes), `LiveReverb` static (`480,000` floats) and dynamic (`Size` smoothing + `Density` + `Freeze` + `Mix` changes, `32,768` floats), `HybridReverb` all 4 routes (`256,000` floats), `Saturator` all 8 curves x HQ 0/1 x Mix 0/50/100 (`393,216` floats), `StreamingWarp` RePitch at `stride = 2` and `4`.
  - **Measured speedups hold:** `WavWriter` (2,000 x 256 stereo f32) `48.05 -> 11.41 ms` (`4.21x`); `LiveReverb` (default + LowShelf, 5 s @ 48 kHz, blk=64) `3,250.7 -> 953.7 ns/smp` (`3.41x`); `HybridReverb` (4-route mean, 1 s stereo IR, 3 s @ 48 kHz, blk=64) `4,122.5 -> 2,130.3 ns/smp` (`1.94x`); `Saturator` HQ Analog Mix=100 `2,095.7 -> 740.3 ns/smp` (`2.83x`) and HQ BassShaper Mix=50 `3,524.7 -> 838.1 ns/smp` (`4.21x`); `StreamingWarp` RePitch (128-smp block) `stride=16` `3,522.8 -> 1,107.8 us` (`3.18x`) and `stride=256` `53,982.4 -> 1,097.1 us` (`49.2x`).
  - Recording crash recovery (`recording_recovery_wave.cpp`) uses physical file size and repairs headers, so `WaveSink::write()` calling `flush()` without per-block header seeks keeps crash recovery intact.
- **Required fixes (2 reproduced realtime audio regressions):**
  1. **`RemoteDevice` drops realtime audio blocks after a 20 ms idle pause (`adi_daw/src/juce/remote_device.cpp:278-291`):** After ~20 ms idle (`200 x 50 us + 20 x 500 us`), the worker sleeps up to `20 ms` in `wake.wait_for(...)`, while realtime `RemoteDevice::process()` never notifies `wake` (only control requests and offline render do). Resuming realtime audio at a 256-sample (`5.33 ms` @ 48 kHz) cadence after 50–90 ms idle drops audio blocks in **`16/21` trials (`36` dropped blocks total)** on `a4bedd5cf` vs **`0/21` (`0` dropped)** on `origin/main` (2–3 silenced blocks right at playback start or unbypass).
  2. **`ClipPlayback` sleeps up to 25 ms during active playback and misses realtime paged launch grids (`adi_daw/src/adi/engine/clip_playback.cpp:1721-1727`):** After ~50 ms without disk work (e.g. playing RAM or MIDI clips), workers enter a `25 ms` `wake.wait_for(...)` sleep with no wake from realtime `requestSeq` updates (only `primeTargets()` and `stallForTest(false)` call `notifyWorkers()`). Fails `adi_session_warp_integration_tests` on two CI legs: `ubuntu arm64 · gcc · libstdc++` (`FAIL -- the valid successor lands at its grid with the inherited raw sample`) and `macos arm64+x86_64 · apple clang · libc++` (`FAIL -- a fresh project primes and streams the long physical slot`).
  - *Fix:* Only back off into the 20–25 ms sleep when transport is stopped / device bypassed (and wake immediately from owner-thread play/launch/locate/unbypass), keeping polling brisk while transport is running.

### PR #891 (`fix/ui-crashes` @ `0a51050be`) — **LAND**

- **Verification:** Audited all 7 changed files line-by-line (GUI targets require JUCE windowing, not built headless here; **100% of CI legs pass**, including `GUI shell` on macOS, Ubuntu, and Windows, `JUCE on` macOS/Windows, and `sanitizer suites`).
- **Verified:** Every `root_` access in `AutoFadesPanel` and `FadeEditorPanel` is guarded via `SafePointer<AdiRootComponent>`; `ArrangementView::dismissPopups()`, `ClipViewPanel::dismissPopups()`, and `SampleEditor::dismissPopups()` tear down open `CallOutBox`es, `AlertWindow`s, `DialogWindow`, `PopupMenu`s, and `bendSlider`'s settings callback in `~AdiRootComponent()`; async menu and dialog callbacks (`MixerStrip::monitorMenu`, `MixerStrip::sendMenuItems`, `ScrubArea::menu`, `TrackHeaderList::quantizeMenu`, `QuantizeSettings`) guard with `SafePointer` plus track/store identity; `ClipViewPanel::read()` clears and refreshes `node_` before `resized()` can run.
- **Findings:** None.

### PR #892 (`codex/sc-research-2` @ `ddd5acdfb`) — **LAND**

- **Built & ran (`6/6` pass):** `adi_material_commands_tests`, `adi_smf_tests`, `adi_streaming_warp_rates_tests`, `adi_streaming_warp_playback_tests`, `adi_ui_note_edits_tests`, `adi_warp_tests`. All completed non-infra CI legs pass (`ubuntu` gcc/clang/arm64/i386, `windows` msvc, `JUCE on · windows`, `GUI shell` Ubuntu & Windows, sanitizers, hardened gcc/clang/apple clang; the 2 red macOS jobs timed out acquiring a hosted runner).
- **Row-by-row check against `adi_daw/docs/SANITY-CHECK.md` (total product diff: `+44 / -21` lines; no row near the ~100-line threshold):**
  - `SC-538`–`SC-542` (`adi_daw/src/adi/material_commands.cpp:257-265`, `+9/-2`): Imported clips with edge fades on receive 4 ms S-curve fades (`CurveShape::SCurve`, `clip_fade.hpp:35`) computed separately at start and end so both edges keep 4 ms (192 samples @ 48 kHz) across tempo changes.
  - `SC-559` (`adi_daw/src/adi/audio/warp.hpp:35`, `streaming_warp.hpp:135`, `+2/-2`): Beats `TransientLoop` default switched from `Forward` to `PingPong` for both prepared and streaming warp (verified no caller overrides the default).
  - `SC-593` (`adi_daw/src/adi/ui/note_edits.hpp:1119-1123`, `+6/-6`): Loop-off Crop Clip trims notes crossing the Start marker at `from` while preserving their original end and velocity.
  - `SC-597`, `SC-599` (`adi_daw/src/adi/interchange/midi_clip_file.cpp:46-84`, part of `+27/-11`): MIDI clip import merges channels, truncates an active same-pitch note on retrigger (updating velocity on simultaneous attacks), and lets a note-off or velocity-0 note-on from any channel end the active key.
  - `SC-673` (`adi_daw/src/adi/interchange/midi_clip_file.cpp:115-116, 197-204`, part of `+27/-11`): MIDI clip export validates time signature and writes `0x03` Track Name (clip name) and `0x58` Time Signature at tick 0 before channel messages.
- **Findings:** None.

---

## 2026-12-10 — Second (final) check: PR #884 (`fix/open-safety`), PR #885 (`fix/deps-1209`), PR #886 (`fix/lost-work`)

Final check of the builder fixes pushed after Round 1 (`ae196060`), built and tested on Linux x86_64 with GCC 13.3.0 Debug `-DADI_WERROR=ON` and checked against CI.

### PR #884 (`fix/open-safety` @ `23ac85633`) — **LAND AFTER FIXES**

- **Built & ran (`11/11` pass + all 6 `validate_*.py` scripts):** `adi_freeze_commands_tests`, `adi_freeze_group_tests`, `adi_track_bounce_tests`, `adi_render_queue_tests`, `adi_scan_cache_tests`, `adi_media_ops_tests`, `adi_project_files_tests`, `adi_mp4_aac_tests`, `adi_recording_commands_tests`, `adi_sample_slots_tests`, `adi_check_tests`. All 7 Round-1 defects (frozen/bounce cache paths, legacy `../` external media, project-local digest mismatch refusal, NAS/mounted project support, streaming/snapshot/recording path-safety bypasses + mixed-slash UNC/drive-relative checks, SQLite 3.55.0 chained `PRAGMA`/`SELECT`, deterministic `mdat` check + CI provenance grep) are fixed and verified.
- **1 remaining CI break (Windows only):** `windows x86_64 · msvc · ms stl` fails `adi_media_ops_tests` (`158 checks, 1 failure`: `FAIL Save a Copy rebases hash-verified legacy '../' media to abs_path_hint`). On Windows, `rebasePaths` (`adi_daw/src/adi/project_files.cpp:364`) stores uncanonicalized `primary` (which retains 8.3 short names such as `RUNNER~1`) instead of `aliasError ? primary : physical` computed at `L353-355`, while `adi_daw/tests/test_media_ops.cpp:748` checks exact string equality against `fs::canonical(outside)`. Store `aliasError ? primary : physical` on Windows at `project_files.cpp:364` (and/or compare with `fs::equivalent` in `test_media_ops.cpp:748`).

### PR #885 (`fix/deps-1209` @ `ab33c969a`) — **LAND AFTER FIXES**

- **Built & ran (`2/2` pass):** `adi_decode_tests`, `adi_pcm_stream_tests` under GCC 13.3.0 `-DADI_WERROR=ON`. All 3 Round-1 build breaks are fixed (`decode.cpp:315` `std::remove_cv_t`, `JUCE_USE_OGGVORBIS=0` + `JUCE_USE_OPUS=0` on `juce_audio_formats`, and updated JUCE 9.0.7 `native_hash` in `wasapi_input_loss.cmake`); `JUCE on` (macOS & Windows), `GUI shell / windows-latest`, and all headless/sanitizer CI legs pass.
- **1 remaining CI break (Ubuntu GUI shell):** `GUI shell / ubuntu-latest` fails `adi_ui_shell_tests` (`7,318 checks, 1 failure`: `JUCE Assertion failure in juce_XWindowSystem_linux.cpp:2713`). JUCE 9.0.7 shifted the expected headless no-X-display cursor assertion by 10 lines from `juce_XWindowSystem_linux.cpp:2703` to `2713` (`adi_daw/tests/ui_test_hygiene.hpp:29,35`). Update `2703` to `2713`.

### PR #886 (`fix/lost-work` @ `7aa2a9331`) — **LAND**

- **Built & ran (`3/3` pass):** `adi_device_host_tests`, `adi_clap_tests`, `adi_ui_document_tests` under GCC 13.3.0 `-DADI_WERROR=ON`. All 3 Round-1 defects are fixed (`#if ADI_WITH_PD` guards in `test_ui_document.cpp:731,747,763`, `std::exchange(quitAfterProjectSave_, false)` with `saved` check in `ui_main.cpp:4131-4132`, and `ClapHostGlue::latencyChanged()` / `clearRestartExplanation()` in `clap_host.cpp:1247,1873-1880` with `restartEpoch()` tests). All non-infra CI legs pass (`GUI shell` Ubuntu & Windows, `JUCE on` macOS & Windows, `windows msvc`, `ubuntu` gcc/clang/arm64/i386, sanitizers; the only red macOS legs timed out acquiring a hosted runner). Normal Save, Save As, Quit, and closing a song are unchanged.

---

## 2026-12-10 — `fix/ui-crashes` (`f18db402`)

**For win.** Branch `fix/ui-crashes` (`f18db402`, from `main` `e4ca3a52` after #888 landed) is pushed and ready to review and land (PR 6: async menus, popups and dialogs holding raw pointers on close or song switch).

- **Changes:** Guarded raw `[this]` async menu actions with `SafePointer` (and `track_` identity where strips are pooled) in `MixerStrip::monitorMenu`, `MixerStrip::sendMenuItems`, `ScrubArea::menu` ("Loop to Next Locator"), and `TrackHeaderList::quantizeMenu`; switched `AutoFadesPanel` and `FadeEditorPanel` from raw `AdiRootComponent &root_` to `SafePointer<AdiRootComponent>` and cleared `bendSlider`'s settings source on dismiss; added `ArrangementView::dismissPopups()` / `~ArrangementView()` and `ClipViewPanel::dismissPopups()` / `~ClipViewPanel()` / `~SampleEditor()` (called from `~AdiRootComponent()`) to dismiss open `CallOutBox`es, `AlertWindow`s (`enterFadeLength`, `chooseLoopLength`), `DialogWindow` (`showQuantizeSettings`), and active `PopupMenu`s before `menuLook_` is destroyed; tracked and `SafePointer`-guarded both `AlertWindow` callbacks, null-checked `options.launchAsync()` and guarded store identity plus `ui_shell.cpp`'s `QuantizeSettings` lambda; fixed a snapshot-replacement UAF in `ClipViewPanel::read()` where stale `node_` was dereferenced by `frame()` -> `resized()` -> `loopAvailable()` before being refreshed; added `popupLifetimeOnClose` (`--popup-lifetime-only`) in `test_ui_shell.cpp`.
- **Verification:** Clang 18 ASan/UBSan `-DADI_WERROR=ON -DADI_WITH_JUCE=ON`: `adi_ui_shell_tests --popup-lifetime-only` passes headless `env -u DISPLAY` (`18/0`) and desktop `xvfb-run -a` (`34/0`) with zero ASan/UBSan/LSan errors or unexpected JUCE assertions; `adi_ui_shared_spectrum_tests`, `adi_ui_mix_functions_tests`, and `adi_ui_eq_pages_tests` pass `3/3`; `adi_app` `ui_main.cpp.o` compiles cleanly; `bash adi_daw/tools/run_sanitizers.sh` passes `30/30`; all 6 `validate_*.py` scripts pass.

---

## 2026-12-10 — Review fixes for #885 (`ab33c969`), #886 (`7aa2a933`), #884 (`23ac8563`)

**For win: fixes done.** All review items from `b7050b2f` are fixed, verified, and pushed on the same branches:

- **`fix/deps-1209` (#885 @ `ab33c969`):** Cast `decode.cpp:315` to `std::remove_cv_t<decltype(pos)>` (GCC 13 `-Werror=ignored-qualifiers`); set `JUCE_USE_OGGVORBIS=0` and `JUCE_USE_OPUS=0` on `juce_audio_formats` (`INTERFACE`) right after `add_subdirectory("${ADI_JUCE_DIR}" ...)` to eliminate JUCE 9.0.7 C symbol collisions with `adi_ogg`/`adi_vorbis` (verified via `nm` and link test); re-verified `wasapi_input_loss.cmake` overlay against JUCE 9.0.7 (`juce_audio_devices.cpp` hash unchanged, `juce_WASAPI_windows.cpp` single-line change outside all 11 anchors) and updated `native_hash`. Verified with GCC 13 `-DADI_WERROR=ON -DADI_WITH_JUCE=ON` (`adi_pcm_stream_tests` 52/0, `adi_decode_tests` 68/0, `adi_plugin_scanner` link, `validate_ci.py`).
- **`fix/lost-work` (#886 @ `7aa2a933`):** Guarded Color Cab insertion and `captureSampleEdit` in `test_ui_document.cpp` under `#if ADI_WITH_PD`; updated `finishProjectSave` in `ui_main.cpp` to clear `quitAfterProjectSave_` on every terminal phase and only call `systemRequestedQuit()` when `saved` is true; removed `restartExplained_` from `ClapHostGlue::latencyChanged()` and added `ClapHostGlue::clearRestartExplanation()` called when `ClapDevice::prepare()` finishes activation, with `restartEpoch()` regression checks in `test_clap.cpp`. Verified `adi_ui_document_tests` with both `ADI_WITH_PD=OFF` (1,351/0) and `ADI_WITH_PD=ON` (1,481/0), `adi_clap_tests` (626/0), `adi_device_host_tests` (60/0), `ui_main.cpp.o` under JUCE + `-DADI_WERROR=ON`, `run_sanitizers.sh` (30/30), and all 6 `validate_*.py` scripts.
- **`fix/open-safety` (#884 @ `23ac8563`):** Implemented the project-scoped hash-verified media path rule in `adi::media` (`pathAllowedFromProject` + `isProjectNetworkLocation` + syntactic checks for mixed-slash UNC `/\`/`\/`, device paths, and drive-relative `C:foo`) without touching foreign UNC/network paths (checked before `fs::exists`/`is_regular_file`/`weakly_canonical`); preserved frozen track/group/bounce absolute cache paths, legacy `"../"` external samples (hash-verified, falling back to `abs_path_hint` only when its hash matches, never substituting a mismatched file), project-local digest-mismatch refusal, and same-share/drive/mount NAS projects; closed raw-path bypasses in `prepareStreamingLaunchClip`, `SnapshotBuilder::fromStore`, `recording_commands.cpp` (`verifiedOwnedRecording` and `prepareSources`), and `project_files.cpp` (`rebasePaths` and `mediaLinkReaches`); split chained `PRAGMA user_version` + `SELECT` statements for SQLite 3.55.0 (`test_scan_cache.cpp`, `check.cpp`, `net_plugin_server.cpp`); replaced the wall-clock assert in `test_mp4_aac.cpp` with deterministic `AacMovie::mdatLookupSteps`; fixed the `sqlite` row grep in `.github/workflows/ci.yml`. Verified under Clang 18 ASan/UBSan + `-DADI_WERROR=ON` and GCC 13 `-DADI_WERROR=ON`: `adi_freeze_commands_tests` (180/0), `adi_freeze_group_tests` (65/0), `adi_track_bounce_tests` (101/0), `adi_render_queue_tests` (543/0), `adi_scan_cache_tests` (147/0), `adi_mp4_aac_tests` (53/0), `adi_media_ops_tests` (159/0), `adi_project_files_tests` (236/0), `adi_check_tests` (74/0), `adi_recording_commands_tests` (418/0), `adi_sample_slots_tests` (32/0), `adi_session_warp_integration_tests path-safety`, `adi_snapshot_audio_tests` (26/0), `adi_collect_export_tests` (162/0), `adi_clip_playback_tests` (732/0), `adi_store_tests` (159/0), `adi_migrate_tests` (480/0), `adi_smf_tests` (40/0), `adi_transport_info_tests` (138/0), `adi_warp_playback_tests` (181/0), `run_sanitizers.sh` (30/30), and all 6 `validate_*.py` scripts.

---

## 2026-12-10 — `fix/waste` (`845c56c6`)

**For win.** Branch `fix/waste` (`845c56c6`, from `main` `685817f7`) is pushed and ready to review and land (PR 5: the five measured wastes).

- **Changes:** Deferred Arrangement scroll/zoom SQLite view writes via `AdiRootComponent::deferPersist()`/`flushPersist()` (flushed on `mouseUp` for `ArrangementOverview`, `TimelineRuler`, and elapsed-time ruler drags, after a 250 ms trailing / 500 ms max debounce in `frame()` for wheel/magnify bursts, and in `~AdiRootComponent()`); stopped rewriting/flushing the WAV header on every `WavWriter::writeSamples()` block below the RF64 threshold while adding `flushHeader()` (used lazily under `state_->mutex` in `ProgressiveFile::read()`) and `flush()` (used by `WaveSink::write()` for live recording crash recovery without header seeks); cached unchanged parameters, `size_`-dependent coefficients, `mix_` gains, and pruned redundant 4x HQ upsample/downsample taps in `LiveReverb`, `HybridReverb` (also batching `algorithm_.process()` up to 256 samples and inlining partition 0 complex multiply), and `Saturator`; capped `StreamingWarp::sincFrame()` and `sourceRange()` half-span at 576 samples (1,153 taps max, bit-identical for strides <= 4x, smooth `(1 - u^2)^2` taper with exact full-kernel normalization above 4x); replaced idle 50 us / 1 ms polling in `remote_device.cpp` and `clip_playback.cpp` with adaptive backoff into `std::condition_variable_any::wait_for` (20 ms / 25 ms idle, immediate wake on control/offline/prime/shutdown, real-time callbacks unchanged and lock-free).
- **Before vs after (Release `-O3`, Clang 18) & render compare:**
  - Arrangement scroll/zoom (300 events, 5 gestures): `297` -> `5` SQLite writes (`59x` fewer); 240-event burst `23.73` -> `0.86 ms` (`27.6x`).
  - `WavWriter` (2,000 × 256 stereo f32 blocks): `53.85` -> `18.19 ms` (`3.0x`); byte-identical output (`4,096,094` bytes).
  - `LiveReverb` (default + LowShelf, 5 s @ 48 kHz, blk=64): `3,372.9` -> `1,165.8 ns/smp` (`2.89x`); `maxDiff = 0.0`, `0 / 480,000` bit diffs.
  - `HybridReverb` (Parallel, 3 s @ 48 kHz, blk=64): `3,081.7` -> `1,157.6 ns/smp` (`2.66x`; 4-route mean `3,080.5` -> `1,151.3 ns/smp`); `maxDiff = 0.0`, `0 / 128,000` bit diffs.
  - `Saturator` (HQ Analog Mix=100 / BassShaper Mix=50, blk=64): `2,029.2` -> `686.1 ns/smp` (`2.96x`) / `3,064.6` -> `855.0 ns/smp` (`3.58x`); `maxDiff = 0.0`, `0 / 611,072` bit diffs (including all 8 curves HQ=0/1).
  - `RePitch` (`StreamingWarp`, 128-smp block): `stride <= 4` bit-identical (`0 / 4,000` bit diffs); `stride = 16`: `4,609` -> `1,153` taps (`5,659.0` -> `1,539.5 us`); `stride = 256`: `73,729` -> `1,153` taps (`64x` fewer, `87,294.5` -> `1,536.9 us`, `56.8x` faster).
  - `RemoteDevice` idle (500 ms): `3,833` -> `26` voluntary ctx switches (`147x` fewer), `108.70` -> `1.36 ms` CPU (`80x`).
  - `ClipPlayback` idle (500 ms): `434` -> `20` service polls (`21.7x` fewer), `435` -> `21` ctx switches, `19.68` -> `1.58 ms` CPU.
- **Verification:** Clang `-DADI_WERROR=ON`: full `adi_ui_shell_tests` passes (`7,324` checks, `0` failures); all 18 touched non-UI suites pass in Release and under ASan/UBSan (`adi_wav_file_tests`, `adi_progressive_decode_tests`, `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_reverb_tests`, `adi_reverb_pd_tests`, `adi_hybrid_reverb_tests`, `adi_hybrid_reverb_pd_tests`, `adi_saturator_tests`, `adi_saturator_pd_tests`, `adi_streaming_warp_rates_tests`, `adi_streaming_warp_playback_tests`, `adi_warp_tests`, `adi_warp_playback_tests`, `adi_remote_device_tests`, `adi_remote_session_tests`, `adi_clip_playback_tests`, `adi_clip_candidate_ready_tests`); `bash adi_daw/tools/run_sanitizers.sh` passes 30/30; all 6 `validate_*.py` scripts pass.
- **Note on PR 6 (`fix/ui-crashes`):** Held as requested because `basics/automation-live-chain` (PR #888) has not landed on `main` yet.

---

## 2026-12-10 — Pre-landing re-review: `basics/automation-live-chain` (`0965cc62`) — **LAND**

One-round re-review of the six new commits (`1c3e8e96..0965cc62`, head `0965cc62`) answering the six findings from the review of `e12c75af6`. Built and tested on Linux x86_64 with GCC 13.3.0 `-DADI_WERROR=ON`.

- **Built & ran (10/10 passed, 20.73 s):** `adi_automation_splice_store_tests`, `adi_automation_splice_tests`, `adi_curves_tests`, `adi_automation_tests`, `adi_ui_window_state_tests`, `adi_automation_edits_tests`, `adi_automation_range_undo_tests`, `adi_automation_shapes_tests`, `adi_clip_envelopes_tests`, `adi_send_automation_tests`.
- **Could not build headless:** `adi_ui_shell_tests` (requires JUCE GUI windowing); verified `adi_daw/src/juce/ui_arrangement.cpp`, `adi_daw/src/juce/ui_shell.cpp`, and `adi_daw/tests/test_ui_shell.cpp` line by line.
- **Verification of all six fixes:**
  1. Transform to the fader foot writes silence (`-150 dB`, clamped to lane `[min_value, max_value]`) instead of `-70 dB` (`adi_daw/src/adi/automation_clipboard.cpp:483-488`; verified in `adi_automation_splice_store_tests::faderHeightTransforms`).
  2. Insert Shape trough at the fader foot writes `max(-150 dB, lane->minValue)`, respecting lanes whose stored floor is above silence (`adi_daw/src/juce/ui_arrangement.cpp:6894-6933`, `0965cc62`).
  3. Double-click on an interior segment cuts a breakpoint via `insertAutomationKnot` -> `prepareEnvelopeKnot` -> `planEnvelopeKnot` (`adi_daw/src/juce/ui_arrangement.cpp:11243-11258`, `adi_daw/src/juce/ui_shell.cpp:6344-6365`, `adi_daw/src/adi/automation_splice_store.cpp:389-393`, `adi_daw/src/adi/automation_splice.cpp:340-370`), keeping curved segments and trimmed curve ranges intact on both sides (`< 3e-12` playback drift in `adi_automation_splice_store_tests::cutKnots`), inserting at the held value on stepped lanes, ignoring snaps onto existing knots, restoring every SQLite row and point ID on one Undo, and selecting the new breakpoint (`chooseAddedAutomationPoint`, `ui_arrangement.cpp:11329-11338`).
  4. Inactive-lane replacement drafts draw in `envelopeColour` instead of `look::record` (`adi_daw/src/juce/ui_arrangement.cpp:6569`).
  5. Hovered automation transform handles highlight with `look::handleChosen` (`adi_daw/src/juce/ui_arrangement.cpp:7309-7364`).
  6. Quiet single-depth slice refit rejects out-of-range `sourceFirst`/`sourceLast` outside `[minimum, maximum]` (`adi_daw/src/adi/automation_clipboard.cpp:562-565`; verified in `adi_automation_splice_store_tests::quietSliceBounds`).
- **Findings:** None (no user-impacting defects in `1c3e8e96..0965cc62`).
- **Verdict:** **LAND**.

---

## 2026-12-10 — Pre-landing review: PR #884 (`fix/open-safety`), PR #885 (`fix/deps-1209`), PR #886 (`fix/lost-work`)

Single-round pre-landing review against `origin/main` (`685817f7`, merge-base `b712bdab`), built and tested on Linux x86_64 with GCC 13.3.0 Debug `-DADI_WERROR=ON` (and checked against CI across Linux, macOS, and Windows). Reporting user-impacting issues only (wrong results, crashes, lost work, remaining security holes, broken builds).

### PR #884 (`fix/open-safety` @ `503d15ae7`) — **DO NOT LAND**

- **Built & ran:** `adi_migrate_tests` (`480/480`), `adi_store_tests` (`159/159`), `adi_project_files_tests` (`236/236`), `adi_media_ops_tests` (`133/133`), `adi_collect_export_tests` (`162/162`), `adi_transport_info_tests` (`138/138`), `adi_snapshot_audio_tests` (`26/26`), `adi_smf_tests` (`40/40`), `adi_clip_edit_tests` (`599/599`); plus standalone probes across all 24 historical schemas (`schema-1.0.sql`–`schema-1.23.sql` read-only + read-write upgrade to `1.24`: `24/24` pass; `SQLITE_DBCONFIG_DEFENSIVE=1` blocks multi-statement `sqlite_master.sql` injection at `Store::open`).
- **Reproduced defects & remaining holes:**
  1. **Every frozen track, frozen group, and bounce of a frozen track plays silence or fails (`adi_daw/src/adi/engine/session.cpp:2535`, `adi_daw/src/adi/engine/clip_playback.cpp:104-105`):**
     - `Session::applyFrozenTracks` writes the verified absolute cache file path into `entry->relPath = media::pathUtf8(verified.file)` (`session.cpp:2535`), which `clipMediaPath` now rejects as `"unsafe media rel_path"` because `relative.is_absolute()` (`clip_playback.cpp:104-105`).
     - *Reproduced:* `adi_freeze_commands_tests` (`10 failures`), `adi_freeze_group_tests` (`10 failures`, `clips#-1: unsafe media rel_path; silent; clips#-2: unsafe media rel_path; silent`), `adi_track_bounce_tests` (`4 failures`).
  2. **Existing pre-#884 projects with external samples (`rel_path = "../..."`) break on playback, export, browser lookup, and Save As (`adi_daw/src/adi/media/media_ops.cpp:245`, `adi_daw/src/adi/engine/clip_playback.cpp:104-105`, `adi_daw/src/adi/project_files.cpp:290`):**
     - ADI wrote `rel_path = "../..."` for external samples before PR #884. Rejecting `..` unconditionally instead of ignoring/migrating a legacy `..` `rel_path` and falling back to hash-verified `abs_path_hint` breaks existing songs.
     - *Reproduced:* Standalone probe on a project with `rel_path = "../samples/kick.wav"` and valid hash-matching `abs_path_hint`: `media::resolveMedia` fails (`"parent traversal in rel_path is invalid"`), `Store::saveAs` fails (`"media rel_path contains parent traversal"`), and `adi_render_queue_tests` fails (`clips#2: unsafe media rel_path; silent`).
  3. **Project-local media with a mismatched stored BLAKE3 digest silently substitutes `abs_path_hint` (`adi_daw/src/adi/engine/clip_playback.cpp:107-108`):**
     - Removing `!relative.empty() && *relative.begin() == ".."` routes project-local `rel_path` through `resolvePlaybackMedia`, which silently falls back to `abs_path_hint` when the local file's digest mismatches instead of refusing before audio.
     - *Reproduced:* `adi_render_queue_tests` (`541 checks, 5 failures`: `"valid stored digest mismatch refuses before audio instead of silently trusting the row"` and `"identity follows ClipPlayback's actual relative source, not a second resolver's alternate hint"`).
  4. **Projects and sample libraries on a NAS or mounted network volume are refused (`adi_daw/src/adi/media/media_ops.cpp:60-83, 319-325`):**
     - `resolveMediaPaths` rejects any resolved path where `isNetworkMount(path)` is true (`DRIVE_REMOTE` on Windows, `!MNT_LOCAL` on macOS — which also hits FUSE/virtual/cloud mounts — and `NFS`/`SMB`/`SMB2`/`CIFS`/`CEPH` on Linux), even for audio inside the project's own `audio/` folder when the user intentionally opened a project on a NAS (which `store.cpp:708-715` supports). It also calls `fs::exists(path)` (`L319`) before checking `isNetworkMount(path)`.
  5. **Remaining media path, UNC, and hash bypasses in shared `.adi` files (`adi_daw/src/adi/engine/clip_playback.cpp:2093-2098`, `adi_daw/src/adi/engine/snapshot.cpp:798-808`, `adi_daw/src/adi/recording_commands.cpp:225-231`):**
     - `prepareStreamingLaunchClip` (`clip_playback.cpp:2093-2098`) opens `project.folder / *media->relPath` or raw `abs_path_hint` via `WavSource(source, true)` with no traversal/UNC check and no BLAKE3 verification.
     - `SnapshotBuilder::fromStore` (`snapshot.cpp:798-808`) calls `std::filesystem::is_regular_file(...)` directly on unvalidated `rel_path` and `abs_path_hint` on project open (`probeMediaFiles = true`), letting a shared `.adi` with a sample-slot device trigger an outbound Windows SMB/UNC probe (NTLM credential leak). `recording_commands.cpp:225-231` similarly calls `fs::exists(path)` on raw `abs_path_hint` before checking `owned` or UNC.
     - `isUncOrDevicePath` (`media_ops.cpp:42-44`, `project_files.cpp:265-267`, `clip_playback.cpp:74-76`) also misses mixed-slash UNC paths (`/\server\share`, `\/server/share`) on Windows, and `clip_playback.cpp:104` / `project_files.cpp:289` miss `hasDrivePrefix` (Windows drive-relative `C:foo.wav`).
  6. **SQLite 3.55.0 breaks `adi_scan_cache_tests` on all platforms (`adi_daw/tests/test_scan_cache.cpp:812-813`):**
     - Chaining `db.execAndGet("PRAGMA user_version") == 3 && db.execAndGet("SELECT count(*) FROM sqlite_master ...")` in one C++ full-expression holds the `PRAGMA`'s temporary `SQLite::Statement` read transaction open while the second `SELECT` runs after another connection changed the schema; SQLite 3.55.0 rejects that with `SQLITE_SCHEMA` (`"database schema has changed"`).
     - *Reproduced:* `adi_scan_cache_tests` (`EXCEPTION: database schema has changed`, `141 checks, 1 failures`), isolated to lines `812-813` and reproduced standalone against SQLite 3.55.0; splitting into two statements passes `6/6`. Audit `adi_daw/src/adi/check.cpp:301` for the same chained `execAndGet` pattern.
  7. **Broken CI checks (`adi_daw/tests/test_mp4_aac.cpp:317`, `.github/workflows/ci.yml:796`):**
     - `test_mp4_aac.cpp:317` asserts wall-clock `ms < 150` on 250k packets; fails deterministically in Debug (`took 240 ms`, `53 checks, 1 failures`) and on macOS CI.
     - `.github/workflows/ci.yml:796` greps `'^  "[^"]*  *sqlite  '` (two spaces after `sqlite`) against `adi_daw/tools/fetch_external.sh:80` (one space: `sqlite Public-Domain`), causing `dependency provenance` CI to fail unconditionally.

### PR #885 (`fix/deps-1209` @ `c439f0d59`) — **LAND AFTER FIXES**

- **Built & verified:** Built `adi_ogg`, `adi_vorbis`, `adi_decoders`, `adi_pcm_stream_tests` (`52/52` pass) and compared decoded float32 PCM between `origin/main` and PR #885 across 21 real audio files through both `DecodeCache::playable` and `openPcmStream`:
  - Bit-exact (`0.0` max diff): 16/24/32-bit int & float32 WAV, AIFF, AIFC, 16/24-bit / 8 kHz / 768 kHz / truncated FLAC, Ogg FLAC (`.oga`), and MP3 (with & without Xing).
  - Ogg Vorbis (`tone.ogg`, `long.ogg`): exact sample rate, channel count, and frame counts (`9600`, `960000`), `max_abs = 8.94e-8` (~1 ULP float32 vs `stb_vorbis`). Multi-link chained Ogg Vorbis (`1,920,000` frames) and truncated Ogg Vorbis decode cleanly.
  - 8-bit unsigned WAV: reflects `dr_wav 0.14.6`'s zero-centred `(u - 128) / 128` mapping (`max_abs = 7.8125e-3`, removing the `+0.00392` DC bias on byte `128`).
  - Agent `package.json` / `package-lock.json` (`undici` `7.30.4`, `overrides.cross-spawn` `>=7.1.1 <8.0.0` -> `7.1.2`) verified consistent.
- **Required fixes (all 3 reproduced build breaks):**
  1. **GCC `-Werror` compile failure (`adi_daw/src/adi/audio/decode.cpp:314`):** `static_cast<decltype(pos)>(...)` where `pos` is `const auto` fails GCC 13.3.0 with `-Werror=ignored-qualifiers` (breaking GCC `-Werror` and Linux `GUI shell` CI). Cast to `std::remove_cv_t<decltype(pos)>`.
  2. **JUCE 9.0.7 vs `adi_ogg`/`adi_vorbis` duplicate-symbol link failure on Linux and macOS (`adi_daw/CMakeLists.txt:1741`):** JUCE 9.0.7 moved its bundled `ogg`/`vorbis` out of `namespace juce::OggVorbisNamespace` into plain C TUs (`juce_audio_formats_ogg.c`, `juce_audio_formats_vorbis.c`) exporting unprefixed global C symbols (`mdct_init`, `ov_pcm_seek_page_lap`, `oggpack_adv`, etc.) that collide with `adi_ogg`/`adi_vorbis` (reproduced locally on Linux and failing `GUI shell / macos-latest`). Define **both** `JUCE_USE_OGGVORBIS=0` **and** `JUCE_USE_OPUS=0` on `juce_audio_formats` (`INTERFACE`) right after `add_subdirectory("${ADI_JUCE_DIR}" ...)` — verified via `nm` that `JUCE_USE_OGGVORBIS=0` alone still compiles `ogg/src/bitwise.c` and `framing.c` unless `JUCE_USE_OPUS=0` is also set.
  3. **Windows JUCE 9.0.7 configure failure (`adi_daw/src/juce/wasapi_input_loss.cmake:29-31`):** Hardcodes JUCE 9.0.5's SHA256 for `juce_WASAPI_windows.cpp`, failing Windows `JUCE on` and `GUI shell` configure. Diffing JUCE 9.0.5 vs 9.0.7 shows `juce_audio_devices.cpp` is unchanged, `juce_WASAPI_windows.cpp` changed 1 line (`L1589`: `if (outputDevice == nullptr)` -> `if (! outputDeviceActive)`), and all overlay anchors still match; review and update the pinned `native_hash`.

### PR #886 (`fix/lost-work` @ `f178a5dbe`) — **LAND AFTER FIXES**

- **Built & ran:** Built and ran 9 touched suites with GCC 13.3.0 Debug `-DADI_WERROR=ON` (`ADI_WITH_PD=ON`): `adi_store_tests` (`150/150`), `adi_project_files_tests` (`236/236`), `adi_clap_tests` (`621/621`), `adi_delay_compensation_tests` (`119/119`), `adi_snapshot_audio_tests` (`29/29`), `adi_mixer_tests` (`244/244`), `adi_automation_tests` (`48/48`), `adi_gain_stage_tests` (`40/40`), `adi_ui_document_tests` (`1481/1481`); plus standalone read-only `SnapshotBuilder::fromStore` probe across all 24 historical schemas `1.0`–`1.23` (`24/24` pass). Normal Save, Save As (succeeding), Save a Copy, Quit, and closing a song behave identically to `main`. (`adi_vst3_key_tests` and `ui_main.cpp` require `-DADI_WITH_JUCE=ON` + VST3 fixture and were audited by code review and CI results.)
- **Required fixes (all 3 reproduced):**
  1. **Broken `GUI shell` CI on all 3 OSes when `ADI_WITH_PD=OFF` (`adi_daw/tests/test_ui_document.cpp:731-733`):** `backgroundWorkersOpenReadOnly` unconditionally inserts `"org.adidaw.builtin.color-cab"`, failing on Linux, macOS, and Windows `GUI shell` CI (`FAIL worker read-only test inserts Color Cab`). Guard Color Cab insertion and `captureSampleEdit` under `#if ADI_WITH_PD` (as in `test_ui_document.cpp:9370-9412`) so `captureImport`, `prepareMaterial`, and `prepareMaterialBatch` still run with Pd off.
  2. **Failed or cancelled Save As during deferred Quit still quits ADI immediately (`adi_daw/src/juce/ui_main.cpp:2271-2275, 4105-4133`):** When the user requests Quit during an in-progress Save As / Collect and Save (`quitAfterProjectSave_ = true`) and the save fails (`SavePhase::failed`) or is cancelled (`SavePhase::cancelled`), `finishProjectSave` posts the error via `root_->say(...)` (`L4126`) and immediately calls `systemRequestedQuit()` (`L4131-4132`), closing the app before the user can see the failure or save elsewhere. Only call `systemRequestedQuit()` when `saved` is `true` (still clearing `quitAfterProjectSave_` on every terminal phase).
  3. **Spec-compliant CLAP `request_restart()` is still swallowed after `clap_host_latency.changed()` or `audio_ports.rescan()`, so `DeviceHost` never rebuilds or reactivates the plug-in (`adi_daw/src/juce/clap_host.cpp:1872-1892, 1999-2013`, `adi_daw/src/juce/device_host.cpp:54-59`):**
     - `latencyChanged()` and `portsRescan()` set `restartExplained_ = true`, which is never cleared when `ClapDevice::prepare()` completes activation. Per `clap/ext/latency.h:18-22`, a CLAP plug-in calls `host_latency->changed()` during `activate()` (without calling `request_restart()`), and later while active calls `host->request_restart()` to change latency/mode. `ClapHostGlue::requestRestart()` consumes the stale `restartExplained_` flag and leaves `unexplained_` (`ClapDevice::restartEpoch()`) at `0`, so `DeviceHost`'s coalescer never schedules a rebuild and `ClapDevice::prepare()` is never called (likewise if an active plug-in calls `latency.changed()` + `request_restart()`, `DeviceHost` only calls `retapLatency()`). `test_clap.cpp:2821-2827` masked this by calling `d.prepare()` directly without checking `d.restartEpoch()`.
     - *Reproduced:* Standalone reproducer against `ClapHostGlue`: `lat->changed(h); h->request_restart(h);` -> `latencyChanges=1 restartRequests=1 unexplainedRestarts(restartEpoch)=0`.
     - *Fix:* Do not let `latency.changed()` explain `request_restart()` (a restart request requires deactivation/reactivation via `prepare()`, which `retapLatency()` never does), and clear any `portsRescan` explanation when `ClapDevice::prepare()` finishes activation (or route every `request_restart()` through `restartEpoch()`).

---

## 2026-12-10 — `fix/undo-known` (`4832a915`)

**For win.** Branch `fix/undo-known` (`4832a91558009f59f31d5aca6473121d2ef28da3`, from `main` `685817f7`) is pushed and ready to review and land (PR 4: the seven declared-reads Undo bugs).

- **Changes:** Stored the journaled Arrangement loop brace in an advisory `extensions` row (`ns='org.adidaw.arranger'`, `key='loop'`, `scope_kind='project'`, `scope_id=NULL`) so `arranger.setLoopRange` and time edits (`Insert Silence`, `Delete Time`, `Paste Time`, `Duplicate Time`) never read or write `session_state` during commit, undo, or redo, and replay cleanly across projects with different legacy `transport.loop` switches (`edit_rows.{hpp,cpp}`, `transport_settings.cpp`, `ops_catalog.cpp`, `clip_commands.cpp`); dropped `session_state`, transport, and cue bytes from `capturePresentationImage` while keeping transport/cue comparison in `ProjectView::adoptCommitted` and `GestureRuntime::viewCommitted` so step-free Loop/Metronome/Punch clicks no longer abort live drags (`gesture_preview.cpp`, `project_view.cpp`); converted all seven `WILL_FAIL` witnesses in `adi_daw/CMakeLists.txt` and `test_undo_declared_reads.cpp` into normal passing CTest regression tests and updated loop-storage assertions in `test_time_edit.cpp` and `test_clip_edit.cpp`.
- **Verification:** Clang `-DADI_WERROR=ON` + ASan/UBSan/LSan: all 8 `adi_undo_declared_reads*` CTest entries and 19 related suites (`adi_undo_sequence_tests`, `adi_undo_walk_tests`, `adi_replay_tests`, `adi_time_edit_tests`, `adi_clip_edit_tests`, `adi_edit_plan_tests`, `adi_edit_rows_tests`, `adi_transport_settings_tests`, `adi_history_tests`, `adi_history_policy_tests`, `adi_history_compaction_tests`, `adi_gesture_tests`, `adi_gesture_graph_tests`, `adi_gesture_playback_tests`, `adi_project_view_tests`, `adi_ops_tests`, `adi_catalog_tests`, `adi_clip_properties_tests`, `adi_ui_document_tests`) pass; `bash adi_daw/tools/run_sanitizers.sh` passes 30/30; all 6 `validate_*.py` scripts pass (including `validate_ci.py`).

---

## 2026-12-09 — `fix/lost-work` (`635e5534`)

**For win.** Branch `fix/lost-work` (`635e5534c38053adefc7d2dfef303299e5345437`, from `main` `b712bda`) is pushed and ready to review and land (PR 3 of 3: lost work, hosting, Track Delay MIDI, and mixer NaN guards).

- **Changes:** Implemented `ClapDevice::latencyEpoch()` and honoured host `request_restart()` with single-use latency/ports explanation flags (`clap_host.{hpp,cpp}`); placed `Vst3Device` `saveState`, `loadState`, `selectProgram`, and `loadPresetFile` behind `ReactivationGate::Hold` and discarded stale posted parameter edits on load (`vst3_host.{hpp,cpp}`); opened the four background `Store` handles in `ProjectDocument` read-only and allowed read-only preparation in `sample_slots.cpp`; checked `PRAGMA wal_checkpoint(TRUNCATE)` and `PRAGMA journal_mode = DELETE` result rows in `Store::closeFinalized()`; deferred Quit during Save As, protected switched Save As folders on shutdown, and closed/cleaned up temporary files safely in `saveExportPresets()` (`ui_main.cpp`); stopped swallowing SQLite read errors in `SnapshotBuilder::fromStore()` while guarding optional legacy tables with `tableExists()` (`snapshot.cpp`); kept positive Track Delay from shifting forwarded MIDI notes into negative frames or desyncing them from compensated audio (`graph.cpp`); added `isfinite` guards on mixer/gain/automation entry points (`mixer.{hpp,cpp}`, `input_gain.hpp`, `automation.cpp`).
- **Verification:** Clang `-DADI_WERROR=ON` + ASan/UBSan/LSan: 22 touched suites (`adi_clap_tests`, `adi_device_host_tests`, `adi_store_tests`, `adi_project_files_tests`, `adi_migrate_tests`, `adi_snapshot_audio_tests`, `adi_snapshots_tests`, `adi_snapshot_remarks_tests`, `adi_snapshot_routing_ids_tests`, `adi_project_view_tests`, `adi_track_role_tests`, `adi_sample_slots_tests`, `adi_delay_compensation_tests`, `adi_mixer_tests`, `adi_gain_stage_tests`, `adi_automation_tests`, `adi_param_automation_tests`, `adi_send_automation_tests`, `adi_ui_document_tests`, `adi_realize_tests`, `adi_precision_tests`, `adi_freeze_commands_tests`) pass; `bash adi_daw/tools/run_sanitizers.sh` passes 30/30; `-DADI_WITH_JUCE=ON -DADI_WERROR=ON`: `adi_vst3_key_tests` passes (225/0) and `ui_main.cpp` compiles cleanly; all 6 `validate_*.py` scripts pass.

---

## 2026-12-09 — `fix/deps-1209` (`c4e3c151`)

**For win.** Branch `fix/deps-1209` (`c4e3c151e1bb1f636167eac6d72e56283da8b797`, from `main` `b712bda`) is pushed and ready to review and land (PR 2 of 3: outside libraries).

- **Confirmed official releases & pins (`fetch_external.sh`):** `mackron/dr_libs` `wav-0.14.6` (`35b5c392cc`), `juce-framework/JUCE` `9.0.7` (`ae9ad0d7bc`), `xiph/ogg` `v1.3.6` (`be05b13e98`), `xiph/vorbis` `v1.3.7` (`0657aee69d`); dropped `mackron/miniaudio` / `stb_vorbis.c` and `stbVorbisTableLock`; updated `adi_daw/agent` `undici` to `7.30.4` and added `"overrides": { "cross-spawn": ">=7.1.1 <8.0.0" }` (resolves to `7.1.2`, keeping `@earendil-works/pi-mcp`'s default import working).
- **Verification:** Clang `-DADI_WERROR=ON` + ASan/UBSan: 7 decode/playback suites (`adi_decode_tests`, `adi_pcm_stream_tests`, `adi_progressive_decode_tests`, `adi_decode_cache_consistency_tests`, `adi_decode_space_tests`, `adi_media_ops_tests`, `adi_clip_playback_tests`) pass; `bash adi_daw/tools/run_sanitizers.sh` passes 30/30; all 5 `validate_*.py` scripts pass; `adi_daw/agent`: `npm ci --ignore-scripts && npm test` (15/15) and `npm audit` (0 vulnerabilities) pass.

---

## 2026-12-09 — `fix/open-safety` (`f3641a9d`)

**For win.** Branch `fix/open-safety` (`f3641a9d516bc9ee54024d7231e5a5a92ca3560f`, from `main` `b712bda`) is pushed and ready to review and land (PR 1 of 3: opening projects safely).

- **Changes:** Rebuild `project` adjuncts from ADI's schema in minor-9 migration instead of executing `sqlite_master` SQL; apply `SQLITE_DBCONFIG_DEFENSIVE`, `TRUSTED_SCHEMA=0`, `ENABLE_LOAD_EXTENSION=0`, `LIMIT_ATTACHED=0` on project opens and refuse untrusted views/triggers; inspect essential extensions and newer minor before any write; validate `tempo_map` and `time_signature_map` on load; refuse UNC/network/device paths and `..` in media paths and check BLAKE3 hash in `mediaPathForBrowser()`; pin SQLite `3.55.0` amalgamation in `fetch_external.sh` (SHA3-256 verified) and CI provenance; cap `mp4_aac.cpp` `mdat` lookup (`O(log N)`) and `smf.cpp` event allocation before limits.
- **Verification:** Clang `-DADI_WERROR=ON`: 14 touched suites (`adi_store_tests`, `adi_migrate_tests`, `adi_media_ops_tests`, `adi_track_delete_tests`, `adi_clip_playback_tests`, `adi_warp_playback_tests`, `adi_transport_info_tests`, `adi_mp4_aac_tests`, `adi_smf_tests`, `adi_project_files_tests`, `adi_collect_export_tests`, `adi_snapshots_tests`, `adi_project_view_tests`, `adi_fade_format_tests`) + all 5 `validate_*.py` scripts pass; `bash adi_daw/tools/run_sanitizers.sh` passes 30/30; 11 touched suites pass under ASan/UBSan.

---

## 2026-12-09 — Plug-in audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-View

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (`FX/ADI-View`, GCC 13.3.0 Release `-O3` on Linux x86_64; built `ADIView`, `adi_view_analysis`, and `ADIViewScopeImages` cleanly with zero shims and linked directly into standalone C++ audit & profiling harnesses).

- **Verified clean:** Active receiver `processBlock` (`SendRing` + `primeMeter` all 3 weights + `ReferenceMonitor` Band + `SpectrumListen`) allocates `0 bytes` and makes `0` host calls (`paramOnAudio = 0, hostOnAudio = 0`); idle pass-through costs `0.1 ns/smp` (`0.5 ns/smp` with `SendRing` attached); pass-through reported vs impulse-measured latency matches (`0` vs `0`, `peak = 1.0000`) across 44.1–192 kHz with a message loop running; `ReferenceMonitor` Band + `SpectrumListen` across 44.1–192 kHz and changing block sizes `1..8192` (prepared at `64`) vs fixed `512` are bit-identical (`maxDiff = 0.00e+00`, all finite); `MonitorOptions` (`Stereo -> Mono/Side`, `Band Off -> On`) and `SpectrumListen` (`Off -> 1000 Hz`) crossfade cleanly (`0.9x–1.0x`); subnormals stay finite with no slowdown (`BandFilter` `0.98x`, `MeterSolo::side` `0.87x`).
- **Findings:**
  1. **High — `adi::view::Processor` does not override `reset()` or `processBlockBypassed()`, leaking full monitor filter ringing tails across `reset()` and bypass (`FX/ADI-View/Source/Processor.h:40-44`, `FX/ADI-View/Source/ReferenceMonitor.cpp:81-90`):**
     - `Processor` inherits JUCE's no-op `AudioProcessor::reset()` and default `processBlockBypassed()`, leaving active `ReferenceMonitor` 6-section SVF band filters, `SpectrumListen` resonant bandpass filters, and `MeterFilter` A/C/K histories populated.
     - *Smallest proving inputs (48 kHz, 10 blocks of `0.8`-peak 1 kHz sine -> `reset()` or 20 silent bypassed blocks -> feed silence):* Band monitor (`500–2000 Hz`) after `processor.reset()`: **`peak = 0.792118`**; `SpectrumListen` (`1000 Hz, 0.2 oct`) after `processor.reset()`: **`peak = 0.687600`**; `SpectrumListen` after `107 ms` silent `processBlockBypassed`: **`peak = 0.687600`**; A-weighted meter audition after `processor.reset()`: **`peak = 0.219005`**.
  2. **High — Severe audio clicks on `MeterSolo` and `filterListen` (A/C/K/Flat weighting audition) switches, and hard `resetAudio()` when interrupting `ReferenceMonitor` (`FX/ADI-View/Source/ReferenceMonitor.cpp:173-202, 256-292`):**
     - `ReferenceMonitor::process()` switches into `MeterSolo` (`left`/`right`/`mid`/`side`, `L178-202`) and `filterMeter()` (`Flat`/`A`/`C`/`K`, which also applies a `0.45x` gain step at `L272-273`) with zero crossfade, and calls `resetAudio()` (`L175, 181`) whenever `ReferenceMonitor` band/mono/side was active.
     - *Smallest proving inputs (48 kHz, 200 Hz `0.7`-peak quadrature stereo `sin`/`cos`, `base_dy = 0.01833`):* `MeterSolo stereo -> right`: **`52.7x` click** (`ev_dy = 0.96517`); `MeterSolo stereo -> mid`: **`26.6x`** (`0.48706`); `filterListen Off -> A-weight`: **`24.9x`** (`0.45683`); `filterListen Off -> Flat` (`.45x` step): **`18.7x`** (`0.34237`); `MeterSolo stereo -> side`: **`7.5x`** (`0.13706`); interrupting active Band (`1000–4000 Hz`) with `MeterSolo::left`: **`0.60626` step** (`resetAudio()` discontinuity).
  3. **Medium — Audio-thread `std::atomic::notify_one()` syscalls / waiter-table locks during `FileAudition` seek, loudness match, and `ReferenceSync` (`FX/ADI-View/Source/FileAudition.cpp:308-313, 473-477, 531-532, 794-796`, `FX/ADI-View/Source/ReferenceSync.cpp:210-211, 243-244`):**
     - `FileAudition::process()` calls `seekRevision.notify_one()` and `stream->enable(true)` (`running.notify_one()`) directly on the audio thread on every transport jump (`L794-796`); `Match::capture()` calls `wakeWorker()` -> `revision.notify_one()` every 512 samples (`~94/sec` @ 48 kHz, `L531-532`) during loudness matching; `ReferenceSync::Search::add()` calls `state.notify_one()` (`ReferenceSync.cpp:211, 244`) on interrupt/completion. This invokes kernel `futex(FUTEX_WAKE)` syscalls on Linux and hashed waiter-table locks on platforms using table-locked `atomic::wait`/`notify_one`.
  4. **Medium — Asymmetric `prepareToPlay()` state clearing: erases `MeterSolo`/`SpectrumListen` while keeping `MonitorOptions` (`FX/ADI-View/Source/ReferenceMonitor.cpp:91-104`):**
     - `ReferenceMonitor::prepare()` calls `releaseListen()` and `setMeterSolo(MeterSolo::stereo)` (`L93-94`), silently clearing an active MeterSolo/weighting selection on any host re-prepare (e.g. block-size change), while leaving `MonitorOptions` (`mode`/`band`) set in `desired` (`solo = 0, weight = -1` vs `mode = 1`), which then ramps from Stereo back to Mono/Side/Band over 15 ms after `resetAudio()`.
  5. **Low — `SendRing` packet-header cap exhausts at `62.5 ms` under 1-sample callbacks (`FX/ADI-View/Source/SendRing.h:76-81`):**
     - `packetsFor(frames) = (frames + 7) / 8 + 1` allocates `3001` packet headers at 48 kHz (sized for `>= 8`-sample callbacks). Feeding `4000` 1-sample callbacks (`83 ms`) without a worker drain drops `999` packets (`ok = 3001, dropped = 999`), 8x earlier than the `500 ms` frame ring.
  6. **Low — Missing `juce::ScopedNoDenormals` in `Processor::processBlock` and `FileAudition::process` (`FX/ADI-View/Source/Processor.cpp:104`, `FX/ADI-View/Source/FileAudition.cpp:744`):**
     - `ReferenceMonitor` guards its IIR paths locally, but `Processor::processBlock` and `FileAudition::process` (which performs `double` crossfade/gain arithmetic) do not establish `ScopedNoDenormals` for hosts that do not set FTZ/DAZ.
- **ADI-View Top 3 Measured Output-Identical CPU Savings (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Phase-contiguous taps + mirrored linear history with SSE2 dot products in `TruePeakMeter::run` (`FX/ADI-View/Analysis/upstream/adi/dsp/true_peak.cpp:89-116`):** `TruePeakMeter` alone consumes **`158.7–163.7 ns/smp`** (`88.5%` of `Loudness`'s `179.4 ns/smp`, and **`42.9%` of ALL-demands worker CPU `370.0 ns/smp`**) because `taps_[p + k * factor_]` is strided by `factor_` and `at = at == 0 ? kTapsPerPhase - 1 : at - 1` branches inside the 12-tap inner loop. Storing taps contiguously per phase (`taps[p][k]`) with a `2 * kTapsPerPhase` mirrored history and 2-wide SSE2 `double` dot products measures **`44.8 ns/smp`** (**`3.65x` faster**, saving **`118.8 ns/smp`** / **`~32%` of total worker CPU**), output-identical.
  2. **Eliminate redundant `StereoEnvelopeMeter` work inside `BarsHistory` (`FX/ADI-View/Analysis/ViewAnalysis.cpp:162-184, 555-558`, `stereo_envelope_meter.cpp:240-282`):** `Bars` (`104.8 ns/smp`) runs an independent `StereoEnvelopeMeter` (**`38.7 ns/smp`** isolated) that computes sliding crest factor, correlation, balance, clip count, peak hold, and floating peak per sample — yet `BarsHistory::copyTo()` (`L180-184`) reads **only `sineReferencedRms` and `peak`**. Replacing it with a minimal peak + 1 s boxcar RMS accumulator (or sharing with `StereoLevels` when `Levels` is active) saves **`~30–38.7 ns/smp`**, output-identical.
  3. **SSE2 `__m128d` stereo-pairing of `ReferenceMonitor::Section` (audio thread) and `WeightedLevels::process` (worker thread) (`FX/ADI-View/Source/ReferenceMonitor.cpp:72-80, 340-342`, `FX/ADI-View/Analysis/ViewAnalysis.cpp:270-277`):** Unlike `AnalysisBandFilter.h:53-68` in the same plug-in, `ReferenceMonitor`'s 6-section SVF band filter (`54.4 ns/smp` on the audio thread) and `WeightedLevels`'s A/C/K biquads (`+44.2 ns/smp` on the worker thread, `56.2` vs `12.0 ns/smp`) run scalar `double` L then R. Pairing L+R in SSE2 `__m128d` cuts the 6-section SVF from **`54.4 -> 33.8 ns/smp`** (saving **`20.6 ns/smp`**, **`38%` audio-thread reduction**), and applying the same stereo-pairing to `WeightedLevels` saves another **`~18–22 ns/smp`** on the worker thread (**`~39–43 ns/smp`** combined), bit-identical.

---

## 2026-12-09 — Plug-in audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-G

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (`FX/ADI-G`, GCC 13.3.0 Release `-O3` on Linux x86_64; built `ADIG` and `adi_mix_gate` cleanly with `-Werror` and zero shims, and linked directly into standalone C++ audit & profiling harnesses). Per scope, audited everything around the sound core (threading, host calls, latency, state/reset/bypass, sample rates/block sizes, denormals, parameter clicks, editor, and wrapper CPU), skipping the core's own dynamics internals.

- **Verified clean:** Steady-state `processBlock` (both `watchMeters = 0` and `watchMeters = 1, display = 1`) allocates `0 bytes`; reported vs impulse-measured latency matches (`0` mismatches) across 44.1–192 kHz, `1x/2x/4x`, `aheadOn = 0/1`, Normal / Listen / Bypass, and dynamic `1x/LA=0 -> 4x/LA=1` switching (`520` smp) with a message loop running; changing block sizes `1..8192` (prepared at `64`) vs fixed `512` across 44.1–192 kHz (`2x+LA`) are bit-identical (`maxDiff = 0.00e+00`, all finite); `processor.reset()` clears audio buffers cleanly (`audio_peak_leak = 0.00000000`); bypassed audio does not pump the gate (`diff = 0.00 dB`) and steady bypassed CPU is cleanly short-circuited (`0.6 ns/smp`); denormals are clean (`ratio = 0.55x`, `finite = 1`).
- **Findings:**
  1. **High — Synchronous host calls (`setLatencySamples` -> `updateHostDisplay`) and MIDI CC `setValueNotifyingHost` from the audio thread (`FX/ADI-G/Source/Processor.cpp:117-123, 218-222`, `Shared/MidiMappedProcessor.h:71-84`):**
     - `Processor::process()` invokes `configure()` -> `setLatencySamples(latency)` directly inside `processBlock` whenever `quality` or `aheadOn` changes.
     - Incoming MIDI CC for a mapped control (`L218-222`) calls `MidiMappedProcessor::applyController()` -> `setValueNotifyingHost()` (`Shared/MidiMappedProcessor.h:82`) synchronously on the audio thread, followed by `configure()` -> `setLatencySamples()`.
     - *Smallest proving inputs (dedicated audio thread + `AudioProcessorListener`):* toggling `aheadOn` `0 -> 1` before `processBlock` -> `hostChanges = 1, latChanges = 1, hostOnAudio = 1`; mapping MIDI CC 21 to `quality` and sending two CC 21 toggles in `processBlock` -> `paramOnAudio = 2, hostOnAudio = 2, latChanges = 2`.
  2. **High — Unbypassing when `latency > 0` spits out full-scale stale pre-bypass audio, and enabling `aheadOn` with bypass creates a silence gap (`FX/ADI-G/Source/GateAudio.cpp:135-165`):**
     - While bypassed (`L157-165`), `GateAudio::process()` returns early without clearing or advancing `b.stage` (`Quality::history` ring and `programmeConverter` FIR state). On unbypass, `b.stage` immediately drains the audio frozen in its ring from before bypass was engaged.
     - *Smallest proving input (48 kHz, `aheadOn = 1`, `range = 0`):* feed 10 blocks of `0.9`-peak 500 Hz sine -> engage `bypass = 1` and feed 20 blocks (`107 ms`) of pure silence -> unbypass onto pure silence -> outputs **`stalePeak = 0.9000` across `470` samples** (`~9.8 ms`) of stale pre-bypass audio.
     - Similarly, `bypassDelay` is not written while `delay == 0` (`L135`), so enabling `aheadOn = 1` + `bypass = 1` from a zero-latency state outputs a **`480`-sample silence gap** (`sample[0] = 0.0000` on `0.5` DC).
  3. **High — Severe parameter clicks and silence dropouts around the core (`FX/ADI-G/Source/GateAudio.cpp:87-95, 121-124, 157-165, 191, 244-255`, `FX/ADI-G/Source/Quality.cpp:110-114, 142-144`):**
     - All wrapper gains/pans (`input`, `inputPan`, `output`, `outputPan`, `wet`, `wetPan`, `dry`, `dryPan`) and `bypass` have zero smoothing; enabling `aheadOn` resets `valid = 0` (`Quality.cpp:110-114`), emitting `reserve + padding` samples of hard silence (`480` smp @ 48 kHz); switching `quality` resets the target bank (`GateAudio.cpp:87-88`); `listen` hard-switches to `monitor[ch]` (`L244-251`).
     - *Smallest proving inputs (48 kHz, 200 Hz cosine @ `0.7` peak, open gate `threshold = -60, range = 0`, `base_dy = 0.01833`):* `bypass 0 -> 1` (`output = 0.25`): **`99.7x` click** at `4x+LA` (`ev_dy = 0.45701` vs `base = 0.00458`) and **`98.7x`** at `0` latency (`0.45242`); `aheadOn 0 -> 1`: **`33.6x` click + `480`-sample (`10 ms`) hard silence dropout** (`0.61517`); `inputPan 0 -> 1`, `outputPan 0 -> 1`, `wet 1 -> 0`, `quality 1x -> 4x` (14-smp zero drop), `listen 0 -> 1` (21-smp zero drop): **`33.6x`** (`0.61517`); `dry 0 -> 1`: **`32.6x`** (`0.59726`); `input 1 -> 0.25` and `output 1 -> 0.25`: **`25.3x`** (`0.46362`).
  4. **Medium — State/telemetry leaks across `reset()`, Undo stack wiped by preset/A-B recall, and Editor-local A/B snapshots (`FX/ADI-G/Source/Processor.cpp:46-58, 242-270`, `FX/ADI-G/Source/Editor.h:25`, `FX/ADI-G/Source/Editor.cpp:355, 388-394, 406-419, 567-572`):**
     - `Processor::reset()` (`L46-58`) never resets `published` or `history` (`published` remains `12 -> 12` after `reset()`), leaving stale meter history and footer status ("Attenuating ...") visible after a host reset.
     - `Processor::restoreState()` (`L267`) calls `state.replaceState(tree)` which wipes `UndoManager` (`canUndo` drops `1 -> 0`, `undo()` leaves `threshold = -30.0` instead of restoring `-10.0`), and sets `recall = true` triggering a full audio `reset()` (dropping held MIDI notes and delay rings). Both saved-preset loading (`Editor.cpp:415, 431`) and A/B slot switching (`Editor.cpp:393`) go through `restoreState()`, unlike Default preset (`L409-412`) which records an Undo transaction.
     - A/B `snapshots` (`Editor.h:25`) are stored on the `Editor` instance rather than the `Processor`, so closing and reopening the editor loses slot B.
- **ADI-G Top 3 Measured Output-Identical CPU Savings Around the Core (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Half-band symmetric FIR decimation in shared `adil::Multirate::downsample` (`FX/ADI-L/Source/Dsp/Multirate.h:99-111`, called from `FX/ADI-G/Source/Quality.h:52`):** `Multirate 4x` measures `97.2 ns/smp` (`25.2%` of total `385.0 ns/smp` in `4x+LA`), of which `~73 ns/smp` is `downsample`. Exploiting zero even taps and symmetric odd taps (`2.30x` decimation speedup) saves **`~41 ns/smp`** at `4x` (`~16 ns/smp` at `2x`), output-identical.
  2. **Skip `b.classic.processGains` / `b.styles.processGains` when `audition` (`listen = 1`) is active and `trace.lowest == nullptr` (`FX/ADI-G/Source/GateAudio.cpp:235-251`):** When `audition` is enabled, `L244-251` immediately overwrites `gains[ch]` with `1.f` and `signal[ch]` with `monitor[ch]`. Skipping the discarded detector evaluation when no meter trace is requested saves the entire core pass during key audition (**`~250 ns/smp`** at `4x+LA`, **`~60 ns/smp`** at `1x+LA`), bit-identical.
  3. **Planar block-wise `Quality::mix` lookahead ring + fused meter peak scan (`FX/ADI-G/Source/Quality.cpp:122-147`, `FX/ADI-G/Source/Processor.cpp:143-201`):** Replacing the per-sample AoS `History` ring (`Quality.cpp:122-147`, running `~24 ns/smp` at `4x` with per-sample `valid < signalDelay` branch and `phase` counter) with planar split-span copies + vectorized `dry + gain * wet` multiply, and computing `meterInput` peak directly without copying 2–4 channels into `displayInput` (`Processor.cpp:146-168`; `+15.2 ns/smp` meter delta at `4x+LA`, `400.2` vs `385.0 ns/smp`), saves **`~15–20 ns/smp`** at `4x+LA` (`~5 ns/smp` at `1x`), bit-identical.

---

## 2026-12-09 — Plug-in audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-DS

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (`FX/ADI-DS`, GCC 13.3.0 Release `-O3` on Linux x86_64; built `ADIDS` shared objects cleanly and compiled `adi_mix_deesser` with `-Wno-error=sign-conversion` plus explicit template instantiations for GCC 13 — see Low #2 — then linked directly into standalone C++ audit & profiling harnesses).

- **Verified clean:** Steady-state `processBlock` (and Split `highPass` retune) allocates `0 bytes`; `Monitor::Normal` reported vs impulse-measured latency matches (`diff = 0`) across the full Wide/Split × Lookahead × 1x/2x/4x matrix with a message loop running; changing block sizes `1..8192` (prepared at `64`) vs fixed `512` across 44.1–192 kHz in Split `2x` + lookahead are bit-identical (`maxDiff = 0.00e+00`, all finite); steady-state 7 kHz sibilant gain reduction is consistent across 44.1–192 kHz (`-8.78 dB` to `-8.76 dB`, `0.02 dB` spread); `processor.reset()` clears audio delay/filter buffers cleanly (`audio_peak_leak = 0.00000000`) and post-unbypass steady level diff is `0.00 dB`.
- **Findings:**
  1. **High — Synchronous host calls (`setLatencySamples` -> `updateHostDisplay`) and MIDI CC `setValueNotifyingHost` from the audio thread (`FX/ADI-DS/Source/Processor.cpp:148-153, 190-193`):**
     - `Processor::process()` calls `syncLatency()` -> `setLatencySamples(n)` directly inside `processBlock` whenever `bandMode`, `aheadOn`, or `quality` changes.
     - Incoming MIDI CC for a mapped control (`L190-193`) calls `MidiMappedProcessor::applyController()` -> `setValueNotifyingHost()` synchronously on the audio thread, followed by `syncLatency()` -> `setLatencySamples()`.
     - *Smallest proving inputs (dedicated audio thread + `AudioProcessorListener`):* toggling `aheadOn` `0 -> 1` then calling `processBlock` -> `hostChanges = 1, latChanges = 1, onAudio = 1`; mapping MIDI CC 74 to `aheadOn` and sending two CC 74 toggles inside `processBlock` -> `paramOnAudio = 2, hostOnAudio = 2, latChanges = 2`.
  2. **High — Reported latency mismatches actual impulse latency in `Monitor::Sidechain` (`listenKey`) and Split `Monitor::Removed` (`listenDelta`) (`FX/ADI-DS/Source/adi/mix/deesser/Processor.cpp:41-46, 136-140, 377`):**
     - `Processor::Impl::latency()` (`L136-140`) unconditionally reports `(band == Split ? splitDelay : 0) + (lookaheadEnabled ? lookaheadMaximum : 0) + bank.latency`, ignoring `monitor`.
     - In `Monitor::Sidechain` (`L377`), output is the base-rate filtered key `pf[c]` (delayed only by `detectorDelay = programmeDelay - detectorAdvance`, bypassing `bank.latency` and advancing by `detectorAdvance`). *Smallest proving inputs (48 kHz, `ahead = 15 ms`, message loop running):* Wide `4x` + lookahead reports **`760` smp** vs actual **`4` smp** (`-756` smp error); Split `4x` + lookahead reports **`1272` smp** vs **`516` smp** (`-756` smp); even with `aheadOn = 0`, `2x`/`4x` are off by `-30`/`-36` smp.
     - In `Monitor::Removed` (`listenDelta = 1`) with `bandMode = Split`, `RouteWeights::forOptions()` (`L41-46`) sets `split = 0.f`, so `feed<false>` runs without `splitDelay` while `latency()` still reports it. *Smallest proving inputs (48 kHz):* Split `1x` (`aheadOn = 0`) reports **`512` smp** vs actual **`0` smp** (`-512` smp); Split `4x` (`aheadOn = 1`) reports **`1272` smp** vs actual **`751` smp** (`-521` smp).
  3. **High — Severe parameter clicks on unsmoothed gains/pan, `quality` hard reset, and `bandMode` switches (`FX/ADI-DS/Source/adi/mix/deesser/Processor.cpp:199-203, 231-233, 269-279, 333, 381, 384`):**
     - `inputTrim` (`input`, `inputPan`) and `outputTrim` (`output`, `outputPan`) are applied per-block with no smoothing (`L333, 381, 384`); changing `quality` calls `reset()` (`L199`); switching `bandMode` `Wide -> Split` jumps programme delay by `splitDelay` while `splitter` wakes cold (`splitAge = 0`).
     - *Smallest proving inputs (48 kHz, 200 Hz cosine @ `0.7` peak, `base_dy = 0.01833`):* `inputPan 0 -> 1.0`: **`33.6x` click** (`ev_dy = 0.61517`); `outputPan 0 -> 1.0`: **`26.3x`** (`0.48184`); `quality 1x -> 4x`: **`26.3x`** (`0.48184`); `input 1.0 -> 0.25 (-12 dB)` and `output 1.0 -> 0.25`: **`19.9x`** (`0.36475`); `bandMode Wide -> Split`: **`13.2x`** (`0.24135`); `bypass 0 -> 1` (non-unity output): **`4.0x`** (`base = 0.00458`, `ev = 0.01835`). *(Note: `aheadOn 0 -> 1` / `1 -> 0`, `highPass` Split retune, `listenKey`, `listenDelta`, and `bypass 1 -> 0` are smooth at `~1.0x`.)*
  4. **Medium — State survives `reset()` in `SpectrumMailbox` and the bypass crossfade ramp (`FX/ADI-DS/Source/Processor.cpp:77-83`, `FX/ADI-DS/Source/SpectrumMailbox.h:31-76`, `FX/ADI-DS/Source/adi/mix/deesser/Processor.cpp:179-191`):**
     - `Processor::reset()` never clears `spectrumMailbox`. *Proving input:* `display = 1`, `setDisplaySubscribed(true)`, feed 1024 samples of `0.8`-peak 1 kHz sine (half a 2048-sample window), call `reset()`, then feed 1024 samples of pure silence -> `takeLatestSpectrum()` returns a frame with **`audible = 1, maxSample = 0.8000`**.
     - `Impl::reset()` (`deesser/Processor.cpp:179-191`) never settles `bypassIndex`/`bypassBase`/`bypassTarget`/`bypassSlope`. *Proving input:* Wide `1x` (`0` latency), `output = 0.1`, engage `bypass = 1`, run 256 samples (10.7% of the 50 ms ramp), call `reset()`, feed `1.0` DC -> sample 0 outputs **`0.1960`** and sample 255 outputs **`0.2914`** instead of **`1.0000`**.
  5. **Medium — Synchronous Split-kernel FFT and trig-table construction on the audio thread when `highPass` moves (`FX/ADI-DS/Source/adi/mix/deesser/Processor.cpp:141-145, 200-203`, `detail/SplitKernel.cpp:11-40`, `detail/FixedSplitConvolver.hpp:28-44`):**
     - Every Split-mode `highPass` update calls `detail::makeKernel()` — which constructs a new `FloatRealTransform<N>` (computing `cos`/`sin` and bit-reversal tables) on the stack and runs an `N`-point inverse FFT — plus `splitter.prepare()` (up to 16 forward 256-pt FFTs) synchronously inside `processBlock`. Zero heap allocations, but a 256-sample block spikes from `48.6 us` to **`104.7 us` (`2.2x`)** at 48 kHz (`kernelSize = 512`) and from `55.9 us` to **`204.5 us` (`3.7x`, `+148.6 us`)** at 192 kHz (`kernelSize = 2048`).
  6. **Low — Subnormal slowdown (`1.29x`) (`FX/ADI-DS/Source/Processor.cpp:136`, `FX/ADI-DS/Source/adi/mix/deesser/Core.cpp:365-395`):**
     - Feeding `1e-38f` subnormals to Split `1x` stays finite (`finite = 1`) but runs **`1.29x` slower** (`55.7 ms` vs `43.2 ms` normal audio).
  7. **Low — Linux GCC 13 compilation and link failures (`FX/ADI-DS/Source/adi/mix/deesser/CMakeLists.txt:23,33`, `Core.cpp:838`, `FX/ADI-L/Source/Dsp/Multirate.h:33-58`, `detail/FixedSplitConvolver.hpp:114-122`):**
     - `deesser/CMakeLists.txt` enables `-Wsign-conversion -Werror` and adds `FX/ADI-L/Source/Dsp` non-`SYSTEM`, failing GCC 13 on `Core.cpp:838` (`impl_->channels[c]`) and `Multirate.h:33-58`.
     - `FixedSplitConvolver.hpp:114-122` takes member-function-template pointers (`&Transform::template runForwardStage<N>` / `runInverseStage<N>`) inside `static constexpr` arrays in a template method, leaving all 16 symbols undefined (`U`) at link time under GCC 13 with `-fvisibility-inlines-hidden`.
- **ADI-DS Top 3 Measured Output-Identical CPU Savings (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Short-circuit DSP during steady-state bypass (`FX/ADI-DS/Source/adi/mix/deesser/Processor.cpp:205-208, 322-396`):** When `bypassTarget == 1.f && bypassIndex == bypassLength`, `render()` still runs `feed`, `FixedSplitConvolver`, `filterBlock`, 3× `Multirate`, and `DetectorStage::apply` only to discard wet output (`1.f - 1.f = 0`), and unbypassing resets `bank` and `splitter` anyway (`L205-208`). Maintaining only `history[].dry` (`~4 ns/smp`) saves **`135–655 ns/smp` (97%–99% of bypassed CPU)**: Wide `1x` `140.1 -> ~4 ns/smp`, Split `1x` `205.0 -> ~4 ns/smp`, Allround Split `4x` `379.8 -> ~4 ns/smp`, SingleVocal Split `4x` `659.1 -> ~4 ns/smp` (`3.16% RT`), bit-identical.
  2. **Replace `InclusivePeak`'s branchy monotonic deque with a branchless van Herk / Gil-Werman prefix-suffix block maximum (`FX/ADI-DS/Source/adi/mix/deesser/detail/InclusivePeak.hpp:27-35`, called from `Core.cpp:546-547, 555`):** `SingleVocal 4x` executes `24` `InclusivePeak::push` calls per host sample (3 peaks × 2 ch × 4x; `791.2 ns/smp` total Split `4x`, `665.1 ns/smp` Wide `4x`). Measured in Release (`hold = 960`), `InclusivePeak::push` costs `20.61 ns/push` vs **`6.48 ns/push`** (`3.18x` faster, verified bit-identical `maxDiff = 0.0e+00`) for a branchless prefix-suffix block max — saving **`~339 ns/host-smp` (~43% of total CPU)** in SingleVocal `4x`, **`~170 ns/smp`** in SingleVocal `2x`, **`~85 ns/smp`** in SingleVocal `1x`, and **`~113 ns/smp`** in Allround `4x` (8 pushes/host-smp).
  3. **Half-band symmetric FIR decimation in shared `adil::Multirate::downsample` (`FX/ADI-L/Source/Dsp/Multirate.h:99-111`, used by `deesser/Processor.cpp:30, 362-364`):** `Multirate 4x` up+down measures `102.8 ns/smp` vs `24.0 ns/smp` upsample-only (`~78.8 ns/smp` in `downsample` alone). Exploiting zero even taps and symmetric odd taps (`2.30x` decimation speedup) saves **`~44.6 ns/smp`** per active 4x decimator in `Normal` mode and **`~89.2 ns/smp`** in `Monitor::Removed` (where both `programme` and `filtered` decimate). *(Additional secondary wins: skipping unused `Multirate` + `DetectorStage::apply` in `Monitor::Sidechain` when display trace is off saves `~440–550 ns/smp` at `4x`, and caching `static const Transform` in `SplitKernel.cpp:13` cuts the Split `highPass` retune spike.)*

---

## 2026-12-09 — Plug-in audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-C

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (`FX/ADI-C`, GCC 13.3.0 Release `-O3` on Linux x86_64; `ADIC` built cleanly with zero shims and linked directly into a standalone C++ audit & profiling harness).

- **Verified clean:** Steady-state `processBlock` allocates `0 bytes`; denormals are clean (`ratio = 0.53x`, `finite = 1` via `juce::ScopedNoDenormals` at `FX/ADI-C/Source/Processor.cpp:250`); `processor.reset()` clears all audio state cleanly (`4x + 20 ms` lookahead `peak_leak = 0.00000000`); 44.1–192 kHz and changing block sizes `1..8192` (prepared at `64`) are bit-identical (`maxDiff = 0.00e+00`, all finite); reported vs impulse-measured latency matches (`diff = 0`) across 44.1–192 kHz, `1x..32x`, `0..20 ms` lookahead, active and bypassed, and dynamic `1x/0 ms -> 4x/20 ms` switching (`1000` smp) with a message loop running.
- **Findings:**
  1. **High — Synchronous host calls (`setLatencySamples` -> `updateHostDisplay`), `setValueNotifyingHost`, and `triggerAsyncUpdate` from the audio thread (`FX/ADI-C/Source/Processor.cpp:193-199, 216-226, 335-338`):**
     - `Processor::render()` calls `applyController()` (`MidiMappedProcessor` -> `setValueNotifyingHost`) synchronously on the audio thread for incoming MIDI CCs; `parameterChanged()` then synchronously invokes `refreshLatency()` -> `setLatencySamples()` on `quality` or `maxAhead` changes (and `triggerAsyncUpdate()`, acquiring JUCE's `InternalMessageQueue` mutex, on `autoRelease` changes). The same audio-thread host call occurs on audio-thread parameter automation of `quality`/`maxAhead`.
     - *Smallest proving input (dedicated audio thread + `AudioProcessorListener`):* map MIDI CC 20 to `quality`, send CC 20 = 127 in `processBlock` -> `hostChanges = 1, latChanges = 1, onAudio = 1`.
  2. **High — Severe parameter clicks on `bypass`, `style`, `quality`, and `mix` (`FX/ADI-C/Source/Processor.cpp:268, 309-312`, `FX/ADI-C/Source/Engines/QualityStrip.h:66-70`, `FX/ADI-C/Source/CleanStrip.cpp:145-152`):**
     - `bypass` at `0` latency (`L268`) returns early with no crossfade; at `>0` latency (`L309-312`) it hard-copies `bypassAudio` with no crossfade. `quality` switching calls `QualityStrip::reset()` (`QualityStrip.h:66-70`), and `style` switching calls `reset()` on all compressor envelopes (`CleanStrip.cpp:145-152`).
     - *Smallest proving inputs (48 kHz, 200 Hz cosine @ `0.7` peak, `threshold = -24 dB`, `ratio = 8:1`):* `quality` `1x -> 4x`: **`155.3x` click** (`event_dy = 0.95443` vs `baseline_dy = 0.00615`); `style` `Clean -> Punch`: **`143.8x`** (`0.88371`); `bypass` `0 -> 1` at 2x (`>0` latency): **`76.6x`** (`0.47107`); `bypass` `0 -> 1` at 1x (`0` latency): **`50.4x`** (`0.30956`); `mix` `1 -> 0`: **`6.8x`** (`0.04177`); `threshold` `-24 -> 0 dB`: **`3.2x`**; `ratio` `8 -> 1`: **`3.1x`**. *(By contrast, `character` `Off -> Tube` [`1.3x`] and `characterRouting` `Pre -> Post` [`1.0x`] are cleanly smoothed.)*
  3. **Medium — Bypassed audio pumps the compressor when `latency > 0` (`FX/ADI-C/Source/Processor.cpp:267-312`):**
     - When `engine->strip.latency() > 0` (any `quality > 1x` or `maxAhead > 0 ms`), `processBlockBypassed` still executes `engine->strip.process(...)` on the bypassed signal and only overwrites the output with `bypassAudio` at `L309-312`. *Proving input:* 2x quality, `threshold = -30 dB`, `ratio = 10`, `release = 1000 ms`, 20 bypassed blocks of `0.9` vs silent bypass, then unbypass onto `0.02` peak 440 Hz sine -> post-unbypass quiet output is attenuated by **`-20.40 dB`**.
- **ADI-C Top 3 Measured Output-Identical CPU Savings (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Steady-state bypassed DSP short-circuit when `latency > 0` (`FX/ADI-C/Source/Processor.cpp:267-312`, `FX/ADI-C/Source/Engines/QualityStrip.h:186-190`):** Bypassed CPU at `latency > 0` burns **`396.9 ns/smp`** (1x + 20 ms lookahead), **`1326.8 ns/smp` (`6.37% RT`)** (Clean 4x), **`2437.8 ns/smp` (`11.70% RT`)** (Clean 8x), **`2099.7 ns/smp` (`10.08% RT`)** (Clean 4x + Tube), and **`1434.3 ns/smp` (`6.88% RT`)** (ThreeBand 4x), running the entire oversampled compressor only to copy `bypassAudio` (`rawHistory`). Reading directly from `rawHistory` (`~2 ns/smp`) during steady bypass saves **`395–2435 ns/smp` (~99.5% of bypassed CPU)** with bit-identical bypassed output (and fixes finding #3).
  2. **Half-band symmetric FIR decimation in shared `Multirate::downsample` (`FX/ADI-L/Source/Dsp/Multirate.h:183-229, 378`, used by `QualityStrip.h:8, 36-39`):** Oversampled `ADI-C` runs up to 4 `Multirate` converters (`programme`, `key`, `difference`, `bandDry`). `Multirate::downsample` convolves all 69 stage-1 taps including 34 mathematically-zero even taps (`<= 1.92e-17`) without symmetry (65–70% of `Multirate` CPU); odd+center symmetric decimation runs **2.30x faster** (`13.29 -> 5.79 ns/smp/ch`), saving **`~27 / ~62 / ~310 ns/smp` per active converter** at 4x / 8x / 32x (`maxDiff = 2.38e-7`, 1 float32 ULP; exact if even taps are zeroed in `design()`).
  3. **Stereo-pair / vectorize `TubeCharacter::processLane` and `tube_transfer::knee` (`FX/ADI-C/Source/Engines/TubeCharacter.h:157-198`, `FX/ADI-C/Source/Engines/TubeTransfer.h:56-71`):** Enabling Tube Character adds **`+276.5 ns/smp` at 1x** (`573.6` vs `297.1 ns/smp`) and **`+1015.8 ns/smp` at 4x** (`2365.8` vs `1350.0 ns/smp`, **43%** of total 4x+Tube CPU) because `processLane` runs 6 biquad sections + noise + envelopes separately on L then R in scalar loops, advances `filterDrift.next()` 31 unused times per 32-sample block (`L165-167`), and `tube_transfer::process` falls back to scalar `std::exp` inside `knee()` (`L59-60`). Pairing L+R biquads in SSE2 and vectorizing `knee()` cuts Tube Character cost by ~40–50% (`~110–140 ns/smp` at 1x, **`~400–500 ns/smp` at 4x**) with output-identical precision.

---

## 2026-12-09 — Plug-in audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-Still

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (`FX/ADI Still`, GCC 13.3.0 Release `-O3` on Linux x86_64; built `Still` cleanly with zero shims and linked a standalone C++ audit & profiling harness directly against `libADI Still_SharedCode.a`, `libStillPffft.a`, and `libStillMufft.a`).

- **Verified clean:** `0` heap allocations and `0` host calls from the audio thread (including live `oversampling` + `resolution` + `stereoMode` switches on a dedicated audio thread); reported vs impulse-measured latency matches (`diff = 0`) across 44.1–192 kHz, `1x/2x/4x` oversampling, `Eco/Normal/High/Ultra` resolution, and bypass with a message loop running (`2048` @ 48 kHz, `8192` @ 192 kHz); steady-state audio after sensitivity settles is bit-identical across changing block sizes `1..8192` (`maxDiff = 0.000e+00`, all finite).
- **Findings:**
  1. **High — `StillAudioProcessor` does not override `reset()`, leaking full STFT rings and detector state (`FX/ADI Still/Source/PluginProcessor.h:8-39`):**
     - `StillAudioProcessor` inherits the no-op `juce::AudioProcessor::reset()` (only `releaseResources()` calls `engine.reset()`). *Smallest proving input:* feed 4 blocks of 2 kHz sine @ `0.8` peak -> `processor.reset()` -> feed silence -> outputs **`peak_leak = 0.782215`** (expected `0.0`).
  2. **High — Output depends on host block size on startup and after any sensitivity/EQ change (`FX/ADI Still/Source/ResonanceEngine.cpp:678-717`):**
     - `ResonanceEngine::process()` advances `sensitivityBinsRemaining` once per `processBlock` with `budget = 2 * (transformSize / frameSize) * sampleCount`, and `sensitivityDirty` does not begin updating until the *next* `processBlock`. Larger blocks complete the new sensitivity table before the first hop, while smaller blocks take multiple hops.
     - *Smallest proving inputs (48 kHz, 3–5 kHz sine @ `0.5` peak):* startup variable blocks `1..8192` vs fixed `512` -> **`maxDiff = 0.30280`** (`0.30627` @ 44.1 kHz, `0.091` @ 88.2–192 kHz); changing `band3Sens` `-12 -> +12 dB` after warmup -> **`maxDiff = 0.07489`** (`blk=1` or `64` vs `512`) and **`0.14955`** (`blk=8192` vs `512`).
  3. **High — Hard resets cause 2048-sample silence dropouts and 13.5x clicks on mode/geometry switches (`FX/ADI Still/Source/ResonanceEngine.cpp:211-225, 572-613`):**
     - `setGeometry()` calls `reset()` whenever `oversampling`, `resolution`, or `stereoMode` (`L/R <-> M/S`) changes, zeroing the overlap-add ring. `bypass`, `mix`, `trim`, and `delta` are also unsmoothed per-hop steps.
     - *Smallest proving inputs (48 kHz, 300 Hz + 3 kHz sine, `depth = 15`):* `stereoMode` `L/R -> M/S`: **`13.5x` click + `2048`-sample (`42.7 ms`) hard silence dropout** (`event_dy = 0.46406` vs `baseline_dy = 0.03448`); `oversampling` `1x -> 2x`: **`13.5x` + `2048`-sample dropout**; `resolution` `Normal -> High`: **`13.5x` + `2048`-sample dropout**; `bypass` `0 -> 1` and `mix` `100 -> 0%`: **`3.9x`**; `trim` `0 -> +12 dB`: **`3.8x`**; `delta` `0 -> 1`: **`2.9x`**.
  4. **Medium — Bypassed audio pumps spectral detector & contrast envelopes (`FX/ADI Still/Source/ResonanceEngine.cpp:369-626`):**
     - During `processBlockBypassed`, `processFrame()` still runs forward FFTs, detector smoothing, and contrast envelopes, only skipping the cepstral mask step at `L572-577`. *Proving input:* `depth = 18`, `release = 10`, 20 bypassed blocks of `0.8` peak 3 kHz sine vs silent bypass, then unbypass onto `0.05` peak 3 kHz sine -> post-unbypass quiet tone is attenuated by **`-3.77 dB`** (`maxDiff = 0.00463`).
  5. **Low — Subnormal/silent input runs 36%–44% slower than active audio (`FX/ADI Still/Source/ResonanceEngine.cpp:479-607`, `FX/ADI Still/Source/FastMath.cpp:70-105`):**
     - `1e-38f` subnormals stay finite (`finite = 1`, `ScopedNoDenormals` at `PluginProcessor.cpp:177`), but run **`1.36x` slower** (`76060 us` vs `55852 us`), and exact `0.0f` silence runs **`1.44x` slower** (`755.4 ns/smp` vs `522.7 ns/smp` active) because the full cepstrum + polynomial small-value paths still run on zero-valued bins.
- **ADI-Still Top 3 Measured Output-Identical CPU Savings (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Steady-state bypassed DSP short-circuit (`FX/ADI Still/Source/ResonanceEngine.cpp:369-626`):** Bypassed processing still executes 4 FFTs/hop plus full spectral dynamics, burning **`353.9 ns/smp` (`1.70% RT`)** at 1x Normal, **`737.5 ns/smp` (`3.54% RT`)** at 2x Normal, **`1469.4 ns/smp` (`7.05% RT`)** at 4x Normal, and **`1367.8 ns/smp` (`6.57% RT`)** at 1x Ultra (64–68% of active CPU). Replacing steady bypass with a `frameSize`-sample delay ring (`~2 ns/smp`) saves **`352–1467 ns/smp` (~99.5% of bypassed CPU)** with bit-identical bypassed output (and fixes finding #4).
  2. **Zero-attenuation / `mix == 0%` / silent-frame fast path (`FX/ADI Still/Source/ResonanceEngine.cpp:572-607`):** The 4-FFT minimum-phase cepstrum runs unconditionally even when `targetReduction` is all zero (silence or below threshold) or `mix == 0%` (`!delta`), costing `~170–244 ns/smp` per unshared channel at 1x Normal (`528.4 ns/smp` at `mix=0%`, **`755.4 ns/smp`** on silence; `766.8` vs `522.7 ns/smp` for dual vs shared cepstrum). Short-circuiting `mask = {trim, 0}` when `max(|targetReduction|) == 0` or `mix == 0%` saves **`~170–244 ns/smp`** at 1x Normal (**`~415 ns/smp`** at 2x, **`~750 ns/smp`** at 4x, **`~700–1000 ns/smp`** at 1x Ultra), and skipping all 8 FFTs on converged silence saves **`~750 ns/smp`** at 1x Normal — output-identical.
  3. **Lower `EngineFftPlan`'s AVX `mufft` threshold `firstMufftSize` from `16384` to `4096` (`FX/ADI Still/Source/EngineFftPlan.cpp:16`):** `StillMufft` (AVX) is already compiled and linked, but `firstMufftSize = 16384` forces default 44.1/48 kHz 1x (`transformSize = 4096`), 2x (`8192`), and 96 kHz 1x (`8192`) onto SSE1 `pffft` (which also lacks `forwardPadded`/`inversePrefix` half-transform shortcuts). Direct benchmark: `mufft` AVX fwd+inv is **`1.45x` faster at `8192`** (`31.13` vs `45.18 us`, saving **`109.7 ns/smp`** linked / **`164.6 ns/smp`** unlinked at Normal hop=512, **`439–658 ns/smp`** at Ultra hop=128) and **`1.22x` faster at `4096`** (`13.76` vs `16.77 us`, saving **`23.5–35.3 ns/smp`** at Normal, **`94–141 ns/smp`** at Ultra) — exact DFT, output-identical.

---

## 2026-12-09 — Plug-in audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-Clip (wrapper/shell around core)

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (`FX/ADI-Clip`, GCC 13.3.0 Release `-O3` on Linux x86_64). Per instructions, focused on everything around the sound core (threading, host calls, latency with a message loop running, sample rate/block size handling, state, bypass, clicks, parameters, editor) and skipped the core's internal shaping math.

- **Build & existing tests:** `FX/ADI-Clip/Source/Editor.cpp:379,745` fails compilation on Linux GCC 13 because `using namespace adiclip;` collides unscoped `adiclip::link` with POSIX `::link()` from `<unistd.h>` (Low). With a non-invasive compatibility shim hiding POSIX `link`, `ADIClip` and `ADIClipChecks` built cleanly and `ADIClipChecks` passed 100%.
- **Verified clean:** Steady-state `processBlock` allocates `0 bytes`; denormals are clean (`ratio = 0.99x`, `finite = 1` via `juce::ScopedNoDenormals` at `FX/ADI-Clip/Source/Processor.cpp:100`); 44.1–192 kHz and changing block sizes `1..8192` (prepared at `64`) are bit-identical (`maxDiff = 0.00e+00`, all finite); reported vs impulse-measured latency matches across all 12 single-band oversampling banks (`0..44` online, `0..68` offline, active and bypassed, `diff = 0`, message loop running).
- **Findings (around the core):**
  1. **High — Synchronous host calls (`setLatencySamples` -> `updateHostDisplay`) and allocation from the audio thread (`FX/ADI-Clip/Source/Processor.cpp:40-44, 119-121`):**
     - `ClipProcessor::process()` calls `setLatencySamples(latency)` directly inside `processBlock` whenever `getLatencySamples() != latency`; `parameterChanged()` also calls `setLatencySamples(...)` synchronously on the caller's thread when `online`, `offline`, or `multi` changes (including audio-thread automation).
     - *Smallest proving input (dedicated audio thread + `AudioProcessorListener`):* change `online` `2x -> 16x` and run `processBlock` on the audio thread -> `hostChanges = 1, latencyChanges = 1, onAudioThread = 1, allocs = 1`; a latency mismatch entering `processBlock` triggers `hostChanges = 2, latencyChanges = 2, onAudioThread = 1`.
  2. **High — Bypass hard-clips audio above `+3 dBFS`, leaks wet audio during a 50 ms ramp on entry, and pollutes clip meters (`FX/ADI-Clip/Source/Engine.cpp:184, 286-292`, `FX/ADI-Clip/Source/Processor.cpp:146-178`):**
     - `Bank::process()` applies `bounded(p[i], -1.41253757f, 1.41253757f)` (+3 dBFS) *after* `mixer.mixWetSamples(block)` even when `forceBypass || v[bypass] > 0.5f`. *Proving input:* feed `+2.0f` (+6 dBFS) through `processBlockBypassed` for 5120 samples -> steady bypassed output is clamped to `1.412538` instead of `2.000000`, and `clipped` reports `6.02 dB`.
     - Because `Bank::reset()` initializes `DryWetMixer` wet proportion to `v[mix]` (100% when `bypass` parameter is off), entering `processBlockBypassed` ramps over `DryWetMixer`'s 50 ms ramp (`2400` samples @ 48 kHz; sample 255 outputs `1.106659`).
  3. **High — Parameter changes click severely across shell/wrapper controls (`FX/ADI-Clip/Source/Engine.cpp:189-285, 319-331`):**
     - Only 1-band `input`, `output`, `mix`, and `bypass` are smoothed. In 4-band mode `Engine.cpp:232` uses unsmoothed `in` (`inputGain` is ignored); `guard`, `ceiling`, `threshold`, `midSide`, `delta`, `multi`, `solo`, `bandInput`, and `Engine::select()` bank switching step instantaneously.
     - *Smallest proving inputs (48 kHz, 200 Hz sine/cosine):* `guard` `1 -> 0` at `-12 dB` ceiling: **`113.7x`** (`event_dy = 0.52391` vs `baseline_dy = 0.00461`); `ceiling` `0 -> -12 dB`: **`28.6x`**; `input` `0 -> +12 dB` in 4-band mode: **`28.2x`**; `online` OS `2x -> 8x`: **`27.5x`**; `threshold` `0 -> -12 dB`: **`18.2x`**; `multi` `0 -> 1`: **`13.8x`**; `delta` `0 -> 1`: **`10.3x`**; `solo1` `0 -> 1`: **`10.1x`**; `midSide` `0 -> 100%`: **`6.2x`**; `bandInput1` `0 -> +12 dB`: **`5.5x`**.
  4. **Medium — `reset()` leaks `displayTelemetry` RMS history and `prepareToPlay()` / `reset()` ramps `inputGain` from `1.0` (`FX/ADI-Clip/Source/Processor.cpp:105-110`, `FX/ADI-Clip/Source/Engine.cpp:128-131, 305-310`):**
     - `ClipProcessor::reset()` clears audio state cleanly (`audio_peak_leak = 0.0`), but omits `displayTelemetry->reset()`: after 20 loud blocks + `reset()` + 4 silent blocks, `displayTelemetry` still emits `rms = -3.43 dB` instead of `-160 dB`.
     - `Bank::reset()` resets `inputGain`/`outputGain` without `settleGain(v)`: right after `prepareToPlay` with `input = +12 dB` (`3.981x`) and `guard = 0`, `sample[0]` has gain `1.006x` and ramps over 10 ms to `3.981x`.
  5. **Medium — A/B comparison desynchronizes on Undo and `loadPreset` clears Undo history (`FX/ADI-Clip/Source/Processor.cpp:225-232, 313-331`):**
     - `comparison()` records an `"A/B"` undo transaction for parameter values, then flips non-undoable `secondSlot`. *Proving input:* set `input = 6.0`, call `comparison(true)` (slot B = `0.0`), call `undo.undo()` -> `input` returns to `6.0` while `comparisonB()` remains `true`; toggling B->A->B overwrites slot B with `6.0`.
     - `loadPreset()` calls `setStateInformation()` -> `restoreState()` -> `undo.clearUndoHistory()`, erasing Undo history on preset load.
  6. **Low — Linux GCC name collision (`FX/ADI-Clip/Source/Editor.cpp:379,745`):** Unqualified `link` collides with POSIX `::link()`.
- **ADI-Clip Top 3 Measured Output-Identical CPU Savings (wrapper/shell, Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Steady-state bypassed DSP short-circuit (`FX/ADI-Clip/Source/Engine.cpp:180-292`):** Bypassed CPU exceeds active CPU in every mode (`220.4` vs `213.4 ns/smp` 1-band 2x; `670.0` vs `658.3` 1-band 8x; `593.4` vs `581.5` 4-band 2x; **`2187.3` vs `2170.2 ns/smp` (`10.50% RT @48k`)** 4-band 8x). Advancing only a latency-matching delay ring (`1.8 ns/smp` measured) during steady bypass saves **`218–2185 ns/smp` (~99% of bypassed DSP CPU)**.
  2. **Avoid per-sample `juce::dsp::DryWetMixer` delay push/pop when `mix == 100%` (`FX/ADI-Clip/Source/Engine.cpp:184-185, 286`):** `DryWetMixer` costs **`31.0 ns/smp`** (`45.8%` of 1-band 1x total `67.7 ns/smp`; `14.5%` of default 2x `213.4 ns/smp`) even at steady `mix = 100%` (`wet == 1.0`). Replacing it with a bulk ring buffer (updated via `memcpy`) and skipping dry/wet blending at `mix == 100%` saves **`~29 ns/smp`** with bit-identical output.
  3. **Skip `Loudness::process` during bypass (and when editor/target-LUFS is inactive) (`FX/ADI-Clip/Source/Processor.cpp:172`):** `Loudness::process()` runs unconditionally on every block (`8.7 ns/smp`, `12.9%` of 1-band 1x total `67.7 ns/smp`), even during `processBlockBypassed`. Gating it during bypass saves **`8.7 ns/smp`** with zero change to audio output.

---

## 2026-12-08 — Sound-code & Release CPU audit: `arieladi/Audio-Plugins` (`main` at `c2b5f1cc6`) — ADI-Q and ADI-L

Reviewed `arieladi/Audio-Plugins` `main` @ `c2b5f1cc6ff16d1dd9c02c5c14511bae5740c27b` (GCC 13.3.0 Release `-O3` on Linux x86_64; standalone C++ harnesses built and linked directly against `ADIQ` and `ADIL` shared code to prove every finding and measure Release CPU).

### 2a. ADI-Q (`FX/ADI-Q`)
- **Build note:** `ADIQ` builds cleanly in Release on Linux GCC 13.3; `ADIQTests` (`CutAutomationTests.cpp`) fails on GCC 13 because vendored headers (`vector_log.hpp`, `vector_fma.hpp`, `tdf_base.hpp`) omit `#include <cmath>` (Low).
- **Denormals:** Clean (`allFinite=1`, `ratio=1.00x`, `out=0.0` on `1e-310` double subnormals via `juce::ScopedNoDenormals` at `FX/ADI-Q/Source/PluginProcessor.cpp:275`).
- **Static EQ across 44.1–192 kHz and block sizes 1–8192 (changing block sizes after `prepareToPlay(rate, 64)`):** Bit-identical (`maxDiff = 0.00e+00`, all finite).
- **Findings:**
  1. **High — `ADIQAudioProcessor` does not override `reset()`, and `prepare()` / sub-component `reset()` leave DSP state behind (`FX/ADI-Q/Source/PluginProcessor.h:17-24`, `FX/ADI-Q/ThirdParty/ZLEqualizer/source/zlp/controller.cpp:31-121`, `dynamic_base.hpp:29-31`, `dynamic_side_handler.hpp:29-31`, `FX/ADI-Q/Source/DSP/SpectralShelfBank.h:100-105`):**
     - `ADIQAudioProcessor` inherits the no-op `juce::AudioProcessor::reset()`. *Smallest proving input:* 1-sample impulse -> `processor.reset()` -> silence -> Zero-phase FIR leaks `peak_leak = 1.075861` (at sample 7680); Spectral Bell leaks `0.946771`; Minimum high-Q Bell (`Q=15, +18 dB`) leaks `0.011091`.
     - Even `Controller::prepare()` omits resetting `c_agc_gain_linear_`, `histograms_`, and `slow_histograms_`. *Proving input:* `+12 dB` Bell with `total_auto_gain = 1` -> set gain `0 dB` -> `prepareToPlay(48000, 512)` -> quiet `1e-5` sine (below `kMinAGCPower = 1e-12`) outputs gain ratio `0.594667` (`-4.51 dB`) instead of `1.0`.
     - `DynamicBase::reset()` never calls `handler_.reset()`, `DynamicSideHandler::reset()` does not clear `rms_buffer_` / `square_sum_`, and `SpectralShelfBank::reset()` skips inactive levels and shared `dryHistory`/`keyHistory` when `layout == Layout::none`.
  2. **High — Reported latency stays permanently stale on runtime mode/delay/spectral switches without a message pump, and non-realtime-safe calls run on the audio thread (`controller.cpp:179,438,611,813`, `controller.hpp:127`, `FX/ADI-Q/Source/PluginProcessor.cpp:224-230,354-368`):**
     - Initial `prepareToPlay` latencies match impulse measurements across all 15 tested modes (`diff = 0`). However, runtime latency changes rely on `triggerAsyncUpdate()` -> `handleAsyncUpdate()`. *Proving input:* after `prepareToPlay`, switch `filter_structure` Minimum -> Zero without a message pump -> `reported = 0`, `measured = 8192` (`8192`-sample mismatch); switch `spectral_on0` Off -> On -> `reported = 0`, `measured = 2048` (`2048`-sample mismatch).
     - `triggerAsyncUpdate()` acquires JUCE's `InternalMessageQueue` mutex (`CriticalSection`) on the audio thread; `processMidi()` (`PluginProcessor.cpp:365`) calls `parameter->setValueNotifyingHost(normalised)` synchronously on the audio thread (verified `listener fired = 1`).
  3. **High — Block-size-dependent audio output in Dynamic Relative Threshold, Dynamic Learn Threshold, and Auto Gain / AGC (`controller.cpp:686-692,721-735,908-914,938-958`):**
     - All three compute RMS over one host block (`num_samples`) instead of a time-windowed integrator. *Proving input (48 kHz, 100 Hz sine):*
       - Dynamic Relative: `blk=1` -> `-22.480 dB`, `blk=16` -> `-22.083 dB`, `blk=512` -> `-16.976 dB`, `blk=8192` -> `-16.968 dB` (**5.50 dB** error from host block size).
       - AGC (`+12 dB` Bell): `blk=1` -> `-14.794 dB`, `blk=512` -> `-14.914 dB`, `blk=8192` -> `-16.705 dB` (**1.91 dB** error).
  4. **High — Parameter changes that click (up to `61.7x` discontinuity + `1039`-sample hard dropout):**
     - Spectral LowShelf frequency sweep crossing `upperHz` (`FX/ADI-Q/Source/DSP/SpectralDynamics.cpp:968-970`, `SpectralShelfBank.h:133-144`): switches engine (`5120 -> 2048` latency) and calls `engine.reset()` -> **`61.7x` click** (`event_dy = 0.43279` vs `baseline_dy = 0.00701`) + **`1039` samples of hard silence dropout**.
     - `total_phase_flip` 0->1 (`controller.cpp:800-804`): **`14.9x` click** (`0.19507` vs `0.01309`).
     - `total_lookahead` 0->10 ms (`controller.cpp:609`, `integer_delay.hpp:79-95`): hard ring-buffer jump -> **`7.9x` click** (`0.10396` vs `0.01309`).
     - `total_bypass` 0->1 (`controller.cpp:745-748`), band `filter_status0` On->Bypass (`controller.cpp:862-890`), `filter_structure` Min->SVF (`controller.cpp:186-190`): **`5.0x` clicks** (`0.25896` vs `0.05211`).
     - Dynamic EQ freq/Q jump (`dynamic_base.hpp:78-80`, `dynamic_parallel.hpp:56-59` calling `skipSmooth()`): **`4.5x` click** (`0.02716` vs `0.00610` on `Q=8` Bell `200 -> 800 Hz`).
  5. **Medium — Synchronous FFT-bin synthesis on audio thread during sweeps (`controller.cpp:443-505`):** `prepareCorrection()` recomputes full complex spectra every host block in Matched/Mixed/Zero-phase sweeps (`+197.5 ns/smp` spike in Zero-phase).
  6. **Low — Initial fractional slope sentinel mismatch (`FX/ADI-Q/Source/PluginProcessor.h:97` vs `Parameters.h:29`):** `currentFractionalSlopes` initializes to `0.0f` instead of `-1.0f`, skipping `setFractionalSlope(band, 0.0)` when `slope0 = 0.0` before `prepareToPlay`.
- **ADI-Q Top 3 Measured Output-Identical CPU Savings (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Dynamic EQ constant-gain fast path + blocked/SIMD shelf coefficients (`dynamic_base.hpp:133-144`, `tdf.hpp:182-197`):** 8 dynamic LowShelf bands cost **`882.7 ns/smp` (`4.24% RT`)** even below threshold (constant gain, envelope == 0) and **`900.9 ns/smp` (`4.32% RT`)** above threshold, vs 8 static bands **`57.2 ns/smp` (`0.27% RT`)** and 8 dynamic Peak bands **`429.0 ns/smp` (`2.06% RT`)**. Using `TDF::processStereoSection` on constant-gain runs saves **`~825 ns/smp` (~93%)** below threshold; adding blocked shelf coefficients (matching `DynamicPeakCoefficients`) cuts active dynamic shelf cost by ~50–70%.
  2. **Zero-phase `StereoFIRProcessor` idle-FFT bypass & hop-boundary `prepareCorrection()` deferral (`stereo_fir_processor.hpp:201-215`, `controller.cpp:443-505`):** Zero-phase with 0 active static bands (`correction_mask_ == 0`) costs **`58.1 ns/smp`** vs Minimum idle **`5.8 ns/smp`** (4 full 8192–32768-pt FFTs/hop for identity; pure delay ring saves **`~52 ns/smp`, ~90%**). During 1-band sweeps (`313.2` vs `115.7 ns/smp` static = **`+197.5 ns/smp`**), deferring `prepareCorrection()` to hop boundaries (`count_ + num_samples >= hop_size_`) is bit-identical and cuts sweep overhead **4x–32x**.
  3. **Steady-state bypassed DSP short-circuit (`controller.cpp:624-748`, `SpectralDynamics.cpp:1037-1064`):** Bypassed CPU equals or exceeds active CPU (`66.2` vs `57.2 ns/smp` static Minimum, `63.1` vs `56.7 ns/smp` Spectral Bell, **`876.6` vs `900.9 ns/smp`** 8-band dynamic LowShelf) because all filters, dynamics, and FFTs still execute before discarding output. Keeping only latency-matching delay rings in steady bypass saves **`60–870 ns/smp` (90–99% of bypassed CPU)** with bit-identical output. *(Also notable: `Parallel::processParallel` [`parallel.hpp:102-108`] stays in per-sample `updateCoeffs()` after 1-ms smoothing ends, costing `284.2 ns/smp` at `blk=8192`.)*

### 2b. ADI-L (`FX/ADI-L`)
- **Build & test note:** On Linux GCC 13.3, compilation fails without a shim on unguarded MSVC `__declspec(noinline)` (`FX/ADI-L/Source/Dsp/ClearUnpairedEnvelope.h:56`, `EnvelopePrimitives.h:419,535`), and `ADILFoundationTests` fails in `FX/ADI-L/Tests/VectorMathTests.cpp:12` (`std::bit_cast<float>` on 8-byte LP64 `std::mt19937::result_type`) (both Low). With a compiler-flag compatibility shim for `__declspec(noinline)`, `ADIL`, `ADILDisplayHistoryTests`, and `ADILWorkflowTests` all built and passed 100%.
- **Denormals:** Clean (`normal = 52647 us`, `subnormal(1e-38f) = 52458 us`, `ratio = 1.00x`, `finite = 1`, via `juce::ScopedNoDenormals` at `FX/ADI-L/Source/PluginProcessor.cpp:145`).
- **Sample rates (44.1–192 kHz) & block sizes (1–8192, changing after `prepareToPlay(rate, 64)`):** All outputs finite; `Modern 2x+TP` variable `1..8192` vs fixed `512` is bit-identical (`maxDiff = 0.00e+00`) at 44.1/48 kHz and within `1.19e-7..3.46e-6` (`~-109 dB`) at 88.2–192 kHz.
- **Reported vs real latency (initial `prepareToPlay`):** Exact `diff = 0` across the entire tested matrix (all 8 styles × 1x/4x/8x/16x/32x × TP off/on × 44.1–192 kHz; e.g., Modern 48k 8x/16x/32x+TP = `3140 / 3141 / 3142`).
- **Findings:**
  1. **High — `output` (`outputGainDb`) clicks severely in all modes (`FX/ADI-L/Source/Dsp/ProcessingChain.h:250-269`):** `ramps[1]` ramps `outputGainDb - 0.001f` for `compensationGains`, but `control.outputGain`, `control.unityGain`, and `control.ditherCeiling` read raw un-ramped `settings.outputGainDb`, stepping the post-limiter ceiling and Unity gain instantaneously at frame 0. *Smallest proving input (48 kHz, 200 Hz sine @ 0.5 peak):*
     - `output` `0 -> -6 dB` while limiting (`+12 dB` gain): **`8.6x` click** (`event_dy = 0.22513` vs `baseline_dy = 0.02619`).
     - `output` `0 -> -6 dB` in Unity mode (`+6 dB` gain): **`10.6x` click** (`0.13854` vs `0.01309`).
     - `output` `0 -> -12 dB` without limiting (`0 dB` gain): **`8.5x` click** (`0.11150` vs `0.01309`).
     *(All other tested parameters — `gain`, `bypass`, `audition`, `lookahead`, `unity`, `dcRemoval`, `sidechain`, `transientLink`, `releaseLink`, `dither` — are cleanly smoothed: `0.9x–1.5x`.)*
  2. **High — Heavy heap allocation, thread spawn, and synchronous host listener callbacks inside `processBlock` (`FX/ADI-L/Source/PluginProcessor.cpp:87-120,142,176`):**
     - `ADILAudioProcessor::process()` calls `updateProcessingMode()` inside `processBlock`. Toggling `exportOversampling` ON while `isNonRealtime() == true` synchronously invokes `exportEngine.prepare(...)` inside `processBlock`: live proof **`366` allocations totaling `12,997,964` bytes (~13.0 MB)**, plus spawning a worker `std::thread` and calling `setLatencySamples`.
     - MIDI CC dispatch (`PluginProcessor.cpp:176`) calls `ranged[...]->setValueNotifyingHost(change.normalised)` synchronously on the audio thread (verified on a dedicated audio thread: `listener calls = 2`, `firedOnAudioThread = 1`). *(Steady-state realtime `processBlock` allocates `0 bytes`.)*
  3. **High — Latency-changing switches stall indefinitely and run two limiter engines forever without a message-thread timer pump (`FX/ADI-L/Source/PluginProcessor.cpp:146-147,199-207`, `FX/ADI-L/Source/DspEngine.cpp:450-460`):**
     - When `processBlock` runs on a non-message thread without JUCE's message-thread `timerCallback()` firing, `latencyAcknowledged` is never updated, `canFade` stays `false`, the reported latency never updates, and both `active` and `replacement` engines process every block forever (~2x CPU). *Proving input:* `1x -> 4x` oversampling on a worker audio thread over 50 blocks (250 ms) -> `latency = 496 -> 496`, `activeOS = 1`.
  4. **Medium — Bypassed audio pumps the limiter release envelope (`FX/ADI-L/Source/Dsp/ProcessingChain.h:272-495`):** Because `processBlockBypassed` runs the full limiter and discards `sample` at line 490, loud audio during bypass leaks into post-unbypass gain reduction. *Proving input:* Modern, `+18 dB` gain, `2000 ms` release, 30 bypassed blocks of `0.9`, then unbypass onto `0.01` -> quiet output is ducked to `0.01289` vs unattenuated `0.07943` (**`ratio = 0.162`, `-15.8 dB` leakage**).
  5. **Medium — Meter and dither state survive `reset()` / `Dither::configure()` (`FX/ADI-L/Source/DspEngine.cpp:377-387`, `FX/ADI-L/Source/Dsp/Dither.h:32-55`):**
     - Audio chain `reset()` is completely clean (`peak_leak = 0.00000000`), but `DspEngine::reset()` does not clear `loudness`, `truePeak` FIR history, or peak/RMS holds (`outPeak = -1.94 -> -2.25 dB`, `rms = -5.52 -> -5.67 dB`, `intLUFS = -1.97 -> -1.97` after `reset()` + silent block).
     - `Dither::reset()` does not reset PRNG seed (`maxDiff = 0.00018311` across `reset()`), and `Dither::configure()` does not clear `state.errors` on Off->On or noise-shape change (`maxDiff = 1.526e-4`, **`5.0 LSB`** at 16-bit).
- **ADI-L Top 3 Measured Output-Identical CPU Savings (Release `-O3` @ 48 kHz, 512-smp blocks):**
  1. **Steady-state bypassed DSP short-circuit (`FX/ADI-L/Source/Dsp/ProcessingChain.h:272-495`):** Steady-state bypassed Modern burns **`619.9 / 2082.9 / 3937.2 ns/smp` (`2.98% / 10.00% / 18.90% RT @48k`)** in the full processor (`441.6 / 1784.3 / 3520.1 ns/smp` in `ProcessingChain` alone) vs **`2.4 ns/smp`** for `dryDelays` alone. Short-circuiting steady bypass (`bypassMix == 1.0f`, ramp idle) to advance only `dryDelays` saves **`~439 / ~1782 / ~3518 ns/smp` (~99.5% of bypassed DSP CPU)** with identical bypassed output (and fixes finding #4).
  2. **Half-band symmetric FIR decimation in `Multirate::downsample` + enabling existing AVX1 kernels on GCC/Clang x86_64 (`FX/ADI-L/Source/Dsp/Multirate.h:183-229,378`, `MultirateAvx.cpp`, `CMakeLists.txt:23-36`, `MultirateDispatch.cpp:16`):**
     - `Multirate::design` produces a half-band FIR filter where every non-center even tap is mathematically zero (34 of 69 taps at 48 kHz stage 1 have `|tap| <= 1.92e-17`), yet `Multirate::downsample` convolves all 69 taps without half-band sparsity or symmetry — making decimation **65–70% of `Multirate` CPU** (`28.0 / 48.2 / 109.5 / ~550 ns/smp` at 2x / 4x / 8x / 32x stereo). Using odd taps + center tap with symmetric folding cuts decimation **2.30x** (`13.29 -> 5.79 ns/smp/ch`, `-56%`), saving **`~27 / ~62 / ~310 ns/smp`** at 4x / 8x / 32x (`maxDiff = 2.38e-7`, 1 float32 ULP; exact if even taps are zeroed in `design()`).
     - `MultirateAvx.cpp` already implements half-band symmetric AVX1 `upAvx`/`downAvx` kernels that `Multirate.h` never calls (`selectKernels()` is only invoked by `Tests/MultirateTests.cpp`), and `CMakeLists.txt:23` restricts `ADILMultirateAvx` (`StereoDynamicsAvx.cpp` + `MultirateAvx.cpp`) to `MSVC AND ADIL_TARGET_X64`; enabling `StereoDynamicsAvx.cpp` on GCC x86_64 saved **`71.1 ns/smp` at Modern 4x (`1890.7 -> 1819.6`), `140.9 ns/smp` at Modern 8x (`3841.9 -> 3701.0`), and `13.9 ns/smp` in `TruePeakDetector` (`85.9 -> 72.0`)** with bit-identical output (checksum `-10477.532605946064`).
  3. **Skip discarded metering work in `DspEngine::meterOutput` when `meterPause == true` (`FX/ADI-L/Source/DspEngine.cpp:524-562`):** `meterOutput` runs both `truePeak.process` (**`85.9–105.5 ns/smp`**, ~16.5% of total Modern 1x CPU) and `loudness.process` (**`22.5 ns/smp`**) before `if (paused) return;` at line 532, discarding the true-peak output. Guarding `truePeak.process` (resetting on unpause, matching `peakWasEnabled`) and `loudness.process` when `paused` saves **`~108 ns/smp` (`0.52% RT @48k`, ~18% of Modern 1x CPU)** with zero change to audio or paused meters. *(Also notable in active `processModern` [`StylePrograms.h:145-146`]: `peak_hold_4` duplicates `peak_hold_1` identically — reusing `peak_hold_1` saves `6.9 * factor` = **`27.6 / 55.2 / 220.8 ns/smp`** at 4x / 8x / 32x with bit-identical output.)*

---

## 2026-12-08 — Pre-landing reviews: PR #881 (`basics/link-expiry-test` at `f72653117`), PR #882 (`basics/operator-new-sweep` at `3057c89aa`), and `basics/automation-live-chain` at `e12c75af6`

Reviewed against `origin/main` `f3c8a077` (Clang 18.1.3 RelWithDebInfo ASan+UBSan+LSan `-DADI_WERROR=ON` and GCC 13.3.0 Debug `-D_GLIBCXX_ASSERTIONS -DADI_WERROR=ON`).

### 1a. PR #881 — `basics/link-expiry-test` (`f7265311721bd512bba01511f1a4da3a14ccc032`)
- **Verdict: LAND**
- **What ran:** `adi_link_playback_tests` built and passed under Clang 18 ASan+UBSan+LSan (`190 checks, 0 failures`) and GCC 13.3 hardened Debug (5/5 runs).
- **Checks:** `Session::externalTempoCandidateForTest()` (`adi_daw/src/adi/engine/session.cpp:3356-3361`) is read-only `const noexcept`; its `work.done.load(std::memory_order_acquire)` pairs with the worker's `active->done.store(true, std::memory_order_release)` (`session.cpp:450`) and short-circuits `done && work.error.empty()` before reading `work.error`. `LinkPlayback::prepare` (`link_playback.cpp:282-288`) retires via `cancelExternalTempo` before `fresh()`, so dropping that call fails `!externalTempoCandidateForTest()`.
- **Findings:**
  - **Low:** `adi_daw/tests/test_link_playback.cpp:1100,1172-1176` — `expire = (end != End::Replace)` causes `End::ExpireReady` to fall through into `if (expire)` and invoke `playback.prepare` a second time on the already-retired expired packet. Smallest input: the `End::ExpireReady` branch itself. Benign/idempotent.

### 1b. PR #882 — `basics/operator-new-sweep` (`3057c89aae302cffaa375347be5316b6a89c40a4`, merged cleanly with `origin/main` `f3c8a077`)
- **Verdict: LAND**
- **Static audit across all 96 changed test files (0 product files):**
  - 0 lost `check(...)` calls across all 96/96 files.
  - 0 altered counting hooks: every `countReplacedNew()` and `countReplacedDelete(void* p)` preserves the original counting predicates (including `if (p && ...)` null checks) verbatim.
  - `adi_daw/tests/replace_operator_new.hpp` covers all 20 C++17/20 global replaceable forms (8 allocating: plain, array, nothrow, array-nothrow, aligned, aligned-array, aligned-nothrow, aligned-array-nothrow; 12 deallocating: plain, array, sized, sized-array, nothrow, nothrow-array, aligned, aligned-array, aligned-sized, aligned-sized-array, aligned-nothrow, aligned-nothrow-array).
  - Remaining manual-operator files: 19 documented in PR #882 (queued for follow-up), plus `tests/test_launch_midi.cpp` (already swept on `main`) and `tools/measure_edit_placement.cpp` (opt-in 10-form benchmark).
- **What ran (Clang 18 ASan+UBSan+LSan `-DADI_WERROR=ON`):**
  - `adi_replace_operator_new_tests`: PASS (`39 checks, 0 failures`).
  - `adi_daw/tools/run_sanitizers.sh`: **30/30 PASS** (18.86 s, including 20 swept Pd suites).
  - All 95 headless swapped suites: **95/95 PASS** under ASan+UBSan+`alloc_dealloc_mismatch=1` (`92/95` also passed LSan; `adi_sample_preview_tests` [26 checks], `adi_progressive_decode_tests` [122 checks], and `adi_aac_import_tests` [39 checks] pass ASan+UBSan+`alloc_dealloc_mismatch=1` with 0 failures and fail LSan only on pre-existing system `dlopen(libavcodec)` allocations outside the sanitizer leg).
  - 96th swapped file (`adi_daw/tests/test_mix_clip.cpp`) requires `ADI_WITH_JUCE=ON` (`juce_dsp`); verified statically.
- **Findings:** None blocking landing.

### 1c. Branch `basics/automation-live-chain` (`e12c75af66c67d5e76f340186a32ae51875bd07a`, 21 commits ahead of `origin/main`)
- **Verdict: LAND AFTER FIXES** (note: the branch's own log `adi_daw/collab/basics/export-page.md` also records it as still mid-fix and not yet PR-requested).
- **What ran (Clang 18 ASan+UBSan+LSan `-DADI_WERROR=ON`):**
  - 10 headless automation suites (`adi_curves_tests`, `adi_automation_tests`, `adi_automation_edits_tests`, `adi_automation_splice_tests`, `adi_automation_splice_store_tests`, `adi_clip_envelopes_tests`, `adi_ui_window_state_tests`, `adi_automation_shapes_tests`, `adi_automation_range_undo_tests`, `adi_send_automation_tests`): **10/10 PASS**. `adi_ui_shell_tests` requires `ADI_WITH_JUCE=ON` and was not built here.
  - Live scratch reproducer verified Save & Reopen + Undo & Redo on a variable-tempo ramp (60->180 BPM) with a fader-scale trimmed Exp slice: clean round-trip (`problems=0`, engine vs `followedLane` max diff `0.00172 dB` from integer sample quantization; post-reopen Undo restores `ranges=0`, Redo restores `ranges=2`).
- **Findings (fixes required before landing):**
  1. **Medium — `adi_daw/src/adi/automation_clipboard.cpp:474-483` (`prepareAutomationTransform`):** Dragging a fader lane's transform handle down to the bottom edge (`height <= 0`, `faderHeights = true`) for a point starting above the foot calls `engine::faderHeightValue(0.0, top)` and stores `-70.0 dB` instead of silence (`-150.0 dB`), violating `SPEC.md` §6.3.3 ("A point written at the stop stores silence (−150 dB, §6.9)"). *Smallest proving input (verified live):* Volume lane (`min_value=-150`, `max_value=6`) with two points `(0, 0 dB)` and `(4*Q, 0 dB)`, transformed with `AutomationValueTransform{-70, 6, 0, 0, 0, 0, true}` -> stores `-70.0 dB` at both knots and the engine plays `-70.0 dB` instead of silence.
  2. **Medium — `adi_daw/src/juce/ui_arrangement.cpp:6843-6844, 6895-6896, 6916-6922` (`insertAutomationShape`):** On a fader lane (`target.footIsSilence == true`, `target.minimum == -70.0`, `lane->minValue == -150.0`), `low` clamps to `-70.0` and `insertAutomationShape` writes `low` directly without `writtenAutomationValue`, so every Square/Triangle/Sawtooth/Inverse Sawtooth/Sine/Ramp trough at the foot stores `-70.0 dB` instead of silence `-150.0 dB` (violating `SPEC.md` §6.3.3). *Smallest proving input:* Insert Square shape onto a track Volume lane over `[0, 4*Q]` -> troughs store `-70.0 dB`.
  3. **Medium — `adi_daw/src/juce/ui_arrangement.cpp:11218-11229` (`mouseDoubleClick` on an automation segment):** Click 2's `mouseDown` clears `chosenPoint_` and `keyboardAutomationLane_` (`ui_arrangement.cpp:9950-9955`), and `mouseDoubleClick` commits `addAutomationPoint` and returns without selecting the inserted breakpoint, focusing the lane, or calling `showAutomationValue`. Immediately after double-clicking a segment, `automationEditingLane()` becomes empty, the edited lane dims to `automationInactive`, its beat-ruler ticks disappear, and Delete/Arrow keys do nothing. *Smallest proving input:* double-click the interior of a two-point segment in Automation Mode with no modifiers.
  4. **Medium — `adi_daw/src/juce/ui_arrangement.cpp:6568` (`paintReplacement`):** Hardcodes `g.setColour(look::record)` instead of `envelopeColour` (open item F8 in the branch log), flashing inactive lanes' replacement drafts bright red during a multi-track drag. *Smallest proving input:* select two lanes in Automation Mode and drag a range vertically; the inactive lane's draft renders in `look::record`.
  5. **Medium — `adi_daw/src/juce/ui_arrangement.cpp:7350` (`paintAutomationTransform`):** Hardcodes `paintHandle(handles[i], false)` instead of `hovered == handle` (open item F7 in the branch log), dropping hover feedback on all 8 transform handles. *Smallest proving input:* make a time selection in Automation Mode and hover over any transform handle.
  6. **Low — `adi_daw/src/adi/automation_clipboard.cpp:533-562` (`from == to` slice refit in `prepareAutomationTransform`):** Unlike the `from != to` branch (`578-581`), the `from == to` branch does not bound-check `sourceFirst`/`sourceLast` against `[minimum, maximum]`. *Smallest proving input (verified live):* Volume lane with points `(0, -80 dB, Exp t=0.5)` and `(2*Q, -150 dB)` carrying slice `[0, 0.5]` transformed with `faderHeights = true`, `top = 0.5` -> writes `source_last = -543.639` (`< min_value -150`) into `automation_segment_ranges`. Accepted on reopen (`checkProject` 0 errors, `AutomationProgram` 0 problems), but inconsistent with the `from != to` bounds check.

---

## 2026-12-06 — Pre-landing adversarial review (read-only): DF-E117 (`basics/kiro-df-e117`, head `240c28221`) against `origin/main` `66032743c`

*Reviewed range (read-only on product/test code; live probe built in scratch dir):*
- **Branch:** `origin/basics/kiro-df-e117`, head `240c282213af92d96a33f0f42f82cd1c91ceeeeb` (`240c28221`), 2 commits on merge-base `cc3129848`:
  - `7a57c6022` — `DF-E117 Prove Warp cache reuse with analysis and PCM readiness events` (`warp_onset_cache.hpp`, `test_warp_playback.cpp`)
  - `240c28221` — `DF-E117 Wait for Link tempo page readiness before publishing` (`clip_playback.hpp/.cpp`, `link_playback.hpp/.cpp`, `session.cpp`, `test_link_playback.cpp`)
  - 8 files changed (`+170 / -43`); clean `git merge-tree` against `origin/main` `66032743ccd5e0a41b75b1d76ec14059f28924cc` (`66032743c`, tree `c25a60aba`); zero commits in `cc3129848..66032743c` touch these 8 files.

**Plain verdict: NOT safe to land as-is.** The core diagnosis of both #854 and #857 is right, the audio thread remains completely lock-free/allocation-free/wait-free, and `adi_link_playback_tests` jumped from **0/1 (100% fail on run #1 on `main` in both hardened and ASan+UBSan)** to **50/50 PASS** in both hardened and ASan+UBSan under load. **However, two High findings block landing:**
1. **`adi_warp_playback_tests` STILL fails under GCC ASan+UBSan parallel load** (failed on run #12 of `ctest`: `FAIL prime warped project`, `105 checks, 1 failures`) because `Fixture::render` (`tests/test_warp_playback.cpp:76`) still has a tight `5 s` `prime()` timeout (and `sharedBeatsOnsets` at `:266` has `10 s`; `test_link_playback.cpp:1085` `peers()` has `8 s`).
2. **Raising `Session::rebuild()`'s priming deadline to `30 s` while removing `maximumAge` from `LinkPlayback::prepare()`'s `guard` and suppressing audio-thread `maximumAge` re-issue (`session.cpp:2029, 2083-2092`; `link_playback.cpp:106, 248-255`)** introduces an up-to-30 s synchronous owner/UI stall plus retroactive tempo-map beat jumps (up to ±10 beats) and missed first beat(s) if a streaming source or drive stalls during live Link playback.

Three additional Medium/Low items should be fixed alongside: (3) `stillCurrent()`'s `100 ms` initial throttle delaying cancellation of superseded Link packets during peer tempo sweeps, (4) live-proven unretired drift-correction packet when phase error returns `<= 2` frames at constant peer tempo, and (5) minor memory-ordering / test-coverage / header-hook hygiene.

---

### 1. Findings by severity

| # | Severity | Area | Defect | File and line (`240c28221`) | What happens & how shown |
|---|---|---|---|---|---|
| **1** | **High** | Tests (DF-C13) | **`Fixture::render` in `test_warp_playback.cpp` retains a `5 s` `prime()` timeout and FAILED LIVE under GCC ASan+UBSan parallel load.** | `adi_daw/tests/test_warp_playback.cpp:76` (also `:266` `10 s`, `test_link_playback.cpp:1085` `8 s`) | `240c28221` raised `Project::prime` in `test_link_playback.cpp:263` from `10 s` to `30 s`, and `7a57c6022` fixed `longWarpResponse`, **but `Fixture::render` (`:76`) still throws on `!session.clips()->prime(std::chrono::seconds(5))`**. **Live reproduction on `240c28221`:** on run #12 of `adi_warp_playback_tests` under GCC 13.3.0 ASan+UBSan parallel load (`ctest` + sibling suites), `adi_warp_playback_tests` failed at `132.85 s` with `FAIL prime warped project` (`105 checks, 1 failures`, during `compressedPitchAndRecordingWarp`), even though `longWarpResponse` itself passed (`cold 68.00/4020.28 ms`). `sharedBeatsOnsets` (`:266`, `10 s` polling loop) and `peers()` (`test_link_playback.cpp:1085`, `8 s` polling loop, `--peers` only) also remain tight for slow/sanitized runners. Bump `Fixture::render` (and `sharedBeatsOnsets` / `peers()`) to a generous deadlock guard (e.g. `30 s`–`60 s`, matching `hearWarpHead` at `:114`). |
| **2** | **High** | Behaviour (live Link) | **30 s owner-thread stall and dropped `maximumAge` guard allow multi-second retroactive tempo-map jumps and missed first beats on slow media.** | `adi_daw/src/adi/engine/session.cpp:2029, 2083-2092, 3182-3206`; `adi_daw/src/adi/engine/link_playback.cpp:106, 210-227, 248-255` | Replacing `main`'s `100 ms × 8` `releaseAll()` loop with one kept request fixes the #854 thrashing (`Link complex` takes `~650 ms` hardened / `~1.9 s` ASan+UBSan solo). **However**, `240c28221` raises `Session::rebuild()`'s deadline to `30 s` (`session.cpp:2029`), removes the `2 s` `maximumAge` wall-clock check from `LinkPlayback::prepare()`'s `guard` (`link_playback.cpp:253-255`), and suppresses `maximumAge` re-issue on the audio thread while `ownerPreparing` is true (`:106`). If a streaming source stalls > 2 s (slow external/network drive or heavy multi-clip R3/Beats warm-up) during live Link playback: **(a)** the owner/UI thread blocks synchronously up to `30 s` (previously capped at `800 ms`/`2 s`); **(b)** `setExternalTempoAt` (`session.cpp:3182-3206`) inserts the new BPM at `packet.boundaryTick` captured at `T0` while playback kept rolling at the old tempo — publishing `140 BPM` back at `T0` after `4–30 s` instantaneously jumps `block.beatAtSample(transport.position())` forward by `+1.33` to `+10` beats (skipping audio/MIDI), or backward on a slowdown (`140 → 120 BPM` replaying the last `2–10` beats); **(c)** on queued Link Start (`pendingStart_`, `link_playback.cpp:210-227`), overrunning `launchMicros_` projects `startTick` forward (skipping the first beat(s)) and if `lateSeconds` exceeds primed lookahead, `sourcesReady()` returns `false` and triggers a second `request(target, true)`, delaying start further. Keep the single-request wait, but bound live external-tempo freshness separately from `30 s` synthetic-clock test deadlock guards (and/or re-anchor `boundaryTick` when a non-reset preparation lags). |
| **3** | **Medium** | Behaviour (tempo sweep) | **`stillCurrent()` throttles `externalPublishGuard_` to `100 ms` and starts `nextGuardCheck = now + 100ms`, delaying cancellation of superseded Link packets.** | `adi_daw/src/adi/engine/session.cpp:2030, 2040-2054` | `nextGuardCheck` is initialized `100 ms` in the future (`:2030`). Even when a Link packet is already superseded before `prime()` begins, `stillCurrent()` does not evaluate `externalPublishGuard_` for `100 ms`; during a smooth Link peer tempo sweep (`120 → 125 → 130 → 140`), each superseded in-flight preparation burns up to `100 ms` of owner/worker time before aborting (stale publication is still prevented by the final guard at `:2127`, so the effect is added tempo-change latency). Because `LinkPlayback`'s `guard` is a single lock-free atomic load (`requested_.load(acquire) == packet.serial`), splitting cheap cancellation guards from heavy Scene file-audit guards (or starting `nextGuardCheck = now`) eliminates the `100 ms` lag per superseded step. |
| **4** | **Low/Medium** | Behaviour (drift revert) | **`LinkPlayback::consume()` does not retire an in-flight drift-correction packet when phase error returns `<= 2` frames at constant peer tempo.** | `adi_daw/src/adi/engine/link_playback.cpp:90-93, 167-174` | `240c28221` added `reverted = changedIntent(target, pendingStart_)` in the `clockReady` branch (`:168`) to cancel packets superseded by a revert. Because `changedIntent` checks `pendingLinkTempo_ != frame.tempo` (`:91`) instead of `!equalTempo(pending_.tempo, target)`, a drift-correction request (`frame.tempo == 120`, `pending_.tempo == 120.0125`) followed by phase convergence (`phaseErrorFrames == 0`, `target == 120.0`, `clockReady == true`) evaluates `reverted == false`, leaving `requested_` unincremented and `pending_` active. **Live proof (`probe_e117` linked against `build-e117-hardened`):** callback 2 (`+10` frames drift) emits `driftReq=1 driftTempo=120.0125`; callback 3 (`0.00` frames error) sets `backWaiting=0`; owner `prepare()` then returns `staleDriftAccepted=1` and sets `appliedBpm=120.0125`. Fix at `:168`: `changedIntent(target, pendingStart_) \|\| !equalTempo(pending_.tempo, target)` (which still avoids falsely cancelling a just-published packet whose `pending_.tempo == target` before `:259` stores `prepared_`). |
| **5** | **Low** | Concurrency / Hygiene / Tests | **(a) Dekker store-load ordering on `preparing_`/`requested_`; (b) missing unit tests for `preparing_` and `stillCurrent`; (c) unconditional test hook in production header.** | `link_playback.cpp:98, 114, 248, 254`; `test_link_playback.cpp:387-393`; `warp_onset_cache.hpp:45-46, 123-124, 194-197` | **(a)** Owner writes `preparing_.store(release)` then reads `requested_.load(acquire)`; audio reads `preparing_.load(acquire)` then does `requested_.fetch_add(1, acq_rel)`. Without `seq_cst`, store-load reordering is allowed — harmless for correctness (final guard at `session.cpp:2127` blocks stale publish), at worst wasting up to `100 ms` before `stillCurrent()` notices. **(b)** `test_link_playback.cpp` tests `reverted` (`:387-393`), but adds no test proving `preparing_` suppresses `maximumAge` re-issue or that `stillCurrent` aborts `primeAt` mid-wait. **(c)** `setWarpOnsetAnalysisHookForTest` and its global `std::mutex` live unconditionally in production header `warp_onset_cache.hpp` (safe on static destruction order — `cache` is function-local static inside `requestWarpOnsets`, destroyed before namespace-scope inline globals — and worker-only, ~20 ns uncontended lock once per cold Beats clip; minor hygiene note). |

---

### 2. Direct answers to the four checks

1. **Behaviour & audio thread:**
   - **Audio thread safety: CLEAN.** Zero locks, zero allocations, and zero waits are added on the audio thread. `link_playback.cpp:98, 168-170` only use lock-free `std::atomic<std::uint64_t>` (`static_assert(is_always_lock_free)` at `:43`), verified at runtime by `Audit` + `-Wl,--wrap=pthread_mutex_lock/trylock` in `adi_link_playback_tests`. `warp_onset_cache.hpp:123-124` runs exclusively on `WarpOnsetCache`'s background `std::jthread` (`requestWarpOnsets` rejects `audio::onAudioThread`). `clip_playback.cpp:2823` and `session.cpp` are owner-thread only.
   - **Song open:** No stall. `primeExternalAt_` is `std::nullopt` on normal `Session::load()`, and `warpOnsetAnalysisHook` is empty in production.
   - **User-visible / audible impact:** On fast local media and normal Link tempo steps, behaviour improves (no more dropped R3 tempo transitions). On slow/stalled media or smooth Link peer tempo sweeps, **Findings #2, #3, and #4** can cause an up-to-30 s owner stall, retroactive beat jumps, missed first beat(s), `100 ms` sweep lag, or an unneeded drift adjustment.
2. **The tests (DF-C13):**
   - `longWarpResponse` (`test_warp_playback.cpp:158-238`) now counts Beats onset analysis events (`BeatsOnsetAnalysisProbe`: proves cold `load()` returns before onset analysis finishes via a `30 s`-guarded gate, and proves rename and reopen reuse cached analysis with `analysis.count() == 1` and bit-identical stretched PCM; `waitForWarp(cancelled)` at `:214` is race-free because `clip_playback.cpp:2723` checks `stop.stop_requested()` first). `warpedLoopFollowsPeerTempo` (`test_link_playback.cpp:470-518`) verifies `published`, `externalTempoBpm == target`, and `instrument->last.bpm == target` on the unprimed handoff callback with no wall-clock pass/fail check.
   - **Remaining tight time limits:** `test_warp_playback.cpp:76` (`5 s`, **live-failed** — Finding #1), `test_warp_playback.cpp:266` (`10 s`), `test_link_playback.cpp:1085` (`8 s`, `--peers` only).
3. **Reproduce & A/B comparison (Ubuntu 24.04, 2 vCPUs / 8 GB RAM, CMake `3.28.3`, Ninja):**
   - **Compilers & static checks:**
     - **GCC `13.3.0`** (`g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0`) `-DADI_WERROR=ON` Debug:
       - Hardened libstdc++ (`-D_GLIBCXX_ASSERTIONS`): all 5 targets built cleanly with **0 warnings**.
       - ASan+UBSan (`-fsanitize=address,undefined -fno-omit-frame-pointer`): all 8 DF-E117 files and all 4 test targets built cleanly with **0 warnings** under `-Werror`. *(Side note: unrelated pre-existing `adi_daw/src/adi/library/sample_analysis.cpp:86` hits a GCC 13 `-fsanitize=undefined` `-Werror=sign-conversion` warning on `(value >> (n * 8)) & 255u` for `uint8_t`/`uint16_t`; CI's ASan leg uses `-fsanitize=address` without UBSan or `-DADI_WERROR=ON`. Relaxed `-Wno-error=sign-conversion` for that single unrelated object in the scratch build dir only so all DF-E117 files stayed under strict `-Werror`.)*
     - **Clang `18.1.3`** (`Ubuntu clang version 18.1.3 (1ubuntu1)`): `-std=c++20 -D_GLIBCXX_ASSERTIONS -Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wshadow -Wno-unused-parameter -Werror -fsyntax-only` on all 5 modified `.cpp` files — **5/5 clean, 0 warnings**.
     - **Python validators:** **6/6 PASSED** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
   - **Stress matrix (`ctest --repeat until-fail:... -j8` with continuous background `adi_session_tests` + `adi_session_warp_integration_tests` load; ASan+UBSan run with `ASAN_OPTIONS=detect_leaks=0:alloc_dealloc_mismatch=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`):**

| Target | Build | Mode | `adi_link_playback_tests` | `adi_warp_playback_tests` | Notes |
|---|---|---|---|---|---|
| **`basics/kiro-df-e117` (`240c28221`)** | GCC 13.3.0 hardened (`-D_GLIBCXX_ASSERTIONS`) | Solo | **1/1 PASS** (`16.69 s`, `162/0`, `Link complex` owner `649.86 ms`) | **1/1 PASS** (`45.44 s`, `181/0`, cold/ren/reop `8.0/948.3`, `19.8/23.1`, `28.0/32.0 ms`) | 0 warnings |
| **`basics/kiro-df-e117` (`240c28221`)** | GCC 13.3.0 hardened (`-D_GLIBCXX_ASSERTIONS`) | Parallel load (`10+8+8+8+8+8`) | **50/50 PASS** (`19.4–30.2 s`) | **50/50 PASS** (`43.6–84.6 s`) | 0 failures across 100 load runs |
| **`basics/kiro-df-e117` (`240c28221`)** | GCC 13.3.0 ASan+UBSan | Solo | **1/1 PASS** (`35.35 s`, `162/0`, `Link complex` owner `1900.80 ms`) | **1/1 PASS** (`118.02 s`, `181/0`, cold/ren/reop `32.0/2428.2`, `52.0/68.0`, `67.1/88.3 ms`) | 0 ASan/UBSan errors |
| **`basics/kiro-df-e117` (`240c28221`)** | GCC 13.3.0 ASan+UBSan | Parallel load | **50/50 PASS** (`39–83 s`) | **FAILED on run #12** (`11` pass + `1` fail in `ctest`, plus `2` extra pass = `13/14`, `123–247 s`) | **Finding #1:** `FAIL prime warped project` (`105 checks, 1 failures`, `132.85 s`) at `test_warp_playback.cpp:76` (`5 s` timeout); `longWarpResponse` passed (`cold 68.00/4020.28 ms`) |
| **`origin/main` (`66032743c`)** | GCC 13.3.0 hardened (`-D_GLIBCXX_ASSERTIONS`) | Parallel load | **FAILED on run #1** (`24.67 s`, `owner 903.20 ms`, `157 checks, 3 failures`) | **8/8 PASS** (`44.6–51.1 s`) | Exact #854 3-check reproduction (`peer change publishes...`, `Link Warp playback advances...`, `warped repeats follow...`) |
| **`origin/main` (`66032743c`)** | GCC 13.3.0 ASan+UBSan | Parallel load | **FAILED on run #1** (`55.89 s`, `owner 2860.70 ms`, `157 checks, 3 failures`) | **9/9 PASS** (`120–186 s`, `3 + 6`) | Exact #854 3-check reproduction; steady load slows both `cold` and `reopen` together so `reopenReady < coldReady / 2` needs a burst specifically during `reopen` |

4. **Anything else:** Clean merge onto `origin/main` (`66032743c`), no unrequested file touches, and `sample_analysis.cpp:86` flagged as an unrelated pre-existing GCC 13 UBSan `-Wsign-conversion` warning.

---

## 2026-12-05 — Post-landing adversarial review (read-only): PR #870 (`b4612dd88`, Mac test of 4 December) against base `c457ea84e`

*Reviewed range (read-only on code; live geometry probe built in scratch dir with zero edits to product/test code):*
- **Base (`b4612dd88^1`):** `c457ea84efd3a06d5cb0dff3cef9ea067025ec03` (`c457ea84e`).
- **PR #870 merge (`b4612dd88`):** `b4612dd88ab9307e9b2fed9278ab8109a6ec9301` (31 files: 16 C++/header files, 2 test files, 3 keymap fixtures, 10 PNG fixtures; `+1188 / -299`), merging `basics/mac-test-1204-arr` (`f128d901`..`42eec41d`), `basics/mac-test-1204-shell` (`b89c43ff`..`7a216c3c`), `basics/focus-marks` (`5f2fed20`, `4069e221`), plus `328c1b19` and `a292e3fe`.

**Overall verdict:** The core changes across all nine areas are clean in architecture (zero Undo steps for view-only state, clean `SideStrip` and overflow-arrow removals, clean folded built-in card, clean `Shift+Z` without colliding with Live's `X` Zoom Back, zero compiler warnings), **but PR #870 landed with three High defects, four Medium defects, two Low defects, and one hollow persistence test** that should be queued for follow-up fixes:
- **High (3):** (1) **Auto-zoom cannot resize a zoomed automation lane** (no drag handle on automation lanes, and `Alt++`/`Alt+-`/`Alt+wheel` resize the track's own height instead of `zoomHeight` because `zoomedTrack()` returns `0` when `zoomedLaneTrack != 0`); (2) **clicking an automation lane header (`selectAutomationLane`) does not clear `sel.clip`/`sel.pickedClips`/`sel.start`/`sel.end`/`sel.picked` or grab keyboard focus**, so a previously selected clip on another track stays selected for `Space`/`Delete`; (3) **recording from stopped (`toggleRecord`, `recordPending_`) still starts at `selection.insert` instead of `arrangement.playStart()`**, contradicting both Play and the stopped playhead position.
- **Medium (4):** (4) **Auto-zoom edge cases** — dragging the bottom edge of a folded selected track down 6 px clobbers `zoomHeight` from e.g. `240` to `30`; `H` (`OptimizeHeight`) / `Alt+drag` leaves the zoomed track oversized and overflows the canvas; `reveal()` runs before `syncLaneZoom()`; `zoomLane_` survives Automation Mode toggling/collapse; Undo of `Insert Track` leaves `selection.track` dangling; (5) **`ClipViewResizer` & `DockResizer`** bypass `movedPastSlop(e)`, accept right-click drags/double-clicks, call `root.persist()` unconditionally on click 1 of every click/double-click, and mutate `state_` before `setDetailViews` checks `persist()`; (6) **`barAt()` right-edge `outside` overhang** (`1–3 px` right of a clip) ignores `clipVolumeCurveVisible` below `kClipBarHeight`; (7) **`playStart()` includes hidden/folded clips in `pickedClips`**, and `Ctrl/Cmd+click` multi-select / `selectClip` leave the stopped transport readout stale until `Space`.
- **Low (2):** (8) **Info box double-click** fires `resetInfoAnalyser()` on click 1 before opening Analysis; (9) **Status Bar `clipToggle` drag** still zooms the hidden Clip View while in docked Mix View, and `Esc` on an already-clicked `TrackHeaderList` does not light the panel keyboard mark.
- **Tests:** `tests/test_ui_window_state.cpp:690, 739` is **hollow** for `clipPanels` (saves `2`, which is now the default, and never tests non-default `0`/`1` or legacy `"clipPanelsArrangement": 0` migration). Moving the body-click Y in `splitAndRangeEdits` (`tests/test_ui_shell.cpp:6376`) **was right** (and was the only clip-selection click move in `c457ea84e..b4612dd88`; the other coordinate updates in `clipView` and `browserShowControl` were also right).

---

### Build, test & static verification (Ubuntu 24.04, GCC 13.3.0, Clang 18.1.3, Ninja, Debug, `-DADI_WERROR=ON`, headless)

- **Python validators:** **6/6 PASSED** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
- **GCC 13.3.0 `-DADI_WERROR=ON` (`4/4 passed`, `68.92 s`, zero warnings):** `adi_session_arrangement_isolation_tests` (`0.37 s`), `adi_ui_seams_tests` (`8.67 s`), `adi_ui_document_tests` (`59.71 s`), `adi_ui_window_state_tests` (`0.15 s`, `208 checks, 0 failures`).
- **Clang 18.1.3 (`-std=c++20 -Wall -Wextra -Wpedantic -Wshadow -Werror -fsyntax-only`):** `adi_daw/src/adi/ui/window_state.cpp` (including `arrangement_geometry.hpp`) and `adi_daw/tests/test_ui_window_state.cpp` **clean, 0 warnings**.
- **JUCE UI (`src/juce/*`, `tests/test_ui_shell.cpp`):** Audited by full line-by-line code review (JUCE window headers unavailable on headless Linux VM), plus standalone C++20 live probe (`probe_870`) compiled against `arrangement_geometry.hpp` to verify Auto-zoom and `clipGrabHeight` edge cases.

---

### 1. Defects found in PR #870 (`b4612dd88`)

| # | Severity | Area | Defect | File and line (`b4612dd88`) | Scenario & proof |
|---|---|---|---|---|---|
| **1** | **High** | Auto-zoom (#4) | **Resizing a zoomed automation lane is not implemented (no drag handle, and `Alt++`/`Alt+-`/`Alt+wheel` resize the track instead of `zoomHeight`).** | `src/juce/ui_arrangement.cpp:5261-5298, 5405-5412`; `src/adi/ui/arrangement_geometry.hpp:131, 225-241, 265-282` | Claim #4 and `arrangement_geometry.hpp:119-121` promise *"selected track or automation lane drawn at zoom size; resizing it sets the size for the next."* (a) `TrackHeaderList::mouseDown` (`:5261`) and `mouseMove` (`:5409`) only check `onResizeEdge` on the main track row (`heightFor(track)`); inside `e.y >= top + height`, the `additionalAutomationLanes(track)` loop (`:5272-5298`) has no resize edge at all. (b) `GrowTracks`/`ShrinkTracks`/`Alt+wheel` (`wheelHeight`) calls `resizeTrack(track, heightFor(track) + delta)`: because `zoomedTrack()` returns `0` whenever `zoomedLaneTrack != 0`, resizing mutates `heights[track]` instead of `zoomHeight`. **Live proof (`probe_870`):** with `autoZoom=true, zoomHeight=240, zoomedLaneTrack=2, lane.height=42`, `resizeTrack(2, heightFor(2) + 20)` yields `trackH=108, zoomHeight=240, stackH=348`. |
| **2** | **High** | Auto-zoom (#4) | **Clicking an automation lane header (`selectAutomationLane`) leaves `sel.clip`, `sel.pickedClips`, `sel.start/end`, and `sel.picked` stale and does not take keyboard focus.** | `src/juce/ui_arrangement.cpp:1505-1511, 5294-5297` | Unlike clicking a track header (`:5352-5388`), which calls `focusIfShowing(*this)`, clears `sel.picked`, and calls `sel.clearMaterial()`, `TrackHeaderList::mouseDown` on an automation lane (`:5295`) calls `view.selectAutomationLane(track, lane.target)` and returns immediately; `selectAutomationLane` only sets `selection.track = track; selection.toTrack = 0;`. If Clip 1 on Track 1 is selected (`sel.clip == 1`) and the user clicks Track 2's Pan automation lane header, `sel.track` becomes `2` while `sel.clip` stays `1` (on Track 1): `Space` plays from Track 1's clip, and `Delete` deletes Track 1's clip. |
| **3** | **High** | Play start (#2) | **Recording from stopped ignores `ArrangementView::playStart()` and starts at `selection.insert` instead.** | `src/juce/ui_shell.cpp:5459, 7274` (vs `:7301`, `src/juce/ui_arrangement.cpp:1948-1960`) | Clicking a clip's top 18% grab area at bar 3 (clip starts at bar 1) sets `sel.clip = 1, sel.insert = 3*bar`, and `ArrangementView::locate()` (`:1960`) moves the stopped playhead/Control Bar to `playStart()` (bar 1). Pressing `Space` (`PlayStop`, `:7301`) plays from bar 1, **but** pressing Record (`toggleRecord`, `:5459`) or arming Record Pending and pressing `Space` (`:7274`) passes `arrangement.geometry.selection.insert` (bar 3) to `requestArrangementRecording`. Same bug for a right-to-left time selection (bars 4→2: `sel.insert == 4*bar`, `playStart() == 2*bar`). Diverges from Live 12 §6.3/§21.1 without ruling. *(Related minor: `stoppedSetLocatorTick()` at `ui_shell.cpp:6656` still reads `sel.start/end/insert` instead of `playStart()`, disagreeing when multiple clips are picked out of chronological order.)* |
| **4** | **Medium** | Auto-zoom (#4) | **Five Auto-zoom state/layout edge cases: folded-track unfold clobbers `zoomHeight`; `H` (`OptimizeHeight`) / `Alt+drag` overflows canvas; `reveal()` precedes `syncLaneZoom()`; stale `zoomLane_` resurrects; Undo track delete leaves `selection.track` dangling.** | `src/adi/ui/arrangement_geometry.hpp:225-241`; `src/juce/ui_arrangement.cpp:1491, 1524-1538, 1875`; `src/juce/ui_shell.cpp:2185, 2258-2263` | **(a) Folded-track unfold:** Track 2 selected, folded (`heightFor(2) == 24`), `autoZoom=true, zoomHeight=240`. Dragging its bottom edge down 6 px (`next = 30`) erases `2` from `foldedTracks` (`:230`), making `2 == zoomedTrack()`, and **overwrites `zoomHeight` from `240` to `30`** (**live proof (`probe_870`):** `unfold_clobber initialH=24 after_zoomHeight=30 heightFor2=30 folded=0`). **(b) `H` / `Alt+drag` (`all = true`):** `resizeTrack(0, canvasH / count, true)` resets `height`/`heights` but keeps `autoZoom = true` and `zoomHeight = 240`. With 4 tracks in a 400 px canvas, `H` sets others to `100` while the selected track stays `240` (**live proof:** `optimizeH_overflow canvasH=400 total=540 selected=240 other=100`); `Alt+drag` likewise leaves the selected zoomed track frozen. **(c) `reveal()` ordering:** `ui_shell.cpp:2185` (`revealTrack`) and `:2258` (`revealInLanes_`) call `arrangement.geometry.reveal(...)` *before* `arrangement.frame()` runs `syncLaneZoom()` (`:2263`), scrolling against stale `zoomedLaneTrack`/`zoomedLaneExtra`. **(d) Stale `zoomLane_`:** `syncLaneZoom()` (`:1528-1530`) only clears `zoomLane_` when `selection.track` changes, not when Automation Mode turns off or the lane is collapsed/removed; re-enabling Automation Mode later unexpectedly shrinks the track and re-zooms the old lane. **(e) Undo of `Insert Track`:** `applyView()` (`ui_shell.cpp:2183`) does not call `firstShownIfHidden()`, and `geometry.shown(deletedId)` returns `true` for non-existent track IDs, leaving `zoomedTrack() == deletedId` (no visible track zoomed) until the user clicks. *(Delete Track and `moveTracks` are clean.)* |
| **5** | **Medium** | Detail dividers (#5) | **`ClipViewResizer` and `DockResizer` bypass `movedPastSlop(e)`, accept right-click drags/double-clicks, write SQLite on every click/double-click, and mutate `state_` before `setDetailViews` checks `persist()`.** | `src/juce/ui_clipview.cpp:7123-7151`; `src/juce/ui_devices.cpp:3952-3972` | **(a)** Neither resizer checks `e.mods.isLeftButtonDown() && !e.mods.isPopupMenu()` or `movedPastSlop(e)` (violating #867's shared 4 px slop rule). Right-click dragging closes the view; right-double-clicking toggles the detail row. A 1 px jitter during click 1 of a double-click calls `resizeClipView(start - 1)` — overwriting a larger or expanded (`ExpandClipView`) `state_.clipViewHeight` with the clamped `clipArea().getHeight() - 1` — and `mouseUp` persists it before `mouseDoubleClick` closes the row. **(b)** Even with 0 px movement, click 1 `mouseUp` calls `root.persist()` unconditionally (disk write on every click/double-click, including no-op `DockResizer` double-clicks when Clip View is open). **(c)** On drag-to-close, `mouseUp` writes `root.state().clipViewHeight = stored;` (`ui_clipview.cpp:7143`) / `root.state().setDeviceHeight(start);` (`ui_devices.cpp:3960`) *before* `root.setDetailViews(...)`; if `persist()` fails (read-only project), `setDetailViews` rolls back `clipView`/`docked` without calling `resized()`, leaving `state_` height out of sync with the painted floor height. |
| **6** | **Medium** | Clip grab (#1) | **`ArrangementCanvas::barAt()` right-edge `outside` overhang ignores `clipVolumeCurveVisible` below `kClipBarHeight`.** | `src/juce/ui_arrangement.cpp:10082-10102` | Inside `[left, right)`, line `:10084` returns `nullptr` when `y >= top + 1 + kClipBarHeight && clipVolumeCurveVisible(c->id)`. However, lines `:10095-10096` (`if (x >= right && x < right + kClipEdge / 2) outside = c.get();`) omit that check. Hovering or clicking `1–3 px` past the right edge of a clip showing its volume curve still shows `LeftRightResizeCursor` and starts a right-edge clip resize down to 18% of the lane height. |
| **7** | **Medium** | Play start (#2) | **`playStart()` reads clips on folded/hidden tracks in `pickedClips`, and multi-clip `Ctrl/Cmd+click` / `selectClip` leave the stopped transport position stale until `Space`.** | `src/juce/ui_arrangement.cpp:1553-1559, 1948-1959, 2011-2025, 9984-10006` | **(a)** `playStart()` iterates all `reader().tracks()` without checking `geometry.shown(t->id)`. If Clip 1 (bar 1, Track 2 inside Group G) is in `pickedClips` while `sel.track` is Track 3 (outside G, Clip 2 at bar 3), folding Group G (`toggleFold`, `:1553`) only clears `clip`/`pickedClips` when `!geometry.shown(selection.track)` — false for Track 3 — so Clip 1 remains selected and Play starts at the hidden Clip 1. **(b)** Plain clip click calls `view.locate()` (updating Control Bar position to `playStart()`), whereas `Ctrl/Cmd+click` adding an earlier clip (`:9984-10006`) and `selectClip()` (`:2011-2025`) do not call `locate()`, leaving the transport readout at the later clip until `Space` is pressed. |
| **8** | **Low** | Info box (#8) | **Double-clicking the Info box clears and unfreezes `infoSpectrum` on click 1 before opening Mix View's Analysis tab.** | `src/juce/ui_shell.cpp:2715-2732` | `mouseUp` calls `resetInfoAnalyser()` whenever `e.getNumberOfClicks() == 1`. In JUCE, a double-click dispatches click 1 `mouseUp(numClicks=1)` before click 2 `mouseDoubleClick(numClicks=2)`. Double-clicking a frozen Info box to open Mix View's Analysis tab therefore unfreezes and clears the Info box's own spectrogram/scope history before switching (Mix View's `analysis` view itself is unaffected because `SharedSpectrumView::clear()` is local-only, but returning to Arrangement shows the Info box wiped/unfrozen). |
| **9** | **Low** | Status Bar (#7) & Focus mark (#9) | **Status Bar `clipToggle` drag still zooms hidden Clip View while in docked Mix View; `Esc` on already-clicked `TrackHeaderList` does not light the panel keyboard mark.** | `src/juce/ui_shell.cpp:1654, 2837-2841`; `src/juce/ui_arrangement.cpp:5181-5187` | **(a)** `StatusBar::mouseDrag` (`:1654`) checks `!root_.state().clipView` without checking `!(state_.mixView && !state_.mixViewDetached)`. If Clip View was open before entering docked Mix View, dragging >= 4 px on `clipToggle` zooms the hidden Clip View and sets `selectorDragged_ = true`, swallowing the click instead of returning to Arrangement. **(b)** If `TrackHeaderList` already holds focus from a mouse click (`hasKeyboardFocus(false) == true, keyboardFocus_ == false, keyboardFocusMark_ == false`), pressing `Esc` sets `keyboardFocus_ = true` and calls `focusIfShowing(*this)`, which is a JUCE no-op (already focused), so `globalFocusChanged` does not fire and `keyboardFocusMark_` stays `false` (track title frame draws, panel blue bar does not). |

---

### 2. Checks requested by `win`

#### Check 1 — Claim-by-claim & breaking inputs
- **#1 Clip top grab area (`clipGrabHeight`, `barAt`, `mouseMove`):**
  - Formula (`ui_arrangement.hpp:376-380`) checked across `[24..512]` via `probe_870`: `h=24` (`drawn=20`) → `grab=11, below=9`; `h=40` → `grab=11, below=25`; `h=68` → `grab=12, below=52`; `h=88` → `grab=15, below=69`; `h=300` → `grab=53, below=243`; `h=512` → `grab=91, below=417`. *(Note: on tiny tracks `h=24..26`, `drawn=20..22` cannot hold both an 11 px title bar and 12 px below, so `grab` stays `11` and leaves `9..11 px`; for `h >= 68`, `drawn - share >= 52 > 12`, so `std::min(share, drawn - kClipTimeBody)` never clamps at 18%.)*
  - Fade handles on tall audio clips sit inside the top 18%, and `fadeHandleAt` properly runs *before* `barAt` in both `mouseDown` (`ui_arrangement.cpp:9846`) and `mouseMove` (`:10178`). Automation Mode properly restricts `clipGrabHeightFor` to `kClipBarHeight` (`:10062`). Volume-curve clips are restricted inside `[left, right)` but **miss the right-edge `outside` overhang** (**Defect #6**).
- **#2 Play start (`ArrangementView::playStart()`, `ui_shell.cpp:7301`):**
  - Single clip, multiple clips, time selection (both drag directions), and insert marker work for `PlayStop` (`Space`), and `sel.insert` stays where clicked so `Split` (`ui_shell.cpp:4164, 4195`) still cuts there.
  - **Loop ON:** Verified clean — `locate(playStart())` + `Command::Play` plays into the loop when starting before it and plays past the loop when starting after it (Live 12 §6.3).
  - **Song Start set:** `songStartTicks.value_or(tick)` (`ui_shell.cpp:7303`) overrides `playStart()` on `Space` (matching `SC-363`), though `ArrangementView::locate()` (`:1960`) moves the stopped playhead to `playStart()` on clip click before `Space` jumps to `songStartTicks`.
  - **Broken:** Recording from stopped (`toggleRecord`, `recordPending_`) ignores `playStart()` (**Defect #3**); hidden/folded clips in `pickedClips` are not filtered, and multi-clip `Ctrl/Cmd+click`/`selectClip` leave the stopped readout stale (**Defect #7**).
- **#3 Folded group overview & `"more tracks below"` arrow:**
  - `paintGroupLane` (`ui_arrangement.cpp:9706`): `pitch = float(h - 6) / float(held)` scales cleanly from tiny (`h=24`, even with 30 held tracks: `pitch=0.6, bar=1.0`, bottom `y+21.4 <= y+22`) to huge (`h=512`, `held=1`: `bar=504`, bottom `y+507 <= y+510`). `"more tracks below"` badge cleanly deleted (`ui_arrangement.cpp:6075`) and `panelFocusAndOverflow` updated.
- **#4 Auto-zoom (`Shift+Z`, `NamesBar::autoZoom`, `window_state`):**
  - Basic track-to-track switching, `NamesBar::autoZoom` button placement beside `H`/`W`, `MixerPanel` row alignment (`rowHeight` uses `stackHeightFor` including `zoomedLaneExtra`), `Shift+Z` keybinding, and legacy `largeTracks` JSON load (`window_state.cpp:208`) all work cleanly.
  - **Broken:** Automation lane resize missing + `Alt++`/`Alt+-`/`Alt+wheel` resize track instead of `zoomHeight` (**Defect #1**); clicking an automation lane header does not clear clip/time/picked selection or grab focus (**Defect #2**); folded-track unfold clobbers `zoomHeight`, `H`/`Alt+drag` overflows canvas, `reveal()` runs before `syncLaneZoom()`, stale `zoomLane_` resurrects, Undo of `Insert Track` leaves `selection.track` dangling (**Defect #4**). *(Also: clicking an existing breakpoint/line in an additional automation lane via `automationDown` does not select/zoom that lane; only clicking off the line via `automationSelectionDown` or on the lane header does — and `automationSelectionDown` calls `changed()` twice, double-persisting.)*
- **#5 Detail dividers & Clip View stacked column (`clipPanels`):**
  - Dragging `ClipViewResizer` / `DockResizer` to within `kCloseReach` (`24 px`) of `status.getY()` closes while preserving stored height; double-click closes both and leaves a 6 px `NormalCursor` strip in the bottom gap (`bottom - gap/2 - 3`, sitting cleanly between `arrangement`/`mixerView` and `status` at `gap = 6`) to reopen via `restoreClip_`/`restoreDevices_`.
  - **Broken:** Missing `movedPastSlop`/left-button guards, unconditional `persist()` on click 1, and state mutation before `setDetailViews` `persist()` (**Defect #5**).
  - `clipPanels` default `2` (`Panels::Vertical`) and one-time key rename (`"clipPanelsArrangement"` → `"clipPanels"`, `window_state.cpp:176, 318`) are wired cleanly in product code, **but the persistence test is hollow** (see Check 5).
- **#6 No empty side strips (`BrowserShowButton`, `TransportBar::setCornerRoom`, `SideStrip` deleted):**
  - Verified clean across left/right sides, Overview shown/hidden, Mix View docked, and narrow Control Bar collapse: `BrowserPanel::hideButtonArea()` is `{0, 0, 19, 20}`, `kOverviewHeight` is `20` (zero overlap with beat ruler), `TransportBar::resized()` (`ui_controlbar.cpp:841-878`) accounts for `leftRoom_` and `rightRoom_` even through every overflow tier, and `SideStrip`/`TrackHeightButton`/`stripArea_` are completely removed.
- **#7 Mix View detail selectors (`StatusBar::chooseDetailView`, `deviceSelector`):**
  - `deviceSelector()` (`{w - 162, 8, 76, 22}`) aligns with the painted track name box (`track(w - 162, 8, 124, 22)` trimmed before `mixerToggle` at `w - 86`), and clicking Clip View selector, Device View corner button, or track name returns from docked Mix View with that view open (`Alt` opens both) while preserving toggle behavior in Arrangement. One minor edge case: dragging `clipToggle` in docked Mix View when Clip View was previously open (**Defect #9a**).
- **#8 Info box click vs double-click:**
  - Single click resets/unfreezes `infoSpectrum` without opening Mix View; double-click opens Mix View's Analysis tab; right-click menu still opens without resetting. Minor: click 1 of a real double-click fires `resetInfoAnalyser()` before click 2 opens Analysis (**Defect #8**).
- **#9 Panel keyboard mark & folded built-in device:**
  - `FocusMarkClicks` is properly attached/removed (`ui_shell.cpp:1947, 1950`); mouse clicks clear `keyboardFocusMark_`, while `Tab`/`Shift+Tab`, `Navigate` focus commands, `NextNeighbor`/`PreviousNeighbor`, and `Esc` (except when `headers` already held click focus, **Defect #9b**) show it.
  - `paintFoldedBuiltinCard` (`ui_builtin_cards.cpp:570-578`, `ui_devices.cpp:2137-2144`) keeps the dark card gradient and brighter border when selected, never blue `look::focus` fill (`DevicePanelView` is not `setOpaque(true)`, so rounded corners composite cleanly; minor: `loadFailed` tints the rotated title `look::error` at `:2186` but keeps `cardBorder` on the outline).

#### Check 2 — Behavior differing from Live 12 with no ruling
- **Record start vs Play start (`toggleRecord` / `recordPending_`):** Starting recording from stopped uses `selection.insert` instead of `playStart()` (**Defect #3**), diverging from Live 12 §6.3/§21.1 with no ruling.
- **Clip grab area (~18%), Auto-zoom (`Shift+Z`, Bitwig 6), divider double-click closing both detail views, stacked Clip View default:** All explicitly ruled by the director on 4 December. (`Shift+Z` does not clash with Live's `X` Zoom Back; detail view keys `Ctrl/Cmd+Alt+3`, `Ctrl/Cmd+Alt+4`, `Shift+Tab`/`F12`, `Ctrl/Cmd+Alt+E` are unchanged.)

#### Check 3 — Anything visible that nothing calls for
- **None.** `SideStrip`, `TrackHeightButton`, and the `"more tracks below"` overflow arrow are cleanly removed; `NamesBar::autoZoom` sits in the existing `H`/`W` group; `clipResizer` when closed draws nothing and uses `NormalCursor`; `browserShow` is hidden when Browser is open or Mix View is docked; no stray visual artifacts introduced.

#### Check 4 — Undo steps (one per action, zero for view-only)
- **Clean.** Clip grab move/resize uses the existing single-step `commitMove`/`commitResize`; Auto-zoom toggle & `zoomHeight`, divider drag/double-click, `clipPanels`, Browser show button, Mix View detail selectors, Info box click/double-click, panel focus mark, and folded built-in card are all view-only (`0` Undo steps). *(Gap: `autoZoomTracks` in `test_ui_shell.cpp` does not assert zero Undo steps.)*

#### Check 5 — Compiler warnings (`/W4 /WX`, Apple clang, GCC `-Werror`) & test quality
- **Warnings & exact float `==`:** GCC 13 `-DADI_WERROR=ON` and Clang 18 `-Wall -Wextra -Wpedantic -Wshadow -Werror` are both warning-free on the headless targets. Manual audit of all 16 modified `src/` files and 2 test files finds no implicit narrowing conversions, no shadowing, no signed/unsigned mismatches, no unused parameters/variables, and **no exact `==` on computed `double`s** (`oldTracks.zoom == 1.5` at `test_ui_window_state.cpp:625` is an exact IEEE-754 power-of-two fraction parsed directly from JSON `"zoom":1.5`).
- **Hollow / missing tests:**
  1. **`tests/test_ui_window_state.cpp:690, 739` is hollow for `clipPanels`:** It writes `state.clipPanelsArrangement = 2;` (now the **default**!) and asserts `restored.clipPanelsArrangement == 2 && views.load("other").clipPanelsArrangement == 2`. Neither round-tripping a non-default choice (`0` or `1`) under `"clipPanels"` nor the one-time migration ignoring legacy `"clipPanelsArrangement": 0` is tested.
  2. **`tests/test_ui_shell.cpp:20567-20675` (`autoZoomTracks`)** never checks zero Undo steps, never tests resizing a zoomed automation lane, and never tests Auto-zoom with folded tracks, `H`, or deleted/undone tracks.
- **Were the moved test clicks right?**
  - In `c457ea84e..b4612dd88`, **only one** existing test's click was moved for the new clip selection area: `splitAndRangeEdits` (`tests/test_ui_shell.cpp:6376`), changing `bodyY` from `laneTop(root, 2) + kClipBarHeight + 4` (`top + 15`) to `laneTop(root, 2) + 1 + clipGrabHeight(geo.heightFor(2)) + 3` (`top + 19` at height `88`). **That move was right:** `splitAndRangeEdits` tests `SC-475` (*clicking in the clip body below the grab zone places the insert marker without selecting the clip*), and at default height `88`, `clipGrabHeight(88) == 15` covers `[top + 1, top + 16)`, putting the old `top + 15` 1 px inside the new grab zone.
  - The other adjusted coordinates in `tests/test_ui_shell.cpp` were in `clipView` (`:11789-11800`, testing `aboveFoot` vs `atFoot` for the new `kCloseReach` foot-close rule — right, and stronger than the old single `+600.f` drag) and `browserShowControl` (`:12010`, updating `rightSpot` after removing the Browser strip — also right).

---

## 2026-12-05 — Pre-landing adversarial review (read-only): Part A `basics/kiro-df-e121` (`9268e7891`) and Part B Codex chains (`416eff8a3`, `a6dffbe02`, `f72394906`) against `origin/main` (`e5a3223f8`)

*Reviewed heads (read-only on code; live probes and spectral sweeps built in a scratch directory with zero edits to the repo):*
- **Baseline (`origin/main`):** `e5a3223f8f292297bea89dc96063986d4f5418d8` (`e5a3223f8`).
- **Part A — `origin/basics/kiro-df-e121`:** `9268e78915476fe37f2856af5d901f7a896f0faa` (`9268e7891`, 4 commits: `bda49fd3`, `42a12fb0`, `603e4694`, `9268e789`; 8 files, +340 / -37; clean `git merge-tree` `289a7c684`; log `origin/kiro/log` `655e55073`).
- **Part B1 — `origin/basics/finish2-chain`:** `416eff8a3c2f6df7f60f221a58ac98840b3a09c5` (`416eff8a3`, 8 commits, 4 new since `7c4c359d6`: `cafd8f9f`, `825e248c`, `7b24b75b`, `416eff8a`; 1 trivial docstring merge conflict in `adi_daw/tools/validate_schema.py`).
- **Part B2 — `origin/basics/review-leftovers-chain`:** `a6dffbe0234b302bde6666aca3f31c6fc7b5d259` (`a6dffbe02`, 5 commits: `e2449381`, `b4c2d4b4`, `e30ae7e9`, `8d7f5eba`, `a6dffbe0`; 10 files, +351 / -203; 1 trivial merge conflict in `adi_daw/src/juce/ui_shell.hpp` + semantic test drift on Info box click vs `origin/main`).
- **Part B3 — `origin/basics/fade-sharing-slop`:** `f72394906a39e39a26183ed238ca1701265c56fc` (`f72394906`, 1 commit; 3 files, +13 / -3; clean `git merge-tree` `7584c6930`).

**Overall verdicts:**
- **Part A (`basics/kiro-df-e121`, `9268e7891`): DO NOT LAND as-is.** The core `RollbackDirectory` + identity + BLAKE3 design is right and eliminates the `EMFILE` / held-fd cliff, but there are **four real bugs** and **three hollow tests**: (1) `UntitledMedia::~UntitledMedia` (`project_files.cpp:265`) stores `file.digest` and then **still calls the 2-arg identity-only `removePublishedFile`**, leaving First Save media rollback vulnerable to inode reuse; (2) `untitledCleanupUsesDigest` (`test_project_replace.cpp:134-156`) is **completely hollow** (proved live: never calls `finishUntitledSave()`, so `untitledCleanup_` never executes at all), `fifoIsRefused` never reaches `O_NONBLOCK`, and `swappedPublicationIsRetained` uses `fs::rename` (different inode); (3) `project_files.cpp:1586, 1594` set dead `captureDigest = true` on every Save As / Copy / Backup / First Save (even on Windows) for a `CopyState::digest` that nothing reads, and `prepareFileSave` (`:765`) hashes `state->target` synchronously on the UI thread with **no lease held** (and on Windows too); (4) `publishedResult()` (`publish_file.cpp:579-586`) violates the post-publication invariant on transient errors (especially unretried Windows `CreateFileW` sharing violations) and follows symlinks via `::stat` (proved live), while `finishUntitledSave()` now synchronously hashes every original WAV in `<Projects>/Untitled/` on the **UI thread** on every normal First Save.
- **Part B1 (`basics/finish2-chain`, `416eff8a3`): READY TO LAND** after resolving the 4-line docstring conflict in `tools/validate_schema.py` (keep `origin/main`'s `9c` text + append `9d`/`9e`). All 5 prior Section B findings (`B1.1`, `B1.2`, `B2.1`, `B2.2`, `B4.1`) are cleanly fixed; 7/7 headless suites and 6/6 validators pass.
- **Part B2 (`basics/review-leftovers-chain`, `a6dffbe02`): READY TO LAND after trivial merge fix** in `src/juce/ui_shell.hpp` and updating `e2449381`'s Info-box drag-and-return assertion in `tests/test_ui_shell.cpp` to check `infoView.frozen()` (since `origin/main`'s 4 Dec change made single-click reset the Info box instead of opening Analysers). Math and CPU speedup (`a6dffbe0` + `8d7f5eba`) verified live: **6.67× faster** on pure 55 Hz, **2.76× faster** on 55 Hz + DC, `0.0001 c` worst error, `0` false positives / mirrors / large-DC leaks across 950+ frames.
- **Part B3 (`basics/fade-sharing-slop`, `f72394906`): READY TO LAND as-is.** Clean 1-line guard + test; zero conflicts.

---

### Build & test results (Ubuntu 24.04, GCC 13.3.0, Clang 18.1.3, Ninja, Debug, `-DADI_WERROR=ON`, headless)

- **Part A (`basics/kiro-df-e121`, `9268e7891`):**
  - **Validators:** **6/6 Python validators passed.**
  - **GCC 13.3.0 `-DADI_WERROR=ON` (`6/6 passed`, `46.55 s`, zero warnings):** `adi_project_files_tests` (`236 checks`, `16.24 s`), `adi_project_replace_tests` (`68 checks`, `5.48 s`), `adi_collect_export_tests` (`177 checks`, `8.00 s`; `inodeReuseIsRefused` exercised with no `NOTE:` skip), `adi_audio_recording_tests` (`241 checks`, `2.06 s`), `adi_recording_commands_tests` (`416 checks`, `14.49 s`), `adi_export_destination_tests` (`84 checks`, `0.25 s`).
  - **Clang 18.1.3 (`-Wall -Wextra -Wpedantic -Wshadow -Werror -fsyntax-only`):** **6/6 modified C++ files clean** (`publish_file.cpp`, `collect_export.cpp`, `project_files.cpp`, `recording_commands.cpp`, `test_collect_export.cpp`, `test_project_replace.cpp`).
- **Part B1 (`basics/finish2-chain`, `416eff8a3`):**
  - **Validators:** **6/6 Python validators passed** (including `[9d]` 1.28 and `[9e]` 1.31).
  - **GCC 13.3.0 `-DADI_WERROR=ON` (`7/7 passed`, `92.49 s`, zero warnings):** `adi_track_delete_tests` (`74 checks`, `2.58 s`), `adi_builtin_devices_tests` (`296 checks`, `4.00 s`), `adi_plan_tests` (`81 checks`, `0.01 s`), `adi_session_tests` (`314 checks`, `1.60 s`), `adi_audio_recording_tests` (`253 checks`, `1.95 s`), `adi_midi_clips_tests` (`775 checks`, `18.99 s`), `adi_ui_document_tests` (`1464 checks`, `63.34 s`).
  - **Clang 18.1.3 (`-Wall -Wextra -Wpedantic -Wshadow -Werror -fsyntax-only`):** **10/10 key modified headless files clean** (`store.cpp`, `track_image.cpp`, `track_audio_input.cpp`, `track_audio_output.cpp`, `builtin_host.cpp`, `mpe_output.cpp`, `audio_recording.cpp`, `capture_scene.cpp`, `session_performance_capture.cpp`, `session.cpp`).
- **Part B2 (`basics/review-leftovers-chain`, `a6dffbe02`) & B3 (`basics/fade-sharing-slop`, `f72394906`):** Touch only `src/juce/*` and JUCE tests (`test_ui_shell.cpp`, `test_ui_shared_analysis.cpp`; JUCE window headers unavailable on this Linux VM). Extracted `a6dffbe0`'s `spectralPeakNear` directly into a standalone C++20 harness: compiled cleanly with **zero warnings** under both GCC 13 `-O2 -Wall -Wextra -Wpedantic -Wshadow -Werror` and Clang 18 `-O2 -Wall -Wextra -Wpedantic -Wshadow -Werror`, and ran live accuracy + CPU benchmarks against `origin/main`.

---

### Part A — Deep adversarial review of `basics/kiro-df-e121` (`9268e7891`)

#### A1. Defects found

| # | Severity | Defect | File and line (`9268e7891`) | Scenario & proof |
|---|---|---|---|---|
| **A1.1** | **Blocker** | **`UntitledMedia::~UntitledMedia()` stores `file.digest` and then STILL calls the 2-arg identity-only `removePublishedFile`, completely bypassing BLAKE3.** | `src/adi/project_files.cpp:252-253, 260-266` | Line `:253` writes `published.back().digest = result.digest;` (never read anywhere!). Line `:265` still calls `if (file.identity) (void)media::removePublishedFile(file.path, *file.identity);`, which calls `removePublishedPosix(path, expected, {})` with an empty digest (`publish_file.cpp:1083`), skipping the digest check (`publish_file.cpp:393`). If a First Save (`saveUntitledAs`) publishes media into `targetFolder` and then fails before `keepPublished = true` (e.g. `.adi` publication fails), a different file that reused the inode of a published media file in `targetFolder` is **still deleted**. *Fix: on POSIX, call `removePublishedFile(file.path, *file.identity, file.digest)` when `file.identity && !file.digest.empty()`, and add a failed-First-Save rollback test.* |
| **A1.2** | **Blocker** | **`untitledCleanupUsesDigest` is completely hollow (cleanup never runs at all!), `fifoIsRefused` never exercises `O_NONBLOCK`, and `swappedPublicationIsRetained` does not test DF-E121.** | `tests/test_project_replace.cpp:134-156`; `tests/test_collect_export.cpp:690-719`; `src/adi/project_files.cpp:1761`; `src/adi/store.cpp:559` | (a) **`untitledCleanupUsesDigest`:** `saveUntitledAs` sets `untitledCleanupReady_ = false` (`project_files.cpp:1761`), and `Store::~Store` runs `if (untitledCleanupReady_) finishUntitledSave();` (`store.cpp:559`). Because `untitledCleanupUsesDigest` calls `active.reset()` **without ever calling `active->finishUntitledSave()`**, `untitledCleanup_` **never executes**. **Live proof (`probe_dfe121`):** running the exact sequence with `source/mediaRel` left completely untouched prints `[UNTITLED_HOLLOW] saved=1 untitled_adi_still_exists=1 untouched_media_still_exists=1`. Even unconditional `fs::remove(path)` passes this test! (And even after adding `finishUntitledSave()`, the test must loop for inode reuse rather than one remove+write.) (b) **`fifoIsRefused`:** `removePublishedPosix` rejects the FIFO at `:383` (`fstatat(..., AT_SYMLINK_NOFOLLOW)` + `!S_ISREG`) **before** `RollbackDirectory` or `digestAt` (`openat(..., O_NONBLOCK)`) is ever reached, and the test never calls `blake3FileNoBlock(fifo)`. Removing `O_NONBLOCK` from both `digestAt` (`:488`) and `blake3FileNoBlock` (`:656`) still passes `fifoIsRefused`. (c) **`swappedPublicationIsRetained`:** uses `fs::rename(target, saved)` (`:701`), keeping the original inode alive so `"replacement"` has a *different* inode — the old 2-arg identity-only rollback already passed this. |
| **A1.3** | **High** | **Dead `captureDigest = true` hashes the entire `.adi` DB on EVERY Save As / Copy / Backup / First Save (both POSIX and Windows), and retry preflight (`project_files.cpp:765`) hashes `state->target` synchronously on the UI thread with NO lease held.** | `src/adi/project_files.cpp:596, 765, 1586, 1594, 1603`; `src/adi/media/publish_file.hpp:55`; `src/adi/media/publish_file.cpp:649-663` | (a) Commit `9268e7891` switched `RetryOwnCopy` from `previous->copy->digest` to `blake3FileNoBlock(state->target)` at `:765`, leaving `CopyState::digest` (`:596, :1603`) **unread anywhere in `src/`**. Yet `:1586` (`hooks.captureDigest = true`) and `:1594` (`publishHooks.captureDigest = true`) still force a full non-cancellable BLAKE3 read of every published `.adi` database on **every** save, copy, and timed backup (even on Windows, where digests are ignored!). (b) At `project_files.cpp:765`, `prepareFileSave` (which runs on the **UI/owner thread**) calls `blake3FileNoBlock(state->target)` **with no `ProjectFileLease` held**, without checking `identity == *state->expectedTarget`, without checking `FileRevision` before/after reading (unlike `blake3FileWithRevision` at `:709-715`), and on Windows too (unused). Another process actively writing `state->target` produces a torn digest (safe against wrong deletion, but can spuriously fail a retry or hash a file swapped in between `:743` and `:765`). (c) Public `blake3FileNoBlock` (`publish_file.cpp:649`) omits the `if (audio::onAudioThread)` guard that its siblings (`readFileIdentity`, `readFileRevision`, `blake3FileWithRevision`) enforce, and takes no `std::stop_token`. |
| **A1.4** | **Medium** | **`publishedResult()` post-rename `identityAt(target)` breaks the post-publication invariant on transient errors (especially unretried Windows `CreateFileW`) and follows symlinks on POSIX.** | `src/adi/media/publish_file.cpp:272-288, 572-592` | (a) By `:572`, `renameExclusive` / `renameReplacing` has already consumed `source` (and on `replaceFile`, already overwritten the old destination!). Returning `PublishStatus::failed` when `identityAt(target)` fails violates `:591` (*"Publication already happened: never report an unchanged failure"*): on Windows, `identityAt(target)` calls `CreateFileW` with **zero retries**, so a transient AV/indexer sharing violation immediately after rename falsely fails a completed `replaceFile` / `publishFile` and skips directory sync (and `publishFile` callers pop the file from `PublishedRollback`). Because `identity` and `digest` both came from the private `source` *before* rename, rollback does not need `identityAt(target)` to be safe. (b) On POSIX, `identityAt(target)` calls `::stat` (`:280`), which **follows symlinks**. **Live proof (`probe_dfe121`):** swapping `target` to a symlink pointing to the moved published file returns `[PUBLISHED_SYMLINK] status=0 (0=published) is_symlink=1` (though rollback itself later refuses symlinks via `AT_SYMLINK_NOFOLLOW` + `!S_ISREG`). |
| **A1.5** | **Medium** | **Move-then-hash in `removePublishedPosix` widens the mismatch/crash displacement window from ~1 µs to full-file BLAKE3 read time; normal `Save Untitled As` (`finishUntitledSave`) now synchronously BLAKE3-hashes every original WAV on the UI thread.** | `src/adi/media/publish_file.cpp:390-408`; `src/adi/project_files.cpp:1732, 1769`; `src/adi/ui/project_document.cpp:1020, 1133, 1787`; `src/adi/store.cpp:559` | (a) `removePublishedPosix` renames `directory/leaf` into `.adi-rollback-*` (`:390`) and then hashes the whole file (`digestAt`, `:396`) before restoring a mismatch (`:407`). For a large mismatched (inode-reusing) file, `target` vanishes (`ENOENT`) for the entire read; a concurrent arrival at `directory/leaf` forces `EEXIST` on restore, stranding the user file inside hidden `.adi-rollback-<ts>-<seq>/<leaf>`, and a crash/`SIGKILL` between `:390` and `:407` likewise leaves the innocent file stranded with no startup recovery and leaves `.adi-rollback-*` behind. Pre-checking digest (or size) before moving avoids displacing mismatched files in the common case while still re-verifying inside `.adi-rollback-*` before `unlinkat`. (b) **UI stall on every normal First Save:** `Store::finishUntitledSave()` runs on the **UI thread** and calls `removePublishedFile(path, identity, digest)` on **every** original media file in `<Projects>/Untitled/` (`project_files.cpp:1732`). Unlike rollback (rare failure path), this runs on **every successful `Save Untitled As`**. |

#### A2. Answers to `win`'s specific questions for Part A

- **Can rollback still remove a file ADI did not publish?** **YES** in `UntitledMedia::~UntitledMedia` (Defect A1.1). For the 3-arg `removePublishedFile(path, id, digest)` paths (`PublishedRollback`, `RetryOwnCopy`, `originalMedia`), **NO** for any different-content file reusing the inode (theoretical edge: a new file with *identical* bytes — e.g. empty file or exact copy — reusing the freed inode, or an active writer whose bytes match `expectedDigest` at EOF before appending).
- **Can it lose a published file / mismatch restore / crash / leftover rollback dir?** See A1.4 (`publishedResult` returning `failed` after publication) and A1.5 (widened move-then-hash displacement window; crash or concurrent arrival during `digestAt` strands a mismatched file in `.adi-rollback-*` and leaves the hidden folder behind with no recovery scan).
- **Is the digest ever computed on a file another process is still writing?** **YES** in `prepareFileSave` (`project_files.cpp:765`, no lease on `state->target`, no `FileRevision` bracket) and in `digestAt` (`publish_file.cpp:396`, rename does not stop an already-open write fd). Never on `source` inside `publishFile`/`replaceFile` (private closed stage under `sourceLease`).
- **Cost & thread impact:**
  - **Audio thread:** **Zero impact** — `removePublishedFile` refuses `audio::onAudioThread` (`publish_file.cpp:1063, 1090`), and all callers run off the audio thread.
  - **Publish time (media):** **Zero extra cost** — `collectAllAndSave`, `extractMedia`, `UntitledMedia::publish`, and `recording_commands` all pass their existing BLAKE3 via `hooks.digest`.
  - **Publish time (`.adi` project files):** Dead `captureDigest = true` (`project_files.cpp:1586, 1594`) hashes the full `.adi` DB on every save/copy/backup for nothing (A1.3); retry preflight (`:765`) hashes `state->target` synchronously on the UI thread.
  - **Rollback & First Save cleanup (UI thread stalls):** ADI's Release BLAKE3 throughput is `650 MiB/s` portable (including universal macOS builds) to `1.7–3.4 GiB/s` x86 SIMD (`CMakeLists.txt:140-144`; our Debug VM measured `55.1 MiB/s`), capped by storage (`1–3 GB/s` NVMe, `300–500 MB/s` SATA SSD, `50–150 MB/s` external USB/HDD/SMB). **UI-thread synchronous callers:**
    1. `Store::finishUntitledSave()` (`project_files.cpp:1732`, **every successful First Save**): 2–4 GiB of Untitled recordings -> **~1–6 s UI freeze on NVMe/universal macOS**, **~20–40 s on USB/HDD/SMB**.
    2. `recording::commit()` rollback (`recording_commands.cpp:2305` via `project_document.cpp:5001`): 16-track 1-hour 96 kHz/24-bit take (~16 GB) -> **~5–25 s on NVMe**, **minutes on USB/HDD**.
    3. `Store::collectAllAndSave()` rollback (`project_files.cpp:1778` via `ui_main.cpp:4943`): linear in total collected media size, synchronous on the UI thread.
- **Descriptor leaks / unbounded open files:** **Clean.** Max 3 simultaneous fds in `removePublishedPosix`, 1 in `blake3FileNoBlock`, all RAII-closed (`NativeOwner` / `RollbackDirectory`), zero held across files. `collectUnderLowFdLimit` (80 files under `RLIMIT_NOFILE = 64`) passes cleanly.
- **Windows — does anything change?** Removal semantics are unchanged, **but three unintended changes affect Windows:** (1) unretried `identityAt(target)` in `publishedResult()` (`:579-586`) can fail an already-committed save on transient sharing violation (A1.4); (2) dead `captureDigest = true` hashes every saved/backed-up `.adi` file on Windows (A1.3); (3) retry preflight (`project_files.cpp:765`) hashes `state->target` on Windows even though Windows `RetryOwnCopy` ignores `expectedDigest`.
- **Each new test fails without its fix?**
  - **Pass (real):** `digestRollbackRemovesPublishedFile`, `swapAfterRenameIsRefused`, `collectUnderLowFdLimit` (success path only), `inodeReuseIsRefused` (real on ext4 — exercised on our VM; silently skips with `NOTE:` on filesystems that do not reuse freed inodes within 50 tries).
  - **Fail (hollow):** `untitledCleanupUsesDigest` (never runs cleanup — A1.2a), `fifoIsRefused` (never reaches `O_NONBLOCK` — A1.2b), `swappedPublicationIsRetained` (tests different inode via `fs::rename`, not digest — A1.2c).

---

### Part B — Codex work seat's three chains

#### B1. `origin/basics/finish2-chain` (`416eff8a3`, 4 new commits on `7c4c359d6`)

- **All 5 prior Section B findings confirmed fixed:**
  - **B1.1 (`cafd8f9f`):** Color Cab's `Gamma`, `Smoothing`, `Pitch` knobs (`src/juce/ui_devices.cpp:1270, 1333-1356`) are now `ValueSlider` with `enableValueEdits`, `applyInputSettings`, `movedPastSlop` (`ui_controls.hpp:23-26`, `ui_controls.cpp:326`), Shift fine-drag, and double-click / Delete / Ctrl+Cmd+click reset (1 Undo step each, zero rebuild on 1 px slip; covered by `test_ui_shell.cpp:7379-7430`).
  - **B1.2 (`cafd8f9f`):** `DevicePanelView::resized()` (`src/juce/ui_devices.cpp:2148-2156`) lays out `sample` and `placeColorCabControls` inside `kColorCabFallbackWidth = 168` when `layoutBuiltinCard` returns `false`, and `widthFor()` (`:2076`) reserves that width (covered by `test_ui_shell.cpp`).
  - **B2.1 (`7b24b75b`):** `audioTrackLinks` (`src/juce/ui_shell.cpp:72-91`) includes both `plan.edges` and `plan.trackInputs`; `audioOutputChoices` (`:5219`) and new `trackAudioInputChoices` (`:5253`, used by `MixerStrip::audioInputMenu` at `ui_mixer.cpp:1143`) hide direct and indirect cycle-closing tracks (covered by `test_ui_shell.cpp:26967-27015`).
  - **B2.2 (`416eff8a`):** `echoNoteFraction` (`src/juce/builtin_host.cpp:51-66`) guards `!(quarters > 0)`, formats general short fractions (`3/16`, `1/60`, `1/64`, `1/1`) up to denominator 256 within `4 * float::epsilon()`, leaves unmatched values as decimal `qn` (`0.731 qn`), and clamps out-of-range inputs (`-1.0` -> `1/64`, `2.0` -> `1/1`; verified live in `adi_builtin_devices_tests`).
  - **B4.1 (`825e248c`):** `docs/format/pending/track-routing-1.31.sql` removes `ON DELETE CASCADE` from `track_inputs.source_track_id` (now `NO ACTION`, preventing pre-Chain-B `track.duplicate` PK collisions), captures listening rows explicitly in `track_image.cpp:218-219` (guarded by `catalog.tables.contains(name)` at `:156`), and stamps the `essential` project marker `org.adidaw.track-routing/audio_routes` (`min_reader = 1031`) in both the staged SQL and `migrateSchema()` (`store.cpp:368-377`). Verified `Store::essentialExtensionProblem` (`store.cpp:858-895`) is a strict allowlist by `(ns, key)`, so `kPlaybackSchemaUserVersion = 1031` (`store.hpp:61`) still refuses unknown future extensions.
- **Anything new visible beyond what each commit says:** **No.** Zero unrequested controls or text added.
- **Merge note for `win`:** One trivial 4-line content conflict in `adi_daw/tools/validate_schema.py:47-55` (keep `origin/main`'s `9c` docstring and append `9d`/`9e`). All other 71 files merge cleanly (including `ui_controls.hpp/.cpp` whose `movedPastSlop` matches `origin/main`).

#### B2. `origin/basics/review-leftovers-chain` (`a6dffbe02`, 5 commits)

- **Verified clean:**
  - **`b4c2d4b4` (`src/juce/ui_clip_controller.cpp:407`):** Dragging an existing controller breakpoint (`gesture_->id != 0`) off-centre and returning to `pressed_` now cancels with zero edit and zero Undo step.
  - **`e30ae7e9` (`src/juce/ui_devices.hpp:175-180`, `ui_devices.cpp:569-595`):** `SampleTile` defers `ParamEventKind::Begin` until `movedPastSlop(event)` (checking `alive`, `trimDrag_`, `accepted`) and skips `End` when `!drag.began`; clicks and 1 px slips emit zero parameter gestures.
  - **`8d7f5eba` + `a6dffbe0` (`src/juce/ui_analysis.cpp:425-560, 792-845`):**
    - `amongOthers` (`:792-808`) fits both neighbours at the edge of a 3-tone cluster (`count <= 17 == kClusterBins`, bounds-safe).
    - `fitRealSine` / `fitLowSine` / `matchesDcBins` replace the nested phase+offset search with closed-form non-negative squared-amplitude and quadratic DC fits (`kDcBound = 0.5`), guarding `imag2Squared > 0`, `p2 > 0`, `discriminant >= 0`, `a == 0`, `q == 0`, `power > 0`, and `quadratic == 0`.
    - **Live standalone verification against `origin/main` (GCC 13 `-O2 -Werror` & Clang 18 `-O2 -Werror`, zero warnings):**
      - Low-tone + DC sweep (`44..155 Hz` × DC `{0, 0.1, -0.25, 0.3, 0.75}` × 12 phases = 780 frames): `lowReads=272/288`, `worstCents=0.0001`, `badLow=0`, `badMirrors=0`, `badLargeDc=0`.
      - A4 major triad edge sweep (48 phase pairs): `reads=39/48`, `bad=0`.
      - False positives (DC-only, ramps up/down, 30×4 Gaussian noise frames): `0`.
      - CPU speedup (200 calls): pure 55 Hz `0.800 -> 0.120 ms/call` (**6.67× faster**); 55 Hz + DC 0.1 `1.605 -> 0.582 ms/call` (**2.76× faster**).
- **Merge conflict & semantic test drift in `e2449381` for `win`:**
  - `src/juce/ui_shell.hpp:539` conflicts with `origin/main:551-555` (where the 4 December Mac test changed single-click on the Info box to call `resetInfoAnalyser()` and double-click to open Analysers).
  - `AdiRootComponent::mouseDrag` (`ui_shell.cpp:2681`) is still valuable on `origin/main` (keeps an Info box drag-and-return from triggering `resetInfoAnalyser()`), and `MixChannelBrowser::mouseDrag` (`ui_mix_channels.cpp:396`) + its test remain valid.
  - **However**, after merging with `origin/main`, `e2449381`'s new Info-box assertion in `tests/test_ui_shell.cpp` (`check(!a.state().mixView, "an Info box drag returning to its press leaves Analysers closed")`) becomes **hollow** because single-click on `origin/main` no longer opens `mixView` — update it during merge to freeze `infoView` first and assert `infoView.frozen()` stays `true` after drag-and-return!
- **Anything new visible beyond what each commit says:** **No.**

#### B3. `origin/basics/fade-sharing-slop` (`f72394906`, 1 commit)

- **Verified clean:** `ArrangementCanvas::planHeldFadeDrag()` (`src/juce/ui_arrangement.cpp:7966`) now returns early when `!fadeDragMoved_`, matching `fadeDragChooser()` (`:7997`). Pressing `'1'..'6'` while holding a fade handle within the 4 px slop remembers `fadeDragPicked_` for if a real drag starts, without creating `fadeDragTargets_`, status text, chooser preview, or an Undo step on release (`tests/test_ui_shell.cpp:24343-24355`). Clean merge with `origin/main` (`7584c6930`), nothing extra visible.

---

## 2026-12-04 — Re-review of two new commits (read-only): `basics/kiro-audit-859` (`1a249e107`) against `origin/main` (`b4612dd88`)

*Reviewed heads (read-only on code; live probes linked in a scratch binary against the built `1a249e107` library with zero edits to the repo):*
- **Target (`origin/basics/kiro-audit-859`):** `1a249e1075787dd466eac407bf52b6da9c187636` (`1a249e107`) — reviewing **only** the two new commits on top of `2daf3a0d8`:
  - `91702e424` (*Hold published files open so POSIX rollback cannot delete a reused inode*, 7 files, +173 / -70)
  - `1a249e107` (*Remove the dead skipped-input message: device skips are recorded as gaps now*, 3 files, +2 / -14)
- **Seat log (`origin/kiro/log`):** `09737f68005bc5895bc3d133c49b4e10618e1bf6` (`adi_daw/collab/kiro.md`).
- **Baseline (`origin/main`):** `b4612dd88ab9307e9b2fed9278ab8109a6ec9301` (`b4612dd88`). Clean textual merge (`git merge-tree --write-tree` exits `0`, tree `44d5fb3bc`).
- **Verdict:** **DO NOT LAND `91702e424` as-is (`1a249e107` is clean).** Both blockers from the previous review (the 4 `-Werror=missing-field-initializers` errors and the post-rename `st_ctime` rollback failure) are fixed, and all 10 headless suites compile and pass cleanly under `-DADI_WERROR=ON`. However, `91702e424` introduces **two real POSIX defects** proved live on Linux, plus a **FIFO hang hazard**, and Kiro's **`originalMedia` exception** is **not safe**:
  1. **Post-publish TOCTOU in `publishedResult()` (`src/adi/media/publish_file.cpp:570-577`):** rollback **can still delete a file ADI did not publish** (proved live).
  2. **Unbounded open FDs + cascading `EMFILE` rollback failure (`published_rollback.hpp`, `project_files.cpp`, `collect_export.cpp`):** under macOS's default `RLIMIT_NOFILE = 256` (ADI never raises `RLIMIT_NOFILE`), collecting 250 audio files fails mid-way with `Too many open files` and **leaves all 248 published files orphaned** because rollback never closes its held fds before needing 2 more fds per removal (proved live).
  3. **Kiro's `originalMedia` exception (`src/adi/project_files.cpp:1708-1715`):** deferred raw `readFileIdentity` + `fs::remove` in `<Projects>/Untitled/` (which lives in the user's normal `Projects` folder, not a `0700` app-private dir) remains vulnerable to inode reuse, check-then-unlink TOCTOU, and symlink following.

*Build & test check (Ubuntu 24.04, GCC 13.3.0, Clang 18.1.3, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- **Validators:** All **6/6 Python validators passed** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
- **GCC 13.3.0 `-DADI_WERROR=ON` headless build & tests (`10/10 passed`, `96.58 s`, zero warnings):**
  - `adi_project_files_tests`: **PASS** (`236 checks, 0 failure(s)`, `18.42 s`)
  - `adi_project_replace_tests`: **PASS** (`66 checks, 0 failure(s)`, `5.47 s`)
  - `adi_device_tests`: **PASS** (`60 checks, 0 failure(s)`, `0.01 s`)
  - `adi_collect_export_tests`: **PASS** (`167 checks, 0 failure(s)`, `9.03 s`)
  - `adi_audio_recording_tests`: **PASS** (`241 checks, 0 failures`, `2.27 s`)
  - `adi_recording_commands_tests`: **PASS** (`416 checks, 0 failures`, `17.12 s`)
  - `adi_clip_edit_tests`: **PASS** (`599 checks, 0 failures`, `17.40 s`)
  - `adi_export_destination_tests`: **PASS** (`67 checks, 0 failures`, `0.22 s`)
  - `adi_foreground_export_exclusion_tests`: **PASS** (`28 checks, 0 failures`, `1.09 s`)
  - `adi_undo_sequence_tests`: **PASS** (`3941 checks, 0 failure(s)`, `25.53 s`)
- **Clang 18.1.3 (`-std=c++20 -Wall -Wextra -Wpedantic -Wshadow -Werror -fsyntax-only`):** **7/7 modified C++ translation units clean** (`publish_file.cpp`, `collect_export.cpp`, `project_files.cpp`, `recording_commands.cpp`, `audio_recording.cpp`, `project_document.cpp`, `test_collect_export.cpp`).

---

### 1. Rollback (`91702e424`): correctness, leaks, FD bounds, and Windows

#### Defects found

| # | Severity | Defect | File and line (`1a249e107`) | Scenario & live proof |
|---|---|---|---|---|
| **1.1** | **Blocker** | **Post-publish TOCTOU in `publishedResult()`: rollback CAN still delete a file ADI did not publish.** | `src/adi/media/publish_file.cpp:570-577` (called from `:986, :998, :1019, :1038, :1048, :1328, :1372`); `src/adi/recording_commands.cpp:2052-2081` | After `renameExclusive(source, target)` (`:1326`) or `create_hard_link(copy.path, target)` (`:1364`), `publishedResult(target, identity)` calls `PublishedFileAccess::open(target, fileError)` **by path** and **never verifies `PublishedFileAccess::identity(result.file) == identity`**. If another writer replaces `target` in that window, `result.file` pins the **replacement file's** inode (`I2`) while `result.identity` holds `I1`. Subsequent rollback compares `fstatat(target)` (`I2`) against `fstat(held)` (`I2`) and **deletes the innocent replacement file**. Even `recording_commands.cpp:2056-2059` — the one caller that checks `published.identity != proof.identity` and throws `"recording publication changed during rename"` — immediately calls `files->publications->rollback()` (`:2080`) using `rollback->files.back().file` (pinned to `I2`) and deletes the very replacement it just detected. **Live proof (`probe_859` against `libadi_core.a`):** hook swaps `target` after rename -> `[TOCTOU] status=0 pub.file.valid=1 origId==targetId:0` -> `removePublishedFile(target, pub.file)` returned `Success` and deleted the third-party file (`target_exists=0`). *Fix: open the read-only `PublishedFile` on the private `source` / `copy.path` **before** `renameExclusive` / `create_hard_link` and verify `identityOf(fd) == *identity` (zero post-publish window, and the inode is pinned before `target` is ever visible).* |
| **1.2** | **Blocker** | **Unbounded open FDs (`EMFILE` on macOS default `RLIMIT_NOFILE = 256`) + cascading rollback failure that orphans every published file.** | `src/adi/media/published_rollback.hpp:20, 30-46`; `src/adi/project_files.cpp:138, 241-270, 568-575, 1761, 1817-1831`; `src/adi/media/collect_export.cpp:72-75, 117, 125-136`; `src/adi/media/publish_file.cpp:396, 405, 576` | `Store::collectAllAndSave()`, `media::extractMedia()`, and `UntitledMedia::publish()` hold **one open `PublishedFile` fd per published file simultaneously** with no upper bound. ADI never calls `setrlimit(RLIMIT_NOFILE, ...)` anywhere in `src/`, so macOS runs with the default soft limit of **256** (and JUCE/SQLite/plugins already use tens of fds). On any ~220+ file Collect & Save / Extract / First Save: (1) `PublishedFileAccess::open` (`:576`) silently swallows `EMFILE` and returns an invalid `PublishedFile{}`; (2) the next `copy_file`/lease/sync throws `EMFILE`; (3) `PublishedRollback::rollback()` (`:37-44`), `~PublishedRollback()` (`:31-32`), and `~UntitledMedia()` (`project_files.cpp:259-265`) loop over all entries **without closing any `file.file` fds**, while `removePublishedPosix` (`publish_file.cpp:396, 405`) needs **2 additional fds** (`::open(parent)` + `RollbackDirectory::create()`). Every rollback call then fails with `EMFILE`. **Live proof (`probe_859` under `RLIMIT_NOFILE = 256`, 250 clips):** `[EMFILE] collect ok=0 error='filesystem error: cannot copy file: Too many open files ...' warning_len=28658 leftover_files=248` (`rollback retained or changed public media: .../clip_194.wav (Too many open files); ...`) — **all 248 published files left orphaned on disk**. *Note: all four bulk callers (`collectAllAndSave`, `extractMedia`, `UntitledMedia::stage`, `recording_commands`) already hold each file's 256-bit BLAKE3 digest; bounding concurrent held fds (or verifying identity + BLAKE3 inside `RollbackDirectory` once past a small cap) and closing each `file.file.reset()` during rollback/commit avoids `EMFILE` completely.* |
| **1.3** | **Medium** | **`PublishedFileAccess::open()` lacks `O_NONBLOCK` — hangs indefinitely if a FIFO is swapped at `target`.** | `src/adi/media/publish_file.cpp:647` (called from `:576` and `RetryOwnCopy` `:969`) | `::open(path.c_str(), O_RDONLY \| O_CLOEXEC \| O_NOFOLLOW)` blocks forever if `target` is replaced by a named pipe (FIFO) before `:576` or `:969`. Contrast `blake3FileWithRevision` (`:706`) in the same file, which already passes `O_NONBLOCK`. Opening `source`/`copy.path` before rename fixes `:576`; adding `O_NONBLOCK` (and verifying `S_ISREG` via `fstat`) fixes `:969` too. |
| **1.4** | **Minor** | **Post-decision FD retention on commit and rollback.** | `src/adi/media/published_rollback.hpp:34-46`; `src/adi/recording_commands.cpp:2080, 2100, 2299, 2302`; `src/adi/project_files.cpp:1581-1589, 1828-1829`; `src/adi/media/publish_file.cpp:977-987` | `PublishedRollback::rollback()` sets `committed = true` (`:45`) without `files.clear()`, and commit sites set `committed = true` / `keepPublished = true` without releasing held fds. Thus: `RecordingEdit::Files::publications` keeps fds open across `synchronise()`, `waveforms_.seedRecording()`, and until `edit = {}` in the async cleanup task (`project_document.cpp:5018-5021`) or after rollback until `RecordingEdit` dies; `collectAllAndSave` keeps all N fds open across `sqlite3_wal_checkpoint_v2` (`project_files.cpp:1829`); `UntitledMedia` keeps all N fds open across `syncPublishedDirectory` (`project_files.cpp:1588`); `RetryOwnCopy` keeps `oldFile` open past `:977` unlink across `renameExclusive` + sync (`publish_file.cpp:977-987`). |

#### Verified clean in `91702e424`

- **POSIX rename into `.adi-rollback-*`, fd identity after rename, hard links, and symlinks:** Once `PublishedFile` pins the true published inode, `renameExclusiveAt` (`renameat2` `RENAME_NOREPLACE` on Linux, `renameatx_np` `RENAME_EXCL` on macOS) preserves `(st_dev, st_ino)` across the rename into `.adi-rollback-*` while the open fd prevents inode reuse. External hard links to our inode survive when `target` is unlinked; an unrelated hard link at `target` fails the `fstatat`/`fstat` comparison; a symlink at `target` is rejected by `AT_SYMLINK_NOFOLLOW` + `!S_ISREG` (`publish_file.cpp:382-383`). Verified live in `probe_859`: `[PIN] oldId==newId:0 rmErr_state_not_recoverable:1 emptyErr_state_not_recoverable:1 preserved:1`.
- **No permanent FD leaks on errors, early returns, moved-from, or Cancel:** `PublishedFile` (`publish_file.hpp:106-132`) is move-only RAII with a self-move check (`if (this != &other)`) and closes `handle_` in `reset()`/`~PublishedFile()`.
- **Long recording session with many sequential takes:** Across *separate* takes, fds do **not** accumulate once each take lands because `project_document.cpp:5018-5021` destroys `RecordingEdit` in the cleanup task. Within a *single* take, held fds equal `files->assets.size()` (simultaneous armed tracks).
- **Windows behavior and `FILE_SHARE_DELETE`:** Unchanged. `PublishedFileAccess::open()` is a no-op returning `{}` on `_WIN32` (`publish_file.cpp:642-645`). Zero handles are opened or held on Windows, so nothing can block delete/rename (`FILE_SHARE_DELETE` unaffected), and all `#if defined(_WIN32)` branches preserve the prior identity / `lease->removeExclusive` paths. *(Minor comment carryover: `publish_file.hpp:103-104` still states "NTFS file IDs are already unique", ignoring FAT32/exFAT/SMB `WindowsLegacy64`.)*

---

### 2. Kiro's `originalMedia` exception (`src/adi/project_files.cpp:1708-1715`)

**Verdict: NOT SAFE — can delete a file ADI did not own on POSIX.**

- **Not an app-private directory:** Kiro's log says *"the folder is app-private"*. In reality, Untitled songs are created at `<Projects>/Untitled/Untitled.adi` inside the user's normal `Projects` folder (`src/juce/ui_main.cpp:2355, 2475, 3879-3880`), not a `0700` temp directory. Moreover, `privateFolder` (`project_files.cpp:1690`) only tests `oldFolder.filename() == path_.stem()`, and when true, `UntitledMedia::relocate()` (`:215`) includes **every** referenced local file inside `oldFolder` (not only `audio/` or `Samples/`, despite the `:1713` comment *"only remove owned recordings"*).
- **Long deferred window + three separate gaps at `:1714`:**
  ```cpp
  if(privateFolder && media::readFileIdentity(path,cleanupError)==file->second)fs::remove(path,cleanupError);
  ```
  `cleanup` is deferred via `Store::untitledCleanup_` (`:1743`) until `Store::finishUntitledSave()` and retried in `Store::~Store()` (`src/adi/store.cpp:467`) — potentially long after `UntitledMedia::stage()` captured `move.identity` (`:195`). Over that window:
  1. **Inode reuse:** if another process/user deletes `path` and creates a new file that reuses the inode number, `readFileIdentity(path) == file->second` matches and `fs::remove(path)` deletes the new file.
  2. **Check-then-unlink TOCTOU:** `:1714` does not even capture into a `RollbackDirectory` before unlinking, so a swap between `readFileIdentity` and `fs::remove` deletes the replacement.
  3. **Symlink following:** `readFileIdentity` uses `::stat` (`publish_file.cpp:280`), following symlinks. If the original file was moved elsewhere and replaced at `path` by a symlink pointing to it, `readFileIdentity` sees `file->second` and `fs::remove` deletes the user's symlink.
- **Easy fd-free fix:** `UntitledMedia::stage()` (`project_files.cpp:206`) **already computes `originalHash = media::blake3File(source)`**. Carrying plain copyable `{FileIdentity, blake3Hex}` in `CopyState::originalMedia` and verifying `(dev, ino)` + BLAKE3 inside a `RollbackDirectory` (with `AT_SYMLINK_NOFOLLOW` + `S_ISREG`) before `unlinkat` requires **zero open descriptors** across `CopyState` copies and closes all three gaps.

---

### 3. Item 4 (`1a249e107` — removal of `skippedInputFrames`)

**Verdict: CLEAN.**
- Grepped `skippedInput`, `the audio device skipped`, `skipped .* of input`, and `refusedDeviceBlockEndsTheTake` across `src/`, `tests/`, and `docs/`: **zero remaining references** (only a historical note in `collab/local/review-recording.md:31`).
- `recordedLength(...)` in `src/adi/ui/project_document.cpp` still has live callers (`DiskFull` at `:4492` and `recordingGaps`), so no unused-function warning.
- `tests/test_audio_recording.cpp:1394` (`loopDiscontinuities`) still exercises and asserts `RecordingFailure::Discontinuity` cleanly (`241 checks, 0 failures`), and `adi_device_tests` passes (`60 checks, 0 failure(s)`).

---

### 4. Compile safety & test quality

- **Compile safety (GCC `-Werror`, Clang `-Werror`, MSVC `/W4 /WX`, Apple clang FMA):** **CLEAN.**
  - `PublishedRollback::File` (`src/adi/media/published_rollback.hpp:11-15`) now has `{}` default member initializers, fixing all 4 prior `-Werror=missing-field-initializers` errors.
  - All 10 headless targets built cleanly with GCC 13.3.0 `-DADI_WERROR=ON`; all 7 modified C++ translation units passed Clang 18.1.3 `-Wall -Wextra -Wpedantic -Wshadow -Werror`.
  - Static scan of all `_WIN32` guards (`publish_file.cpp:642-665, 953-963, 1090-1093`, `published_rollback.hpp:23-24`, `project_files.cpp:260-261, 1710-1711`) shows no MSVC `/W4 /WX` unused-parameter, narrowing, or shadowing hazards, and zero floating-point code was touched (no Apple clang FMA risk).
- **Test gap in `tests/test_collect_export.cpp:612-636` (`heldDescriptorRollback`):**
  - No existing tests were weakened, and `heldDescriptorRollback` is not hollow on its own checks, **but it does not actually test inode pinning or delete-and-recreate.** Calling `removePublishedFile(targetA, publishedB.file)` only compares two distinct simultaneously existing files (`a.bin` vs `b.bin`) whose inodes already differ — the old identity-only overload passed that too.
  - Missing tests needed before landing:
    1. Delete `targetA` while `publishedA.file` is open, write a new file at `targetA`, and assert `removePublishedFile(targetA, publishedA.file) == std::errc::state_not_recoverable` with the new occupant preserved.
    2. Empty/moved-from `media::PublishedFile{}` passed to `removePublishedFile(targetA, {})` returns `state_not_recoverable` and preserves `targetA`.
    3. Post-rename swap hook (`PublishHooks::rename`) proving rollback refuses a replacement swapped in between `renameExclusive` and `publishFile` returning (regression test for Defect 1.1).
    4. `replaceFile`'s `RetryOwnCopy` POSIX descriptor path (`publish_file.cpp:969-978`) and `UntitledMedia` rollback.
    5. Collecting >256 files (or under a lowered `RLIMIT_NOFILE`) without `EMFILE` failure or orphaned rollback files (regression test for Defect 1.2).

---

## 2026-12-04 — Pre-landing adversarial review (read-only): `basics/kiro-audit-859` (`2daf3a0d8`) against `origin/main` (`7b4dbaaad`)

*Reviewed heads (read-only on code; negative proofs and unblock test run in a separate scratch worktree and reset cleanly afterwards):*
- **Target (`origin/basics/kiro-audit-859`):** `2daf3a0d81e0cf7f31967e31a68ad9e663924c5e` (`2daf3a0d8`, 5 commits on `daecd3f2b`: `cbc565b4`, `6fd4d784`, `24c0ad10`, `372c7136`, `2daf3a0d`; 12 files vs merge-base `daecd3f2b`, +169 / -26).
- **Seat log (`origin/kiro/log`):** `f4f295881473318acc6296d88c96ce1d57ca7f43` (`adi_daw/collab/kiro.md`).
- **Baseline (`origin/main`):** `7b4dbaaade846d532ce31ba1f0d9daa1bf717cde` (`7b4dbaaad`). Clean textual merge (`git merge-tree --write-tree` exits `0`, tree `0e3d1ae2`).
- **Verdict:** **DO NOT LAND as-is.** Fails to compile on GCC/Clang `-DADI_WERROR=ON` (4 `-Werror=missing-field-initializers` errors) AND **breaks every POSIX rollback in the product** (4 test failures across `adi_collect_export_tests` and `adi_recording_commands_tests` once unblocked, including Kiro's own new POSIX test), because `removePublishedPosix(path, FileRevision)` checks `st_ctime` *after* `renameExclusiveAt`, which itself updates `st_ctime` on Linux and macOS. Items 2, 5, 6, 7 are solid; Item 4's "no fix needed" verdict is wrong about real-app reachability.

*Build & test check (Ubuntu 24.04, GCC 13.3.0, Clang 14.0.6, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- **Validators:** All **6/6 Python validators passed** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
- **Unmodified `2daf3a0d8` build (`-DADI_WERROR=ON`):** **FAILED TO COMPILE** with **4 `-Werror=missing-field-initializers` errors** in `src/adi/project_files.cpp:561`, `src/adi/recording_commands.cpp:2048, 2280`, and `src/adi/media/collect_export.cpp:72`.
- **With local 1-line unblock (`std::optional<FileRevision> revision{};` at `published_rollback.hpp:15`), 7 headless suites run:**
  - `adi_project_files_tests`: **PASS** (`16.22 s`)
  - `adi_clip_edit_tests`: **PASS** (`15.98 s`)
  - `adi_export_destination_tests`: **PASS** (`0.22 s`)
  - `adi_foreground_export_exclusion_tests`: **PASS** (`1.15 s`)
  - `adi_undo_sequence_tests`: **PASS** (`24.26 s`)
  - `adi_collect_export_tests`: **FAIL (`167 checks, 3 failure(s)`, `7.06 s`)** — `FAIL SQL failure after copying removes only the files published by collection`, `FAIL failed extraction removes first newly published file`, `FAIL rollback removes the exact published revision`
  - `adi_recording_commands_tests`: **FAIL (`416 checks, 1 failure`, `15.53 s`)** — `FAIL late SQL failure removes the owned publication and preserves the exact private take`

---

### 1. Each fix & live negative-proof checks (do tests fail without their fix?)

| Item | Commit | Verdict | Live negative-proof result |
|---|---|---|---|
| **Item 2** (`readControllerBindings` after Delete Clip / Undo / Redo) | `cbc565b4` (`tests/test_clip_edit.cpp:1413-1432`) | **Good (test-only strengthening).** Verified `src/juce/ui_controlbar.cpp:585` (`MIDI Map Mode` disabled: `"Unavailable until the app can act on MIDI controller mappings."`) and `src/adi/controller_maps.cpp:129` (`readControllerBindings` queries `controller_maps` directly; zero live cache in engine/document). | Disabled `controller_maps` restore/delete in `src/adi/clip_image.cpp:87, 116` -> `adi_clip_edit_tests` **FAILED (599 checks, 4 failures)** including `FAIL the live bindings no longer dispatch the deleted clip's mapping` and `FAIL Redo of Delete Clip removes the live binding again`. |
| **Item 3** (`FileRevision` POSIX rollback) | `6fd4d784` (`publish_file.hpp/.cpp`, `published_rollback.hpp`, `collect_export.cpp`, `project_files.cpp`, `recording_commands.cpp`, `test_collect_export.cpp`) | **BROKEN — does not compile under `-Werror` and breaks POSIX rollback.** See §2 and §5. | Fails on Linux **even with the fix applied** (4 failures across `adi_collect_export_tests` and `adi_recording_commands_tests`). |
| **Item 5** (`test_foreground_export_exclusion.cpp`) | `24c0ad10` (`tests/test_foreground_export_exclusion.cpp:245-261`) | **Good.** Removed the dual-passing `if (admitted) { ... } else { ... }` branch and dead `if (admitted) document->endExport()`. Now unconditionally asserts `!admitted && named(document->error(), "playback") && other->mailbox().playing()`, matching `ProjectDocument::beginExport()` (`src/adi/ui/project_document.cpp:1561`) and ADR-0270 d1. | Unconditional `!admitted` fails deterministically if `beginExport()` wrongly admits export while another document plays. |
| **Item 6** (`SessionLayerNet` per-phase exact touches) | `372c7136` (`tests/session_layer_net.hpp:55-105`, `tests/test_undo_sequences.cpp:347-356`) | **Good (with minor authorizer caveat in §4).** Excuses only `"delete session_state"` and `"read session_state key"` in the 3 Arm-cleanup phases instead of the whole `session_state` table. | Injected a stray `SELECT value FROM session_state LIMIT 1` before `removeArm` at `src/adi/track_image.cpp:626` -> `adi_undo_sequence_tests` **FAILED (6617 checks, 3 failures)** naming `Undo of track.create: read session_state value`, `track.delete: read session_state value`, `Redo of track.delete: read session_state value` (before `372c7136`, all 3 passed silently). |
| **Item 7** (plain-copy premise SQLite catch) | `2daf3a0d` (`tests/test_project_files.cpp:583-592`) | **Good.** `missed` starts `false`; catch accepts only `SQLITE_ERROR` containing `"no such table: project"`. | Wrote `"not a sqlite database"` to `plain` at `tests/test_project_files.cpp:580` (`SQLITE_NOTADB`) -> `adi_project_files_tests` **FAILED (236 checks, 1 failure)**: `FAIL: backup while editing: a plain copy of the open project's file misses the newest edit` (before `2daf3a0d`, it passed silently). |

---

### 2. Deep audit of Item 3 (`6fd4d784` — POSIX `FileRevision` rollback)

| # | Defect | File and line (`2daf3a0d8`) | Scenario & proof |
|---|---|---|---|
| **3.1** | **BLOCKER: `removePublishedPosix(path, FileRevision)` breaks EVERY real POSIX rollback because `renameExclusiveAt` itself updates `st_ctime` before the second `checkPublicationRevision` check.** | `src/adi/media/publish_file.cpp:374-410` | Sequence in `removePublishedPosix`: (1) `:392` `checkPublicationRevision(directory, leaf, expected)` passes; (2) `:399` `renameExclusiveAt(directory, leaf, stage, leaf)` moves the file into `.adi-rollback-*` — on **Linux (ext4/tmpfs/xfs/btrfs)** and **macOS (APFS/HFS+)**, `renameat2` / `renamex_np` / `linkat+unlinkat` **updates `st_ctime`** of the moved inode to the current kernel clock (verified live on this VM: `ctime_ns` jumped `+15.57 ms` across `os.rename`, while `mtime_ns` stayed identical — and `recording_commands.cpp:2055` already documents *"Renaming the closed stage can legitimately update ctime"*); (3) `:401` `checkPublicationRevision(stage, leaf, expected)` compares the post-rename `st_ctime` against pre-rename `expected.changed` -> **returns `state_not_recoverable`**; (4) `:409` renames the file **back** to `directory`, leaving the failed publication behind on disk! Kiro only ran on Windows (`#if !defined(_WIN32)` compiled out the test); on Linux this fails **3 checks in `adi_collect_export_tests`** (including Kiro's own `revisionRollbackRejectsReusedInode`) and **1 check in `adi_recording_commands_tests`**. |
| **3.2** | **TOCTOU in `publishedResult()`: captures `result.revision` by path without even verifying `result.revision->identity == identity`.** | `src/adi/media/publish_file.cpp:563-568` | `publishedResult` already receives the true `identity`, then calls `readFileRevision(target, revisionError)` by path. If another file swaps into `target` in that window, `result.revision` records the **replacement file's** identity, size, and timestamps, causing rollback to delete the replacement file. |
| **3.3** | **Can rollback STILL remove a file it did not publish (reused inode + same size + same coarse timestamp)?** | `src/adi/media/publish_file.cpp:236-253, 374-380` | **YES.** `FileRevision` (identity + size + mtime + ctime) is a heuristic, not an un-reusable identifier: on filesystems with coarse timestamps — **FAT32** (2 s mtime, no independent ctime), **exFAT** (10 ms / 2 s), **HFS+** (1 s), **ext3** (1 s), **NFSv2/v3** (1 s), and even **Linux ext4/tmpfs/xfs** (`CLOCK_REALTIME_COARSE`, ~1–4 ms tick on standard `CONFIG_HZ=250` kernels) — deleting the published file and creating a new file of the **same size** (e.g., fixed-size header or same-length clip) in the same timestamp tick with a reused inode matches `dev`, `ino`, `size`, `mtime`, AND `ctime` and is deleted. Only a content digest (e.g. BLAKE3) or inode generation (`st_gen` where available) / held fd prevents same-tick same-size collisions. |
| **3.4** | **Does `ctime` help on every platform it claims?** | `src/adi/media/publish_file.cpp:236-253, 374-410`; `src/adi/media/publish_file.hpp:62-66` | **NO.** (a) Comparing `ctime` after `renameExclusiveAt` breaks valid rollbacks on both Linux and macOS (3.1). (b) On FAT32/exFAT mounted on POSIX, there is no independent POSIX inode `ctime` (synthesized from mtime/birthtime). (c) Even before the rename, benign metadata touches on POSIX (Spotlight/Finder xattrs, `chmod`, backup tools, hard-link count changes) bump `st_ctime` without touching file content, causing valid rollbacks to fail if exact `ctime` equality is required. |
| **3.5** | **Windows behavior & overstatement, plus missed POSIX callers.** | `src/adi/media/publish_file.cpp:568, 921, 1034-1036`; `src/adi/media/publish_file.hpp:66` | **On Windows:** `removePublishedFile(path, FileRevision)` delegates straight to `removePublishedFile(path, expected.identity)` (`:1036`), so removal semantics do not change — **except** `publishedResult()` (`:568`) now performs an extra `readFileRevision(target)` (`CreateFileW` + 3 handle queries) on every Windows publication even though Windows rollback ignores `size`/`modified`/`changed`. Furthermore, the comment *"NTFS file IDs are unique"* (`:1035`, `.hpp:66`) ignores **FAT32/exFAT/SMB** on Windows, where `windowsIdentityOf` (`:218-221`) falls back to `WindowsLegacy64` (`nFileIndexHigh/Low`), which **is** reused on deletion+recreation (and even NTFS 64-bit FileIds wrap their 16-bit sequence number after 65,536 reuses). **Missed POSIX caller:** `replaceFile` at `publish_file.cpp:909, 921` already captures `old = readFileRevision(target, error)` yet still calls `removePublishedFile(target, old->identity)`. |

---

### 3. Verdicts on Items 1, 4, and 8 ("no fix needed")

| Item | Kiro's verdict | Verification against code |
|---|---|---|
| **Item 1** (`ad23a12f8` — sub-tick loop passes stored as `time_base=1`) | No fix needed | **RIGHT.** Verified `src/adi/recording_commands.cpp:286-293, 350-388, 1840-1855`: `prepareLoopCommit` leaves `piece.placementTicks` unset; `recordedImage` checks `exactRecordingTick(tempo, piece.begin, rate)` and `exactRecordingTick(tempo, piece.end, rate)` and requires `*firstTick < *lastTick` (`:357`), falling back to `time_base = 1` (`pos_ns`/`length_ns`, `:365-374`) using tick-exact nanosecond boundaries where one end lies on a tick so neighboring musical clips meet seamlessly. |
| **Item 4** (`cb04359ac` — `"skipped N ms of input"` message reachability) | No fix needed (*"CLAIM IS WRONG. The message IS reachable"*) | **WRONG for the real app.** Kiro checked only the downstream `if (begun && position == nextTimeline && io.streamTimeSamples > nextStream)` at `src/adi/engine/audio_recording.cpp:610-611` and `src/adi/ui/project_document.cpp:4499-4500`, without tracing the upstream audio driver. Commit `cb04359ac` (28 Nov) originally relied on refused/oversized callbacks advancing `streamTime_` without calling the processor. Subsequent commits `d80b7beb` and `8465b3b1` routed **every** stream-clock jump in `DeviceCore` (`timing.skippedFrames > 0` at `src/juce/device_core.cpp:147-149`, measured xrun jump at `:158-161`, and oversized callback `frames > granted_` at `:176-180`) through `DeviceCore::dropFrames()` (`:115-122`) -> `proc_->processDropout(streamTime_, frames)` -> `LiveMidiProcessor::processDropout` (`src/juce/ui_main.cpp:167-170`) -> `ProjectDocument::processDropout` (`src/adi/ui/project_document.cpp:4135-4143`) -> `Session::RenderBlock::processDropout` (`src/adi/engine/session.cpp:4447-4474`), which calls `captureDropout(...)` AND `transport.advance(count)`, advancing **both** `nextTimeline` and `nextStream` together without triggering `Discontinuity`. Thus in the real app, `skippedInputFrames` is now **unreachable** (only reachable by synthetic direct callers of `AudioInputRecorder` like `tests/test_audio_recording.cpp:1387` that bump `io.streamTimeSamples` without calling `processDropout`). Keeping the defensive branch is harmless, but Kiro's claim that the audit was wrong is itself wrong. |
| **Item 8** (`cd27b97ed` — `"Freeze retries"`) | No fix needed (commit message misleading) | **RIGHT.** Verified `git show cd27b97ed` (`tests/test_export_while_playing.cpp:540-575`): `captureFreezeAudio` refuses with `"Audio render"` while an export holds the heavy-job slot (`:558-560`), and the test manually calls `captureFreezeAudio` again after the export finishes (`:569`). No automatic retry exists or is called for by ADR-0270 d4 (`docs/DECIDED.md:156, 160`: one heavy job at a time). |

---

### 4. Weakened tests or assertions that pass either way

- **No existing tests were weakened** by Items 2, 5, 6, or 7 (each tightened its assertions).
- **Item 3 test (`tests/test_collect_export.cpp:614-633`):** `revisionRollbackRejectsReusedInode()` only mutates an in-memory `FileRevision` struct (`++wrongSize.size`, `++wrongModified.modified[1]`, `++wrongChanged.changed[1]`) against the untouched original file; it never tests actual delete + recreate (and fails on Linux at `:631` because of Defect 3.1).
- **Item 6 note (`tests/test_undo_sequences.cpp:347-355` + `tests/session_layer_net.hpp:55-90`):** Because `detailed_` is a `std::set` and SQLite's authorizer never exposes bound parameter values, excusing `"delete session_state"` and `"read session_state key"` catches any `INSERT`, `UPDATE`, `SELECT value`, or touch of `ui_view`/`window_state`, but would still not catch a second stray `DELETE FROM session_state WHERE key=?` or an unfiltered `DELETE FROM session_state` (an inherent SQLite-authorizer limit; adding a canary row assertion in `session_state` would close that too). Also, if a phase name in `armCleanup[]` ever drifted, `net.touches(phase)` silently returns `{}` and passes `touches.empty()`.

---

### 5. Compile safety (MSVC `/W4 /WX`, Apple clang / FMA, GCC `-Werror`)

| Compiler | Result | Details |
|---|---|---|
| **GCC `-Werror` (`-DADI_WERROR=ON`) & Apple clang (`-Wextra -Werror`)** | **FAIL (4 errors)** | `PublishedRollback::File` (`src/adi/media/published_rollback.hpp:10-16`) added `std::optional<FileRevision> revision;` with no default member initializer `{}`, leaving 4 two-element aggregate initializers (`{target, {}}`) failing `-Werror=missing-field-initializers`: `src/adi/project_files.cpp:561`, `src/adi/recording_commands.cpp:2048`, `src/adi/recording_commands.cpp:2280`, and `src/adi/media/collect_export.cpp:72`. Adding `{}` to `revision` at `published_rollback.hpp:15` (or 3-element initializers) fixes all 4. |
| **Apple clang FMA / exact `double ==`** | **Clean** | Zero floating-point math or float `==` comparisons added in `origin/main...origin/basics/kiro-audit-859`. |
| **MSVC `/W4 /WX`** | **Clean** | Kiro built on MSVC Debug; static scan of all 12 files shows no `/W4` narrowing, shadowing, or signed/unsigned issues. |

---

## 2026-12-04 — Pre-landing adversarial review (read-only): `land/basics-1204b` (`2ed0d944c`) against `origin/land/basics-1204a` (`69d98cf3c`)

*Reviewed heads (read-only on code):*
- **Target (`origin/land/basics-1204b`):** `2ed0d944c4a6af3d4dea9909b19dfbfec283c327` (`2ed0d944c`, 10 files vs `origin/land/basics-1204a`, +4523 / -191; merges `basics/fades-finish-chain` `071242149` with `72a34a58` from `land/basics-1204a`, plus `win`'s `b559ad416`, `1ddef9ab9`, `2ed0d944c`).
- **Baseline (`origin/land/basics-1204a`):** `69d98cf3ca67d8b3257e1820bee9593a9eba82a7` (`69d98cf3c`, 1 commit ahead of the `72a34a58` parent merged by `8bc76e36`).
- **Design sheets checked:** `adi_daw/collab/window/design/proposals/fades-1.html` and `fades-3.html`.

*Build & test check (Ubuntu 24.04, GCC 13.3.0, Clang 14.0.6, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- **Validators:** All **6/6 Python validators passed** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
- **Headless suites compiled & run on `2ed0d944c` (`-DADI_WERROR=ON`, zero warnings):** **6/6 passed** (`adi_store_tests` `4.30 s`, `adi_tracked_render_queue_tests` `1.98 s`, `adi_automation_splice_store_tests` `10.75 s`, `adi_export_destination_tests` `0.55 s`, `adi_ui_document_tests` `101.74 s`, `adi_clip_envelopes_tests` `0.21 s`).
- **Non-JUCE headers (`fade_presets.hpp`, `fade_edits.hpp`, `waveform.hpp`):** Compiled cleanly under both `g++` and `clang++` (`-std=c++20 -Wall -Wextra -Wpedantic -Wswitch-enum -Wshadow -Werror`, zero warnings), plus adversarial `FadePresets::load()` JSON probe executed live.
- **Could not build:** JUCE window targets (`adi_app`, `adi_ui_shell_tests`, `adi_ui_shared_analysis_tests`) because this Linux VM lacks `libasound2-dev`/`libxrandr-dev`/`libgl-dev`; `src/juce/*` and `tests/test_ui_shell.cpp` were audited by static inspection (including MSVC `/W4 /WX` and Apple clang FMA checks).

---

### 1. Previous Section A findings & `#867` Arrangement merge integrity (`8bc76e36`)

**Confirmed fixed from previous Section A (`cf195cd94`):**
- **A1.1** (`Done` keeps all tabs' edits and gives a chosen curve to every clip that differs): fixed in `ba74e33c` (`src/juce/ui_arrangement.cpp:2580-2634, 3053-3244`).
- **A1.2** (`movedPastSlop` on `fadeDrag_`, `dragCurve` `Kind::Point`/`Kind::Bend`, and `FadeEditorPanel::mouseDrag`): fixed (`src/juce/ui_arrangement.cpp:2991-2993, 8702, 8721, 10148`).
- **A1.3** (fade presets unreadable/partly unreadable/newer-version protection + taken-name asking): fixed in `9b5521c7` (`src/adi/ui/fade_presets.hpp:56-105`, `src/juce/ui_main.cpp:1060-1101`, `src/juce/ui_arrangement.cpp:2375-2420, 2869-2883`).
- **A2.1** (`"Hear it while you change it"` dead switch removed): fixed in `5681c5dc` + `07124214` (zero `hearSwitch` references remain; anti-sheet-note blank band restored to `1000` wide at `tests/test_ui_shell.cpp:23060`).
- **A2.2** (`FadeBendSlider` is now `ValueSlider` with `enableValueEdits(0., 1.)` and `setInputSettingsSource`): fixed in `611e78ab` (`src/juce/ui_arrangement.hpp:968`, `src/juce/ui_arrangement.cpp:2258-2265, 2370`).
- **A3.1** (Crossfade `Done` no-op writes for re-typed length, minus sign, slipped press, unchanged switches): fixed in `ba74e33c` + `b559ad41` (`src/juce/ui_arrangement.cpp:2552-2556, 2821-2851, 3066-3068`).
- **A6.2** (`1ddef9ab` checks slipped-click volume point sits at line dB within `1e-6`): fixed (`tests/test_ui_shell.cpp:24121-24127`).

**Confirmed `#867` Arrangement slop fixes all survived `8bc76e36`:**
- Checked every hunk of `daecd3f2b..origin/land/basics-1204a` in `ui_arrangement.cpp/.hpp`: `ArrangementOverview` (`:319-324`), `ScrubArea` (`:557` + `pressMoved(e)` on locators, brace, markers), `ArrangementView` (`:1614, 1630`), `TimelineRuler` (`:4567, 4573`), `TrackHeaderList` (`:5091, 5471`), and `ArrangementCanvas` (`dragCurve` `Kind::Point` `:8702` & `Kind::Bend` `:8721`, `takeGesture_` `:10097`, `automationTransformDrag_` `:10107`, `automationCurveDrag_` `:10113`, `automationDrag_` `:10126`, `automationAddDrag_` `:10131`, `pointDrag_` `:10137`, `fadeDrag_` `:10148`, `draggingTimeRange_` `:10173`, `resizing_` `:10189`, `clipMoveStarted_` `:10221`, and all `mouseUp` checks `:10345-10439`) are intact.

| # | Merge / slop defect | File and line (`2ed0d944c`) | Scenario & proving test |
|---|---|---|---|
| 1.1 | **`land/basics-1204b` merged `72a34a58` before `origin/land/basics-1204a`'s `69d98cf3`, so it is missing the Apple-clang FMA fix in `test_automation_splice_store.cpp:874`.** | `tests/test_automation_splice_store.cpp:874` | `git diff origin/land/basics-1204a..origin/land/basics-1204b` shows `close(engine::valueAt(compiled,at(quarter)),knot,1e-9)` reverted to exact `engine::valueAt(compiled,at(quarter))==knot`. Re-merging `origin/land/basics-1204a` (`69d98cf3`) restores it before macOS CI runs on `land/basics-1204b`. |
| 1.2 | **Minor slop-rule holdout: `finishCurveBox` still uses `!e.mouseWasDraggedSinceMouseDown()`.** | `src/juce/ui_arrangement.cpp:9267` | The sole remaining `mouseWasDraggedSinceMouseDown()` in `ui_arrangement.cpp`. A stationary 300 ms hold is blocked in practice by `area.getHeight() < kCurveShapeMinBox` (`:9281`), so low risk, but switching `:9267` to `!pressMoved(e)` keeps the single slop rule consistent. |

---

### 2. Undo (one Undo step per `Done`, zero when unchanged: every tab, one clip & several, switches, slider moves & back, drags back to start)

**Confirmed clean:**
- `b559ad41` (`crossRead_` / `crossfadeState()`): `Link lengths` on equal lengths, `Equal power` off and on again (including curve-4 Arrangement fades), `Mirror` off and on again, re-typing the shown length, typing `"-100"`, a 2 px slipped press, and sliding the cut away and back to `slideX_` (`:3005`) all leave `OpJournal::headSeq()` unchanged.
- `2ed0d944` (`bendStart_`): moving `bendSlider` out and back to its starting value (on both 2-point and many-point curves, 1 clip or several, Fade In/Out and Crossfade) restores `start.shape` bit-for-bit, restores `shapeChosen_ = start.chosen`, and writes nothing on `Done`.
- Combined multi-tab `Done` (Fade In + Fade Out + Crossfade) submits one `PreparedEdit` / one `submitEdits` batch = 1 Undo step (and `commitEdit` returns `true` with no write if `prepared.requests.empty()`).

**Confirmed defects:**

| # | Undo / no-op defect | File and line (`2ed0d944c`) | Scenario & smallest proving test |
|---|---|---|---|
| 2.1 | **Fade Editor drags back to start (interior point drag on any tab, and Alt-bend on Fade In/Out) still write spurious Undo steps (or refuse to close).** | `src/juce/ui_arrangement.cpp:2730-2754, 2988-3025, 3147, 3233-3238` | **(a) Interior point drag back to start (1 clip OR several; Fade In, Fade Out, AND Crossfade):** Press an interior point at `p0 = pointOnScreen(curve[1])` (e.g., `Equal power` `preset(1)` where `curve[1].gain = sin(pi/16) = 0.19509032201612825`), drag away 30 px, drag right back to `p0`, release, and click `Done`. Because `gainY` (`:2743`) rounds `double -> float` (`308.74164f`) and `mouseDrag` (`:3021`) converts back `float -> double` (`0.19509032368659973`), `point.gain` is off by `~1.67e-9` from `shapeAtPress_[1].gain`. `clipShape != kept.shape` and `crossfadeState() != crossRead_` are both `true`, so even on **one clip** (and on curve-4 Arrangement crossfades, rewriting both sides to curve 3 + manual shape!), `Done` writes a `Change Fade Shape` / `Change Crossfade` Undo step. **(b) Alt-bend (or float-exact point drag) back to start on Fade In/Out:** Alt-drag a stretch up 30 px then back to `e.position.y == fromY_`. `point.tension` returns bit-for-bit to `tensionFrom_`, but `:3023-3024` calls `shapeChanged()`, which **leaves `shapeChosen_ = true`** instead of restoring `shapeChosen_ = chosenAtPress_ || curve != shapeAtPress_` (unlike `slidingFrom_` at `:3005` and `bendSlider` at `:2367`). On **several clips** where another clip's curve differs (Clip A `Linear`, Clip B `Equal power`), `Done` overwrites Clip B and writes a `Change Fade Shape` Undo step; on **1 clip with no fade yet**, `Done` refuses (`"The selected clips have no fade in to shape."`, `:3237`) instead of closing cleanly. **Test:** In `test_ui_shell.cpp`, open `FadeEditorPanel` on a clip with `preset(1)` (or on a curve-4 crossfade pair), drag `pointOnScreen(shape[1])` +30 px then back to `pointOnScreen(shape[1])`, release, call `done()` -> `head()` increments by 1; or on `{Linear, Equal power}` clips, Alt-drag the Fade In line up 30 px and back to `fromY_`, release, call `done()` -> `head()` increments by 1 and overwrites Clip B. |
| 2.2 | **`Shared across clips` (`sharingChooser`) is not stored per side, causing silent cross-tab misapplication when switching Fade In ↔ Fade Out.** | `src/juce/ui_arrangement.cpp:3140-3148, 3171-3173, 3211-3218` | **(a)** Select 2 clips, open on **Fade In**, type `"200 ms"` (`Same length`), switch to **Fade Out** and pick **`To the pointer`** (or **`Graded by time`**), click `Done`. `fadeSideEdits()` uses one `relation = sharing()` (`:3140, 3212`) for **both** sides; for `To the pointer`, `!toPoint` (`:3171`) silently drops Fade In's typed `"200 ms"` and turns Fade In into `To the pointer` too. **(b)** Select 2 clips, open on **Fade In**, pick `Graded by time` (without typing a length), switch to **Fade Out** to inspect it, click `Done`. `sendLength[side]` (`:3146`) checks `(side == 0) == in_`, so **`Fade Out` is rewritten with `Graded by time` while `Fade In` is untouched!** **Test:** Open `FadeEditorPanel({earlier, later}, true, 3*q/2)`, type `"200"` on Fade In, call `setSide(false)`, select `To the pointer`, call `done()` -> `earlier`/`later` Fade In length is ignored and set to `pointer` instead of `200 ms`. |
| 2.3 | **Arrangement curve-shaping handles (`Scale`, `ScaleMiddle`, `Alt+TiltLeft/Right`, `StretchTime`) dragged out and back to start write spurious Undo steps.** | `src/juce/ui_arrangement.cpp:9094-9153, 9217` | In `shapedVolumeCurve`: (a) dragging `Scale`, `ScaleMiddle`, or `Alt+TiltLeft/Right` away 20 px and back to `rise == 0.f` evaluates `quietest + (db - quietest) * 1.0` (`:9097`) or `mean + (db - mean) * 1.0` (`:9108, 9115`), which drifts by 1 ULP whenever `|db - anchor| > |db|` (verified: `x = 0.2345678901, mean = -2.994475311375` gives `+1.11e-16`), making `drag->points != drag->before` at `:9217` and writing a no-op Undo step. (b) Dragging `StretchTime` right 20 px and back to `drag.distance.x == 0.f` (`scale == 1.0`) unconditionally runs `stretched.back().curveSlice.reset()` (`:9145-9146`) and evaluates `frameLeft + (sourceFrame - frameLeft) * 1.0` (`:9136`), writing a no-op `Stretch Volume Points` Undo step whenever the last point has a `curveSlice` or drifts 1 ULP. Guarding `rise == 0.f` (and `scale == 1.` for `StretchTime`) by returning `unshaped` closes all four. **Test:** In `test_ui_shell.cpp:clipVolumeCurveShaping`, drag `ScaleMiddle` by `{0, -20}` then back to `{0, 0}`, release -> `head()` increments by 1 with visually identical levels. |

*(Minor UX note: on a >2-point curve, moving `bendSlider` on Fade In, switching to Fade Out, and switching back to Fade In resets `bendSlider` to `0` and clears `bendStart_` at `showTab()` `:2648-2649` while keeping the bent curve, so the user cannot move the slider back to `0` to undo the bend.)*

---

### 3. Visible elements vs. `fades-1.html`, `fades-3.html`, and Live 12

- **Clean — zero uncalled-for visible elements and zero sheet annotations painted.**
  - Verified `FadeEditorPanel::paint` (`:3416-3543`), `FadeBendSlider::paint` (`:2266-2278`), `paintFadeDragChooser` (`:8004-8041`), and `paintCurveShaping` (`:9360-9400`) line by line against `fades-1.html` and `fades-3.html`.
  - `"Hear it while you change it"` is gone (`5681c5dc`); no orange addition dots, no grey explanatory sentences, no sheet titles or instruction captions appear anywhere in the product.

---

### 4. Presets safety & taken-name prompt

**Confirmed held:**
- Corrupt JSON, missing/non-integer/newer `version != 1`, non-object `presets`, any single unreadable preset entry (unknown unit, negative/non-finite length, `< 2` points, empty name, boolean numbers), invalid `start`, or an existing unreadable (`chmod 000`) file all mark `unreadable_ = true` and clear in-memory `presets_`/`start_` (`fade_presets.hpp:56-98`, `ui_main.cpp:1060-1069`). Both `FadeEditorPanel::presetsWritable()` (`ui_arrangement.cpp:2869-2877`) and `AdiApplication::saveFadePresets()` (`ui_main.cpp:1073-1077`) refuse to overwrite and report `kUnreadableRefusal`. Write/rename errors remove `fade-presets.json.new` (`ui_main.cpp:1087-1100`).
- Saving under an existing name turns `Save` into `Replace` (`replacing_ = name`), prints the Status Bar confirmation prompt, only overwrites on the second press, and withdraws back to `Save` when another name is entered or `fillPresets()` runs (`ui_arrangement.cpp:2375-2405, 2878-2883`).

| # | Minor presets gap | File and line (`2ed0d944c`) | Scenario & proving test |
|---|---|---|---|
| 4.1 | **`FadePresets::fromJson` does not check `saved.at("shape").is_array()` (unlike `clip_fade_shapes::parse`).** | `src/adi/ui/fade_presets.hpp:38-41` | Verified live against `fade_presets.hpp` with `g++ -std=c++20`: loading `{"version":1,"presets":{"obj":{"shape":{"a":{"position":0,"gain":0,"tension":0},"b":{"position":1,"gain":1,"tension":0}},"length":100,"unit":"ms"}}}` returned `unreadable=0, names=1` because `nlohmann::json` range-`for` iterates an object's values without throwing. Next Save would rewrite `"shape"` as an array and drop object keys. Calling `clip_fade_shapes::parse(saved.at("shape"))` directly fixes this and also enforces exact 3-field numeric point objects. |

---

### 5. Hollow / weakened tests & cross-compiler safety (MSVC `/W4 /WX`, Apple clang FMA, GCC `-Werror`)

- **GCC `-Werror` & Clang `-Werror`:** Clean across all 6 headless suites built (`-DADI_WERROR=ON`) and both `g++` and `clang++` syntax/compile checks of `fade_presets.hpp`, `fade_edits.hpp`, `waveform.hpp`.
- **MSVC `/W4 /WX` (static audit):** `07124214` fixed the `button` shadowing (`C4456`); static scan of `origin/land/basics-1204a..origin/land/basics-1204b` in `src/juce/*` and `tests/test_ui_shell.cpp` found no new shadowing (`C4456-C4459`) or narrowing (`C4244/C4267`) warnings.

| # | Test / FMA defect | File and line (`2ed0d944c`) | Scenario & why it fails / weakens coverage |
|---|---|---|---|
| 5.1 | **Exact floating `==` in `test_automation_splice_store.cpp:874` (missing `69d98cf3`).** | `tests/test_automation_splice_store.cpp:874` | `land/basics-1204b` merged `72a34a58` before `69d98cf3` landed on `origin/land/basics-1204a`, so `engine::valueAt(compiled,at(quarter))==knot` is still exact on `2ed0d944c` and vulnerable to Apple clang FMA (see 1.1). |
| 5.2 | **Exact floating `==` after `mean + (x - mean) * 1.0` in `clipVolumeCurveShaping` (Apple clang FMA & IEEE-754 ULP hazard).** | `tests/test_ui_shell.cpp:23759`; `src/juce/ui_arrangement.cpp:9108` | `test_ui_shell.cpp:23759` asserts exact `now[5].db == was[5].db` after `Alt + TiltLeft`. At `ui_arrangement.cpp:9108`, `weight == 0.0` still evaluates `mean + (unshaped[i].db - mean) * (1. + (contrast - 1.) * 0.)`, which is **not** bit-exact to `unshaped[5].db` whenever `|db - mean| > |db|` (verified: `1.11e-16` mismatch) and is fused by Apple clang FMA. Fix: guard `if (weight == 0.) continue;` (or skip the formula when `weight == 0.` / `contrast == 1.`) in `ui_arrangement.cpp:9108`, or use `closeLevel(now[5].db, was[5].db)` in the test. |
| 5.3 | **Weakened assertion & coverage gaps for no-op drags and disk preset protection.** | `tests/test_ui_shell.cpp:24748` (and missing cases near `:23297, 23446, 23760`) | (a) `:24748` checks `editor->crossfadeShape(true).size() >= curveIn.size()` after a 2 px slip instead of `editor->crossfadeShape(true) == curveIn` (relying solely on `head() == unchanged` to detect point movement/insertion). (b) No test drags a Fade Editor interior point or Alt-bend out and back to start (missed 2.1), drags `Scale`/`ScaleMiddle`/`StretchTime` out and back (missed 2.3), switches Fade In -> Fade Out after setting `sharingChooser` (missed 2.2), or exercises `AdiApplication::loadFadePresets()` / `saveFadePresets()` on disk with a `chmod 000` / corrupt file. |

---

## 2026-12-04 — DF-C13 investigation & verified test patch: parallel-load test failures on `origin/main` (`daecd3f2b`)

*Scope & baseline (read-only on product/test code; patch tested in a separate scratch worktree and reset cleanly afterwards):*
- **Baseline:** `origin/main` `daecd3f2b34c12da38a321aa9d1e33b3e6a91b26` (`daecd3f2b`; PR `#867` had not landed on `origin/main` as of this run). Reference record: `adi_daw/docs/DEFERRED.md` (`DF-C13`) on `origin/win/records-1204` (`0e6166f13c`).
- **Environment:** Ubuntu 24.04 VM (2 vCPUs, 8 GB RAM), GCC 13.3.0, CMake 3.28.3, Ninja, Debug (`-DADI_WERROR=ON`), Python 3.12.16.
- **Suites investigated (all 5 from `DF-C13`):**
  1. `adi_audiogridder_transport_tests`
  2. `adi_remote_session_tests`
  3. `adi_remote_tcp_playback_tests`
  4. `adi_native_plugin_transport_tests`
  5. `adi_scan_cache_tests`
- **Sibling fixture callers also checked for zero regressions:** `adi_native_plugin_host_tests`, `adi_plugin_server_discovery_tests`, `adi_plugin_server_catalogue_tests`.

---

### 1. Every fixed-time wait in the five tests and the code they drive (`daecd3f2b`)

#### 1.1 `adi_audiogridder_transport_tests`

| File and line (`daecd3f2b`) | Wait / timeout | Role & failure mechanism under load |
|---|---|---|
| `tests/audiogridder_fixture.py:75` | `sock.settimeout(3)` in shared `listener()` | Listening socket `accept()` timeout (3 s) shared across **all 4 network suites**. If child process launch / setup takes > 3 s, `accept()` times out in the server thread; worse, `self.master` is not closed until `__exit__`. |
| `tests/audiogridder_fixture.py:107` | `self.thread.join(5)` | Server thread teardown wait in `Fixture.__exit__`. |
| `tests/audiogridder_fixture.py:123, 138, 139` | `master.settimeout(3)`, `commands.settimeout(3)`, `audio.settimeout(3)` | Per-socket read/write deadlines (3 s) on all fixture TCP sockets. |
| `tests/audiogridder_fixture.py:199, 253` | `self.stop.wait(2)` | In `state-deadline` (`:199`) and `timeout` (`:253`) modes, holds the server open only 2 s waiting for the client to time out and exit; if the client takes > 2 s, the server closes the socket early and turns a timeout test into a disconnect failure. |
| `tests/audiogridder_fixture.py:273` | `subprocess.run(..., timeout=2)` | `duplicate-binding` mode. **Direct cause of the director's Mac 2 s timeout** (`child timed out after 2 s`): `fork/exec` + dyld under `ctest -j6` exceeds 2 s. |
| `tests/audiogridder_fixture.py:278` | `subprocess.run(..., timeout=8)` | Per-mode child deadline for all 18 networked modes. |
| `tests/test_audiogridder_transport.cpp:33` | `AudioGridderEndpoint{"127.0.0.1", port, 2s, 150ms}` | `setupTimeout = 2 s` and `blockTimeout = 150 ms` applied to **every** mode (not only `"timeout"`!). Under load, a single normal PCM block (`pcm`, `params-unbound`, etc.) easily exceeds `150 ms` and fails with `"TCP operation timed out"`. |
| `tests/test_audiogridder_transport.cpp:52` | `endpoint.blockTimeout = 1500ms` | Override only for `state-deadline` mode. |
| `tests/test_audiogridder_transport.cpp:74, 103, 119` | `Clock::now() + 1s` | Control deadlines for `readParameters`, `fetchState`, and `restoreState` + `fetchState`. |
| `tests/test_audiogridder_transport.cpp:114, 116` | `restoreState(update, start + 150ms)` and `< 750ms` check | `state-deadline` mode arms a 150 ms deadline covering SET + GET + warm-up block and asserts elapsed `< 750 ms`. Under load, SET + GET alone can exceed 150 ms before warm-up starts, or thread wakeup after timeout can exceed 750 ms. |
| `tests/test_audiogridder_transport.cpp:145` | `Clock::now() - start < 1s` | Upper-bound assertion in `"timeout"` mode; fails if the OS wakes the timed-out thread > 1 s after `start`. |
| `src/juce/audiogridder_transport.hpp:20-21` | `setupTimeout{5000}`, `blockTimeout{1000}` | Product defaults (overridden by test above). |
| `src/juce/audiogridder_transport.cpp:224, 480, 502, 515, 632, 760` | Hard caps `setupTimeout <= 60s`, `blockTimeout <= 10s`; per-op deadlines | Enforces `poll`/`WSAPoll` deadlines via `src/juce/net_plugin_socket.hpp:176-192`. |

#### 1.2 `adi_remote_session_tests`

| File and line (`daecd3f2b`) | Wait / timeout | Role & failure mechanism under load |
|---|---|---|
| `tests/audiogridder_fixture.py:75, 107, 123, 138, 139` | `listener()` `settimeout(3)`, `join(5)`, socket `settimeout(3)` | **Direct cause of the director's Mac verbatim failure** (`Catalogue runtime could not be loaded for the render. ... TCP operation timed out`). `Fixture.__enter__` starts `self.master.accept()` with a **3 s timeout**, then `test_remote_session.cpp:210-291` runs 5 local SQLite/WAV/CLAP operations before connecting to `self.master`. When local prep takes > 3 s, `accept()` times out and the server thread exits, **leaving `self.master` open in the kernel listen backlog until `__exit__`**. The client's `connect()` succeeds into the orphaned backlog and hangs until `setupTimeout = 5 s` expires with `"TCP operation timed out"`. |
| `tests/run_remote_session.py:16, 39` | `subprocess.run(..., timeout=15)` | 15 s cap on `automation`, `render`, and `disconnect` steps; `render` does both local and remote renders plus SQLite/WAV work. |
| `tests/run_remote_session.py:24-33` | **Missing readiness wait** on `host` child (`Popen([executable, "host", ...])`) | Starts `Fixture` and `render` before `host` has finished `dlopen` + CLAP `prepare()`. First remote audio block stalls behind `host` startup and can trip the client's `blockTimeout` (1 s). |
| `tests/run_remote_session.py:45, 50` | `host.wait(timeout=5)` | Shutdown/kill wait on `host` child. |
| `tests/test_remote_session.cpp:305` | `makeAudioGridderProcessor({address.host, address.port}, ...)` | Uses product defaults (`setupTimeout = 5 s`, `blockTimeout = 1 s`). |
| `src/juce/audiogridder_transport.hpp:20-21`, `src/juce/audiogridder_transport.cpp:502, 515`, `src/juce/net_plugin_socket.hpp:176-192` | `5 s` setup / `1 s` block TCP deadlines | Driven by `render` / `disconnect` steps. |

#### 1.3 `adi_remote_tcp_playback_tests`

| File and line (`daecd3f2b`) | Wait / timeout | Role & failure mechanism under load |
|---|---|---|
| `tests/audiogridder_fixture.py:75, 107, 123, 138, 139` | `settimeout(3)` on `listener`/`master`/`commands`/`audio`, `join(5)` | Inherited via `LiveFixture(Fixture)`. If `player` takes > 3 s to connect or answer while stalled/contended, server dies mid-session. |
| `tests/test_remote_tcp_playback.py:31` | `self.release.wait(10)` | Server thread waits up to 10 s for the driver to release the intentional stall. |
| `tests/test_remote_tcp_playback.py:49` | `event.wait(5)` in `require_event` | Waits 5 s for `peer.stalled` or `peer.disconnected`. |
| `tests/test_remote_tcp_playback.py:69` | `messages.get(timeout=8)` | **Direct cause of the director's Mac failure** (`no message within 8 s, _queue.Empty`): waiting for the C++ driver to print each barrier command (`"arm stall"`, `"release stall"`, `"arm disconnect"`, `"wait for disconnect"`). Uncaught `_queue.Empty` omits which barrier stalled and whether `player` exited. |
| `tests/test_remote_tcp_playback.py:75, 76, 84` | `player.wait(timeout=8)`, `messages.get(timeout=2)`, `reader.join(timeout=5)` | Teardown/summary waits. |
| `tests/test_remote_tcp_playback.cpp:70` | `{"127.0.0.1", port, 5s, 10s}` | `setupTimeout = 5 s`, `blockTimeout = 10 s`. |
| `tests/test_remote_tcp_playback.cpp:120, 125` | `driveUntil`: `limit = now + 5s`, `sleep_for(1ms)` | Polls audio callbacks up to 5 s waiting for aligned output / drop / recovery; under heavy load 5 s is too short and exits with `"the TCP peer produced no aligned audio"` or `"the TCP peer failed to recover after the stalled reply"`. |
| `tests/test_remote_tcp_playback.cpp:148, 151` | `processingIssue` poll: `limit = now + 5s`, `sleep_for(1ms)` | Waits up to 5 s for `remote.processingIssue()` after peer disconnect. |
| `CMakeLists.txt:1282` | `set_tests_properties(adi_remote_tcp_playback_tests PROPERTIES TIMEOUT 40)` | Hard CTest kill at 40 s (under heavy load, patched runs reached `61.27 s`). |
| `src/juce/remote_device.cpp:27, 34, 205-208, 226-227, 269` | `kControlTimeout = 500 ms`; worker idle sleep `50 us` | Driven during `RemoteDevice::prepare` / worker loop (see §4). |

#### 1.4 `adi_native_plugin_transport_tests`

| File and line (`daecd3f2b`) | Wait / timeout | Role & failure mechanism under load |
|---|---|---|
| `tests/audiogridder_fixture.py:75` | `listener()` `settimeout(3)` | Imported by `native_plugin_fixture.py:10`; 3 s `accept()` deadline. |
| `tests/native_plugin_fixture.py:57` | `peer.settimeout(3)` | 3 s per-socket timeout. |
| `tests/native_plugin_fixture.py:110` | `finished.wait(2)` | In `"deadline"` mode, holds peer open only 2 s after sending header; races client timeout. |
| `tests/native_plugin_fixture.py:129, 132` | `subprocess.run(..., timeout=8)`, `worker.join(5)` | Per-mode child deadline (8 s) and worker thread join (5 s). |
| `tests/native_plugin_fixture.py:141, 142` | `subprocess.run(..., timeout=2)` | `loopback` and `embedded-null` modes. **Direct cause of the director's Mac 2 s timeout** (`child timed out after 2 s`). |
| `tests/test_native_plugin_transport.cpp:37` | `{{endpoint, port}, 2s, 150ms}` | `setupTimeout = 2 s`, `blockTimeout = 150 ms` applied to **every** mode (not only `"deadline"`!). Under load, normal modes like `latency` exceed 150 ms and fail with `"TCP operation timed out"` instead of `"latency"`. |
| `tests/test_native_plugin_transport.cpp:55, 69, 73, 83, 88, 91` | `Clock::now() + 1s` | Control deadlines for `readParameters`, `setParameter`, `restoreState`, `fetchState`. |
| `tests/test_native_plugin_transport.cpp:129` | `Clock::now() - start < 1s` | Upper-bound assertion in `"deadline"` mode. |
| `src/juce/native_plugin_transport.hpp:12-13`, `src/juce/native_plugin_transport.cpp:143, 195-196, 208` | `setupTimeout{5000}`, `blockTimeout{1000}`, hard caps `60 s` / `10 s` | Product transport defaults & bounds. |

#### 1.5 `adi_scan_cache_tests`

| File and line (`daecd3f2b`) | Wait / timeout | Role & failure mechanism under load |
|---|---|---|
| `tests/test_scan_cache.cpp:129, 138` | `parallel-gate`: `deadline = now + 4s`, `sleep_for(10ms)` | Four worker children spin up to 4 s waiting for all 4 `peer-*.clap.launches` markers. If worker #4 takes > 4 s to spawn, earlier peers exit 65 (`Rejected`). |
| `tests/test_scan_cache.cpp:150` | `hang`: `sleep_for(10s)` | Child sleeps 10 s without signalling readiness; if test/cancel takes > 10 s under load, child wakes and returns a valid packet instead of hanging. |
| `tests/test_scan_cache.cpp:281` (`refreshStrikes`) & `:301` (`rescanLiftsBlocks`) | `f.config.process.timeout = 500ms` | Reuses a single `500 ms` scanner for `"crash"`, `"hang"`, **and** the `"healthy"` recovery probe. Under load, `"crash"` or `"healthy"` can spuriously time out at 500 ms, or `"hang"` can be killed before line 122 (`marker << "launch\n"`), making `launches(path) < 2`. |
| `tests/test_scan_cache.cpp:672` (`strikesAndAbandonment`) | `f.config.process.timeout = 500ms` (`shortScan`) | Same `500 ms` launch-vs-kill race on `"hang"` before line 122 writes `"launch\n"`. |
| `tests/test_scan_cache.cpp:682-683` (`strikesAndAbandonment`) | `timeout = 3s`; `std::thread([&]{ sleep_for(250ms); cancel = true; })` | **Direct cause of the build PC 4 Dec failure** (`"cancellation reaps the child without a cached result or crash strike"`). Blindly fires `cancel = true` after 250 ms without waiting for the child to launch and write `marker << "launch\n"` (`:122`). If `CreateProcessW` / `fork+exec` + startup takes > 250 ms, `scan_process.cpp` cancels before the child writes `"launch\n"`, so `launches(cancelled) == 0 != 1`. Also races `timeout = 3 s` if startup exceeds 3 s. |
| `tests/test_scan_cache.cpp:811` (`waitsForRegistryWriter`) | `result.wait_for(100ms) == timeout` | Intentionally verifies that `PluginRegistry` blocks while `competing` holds `BEGIN IMMEDIATE`. Vulnerable only if OS stalls the main thread > `2000 ms` (SQLite busy timeout in `plugin_registry.cpp:170`) before `write.commit()`. |
| `src/adi/scan_process.hpp:20`, `src/adi/scan_process.cpp:34-35, 174, 215-216, 326-328, 335, 367-368` | Default `timeout = 30 s` (max `300 s`), `2 ms` poll sleep, ~1 s macOS descendant sweep | Product child-process supervisor (generous default; see §4). |
| `src/adi/plugin_registry.cpp:170`, `src/adi/scan_catalogue.cpp:46`, `src/adi/scan_prune.cpp:220, 242` | `setBusyTimeout(2000)` | SQLite lock wait = 2 s (see §4). |

---

### 2. Reproduction under load on this machine (unmodified `daecd3f2b`)

Load harness: compiled busy-loop CPU hogs (`cpu_hog`, `N` processes) plus `M` concurrent `ThreadPoolExecutor` test workers on 2 vCPUs. Every suite passed solo first (`0 hogs, 1 worker, 1 run`: `audiogridder 2.41 s`, `remote_session 2.92 s`, `tcp_playback 0.31 s`, `native_plugin 0.50 s`, `scan_cache 101.02 s` unstripped / `32.27 s` debug-stripped).

| Load profile | Suite | Unmodified (`daecd3f2b`) result | Wall time | Observed failure(s) |
|---|---|---|---|---|
| `16 hogs, 8 workers, 10 runs` | All 4 network suites | `0/10` each | `3.20–7.54 s` | Passed, but latency jumped 3–10× into the danger zone. |
| `64 hogs, 12 workers, 10 runs` | `adi_remote_session_tests` | **`9/10` FAILED** | `20.32–24.12 s` | Orphaned-backlog timeout (see verbatim capture below). |
| `64 hogs, 12 workers, 10 runs` | Other 3 network suites | `0/10` each | `13.11–19.64 s` | — |
| `80 hogs, 12 workers` (diagnostic capture) | `adi_remote_session_tests` | **FAILED** | — | **Verbatim (matches Mac word-for-word):** `Catalogue runtime could not be loaded for the render. server #7: Fixture: Catalogue runtime [clap] uid org.adi.catalogue.runtime: server plug-in VST3-12ab: TCP operation timed out` |
| `160 hogs, 12 workers, 5 runs` | `adi_remote_session_tests` | **`5/5` FAILED** | `42.47–46.84 s` | `TCP operation timed out` (orphaned listen socket after 3 s `accept()` timeout). |
| `160 hogs, 12 workers, 5 runs` | `adi_remote_tcp_playback_tests` | **`1/5` FAILED** | `30.72 s` | `"the TCP peer produced no aligned audio"` (`driveUntil` 5 s timeout) -> driver exited early -> Python `expected driver command 'arm stall', received None`. |
| `160 hogs, 12 workers, 5 runs` | `adi_audiogridder_transport_tests`, `adi_native_plugin_transport_tests` | `0/5` each | `23–36 s` | — |
| `240 hogs, 10 workers, 5 runs` | `adi_audiogridder_transport_tests` | **`2/5` FAILED** | `34.77–59.03 s` | Modes `'pcm'` and `'params-unbound'` exited 1 (`150 ms` `blockTimeout` tripped on normal blocks). |
| `240 hogs, 10 workers, 5 runs` | `adi_remote_tcp_playback_tests` | **`2/5` FAILED** | `36.02–41.77 s` | `"the TCP peer failed to recover after the stalled reply"` (`driveUntil` 5 s timeout) and `"the TCP peer produced no aligned audio"`. |
| `240 hogs, 10 workers, 5 runs` | `adi_native_plugin_transport_tests` | **`1/5` FAILED** | `43.42–50.94 s` | Mode `'latency'` exited 1 (`150 ms` `blockTimeout` tripped before latency check). |
| `4 hogs, 2 workers, 2 runs` (unstripped 172 MB Debug) | `adi_scan_cache_tests` | `0/2` | `319.18–320.76 s` | Did not trip the 250 ms race on Linux (`fork+exec` of a page-cached ELF is ~5 ms; `-O0` BLAKE3 hashing of the 172 MB binary ~25× dominates wall time). |
| `32 hogs, 2 workers, 2 runs` (stripped 25 MB Debug) | `adi_scan_cache_tests` | `0/2` | `267.00–267.58 s` | Still `< 250 ms` for Linux `fork+exec` at 16× oversubscription (unlike Windows `CreateProcessW` + AV or >80× load), though the `sleep_for(250ms)` race at `test_scan_cache.cpp:683` vs `:122` is provably deterministic whenever child startup exceeds 250 ms. |

---

### 3. Event-driven replacements & exact proposed patch

#### What event each wait should wait for instead (with generous deadlock guards)

1. **`tests/audiogridder_fixture.py` (`listener`, `accept_until`, `Fixture`, `run_mode`):**
   - Replace bare `accept()` with `accept_until(sock, stop, label, timeout=30.0)` polling in `100 ms` slices so shutdown (`stop.is_set()`) wakes the server thread promptly (`PeerStopped`) while an actual connection is waited on up to a 30 s (or 60 s for `run_remote_session.py`) deadlock guard naming the exact mode/socket.
   - Always close `self.master` in `Fixture.run()`'s `finally` block (as well as `__exit__`) so an aborted/timed-out server never leaves an orphaned listen backlog for clients to connect into and hang.
   - Raise `stop.wait(2)` -> `stop.wait(30)` (with explicit `TimeoutError` if the client never finishes), `join(5)` -> `join(30)`, `io_timeout=30.0`, and `subprocess.run` child timeout `2 s / 8 s` -> `30 s` via `run_mode(...)` naming the timed-out mode.
2. **`tests/test_audiogridder_transport.cpp`:**
   - Keep `setupTimeout = 30 s` and `blockTimeout = 10 s` for all non-timeout modes; arm a short `blockTimeout` (`250 ms`) **only** for `mode == "timeout"`.
   - Raise normal control deadlines `1 s` -> `10 s`.
   - In `state-deadline`, use `start + 1s` against `blockTimeout = 10s` (with upper-bound guard `< 6s`) — still proves `settleState` obeys the caller's deadline rather than `blockTimeout`, without failing when SET + GET takes > 150 ms under load. Raise `"timeout"` upper-bound guard `< 1s` -> `< 5s`.
3. **`tests/run_remote_session.py` & `tests/test_remote_session.cpp`:**
   - Add an explicit `"READY\n"` handshake: `hostFixture` (`test_remote_session.cpp`) writes and flushes `"READY\n"` to `stdout` right after `instance->prepare(...)`, and `run_remote_session.py` waits for `"READY\n"` via portable daemon-thread `wait_for_ready(host, timeout=30.0)` before opening `Fixture` or starting `render`.
   - Pass `io_timeout=60.0` to `Fixture`, `timeout=60.0` to `run_step(...)`, `30 s` to `host.wait(...)`, and `{address.host, address.port, 30s, 10s}` to `makeAudioGridderProcessor(...)`.
4. **`tests/test_remote_tcp_playback.py`, `tests/test_remote_tcp_playback.cpp`, `CMakeLists.txt`:**
   - Pass `io_timeout=30.0` to `LiveFixture`; raise `release.wait(10)` -> `30 s`, `require_event` `5 s` -> `30 s`, `messages.get(8)` -> `30 s` (catching `queue.Empty` and naming the expected barrier command plus `player.poll()`), `player.wait(8)` -> `30 s`, `messages.get(2)` -> `15 s`, `reader.join(5)` -> `15 s`.
   - Raise C++ `setupTimeout` `5 s` -> `30 s` and `driveUntil` / `processingIssue` deadlock guards `5 s` -> `30 s`.
   - Raise CTest `TIMEOUT 40` -> `TIMEOUT 120` in `CMakeLists.txt:1282`.
5. **`tests/native_plugin_fixture.py` & `tests/test_native_plugin_transport.cpp`:**
   - Use `accept_until` + `finally: server.close()` in `native_plugin_fixture.py`, `peer.settimeout(30)`, `finished.wait(30)` (with named `TimeoutError`), `worker.join(30)`, and `run_mode(..., timeout=30.0)` (replacing both `2 s` and `8 s` subprocess timeouts).
   - In `test_native_plugin_transport.cpp`, use `30 s` `setupTimeout` and `10 s` `blockTimeout` everywhere except `mode == "deadline"` (`250 ms`, upper bound `< 5s`), and `10 s` control deadlines.
6. **`tests/test_scan_cache.cpp`:**
   - Replace the `250 ms` blind sleep in `strikesAndAbandonment` cancellation (`:683`) with waiting for an explicit child-readiness file (`cancel.clap.ready`, written by `hang` mode right after `marker << "launch\n"` is flushed and closed), paired with an early-exit `probeDone` flag, a `30 s` deadlock guard, `process.timeout = 30 s`, and an explicit `check(sawReady, "cancellation child signalled ready before cancel fired")`.
   - Raise `hang` sleep `10 s` -> `60 s` and `parallel-gate` deadlock guard `4 s` -> `30 s`.
   - In `refreshStrikes` and `rescanLiftsBlocks`, keep the default `30 s` timeout for `"crash"` and `"healthy"` probes and use a dedicated `1500 ms` scanner **only** for the intentional `"hang"` strike probes (and raise `shortScan` in `strikesAndAbandonment` from `500 ms` -> `1500 ms` so child launch + `"launch\n"` marker never races the reaper).

#### Exact proposed unified diff (cleanly applies to `daecd3f2b`, zero `-DADI_WERROR=ON` warnings, zero `python3 -B -W error` warnings)

```diff
diff --git a/adi_daw/CMakeLists.txt b/adi_daw/CMakeLists.txt
index dee65ce1..f07fa326 100644
--- a/adi_daw/CMakeLists.txt
+++ b/adi_daw/CMakeLists.txt
@@ -1279,7 +1279,7 @@ if(Python3_Interpreter_FOUND)
     add_test(NAME adi_remote_tcp_playback_tests COMMAND "${Python3_EXECUTABLE}" -B -W error
         "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_remote_tcp_playback.py"
         "$<TARGET_FILE:adi_remote_tcp_playback_tests>")
-    set_tests_properties(adi_remote_tcp_playback_tests PROPERTIES TIMEOUT 40)
+    set_tests_properties(adi_remote_tcp_playback_tests PROPERTIES TIMEOUT 120)

     add_executable(adi_native_plugin_transport_tests tests/test_native_plugin_transport.cpp)
     target_link_libraries(adi_native_plugin_transport_tests PRIVATE adi_core adi_warnings)
diff --git a/adi_daw/tests/audiogridder_fixture.py b/adi_daw/tests/audiogridder_fixture.py
index 93b1ff76..c9db23cc 100644
--- a/adi_daw/tests/audiogridder_fixture.py
+++ b/adi_daw/tests/audiogridder_fixture.py
@@ -9,6 +9,11 @@ import struct
 import subprocess
 import sys
 import threading
+import time
+
+
+class PeerStopped(Exception):
+    """Raised when a test fixture stops before an expected connection arrives."""


 def read(sock, size):
@@ -70,19 +75,33 @@ def gain(samples):
     return b"".join(struct.pack("<f", value * 0.5) for (value,) in struct.iter_unpack("<f", samples))


-def listener():
+def listener(timeout=30.0):
     sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
-    sock.settimeout(3)
+    sock.settimeout(timeout)
     sock.bind(("127.0.0.1", 0))
     sock.listen(4)
     return sock


+def accept_until(sock, stop, label, timeout=30.0):
+    """Accept one connection, waking promptly on stop and naming deadlock timeouts."""
+    deadline = time.monotonic() + timeout
+    sock.settimeout(0.1)
+    while True:
+        if stop.is_set():
+            raise PeerStopped(f"{label} stopped before a connection arrived")
+        try:
+            return sock.accept()[0]
+        except socket.timeout:
+            if time.monotonic() >= deadline:
+                raise TimeoutError(f"{label} timed out waiting {timeout:g} s for a connection") from None
+
+
 class Fixture:
     """One session with one independently checked v13 stream."""

     def __init__(self, *, mode="pcm", process_pcm=gain, expect_note=True, latency=7,
-                 expected_token="VST3-12ab", expected_frames=64, fail_after=None):
+                 expected_token="VST3-12ab", expected_frames=64, fail_after=None, io_timeout=30.0):
         self.mode = mode
         self.process_pcm = process_pcm
         self.expect_note = expect_note
@@ -90,13 +109,14 @@ class Fixture:
         self.expected_token = expected_token
         self.expected_frames = expected_frames
         self.fail_after = fail_after
+        self.io_timeout = io_timeout
         self.stop = threading.Event()
         self.error = None
         self.blocks = 0
         self.warmups = 0

     def __enter__(self):
-        self.master = listener()
+        self.master = listener(self.io_timeout)
         self.port = self.master.getsockname()[1]
         self.thread = threading.Thread(target=self.run, daemon=True)
         self.thread.start()
@@ -104,23 +124,28 @@ class Fixture:

     def __exit__(self, exc_type, _exc, _tb):
         self.stop.set()
-        self.thread.join(5)
+        self.thread.join(30)
         self.master.close()
         if exc_type is None:
             if self.thread.is_alive():
-                raise RuntimeError("stock v13 fixture thread did not exit")
+                raise RuntimeError("stock v13 fixture thread did not exit within 30 s")
             if self.error is not None:
                 raise self.error

     def run(self):
         try:
             self.session()
+        except PeerStopped:
+            pass
         except Exception as error:
             self.error = error
+        finally:
+            self.master.close()

     def session(self):
-        with self.master.accept()[0] as master, listener() as worker:
-            master.settimeout(3)
+        with accept_until(self.master, self.stop, f"stock v13 master ({self.mode})", self.io_timeout) as master, \
+                listener(self.io_timeout) as worker:
+            master.settimeout(self.io_timeout)
             request = read(master, 64)
             format_fields = struct.unpack_from("<iiiidi?", request)
             assert format_fields == (13, 2, 2, 0, 48000.0, self.expected_frames, False), format_fields
@@ -133,10 +158,12 @@ class Fixture:
                 return
             with ExitStack() as stack:
                 commands, _, audio, _ = (
-                    stack.enter_context(worker.accept()[0]) for _ in range(4)
+                    stack.enter_context(accept_until(
+                        worker, self.stop, f"stock v13 worker #{index} ({self.mode})", self.io_timeout))
+                    for index in range(4)
                 )
-                commands.settimeout(3)
-                audio.settimeout(3)
+                commands.settimeout(self.io_timeout)
+                audio.settimeout(self.io_timeout)
                 audio.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                 # A MessagePack map of the unsolicited catalogue. The caller of
                 # the native transport already chose its server token.
@@ -196,7 +223,8 @@ class Fixture:
         assert struct.unpack_from("<q", position, 96)[0] == 0, "warm-up carries transport"
         self.warmups += 1
         if self.mode == "state-deadline":
-            self.stop.wait(2)
+            if not self.stop.wait(30):
+                raise TimeoutError("client did not finish state-deadline mode within 30 s")
             return
         # A nonzero warm-up reply must stay outside the user's timeline.
         audio.sendall(struct.pack("<4i", 2, self.expected_frames, 0, self.latency) +
@@ -250,7 +278,8 @@ class Fixture:
             self.blocks += 1
             if self.mode == "timeout":
                 audio.sendall(struct.pack("<i", channels))
-                self.stop.wait(2)
+                if not self.stop.wait(30):
+                    raise TimeoutError("client did not finish timeout mode within 30 s")
                 return
             if self.mode == "shape":
                 audio.sendall(struct.pack("<4i", channels, frames + 1, 0, self.latency))
@@ -269,13 +298,20 @@ class Fixture:
             audio.sendall(response[7:])


+def run_mode(binary, port, mode, timeout=30.0):
+    try:
+        subprocess.run([binary, str(port), mode], check=True, timeout=timeout)
+    except subprocess.TimeoutExpired as exc:
+        raise TimeoutError(f"audiogridder transport mode {mode!r} timed out after {timeout:g} s") from exc
+
+
 def main():
-    subprocess.run([sys.argv[1], "1", "duplicate-binding"], check=True, timeout=2)
+    run_mode(sys.argv[1], 1, "duplicate-binding")
     for mode in ("pcm", "version", "control", "unknown", "shape", "latency", "nonfinite", "timeout", "disconnect",
                  "state", "initial-state", "state-deadline", "bad-state", "catalogue", "bad-catalogue",
                  "params", "bad-param-reply", "params-unbound"):
         with Fixture(mode=mode, fail_after=0 if mode == "disconnect" else None) as server:
-            subprocess.run([sys.argv[1], str(server.port), mode], check=True, timeout=8)
+            run_mode(sys.argv[1], server.port, mode)
         expected_blocks = 0 if mode in ("version", "control", "unknown", "disconnect", "bad-state", "state-deadline",
                                         "catalogue", "bad-catalogue") else 1
         assert server.blocks == expected_blocks, (mode, server.blocks)
diff --git a/adi_daw/tests/native_plugin_fixture.py b/adi_daw/tests/native_plugin_fixture.py
index c238cccd..3232e5c2 100644
--- a/adi_daw/tests/native_plugin_fixture.py
+++ b/adi_daw/tests/native_plugin_fixture.py
@@ -7,7 +7,7 @@ import subprocess
 import sys
 import threading

-from audiogridder_fixture import listener, read
+from audiogridder_fixture import PeerStopped, accept_until, listener, read


 ENVELOPE = struct.Struct("<4sHHII")
@@ -53,8 +53,8 @@ def process(block, sequence):


 def session(server, mode, finished):
-    with server.accept()[0] as peer:
-        peer.settimeout(3)
+    with accept_until(server, finished, f"native peer ({mode})", 30.0) as peer:
+        peer.settimeout(30)
         command, hello = receive(peer)
         rate, channels, frames, flags, id_bytes = struct.unpack_from("<dIIII", hello)
         assert (command, rate, channels, frames, flags, id_bytes) == (1, 48000, 2, 64, 1, 22)
@@ -107,11 +107,19 @@ def session(server, mode, finished):
                         result + response_event)
             if mode == "deadline":
                 peer.sendall(ENVELOPE.pack(b"ADPS", 1, 4, len(response), 0))
-                finished.wait(2)
+                if not finished.wait(30):
+                    raise TimeoutError("native client did not finish deadline mode within 30 s")
                 return
             send(peer, 4, response)


+def run_mode(binary, port, mode, timeout=30.0):
+    try:
+        subprocess.run([binary, str(port), mode], check=True, timeout=timeout)
+    except subprocess.TimeoutExpired as exc:
+        raise TimeoutError(f"native plug-in transport mode {mode!r} timed out after {timeout:g} s") from exc
+
+
 def check_case(binary, mode):
     with listener() as server:
         errors = []
@@ -120,26 +128,30 @@ def check_case(binary, mode):
         def serve():
             try:
                 session(server, mode, finished)
+            except PeerStopped:
+                pass
             except Exception as error:
                 errors.append(error)
+            finally:
+                server.close()

         worker = threading.Thread(target=serve, daemon=True)
         worker.start()
         try:
-            subprocess.run([binary, str(server.getsockname()[1]), mode], check=True, timeout=8)
+            run_mode(binary, server.getsockname()[1], mode)
         finally:
             finished.set()
-            worker.join(5)
+            worker.join(30)
             if worker.is_alive():
-                raise RuntimeError("native test peer did not exit")
+                raise RuntimeError(f"native test peer ({mode}) did not exit within 30 s")
             if errors:
                 raise errors[0]


 def main():
     binary = sys.argv[1]
-    subprocess.run([binary, "1", "loopback"], check=True, timeout=2)
-    subprocess.run([binary, "1", "embedded-null"], check=True, timeout=2)
+    run_mode(binary, 1, "loopback")
+    run_mode(binary, 1, "embedded-null")
     for mode in ("pcm", "version", "refused", "state-failure", "sequence", "latency", "deadline",
                  "parameters", "parameters-corrupt", "parameters-refused", "parameters-bad-set"):
         check_case(binary, mode)
diff --git a/adi_daw/tests/run_remote_session.py b/adi_daw/tests/run_remote_session.py
index 1f0b8c15..8a3de60d 100644
--- a/adi_daw/tests/run_remote_session.py
+++ b/adi_daw/tests/run_remote_session.py
@@ -7,13 +7,36 @@ import shutil
 import subprocess
 import sys
 import tempfile
+import threading

 from audiogridder_fixture import Fixture


+def wait_for_ready(host, timeout=30.0):
+    token = []
+
+    def reader():
+        token.append(host.stdout.read(6))
+
+    thread = threading.Thread(target=reader, daemon=True)
+    thread.start()
+    thread.join(timeout)
+    if thread.is_alive():
+        raise TimeoutError(f"fixture CLAP host did not signal ready within {timeout:g} s")
+    if not token or token[0] != b"READY\n":
+        raise RuntimeError(f"fixture CLAP host failed before ready (exit={host.poll()}, got={token!r})")
+
+
+def run_step(command, label, timeout=60.0):
+    try:
+        subprocess.run(command, check=True, timeout=timeout)
+    except subprocess.TimeoutExpired as exc:
+        raise TimeoutError(f"remote session step {label!r} timed out after {timeout:g} s") from exc
+
+
 def main():
     executable, plugin = sys.argv[1:]
-    subprocess.run([executable, "automation"], check=True, timeout=15)
+    run_step([executable, "automation"], "automation")
     with tempfile.TemporaryDirectory(prefix="adi-remote-session-") as directory:
         copy = Path(directory) / Path(plugin).name
         binary = copy
@@ -24,6 +47,8 @@ def main():
         with subprocess.Popen([executable, "host", str(copy)], stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE) as host:
             try:
+                wait_for_ready(host)
+
                 def process(samples):
                     host.stdin.write(samples)
                     host.stdin.flush()
@@ -34,20 +59,19 @@ def main():

                 for mode, fail_after in (("render", None), ("disconnect", 7)):
                     with Fixture(process_pcm=process, expect_note=False, latency=0,
-                                 fail_after=fail_after) as server:
-                        subprocess.run([executable, mode, str(copy), str(server.port)],
-                                       check=True, timeout=15)
+                                 fail_after=fail_after, io_timeout=60.0) as server:
+                        run_step([executable, mode, str(copy), str(server.port)], mode)
                     if fail_after is None and server.blocks < 10:
                         raise RuntimeError("the fixture played too few blocks for the comparison")
                     if fail_after is not None and server.blocks != fail_after:
                         raise RuntimeError("the fixture did not produce the requested disconnect")
                 host.stdin.close()
-                if host.wait(timeout=5) != 0:
+                if host.wait(timeout=30) != 0:
                     raise RuntimeError("the fixture CLAP process did not exit successfully")
             finally:
                 if host.poll() is None:
                     host.kill()
-                    host.wait(timeout=5)
+                    host.wait(timeout=30)


 if __name__ == "__main__":
diff --git a/adi_daw/tests/test_audiogridder_transport.cpp b/adi_daw/tests/test_audiogridder_transport.cpp
index 5205222b..17d06844 100644
--- a/adi_daw/tests/test_audiogridder_transport.cpp
+++ b/adi_daw/tests/test_audiogridder_transport.cpp
@@ -30,8 +30,11 @@ int main(int argc, char** argv) {
         return 2;

     using namespace std::chrono_literals;
-    adi::device::AudioGridderEndpoint endpoint{"127.0.0.1", port, 2s, 150ms};
     const std::string_view mode(argv[2]);
+    // Generous ceilings guard against hangs; only the timeout modes intentionally
+    // arm short deadlines so a loaded machine does not trip unrelated checks.
+    adi::device::AudioGridderEndpoint endpoint{
+        "127.0.0.1", port, 30s, mode == "timeout" ? 250ms : 10s};
     if (mode == "catalogue" || mode == "bad-catalogue") {
         std::vector<adi::device::AudioGridderCatalogueEntry> entries{{"original", "Cached row", "vst3", false}};
         std::string error;
@@ -49,7 +52,6 @@ int main(int argc, char** argv) {
         return check(exact, "stock catalogue did not preserve two eligible metadata rows") ? 0 : 1;
     }
     const auto initialState = mode == "initial-state" ? "4..nx+G." : "";
-    if (mode == "state-deadline") endpoint.blockTimeout = 1500ms;
     adi::device::AudioGridderPlugin plugin{mode == "unknown" ? "VST3-400" : "VST3-12ab", "Stereo", initialState};
     if (mode == "params" || mode == "bad-param-reply")
         plugin.parameterBindings = {{1, "440"}, {2, "441"}, {4, "442"}};
@@ -71,7 +73,7 @@ int main(int argc, char** argv) {
         return 1;

     if (mode == "params" || mode == "bad-param-reply" || mode == "params-unbound") {
-        const auto deadline = std::chrono::steady_clock::now() + 1s;
+        const auto deadline = std::chrono::steady_clock::now() + 10s;
         std::vector<adi::device::RemoteParameter> controls(1);
         controls[0].descriptor.id = "cached";
         const bool read = processor->readParameters(controls, deadline, error);
@@ -100,7 +102,7 @@ int main(int argc, char** argv) {
     }

     if (mode == "state" || mode == "bad-state" || mode == "state-deadline") {
-        const auto deadline = std::chrono::steady_clock::now() + 1s;
+        const auto deadline = std::chrono::steady_clock::now() + 10s;
         std::vector<std::uint8_t> state;
         const bool fetched = processor->fetchState(state, deadline, error);
         if (mode == "bad-state")
@@ -111,12 +113,14 @@ int main(int argc, char** argv) {
         const std::vector<std::uint8_t> update{4, 128, 11, 222, 3};
         if (mode == "state-deadline") {
             const auto start = std::chrono::steady_clock::now();
-            const auto result = processor->restoreState(update, start + 150ms, error);
+            // blockTimeout is 10 s; a 1 s state deadline still proves settleState
+            // honors the caller's deadline while leaving room for SET+GET under load.
+            const auto result = processor->restoreState(update, start + 1s, error);
             return check(!result && error.find("timed out") != std::string::npos &&
-                         std::chrono::steady_clock::now() - start < 750ms,
+                         std::chrono::steady_clock::now() - start < 6s,
                          "stock warm-up exceeded the original state deadline") ? 0 : 1;
         }
-        const auto next = std::chrono::steady_clock::now() + 1s;
+        const auto next = std::chrono::steady_clock::now() + 10s;
         if (!check(processor->restoreState(update, next, error) && processor->fetchState(state, next, error) &&
                    state == update, "restored stock state did not round-trip")) return 1;
         std::puts("stock v13 loopback fixture: restored and captured five exact state bytes");
@@ -142,7 +146,7 @@ int main(int argc, char** argv) {
     const bool exchanged = processor->exchange(block, output, error);
     if (mode == "timeout")
         return check(!exchanged && error.find("timed out") != std::string::npos &&
-                     std::chrono::steady_clock::now() - start < 1s, error.c_str()) ? 0 : 1;
+                     std::chrono::steady_clock::now() - start < 5s, error.c_str()) ? 0 : 1;
     if (mode == "disconnect")
         return check(!exchanged && error.find("closed the connection") != std::string::npos, error.c_str()) ? 0 : 1;
     if (mode == "shape" || mode == "latency" || mode == "nonfinite")
diff --git a/adi_daw/tests/test_native_plugin_transport.cpp b/adi_daw/tests/test_native_plugin_transport.cpp
index c28123d3..eb2692a4 100644
--- a/adi_daw/tests/test_native_plugin_transport.cpp
+++ b/adi_daw/tests/test_native_plugin_transport.cpp
@@ -34,8 +34,10 @@ int main(int argc, char** argv) {

     std::string endpoint = mode == "loopback" ? "192.0.2.1" : "127.0.0.1";
     if (mode == "embedded-null") endpoint.append("\0.example", 9);
-    adi::device::NativePluginProcessor transport({{endpoint, port}, 2s, 150ms},
-                                               {"org.adi.native-fixture"});
+    // Generous ceilings guard against hangs; only deadline mode arms a short block timeout.
+    adi::device::NativePluginProcessor transport(
+        {{endpoint, port}, 30s, mode == "deadline" ? 250ms : 10s},
+        {"org.adi.native-fixture"});
     std::int32_t latency = 0;
     std::string error;
     const bool prepared = transport.prepare(48000, 2, 64, true, latency, error);
@@ -52,7 +54,7 @@ int main(int argc, char** argv) {
     if (mode.starts_with("parameter")) {
         std::vector<RemoteParameter> parameters(1);
         parameters.front().selector = 3;
-        const bool read = transport.readParameters(parameters, Clock::now() + 1s, error);
+        const bool read = transport.readParameters(parameters, Clock::now() + 10s, error);
         if (mode == "parameters-corrupt") {
             return check(!read && parameters.size() == 1 && parameters.front().selector == 3,
                          "a duplicate selector leaves the caller's manifest intact") ? 0 : 1;
@@ -66,11 +68,11 @@ int main(int argc, char** argv) {
                    parameters.front().current.normalized == .25,
                    "native parameter bounds and stable CLAP ID")) return 1;
         double applied = -1;
-        const bool set = transport.setParameter(1500, .625, applied, Clock::now() + 1s, error);
+        const bool set = transport.setParameter(1500, .625, applied, Clock::now() + 10s, error);
         if (mode == "parameters-refused") {
             if (!check(!set && applied == -1 && error.find("refused") != std::string::npos,
                        "refused parameter writes leave the current value intact")) return 1;
-            return check(transport.readParameters(parameters, Clock::now() + 1s, error),
+            return check(transport.readParameters(parameters, Clock::now() + 10s, error),
                          "an ordinary control refusal leaves the connection usable") ? 0 : 1;
         }
         if (mode == "parameters-bad-set") {
@@ -80,15 +82,15 @@ int main(int argc, char** argv) {
         return check(set && applied == .5, "the owner receives the hosted plug-in's applied value") ? 0 : 1;
     }
     std::vector<RemoteParameter> legacy(1);
-    if (!check(transport.readParameters(legacy, Clock::now() + 1s, error) && legacy.empty(),
+    if (!check(transport.readParameters(legacy, Clock::now() + 10s, error) && legacy.empty(),
                "a peer without parameter support needs no extra command")) return 1;

     const std::vector<std::uint8_t> saved{0, 255, 42, 0};
     if (mode == "pcm" || mode == "state-failure") {
-        if (!check(transport.supportsState() && transport.restoreState(saved, Clock::now() + 1s, error),
+        if (!check(transport.supportsState() && transport.restoreState(saved, Clock::now() + 10s, error),
                    error.c_str())) return 1;
         std::vector<std::uint8_t> read{17, 19};
-        const bool fetched = transport.fetchState(read, Clock::now() + 1s, error);
+        const bool fetched = transport.fetchState(read, Clock::now() + 10s, error);
         if (mode == "state-failure") {
             if (!check(!fetched && read == std::vector<std::uint8_t>({17, 19}),
                        "failed state read changed cached bytes")) return 1;
@@ -126,7 +128,7 @@ int main(int argc, char** argv) {
     const bool processed = transport.exchangeWithEvents(block, output, replyEvents, error);
     if (mode == "sequence" || mode == "latency" || mode == "deadline") {
         const bool explained = mode == "deadline" ? error.find("timed out") != std::string::npos &&
-                                                     Clock::now() - start < 1s
+                                                     Clock::now() - start < 5s
                                                   : error.find(mode) != std::string::npos;
         return check(!processed && explained && output[3] == -10 && replyEvents.empty(),
                      error.c_str()) ? 0 : 1;
diff --git a/adi_daw/tests/test_remote_session.cpp b/adi_daw/tests/test_remote_session.cpp
index bf9b0c6c..10357c2d 100644
--- a/adi_daw/tests/test_remote_session.cpp
+++ b/adi_daw/tests/test_remote_session.cpp
@@ -68,6 +68,9 @@ int hostFixture(const std::string& path) {
     auto instance = loadFixture(host, path, error);
     require(instance != nullptr, error);
     instance->prepare(sampleRate, blockSize);
+    constexpr std::string_view ready = "READY\n";
+    require(std::fwrite(ready.data(), 1, ready.size(), stdout) == ready.size() && std::fflush(stdout) == 0,
+            "fixture could not signal readiness");
     std::array<float, 2 * blockSize> input{}, output{};
     std::array<const float*, 2> in{input.data(), input.data() + blockSize};
     std::array<float*, 2> out{output.data(), output.data() + blockSize};
@@ -299,10 +302,11 @@ int testRender(const std::string& path, std::uint16_t port, bool expectDisconnec
                 identity.format != "clap" || identity.uid != fixtureId) return {};
             return net::PluginServerBinding{"fixture-connection", "fixture-server",
                 [](const net::PluginServerAddress& address) {
+                    using namespace std::chrono_literals;
                     // The v13 loopback fixture maps this token to the test CLAP child.
                     device::AudioGridderPlugin plugin;
                     plugin.serverToken = "VST3-12ab";
-                    return device::makeAudioGridderProcessor({address.host, address.port}, std::move(plugin));
+                    return device::makeAudioGridderProcessor({address.host, address.port, 30s, 10s}, std::move(plugin));
                 }};
         },
         [&](const Store&, const net::PluginHostingScope& scope) -> net::PluginHostingLease {
diff --git a/adi_daw/tests/test_remote_tcp_playback.cpp b/adi_daw/tests/test_remote_tcp_playback.cpp
index ff7e1ca4..3d843984 100644
--- a/adi_daw/tests/test_remote_tcp_playback.cpp
+++ b/adi_daw/tests/test_remote_tcp_playback.cpp
@@ -67,7 +67,7 @@ int main(int argc, char** argv) {
     if (parsed.ec != std::errc{} || parsed.ptr != end || port == 0) return 2;

     auto processor = device::makeAudioGridderProcessor(
-        {"127.0.0.1", port, 5s, 10s}, {"VST3-12ab", "Stereo"});
+        {"127.0.0.1", port, 30s, 10s}, {"VST3-12ab", "Stereo"});
     device::RemoteDevice remote({"vst3", "tcp-test", "TCP Fixture Gain", "ADI", "1"},
                                 2, std::move(processor));
     device::DeviceNode wet(remote);
@@ -117,7 +117,7 @@ int main(int argc, char** argv) {
         return Block::Invalid;
     };
     const auto driveUntil = [&](Block target) {
-        const auto limit = std::chrono::steady_clock::now() + 5s;
+        const auto limit = std::chrono::steady_clock::now() + 30s;
         while (std::chrono::steady_clock::now() < limit) {
             const auto result = callback();
             if (result == target) return true;
@@ -145,7 +145,7 @@ int main(int argc, char** argv) {
         callback() == Block::Invalid ||
         !barrier("wait for disconnect")) return 1;

-    const auto limit = std::chrono::steady_clock::now() + 5s;
+    const auto limit = std::chrono::steady_clock::now() + 30s;
     while (remote.processingIssue().empty() && std::chrono::steady_clock::now() < limit) {
         if (callback() == Block::Invalid) return 1;
         std::this_thread::sleep_for(1ms);
diff --git a/adi_daw/tests/test_remote_tcp_playback.py b/adi_daw/tests/test_remote_tcp_playback.py
index c67f606e..31b9ba80 100644
--- a/adi_daw/tests/test_remote_tcp_playback.py
+++ b/adi_daw/tests/test_remote_tcp_playback.py
@@ -2,7 +2,7 @@
 # SPDX-License-Identifier: GPL-3.0-or-later
 """Drive a v13 loopback peer through a stall, recovery and disconnect."""

-from queue import Queue
+from queue import Empty, Queue
 import subprocess
 import sys
 from threading import Event, Thread
@@ -16,7 +16,7 @@ class PeerDisconnect(Exception):

 class LiveFixture(Fixture):
     def __init__(self):
-        super().__init__(process_pcm=self.process_live_pcm, expect_note=False, latency=0)
+        super().__init__(process_pcm=self.process_live_pcm, expect_note=False, latency=0, io_timeout=30.0)
         self.stall_armed = Event()
         self.stalled = Event()
         self.release = Event()
@@ -28,8 +28,8 @@ class LiveFixture(Fixture):
             raise PeerDisconnect
         if self.stall_armed.is_set() and not self.stalled.is_set():
             self.stalled.set()
-            if not self.release.wait(10):
-                raise TimeoutError("TCP playback driver did not release the stalled reply")
+            if not self.release.wait(30):
+                raise TimeoutError("TCP playback driver did not release the stalled reply within 30 s")
         return gain(pcm)

     def session(self):
@@ -46,8 +46,8 @@ def copy_messages(stream, messages):


 def require_event(event, name):
-    if not event.wait(5):
-        raise TimeoutError(f"TCP fixture never reached {name}")
+    if not event.wait(30):
+        raise TimeoutError(f"TCP fixture never reached {name} within 30 s")


 def main():
@@ -66,14 +66,22 @@ def main():
                     ("wait for disconnect", lambda: require_event(peer.disconnected, "the disconnect")),
                 )
                 for expected, action in commands:
-                    actual = messages.get(timeout=8)
+                    try:
+                        actual = messages.get(timeout=30)
+                    except Empty as exc:
+                        raise TimeoutError(
+                            f"TCP playback driver did not send {expected!r} within 30 s (exit={player.poll()})"
+                        ) from exc
                     if actual != expected:
                         raise RuntimeError(f"expected driver command {expected!r}, received {actual!r}")
                     action()
                     player.stdin.write("ok\n")
                     player.stdin.flush()
-                status = player.wait(timeout=8)
-                line = messages.get(timeout=2)
+                status = player.wait(timeout=30)
+                try:
+                    line = messages.get(timeout=15)
+                except Empty as exc:
+                    raise TimeoutError("TCP playback driver exited without printing its summary line within 15 s") from exc
                 if status or line is None:
                     raise RuntimeError(f"live TCP graph driver exited {status}")
                 print(line)
@@ -81,7 +89,7 @@ def main():
                 peer.release.set()
                 if player.poll() is None:
                     player.kill()
-                reader.join(timeout=5)
+                reader.join(timeout=15)


 if __name__ == "__main__":
diff --git a/adi_daw/tests/test_scan_cache.cpp b/adi_daw/tests/test_scan_cache.cpp
index ce03741f..e0eef551 100644
--- a/adi_daw/tests/test_scan_cache.cpp
+++ b/adi_daw/tests/test_scan_cache.cpp
@@ -126,7 +126,7 @@ int helper(const std::vector<std::string>& args) {
     const auto response=native(utf8(path)+".reply");
     const auto version=content(fs::exists(response)?response:module);
     if (version == "parallel-gate") {
-        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{4};
+        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
         for (;;) {
             unsigned arrivals = 0;
             for (unsigned peer = 0; peer < 4; ++peer) {
@@ -147,7 +147,7 @@ int helper(const std::vector<std::string>& args) {
         return 75;
     }
     if(version=="unsupported")return 78;
-    if(version=="hang")std::this_thread::sleep_for(std::chrono::seconds(10));
+    if(version=="hang"){write(native(utf8(path)+".ready"),"ready");std::this_thread::sleep_for(std::chrono::seconds(60));}
     if(version=="crash" || (version=="flaky" && launches(path)==1)) {
 #if defined(_WIN32)
         TerminateProcess(GetCurrentProcess(),0xC0000005UL);
@@ -278,11 +278,14 @@ void refreshSafety(const fs::path& self) {
           registry->scanBlocks(f.error)->front().state==ScanBlockState::Pending,"failed refresh publication rolls back packet replacement and preserves its pending owner");
 }
 void refreshStrikes(const fs::path& self) {
-    Fixture f(self);f.config.cacheMode=ScanCacheMode::Refresh;f.config.process.timeout=std::chrono::milliseconds(500);
+    Fixture f(self);f.config.cacheMode=ScanCacheMode::Refresh;
     auto refresh=f.scanner();auto registry=f.registry();
+    auto hangConfig=f.config;hangConfig.process.timeout=std::chrono::milliseconds(1500);
+    auto hangRefresh=Scanner::open(hangConfig,f.error);if(!hangRefresh)throw std::runtime_error(f.error);
     for(const auto* reason:{"crash","hang"}) {
+        auto& active=std::string(reason)=="hang"?*hangRefresh:*refresh;
         const auto path=f.candidate((std::string(reason)+".clap").c_str(),reason);
-        const auto first=refresh->probe("clap",path),second=refresh->probe("clap",path),third=refresh->probe("clap",path);
+        const auto first=active.probe("clap",path),second=active.probe("clap",path),third=active.probe("clap",path);
         check(first.failureStrikes==1 && second.failureStrikes==2 && third.state==State::Quarantined && third.failureCacheHit && launches(path)==2,
               "explicit refresh does not bypass two crash/timeout strikes");
         fs::last_write_time(path,fs::last_write_time(path)+std::chrono::seconds(3));write(native(utf8(path)+".reply"),"healthy");
@@ -298,10 +301,13 @@ void refreshStrikes(const fs::path& self) {
 // SC-319: the user's Rescan lifts every Blocked row, so a plug-in that crashed or timed out twice
 // is probed by a fresh child; a Pending row (a scan another owner is running) stays.
 void rescanLiftsBlocks(const fs::path& self) {
-    Fixture f(self);f.config.process.timeout=std::chrono::milliseconds(500);
+    Fixture f(self);
     auto scanner=f.scanner();auto registry=f.registry();
+    auto hangConfig=f.config;hangConfig.process.timeout=std::chrono::milliseconds(1500);
+    auto hangScanner=Scanner::open(hangConfig,f.error);if(!hangScanner)throw std::runtime_error(f.error);
     const auto crash=f.candidate("lift-crash.clap","crash"),hang=f.candidate("lift-hang.clap","hang");
-    for(const auto& path:{crash,hang}){scanner->probe("clap",path);scanner->probe("clap",path);}
+    scanner->probe("clap",crash);scanner->probe("clap",crash);
+    hangScanner->probe("clap",hang);hangScanner->probe("clap",hang);
     check(scanner->probe("clap",crash).state==State::Quarantined && scanner->probe("clap",hang).state==State::Quarantined &&
           launches(crash)==2 && launches(hang)==2,"two crashes and two timeouts block both");
     const auto pending=registry->beginScan("clap",utf8(f.temp.path()/"another-owner-scanning.clap"),10,f.error);
@@ -669,7 +675,7 @@ void strikesAndAbandonment(const fs::path& self) {
     const auto flaky=f.candidate("flaky.clap","flaky");scanner->probe("clap",flaky);
     check(scanner->probe("clap",flaky).state==State::Ready && scanner->probe("clap",flaky).cacheHit && launches(flaky)==2,
         "successful second same-stamp attempt clears first strike and caches metadata");
-    f.config.process.timeout=std::chrono::milliseconds(500);auto shortScan=f.scanner();
+    f.config.process.timeout=std::chrono::milliseconds(1500);auto shortScan=f.scanner();
     const auto hang=f.candidate("hang.clap","hang");
     const auto timeout1=shortScan->probe("clap",hang),timeout2=shortScan->probe("clap",hang),timeout3=shortScan->probe("clap",hang);
     check(timeout1.failureStrikes==1 && timeout2.failureStrikes==2 && timeout3.failureCacheHit && launches(hang)==2,
@@ -678,12 +684,23 @@ void strikesAndAbandonment(const fs::path& self) {
     check(scanner->probe("clap",unavailable).state==State::Unavailable &&
         scanner->probe("clap",unavailable).state==State::Unavailable && launches(unavailable)==2,
         "unsupported helper capability is not a cached candidate failure or strike");
-    const auto cancelled=f.candidate("cancel.clap","hang");std::atomic<bool> cancel{false};
-    f.config.process.cancel=&cancel;f.config.process.timeout=std::chrono::seconds(3);auto cancellable=f.scanner();
-    std::thread cancellation([&]{std::this_thread::sleep_for(std::chrono::milliseconds(250));cancel=true;});
-    const auto result=cancellable->probe("clap",cancelled);cancellation.join();
+    const auto cancelled=f.candidate("cancel.clap","hang");
+    const auto cancelReady=native(utf8(cancelled)+".ready");
+    std::atomic<bool> cancel{false},probeDone{false},sawReady{false};
+    f.config.process.cancel=&cancel;f.config.process.timeout=std::chrono::seconds(30);auto cancellable=f.scanner();
+    std::thread cancellation([&]{
+        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
+        while(!probeDone.load(std::memory_order_relaxed)) {
+            if(fs::exists(cancelReady)){sawReady.store(true,std::memory_order_relaxed);cancel.store(true,std::memory_order_relaxed);return;}
+            if(std::chrono::steady_clock::now()>=deadline){cancel.store(true,std::memory_order_relaxed);return;}
+            std::this_thread::sleep_for(std::chrono::milliseconds(5));
+        }
+    });
+    const auto result=cancellable->probe("clap",cancelled);
+    probeDone.store(true,std::memory_order_relaxed);cancellation.join();
     SQLite::Database db(utf8(f.config.registry),SQLite::OPEN_READWRITE);
     SQLite::Statement failed(db,"SELECT count(*) FROM plugin_scan_failures WHERE path=?");failed.bind(1,utf8(fs::canonical(cancelled)));failed.executeStep();
+    check(sawReady.load(std::memory_order_relaxed),"cancellation child signalled ready before cancel fired");
     check(result.state==State::Cancelled && result.failureStrikes==0 && launches(cancelled)==1 && failed.getColumn(0).getInt()==0,
         "cancellation reaps the child without a cached result or crash strike");
     const auto coldBusy=f.candidate("busy-cold.clap","healthy");
```

---

### 4. Product-code timeouts affecting real users on loaded machines (separate call-out)

The patch above is strictly test-only (`adi_daw/tests/*` and `CMakeLists.txt:1282`). Auditing the product code driven by these suites surfaced **three real product-code timeouts** that can bite users on loaded machines or busy LANs:

1. **`src/juce/remote_device.cpp:27, 34, 205-208, 226-227` — hardcoded `kControlTimeout = 500 ms`:**
   - Used for **all** remote control RPCs: `saveState`, `loadState`, `prepare` (`requestState` + `refreshParameters` + `applyParameter`), and `setParam`.
   - On a loaded machine or LAN/Wi-Fi, `AudioGridderProcessor::restoreState` performs SET + GET + a full warm-up DSP block, `readParameters` loops sequentially over parameters, and any control RPC queued behind an in-flight `exchange()` block (`blockTimeout = 1000 ms`) can wait > 500 ms before I/O even starts — failing with `"the server did not answer the control request within 500 ms"` (`:206`) or `"the control request expired before I/O started"` (`:227`).
   - *Note:* `tests/test_remote_device.cpp:406` explicitly pins `"500 ms"` in its assertion for withheld `saveState`, so changing `kControlTimeout` (e.g. separating interactive `setParam` from state/prepare RPCs, or making it configurable) requires updating that test and deciding the intended UX budget.
2. **`src/juce/audiogridder_transport.hpp:20-21`, `src/juce/native_plugin_transport.hpp:12-13`, `src/juce/audiogridder_transport.cpp:473, 502, 515` — `setupTimeout = 5000 ms` and `blockTimeout = 1000 ms` (including offline renders):**
   - `setupTimeout = 5 s` covers 5 TCP handshakes plus remote plug-in instantiation, preset/sample loading, and warm-up; heavy VST3/CLAP sample libraries easily exceed 5 s on a loaded remote host.
   - `AudioGridderProcessor::prepare` (`audiogridder_transport.cpp:473`) ignores its `bool` (`offline`) parameter, so **offline exports and freezes** still abort if any single remote block takes > 1 s on a loaded machine (hard cap is `10 s` at `:480` and `native_plugin_transport.cpp:196`).
3. **`src/adi/plugin_registry.cpp:170` (plus `src/adi/scan_catalogue.cpp:46`, `src/adi/scan_prune.cpp:220, 242`) — `setBusyTimeout(2000)`:**
   - Only `2 s` across up to 4 concurrent scan workers (`kMaximumProbeWorkers = 4`) plus ADI/ADiJ sharing the registry SQLite DB — whereas `store.cpp:321` and `library/index.cpp:339` already use `5000 ms`. Under heavy disk/CPU load, a 2 s lock contention aborts scan admission or fails `waitsForRegistryWriter` (`test_scan_cache.cpp:811`).
4. **Checked and adequate (no user-facing problem found):** `src/adi/scan_process.hpp:20` (`timeout = 30 s`, max `300 s`), `src/adi/scan_process.cpp:216, 368` (`2 ms` poll), `src/adi/scan_process.cpp:326-328` (~1 s macOS descendant sweep guard), `src/juce/remote_device.cpp:269` (`50 us` worker poll).

---

### 5. Patched verification under the exact same load (before vs. after)

- **Build:** Compiled cleanly on GCC 13.3.0 with `-Wall -Wextra -Wpedantic -Wswitch-enum -Wshadow -Werror` (`-DADI_WERROR=ON`, zero warnings).
- **Solo & sibling check (`ctest` + `python3 -B -W error`):** 6/6 passed (`adi_audiogridder_transport_tests` `3.16 s`, `adi_remote_session_tests` `1.54 s`, `adi_remote_tcp_playback_tests` `0.45 s`, `adi_native_plugin_transport_tests` `0.76 s`, `adi_native_plugin_host_tests` `0.41 s`, `adi_plugin_server_discovery_tests` `0.74 s`), zero Python warnings under `-B -W error`, and `adi_scan_cache_tests` passed solo (`147 checks, 0 failures`, `31.39 s` stripped vs `32.27 s` unmodified).

| Load profile | Suite | Before (`daecd3f2b`) | After (patched) | After wall time |
|---|---|---|---|---|
| `64 hogs, 12 workers, 10 runs` | `adi_remote_session_tests` | **`9/10` FAILED** (`20.32–24.12 s`) | **`0/10` failed** | `19.86–24.44 s` |
| `160 hogs, 12 workers, 5 runs` | `adi_remote_session_tests` | **`5/5` FAILED** (`42.47–46.84 s`) | **`0/5` failed** | `48.04–51.56 s` |
| `160 hogs, 12 workers, 5 runs` | `adi_remote_tcp_playback_tests` | **`1/5` FAILED** (`30.72 s`) | **`0/5` failed** | `22.79–29.78 s` |
| `160 hogs, 12 workers, 5 runs` | `adi_audiogridder_transport_tests` | `0/5` failed | **`0/5` failed** | `37.57–39.16 s` |
| `160 hogs, 12 workers, 5 runs` | `adi_native_plugin_transport_tests` | `0/5` failed | **`0/5` failed** | `30.55–32.98 s` |
| `240 hogs, 10 workers, 5 runs` | `adi_audiogridder_transport_tests` | **`2/5` FAILED** (`34.77–59.03 s`) | **`0/5` failed** | `56.08–57.53 s` |
| `240 hogs, 10 workers, 5 runs` | `adi_remote_tcp_playback_tests` | **`2/5` FAILED** (`36.02–41.77 s`) | **`0/5` failed** | `34.74–61.27 s` |
| `240 hogs, 10 workers, 5 runs` | `adi_native_plugin_transport_tests` | **`1/5` FAILED** (`43.42–50.94 s`) | **`0/5` failed** | `44.40–48.28 s` |
| `32 hogs, 2 workers, 2 runs` (stripped) | `adi_scan_cache_tests` | `0/2` failed (`267.00–267.58 s`, 146 checks) | **`0/2` failed** (147 checks incl. ready-before-cancel) | `282.71–289.66 s` |

---

## 2026-12-04 — Pre-landing adversarial review (read-only): `basics/review-fixes-window` (`3d86359b5`) and `basics/review-fixes-engine` (`e07cc74d5`) against `origin/main` (`daecd3f2b`)

*Reviewed heads (read-only):*
- **Chain A (`origin/basics/review-fixes-window`):** `3d86359b569708455c8bedaff8ed58ed883fe70c` (`3d86359b5`, 4 commits on `daecd3f2b`: `2d814a6a`, `ebc7e73e`, `93ab7e9b`, `3d86359b`; 7 files, +700 / -105).
- **Chain B (`origin/basics/review-fixes-engine`):** `e07cc74d52b270849b9ebf79c76f2cf9e0c93873` (`e07cc74d5`, 4 commits on `daecd3f2b`: `975dd729`, `efa8c4ea`, `5895b577`, `e07cc74d`; 14 files, +668 / -41).
- **Baseline:** `origin/main` `daecd3f2b34c12da38a321aa9d1e33b3e6a91b26` (`daecd3f2b`).

*Build & test check (Ubuntu 24.04, GCC 13.3.0, Clang 14.0.6, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- **Validators:** All **6/6 Python validators passed** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`) on **both** `3d86359b5` and `e07cc74d5`.
- **Chain B (`e07cc74d5`) headless suites:** **13/13 compiled cleanly with `-DADI_WERROR=ON` (zero warnings) and 13/13 passed:** `adi_store_tests` (**142 checks, 0 failures, 0 SKIPs** — `WAL-mode project in a folder that refuses new files` genuinely ran), `adi_export_destination_tests` (**74 checks, 0 failures**), `adi_tracked_render_queue_tests` (PASS), `adi_automation_splice_store_tests` (**277 checks, 0 failures**), `adi_clip_envelopes_tests` (**56 checks, 0 failures**), `adi_project_replace_tests` (**66 checks, 0 failures**), `adi_ui_document_tests` (**1461 checks, 0 failures**), `adi_project_files_tests` (PASS), `adi_migrate_tests` (PASS), `adi_undo_sequence_tests` (PASS), `adi_automation_splice_tests` (PASS), `adi_render_queue_tests` (PASS), `adi_foreground_export_exclusion_tests` (PASS).
- **Chain A (`3d86359b5`) standalone verification:** Chain A touches only JUCE UI/test files (`src/juce/*`, `tests/test_ui_*`). The new `spectralPeakNear` implementation (`src/juce/ui_analysis.cpp:307-694`) was extracted verbatim and compiled cleanly under **both** `g++ -std=c++20 -Wall -Wextra -Werror` and `clang++ -std=c++20 -Wall -Wextra -Werror` (zero warnings), then executed across pure sines (`20–60 Hz`, `23.5–23.94 kHz`), DC offsets, 2-tone equal/unequal pairs (`0.3–3.0` bins, `0/-6/-12/-18 dB`, 16 phases each), sawtooth notes (`55–440 Hz`), 3-tone chords, 2000 white-noise queries, 200 2-pole 45 Hz LP-rumble queries, Dirac impulses, NaNs, and timing.
- **Could not build:** JUCE window targets (`adi_app`, `adi_ui_shell_tests`, `adi_ui_shared_analysis_tests`) because this Linux VM lacks `libasound2-dev`/`libxrandr-dev`/`libgl-dev`; Windows MSVC `/W4 /WX` and macOS clang builds were audited by static inspection.

---

### Chain A — `origin/basics/review-fixes-window` (`3d86359b5`)

#### A1. Does each fix do what its commit says? (Adversarial checks + full `src/juce` slop audit)

**Confirmed held:**
- **`2d814a6a` (4 px slop in Arrangement & Fade Editor):** `ScrubArea::mouseDrag` (`src/juce/ui_arrangement.cpp:632-690`), `FadeEditorPanel::mouseDrag` (`:2367-2384`), `ArrangementCanvas::dragCurve` (`Point` `:7249`, `Bend` `:7268`, `Line` `:7279`), `takeGesture_` (`:7977`), `automationTransformDrag_` (`:7987`), `automationCurveDrag_` (`:7993`), `automationDrag_` (`:8006`), `automationAddDrag_` (`:8011`), `pointDrag_` (`:8017`), `draggingTimeRange_` (`:8064`), `resizing_` (`:8080`), and `clipMoveStarted_` (`:8112`) all latch `pressMoved(e)` / `movedPastSlop(e)`.
- **`ebc7e73e` (Fade editor multi-clip shape):** `chosen_[side]` (`src/juce/ui_arrangement.hpp:891`, `src/juce/ui_arrangement.cpp:2265, 2395, 2414-2424`) reaches every selected clip whose `shapeOf(*c, fadeIn)` differs, skips clips already equal, and commits 1 Undo step (`Undo Change Fade Shape`) or 0 when all clips already match.
- **`93ab7e9b` (Metronome menu `LevelEntry`):** Return keeps (1 Undo step; 0 steps when typing the existing value, guarded by `setMetronomeLevel` at `src/juce/ui_shell.cpp:6457` and `cueVolumeEdit` at `src/adi/ui/cue_edits.hpp:50`), Escape leaves, `focusLost` leaves.
- **`3d86359b` (Info pitch readout):** White noise `0/2000`, 2-pole 45 Hz LP rumble `0/200`, ramps `0`, Dirac impulse `0/5`, `55 Hz + DC` (up to 50% amplitude) `16/16` at `0.000 c`, near-Nyquist `23.5–23.94 kHz` `0.000 c`, NaN neighbor `NONE`, synthetic bin-1 `NONE`.

**Confirmed defects:**

| # | Defect | File and line (`3d86359b5`) | Scenario & smallest proving test |
|---|---|---|---|
| A1.1 | **`2d814a6a` missed `fadeDrag_` inside `ArrangementCanvas::mouseDrag` itself (plus 4 other `ui_arrangement.cpp` drag paths).** | `src/juce/ui_arrangement.cpp:8025-8061, 8328-8340` (also `:317-328, 1620-1627, 3350-3358, 4246-4249`) | **Scenario (`fadeDrag_`):** Literally 40 lines above `movedPastSlop(e)` at `:8064`, `if (fadeDrag_)` (`:8025-8061`) has **no `pressMoved(e)` / `movedPastSlop(e)` check**. Pressing a fade handle (slightly off its tick inside the 6 px hit radius) and slipping 1–3 px or holding past 300 ms immediately mutates `fadeTicks_`/`fadeTension_`, populates `fadeDragTargets_`, displays `showFadeDragCount()`, and commits a `Change Fade` Undo step on `mouseUp` (`:8333-8336`), also corrupting click 1 of a double-click on a fade handle. **Other `ui_arrangement.cpp` handlers without `movedPastSlop`:** `TrackHeaderList::mouseDrag` (`:4246-4249`: `resizeId` unguarded; `moveId_` uses `std::abs(e.getDistanceFromDragStartY()) > 4`, i.e. 5 px Y-only); `ArrangementOverview::mouseDrag` (`:317-328`), `TimelineRuler::mouseDrag` (`:3350-3358`), and `ArrangementView::mouseDrag` (`:1620-1627`) pan/zoom on 1 px slip (a 1 px slip on click 1 of double-click-to-fit pans/zooms before click 2). **Test:** In `test_ui_shell.cpp`, send `mouseDown` + 2 px `mouseDrag` + `mouseUp` on a clip's fade-in peak handle -> `OpJournal::headSeq()` increments by 1 instead of staying unchanged. |
| A1.2 | **Every remaining press-drag-release in `src/juce/` still deciding click-vs-drag another way (complete audit).** | `src/juce/ui_shell.cpp:1636, 2683`; `src/juce/ui_mix_channels.cpp:397`; `src/juce/ui_clipview.cpp:2400, 3702, 3714-3735`; `src/juce/ui_clip_controller.cpp:393-407`; `src/juce/ui_devices.cpp:254-256, 570-578, 2342, 2353, 2459`; `src/juce/ui_mixer.cpp:1600` | (1) **`AdiRootComponent::mouseUp` (`ui_shell.cpp:2683`, Info box click -> Mix View Analysis)** and **`MixChannelBrowser::mouseUp` (`ui_mix_channels.cpp:397`)**: still check `!e.mouseWasDraggedSinceMouseDown()` — a 1–3 px slip or a **300 ms stationary hold** silently drops the click. (2) **`StatusBar::mouseDrag` (`ui_shell.cpp:1636`)**: uses custom `< 3` px integer distance (`at.getDistanceFrom(selectorLast_) < 3`). (3) **`ClipControllerEditor::mouseDrag`/`mouseUp` (`ui_clip_controller.cpp:393-407`)**: uses `e.position != pressed_` (0 px slop) — a 1 px slip when clicking an existing CC point moves it and writes an Undo step. (4) **`NoteEditor::mouseDrag` (`ui_clipview.cpp:2400`)**: uses `e.mouseWasDraggedSinceMouseDown()` for edge auto-scroll (a held stationary press near the edge scrolls); **`SampleEditor::mouseDrag` (`ui_clipview.cpp:3702, 3714-3735`)**: `Drag::SourceRange` uses `std::abs(e.x - last_.x) >= 3` and `Drag::Start/End/Loop/WarpMarker` have 0 px slop (1 px slip commits an Undo step on `mouseUp`). (5) **`ParameterControl::mouseUp` / `DevicePanelView::endParameterReorder` (`ui_devices.cpp:254-256, 2459`)**: combines `!e.source.hasMovedSignificantlySincePressed()` (JUCE 5 px / 300 ms timer) with `e.getDistanceFromDragStart() < 4` — a 300 ms stationary hold on a parameter label in Configure mode sets `labelClick = false` and drops the click; **`DevicePanelView::mouseUp`/`mouseDrag` (`:2342, 2353`)**: uses unlatched `getDistanceFromDragStart() < 4` (dragging > 4 px out and returning within 4 px before release still passes `< 4`); **`SampleTile::mouseDrag` (`:570-578`)**: 0 px slop. (6) **`MixerStrip::mouseDrag` (`ui_mixer.cpp:1600`)**: uses `std::abs(at.x - drag.startX) > 4` (5 px X-only). **Test:** Send a 400 ms stationary press+release on `AdiRootComponent`'s `infoArea_` -> Mix View Analysis does not open; send a 1 px drag on an existing CC point in `ClipControllerEditor` -> writes an Undo step. |
| A1.3 | **`93ab7e9b` (`LevelEntry`): nudging the pointer off the menu row destroys typed input even while `entry_` holds keyboard focus.** | `src/juce/ui_controlbar.cpp:143-155` | **Scenario:** User opens the Metronome menu, presses Enter on the highlighted Metronome row (`beginEntry` starts the 50 ms `Timer` at `:143-144`), **clicks into `entry_`** (giving `entry_` real keyboard focus — the exact workflow `93ab7e9b` adds!), begins typing `"-6"`, and nudges the pointer onto the Cue Volume row. `isItemHighlighted()` turns `false`, and `timerCallback()` (`:153-154`) calls `leaveEntry()` **without checking `!entry_.hasKeyboardFocus(true)`**, hiding `entry_` within 50 ms and discarding what the user is actively typing. (Conversely, if `beginEntry()` opens while `!isItemHighlighted()`, the timer is never started, so hovering on and off later leaves `entry_` open.) **Test:** In `test_ui_shell.cpp:loopMetronome`, open `field` with `row->setHighlighted(true)`, call `clickInto()` (giving `field` focus), type `"-6"`, call `row->setHighlighted(false)` and pump timers -> `field` disappears even though it owns keyboard focus. |
| A1.4 | **`3d86359b` (`spectralPeakNear`): mirror ambiguity at `46–47 Hz` emits a bogus `+63.3 c` pitch below `kLowestPeakBin` and drops a pure `47 Hz` sine on `16/16` phases.** | `src/juce/ui_analysis.cpp:447-490, 582-621` | **Scenario:** Excluding bins `0..1` from `fitRealSine` leaves only bins `[2..6]` where `nu = 1 - e` and its mirror `nu = 1 + e` have nearly identical sidelobe ratios, and `dcMismatch`'s free DC term (up to 50% of amplitude) absorbs the bin-0/1 discrepancy between them. Run verbatim on 48 kHz / 1024-pt Hann: (a) pure `46.0 Hz` sine (`bin 0.981 < kLowestPeakBin = 1.0`): fits mirror `nu = 1.0179` (`47.71 Hz`, **`+63.3 cents`**, `rel = 1.31e-17`) and **claims a bogus pitch on 2/16 phases**; (b) pure `47.0 Hz` sine (`bin 1.003 > kLowestPeakBin`): fits mirror `nu = 0.9973` (`rel = 1.12e-18`), gets rejected by `nu < kLowestPeakBin`, and **reads `NONE` on all 16/16 phases** (all pure sines `< 46.875 Hz` also read `NONE`). **Test:** Call `compactPeak` on `0.5 * sin(2*pi*46.0*n/48000 + 0.8)` -> returns `47.71 Hz` (`+63.3 c`); call on `0.5 * sin(2*pi*47.0*n/48000 + p*0.4)` (`p = 0..15`) -> `0/16` hits. |
| A1.5 | **`3d86359b`: unequal close tones `< 1.5` bins apart still claim bogus pulled pitches (contradicting commit claim).** | `src/juce/ui_analysis.cpp:565-570, 620, 688-690` | **Scenario:** `twoSines` (which enforces `kPairSeparation = 1.5` bins) only runs when `neighbour(k)` finds a **second local maximum** AND `oneSine` fails (`:688-690`). When a second tone is `-12 dB` or `-18 dB` below `f1` and `0.3–1.25` bins away, the two lobes merge into one local maximum (`other == 0`) yet still clear `kOneSineFit = 1e-4`. Run verbatim at `f1 = 440 Hz` (`amp = 0.4`, 16 relative phases): (a) `sep = 0.50` bins (`463.4 Hz`, `-12 dB`): claims pulled pitch on **13/16 phases at `f1`** (`14/16` at `f2`), pulled up to **`17.4 c` off `f1`** and **`189.7 c` off `f2`**; (b) `sep = 0.50` bins (`-18 dB`): **16/16 phases** (11 bogus `> 5 c`, worst `11.9 c`); (c) `sep = 1.00` bin (`486.9 Hz`, `-18 dB`): **5/16 phases** (worst `9.2 c`); (d) equal-amplitude `sep = 0.30` bins (`440 + 454.1 Hz`, `0 dB`): **7/16 phases**, worst **`27.2 c`** middle pitch! **Test:** Call `compactPeak` on `0.4*sin(440) + 0.1*sin(463.4)` at pointer `463.4 Hz` -> returns a pulled pitch ~189 c off instead of `nullopt`. |
| A1.6 | **`3d86359b`: `twoSines` grid search traps in wrong local minima on well-separated unequal tones (`2.0–3.0` bins apart), returning `NONE` or pitches up to `67.6 c` off.** | `src/juce/ui_analysis.cpp:508-544, 634-663` | **Scenario:** `fitTwoSines` minimizes unweighted squared-power error. When `f2` is `-12 dB` below `f1`, `f1`'s squared bin power is **256×** larger than `f2`'s, so a coarse grid error of `0.06` bins on `f1` (`step = 0.15` at `:635`) outweighs `f2`'s entire energy. The grid places `b` on `f1`'s skirt (`b = 11.53` instead of `12.39`), and coordinate descent (`:650-655`) stays trapped there (`rel = 1.23e-3 > 1e-4`): (a) `440 + 580.6 Hz` (`3.0` bins, `-12 dB`): **`0/16` hits at `f1` AND `0/16` at `f2`** (`NONE` for BOTH clearly separated tones on every phase!); (b) `440 + 557.2 Hz` (`2.5` bins, `-18 dB`): **`67.6 c` bogus pitch at `f2`** (`7/16` bogus); (c) `2.0` bins `-12 dB`: **`33.5 c` bogus**; `1.8` bins `-18 dB`: **`59.3 c` bogus**. **Test:** Call `compactPeak` on `0.4*sin(440) + 0.1*sin(580.6)` at `440 Hz` and `580.6 Hz` -> both return `nullopt`. |
| A1.7 | **`3d86359b`: real musical signals (bass sawtooths and major triads) read `NONE` or the wrong note.** | `src/juce/ui_analysis.cpp:565-579, 623, 627-664` | **Scenario:** Because `oneSine` demands `kPeakProminenceDb = 25 dB` on both sides and `twoSines` models at most one neighbor (not two), real harmonic/chord spectra fail broadly: (a) **every sawtooth note with `f0 <= 146.8 Hz`** (`55, 65.4, 82.4, 110, 146.8 Hz`, 15 harmonics) reads **`NONE` on all four of `h1, h2, h3, h4`**; (b) **A4 major triad** (`440 / 554.4 / 659.3 Hz`, 3 equal pure sines) reads **`NONE` on all 3 notes**; (c) **A3 major triad** (`220 / 277.2 / 329.6 Hz`) reads **`221.2 Hz` (`-390.5 c` — wrong note A3)** when pointing directly at `C#4` (`277.2 Hz`). **Test:** Synthesize a 3-sine A4 major triad (`0.3` each) or a `110 Hz` band-limited sawtooth and call `compactPeak` on every partial -> all return `nullopt`. |
| A1.8 | **`3d86359b`: `dcMismatch` does 7,938 trig/complex evaluations per local minimum (~1.35 ms `-O2`, ~10–20 ms Debug) on the UI thread.** | `src/juce/ui_analysis.cpp:447-490` | **Scenario:** `dcMismatch` runs a 2D search (`(96 + 30) * (33 + 30) = 7,938` calls to `mismatch`) for every local minimum of `grid` when `nu < 4`, even though `fitRealSine` already found the sine's phase `phi` (up to `±pi`) and the optimal DC offset for fixed `phi` is a 1D quartic / single golden search. Measured verbatim under `-O2`: **1.35 ms/call** on `55 Hz + DC` (mouse-move hover on the UI thread). |

---

### Chain B — `origin/basics/review-fixes-engine` (`e07cc74d5`)

#### B1. Does each fix do what its commit says? (Adversarial checks)

**Confirmed held:**
- **`5895b577` (Agent render freshness digest):** `digestProjectSnapshot` (`src/adi/digest.cpp:190-210`) pins one read snapshot with `SAVEPOINT adi_digest_snapshot` + `SELECT count(*) FROM sqlite_master`, reads `PRAGMA main.data_version` and every table inside it with `strict = true` (all three `catch` blocks at `:114, 129, 154` rethrow when `strict`), and rolls back + releases the savepoint on error. `unchanged()` (`src/adi/control/render_jobs.cpp:113-124`) is `noexcept`, returns `false` on any error, and refreshes `version = now.version` when content matches; `control.revisionCurrent` (`:204-223`) also verifies `readFileIdentity` and `head_seq`. *(Minor note: `PinnedProject::capture(*source)` at `:159` still runs outside `contentSnapshot(*source)`'s savepoint at `:156`, leaving a theoretical edit-then-revert ABA window during capture.)*
- **`e07cc74d` (Volume lane Stretch/Skew fader floor):** Eliminates the `+67.8 dB` blowup from `#866`; clip-envelope `faderFloor` test verifies `engine::curveSliceValue` / `automation::laneFloor`.

**Confirmed defects:**

| # | Defect | File and line (`e07cc74d5`) | Scenario & smallest proving test |
|---|---|---|---|
| B1.1 | **`975dd729` (macOS FAT32/exFAT/SMB/FUSE): `syncStaged` calls `fcntl(fd, F_FULLFSYNC)` with NO fallback to `fsync`, causing `prepare()` (and `publishFile()`) to fail on the exact volumes `975dd729` targets.** | `src/adi/media/publish_file.cpp:452-472, 971-974, 1210-1213`; `src/adi/ui/export_destination.cpp:323-330` | **Scenario:** On macOS, `fcntl(fd, F_FULLFSYNC)` is only supported on APFS/HFS+ and local block devices; on **SMB/NFS shares, FUSE mounts, and many FAT32/exFAT USB sticks**, `fcntl(..., F_FULLFSYNC)` returns `-1` with `ENOTSUP` / `EINVAL` / `EOPNOTSUPP`. `syncStaged` (`publish_file.cpp:462-469`) returns that error directly without falling back to `::fsync(file.value)`. Consequently, `ExportDestinationTransaction::prepare` (`export_destination.cpp:325-330`) throws `"Cannot preserve the previous export for rollback. Choose an unused filename"` before export even starts, and `publishFile` (`publish_file.cpp:1210-1213`, used by both delivery and rollback restore) fails with `"sync staging file: Operation not supported"`. **Test:** On macOS, run `ExportDestinationTransaction::prepare` + `publish` / `rollback` replacing an existing file on a mounted SMB share or FAT32/exFAT disk image (`hdiutil create -fs MS-DOS` / `ExFAT`) -> `prepare` throws when `F_FULLFSYNC` returns `ENOTSUP`. |
| B1.2 | **`efa8c4ea`: a symlink to a WAL-mode project in a read-only folder with uncheckpointed `-wal` frames silently opens `immutable=1` and serves STALE data.** | `src/adi/store.cpp:101, 128-142, 792-808` | **Scenario:** `folderRejectsJournals(openPath)` canonicalizes `openPath` (`fs::canonical(project)` at `:101`), but `walProjectWithoutFrames(openPath)` (`:136-140`) checks `openPath + "-wal"` **without canonicalizing**. Place `Song.adi` + uncheckpointed `Song.adi-wal` (`> 32` bytes) in a read-only folder `/ro/`, and create a symlink `/rw/link.adi -> /ro/Song.adi`. Calling `Store::open("/rw/link.adi", err)`: `folderRejectsJournals` resolves to `/ro/` (`true`); `walProjectWithoutFrames` checks `/rw/link.adi-wal` (`ENOENT` -> `true`); `Store::open` opens `/rw/link.adi` with `mode=ro&immutable=1` -> SQLite resolves the symlink to `/ro/Song.adi` and **ignores `/ro/Song.adi-wal` completely, silently showing an older song** (violating the invariant stated at `store.cpp:799-800`). **Test:** In `test_store.cpp:testWalWithoutSharedIndexOnProtectedStorage`, add a symlink in `s` pointing to `project` (`Protected/Song.adi` with committed WAL frames) and call `Store::open(symlink, err)` -> opens read-only with the stale pre-WAL project name instead of returning `ProjectFolderReadOnly`. |
| B1.3 | **`efa8c4ea`: opening a WAL-mode project in a read-only folder via a relative path fails because `immutableUri` turns it into an absolute `/...` URI.** | `src/adi/store.cpp:146-164, 802-803` | **Scenario:** `immutableUri(project)` (`:148-150`) prepends `"file:///"` whenever `bytes.front() != '/'`. For a relative path like `Store::open("ro/Song.adi", err)`, `immutableUri` produces `"file:///ro/Song.adi?mode=ro&immutable=1"`, which SQLite's `sqlite3ParseUri` (`third_party/SQLiteCpp/sqlite3/sqlite3.c:190529-190601`) decodes as the **absolute** path `"/ro/Song.adi"` (or `C:\ro\Song.adi` on Windows), failing with `SQLITE_CANTOPEN` -> `ProjectFolderReadOnly` instead of opening read-only. Canonicalizing `openPath` once (matching `folderRejectsJournals`) fixes both B1.2 and B1.3. *(Absolute Windows `C:\...` and UNC `\\server\share\...` paths produce `file:///C:/...` and `file:////server/share/...`, both verified valid in `sqlite3ParseUri:190529-190538`.)* **Test:** In `test_store.cpp:testWalProjectInFolderThatRefusesNewFiles`, call `Store::open(fs::relative(project), error)` -> returns `nullptr` (`ProjectFolderReadOnly`) instead of opening read-only. |
| B1.4 | **`e07cc74d`: exact-equality floor check (`std::min(sourceFirst, sourceLast) != playedFloor`) suffers 1-ULP floating-point false rejection and discards `outgoing.slice` on falling curved segments to `-inf`.** | `src/adi/automation_clipboard.cpp:508-518` | **Scenario:** On a falling curved sliced segment (`first > 0`, `last == 1.0`) from `from > -70 dB` to `to = -150 dB` (lifted to `playedFloor = -70.0`), `sourceFirst = from - diff * first; sourceLast = sourceFirst + diff` mathematically equals `-70.0` but rounds to **`-70.000000000000014`** (`-1.42e-14`, 1 ULP below `-70.0`) on common parameters — verified with `engine::curveShape` on `Bezier, tension = -0.5, slice = [0.25, 1.0], from = +6.0 dB` and `Exp, tension = +0.5, slice = [0.3, 1.0], from = 0.0 dB`. Line 515's exact inequality `std::min(sourceFirst, sourceLast) != playedFloor` fires and calls `outgoing.slice.reset()`, **shifting the curve midpoint by `5.69 dB` (`Bezier`) / `5.53 dB` (`Exp`)**! **Test:** In `test_automation_splice_store.cpp:faderFloorTransforms`, slice a falling `Bezier(t=-0.5)` segment from `(0, +6 dB)` to `(2*Q, -150 dB)` on `[0.5*Q, 2*Q]` (yielding `slice = [0.25, 1.0]`), apply an identity value transform `{-70, 6, -70, 6, -70, 6}`, and compare `engine::valueAt` at the midpoint -> off by `5.69 dB`. |

#### B2. Restore fallback safety (FAT32/exFAT/SMB) & read-only open sidecar check

- **Restore fallback (`975dd729`):**
  - *Can it overwrite a file someone else created?* **On Windows: No** — `renameChecked` (`src/adi/media/publish_file.cpp:520-525`) uses `MoveFileExW(..., 0)` (no `MOVEFILE_REPLACE_EXISTING`), so the OS refuses an existing target atomically. **On POSIX (Linux/macOS) without `RENAME_NOREPLACE`/`RENAME_EXCL`: Yes, in a microsecond TOCTOU window** — `CheckedRenameFallback` (`publish_file.cpp:1230-1249`) checks `fs::symlink_status(target)` (safely rejecting both regular files and dangling symlinks as `exists`) and then calls `fs::rename(source, target)` (`rename(2)`). A file created at `target` between `:1236` and `:1243` is overwritten; `export_destination.cpp:468-471` honestly warns the user whenever `usedFallback` ran.
  - *Can it lose the old file?* On volumes where `syncPublishedFile` succeeds (see **B1.1** for macOS `F_FULLFSYNC`), `backup` is flushed before `moveToTrash` (`export_destination.cpp:325-327`), and if restoration fails (`exists` or error), `keepFormerExport = true` retains `recovery_` and reports its path in the warning (`:451, 465-467`). When hard links work (`recoveryCopy_` empty), `restoreRecoveryLink` uses atomic `fs::create_hard_link` (`:188`).
- **Read-only open (`efa8c4ea`) — can it write `-shm`, `-wal`, or `-journal` into the folder?** **No** — when opening immutable (`store.cpp:802-807`), `readOnly_ = true` skips `PRAGMA journal_mode = WAL`, `prepareSynchronizedJournal`, `writeProjectUuid`, and `closeFinalized` WAL checkpoint; `immutable=1` instructs SQLite never to create sidecars. Verified in `adi_store_tests` (`siblings(project).size() == 1` and unchanged file size).

---

### Checks 3–6 across both chains

#### 3. Anything VISIBLE not called for by a row, sheet, or Live 12
- **Clean:** Neither chain adds any uncalled-for visible frame, colour, label, button, or window.

#### 4. Undo (exactly 1 step per user action; 0 for no-op)
- **Clean on fixed paths:** `FadeEditorPanel::done()` (`ui_arrangement.cpp:2389-2432`, 1 step for multi-clip shape change, 0 when all clips already match); `MetronomeVolumeRow` `LevelEntry` (`ui_controlbar.cpp:156-173`, 1 step on Return, 0 on Escape / focus loss / unchanged value); `automation_clipboard.cpp` Stretch/Skew (1 step).
- **Remaining Undo faults:** Slipped 1–3 px clicks on `fadeDrag_` (`ui_arrangement.cpp:8025-8061, 8328-8340`), `ClipControllerEditor` (`ui_clip_controller.cpp:393-407`), and `SampleEditor` markers (`ui_clipview.cpp:3714-3745`) still commit spurious Undo steps (see **A1.1, A1.2**).

#### 5. Cross-platform compile safety (Windows MSVC `/W4 /WX`, macOS clang, Linux gcc `-Werror`)
- **Linux GCC 13.3.0 `-DADI_WERROR=ON`:** All 13 Chain B headless suites compiled with zero warnings; Chain A's `spectralPeakNear` block (`ui_analysis.cpp:307-694`) compiled with zero warnings under both `g++ -Wall -Wextra -Werror` and `clang++ -Wall -Wextra -Werror`.
- **Windows MSVC `/W4 /WX` (static audit):** `store.cpp:68-165` (`folderAclGrantsNewFiles`, `folderRejectsJournals`, `immutableUri`), `test_store.cpp:35-38, 374-429` (`RefuseNewFiles`, `#undef small`, `const_cast<wchar_t*>` for Win32 `LPWSTR`), `publish_file.cpp:520-526` (`MoveFileExW`), and `CMakeLists.txt:2178` (`advapi32` on static `adi_core` propagating to `adi_store_tests`) show no `/W4` narrowing, signed/unsigned, or unused-variable hazards.
- **macOS clang (static audit):** Compiles cleanly, but **B1.1** (`F_FULLFSYNC` without `fsync` fallback in `publish_file.cpp:464-469`) is a macOS runtime failure on SMB/FUSE/FAT32/exFAT.

#### 6. Hollow or weakened tests
- **No existing assertions were weakened or skipped.**
- **Coverage gaps in the newly added tests:**
  - `tests/test_ui_shared_analysis.cpp`: `a minor third from 440 Hz` only checks `if (reading)` (passes even if all 12 phases return `nullopt`); `twoTones` only tests equal-amplitude (`0.25 + 0.25`) pairs (never unequal `-6/-12/-18 dB` pairs, hiding **A1.5** and **A1.6**); no test covers `46–47 Hz` (**A1.4**) or 3+ partial musical signals like bass sawtooths / triads (**A1.7**).
  - `tests/test_ui_shell.cpp:24167-24176` (`loopMetronome`): tests highlight loss without first clicking into `field`, missing **A1.3**.
  - `tests/test_export_destination.cpp:309-351` (`restoreWithoutExclusiveRename`): hooks only `restoreRename`, never testing `syncPublishedFile` returning `ENOTSUP` (**B1.1**).
  - `tests/test_store.cpp:431-492` (`testWalProjectInFolderThatRefusesNewFiles`): tests only an absolute, non-symlink path, missing **B1.2** and **B1.3**.
  - `tests/test_automation_splice_store.cpp:821-895` (`faderFloorTransforms`): tests only a rising `[0.0, 0.5]` slice (`first == 0`), never a falling `[sb, 1.0]` slice to `-inf`, missing **B1.4**.

---

## 2026-12-04 — Pre-landing adversarial review (read-only): `basics/fades-finish-chain` (`cf195cd94`) and `basics/finish2-chain` (`7c4c359d6`) against `origin/main` (`daecd3f2b`)

*Reviewed heads (read-only; `basics/review-fixes-engine` and `basics/review-fixes-window` intentionally excluded):*
- **Chain A (`origin/basics/fades-finish-chain`):** `cf195cd94e0cb9b3dd65f8f30739d833855a8103` (`cf195cd94`, merge-base `daecd3f2b` via merge commit `9ed8af10`; 9 files changed, +3921 / -163).
- **Chain B (`origin/basics/finish2-chain`):** `7c4c359d6803d60812ecd8f246d5b03794b23fc4` (`7c4c359d6`, merge-base `f42b99471`; 67 files changed).
- **Baseline:** `origin/main` `daecd3f2b34c12da38a321aa9d1e33b3e6a91b26` (`daecd3f2b`).

*Build & test check (Ubuntu 24.04, GCC 13.3.0, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- **Validators:** All **6/6 Python validators passed** (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`) on **both** `cf195cd94` and `7c4c359d6`.
- **Chain B (`7c4c359d6`) headless suites:** **12/12 compiled cleanly with `-DADI_WERROR=ON` (zero warnings) and 12/12 passed:** `adi_audio_recording_tests`, `adi_builtin_devices_tests`, `adi_midi_clips_tests`, `adi_plan_tests`, `adi_session_tests`, `adi_track_delete_tests`, `adi_store_tests`, `adi_migrate_tests`, `adi_graph_tests`, `adi_recording_commands_tests`, `adi_undo_sequence_tests` (11/11 in `ctest`, 89.35 s), plus solo `adi_ui_document_tests` (**1464 checks, 0 failures**).
- **Chain A (`cf195cd94`) headless check:** Chain A modifies zero compiled engine/core `.cpp` files beyond `daecd3f2b` (which passed 25/25 headless suites under `-DADI_WERROR=ON` on 2026-12-03). All 3 non-JUCE headers Chain A touches (`src/adi/ui/fade_presets.hpp`, `src/adi/ui/fade_edits.hpp`, `src/adi/ui/waveform.hpp`) syntax-checked cleanly under `g++ -std=c++20 -Wall -Wextra -Werror` (`exit 0`).
- **Could not build:** JUCE window targets (`adi_app`, `adi_ui_shell_tests`, `adi_ui_shared_analysis_tests`) because this Linux VM lacks `libasound2-dev`/`libxrandr-dev`/`libgl-dev`. All `src/juce/*` findings below are from reading `cf195cd94` and `7c4c359d6`.

---

### Chain A — `origin/basics/fades-finish-chain` (`cf195cd94`)

#### A1. Does it still hold what `#865` fixed?

**Confirmed held:**
- **No sheet annotations painted into the product:** Verified `FadeEditorPanel::paint` (`src/juce/ui_arrangement.cpp:3240-3375`), `paintCurveShaping` (`:9171-9211`), and `paintFadeDragChooser` (`:7819-7856`) paint no orange "addition" dots, no grey explanatory sentences, and no sheet titles or instructions.
- **Double-click opens Fade Editor only on the fade's line/handles (`f6c7b77f`):** `ArrangementCanvas::fadeLineAt` (`:8018-8063`) and `mouseDoubleClick` (`:10680`) survived merge `9ed8af10` intact; double-clicking a fade's shaded body still opens Clip View.
- **`Esc` keeps the selection (`dee8ea1a`):** `ArrangementCanvas::keyPressed` (`:11215`) focuses the selected track header without clearing clip/time/curve-pick selection; `Esc` during a held drag (`curveDrag_`, `curveShapeDrag_`, `fadeDrag_`, `FadeEditorPanel` drag/slide) cancels only that drag (`:2958-2976, 11057-11074`).
- **`movedPastSlop` held on new shaping/draw gestures:** `dragCurveShaping` (`:9008`) and `CurveDrag::Kind::Draw` (`:8543`) use `movedPastSlop(e)`; `finishCurveBox` (`:9092`) requires `area.getHeight() >= kCurveShapeMinBox` (`8 px`).

**Confirmed defects against `#865`:**

| # | Defect | File and line (`cf195cd94`) | Scenario & smallest proving test |
|---|---|---|---|
| A1.1 | **`FadeEditorPanel::done()` discards Fade In/Out edits when switching to the Crossfade tab (and discards Crossfade edits when switching to Fade In/Out), and still fails to unify multi-clip shapes when matching `clips_.front()`.** | `src/juce/ui_arrangement.cpp:2643, 2978-2983, 2993` | **Scenario (a):** Select two overlapping audio clips, open the Fade Editor on Fade In, edit the Fade In curve (or type a length), switch to the Crossfade tab to inspect it, and click Done. `done()` (`:2978-2983`) branches exclusively on `if (crossfade_) return doneCrossfade(); else return doneFade();` — **all Fade In/Out edits are silently discarded** (and if no crossfade existed yet, `doneCrossfade()` writes an unrequested default crossfade instead!). Vice versa: editing Crossfade, switching to Fade In, and clicking Done silently discards the Crossfade edits. **Scenario (b):** Select Clip A (`Equal power`) and Clip B (`Linear`), open Fade Editor (`"2 clips selected: what you change here changes all of them"`), click the `Equal power` tile to unify both clips, and click Done. `sideEdits_[0].start` is seeded solely from `clips_.front()` (`:2643`), so `kept.shape != kept.start` (`:2993`) is `false` and Clip B stays `Linear`. **Test:** In `test_ui_shell.cpp`, open `FadeEditorPanel` on `{earlier, later}`, type a Fade In length, call `showCrossfade()` then `done()` -> Fade In length is lost. |
| A1.2 | **`movedPastSlop` (`#865`) is missed in three press-drag-release gestures touched by Chain A — breaking `cf195cd9`'s own claim.** | `src/juce/ui_arrangement.cpp:2922-2950, 8515, 8533, 9952-9975, 10246-10260` | **Scenario (a — `fadeDrag_`):** `ArrangementCanvas::mouseDrag` (`:9952-9975`) has **no `movedPastSlop(e)` check**. Pressing a fade handle (slightly off its tick inside the 6 px hit radius) with a 1–3 px slip or a 300 ms stationary hold immediately sets `fadeDragMoved_ = true` (`:9972`), pops up the floating fade drag chooser (`:7771`), mutates `fadeTicks_`, and commits a `clip.setFades` Undo step on `mouseUp` (`:10251-10256`) — also corrupting click 1 of a double-click on a fade handle. **Scenario (b — `dragCurve` `Kind::Point` / `Kind::Bend`):** `cf195cd9` added `movedPastSlop(e)` at `:8495` so a 2 px slip on a multi-clip volume line does not become `Kind::Line`, **but left `:8515` on `e.mouseWasDraggedSinceMouseDown()`** (and `:8533` unguarded). A 2 px slip on a multi-clip line stays `Kind::Point` and **drags the newly added point 2 px off the line**; a 2 px slip on an existing point drags it and writes an Undo step (or turns a double-click into 2 Undo steps: Move + Delete). **Scenario (c — `FadeEditorPanel::mouseDrag`):** `slidingFrom_` (`:2922`) and `bending_` (`:2941`) have no slop guard; point drag (`:2943`) uses `e.mouseWasDraggedSinceMouseDown()`; and `:2950` calls `shapeChanged()` unconditionally even when `!e.mouseWasDraggedSinceMouseDown()` (marking `crossTouched_ = true` on a 0 px hold). **Test:** In `test_ui_shell.cpp:clipVolumeCurveManyClips` (`:23918`), assert `std::abs(addedPoint.db - lineDb) < 1e-6` after the 2 px slip -> fails because `:8515` moved the new point. On a fade handle, send `mouseDown` + 2 px `mouseDrag` + `mouseUp` -> commits an Undo step and shows `fadeDragChooser()`. |
| A1.3 | **Fade presets regress `#865` (`83effd12`) preset-file safety: an unreadable or newer-version `fade-presets.json` is silently destroyed on next Save/Make Start, and duplicate names overwrite without asking.** | `src/adi/ui/fade_presets.hpp:54-68`; `src/juce/ui_main.cpp:1060-1082`; `src/juce/ui_arrangement.cpp:2356-2369` | **Scenario:** Right beside `#865`'s hardened `loadExportPresets`/`saveExportPresets` (`ui_main.cpp:1050-1054, 1083-1090`), `FadePresets` has **no `unreadable()` flag**. If `fade-presets.json` is corrupt, written by a future version (`version != 1`), or `chmod 000`, `load()` silently clears `presets_` and `start_` (`fade_presets.hpp:55-68`). The next Save or `"Make this the start for new fades"` writes a fresh file over `fade-presets.json` (`ui_main.cpp:1064-1082`), permanently destroying the user's saved fades; on write/rename error, `fade-presets.json.new` is also left orphaned. In addition, `savePreset.onClick` (`ui_arrangement.cpp:2364`) overwrites an existing preset of the same name without asking. **Test:** Seed `fade-presets.json` with `{"version":99,"presets":{...}}`, call `loadFadePresets()`, then Save a preset -> `fade-presets.json` is overwritten with `"version":1` instead of being preserved. |

#### A2. Anything VISIBLE not called for by a row, agreed sheet (`fades-1.html`, `fades-3.html`), or Live 12

**Verified against sheets (all called for):** Fade Editor tabs (`Fade In`, `Fade Out`, `Crossfade`), multi-clip banner (`N clips selected: what you change here changes all of them`), 6 preset shape tiles, `Length` + `ms`/`beats`, `Shared across clips` (5 relations), `Curve` slider, `Presets` + `Save`/`Delete`/`Make this the start for new fades`, 4 Crossfade switches (`Equal power`, `Link lengths`, `Mirror curves`, `Slide the cut`), `Cancel`/`Done`, floating fade drag chooser beside pointer (`1..5`, `Shift` badge, `×N` tag), curve shaping box + 6 round handles + stretch-of-time top handle, and `Volume Curve` context submenu (`Copy Volume Curve`, `Paste Volume Curve`, `Paste Volume Curve, Fit to Clip`).

| # | Visible defect | File and line (`cf195cd94`) | Scenario & smallest proving test |
|---|---|---|---|
| A2.1 | **Dead/fake visible switch: `"Hear it while you change it (loops around the fade)"` is rendered visible, enabled, and toggled ON by default, yet does nothing.** | `src/juce/ui_arrangement.hpp:1016`; `src/juce/ui_arrangement.cpp:2386-2387, 3230` | **Scenario:** `hearSwitch` is shown enabled and ticked ON (`:2386`), but has **zero `onClick`, zero callers reading `getToggleState()`, and zero audio preview** (commit `82a00ead` notes *"its sound is not built"*). Showing a live, toggled-ON switch whose feature is unimplemented misleads the user (either build the loop audition or keep the control out until wired). **Test:** Open `FadeEditorPanel`, toggle `hearSwitch` off/on and drag the curve -> transport/audition state is completely untouched. |
| A2.2 | **`FadeBendSlider` is a plain `juce::Slider`, not `ValueSlider` (violates ADR-0278 d11/d13).** | `src/juce/ui_arrangement.cpp:2246-2264` | **Scenario:** Unlike the shared `ValueSlider`, `FadeBendSlider` has no Shift fine-drag, no typed entry, and no Ctrl/Cmd+click or Delete reset (only double-click reset). **Test:** Focus `bendSlider` and press Delete, or Ctrl/Cmd+click it, or hold Shift while dragging -> none of the shared value-control gestures work. |

#### A3. Undo (exactly one step per user action; zero when nothing changes)

**Confirmed clean:** `doneFade()` (delegates to `fade_commands.cpp:268`, which skips unchanged clips), `endCurveShaping()` (`:9028` guards `drag->points == drag->before`), `pasteClipVolumeCurve()`, multi-clip `CurveDrag::Kind::Line`, and multi-clip `fadeDrag_` each submit one batch (1 Undo step).

| # | Undo defect | File and line (`cf195cd94`) | Scenario & smallest proving test |
|---|---|---|---|
| A3.1 | **`FadeEditorPanel::doneCrossfade()` writes a no-op Undo step (`Undo Change Crossfade`) when nothing changed.** | `src/juce/ui_arrangement.cpp:2776, 2784-2798, 2950, 3089-3090, 3139-3148` | **Scenario:** Unlike `doneFade()`, `doneCrossfade()` builds two `clip.setFades` ops and calls `root_.submitEdits(std::move(ops))` unconditionally whenever `crossTouched_` is true (`:3089, 3139-3148`). Any of four non-changes sets `crossTouched_ = true` and writes an Undo step for zero change: (a) pressing and holding on a crossfade point without dragging (`mouseDrag` `:2950` calls `shapeChanged()` unconditionally); (b) typing the existing length `"500"` (without `" ms"`) or an over-limit length `"5000"` when the crossfade already fills the overlap (`commitLength` `:2796` sets `crossTouched_ = true` even when `ticks == inTicks_`); (c) dragging a point and moving it back to its original coordinates; (d) switching to the Crossfade tab on an un-crossfaded pair after editing Fade In and clicking Done (see A1.1). Minor related input bug: `commitLength` (`:2776`) uses `retainCharacters("0123456789.")`, silently turning typed `"-100"` into `+100 ms`. **Test:** On an existing full-overlap 500 ms crossfade, open Crossfade tab, type `"5000"` + Return, click Done -> `OpJournal::headSeq()` increments by 1 with identical fades. |
| A3.2 | **Slipped clicks on `fadeDrag_` (`:9952-9975`) and `CurveDrag::Kind::Point` (`:8515`) write spurious Undo steps.** | `src/juce/ui_arrangement.cpp:8515, 9952-9975, 10251-10256` | See A1.2: a 2 px slip on a fade handle or an existing clip-volume point writes a `Change Fade` / `Move Volume Point` Undo step instead of treating the gesture as a click. |

#### A4. Format staging (`RESERVATIONS.md`)
- **Clean:** Touches zero schema, migration, or store files; remains on `1.24`.

#### A5. Audio-thread safety & cross-compiler cleanliness
- **Audio-thread safety: Clean.** Zero audio-callback code touched.
- **Cross-compiler cleanliness:** All 3 non-JUCE headers (`fade_presets.hpp`, `fade_edits.hpp`, `waveform.hpp`) compile cleanly with `g++ -std=c++20 -Wall -Wextra -Werror`. Static scan of the `+2,507` JUCE lines found no MSVC `/W4 /WX` or Clang narrowing/C++23 issues (note: `src/juce/ui_arrangement.cpp` could not be compiled in this headless Linux VM).

#### A6. Weakened or hollow tests

| # | Test issue | File and line (`cf195cd94`) | Why it fails to prove the behaviour |
|---|---|---|---|
| A6.1 | **Tests a dead switch's default toggle state as if it were wired.** | `tests/test_ui_shell.cpp:23177` | Asserts `editor->hearSwitch.getToggleState()` — checks only the constructor's `setToggleState(true)`, proving nothing about audio preview (which does not exist; see A2.1). |
| A6.2 | **`cf195cd9`'s slipped-click test never checks the added point's dB, hiding the bug at `ui_arrangement.cpp:8515`.** | `tests/test_ui_shell.cpp:23918-23929` | Claims *"a click on the line with a two-pixel slip adds one point to that clip and moves no line"*, but only checks `noLineMove` and `curveOf(first).size() == firstCurve.size() + 1` — never checks that the added point stayed at the line's dB (it was actually dragged 2 px off the line by `:8515`), and never tests a 2 px slip on an existing point or fade handle. |
| A6.3 | **No preset-file safety tests.** | `tests/test_ui_shell.cpp:23292-23320` | Tests only valid save/load/delete round-trips; never tests corrupt JSON, future `version != 1`, unreadable file, or duplicate preset name overwrite (A1.3). |

*(Note: `test_ui_shell.cpp:23060` narrowed the two `#865` `blank(...)` anti-sheet-note rectangles from `{230,2,480,40}` -> `{320,2,380,40}` and `{16,bottom+4,1000,22}` -> `{16,bottom+4,area.getWidth(),22}`; verified this was only to accommodate the new `Crossfade` tab and right-column presets, not to hide sheet notes.)*

#### A7. Merge conflicts with `origin/main` (`daecd3f2b`)
- **Zero conflicts:** `cf195cd94` already merged `daecd3f2b` at `9ed8af10`. Also merges cleanly with Chain B (`git merge-tree --write-tree cf195cd94 7c4c359d6` exits `0`, tree `f3c132a5`).

---

### Chain B — `origin/basics/finish2-chain` (`7c4c359d6`)

#### B1. Does it still hold what `#865` fixed?

Chain B is based on `f42b99471` (pre-`#865`/`#866`), so `#865` fixes arrive cleanly on merge (zero textual conflicts; see B7). Checking Chain B's own new UI against `#865`'s standards:

| # | Defect | File and line (`7c4c359d6`) | Scenario & smallest proving test |
|---|---|---|---|
| B1.1 | **SC-504 Color Cab `Gamma`, `Smoothing`, `Pitch` knobs use plain `juce::Slider` instead of `ValueSlider` — missing `movedPastSlop` (4 px), Shift fine-drag, and Ctrl/Cmd+click / Delete reset.** | `src/juce/ui_devices.cpp:1269, 1321-1347` | **Scenario:** Clicking a Color Cab knob to double-click-reset it with a 1 px mouse slip on click 1 triggers `onDragStart` -> tiny value change -> `onDragEnd` -> `submitColorCabOptions` (`:1338-1343`) -> starts an async FIR rebuild, **disables the slider before click 2 arrives**, and commits an Undo step for a slipped click. Also violates ADR-0278 d11/d13 (no Shift fine-drag, no Ctrl/Cmd+click or Delete reset). **Test:** In `test_ui_shell.cpp:colorCabTile`, press `Gamma`, drag 2 px, release -> `colorCabBuilding` becomes true and a rebuild job starts instead of being ignored within 4 px slop. |
| B1.2 | **SC-504 Color Cab non-card fallback layout makes all new controls visible at `0×0` bounds.** | `src/juce/ui_devices.cpp:2128-2137`; `src/juce/ui_builtin_cards.cpp:434` | **Scenario:** `DevicePanelView::resized()` calls `showColorCabControls(!isFolded && data && data->available)` (`ui_devices.cpp:2132`) before `if (layoutBuiltinCard(isFolded)) return;` (`:2136`), while `placeColorCabControls(...)` is called **only** inside `layoutBuiltinCard` (`ui_builtin_cards.cpp:434`). Whenever `layoutBuiltinCard` returns `false` (fallback/configuring view), all 5 Size buttons, 3 design sliders, and 4 captions are set visible with zero bounds (never laid out). **Test:** Put Color Cab into fallback view (where `layoutBuiltinCard` returns `false`), call `resized()`, and check `colorCabSizeButton(256)->getBounds().isEmpty()` -> true despite `isVisible() == true`. |

#### B2. Anything VISIBLE not called for by a row, agreed sheet (`devices-8.html`), or Live 12

**Confirmed clean against sheets and Live 12:**
- **SC-504 Color Cab:** `"Its sample"`, `"The colour taken from it"`, `"HOW THE COLOUR IS MADE"`, Size buttons (`64, 128, 256, 512, 1024` with `1×..16× work` tooltips), and `Gamma` / `Smoothing` / `Pitch` knobs all match `devices-8.html:40, 43, 48`, and the sheet's grey explanatory note (*"changing one of these rebuilds..."*) was properly omitted.
- **SC-505 Echo:** Unit-fraction Sync readouts (`1/60`, `1/16`, etc.) and `reduceClipRegion`-clipped Character readouts (`ui_builtin_cards.cpp:285`, inside existing `ScopedSaveState` at `:255`) match SC-505.
- **SC-277 & SC-406:** Mixer `Audio From` track submenus (`Pre FX`, `Post FX`, `Post Mixer`), `Audio To` (`Sends Only`, `No Output`), and `MIDI To` (`MPE` -> `Lower Zone`/`Upper Zone` -> `Channel 2` / `Channels 2-16`) match Live 12 and stay completely hidden on `1.24`.

**Minor functional/UI edge cases found:**

| # | Defect | File and line (`7c4c359d6`) | Scenario & smallest proving test |
|---|---|---|---|
| B2.1 | **`audioOutputChoices` ignores `plan.trackInputs` when filtering cycles, and `audioInputMenu` lists tracks that would cycle.** | `src/juce/ui_shell.cpp:5192-5226`; `src/juce/ui_mixer.cpp:1143-1149` | **Scenario:** Track A has `Audio From = Track B (Post Mixer)` (staged 1.31). Opening Track A's `Audio To` menu calls `audioOutputChoices(A)`, which builds `upstream` only from `plan.edges` (`ui_shell.cpp:5193`), omitting `plan.trackInputs`. Track B is therefore offered as an enabled `Audio To` choice (only refused after the user clicks it via `validateAudioRouting` at `:5330`). Likewise, `audioInputMenu` (`ui_mixer.cpp:1143-1149`) lists downstream tracks that would loop. **Test:** Set Track A's `Audio From = Track B`, call `root.audioOutputChoices(trackA)` -> returns `trackB` even though `setTrackAudioOutput(trackA, trackB)` then refuses it. |
| B2.2 | **SC-505 Echo `paramText` divides `4 / real` without checking `real > 0`, and non-unit fractions accepted on input display back as decimal `qn`.** | `src/juce/builtin_host.cpp:42-50, 137-143` | **Scenario:** (a) For normal `Echo.pd` values `min = 0.0625`, `real > 0` holds; however `natural(declaration, value)` does not clamp out-of-range `value`, so if a non-normalized/corrupted value produces `real <= 0`, `static_cast<int>(std::round(4 / real))` invokes UB (`inf` -> `int`). (b) Typing `"3/16"` is parsed by `echoNoteNumber` (`:42-50`) as `0.75 qn`, but `paramText` (`:137-143`) formats only `1/N` unit fractions, displaying `"0.75 qn"` instead of `"3/16"`. **Test:** Call `echo.paramText("6", -1.0)` -> `4 / real` overflows/UB; call `echo.parseParamText("6", "3/16")` then `paramText("6", *parsed)` -> returns `"0.75 qn"`. |

#### B3. Undo (exactly one step per user action; zero when unchanged)
- **Confirmed clean across all four features:**
  - **SC-504 Color Cab (`sample_slots.cpp:155-163`, `ui_devices.cpp:1287-1293`):** `options != previous` and `options != sample->colorCabOptions()` guard no-ops; Size or Design rebuild writes 1 Undo step (`"Change Color Cab Size"` / `"Change Color Cab Design"`) restoring both options and derived kernel. (Exception: 1 px slip on plain `juce::Slider`, see B1.1.)
  - **SC-505 Echo:** Display/parse only; Undo unchanged.
  - **SC-277 (`ui_shell.cpp:5299-5388, 5401-5404`; `track_audio_output.cpp:95-115`; `track_audio_input.cpp:86-102`):** `setTrackAudioOutputMode`, `setTrackAudioInput`, `setTrackAudioOutput`, and `setAudioInput` each guard no-ops and submit 1 batch (1 Undo step); `track_image.cpp:433` + dynamic FK introspection preserve `track_inputs` and `track_outputs` across track delete, duplicate, Undo, and Redo.
  - **SC-406 (`ui_shell.cpp:5247-5272`, `ops_catalog.cpp:1004-1028`):** `route.midiOutput == output` and `prepared.requests.empty()` guard no-ops; switching port/channel/zone commits disconnect+connect in 1 batch (1 Undo step); `routing.disconnect` inverse captures the raw `routing` row (`channel_map` BLOB verbatim).

#### B4. Format staging rule (`adi_daw/collab/RESERVATIONS.md`, "The order of the minors")

- **Do `1.28` and `1.31` stay switched off on `main` (`1.24`)? YES.** `src/adi/store.hpp:55` keeps `kSchemaMinor = 24`; `kMidiMpeSchemaUserVersion = 1028` and `kTrackRoutingSchemaUserVersion = 1031` are gated by `if constexpr (kUserVersion >= ...)` in `src/adi/store.cpp:281-285`. `docs/format/schema.sql` is untouched; 1.31 DDL lives only in `docs/format/pending/track-routing-1.31.sql`.
- **Does anything write `1.28` or `1.31` in a real project today? NO.**
  - `1.28`: `routingConnectApply` (`ops_catalog.cpp:961`), `readModel`/`decodeMidiOutput` (`store_rows.cpp:66, 81, 487`), `SnapshotBuilder` (`snapshot.cpp`), and `MixerStrip::midiOutputMenu` (`ui_mixer.cpp:1327`) all require `rows::midiMpeRoutingAvailable(store)` (`PRAGMA user_version >= 1028`).
  - `1.31`: `track_audio_input.cpp:46, 116`, `track_audio_output.cpp:31, 86, 98`, `store_rows.cpp:253, 269`, `snapshot.cpp`, and `ui_mixer.cpp:1143, 1449` all require `tableExists("track_inputs")` / `tableExists("track_outputs")`.
- **Does an older `1.24` build open a `1.28` or `1.31` file safely?**
  - **`1.28` (SC-406): SAFE.** A `1.24` build opens a `1.28` file read-write (SPEC §11), ignores unknown `mpeZone`/`mpeMembers` CBOR keys in `routing.channel_map`, plays on the saved single `midiChannel`, and leaves the `channel_map` BLOB intact unless that route is edited.
  - **Defect B4.1 — `1.31` (`docs/format/pending/track-routing-1.31.sql`): missing `extensions` marker causes silent playback divergence on `1.24` builds AND crashes `track.duplicate` on pre-Chain-B `1.24` builds:**

| # | Format / backward-compat defect | File and line (`7c4c359d6`) | Scenario & smallest proving test |
|---|---|---|---|
| B4.1 | **`track-routing-1.31.sql` writes no `extensions` marker (`essential`), so older `1.24` builds silently route `No Output` / `Sends Only` tracks to Master and crash when duplicating a track used as another track's `Audio From` source.** | `docs/format/pending/track-routing-1.31.sql:1-14`; `src/adi/track_image.cpp:433-436` | **Scenario:** (a) Unlike `1.24`'s `clip_volume_envelopes` / `clip_fade_shapes` (which stamp an `essential` marker with `min_reader = 0`, ADR-0278 d16, so older builds refuse to play the song wrong), `track-routing-1.31.sql` stamps no `extensions` row. A `1.24` build opens a `1.31` song read-write with zero warning, **silently playing `No Output` and `Sends Only` tracks straight to Main** and reverting `Audio From = Track X` to `tracks.input_ref`. (b) On a `1.24` build shipped *before* Chain B (lacking `track_image.cpp:433`'s `else if (row.table == "track_inputs")` filter), duplicating Track 11 when Track 12 has `track_inputs(track_id=12, source_track_id=11)` fails with SQLite `UNIQUE constraint failed: track_inputs.track_id` because `TrackCopyImage` pulls Track 12's row via `source_track_id`'s `ON DELETE CASCADE` FK and tries to insert a second row with `track_id=12`. *(Once Chain B is on `main`, `track_image.cpp:433` prevents (b) for builds from Chain B onward, while (a) remains until 1.31 adds an `essential` marker or explicitly documents silent degradation.)* **Test:** Open a `1.31` project (with Track 1 `no_output` and Track 12 `track_inputs` -> Track 11) on `daecd3f2b`: Track 1 plays to Main, and `track.duplicate` on Track 11 throws `UNIQUE constraint failed: track_inputs.track_id`. |

#### B5. Audio-thread safety & cross-compiler cleanliness
- **Audio-thread safety: Confirmed clean.** Verified lock-free and allocation-free across every audio-callback path added or changed by Chain B:
  - `AudioInputRecorder::captureAndRender` (`src/adi/engine/audio_recording.cpp:1057-1116`): `tapBuffer`/`tapOutput` preallocated in `start()`; `stageStereo` writes directly into the preallocated ring.
  - `GraphHost::RenderBlock::trackRecordingTapNode` / `copyTrackRecordingTap` (`src/adi/engine/host.cpp`): `noexcept`, fixed-order scan over `receivers`, no allocation/locks.
  - `Session::InputMonitors::Source::process` (`src/adi/engine/session.cpp:252-281`): `noexcept`, copies from `io.sidechain`/`io.sidechain64` or hardware input.
  - `Session::MidiHardwareNode::processMpe` (`src/adi/engine/session.cpp:1087-1119`): `MpeRuntime` (with fixed `std::array<MpeOut, 4096> scratch`) is allocated once off-thread in `MidiHardwareNode`'s constructor; `processMpe`, `MpeRouter`, `encodeMpeMidi1`, and `MidiOutputFeed` are allocation-free and lock-free. (`MidiPortHost::Output`'s `std::map` / `zones` live strictly on the off-audio `runOutput` worker thread in `src/juce/app_midi_ports.cpp`.)
- **Cross-compiler cleanliness:** All 12 headless suites compiled cleanly under GCC 13.3.0 `-DADI_WERROR=ON` (zero warnings). Static scan of the JUCE files (`ui_devices.cpp`, `ui_mixer.cpp`, `ui_mpe_menu.hpp`, `ui_shell.cpp`, `app_midi_ports.cpp`, `builtin_host.cpp`, `builtin_samples.cpp`, `builtin_cards/*`) found no obvious MSVC `/W4 /WX` or Clang failures (noting `std::ranges::any_of`/`all_of` in `app_midi_ports.cpp:77, 83`, `session.cpp:1749`, `ui_mixer.cpp:1310`, `ui_shell.cpp:5232` all include `<algorithm>`; JUCE targets could not be compiled on this Linux VM).

#### B6. Weakened or hollow tests
- **No existing tests weakened or removed.** New tests in `test_audio_recording.cpp`, `test_midi_clips.cpp`, `test_plan.cpp`, `test_session.cpp`, `test_track_delete.cpp`, `test_ui_document.cpp`, `test_builtin_devices.cpp`, and `test_ui_shell.cpp` (`midiOutputMpeZoneDebt`, `echoReadouts`, `colorCabTile`) assert real audio outputs, wire bytes, SQL rows, Undo/Redo, and staging refusals.
- **Coverage gaps matching the defects above:**
  - `test_ui_shell.cpp:colorCabTile` (`:7265-7365`) exercises `colorCab_` only inside the builtin card (`layoutBuiltinCard == true`) and invokes slider edits programmatically without testing 1 px click-slip / double-click reset (B1.1) or the fallback layout (B1.2).
  - No test calls `audioOutputChoices` when `track_inputs` is active (B2.1).

#### B7. Merge conflicts with `origin/main` (`daecd3f2b`)

- **Textual conflicts: ZERO.** `git merge-tree --write-tree daecd3f2b 7c4c359d6` exits `0` (tree `4338e3ce`), and merging both Chain A and Chain B (`git merge-tree --write-tree cf195cd94 7c4c359d6`) also exits `0` (tree `f3c132a5`).
- **11 files touched by both `origin/main` (`f42b99471..daecd3f2b`) and `basics/finish2-chain` (`7c4c359d6`) — map for `win`:**

| File | What `origin/main` changed (`f42b99471..daecd3f2b`) | What `finish2-chain` changed (`7c4c359d6`) | Merge note |
|---|---|---|---|
| `src/adi/engine/gesture_preview.cpp` | Frozen-track refresh on metronome/transport settings (`:717, 750`) | `track_inputs`/`track_outputs` in `materialTables`/`topology` (`:33, 140`) & `trackInputMonitorFor` (`:626-656`) | Disjoint hunks; clean. |
| `src/adi/engine/session.cpp` | Metronome floor silence in `triggerClick` (`:4748`) | `InputMonitors`, `startRecording` TrackTap, `MidiHardwareNode` MPE, `validateRouting`, `RenderBlock` tap callbacks | Disjoint hunks; clean. |
| `src/adi/store.cpp` | Read-only folder open fallback in `openWithLease` (`:759`) | Staged `1.28` and `1.31` entries in `migrationSteps()` (`:280`) | Disjoint hunks; clean. |
| `src/adi/ui/project_document.cpp` | Take dropout wording (`:4319, 4444, 4731-4743`) | `syncMonitorInputs` (`:1415`), `colorCabDesignJob` (`:3057-3074`), `startRecording` TrackTap (`:4194-4266`) | Disjoint hunks; clean. |
| `src/adi/ui/project_document.hpp` | Take dropout fields (`:382-387, 652-657`) | `colorCabDesignJob` / `colorCabOptions` (`:433-437`) | Disjoint hunks; clean. |
| `src/juce/ui_main.cpp` | Export presets hardening, timed backup yield, take dropout message (`:1046-1710`) | `rebuildColorCab` / `colorCabDesignJob` (`:2754-2757`) | Disjoint hunks; clean. |
| `src/juce/ui_mixer.cpp` | Take lanes switch drawing in `MixerPanel::paint` (`:2549`) | `Audio From` track/tap chooser, `Audio To` modes, `MIDI To` MPE submenu (`:1-1515`) | Disjoint hunks; clean. |
| `src/juce/ui_shell.cmake` | Hardened-runtime macOS signing & Ctrl+S CI test (`:186-225`) | `ADI_TRACK_ROUTING_SCHEMA` compile definition on `adi_ui_document_tests` (`:44`) | Disjoint hunks; clean. |
| `tests/test_ui_document.cpp` | `dropoutsWhileRecordingAreSaid` (`:4820-4848`) | `colorDeviceUndo` SC-504 (`:1784-1840`), `trackAudioInputRecording` (`:3457-3555`) | Disjoint hunks; clean. |
| `tests/test_ui_shell.cpp` | `#865`/`#866` UI tests (56 hunks across file) | `echoReadouts` (`:4615`), `colorCabTile` (`:7191-7365`), `midiOutputMpeZoneDebt` (`:27009`) | Disjoint hunks; clean. |
| `tools/validate_schema.py` | Updated `9c` description in `Checks, in order:` header docstring (`:48-52`) | Added `[9d]` (1.28) and `[9e]` (1.31) checks (`:980-1030`) | **Semantic drift:** merge keeps `main`'s `9c` docstring, and `9d`/`9e` should be added to the `Checks, in order:` docstring header. |

---

## 2026-12-03 — Adversarial review (read-only): PR #865 (`6fb94cbe1`, sanity-check fixes) and PR #866 (`daecd3f2b`: selected-clip look, fader-lane floor, Live's round breakpoints, Info pitch readout) on `origin/main` (`daecd3f2b`)

*Build & test check (`origin/main` `daecd3f2b`, Ubuntu 24.04, GCC 13.3.0, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- All **6/6 Python validators** passed (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
- **25/25 focused headless test suites** compiled cleanly with `-DADI_WERROR=ON` (zero warnings) and **25/25 passed** (`adi_store_tests`, `adi_project_files_tests`, `adi_tracked_render_queue_tests`, `adi_cue_monitor_tests`, `adi_metronome_clicks_tests`, `adi_automation_snapshot_tests`, `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_undo_declared_reads_tests`, `adi_export_destination_tests`, `adi_automation_splice_store_tests`, `adi_automation_splice_tests`, `adi_curves_tests`, `adi_automation_tests`, `adi_render_queue_tests`, `adi_automation_edits_tests`, `adi_automation_lanes_tests`, `adi_automation_range_undo_tests`, `adi_automation_shapes_tests`, `adi_automation_recording_tests`, `adi_clip_envelopes_tests`, `adi_heavy_job_playback_tests`, `adi_migrate_tests` [475 checks], `adi_undo_sequence_tests sequences` [3938 checks], `adi_ui_document_tests` [1461 checks, 0 failures solo: `1.02x` / `1.15x`; note: failed 1/1461 under parallel load due to `SC-417` divide-by-zero at `test_ui_document.cpp:837-838` when `20 x 2` measured `0.000 ms`, see 5.6]).
- **Could not build:** JUCE window targets (`adi_app`, `adi_ui_shell_tests`, `adi_ui_shared_analysis_tests`, `adi_ui_read_only_save_tests`) because this Linux VM lacks `libasound2-dev`/`libxrandr-dev`/`libgl-dev` development headers. All `src/juce/*` findings are from reading `daecd3f2b`, and every Item 3 math finding was verified with an exact pure-Python port of `dsp::Spectrum::analyse` (1024-pt periodic Hann) and `spectralPeakNear`.

---

### 1. PR #865 (`6fb94cbe1`) fixes — checked against their commits and nearby paths

**Checked and confirmed CLEAN:**
- **Esc keeps selection (`dee8ea1a`):** `TrackHeaderList::focusSelected()` (`src/juce/ui_arrangement.cpp:3836-3846`) no longer clears clip/time/loop/locator/meter selection, and Left/Right fold works when `keyboardFocus_ || nothingElse`.
- **Control Bar no longer resets (`6a945381`):** `onValueReset` removed from Tempo, Time Signature, Position, Loop Start, and Loop Length; `BarValue::keyPressed` (`src/juce/ui_controlbar.cpp:486`) consumes Delete/Backspace without resetting or deleting song selection, and double-click opens typed entry.
- **Metronome floor silent & frozen-track refresh (`704debf7`, `f9ce6eb0`, `3aa2e89c`):** `metronomeLevelGain` (`src/adi/transport_settings.hpp:18`) returns `0.0` at `<= -70 dB`; `gesture_preview.cpp:721` refreshes frozen tracks on `frozen && owner->transportSettings_ != next->transport`.
- **Timed backup giving way to Freeze/Bounce/Export (`e79970e9`):** Export calls `yieldProjectBackup()` (`src/juce/ui_main.cpp:1190, 1689-1695`) to stop and wait for `backupJob_` before claiming the export file-save gate; Freeze/Bounce (`src/adi/ui/project_document.cpp:1970`) and Collect and Export (`src/juce/ui_main.cpp:4092`) call `tryStartHeavyJob` -> `current->giveWay()` (`src/adi/render/heavy_job.cpp:78`) without colliding on `FileSaveAdmission` (concurrent `saves` are admitted, `src/adi/project_files.cpp:62-86`), and `pollProjectBackups` (`ui_main.cpp:1703-1710`) re-queues a yielded backup once the user's job ends. (Note: `yieldProjectBackup()` blocks the UI thread in `backupJob_.wait()` until the backup reaches its next cancellation check.)
- **Clip volume curve Ctrl/Cmd+click (`379a68b0`) & empty-line double-click (`3cf5778c`):** Ctrl/Cmd+click replays as a clip click via `skipCurvePress_`; double-clicking an empty volume line records `lastCurveAdd_` with `undoHeadTxn()` and undoes click 1's point on click 2, leaving zero Undo steps.
- **Auto Fades unchanged lengths (`4c45be18`):** `AutoFadesPanel::commitLength` (`src/juce/ui_arrangement.cpp:2167-2180`) formats to 3 decimals and writes nothing when unchanged (minor: `retainCharacters("0123456789.")` strips `-`, turning typed `"-5"` into `+5 ms`).
- **Export pre-render checks (`19f03e38`, `7f84cbf0`, `83effd12`):** "If a file exists: Stop" checks folded filenames before render and names the file on delivery clash; case-folding uses the renderer's own Unicode folder; unreadable `export-presets.json` (corrupt or `chmod 000`) is left untouched and refuses preset saves.

**Confirmed defects in #865:**

| # | Defect | File and line (`daecd3f2b`) | Scenario & smallest proving test |
|---|---|---|---|
| 1.1 | **Export over an existing file without hard links STILL fails to restore the old file on Cancel/failure on the target volumes (FAT32, exFAT, SMB/NAS).** | `src/adi/ui/export_destination.cpp:211-215, 308-324`; `src/adi/media/publish_file.cpp:1207-1212` | **Scenario:** When `createRecoveryLink` fails (`:295`), `prepare` copies the file (`:312`) and moves the user's original to Trash (`:329`). On Cancel/failure, `restoreRecoveryCopy` calls `media::publishFile(backup, destination, {}, media::PublishPolicy::AtomicOnly)` (`:211`). `AtomicOnly` uses `renameatx_np(..., RENAME_EXCL)` (macOS) / `SYS_renameat2(..., RENAME_NOREPLACE)` (Linux) and returns `PublishStatus::failed` immediately on `EOPNOTSUPP`/`EINVAL`/`ENOTSUP` (`publish_file.cpp:1212`) without falling back. The exact volumes lacking hard links (FAT32, exFAT, many SMB/NAS mounts) also reject `RENAME_NOREPLACE`/`RENAME_EXCL`, so `restoreRecoveryCopy` fails with `state_not_recoverable` and leaves the destination deleted (only in Trash). Also, `fs::copy_file` at `:312` is never `fsync`'d before `moveToTrash` at `:329`. **Test:** In `test_export_destination.cpp:replacementWithoutHardLinks`, run rollback with `publishHooks.rename` also returning `errc::operation_not_supported` (or on a loopback `vfat`/`exfat` mount) -> `delivery.rollback()` fails with `"could not be restored"` and `target` is missing. |
| 1.2 | **A WAL-mode `.adi` in a read-only folder STILL refuses to open instead of opening read-only (`975b2039`).** | `src/adi/store.cpp:698-709, 758-775` | **Scenario:** `PRAGMA application_id` (`:699`) executes *before* the `:758` read-only fallback. When a `.adi` in a read-only folder has WAL header bytes (e.g., unclean close, copied while open, or sibling `-wal` without `-shm`), SQLite tries to create `-shm` on `:699`, throws `SQLITE_READONLY`/`SQLITE_CANTOPEN`, and `:705-708` returns `nullptr` (`StoreError::ProjectFolderReadOnly`) before `:758` is ever reached. (Even `:769`'s `SQLite::OPEN_READONLY` without `immutable=1` cannot open a WAL DB without `-shm` in a read-only folder.) **Test:** In `test_store.cpp:testWalWithoutSharedIndexOnProtectedStorage`, call `Store::open(project, error)` on the WAL-mode `Protected.adi` in the read-only folder -> returns `nullptr` (`ProjectFolderReadOnly`) instead of opening read-only. |
| 1.3 | **`movedPastSlop` (`442de108`) missed multiple `mouseWasDraggedSinceMouseDown()` sites in `ui_arrangement.cpp`, breaking breakpoint clicks, existing clip-volume double-clicks, fade-editor point clicks, and take-lane clip clicks.** | `src/juce/ui_arrangement.cpp:2367, 7228, 7246, 7954, 8198, 8209, 8253, 8291` | **Scenario:** JUCE sets `mouseWasDraggedSinceMouseDown()` true on a 1 px slip OR a 300 ms stationary hold. (a) `pointDrag_` `mouseUp` (`:8291`) checks `!e.mouseWasDraggedSinceMouseDown()` while drag does not begin until `kAutomationDragSlop = 4 px`, so clicking/double-clicking an automation breakpoint with a 1–3 px slip (or 300 ms hold) **silently does nothing** (`finishAutomationPointClick` skipped). (b) `CurveDrag::Kind::Point` (`:7228`) still uses `e.mouseWasDraggedSinceMouseDown()`, so double-clicking an *existing* clip volume point with a 1–3 px slip on click 1 commits **2 Undo steps** (`"Move Volume Point"` + `"Delete Volume Point"`); `Kind::Bend` (`:7246`) has no slop guard at all; `FadeEditorPanel::mouseDrag` (`:2367`) uses `e.mouseWasDraggedSinceMouseDown()` so a 1 px slip on an interior fade point mutates `shape_` and makes Done write a shifted curve. (c) `takeGesture_` (`:7954, 8209`) uses `e.mouseWasDraggedSinceMouseDown()`, so clicking a take-lane clip with a 1 px slip creates a tiny swipe selection instead of copying the whole clip (`:8215`). **Test:** In `test_ui_shell.cpp`, click an automation breakpoint (or double-click an existing clip volume point) with a 2 px drag between press and release -> breakpoint click is dropped / volume double-click produces 2 Undo steps. |
| 1.4 | **`FadeEditorPanel::done()` (`772ebc3d`) fails to write a chosen shape to other selected clips when it matches `clips_.front()`.** | `src/juce/ui_arrangement.cpp:2249, 2264-2286, 2383-2407, 2431` | **Scenario:** `starts_` is initialized solely from `clips_.front()` (`startingShape`, `:2270`). Select Clip A (Equal Power) and Clip B (Linear), open Fade Editor (whose banner at `:2431` says `"2 clips selected: what you change here changes all of them"`), click the **Equal power** tile to unify both clips, and click Done. Because `sides_[0] == starts_[0]`, `changed[0]` is `false` (`:2384`) and `done()` returns `true` without writing anything — Clip B stays Linear. **Test:** In `test_ui_shell.cpp`, open `FadeEditorPanel` on `{clipA, clipB}` where `clipA` has `preset(1)` and `clipB` has `preset(0)`, call `setShape(preset(1))` and `done()` -> `clipB` remains `preset(0)`. |
| 1.5 | **`MetronomeVolumeRow` typed-in-place `entry_` (`3a77ab3f`, `c46499aa`) drops Enter/Escape if clicked/focused and stays stranded open when hover leaves the row.** | `src/juce/ui_controlbar.cpp:67-73, 84-94, 111-136` | **Scenario:** `entry_` never sets `onReturnKey`, `onEscapeKey`, or `onFocusLost`, relying solely on `MetronomeVolumeRow::keyPressed` (`:84-94`) while the popup menu forwards keys to the highlighted row. (a) Clicking inside the visible `entry_` text box (to move the caret or select digits) lets `entry_` grab keyboard focus on peers that permit it, after which `juce::TextEditor::keyPressed` swallows Return and Escape without calling `finishEntry()` or hiding `entry_`. (b) Moving the mouse to another menu row while `entry_` is open leaves `entry_` visible and un-committed while keys route to the other row. **Test:** In `test_ui_shell.cpp:loopMetronome`, open `clickEntry`, call `clickEntry->keyPressed(enter)` / `clickEntry->keyPressed(escape)` directly -> neither commits nor hides `clickEntry`. |
| 1.6 | **Agent render `contentDigest` (`0f77d9dc`) silently swallows SQLite errors during digesting and re-hashes the whole DB twice per check after any click.** | `src/adi/digest.cpp:113, 127-129, 151-153`; `src/adi/control/render_jobs.cpp:34-39, 103-105, 193, 201` | **Scenario:** (a) `digestProject` runs per-table `SELECT`s outside a single read transaction and catches/ignores all `std::exception` (`digest.cpp:113, 127, 151`); on a `SQLITE_BUSY` timeout (e.g., rollback-journal synced folder during a UI write) it silently skips tables instead of failing, producing a torn/false-stale digest (or false match if both omit the same table). (b) `unchanged()` (`render_jobs.cpp:104`) never refreshes `capture.version` once a click changes `data_version`, so every subsequent check runs two full DB+blob scans (`:193` and `:201`). (Verified: `src/adi/render/` reads no `session_state` keys, so excluding `session_state` in `digestProject` does not miss audible song edits.) **Test:** In `test_tracked_render_queue.cpp`, hold an `EXCLUSIVE` write transaction on a rollback-journal fixture during `contentDigest` -> `digestProject` silently returns empty/partial tables instead of throwing. |

---

### 2. SPEC §6.3.3 "A fader's lane has a floor" (`d687f7d0`) — audit of every segment reader

**Confirmed consistent (all pass `laneFloor` to `curveSliceValue` / `automationSegmentValue` / `envelopeValue`):**
- Engine `fill` and `valueAt` (`src/adi/engine/automation.cpp:47, 94, 131`)
- Engine clip envelopes (`src/adi/engine/automation_clips.cpp:188`)
- Window drawing, hit tests, readout, drag, keyboard insert, and mixer follow (`src/adi/ui/automation_mode.hpp:172, 360-386, 407-408`; `src/juce/ui_arrangement.cpp:4875, 5011, 5256, 5387, 6075, 6428, 6485, 6521, 8842, 8966`)
- Splice/cut guard values and store splice (`src/adi/automation_splice.cpp:73`; `src/adi/automation_splice_store.cpp:130, 227-228`)
- Time edits (`src/adi/automation_time_edit.cpp:31, 100, 156, 223, 233`)
- Clipboard `copyLane` (`src/adi/automation_clipboard.cpp:107-108`)
- Simplify (`src/adi/automation_splice.cpp:188-190`): conservatively splits any run that crosses `laneFloor` so `fitsCurve` (`:149`) only runs wholly above or wholly on/below the floor (keeps an extra point on a recorded floor-to-above ramp, never distorts audio).
- Scope note: `src/adi/clip_volume.cpp:41-44` (`clip_volume_envelopes`, `kMinDb = -150`) has no `-70 dB` floor; SPEC §6.3.3 covers only track `volume` and send `gain_db` lanes.

**CONFIRMED MISSED READER:**

| # | Missed reader & failure | File and line (`daecd3f2b`) | Exact math & smallest proving test |
|---|---|---|---|
| 2.1 | **`edit::prepareAutomationTransform` (Stretch & Skew Automation) refits sliced curved segments using raw `-150 dB` silence instead of `laneFloor = -70 dB`, causing a massive (+67.8 dB) level explosion.** | `src/adi/automation_clipboard.cpp:459-462, 486-503` | **Scenario:** On a track `volume` (or send `gain_db`) lane with a curved segment (`Exp`, `curve = 2`, `tension = 0.5`) from `(t=0, -150 dB)` to `(t=2*quarter, 0 dB)`, apply any Stretch/Skew value transform over `[0, quarter]` that keeps the bottom at `-70 dB` (e.g., dragging the top handle slightly). `copyLane` cuts at `quarter`, creating `slice = {0.0, 0.5, -150.0, 0.0}` and right knot `v1 = -70 + 70 * curveShape(2, 0.5, 0.5) = -59.4314 dB`; line `:459` preserves the left knot at `-150.0 dB`. Lines `:500-502` then compute `difference = (v1 - (-150.0)) / (0.150980 - 0) = +599.873 dB`, setting `slice.sourceFirst = -150.0`, **`slice.sourceLast = +449.873 dB`** without applying `laneFloor = -70 dB`! Every floor-aware reader then lifts `sourceFirst` to `-70 dB` and interpolates toward `+449.873 dB`, playing **`-46.72 dB`** at `x = 0.5` (+12.7 dB overshoot) and **`+8.33 dB`** at `x = 0.999` (**+67.76 dB above the `-59.43 dB` endpoint**, clipping past `+6 dB`!). **Test:** In `test_automation_splice_store.cpp`, create a track `volume` lane (`real`, `-150..+6 dB`) with points `(0, -150, curve=2, tension=0.5)` and `(2*quarter, 0)`, run `edit::prepareAutomationTransform` over `[0, quarter]` with `AutomationValueTransform{-70, 6, -70, 0, -70, 0}`, commit, and evaluate `engine::valueAt` at `quarter - 1 sample` -> jumps above `+6 dB` instead of staying `<= -59.43 dB`. |

---

### 3. Info readout's peak fit (`src/juce/ui_analysis.cpp:305-463, 1763-1765`, `1ae63f77`)

**Confirmed accurate for isolated DC-free pure sines:** exact reproduction of `dsp::Spectrum::analyse` (1024-pt periodic Hann, 48 kHz) + `spectralPeakNear` across 16 phases gives `0.00 c` error from `20 Hz` (bin `0.43`) up to `23.8 kHz`, and `0.01 c` at `23.9 kHz`.

**Confirmed mathematical & algorithmic defects (all verified via exact Python port of `ui_analysis.cpp:305-463` at 48 kHz / `N = 1024`):**

| # | Defect | File and line (`daecd3f2b`) | Exact proof & smallest test (`test_ui_shared_analysis.cpp`) |
|---|---|---|---|
| 3.1 | **Claims a bogus pitch (and bogus `+4.08 dBFS` level) on non-pitched low-frequency signals (linear ramp & low-pass rumble).** | `src/juce/ui_analysis.cpp:365-368, 431, 443-456` | **Root causes:** (a) Below `nu = 3.0` (`< 140.6 Hz` at 48 kHz/1024), `outerLeft = floor(nu - 2) <= 0 < 1` **skips the left prominence check completely** (`:452`); (b) `fitRealSine` computes least-squares `residual` (`:365-368`) and **never checks its magnitude** (`std::isfinite(error)` at `:444` accepts an arbitrarily bad fit); (c) `fitted` can drift down to the lower clamp `0.05` bins (`2.34 Hz`, far below the 20 Hz spectrogram floor and far from the pointer) while `:456` checks distance against integer `k`, not `fitted`. **Proof:** A non-oscillating linear ramp `0.5 * i / 1024` with pointer at `50 Hz` returns **`2.34 Hz` at `+4.08 dBFS`**; 2-pole `45 Hz` low-pass filtered white noise (`random.Random(0)`, 100 frames) with pointer at `50 Hz` falsely claims a pitch on **`21/100` (21%)** of frames! **Test:** Feed `ramp[i] = 0.5f * i / 1024.f` into `compactSpectrogramPeakReadout` with pointer at `50 Hz` -> `reading->noPeak` is `false`, reporting `2.3 Hz` / `+4.1 dBFS`. |
| 3.2 | **Low-bin sine fit (`k <= 2`, `< 117 Hz`) breaks by > 1 semitone to ~1 octave in the presence of a small DC offset.** | `src/juce/ui_analysis.cpp:355-360, 426-427` | **Root cause:** For `k <= 2`, `fitFirst = 0` (`:426`) includes DC bin `0` in a zero-DC pure-sine model (`fitRealSine`). Any DC offset (asymmetric synth waveform or un-highpassed recording) inflates `bins[0]`, and `fitRealSine` pulls `nu` wildly to explain bin 0 with the negative-frequency image. **Proof:** `55 Hz` (`-6 dBFS`) + DC `0.1` (`-20 dBFS`) reads **`58.74 Hz` (+114 c sharp — A#1 instead of A1)**; + DC `0.5` reads **`32.93 Hz` (-888 c)**. **Test:** Feed `0.1f + 0.5f * sin(2*pi*55*i/48000)` -> reads `> 100 c` off `55 Hz`. |
| 3.3 | **Flat white noise still falsely claims pitches.** | `src/juce/ui_analysis.cpp:451-455` | **Root cause:** Prominence checks only TWO individual bins (`floor(nu - 2)` and `ceil(nu + 2)`) rather than a local median/neighborhood or fit residual. Whenever both single bins happen to hit simultaneous $\chi^2_2$ noise dips, pure white noise passes `kPeakProminenceDb = 25 dB` and claims a note. **Proof:** `random.Random(0)`, 100 white-noise frames × 7 pointer frequencies (`100..8000 Hz`) -> **`2/700` (~0.3%)** false pitches. **Test:** Feed deterministic white noise across 100+ frames and scan pointers -> at least one frame returns `noPeak == false`. |
| 3.4 | **Two close equal tones fail in BOTH separation regimes (real chords say `"no peak"`; semitones/unisons invent a fake middle pitch).** | `src/juce/ui_analysis.cpp:415-425, 451-455` | **Proof (equal `-12.04 dBFS` sines at 48 kHz / `N = 1024`):** (a) **~1.1–3.1 bins apart:** **A3+E4 fifth** (`220 + 330 Hz`, 2.35 bins) and **A4+C5 minor third** (`440 + 523.25 Hz`, 1.78 bins) put the neighbor tone on `outerLeft`/`outerRight`, failing the `25 dB` prominence gate so **both notes return `"no peak"`**! (b) **< 1 bin apart:** **A4+Bb4 semitone** (`440 + 466.16 Hz`, 0.56 bins) and **detuned unison** (`440 + 445 Hz`) merge into a single broad lobe that passes `25 dB` prominence and reports **one fabricated pitch in the middle**: **`451.3 Hz` at `-10.05 dBFS`** (+44 c / -56 c off both notes, +2.0 dB too loud) and **`442.5 Hz` at `-6.16 dBFS`** (+5.9 dB too loud). **Test:** Feed `0.25*sin(220) + 0.25*sin(330)` (both read `noPeak == true`) and `0.25*sin(440) + 0.25*sin(466.16)` (reports `451.3 Hz`). |
| 3.5 | **Minor edges: Nyquist image & non-Hann window gate.** | `src/juce/ui_analysis.cpp:425, 1763` | (a) Near Nyquist (`k > kImageFitBins = 8`), `fitRealSine` does not model the Nyquist image (`23,950 Hz` at 48 kHz has `1.64 c` / `0.89 dB` error). (b) Line `:1763` skips `spectralPeakNear` whenever `shown_->request.window != dsp::Window::Hann`, returning `"no peak"` on every frequency for any other window (dormant while `:926` hardcodes `Window::Hann`, but a trap once DF-W79 exposes window choice). |

---

### 4. Visible additions in #865–#866 not called for by a row, sheet, or Live behaviour

| # | Visible addition | File and line (`daecd3f2b`) | Basis check |
|---|---|---|---|
| 4.1 | **`"No Colour"` menu item in the Locator context menu (`0faf2b5b`).** | `src/juce/ui_arrangement.cpp:771-774` | Live 12's locators have no colour (`docs/SANITY-CHECK.md:504` SC-365 notes `"new (an ADI addition: Live's locators have no colour)"`), and no sheet, row, or ADR asked for `"No Colour"` on locators; added unilaterally alongside the selected-locator highlight fix. |
| 4.2 | **Standalone floating `juce::TooltipWindow` on `AudioExportWindow` (`b856acc4`).** | `src/juce/ui_export.cpp:1200` | Adds floating tooltip popups on disabled rows inside the Export dialog, whereas the app's tooltip rule restricts floating tooltips (`ADR-0203 d5`, `v1.0-ableton-rule.md:104`, main window shows icon titles only) and no Export sheet calls for floating tooltips on the Advanced lists. |
| 4.3 | **Export `Add:` row dynamically prepending `Song`, `Part`, `Track` pills (`f68adbe0`) & preset overwrite `"Replace"` button + warning text (`83effd12`).** | `src/juce/ui_export_advanced.cpp:226-235`; `src/juce/ui_export.cpp:473-478` | Neither appears on the Export sheet (`f68adbe0` comments `"then the sheet's six"`), though both solve real UX/safety traps (inability to restore removed `Song`/`Part`/`Track`; silent preset overwrite). Flagged so `win` can ratify or revise. |

*Checked and confirmed RULED (not unrequested):* selected-clip brighter fill + `1.4 px` `textBright` outline (`9472f19a` -> ADR-0281 d1 + `fades-1` sheet); 6 px round breakpoints with 2 px grey centre on 2 px line, solid blue chosen, lighter blue hover (`16493fa8` -> ADR-0281 d3 + Live 12 manual 25.5.2; `look::accent` keyboard focus was pre-existing); `"no peak"` in Info readout (`1ae63f77` -> ADR-0281 d5); take-lanes switch on line 2 + `Shift + Alt/Option + T` (`7c8d2a10` -> take-lanes sheet + ADR-0247 d1); `b1f55ee8` *removed* unrequested sheet notes/dots from Auto Fades and Fade Editor (`"N clips selected..."` at `ui_arrangement.cpp:2431` was pre-existing).

---

### 5. Tests in `6fb94cbe1..daecd3f2b` (and #865) — weakened or hollow coverage

**No tests were weakened in `6fb94cbe1..daecd3f2b`:** the only deleted assertions (`tests/test_ui_shell.cpp:6969`) updated the old selected-clip paint check to ADR-0281 d1's new look. In `#865`, three previously weak/missing tests were **strengthened**: `tests/test_undo_sequences.cpp:294-311` (`72fb3529` checks exact Undo reads after checkpoint), `tests/test_ui_shell.cpp:29012, 29066` (`1ad0f29c` distinguishes Groups only vs Selected tracks), `tests/test_ui_shell.cpp:41038-41060` (`ba04675d` uses real peer clicks), and `adi_ui_read_only_save_tests` was wired into CI (`83bbd553`).

**Tests with hollow mocks or critical blind spots (passing despite the confirmed bugs above):**

| # | Test | File and line (`daecd3f2b`) | What it fails to prove |
|---|---|---|---|
| 5.1 | `compactSpectrogramPeakReadout` (`1ae63f77`) | `tests/test_ui_shared_analysis.cpp:2354-2437` | Tests only isolated, DC-free pure sines and pointers > 2 octaves away on a quiet skirt. Never tests ramps, low-pass/white noise, two simultaneous tones (fifths/thirds/semitones), low tones with DC offset, or non-Hann windows — missing all of Findings 3.1–3.5. |
| 5.2 | `faderFloor` tests (`d687f7d0`) | `tests/test_automation.cpp:186-241`; `tests/test_automation_edits.cpp:237-291`; `tests/test_automation_splice.cpp:361-395` | Never test `edit::prepareAutomationTransform` (Stretch/Skew) on a fader lane (missing the +67.8 dB explosion in Finding 2.1), and `test_automation.cpp` never tests clip envelopes (`automation_clips.cpp:188`) with `laneFloor`. |
| 5.3 | `replacementWithoutHardLinks` (`5560d398`, #865) | `tests/test_export_destination.cpp:300-346` | Mocks only `createRecoveryLink` to fail while letting `media::publishFile(..., PublishPolicy::AtomicOnly)` run on host ext4/APFS (where `RENAME_NOREPLACE`/`RENAME_EXCL` succeeds). Does not test volumes that reject both hard links and exclusive rename, missing Finding 1.1. |
| 5.4 | `testWalWithoutSharedIndexOnProtectedStorage` (`975b2039`, #865) | `tests/test_store.cpp:340-355` | Tests opening read-only in a read-only folder only on cleanly closed rollback-journal `Closed.adi`, never on WAL-mode `Protected.adi` — missing Finding 1.2. |
| 5.5 | `loopMetronome` (`3a77ab3f`, `c46499aa`, #865) | `tests/test_ui_shell.cpp:23923-23980` | Sends Return/Escape exclusively to `clickRow->keyPressed`/`cueRow->keyPressed`, never clicking/focusing `entry_` or moving hover away — missing Finding 1.5. |
| 5.6 | Pre-existing `SC-417` timing check (observed failing live) | `tests/test_ui_document.cpp:835-839` | Divides `*dense / *sparse` and asserts `*dense < 3 * *sparse` with no floor on `*sparse`; when `*sparse` measures `0.000 ms` under load, `*dense < 0` fails (`infx`) even when idle tick cost is flat (`40 x 2000` measured `0.92x` in the same run). |

---

## 2026-12-02 — Adversarial review (read-only): PRs #859 (`21e5aaab`), #860 (`21d339fe`), #861 (`ceab69be`) on `origin/main` (`f42b9947`, including #862 Auto Fades switches & #863 metronome test)

*Build & test check (`origin/main` `f42b9947`, Ubuntu 24.04, GCC 13.3.0, Ninja, Debug, `-DADI_WERROR=ON`, headless):*
- All **6/6 Python validators** passed (`validate_ci.py`, `validate_ops.py`, `validate_parity.py`, `validate_pd.py`, `validate_schema.py`, `validate_starter_drums.py`).
- **18/18 focused headless test suites** compiled cleanly with `-DADI_WERROR=ON` and passed (`adi_graph_tests`, `adi_fade_format_tests`, `adi_migrate_tests`, `adi_store_tests`, `adi_metronome_clicks_tests`, `adi_agent_log_tests`, `adi_project_files_tests`, `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_undo_sequence_tests`, `adi_undo_declared_reads_tests`, `adi_export_destination_tests`, `adi_foreground_export_exclusion_tests`, `adi_ui_document_tests`, `adi_ui_note_edits_tests`, `adi_ui_window_state_tests`, `adi_clip_properties_tests`, `adi_clip_edit_tests`). JUCE window suites were not built here (no `libasound2-dev`/`libxrandr-dev`/`libgl-dev` in VM); all `src/juce/*` findings below are from reading `f42b9947`.

---

### 1. Idle plug-in suspension (`src/adi/engine/graph.cpp`, `session.cpp`, `device_model.*`, `editor_host_component.*`, `ui_floating.cpp`; ADR-0278 d17, ADR-0043 d2)

**Checked and confirmed TRUE:**
- A continuous tail that stays ≥ −120 dBFS (`1e-6`) for > 30 s is **not** cut: `measureOutputSilence` (`graph.cpp:1764-1778`) returns `quiet = false`, resetting `s.quietOutputFrames = 0` (`graph.cpp:2134`) every block.
- Closing a plug-in's window mid-tail does **not** cut the tail: while open, `inhibited = true` (`graph.cpp:1833`) keeps `active = true`, re-arming `s.tailRemaining` (`:1881`) and holding `s.quietOutputFrames = 0` (`:2129-2134`); after teardown releases `EditorAwakeLease`, the node drains `tailRemaining` plus 30 s of measured quiet.
- Waking a sleeping hosted plug-in does **not** lose the first block: audio (`!inputSilent`), MIDI (`hasEvents`), held notes (`holding`), `suspensionInhibited()` (`inhibited`), or `processWakeRevision()` / transport start-stop-locate (`wakeRequested`) set `active = true` (`graph.cpp:1846`) -> `canSuspend = false` (`:1891`) before the suspend `return` (`:1916`), so `process()` runs on block 1.
- `adoptNodeHistory` (`graph.cpp:1283-1310`) runs on the audio thread (`host.cpp:250`) and preserves sleep only for already-sleeping unchanged processors (`src.zeroed && src.quietOutputFrames >= hostedQuietHoldFrames_`).

**Findings:**

| # | Defect (cut audibly / never sleeps) | File and line (`f42b9947`) | Exact scenario & smallest proving test |
|---|---|---|---|
| 1.1 | **Any hosted plug-in with analog noise floor, 16-bit dither (~−96 dBFS), or DC offset ≥ −120 dBFS (`1e-6`) NEVER sleeps — and keeps EVERY downstream plug-in on the track, group, return, and Master bus awake forever; sub-threshold non-zero residual (`0 < |x| < 1e-6`) cascades 30 s per plug-in.** | `src/adi/engine/graph.cpp:23, 1764-1778, 1804-1806, 2129-2135` | **Scenario:** Hosted plug-in A outputs `1e-5` (−100 dBFS analog hiss/dither). `measureOutputSilence` returns `{zero=false, quiet=false}`, so `A.quietOutputFrames` stays `0` forever and `A.silent = false` (`:2132`), keeping every downstream plug-in's `mainSilent = false` (`:1806`) forever. Even if A outputs `1e-8` (< `1e-6`, non-zero), `A.silent` stays `false` for all 30 s so B's 30 s timer does not start until A suspends (serial `30 × N` s for an `N`-plug-in chain). **Test:** In `test_graph.cpp`, wire two `needsMeasuredTail()` nodes A -> B; have A output `1e-5f` (never sleeps, B never sleeps) and `1e-8f` (B takes 60 s instead of 30 s to suspend). |
| 1.2 | **Sub-−120 dBFS tail before downstream gain (+40..+60 dB amp sim / OTT / limiter) — or a delay/looper gap > 30 s — is still cut audibly.** | `src/adi/engine/graph.cpp:22-23, 1772, 1916, 1940-1961` | **Scenario:** Hosted reverb A decays to `8e-7` (−122 dBFS) for 30 s while feeding a +50 dB guitar amp/compressor B (audible −72 dBFS output). At 30 s, A suspends and zeroes its buffer (`:1948-1951`), creating an audible cliff in B; likewise any hosted plug-in with an inter-echo silence > 30 s and finite `tailSamples()` is suspended before the next repeat. **Test:** In `test_graph.cpp`, wire hosted node A outputting `8e-7f` into +50 dB gain node B; run 30 s + 1 block -> B's output drops abruptly from `2.5e-4` (−72 dBFS) to `0`. |
| 1.3 | **Minimized or hidden plug-in editor keeps the plug-in awake forever.** | `src/juce/editor_host_component.hpp:27`, `src/juce/ui_floating.cpp:114, 217-225, 357-391` | **Scenario:** `PluginEditorComponent` holds `EditorAwakeLease` (`awake_`) for its entire lifetime, even when its window is minimized (`minimiseButton`, `ui_floating.cpp:114`), hidden via `FloatingHost::show(key, false)` (`:357`), or hidden with `ownerMinimised(true)` (`:385`) — unlike `AnalysisPane` (`:199, 364`). Minimizing a synth/FX window instead of closing it prevents suspension indefinitely. **Test:** In `test_ui_shell.cpp`, open a hosted editor in `FloatingHost`, minimize or `show(key, false)` it, advance > 30 s of silent blocks -> `hasHostedEditor()` stays `true` and node never suspends. |
| 1.4 | **Any `Session::rebuild()` resets `quietOutputFrames = 0` for every awake hosted plug-in; and `instrumentAwake_` also keeps ADI's own built-in `Consume` instruments awake.** | `src/adi/engine/graph.cpp:1140, 1301-1302`, `src/juce/device_model.cpp:181-185`, `src/adi/engine/session.cpp:487, 941` | **Scenario:** (a) Because `adoptNodeHistory` (`:1301-1302`) only carries `quietOutputFrames` once a node is *already* sleeping (`src.zeroed && src.quietOutputFrames >= hostedQuietHoldFrames_`), any structural edit anywhere in the project every < 30 s restarts every awake hosted plug-in's 30 s countdown. (b) `DeviceNode::suspensionInhibited()` (`device_model.cpp:182`) does not gate `instrumentAwake_` on `hosted_`, so ADI's built-in `Consume` instruments also never sleep while their track is selected (whereas ADR-0278 d17 limits the amendment to VST3/CLAP and says ADI's own devices keep their measured tails). **Test:** In `test_graph.cpp`, run 29 s of silent blocks on a `needsMeasuredTail()` node, rebuild graph + `adoptNodeHistory`, run 2 s -> node is still awake (`quietOutputFrames` reset to 0). |
| 1.5 | **MIDI-triggered hosted effects (vocoder, stutter, MIDI-gated FX) or instruments omitting `isInstrument` / `CLAP_PLUGIN_FEATURE_INSTRUMENT` are not kept awake on a selected/armed track.** | `src/adi/engine/session.cpp:487, 941`, `src/juce/vst3_host.cpp:335`, `src/juce/clap_host.cpp:451` | **Scenario:** `syncInstrumentAwake`/`syncFlags` only sets `instrumentAwake_` when `eventFlow() == EventFlow::Consume`. A hosted MIDI-controlled FX (or a CLAP synth omitting `CLAP_PLUGIN_FEATURE_INSTRUMENT`) suspends after 30 s even while its track is selected/armed (though incoming MIDI events still wake it on block 1 via `hasEvents`). **Test:** Insert a CLAP plug-in without `CLAP_PLUGIN_FEATURE_INSTRUMENT` on a selected armed track -> `instrumentAwake_` is `false` and it suspends after 30 s. |

---

### 2. Shared value control (`ValueSlider`), navigation, and selection (`src/juce/*`; ADR-0278 d11, d13)

**Checked and confirmed TRUE:**
- **macOS Ctrl+click context menu:** `ValueSlider::mouseDown` (`ui_controls.cpp:220`) returns early on `event.mods.isPopupMenu()` BEFORE `isResetClick` (`:80`, which also checks `!mods.isPopupMenu() && mods.withoutMouseButtons().getRawFlags() == commandModifier`). `PrimaryMouseControl::mouseDown` (`ui_controls.hpp:100`) also guards `!e.mods.isPopupMenu()`, and `MixerStrip::mouseDown` (`ui_mixer.cpp:1706, 1728, 1772, 1785-1790`) and `ParameterControl::mouseDown` (`ui_devices.cpp:242-246`) open their context menus on `e.mods.isPopupMenu()`. Thus Ctrl+click on macOS does **not** reset controls and still reaches the context menu.
- **Arrangement time-range click vs drag:** `ArrangementCanvas::mouseDrag` (`ui_arrangement.cpp:7817`) requires `getDistanceSquaredFromOrigin() >= 16.f` (4 px radius) before setting `draggingTimeRange_ = true`, so a click with 1–3 px slip on the Arrangement lanes does **not** start a time selection.
- **macOS Control+wheel vs Cmd+wheel & Shift+wheel:** `ui_time_navigation.hpp:10-19` distinguishes `isCommandDown()` (selection zoom) from `#if JUCE_MAC isCtrlDown()` (pointer zoom), and `shiftedWheelDelta` (`:42-45`) avoids double-handling macOS's horizontal Shift-wheel conversion.
- **Device `ParameterControl` & Mixer Track Volume/Pan/Send/Delay:** `ParameterControl` (`ui_devices.cpp:58-76, 154, 162-177`) and `MixerStrip` (`ui_mixer.cpp:297-330, 365-373, 1910-1930`) pair discrete reset/typed/step edits and live Shift-drags cleanly as 1 Undo step (assuming clean double-click without slip; see 2.2).

**Findings:**

| # | Defect | File and line (`f42b9947`) | Exact scenario & smallest proving test |
|---|---|---|---|
| 2.1 | **Dragging (including Shift-dragging) `Cue Volume` in BOTH the Metronome menu AND the Mixer makes ZERO Undo steps (while reset and typed entry make 1 Undo step).** | `src/juce/ui_controlbar.cpp:46-58`, `src/juce/ui_mixer.cpp:391-395`, `src/juce/ui_shell.cpp:6355-6361`, `src/adi/ops_catalog.cpp:2673-2676` | **Scenario:** Both `MetronomeVolumeRow` (`ui_controlbar.cpp:53`: `write(db, slider_.isDiscreteEdit())`) and `MixerStrip::cueVolume` (`ui_mixer.cpp:394`: `setCueVolume(cueVolume.getValue(), cueVolume.isDiscreteEdit())`) pass `undoable = isDiscreteEdit()`. During any mouse drag or Shift-drag, `ValueSlider::discrete_` is `false` (`ui_controls.cpp:91, 305-345`), so `setCueVolume(db, false)` submits `cue.setVolume` (`nonUndoable = true`, `ops_catalog.cpp:2673`) instead of `cue.changeVolume` (`:2675`). Dragging Cue Volume (or Shift-dragging it) leaves `History::canUndo()` false and cannot be undone, whereas dragging Metronome right above it in the same menu IS undoable (`transport.setMetronomeLevel`). **Test:** In `test_ui_shell.cpp`, Shift-drag `cueVolume` in `MixerStrip` (or `MetronomeVolumeRow` with `VolumeTarget::Cue`) from `0 dB` to `-6 dB`; assert `submitter.nextUndo()` advanced by 1 step -> fails (0 steps added). |
| 2.2 | **Double-clicking any `ValueSlider` with a 1-pixel slip on click 1 commits TWO Undo steps (a tiny drag step, then the reset step).** | `src/juce/ui_controls.cpp:229-241, 313-360, 378-386` | **Scenario:** `ValueSlider::mouseDrag` (`:322`) checks only `event.position == last_` with **zero pixel dead-zone**. If the pointer moves 1 px between `mouseDown` and `mouseUp` on click 1 of a double-click, `applyDragProportion` (`:317`) calls `startValueDrag()` + `setValue(...)` (and in `Jump` mode `:335` jumps to the click position), committing **Undo step #1** on `mouseUp`; click 2 then runs `mouseDoubleClick` -> `resetValue()` (`:383`), committing **Undo step #2**. **Test:** In `test_ui_shell.cpp`, on a `ParameterControl` or Mixer `volume` `ValueSlider` at non-default value, synthesize click 1 `mouseDown(p)` -> `mouseDrag(p + {0, -1})` -> `mouseUp`, then click 2 `mouseDown(p)` -> `mouseDoubleClick(p)` -> `mouseUp`; assert `OpJournal` grew by 1 step -> fails (2 steps). |
| 2.3 | **Metronome level row in `ui_controlbar.cpp` violates ADR-0278 d12 ("from silence (-inf) to +12 dB") and `MetronomeVolumeRow::keyPressed` drops Up/Down keys.** | `src/juce/ui_controlbar.cpp:40-42, 84, 99-103` | **Scenario:** (a) Line 41 formats `"-inf"` only when `cue && db <= kCueFloorDb`, so Metronome at its `-70 dB` floor displays `"-70.0 dB"` instead of `"-inf"`; line 84 only accepts typed `"-inf"` when `cue` is true, rejecting `"-inf"` on Metronome. (b) Line 99–103 forwards `returnKey`, `deleteKey`, `backspaceKey`, and `valueEntryStart`, omitting `upKey`/`downKey` (so Up/Down / Shift+Up/Down stepping does not reach `slider_` through `MetronomeVolumeRow`). **Test:** In `test_ui_shell.cpp`, open `MetronomeVolumeRow` for `VolumeTarget::Metronome`, set to `-70.0` -> `getTextFromValue` returns `"-70.0 dB"`, and typing `"-inf"` in its `TextEditor` does not dismiss or set `-70.0`. |
| 2.4 | **Click with a 1-pixel movement STILL starts a selection in the Clip View Note Editor (`Drag::Band`), and a 1-pixel slip on an Arrangement clip bar breaks click-select / starts clip move.** | `src/juce/ui_clipview.cpp:2333-2349, 2482-2492`, `src/juce/ui_arrangement.cpp:7856-7902` | **Scenario:** (a) `NoteEditor::mouseDown` (`ui_clipview.cpp:2333-2348`) sets `drag_ = Drag::Band` on empty grid space. `NoteEditor::mouseDrag` (`:2482-2492`) has **zero pixel threshold**: a 1-pixel slip sets `head_ = time.snap(at, dragDistanceTicks() > 0)` (snapping forward to a full grid cell!) and marquee-intersects `band` with notes, turning a slightly shaky click into a full grid-cell time + note selection (unlike `ArrangementCanvas`'s 4 px threshold at `ui_arrangement.cpp:7817` and `SampleEditor`'s 3 px threshold at `ui_clipview.cpp:3693`). (b) On an Arrangement clip title bar, `moving_` (`ui_arrangement.cpp:7856-7902`) does not use the 4 px threshold: a 1 px slip clears `selectOnUp_`/`toggleOnUp_` (`:7861-7864`) and updates `movingTo_` (`:7902`, moving the clip on release when snap is off). **Test:** In `test_ui_shell.cpp`, click empty Note Editor grid at `x`, drag to `x + 1` px, release -> `ed.timeSelection()` is non-empty (a full grid cell). |

---

### 3. The metronome (`src/adi/engine/session.cpp`, `gesture_preview.cpp`; #860, ADR-0278 d12)

**Checked and confirmed TRUE:**
- Commit `6de65450` (`#860`) removed the stale `TimingView::metronomeVoice` field and computes `clickVoice_` from `timing.settings.metronomeOptions` and `timing.sampleRate` in `Session::triggerClick` (`session.cpp:4746-4757`). For unfrozen projects, both `Session::rebuild()` (`:1875`) and `gesture_preview.cpp:579` populate `timing->settings` properly; `adi_metronome_clicks_tests` passed cleanly on `f42b9947`.

**Findings:**

| # | Defect (silent or wrong-level click) | File and line (`f42b9947`) | Exact scenario & smallest proving test |
|---|---|---|---|
| 3.1 | **Metronome level at its `-70.0 dB` floor is NOT silent (violates ADR-0278 d12 "from silence (-inf) to +12 dB").** | `src/adi/engine/session.cpp:4746-4751`, `src/adi/transport_settings.hpp:11` | **Scenario:** `Session::triggerClick` computes `kMetronomeNominalAmplitude * std::pow(10., metronome.levelDb / 20.)` with no floor-to-zero clamp at `kMetronomeMinLevelDb` (`-70.0`). At `-70.0 dB`, every beat still clicks at peak `0.8 * 10^(-3.5) ≈ 0.000253` (−71.9 dBFS; −65.9 dBFS at Cue Volume +6 dB) instead of `0.0`. **Test:** In `test_metronome_clicks.cpp`, submit `transport.setMetronomeLevel` with `levelDb = -70.0`, render 1 bar -> peak on beat 1 is `~0.000253f` instead of `0.0f`. |
| 3.2 | **In any project with a frozen track, toggling the metronome or changing its level/sound while a live gesture preview is open leaves the audio thread's `TimingView` stale (SILENT or WRONG LEVEL), even after the gesture ends.** | `src/adi/engine/gesture_preview.cpp:717, 745-760, 963-968` | **Scenario:** When any track is frozen (`!owner->frozenSources_.empty()` or `!owner->frozenGroupChildren_.empty()`) and a live gesture is open (`!runtime->active.empty()`, e.g., dragging a mixer fader), any `transport.setMetronome` / `transport.setMetronomeLevel` / `transport.setMetronomeOptions` commit goes through `Session::refresh()` -> `refreshGestureRuntime()` (`:963-968`) -> `adopt()` (`:690-762`). Line 717 only forces `owner->refresh(store)` for `topologyChanged || owner->cueSettings_ != next->cue` (NOT `owner->transportSettings_ != next->transport`!). Line 745 skips `generation(next, &nextOverrides)` because a track is frozen (`baseGeneration == nullptr`). Line 753 publishes only `baseControls` (mixer/device scalars), never publishing a new `TimingView` to `owner->graph_`, while line 759 overwrites `owner->transportSettings_ = next->transport` and `committed = next`. The audio thread keeps the old `TimingView` (metronome stays silent if toggled on, or clicks at the old level/sound) until an unrelated topology or cue rebuild occurs. **Test:** Freeze track 1, open a live mixer volume drag on track 2 (`beginMixerDrag`), submit `transport.setMetronome` (or `transport.setMetronomeLevel` = `-12 dB`) + `synchronise()`, end/cancel the drag, play 1 bar -> clicks remain absent (or at `0 dB` instead of `-12 dB`). |

---

### 4. Format step to 1.24 (`src/adi/store.cpp`, `project_files.cpp`, `schema_trigger.hpp`, `docs/format/*`; ADR-0278 d9, d16)

**Checked and confirmed TRUE:**
- **Interrupted 1.23 → 1.24 upgrade is atomic and copies first:** `Store::open` (`store.cpp:773-797`) calls `migrateSchema` (`:299-377`), which opens `BEGIN IMMEDIATE` (`:322`), verifies `application_id` and `user_version`, then runs `copyBeforeMigration` (`project_files.cpp:849-890`) BEFORE any DDL. `copyBeforeMigration` reads the committed DB (including WAL) via a separate `OPEN_READONLY` connection + `SQLite::Backup` into an atomic, fsynced `Before upgrade from 1.23-<utc>.adi` (`copied.ok && copied.durable`). All 1.24 DDL (`auto_fade_settings`, `clip_volume_envelopes`, `clip_fade_shapes`, 4 triggers), `adi_meta.schema_minor`, `writeProjectUuid`, and `PRAGMA user_version = 1024` commit in that one transaction (`store.cpp:331-371`). Any failure before `txn.commit()` rolls back to 1.23 untouched.
- **Recent 1.23 build (`b93e940e`) with staged fade code:** Confirmed that removing `min_reader` from the marker triggers (ADR-0278 d16) lets `b93e940e` open a 1.24 song read-write and pass its trigger checks (`clip_volume.cpp:378-388` on `b93e940e` matches `schema.sql`'s trigger text verbatim).

**Findings:**

| # | Defect | File and line (`f42b9947`) | Exact scenario & smallest proving test |
|---|---|---|---|
| 4.1 | **`auto_fade_settings` has NO essential extension marker, so an older build lacking Auto Fades opens a 1.24 song with Auto Fades READ-WRITE with zero refusal and zero warning, plays/exports it without Auto Fades, and drops per-track settings via `ON DELETE CASCADE` on track delete.** | `docs/format/schema.sql:1187-1197`, `src/adi/store.cpp:727-744, 836-877` | **Scenario:** Unlike `clip_volume_envelopes` (`schema.sql:1215-1230`) and `clip_fade_shapes` (`:1245-1260`), `auto_fade_settings` has no `mark_essential` trigger. An older 1.23 build lacking Auto Fades opens the 1.24 song read-write (`major == 1`, SPEC §11), gets `essentialExtensionProblem() == ""`, plays/exports without auto-fades, and if it deletes a track, SQLite cascades `ON DELETE CASCADE` (`schema.sql:1189`) on `auto_fade_settings` silently (unrestorable by that build's Undo). **Test:** Create a 1.24 song with `auto_fade_settings` rows only (no curves/shapes), check `extensions WHERE criticality='essential'` -> 0 rows; `essentialExtensionProblem(1023)` returns `""`. |
| 4.2 | **Even WITH `clip_volume` / `clip_fade_shapes` essential markers, `Store::open` in an older build lacking fade code STILL returns a writable `Store` (`StoreError::Ok`, `readOnly() == false`); only `Session::load()` refuses it.** | `src/adi/store.cpp:727-744, 831-833`, `src/adi/engine/session.cpp:2154` | **Scenario:** `Store::open` (`store.cpp:831-833`) stores `essentialExtensionProblem()` in `lastError_` and returns a writable `Store` with `err == StoreError::Ok`. `OpJournal::apply()` never checks `essentialExtensionProblem()`. Any older build (or headless/CLI/tool path) that opens a 1.24 song with curves/shapes and runs `Store` / `OpJournal` writes without going through `Session::load()` mutates the file freely, and deleting a clip fires `ON DELETE CASCADE` on `clip_volume_envelopes` / `clip_fade_shapes` without capturing them in Undo. **Test:** Insert an unknown `criticality='essential'` row into `extensions`, open via `Store::open(path, err, false)` -> `err == StoreError::Ok && !store->readOnly()`, and `OpJournal(*store).commit(...)` succeeds instead of refusing. |
| 4.3 | **Post-commit `applySessionPragmas()` failure leaves the file upgraded to 1.24 while `Store::open` reports failure (`nullptr`).** | `src/adi/store.cpp:787-822` | **Scenario:** On non-synchronized folders, `applySessionPragmas()` (`:819`, which enables WAL mode) runs *after* `migrateSchema()` has already committed 1.24 (`:371`). If enabling WAL fails right after commit, `Store::open` returns `nullptr` (`SqlError`) even though the file on disk is already 1.24 (though the pre-upgrade safety copy survives). Also `tools/validate_schema.py:48-49` docstring still claims check 9c "stamps its markers with the minimum reader", directly contradicting line 946 (`readers != {0}`) and ADR-0278 d16. **Test:** Fail WAL journal creation immediately after `migrateSchema` commits -> `Store::open` returns `nullptr` while `PRAGMA user_version` on disk is already `1024`. |

---

### 5. Fade window controls, Export page, and #861 agent log lock (`ui_arrangement.cpp`, `ui_export.cpp`, `ui_main.cpp`, `queue.cpp`, `consent_file.cpp`; ADR-0270 d1)

**Checked and confirmed TRUE:**
- **Export Page (Simple and Advanced):** Both Simple (`ui_main.cpp:975-978` -> `acceptExportDestination` -> `beginAudioExport`) and Advanced (`ui_main.cpp:964-973` -> `beginAudioExport`) call `document_->beginExport()` (`project_document.cpp:1563-1602`), which acquires `HeavyJobPlayback::foregroundExport`, posts `TransportMailbox::Command::Stop`, holds the mailbox, disables `root_` + floating plug-in editors (`ui_shell.cpp:1992`), and waits in `pollAudioExport` for `exportReady()` before capturing state and starting `render_`.
- **Auto Fades three switches & track reset (`#862`):** Each of the three switches, Law chooser, and "Use the song's Auto Fades" (`ui_arrangement.cpp:2088-2119, 2144-2147`) submits one `arranger.setAutoFades` op (1 Undo step).
- **`#861` macOS exclusive lock creation (`consent_file.cpp:442-466`):** `openLockFile` uses `O_CREAT | O_EXCL` then retries plain open on `EEXIST` (up to 32 attempts on `ENOENT`), closing the macOS APFS `O_CREAT` race; `adi_agent_log_tests` passed cleanly. *(Minor note: neither `openat` call in `openLockFile` retries `EINTR`.)*

**Findings:**

| # | Defect | File and line (`f42b9947`) | Exact scenario & smallest proving test |
|---|---|---|---|
| 5.1 | **`AutoFadesPanel` In/Out length field commits TWO Undo steps — and corrupts the value — when typing > 1 decimal place and pressing Return then leaving focus.** | `src/juce/ui_arrangement.cpp:2104-2105, 2134-2139, 2144-2155` | **Scenario:** `in.onReturnKey = in.onFocusLost = [this] { commitLength(in, ...); }` (`:2104`). User types `"5.25"` and presses Return -> `commit()` submits **Undo step #1** storing `inMilliseconds = 5.25`, then `refresh()` (`:2134, 2138`) formats `5.25` to **1 decimal place** (`"5.2 ms"`) into the `TextEditor` while `settings_.inMilliseconds` stays `5.25`. When the user then clicks away (`onFocusLost`), `commitLength` reads `"5.2 ms"` (`5.2 != 5.25`) and submits **Undo step #2**, silently overwriting `5.25 ms` with `5.2 ms`! **Test:** In `test_ui_shell.cpp`, open `AutoFadesPanel`, set `in` text to `"5.25"`, trigger `onReturnKey` then `onFocusLost`; assert 1 Undo step and `inMilliseconds == 5.25` -> fails (2 Undo steps, stored value becomes `5.2`). |
| 5.2 | **Double-clicking a clip volume curve point with a 1-pixel slip (or double-clicking on the empty line) makes TWO Undo steps; and `FadeEditorPanel::done()` commits an Undo step even with zero changes (while switching In/Out tabs silently discards unsaved edits).** | `src/juce/ui_arrangement.cpp:2235-2242, 2363-2381, 6971-6985, 7014-7024, 7045-7063, 7104-7116` | **Scenario:** (a) On a clip volume point, click 1 (`:6981`) starts `curveDrag_`; a 1 px slip before release sets `d.changed = true` (`:7061`), and `mouseUp` -> `endCurveGesture` (`:7104-7115`) commits **Undo step #1 (`"Move Volume Point"`)**; click 2 (`:6972-6979`) deletes the point as **Undo step #2 (`"Delete Volume Point"`)**. Double-clicking the empty line similarly adds (`"Add Volume Point"`, step #1) then deletes (`"Delete Volume Point"`, step #2). (b) `FadeEditorPanel::done()` (`:2363-2381`) never checks whether `shape_` actually changed, submitting `Change Fade Shape` even on an untouched Done click; and `setSide()` (`:2235-2242`) discards uncommitted edits on the other tab without warning. **Test:** In `test_ui_shell.cpp`, click empty volume curve line -> release -> click again (`numberOfClicks = 2`) at same point -> `OpJournal` grows by 2 steps (Add + Delete) leaving curve unchanged; open `FadeEditorPanel` and click Done -> `OpJournal` grows by 1 no-op step. |
| 5.3 | **Direct foreground `renderWav`, `renderNiStems`, `render::Queue::run`, `captureFreezeAudio`, and `prepareBounce*` do NOT stop or refuse live playback (`admitHeavyRender` uses `HeavyJobPlayback::unrestricted`).** | `src/adi/render/queue.cpp:910-927, 987, 1559`, `src/adi/render/ni_stems.cpp:111`, `src/adi/render/freeze_capture.cpp:234`, `src/adi/bounce_commands.cpp:96, 246`, `src/adi/material_commands.cpp:464` | **Scenario:** When `control.heavyJob` is null and `control.offlineAdmission == OfflineAdmission::Foreground` (the default), `admitHeavyRender` (`queue.cpp:915-917`) calls `tryStartHeavyJob(label, HeavyJobPlayback::unrestricted)`. That neither stops playback nor refuses when a live `LivePlaybackReservation` is active (`readyForRender()` returns `true` immediately), so any foreground render API call outside `ProjectDocument::beginExport()` renders concurrently with live playback, violating ADR-0270 d1. **Test:** Acquire `LivePlaybackReservation::tryAcquire()`, then call `render::renderWav(job, loader)` (default `Foreground`) -> returns `JobState::Completed` while playback is running instead of refusing. |
| 5.4 | **`collectAndExport()` and `chooseMidiFile(true)` (`Export MIDI Clip`) do NOT stop playback (and `chooseMidiFile(true)` does not check `audioExport_` / `document_->exporting()`).** | `src/juce/ui_main.cpp:4033-4058, 4538-4560` | **Scenario:** `collectAndExport` (`:4040`) acquires `tryStartHeavyJob("Collect and Export")` with default `HeavyJobPlayback::unrestricted` and never stops transport. `chooseMidiFile(true)` (`:4538`) neither stops playback nor checks `audioExport_` / `document_->exporting()`, so an Export MIDI Clip dialog opened before (or invoked during) Audio Export can write a `.mid` file while playback or Audio Export runs. **Test:** Start playback (or `document_->beginExport()`), invoke `chooseMidiFile(true)` -> succeeds and writes `.mid` without stopping playback or refusing during Audio Export. |

---

### 6. Tests made weaker across #859, #860, #861 (and #862–#863) (`b93e940e..f42b9947`)

Scanned all 568 deleted lines across all 54 touched test/tool files and `CMakeLists.txt`. Most edits strengthened coverage (e.g., `test_export_while_playing.cpp` added missing-plug-in refusal without `onWarning` and Freeze loader OOM; `test_render_queue.cpp` strengthened hardware-MIDI admission; `test_ui_document.cpp` raised two `5s -> 30s` hang-guard timeouts in `capturedPluginState` and `firstSaveMovesTheTake` with explicit comments that they are hang guards, not speed gates). Real weakenings / coverage losses found:

| # | Weakening | File and line (`f42b9947`) | What was lost & smallest test / fix |
|---|---|---|---|
| 6.1 | **`mix_seek_fixture.hpp` downgraded its target plug-in from `'clap'` to `'internal'`.** | `tests/mix_seek_fixture.hpp:96, 181` (from `dccc4768`, #859) | **Loss:** Changed `Target`'s format from `"clap"` to `"internal"` so it would still suspend immediately under ADR-0278 d17's 30 s hosted hold instead of exercising hosted-plug-in seek/suspension behaviour. `test_mix_seek` no longer tests a CLAP target. **Proof:** Re-check `mix_seek_fixture.hpp:96, 181` — `identity_.format="internal"`. |
| 6.2 | **7 `adi_undo_declared_reads_pending_*` CTest cases use `WILL_FAIL TRUE` + `LABELS pending` — a crash (SIGSEGV/SIGABRT/ASan) inside a pending probe will report as PASS in CTest.** | `CMakeLists.txt` (`adi_undo_declared_reads_pending_*`), `tests/test_undo_declared_reads.cpp:290-320` (#859) | **Loss:** `test_undo_declared_reads.cpp:317` carefully returns `EXIT_SUCCESS` on unexpected `std::exception` so CTest flags it red, **but** any signal crash (segfault, abort, sanitizer trap) exits non-zero without hitting `catch`, which CTest `WILL_FAIL TRUE` treats as **PASSED** (unless guarded with `FAIL_REGULAR_EXPRESSION` / `PASS_REGULAR_EXPRESSION` matching `"Expected failure reproduced:"`). Also these 7 tests are known open Undo bugs (session-access / legacy-loop-replay / step-free click breaking drag) carried on `main` as `pending`. **Proof:** Replace a pending probe body with `std::abort()` and run `ctest -R adi_undo_declared_reads_pending_drag_loop` -> CTest reports `Passed`. |
| 6.3 | **`test_export_while_playing.cpp::secondInstance()` silently skips its NI Stems unavailable-plug-in check when the native AAC encoder is absent.** | `tests/test_export_while_playing.cpp:349-358` (#859) | **Loss:** On Linux (where `audio::aacEncoderAvailable()` is `false`), `renderNiStems` refusal for an unavailable plug-in is skipped with `std::puts("...skipped...")` and exit 0 — even though `renderNiStems` refuses the plug-in **before** touching the AAC encoder! So Linux CI never executes the NI Stems unavailable-plug-in check. **Proof:** Run `./adi_export_while_playing_tests` on Linux -> prints `"NI unavailable-plug-in case skipped because the native AAC encoder is unavailable"`. |
| 6.4 | **`test_migrate.cpp` removed `testReservedFadeSchema()`'s `min_reader` check (`kFadeSchemaUserVersion - 1` refusal) and `validate_schema.py` changed check 9c from enforcing `min_reader` to asserting `min_reader == 0` (leaving stale docstring at lines 48–49).** | `tests/test_migrate.cpp:651-824`, `tools/validate_schema.py:47-49, 941-947` (#859, per ADR-0278 d16) | **Loss:** Justified by ADR-0278 d16 (so 1.23 builds with staged fade code can keep editing), **but** combined with finding 4.1 (`auto_fade_settings` unmarked) and 4.2 (`Store::open` stays writable), no test verifies that an older build *without* fade code is prevented from writing to a 1.24 song. |
| 6.5 | **`test_ui_document.cpp::largeProjectSaveResponse` replaced the "stale Save As fails cleanly without adopting" assertion with "second copy succeeds", removing direct coverage of stale-Save-As refusal when the retry itself cannot catch up.** | `tests/test_ui_document.cpp:5380-5395` (#859, `basics/review-saving-chain`) | **Loss:** Previously tested that a stale Save As fails (`Phase::failed`) and leaves the destination coherent; now that `ProjectDocument` auto-retries once on edit, that test asserts `Phase::succeeded` and no longer verifies what happens when the retry budget is exhausted and stale Save As *does* fail. |
| 6.6 | **Golden UI reference PNGs updated (`arrangement.png`, `clip-view-midi.png`, `devices.png`) — no pixel tolerance was widened (checked `test_ui_shell.cpp` diff), and `test_metronome_clicks.cpp` (#863) added `clips->prime(5s)` rather than widening level bounds.** | `tests/fixtures/ui/{arrangement,clip-view-midi,devices}.png`, `tests/test_metronome_clicks.cpp:153` | **Note:** Confirmed NOT weakened — tolerances were unchanged; PNG updates match intentional visual changes (selected clip paint behind waveform, Scale Mode controls, panel fold arrows). |

---

## 2026-11-29 — Review (read-only): PR #849 (`land/basics-1129b` `f0dac6e7`, ADR-0270 on `origin/main` `4cd64a9b`)

### 1. Ways an edit, save, recording, second export, Freeze, or Bounce can still start while an export runs

| # | Attack (what still starts during an export) | File and line (`land/basics-1129b` `f0dac6e7`) | Smallest test that proves it |
|---|---|---|---|
| 1 | **Live plug-in edits via floating third-party VST3/CLAP editor windows (and `FloatingHost`):** `beginAudioExport` disables only `root_->setEnabled(false)` and enters JUCE modal state on `exportWindow_` — it never disables or hides `floating_` (`FloatingHost`, `:2756`). Native child HWND/NSView/X11 plug-in editor windows bypass JUCE's modal component filter and continue receiving mouse/key input. Any tweak made while `pollAudioExport` waits for `exportReady()` (`:997`) is then **committed to the `.adi` DB and enters the export** inside `captureExportState()` (`:1004`), which sets `store_->exportCaptureActive_ = true` (`project_document.cpp:1346`), explicitly lifting `gesture_session.cpp:311`'s export guard; tweaks after `PinnedProject::capture` (`:1028`) still mutate live plug-in RAM during the export. | `src/juce/ui_main.cpp:953-957, 997-1007, 2756-2795`, `src/adi/ui/project_document.cpp:1342-1350`, `src/adi/gesture_session.cpp:167-168, 311-314` | Open a floating plug-in editor in `floating_`, call `beginAudioExport` while playback is stopping, mutate a parameter in the live device instance before `pollAudioExport` calls `captureExportState()`; assert the exported WAV reflects the post-Export edit and `OpJournal` head advanced while `exporting() == true`. |
| 2 | **Saves (`Store::saveCopy`, `Store::prepareFileSave(..., copy)`, `backup::prepare`, `Store::writeProjectBackup`) bypass `exportInProgress()`:** `Store::prepareFileSave` only calls `gesture::detail::beginSourceChange(*this)` (which checks `store.exportInProgress()` at `gesture_session.cpp:283`) inside `if (kind != StoreSaveKind::copy)`. `Store::saveCopy`, `backup::prepare`, and `Store::writeProjectBackup` never check `exportInProgress()`. | `src/adi/project_files.cpp:581-587, 892-925, 1035-1065, 1112-1127`, `src/adi/gesture_session.cpp:281-284` | Call `doc->beginExport()`, then call `doc->store().saveCopy(copyPath)` or `backup::prepare(doc->store(), utc, job)` -> succeeds (`result.ok == true`) instead of refusing with `kExportEditRefusal`. |
| 3 | **Concurrent `Collect and Export`, timed `backupJob_`, and already-open Save/MIDI dialogs:** Neither `openExport` (`:797`), `beginAudioExport` (`:922-946`), nor `ProjectDocument::beginExport` (`project_document.cpp:1308-1330`) checks `export_.joinable()` (`collectAndExport` zip worker), `backupJob_.valid()` (`:1385`), `chooser_`, `replaceProjectPrompt_`, or `snapshotPrompt_`. Meanwhile `saveAs` (`:3156`), `requestSaveAs` (`:3169`), `saveCopy` (`:3213`), `collectAndExport` (`:3345`), and `chooseMidiFile` (`:3515`, Export MIDI Clip) do not check `audioExport_`. Thus Collect and Export or a timed backup already running stays active beside Audio Export, and an already-open MIDI export chooser (`:3559`) writes `.mid` or `saveAs` creates the empty folder (`:3160`) before `startSave` refuses while Export runs. | `src/juce/ui_main.cpp:797, 922-960, 1341-1385, 3154-3217, 3344-3370, 3515-3572`, `src/adi/ui/project_document.cpp:1308-1330` | Start `collectAndExport(zip)` (holding it in `ArchiveControl` progress) and immediately start `beginAudioExport` -> both run concurrently; or open `chooseMidiFile(true)` then start Export and resolve the chooser -> `.mid` is written while `audioExport_` is active. |
| 4 | **Second export, Freeze, or Bounce via lower-level render APIs:** `render::renderWav`, `render::renderNiStems`, `render::Queue::run`, `render::captureFreezeAudio`, `clip_edit::prepareBounceToNewTrack`, `clip_edit::prepareBounceInPlace`, and `clip_edit::prepareBounce` do not check `store.exportInProgress()` or acquire `tryStartHeavyJob()`. Any call outside `ProjectDocument::startTrackRender` / `TrackedRenderQueue::run` starts a concurrent export, Freeze, or Bounce while an export holds `HeavyJobLease`. | `src/adi/render/queue.cpp:735-752`, `src/adi/render/ni_stems.cpp:107-148`, `src/adi/render/freeze_capture.cpp:250-285`, `src/adi/bounce_commands.cpp:90-100, 240-260`, `src/adi/material_commands.cpp:443-460` | Hold `doc->beginExport()` + `tryStartHeavyJob("Audio export")`, then invoke `render::renderWav(...)` or `render::captureFreezeAudio(doc->store(), ...)` directly -> succeeds concurrently. |
| 5 | **Playback or Recording in another `ProjectDocument` / `Session` in the same process:** `beginAudioExport` (`:935`) calls `tryStartHeavyJob("Audio export")` with the default `HeavyJobPlayback::unrestricted` (not `stoppedOnly`), leaving `heavyJobBlocksPlayback() == false` (`heavy_job.cpp:68-70`). A second `ProjectDocument` (or direct `LivePlaybackReservation::tryAcquire()`) still admits playback and recording (`project_document.cpp:3683, 3713`) while Export runs. | `src/juce/ui_main.cpp:935`, `src/adi/render/heavy_job.hpp:47-48`, `src/adi/render/heavy_job.cpp:50-70`, `src/adi/ui/project_document.cpp:3683, 3713` | Acquire `tryStartHeavyJob("Audio export")` (as `ui_main.cpp:935` does) and call `doc2->startRecording(...)` or `LivePlaybackReservation::tryAcquire()` -> returns `true` instead of refusing. |
| 6 | **Direct `ProjectDocument::saveDevicePreset` / `saveDefaultDevicePreset` / `session_.transport().play()`:** `saveDevicePreset` (`project_document.cpp:2149`) and `saveDefaultDevicePreset` are not gated by `refuseDuringExport()` (only `promptDevicePreset` is gated via `applicationCommand`), and `document_->session().transport().play()` is not blocked because `heavyJobBlocksPlayback()` is `false` during foreground Export (finding 5). | `src/adi/ui/project_document.cpp:2149`, `src/juce/ui_main.cpp:2968-3024` | Call `doc->beginExport()`, then resolve an already-open `presetPrompt_` (`ui_main.cpp:2987`) -> writes preset file to User Library while Export runs. |

---

### 2. Ways Cancel can leave a partial file or fail to put back a replaced one

| # | Attack (Cancel / rollback defect) | File and line (`land/basics-1129b` `f0dac6e7`) | Smallest test that proves it |
|---|---|---|---|
| 1 | **`publish()` drops or omits `publication.revision` on post-rename error, so `rollback()` leaves delivered files behind:** In `ExportDestinationTransaction::publish()`, if `render::detail::publishOutput` (`:154`) moves `source -> delivery.output` and then throws (e.g., `syncDirectory` hook or post-rename failure), `catch (...)` at `:155-157` calls `published_.pop_back()`, so `rollback()` (`:180`) never removes the delivered file. Likewise, if `:160-162` throws because `placed->modified != revision->modified` (e.g., antivirus/FUSE/SMB/FAT timestamp adjustment during move), `publication.revision` is still empty (`:163` never ran), so `rollback()` skips deletion at `:185` (`if (it->revision && ...)`), leaving the delivered file in place! | `src/adi/ui/export_destination.cpp:152-164, 180-191` | In `test_export_destination.cpp`: pass a `PublishHooks::syncDirectory` that throws after `rename` moved file 1 (or mutates `last_write_time` on `delivery.output` inside `syncDirectory` so `:160` throws), then call `delivery.rollback()` -> assert `delivery.output` is gone (fails today: file remains on disk). |
| 2 | **Multi-file batch Cancel leaves partial batch files if any delivered file is opened by an external reader/AV/indexer:** During `publish()` (`:143-168`), files `1..k` are already visible in the destination folder while file `k+1` is being published. If Cancel arrives before file `k+1`, `rollback()` requires `ProjectFileLease::openExclusive` (`:186`) + `removeExclusive(*it->revision)` (`:187`). On Windows, if Explorer/Defender/indexer holds a shared read handle on delivered file 1, `openExclusive` fails and `rollback()` leaves files `1..k` behind with only a warning (`:190`). | `src/adi/ui/export_destination.cpp:143-168, 180-191`, `src/adi/media/publish_file.cpp:646-666` | In a 2-file `ExportDestinationTransaction::publish` test, open a shared read lease (`ProjectFileLease::openShared`) on delivered file 1 inside file 2's `PublishHooks`, request `stop`, and call `rollback()` -> file 1 remains in the export folder (`test` fails `fs::exists(file1) == false`). |
| 3 | **Cancel during `prepare()` still trashes the existing file and restores a lossy copy (and breaks symlinks / atomic-only filesystems):** In `ui_main.cpp:1098-1106`, the `moveToTrash` callback marshals onto the host thread via `control.onHost` **without checking `stop.stop_requested()`** before calling `moveToTrash()`. If Cancel is clicked between `export_destination.cpp:114` and `:120`, the original file is still moved to OS Trash, then `:124` throws and `rollback()` restores `recovery_` via `media::publishFile(recovery_, path, {}, PublishPolicy::AtomicOnly)` (`:199`). That: (a) drops original inode, hard links, permissions, ACLs, xattrs, and **turns a symlink target into a regular file** (`fs::copy_file` at `:112` dereferences symlinks); (b) fails to restore on any filesystem where `AtomicOnly` `renameExclusive` returns `operation_not_supported` (`publish_file.cpp:884`); and (c) fails to restore if any watcher/sync client recreates `path` before `:198`, leaving `recovery_` buried inside hidden `.adi-export-files-*/recovery/`. | `src/adi/ui/export_destination.cpp:110-124, 194-209`, `src/juce/ui_main.cpp:1098-1106`, `src/adi/media/publish_file.cpp:880-884` | Trigger `stop.request_stop()` right before `moveToTrash` runs in `prepare()` (simulating Cancel during `onHost` wait): assert `moveToTrash` is not invoked and original inode/symlink is untouched (fails today: file is trashed and replaced with a new copy). Also test `rollback()` when `path` is on a mount where `renameExclusive` is unsupported (or `path` was a symlink). |
| 4 | **Crash / forced quit / `stopRender()` during export leaves `.adi-export-files-*` (partial renders + replaced file's recovery copy) permanently behind, and `stopRender()` misreports cancellation after delivery:** Unlike `.adi-export-*.adi` (swept by `sweepPinnedCopies` at `queue.cpp:1038`), `.adi-export-files-*` staging directories (`export_destination.cpp:24`) have **no startup/next-export sweep**, so killing the app after `moveToTrash` leaves the user's replaced file in OS Trash and partial files + recovery copy stranded in `.adi-export-files-*`. Also, if `stopRender()` (`ui_main.cpp:1167-1175`) runs after `delivery->publish()` already settled (`:1118`), `renderAlive_->store(false)` suppresses the real completion and `:1174` reports `"The export was cancelled."` while the new file stays delivered. | `src/adi/ui/export_destination.cpp:20-33, 108-124`, `src/adi/render/queue.cpp:1038-1055`, `src/juce/ui_main.cpp:1118, 1167-1175` | Create a `.adi-export-files-*` directory with a partial WAV and `recovery/out.wav` in the export folder, run a new export to that folder -> old `.adi-export-files-*` is never cleaned up. |
| 5 | **Direct `render::Queue::run` / `TrackedRenderQueue::run` cancellation leaves earlier batch files on disk and has no cancellation check inside `publishFile`/`replaceFile`:** `ExportDestinationTransaction` exists only in `ui_main.cpp`. Cancelling Job 2 of a multi-job `render::Queue` batch leaves Job 1's delivered file on disk; and cancelling after `publishVerifiedOutput`'s `cancellation(control)` (`queue.cpp:643`) but before `publishFile` (`:679`) still publishes the file. | `src/adi/render/queue.cpp:634-690`, `src/adi/control/render_jobs.cpp:106-141` | Enqueue 2 jobs in `render::Queue`, cancel inside Job 2's `progress` callback -> Job 1's output file remains on disk while Job 2 is `Cancelled`. |

---

### 3. Places a plug-in that fails to load, or a track needing real-time hardware, can still produce a file written without it and no name given

| # | Attack (silent omission / un-named failure) | File and line (`land/basics-1129b` `f0dac6e7`) | Smallest test that proves it |
|---|---|---|---|
| 1 | **Foreground Export silently renders live hardware-input / external-instrument return tracks as silence with NO refusal, NO warning, and NO name:** `offlineAdmissionError` gates `inputMonitor(track)` strictly behind `const bool monitoring = background && inputMonitor(track);` (`:478, :487`). Any Audio track monitoring live external hardware (`inputRef = "ext:..."`, `monitorMode == In` or `Auto + recordArmed`, e.g., an external hardware synth's audio return or live mic) is completely ignored in Foreground Export and exported as silence with zero mention of the track. | `src/adi/render/queue.cpp:101-105, 474-498` | Create an Audio track `"External Synth Return"` with `monitor_mode = 1` (`In`) and `input_ref = "ext:1-2"`, run `offlineAdmissionError(model, {{0, PostFader}}, OfflineAdmission::Foreground)` and `renderWav` (Foreground) -> returns `""` and `JobState::Completed` with silent WAV and zero warnings (`test_render_queue.cpp:475` explicitly accepts this!). |
| 2 | **Batch Export (`All Individual Tracks` / `Selected Tracks Only`) silently omits hardware-MIDI-only tracks and exports their audio returns as silence with NO name:** `hasStemAudio` (`ui_main.cpp:243-257`) returns `false` for a MIDI track that has no instrument plug-in (e.g., one driving an external hardware synth via `route.midiOutput`). `ExportPage::read()` (`ui_export.cpp:146-149`) therefore excludes it from `choices_.stemTracks`, so `exportAdmissionError` (`ui_main.cpp:875`) never checks it; meanwhile its hardware-input Audio return track IS exported and skipped by `inputMonitor` (finding 1), writing silence with neither track named! | `src/juce/ui_main.cpp:243-257, 808, 870-878`, `src/juce/ui_export.cpp:145-149` | Add MIDI track `"Prophet MIDI"` (`route.midiOutput` set, no instrument) + Audio return `"Prophet Audio"` (`monitor_mode = 1`, `input_ref = "ext:1-2"`), choose `All Individual Tracks`, call `exportAdmissionError(choices)` and `exportJobs(...)` -> `exportAdmissionError` is empty and export writes silent `"Prophet Audio"` without naming either track. |
| 3 | **Hardware-MIDI track with no audio edge to the exported source (and tracks routed to hardware audio outputs `dst_kind='hw_out'`) are invisible to `offlineAdmissionError`:** `offlineTracks` (`queue.cpp:52-99`) walks only audio `plan.edges` backwards from `sources` (and `plan.cpp:145-147` skips `hw_out` rows). If a hardware-MIDI track has an explicit audio route to a muted/unexported bus, or the user exports only the Audio return track (`ExportTracks::One` on the return track), `offlineTracks` does not contain the MIDI track (`:484`), so `offlineAdmissionError` misses it. Also `offlineAdmissionError` checks only `route.midiOutput` (`:477`), never hardware audio outputs (`dst_kind == "hw_out"` / external hardware inserts). | `src/adi/render/queue.cpp:52-99, 474-498`, `src/adi/engine/plan.cpp:145-147` | Route MIDI track `"Outboard"` to `hw_out` (`midiOutput`) and give it an explicit `main` route to a muted bus (or export only `"Return Audio"`): `offlineAdmissionError` returns `""` and writes the file with no name given. |
| 4 | **`captureFreezeAudio` skips `offlineAdmissionError` completely unless `OfflineAdmission::Background` is passed:** `freeze_capture.cpp:313-325` wraps both `sources` construction and `offlineAdmissionError(...)` inside `if (background)`. Any direct/foreground `captureFreezeAudio` call on a track sending hardware MIDI or monitoring live input silently freezes it to silence with no refusal and no name. | `src/adi/render/freeze_capture.cpp:313-325` | Call `render::captureFreezeAudio(store, spec, loader, Control{})` (default `OfflineAdmission::Foreground`) on a track with `route.midiOutput` or `monitor_mode = 1, input_ref = "ext:1"` -> succeeds with a silent frozen WAV and no track name. |
| 5 | **Foreground `renderWav` / `renderNiStems` still writes the file WITHOUT failed/unavailable plug-ins (and without naming them when `playingDevices` is empty or `onWarning` is unset); OOM in `restoreState` loses the plug-in name:** (a) In `unavailableDevices` (`queue.cpp:112-141`), when `admission == OfflineAdmission::Foreground` and a failing plug-in is not in `job.playingDevices` (e.g., any direct `renderWav`/`renderNiStems` call without `playingDevices`, or a plug-in already missing/held-off at `ui_main.cpp:1035`), it appends only to `result.warnings` (`:118`) and **writes the file without the plug-in** (with no warning shown *before* Export starts in the UI, and zero runtime notice if `control.onWarning` is unset). (b) In `Session::resolveOne` (`session.cpp:704-716` vs `:728`), `catch (const std::bad_alloc&)` wraps only `loader_(rq, err)`, **not** `restoreState(store, row, *inst)` (where samplers decode sample banks) — and `freeze_capture.cpp:310` leaves `offlineSpec.exporting = false`, so `:704` doesn't even run during Freeze; OOM there fails as raw `"std::bad_alloc"` with no plug-in name (and `"render failed"` in `TrackedRenderQueue`, `render_jobs.cpp:132`). | `src/adi/render/queue.cpp:112-141, 795-809`, `src/juce/ui_main.cpp:1031-1037, 1063-1071`, `src/adi/engine/session.cpp:704-728`, `src/adi/render/freeze_capture.cpp:309-311`, `src/adi/control/render_jobs.cpp:131-132` | (a) Call `renderWav(job, failingLoader)` (default `Foreground`, empty `playingDevices`) -> returns `JobState::Completed` and writes WAV without the plug-in. (b) Use a mock `DeviceInstance` whose `loadState()` throws `std::bad_alloc` during `renderWav` (or whose `loader_` throws `std::bad_alloc` during `captureFreezeAudio`) -> error does NOT contain the plug-in's name. |

---

### 4. Audit of the seven stops for a background job (`ADR-0270 d4–d6`) as merged in PR #849

| Stop (`ADR-0270 d4`) | Enforced in `land/basics-1129b`? | By which test(s)? | Gaps remaining |
|---|---|---|---|
| **1. One pinned snapshot per job, across all tracks** | **Mostly yes** — `PinnedProject::capture` (`queue.cpp:1058-1089`) is used by Freeze/Bounce (`project_document.cpp:1738`), `TrackedRenderQueue::run` (`render_jobs.cpp:89-105`), and foreground Export (`ui_main.cpp:1028`). | `test_export_while_playing.cpp` (`editDuringExport`, `staleCopies`); `test_tracked_render_queue.cpp` (`run`: `copies == 1`); `test_ui_document.cpp` (`trackRenderLifecycle`). | `StemJobRun` (`stem_jobs.cpp:78-100`) does not capture a `PinnedProject`; `PinnedProject` pins only `.adi`, not external audio clip files (uses start/end BLAKE3 check instead of file holds per ADR-0271 d10); direct `render::Queue`/`renderWav` without `control.pinnedProject` still open the live `.adi` per job. |
| **2. Result never enters the project by itself; applying it is one Undo step** | **Partially** — `JobBook::offer` -> `AwaitingReview` -> `accept` (`jobs.cpp:206-212`) + `StemJobRun`/`StemJobProposal`/`acceptStemJob` (`stem_jobs.cpp:105-128`) enforce proposal review + 1-step Undo; Freeze/Bounce apply as 1-step Undo per d6 (`project_document.cpp:1830-1844`). | `test_jobs.cpp` (`revisionPolicies`, `completionSafePoint`, `stopAgentJobs`); `test_separated_stems.cpp` (`jobReadSet`, `nativeLifecycle`); `test_ui_document.cpp` (`trackRenderLifecycle` Undo checks). | `TrackedRenderQueue` (`render_jobs.cpp:28, 124-135`) still uses `CheckAtStartOnly` and `workerFinished` -> `Completed` (never `AwaitingReview`, and no proposal-audition/apply UI exists yet for rendered audio proposals). |
| **3. Stale result is marked or refused, never applied quietly** | **Mostly yes** — Freeze/Bounce checks `sameConnection`, `editSequence`, `headSeq`, `recording_/landing_`, and `PRAGMA main.data_version` (`project_document.cpp:1814-1818`); `TrackedRenderQueue` checks `revisionCurrent` (`render_jobs.cpp:143-157`, setting `projectStale` + `JobInfo::conflict`); `StemJobRun`/`acceptStemJob` checks `stemReadsMatch` (`stem_jobs.cpp:109, 121`). | `test_ui_document.cpp` (`trackRenderLifecycle` stale UI edit + raw SQL edit); `test_tracked_render_queue.cpp` (`run`: `third->conflict && rendered->projectStale`); `test_separated_stems.cpp` (`jobReadSet`); `test_jobs.cpp` (`revisionPolicies`). | `TrackedRenderQueue::run`'s `revisionCurrent` (`render_jobs.cpp:153-155`) checks only `op_branches.head_seq` and file identity — **not** `PRAGMA main.data_version` (unlike `project_document.cpp:1816`), so non-journal/advisory DB writes that preserve `head_seq` pass as fresh; `stemReads` (`stem_jobs.cpp:14-35`) checks only `project` + `media:<id>`. |
| **4. Playback comes first: lowered priority & gives way (`d5` proof)** | **Replaced by `d5`'s stopped-transport fallback (not concurrent playback-first).** `startTrackRender` (`project_document.cpp:1665`), `TrackedRenderQueue::run` (`render_jobs.cpp:61`), and `startStemJob` (`stem_jobs.cpp:85`) all require `HeavyJobPlayback::stoppedOnly` — refusing background jobs whenever playback/recording runs and blocking Play/Record until the job finishes. `lowerCurrentWorkerPriority()` + `BackgroundBudget::yieldIfNeeded()` exist (`background_budget.cpp:23-56`) and are called in `project_document.cpp:1749`, `queue.cpp:902`, `freeze_capture.cpp:446, 528`, `ni_stems.cpp:114`. | `test_heavy_job_playback.cpp` (mutual exclusion); `test_ui_document.cpp` (`trackRenderLifecycle` stopped-only checks); `test_background_render_budget.cpp` (proves jobs are *refused* while playing and complete *after* Stop). | **No test measures concurrent playback + background render** (`test_background_render_budget.cpp:281` asserts `startedWhilePlaying == false && renderDeviceBlocks == 0`), so `d4`/`d6` concurrent playback-with-render is not proven or enabled; `TrackedRenderQueue::run` and `startStemJob` do not call `lowerCurrentWorkerPriority()` themselves (caller responsibility). |
| **5. Plug-in that will not load twice stops the job by name** | **Mostly yes** — `unavailableDevices` (`queue.cpp:112-141`) blocks on placeholders in `Background` mode and fills `result.admissionError` with plug-in names (`render_jobs.cpp:131-132`); `freeze_capture.cpp:328-332` blocks on `session.stats().placeholders` with `session.problems()`. | `test_export_while_playing.cpp` (`secondInstance`); `test_render_queue.cpp` (`missingSources`: `Background` names `"Delay"`); `test_tracked_render_queue.cpp` (`run:154-173`: names `"Tape Room"`, hides private path). | `std::bad_alloc` inside `restoreState()` (`session.cpp:728`) and inside `loader_()` during Freeze (`freeze_capture.cpp:310` leaves `exporting = false`, skipping `session.cpp:704`) escapes unnamed (`"std::bad_alloc"` / `"render failed"`). Direct `Foreground` `renderWav` with empty `playingDevices` only warns and still writes the file. |
| **6. Real-time-only tracks are refused by name** | **Partially** — `offlineAdmissionError` (`queue.cpp:474-498`) refuses hardware MIDI out (`route.midiOutput`) and live-monitored inputs (`inputMonitor`) by track name in `Background` `renderWav`/`Freeze`/`Bounce`/`TrackedRenderQueue`. | `test_render_queue.cpp` (`offlineRouteAdmission`); `test_ui_document.cpp` (`trackRenderLifecycle` live-input Freeze). | Foreground Export ignores `inputMonitor` (`queue.cpp:478, 487`); `hasStemAudio` (`ui_main.cpp:243-257`) omits hardware-MIDI-only tracks in batch Export; `captureFreezeAudio` skips `offlineAdmissionError` unless `Background` (`freeze_capture.cpp:313-325`); `offlineTracks` misses hardware-MIDI tracks with no audio edge to the target and ignores hardware audio outputs (`hw_out`). |
| **7. One heavy job at a time, seen and cancellable, loading never holds the window** | **Mostly yes** — `HeavyJobLease` (`heavy_job.cpp:50-62`) admits one job across Export, Freeze/Bounce, `TrackedRenderQueue`, and `StemJobRun`; Status Bar shows `currentHeavyJobLease()` + Cancel button wired to `lease->requestStop()` (`ui_main.cpp:969-983, 2087-2090`); `loadOfflineSession` (`queue.cpp:698-733`) loads 1 device per `onHost` turn checking `cancellation` between each. | `test_render_queue.cpp` (`stagedOfflineDevices`, `sharedHeavyJobAdmission`); `test_separated_stems.cpp` (`stemJobAdmission`); `test_ui_shell.cpp` (`exportPage`: Status Bar Cancel visibility); `test_ui_document.cpp` (`trackRenderLifecycle`). | `collectAndExport` (`ui_main.cpp:3344`), `backupJob_` (`:1385`), and direct `render::Queue`/`renderWav`/`captureFreezeAudio` bypass `HeavyJobLease`; `~Session` (`queue.cpp:756-758`) still tears down all devices in one blocking `onHost` turn; a single slow/hanging third-party device inside `loadNextDevice` still stalls the message thread; and `service()` (`queue.cpp:937-950`) still makes a synchronous `onHost` round-trip every 512 frames. |

---

### 5. Status against `basics/export-safety-log` (29 November, items 1–3; log head `25b068e5`)

This review was given to the lead on 29 November but reached `origin/gemini/log` only later the same day. Before that, the remote log ended at the 28 November entry `dd80908a`, and the export safety seat worked from the claims as supplied. The findings above are unchanged. The table below is taken from `adi_daw/collab/basics/export-safety.md` on `basics/export-safety-log`. I have **not** re-read or re-run the fixes. All three items are still marked **PR requested** there, so none of them is on `main` yet.

*Update 30 November:* all three item heads (`2b99a171c`, `e446bcd2a` and `e727360df`) are now ancestors of `origin/main` `787c4ebe`. They landed in PR #853 (`land/basics-1129d`, merge `ad3fcbeb`, 29 November 16:23 UTC), after this entry was written. The "open" column below is unchanged. I have not re-reviewed the merged code.

| Export-seat item (PR requested at) | Findings of this review it answers | Left open or unconfirmed by that item |
|---|---|---|
| **Item 1 · Edit and file operations during Export** (`2b99a171c`) | **1.1**: Export now hides and disables existing plug-in editors, refuses show and focus, and restores them afterwards. **1.2**: the save gate now follows native file identity. Save a Copy, staged saves and both backup paths share it. **1.3**, Collect and Export / timed backup / open Save dialog part: Audio Export no longer takes the edit lock while one of them is active, and it refuses a file operation that is already running. **1.6**, preset part: Save Preset and Save Default refuse early, before state capture or any file write. | **1.3**: an already-open **Export MIDI Clip** chooser writing `.mid`, and `saveAs` creating the folder before `startSave` refuses, are not mentioned. **1.4**: direct `renderWav` / `renderNiStems` / `Queue::run` / `captureFreezeAudio` / `prepareBounce*` still have no `exportInProgress()` / `HeavyJobLease` check. Not mentioned. **1.5**: `tryStartHeavyJob("Audio export")` is still `unrestricted`, so a second document can play or record. Not mentioned. **1.6**: the `transport().play()` part depends on 1.5. |
| **Item 2 · Named refusals before the render writes audio** (`e446bcd2a`) | **3.1**: Foreground Export now refuses by name a track with live Monitor In, armed Auto, or an enabled hardware audio output. **3.2**: All and Selected keep the tracks the user asked for, and a hardware-only selection shows the track name. **3.3**, `hw_out` part: hardware audio outputs are refused by name, and the final confirmation rechecks routing. **3.4**: direct foreground Freeze now checks admission against the pinned project before it loads devices. **3.5(b)**: Export and Freeze name the plug-in when allocating for `restoreState` or its saved blob fails. | **3.3**: a hardware-MIDI track with no audio edge to the exported source, for example exporting only its audio return with `ExportTracks::One`, is not stated as covered. **3.5(a)**: a direct Foreground `renderWav` / `renderNiStems` with empty `playingDevices` still only warns and writes the file without the plug-in. Not mentioned. **3.5(b)**: `std::bad_alloc` from `loader_()` during Freeze (`exporting = false`) is not stated as covered. |
| **Item 3 · Cancel, rollback, and the settled result** (`e727360df`) | **2.1**: delivery now binds ownership to a native file handle before any output is visible. A late exception after the final rename, or while preparing the completion, now rolls back. **2.2**: the batch case where a reader stranded the first output is fixed on Linux. **2.3**, trash part: the owner rechecks Cancel immediately before calling Trash. A foreign replacement at the path is preserved (2.3(c)). **2.4**: a later export claims abandoned marked stages before sweeping. Stop after delivery now keeps the delivered filename and Show File, with no false "cancelled". | **2.2**: the Windows native-reader case is still waiting for `win` validation. **2.3(a)/(b)**: restoring by copy still loses symlinks and metadata, and an `AtomicOnly` restore can still fail where `renameExclusive` is unsupported. Not mentioned. **2.4**: stages without a marker, from older builds, are left in place on purpose. Sweeping happens on the next export, not at startup. Getting a replaced file back out of OS Trash after a crash is not mentioned. **2.5**: direct `render::Queue` / `TrackedRenderQueue` multi-job Cancel leaving earlier outputs is not mentioned. |

Item 4 on that log (playback while Freeze renders) is not one of items 1–3. It measured concurrent Freeze missing the playback deadline: 166/240 callbacks late on the stock build, 33/240 on the candidate. That matches row 4 of section 4: stop 4 is enforced by the stopped-transport fallback, and concurrent playback-first is not proven.

**Still open from this review after items 1–3:** 1.3 (MIDI chooser / `saveAs` folder), 1.4, 1.5, 1.6 (play), 2.2 (Windows), 2.3(a)/(b), 2.5, 3.3 (no-audio-edge MIDI), 3.5(a), 3.5(b) (Freeze `loader_`), and the section 4 gaps for stops 1, 2, 3 and 7.

---

## 2026-11-28 — Fact checks (read-only): Timed project backup & recording ring-buffer overflow (`origin/main` `629a4834`)

### (1) Timed backup of an open project (every 10 minutes, newest 10 kept)

*Context:* Scheduled by `backup::Schedule::interval = std::chrono::minutes(10)` (`src/adi/ui/project_backup_schedule.hpp:13`), polled by `pollProjectBackups()` (`src/juce/ui_main.cpp:1112-1179`), retaining `keep = 10` (`src/adi/project_files.cpp:1069`).

- **Does it copy the raw database file while open (so WAL changes can be missing)? — No.** Neither backup path performs a raw OS file copy of the `.adi` file. Both read through SQLite's online backup API (`SQLite::Backup`), so committed pages still sitting in `.adi-wal` are included in the copy, and the staged backup is then checkpointed/folded to `journal_mode=DELETE` (`src/adi/project_files.cpp:1198-1199`) before atomic publication (`:1221`).
- **Does it use SQLite's online backup or a read-transaction snapshot? — Yes (both on local WAL projects; online backup alone on synced/`DELETE`-mode projects or switched-away fallback).**
  - *Normal local open project* (`!document_->store().synchronizedLocation()`, `src/juce/ui_main.cpp:1151-1164`): on the owner thread, `backup::prepare` (`src/adi/project_files.cpp:1035-1065`) -> `Store::prepareFileSave` (`:561-640`) opens a private read-only handle (`SQLite::OPEN_READONLY | SQLITE_OPEN_FULLMUTEX`, `:621-622`), runs `BEGIN DEFERRED` (`:623`), and executes `SELECT rootpage FROM main.sqlite_schema LIMIT 1` (`:627-628`) to **pin a WAL read-transaction snapshot**. The async worker (`backup::write` -> `StoreFileSave::write`, `:642-674`) then copies that pinned snapshot into a staged `.adi` using **SQLite's online backup API** (`SQLite::Backup backup(destination, *reader)` + `executeStep(128)`, `:653-666`).
  - *Synced-folder (`DELETE`-mode) project or fallback if `document_` closed/switched before the queued job ran* (`src/juce/ui_main.cpp:1151-1158, 1165`): runs `Store::writeProjectBackup` (`src/adi/project_files.cpp:892-925`), which opens a read-only `Store` (`:896`) and calls `backUpDatabase` (`:839-860`) using **SQLite's online backup API** (`SQLite::Backup(destination, source)` + `executeStep(128)`, `:843-859`) without a long read transaction (taking short per-step read locks and restarting on concurrent writes, while still reading any committed WAL pages).
- **Is the copy checked for integrity? — Yes, partially (`PRAGMA quick_check(1)`, not full `PRAGMA integrity_check`, and before finalization/publication).**
  - Both paths call `stampBackupImage` (`src/adi/project_files.cpp:787-800`; invoked at `:1173` on the prepared path and `:915` on `writeProjectBackup`), which runs `verifyBackupImage(database)` (`:781-785`): `PRAGMA quick_check(1)`, throwing unless it returns one row `"ok"`.
  - *Exact scope limits in the code:* (a) `PRAGMA quick_check(1)` checks B-tree structure and `NOT NULL`/`CHECK` constraints, **not** index-to-table consistency (`PRAGMA integrity_check`) or foreign keys (`PRAGMA foreign_key_check`); (b) on `writeProjectBackup` (`:915`), `verifyBackupImage` runs *before* `rebaseHistory` (`:1169`), and on both paths it runs *before* `PRAGMA wal_checkpoint(TRUNCATE)` / `PRAGMA journal_mode=DELETE` (`:1198-1199`) and `media::publishFile` (`:1221`) — the published file is not re-checked after close/rename.
- **Smallest test that proves it:**
  1. Open a WAL-mode `Store`, commit edit A without checkpointing (confirm `.adi-wal` is non-empty and edit A is absent from the raw `.adi` bytes), call `backup::prepare`, commit edit B, then run `backup::write` (and separately `Store::writeProjectBackup`); open the published backup with `SQLite::Database` (no `-wal`) and assert edit A is present, edit B is absent from the prepared backup, and `PRAGMA integrity_check` returns `"ok"`.
  2. Corrupt a secondary index entry in a test `.adi` (passes `PRAGMA quick_check(1)`, fails `PRAGMA integrity_check`) and run `backup::prepare` + `backup::write`: succeeds, proving `verifyBackupImage` (`:782`) only runs `quick_check(1)`.

### (2) Recording: slow disk / ring-buffer overflow (and where a take *can* have parts cut)

- **When the recorder's ring buffer overflows because the disk is slow, is the gap written into the take's data? — No.** There is no gap/silence written and no interruption/overflow metadata stored in the WAV or SQLite clip/media rows (`src/adi/recording_commands.cpp` writes ordinary clip/media rows). In `AudioInputRecorder::Job::prepareCapture` (`src/adi/engine/audio_recording.cpp:418-419`), when `head - tail + frames > spec.ringFrames` (ring sized at `max(2s, 8 * maxFrames)` in `src/adi/ui/project_document.cpp:3593`), the callback sets `fail(RecordingFailure::Overflow)` (`:419`) and returns `std::nullopt`. Every subsequent callback exits at `:366` (`if (failure.load(...) != RecordingFailure::None ...) return std::nullopt;`), so no post-overflow samples are ever appended. `Job::run()` (`:318-356`) drains only the exact contiguous prefix already in the ring (`0..written`), finalizes the WAV (`finalized = drained && !writerError`, `:354`), and `AudioInputRecorder::poll()` (`:622-630`) returns it with `failure == RecordingFailure::Overflow`, `frames == written`, and `hasAttachableAudio() == true` (`:105-109`).
- **Is it shown to the user? — Yes.** `ProjectDocument::pollTakePublication()` (`src/adi/ui/project_document.cpp:4178-4179`, using `recordingFailure` at `:3761` and `recordedTakeMessage` at `:3793`) or the loop path (`:4053-4058`) sets `landed_->message`, which `ui_main.cpp:3708-3711` shows in the Status Bar (`root_->say(landed->message)`):
  - Linear: `"Kept the audio recorded before the interruption: the input came faster than it could be written, and the take was stopped."`
  - Loop: `"Recorded ... Capture stopped because the input came faster than it could be written, and the take was stopped."`
  - (If 0 frames were finalized before overflow, `:4092` shows `"Recording stopped because the input came faster than it could be written, and the take was stopped."` plus the capture folder path.)
- **Are the samples dropped with no trace (cutting parts out of the middle of the take)? — No for ring-buffer overflow; YES for two upstream callback-drop paths on `origin/main` (`629a4834`) that match the director's hard-to-repeat "parts cut" take:**
  1. **OS/driver xruns (missed audio callbacks):** `DeviceBridge::audioDeviceIOCallbackWithContext` (`src/juce/device_bridge.hpp:107-113`) ignores `const juce::AudioIODeviceCallbackContext&` (never reads `context.timestampNs` or `device->getXRunCount()`), and `DeviceCore::process` (`src/juce/device_core.cpp:138, 144`) advances `streamTime_` strictly by delivered callbacks (`streamTime_ += frames`). Whenever the OS audio driver drops an input buffer under transient CPU/system load, the next callback arrives with continuous `streamTime_` and `transport.position()`, so `AudioInputRecorder` (`audio_recording.cpp:387-388`) sees no discontinuity and silently splices post-xrun audio onto pre-xrun audio, cutting the missed portion out of the middle of the take with zero trace (`"Recorded one take."`).
  2. **Refused oversized driver block (still unfixed on `origin/main` `629a4834`):** `DeviceCore::process` (`src/juce/device_core.cpp:126-130, 144`) returns early when `frames > granted_` without advancing `streamTime_` or failing the recorder; the next normal block resumes seamlessly with the oversized block silently cut out of the middle of the take (Recording F2 on `basics/review-recording-chain`).
- **Smallest test that proves it:**
  1. *Ring-buffer overflow (truncates cleanly + notifies user, no middle cut):* Extend `boundedOverflow` (`tests/test_audio_recording.cpp:663-683`) through `ProjectDocument` with a blocking `AudioRecordingSink` and `ringFrames == maxFrames`: feed distinct blocks `[A, B, C, D]` so `C` overflows while the writer holds `A`, release the writer, stop, and poll `ProjectDocument::takeLanded()`; assert the landed WAV has only `[A, B]` (never `[A, B, D]`), `landed->ok == true`, and `landed->message` contains `"the input came faster than it could be written, and the take was stopped"`.
  2. *Silent middle cut from driver xrun / oversized block:* Record 3 distinct-tone blocks `[A, B, C]` through `DeviceCore::process` (`ProjectDocument`): skip invoking callback `B` (simulating a driver xrun) or deliver `B` with `frames = granted + 1` (`device_core.cpp:126-130`), then deliver `C`; stop and poll `takeLanded()`. Assert the landed clip contains `[A, C]` spliced together with `failure == RecordingFailure::None` and `"Recorded one take."` (no trace that `B` was cut).

---

## 2026-11-28 — Review 2 (read-only): Audit of `basics/review-undo`, `basics/review-recording`, and `basics/review-saving`

**Refs audited (read-only against `origin/main` `629a4834`):**
- `origin/basics/review-undo-log` (`910de0e1`) / `origin/basics/review-undo-chain` (`6245622a`; 1 production fix + 7 proof-only test commits; note `review-undo.md` only logs through `4a67192a`).
- `origin/basics/review-recording-log` (`5e3577d6`) / `origin/basics/review-recording-chain` (`5580a366`; 4 fixes + 1 guard; note `5580a366` is not yet logged).
- `origin/basics/review-saving-log` (`3cb32a48`) / `origin/basics/review-saving-chain` (`ff10e56e`; 3 fixes; slot checks not yet finished in log).

### Part A — Every fixed finding: is the fix right, and does its test really fail without it?

| Chain & finding | Fix right? (exact file:line) | Test really fails without fix? | Smallest test to prove any remaining defect |
|---|---|---|---|
| **Undo F1** (`arranger.splice` Undo/Redo refused after `transport.setLoop`; test `d04dc807`, fix `c590fab3` + `c6129be8`) | **Yes (with two minor edge cases).** `src/adi/clip_edit_ops.cpp:271-308` (`replayedLoop`, `arrangerApply`) keeps stale rejection for `!context.replay`, preserves `on` when brace still matches `expected`, and leaves a user-dragged brace alone. Minor edge cases: (1) on `Delete Time` that collapses the loop (`after.on = false`, `clip_commands.cpp:1038-1042`), toggling Loop back on -> Undo keeps `on = true`, then Redo hits exact match at `:296` and turns `on` back to `false`; (2) manually dragging the brace back to its pre-edit position makes Undo skip it while Redo matches `:296` and moves it. | **Yes.** Tracing `loopSetAfterTimeEdit` (`tests/test_clip_edit.cpp:587-637`) on `d04dc807~1:src/adi/clip_edit_ops.cpp:270` throws `"loop changed after edit preparation"` on `History::undo()`, producing the exact 8 FAIL lines logged. | Add a `prepareDeleteTime` collapsed-loop case to `loopSetAfterTimeEdit` in `tests/test_clip_edit.cpp` (toggle `on=true` after collapsed `Delete Time`, Undo, Redo, assert `on` policy). |
| **Recording F1** (SC-22 linear take from song start; test `71ff4941`, fix `968db0bb`) | **Partly broken (multi-track/mixed take regression).** `src/adi/engine/audio_recording.cpp:50-53, 66-74` fixes single-track linear start and preview, **but** `src/adi/recording_commands.cpp:1021-1034` throws `"the take ended before its latency-corrected start"` on the first empty track instead of skipping it or setting `result.audioOutsidePunch`. When recording < `deviceLatencySamples` from 1.1.1 alongside an `offset = 0` track (`Resampling` or `Keep Monitoring Latency`) or simultaneous MIDI, the whole take fails and drops valid audio and MIDI (`project_document.cpp:4157` only rescues MIDI when `audioOutsidePunch` is set). Also `frames == 0, offset == 0` hits `:1032` with the wrong latency error, and `audio_recording.cpp:58, 62` has signed-overflow UB in `keptStart - start` if `startSample == 0, offset == INT64_MAX` with punch-in > 0. | **Mostly yes (1 flawed sub-check).** `latencyCompensatedPlacement` (`test_recording_commands.cpp:100-140`) and `recordWithDeviceLatency` click/clip assertions (`test_ui_document.cpp:3245-3277`) genuinely fail without `968db0bb`. **Test flaw:** `test_ui_document.cpp:3278-3282` checks `drawn.sourceStartFrame == sourceStart && drawn.frames == sourceLength` against the DB columns rather than `hidden`/`captureFrames - hidden`, so that preview check passed on broken code (0 == 0, 512 == 512). | In `tests/test_recording_commands.cpp`: call `prepareLinear` with 2 tracks (Track A `offset=192`, Track B `offset=0`, `startSample=0`, `frames=128`) or mixed audio+MIDI (`frames=128`, `offset=192`); assert Track B / MIDI still lands instead of throwing the whole take away. |
| **Recording F2** (refused oversized device block excised from take; test `402caf8c`, fix `379ed46f`) | **Incomplete (and collides with `basics/test-chain-2` `9c9947fbf`).** Advancing `streamTime_ += frames` (`src/juce/device_core.cpp:126-134`) only triggers discontinuity on a *subsequent* normal callback (`audio_recording.cpp:435`, `midi_input_capture.cpp:118`). A trailing oversized block immediately followed by `stopRecording()` (which sets `stopEpoch_` checked at `midi_input_capture.cpp:94` before `:118`, and stops audio capture) or `RecordingPunch::After` (`audio_recording.cpp:415` before `:435`) is **still silently dropped with no interruption reported**. Agree with log's recommendation to keep `9c9947fbf`'s direct `BlockSize` failure + `402caf8c`'s document test. | **Yes.** Without `379ed46f`, `refusedDeviceBlockEndsTheTake` (`tests/test_ui_document.cpp:3482-3550`) fails on `driver.streamTime() == 1536` (stays 1024), fails interruption message (`"Recorded one take."`), and lands 2048 frames instead of 1024. | Copy `refusedDeviceBlockEndsTheTake` (`test_ui_document.cpp:3516-3526`) but call `doc->stopRecording()` right after the single oversized `callback(2 * granted)` (omitting the 4 trailing normal blocks); assert the take reports interruption instead of `"Recorded one take."` (fails on `379ed46f`). |
| **Recording F3** (SC-22 loop latency; test `8af6a051`, fixes `51e58600` + `5580a366`) | **Broken — 4 real bugs.** **(1) `AudioRecordingPreview::latestPass` (`src/adi/engine/audio_recording.cpp:105-127`, incl. `5580a366`) is broken for every `offset < 0`:** line 110 computes `heard = signedFrames - offset`, adding `|offset|` phantom future frames past the playhead, prematurely wrapping to the next pass (e.g. `loop={40,140}, start=40, offset=-20, frames=90` computes `heard=110 > 100` and draws pass 1 `[40..50)` while still on pass 0; at `frames=110` it draws `[40..70)` reading 20 frames past the playhead). `5580a366` only guarded overflow on this broken formula. **(2) Multi-track loop deletes existing main-lane clips on an empty-pass track (`src/adi/recording_commands.cpp:1346-1348`):** if Track A (`offset=192`) has `heard[A] == nullopt` on pass 0 while Track B (`offset=0`, Resampling/Keep Monitoring Latency) records pass 0, `:1348` still emits `batch.clear` for Track A's main lane, erasing pre-existing clips with nothing placed (and `:1294` still publishes Track A's media row even if Track A has 0 heard passes total). **(3) Sub-tick corrected last pass aborts the entire multi-pass loop (`recording_commands.cpp:341, 1307-1341`):** if the last pass has `1..11` frames after subtracting `offset` (at 48 kHz / 120 BPM, < 1 tick), `recordedImage` at `:341` throws `"recorded pass has no representable musical extent"`, discarding all earlier full passes. **(4) Wrong `heardPasses` count (`src/adi/ui/project_document.cpp:4018`):** `std::max(heardPasses, *last + 1)` overcounts when an early pass is skipped (`offset < 0`). | **Yes.** Tracing `loopRecordWithDeviceLatency` (`tests/test_ui_document.cpp`) on `origin/main` fails all 4 checks: raw offsets `0, 16000, 32000` (last 640) instead of `192, 16192, 32192` (last 448), wrong heard sample (`0.875f != 0.125f`), wrong main-lane copy, and wrong `latestPass`. | (1) `test_recording_commands.cpp`: `AudioRecordingPreview` with `loop={40,140}, start=40, offset=-20`; call `latestPass(90)` and assert `startSample == 60, sourceStartFrame == 0, frames == 70` (fails today: returns `{40, 80, 10}`). (2) `prepareLoopCommit` with 2 tracks (`offset=192` + `offset=0`), pre-existing clip on Track A, 100 captured frames; assert Track A's clip survives. (3) 2-pass loop with last pass length `offset + 1` frames; assert pass 1 still lands. |
| **Recording F4** (MIDI capture overflow under owner stall; test `69ca699b`, fix `e13ce0aa`) | **Broken contract (`event.frame` corruption).** `src/adi/engine/midi_input_capture.cpp:164-175, 189-192`: when `nextSpan()` grows a held `Span` in place (`last.frames += length`), `spanBegin_` stays `0` (slice-relative), and `record()` sets `captured.frame -= spanBegin_`. Every MIDI event appended after a coalesced `Span` gets a slice-relative `event.frame` instead of `"frame relative to preceding Span"` (`midi_input_capture.hpp:33`, asserted in `driverMidiCapture` at `test_midi_clips.cpp:836`). In their own test at block 5500, `event.frame` is `9` instead of `286537` (off by 286,528 frames!). `MidiRecording::ingest` (`project_document.cpp:157-170`) survives only because it reads `packet.timelineSample`/`streamSample`, not `event.frame`. | **Yes.** Without `e13ce0aa`, `midiCaptureOutlastsAStalledOwner` (`tests/test_midi_clips.cpp:902-946`) fills all 4096 slots by block 4095 (`Overflow`), failing all 4 checks (`Recording`, `Complete`, `frames == 384000`, `events.size() == 2`). **Test gap:** never asserts `packet.event.frame == packet.streamSample - lastSpan.streamSample`. | In `midiCaptureOutlastsAStalledOwner` (`tests/test_midi_clips.cpp:930-945`): track `lastSpanStream` on each `Span` and assert `packet.event.frame == packet.streamSample - lastSpanStream` on each `Event` (fails immediately at NoteOff: `9 != 286537`). |
| **Saving F1** (write-protected `.adi` opens read-only; test `6b4ec213`, fix `da8dfc61`) | **Mostly right (minor gaps).** `src/adi/store.cpp:666-677` catches `sqlite3_db_readonly(db, "main") == 1` before migration and refuses `exclusive`. Gaps: (1) a write-protected file left in WAL mode without `-shm` still fails earlier at `PRAGMA application_id` (`store.cpp:629` -> `SchemaCorrupt`); (2) writable file in a read-only directory still returns `sqlite3_db_readonly == 0` and fails with `SqlError` (already noted as Suspected); (3) `ui_main.cpp:3317-3321` maps Ctrl+S on a read-only opened project to `promptSnapshot()` (refused) rather than Save As. | **Yes (caveat: silent SKIP as root/admin).** Without `da8dfc61`, both `writeProtectedSource` (`tests/test_project_files.cpp:543-588`) and `writeProtectedProject` (`tests/test_ui_document.cpp:5805-5843`) fail at `Store::open` -> `applySessionPragmas` (`PRAGMA journal_mode = WAL` -> `SqlError`). Caveat: both silently `return` (PASS) if the test process can open a `0444` file for append (e.g. root in Docker). | Create a WAL-mode `.adi` (unclosed/uncheckpointed), `chmod 0444`, remove `-shm`, call `Store::open(path, err, false)`; assert read-only open instead of `SchemaCorrupt`. |
| **Saving F2** (async Save As / first save retries when project written during copy; test `6b4ec213`, fix `e0fb0f7d`) | **BROKEN — guaranteed Linux/macOS CI failure + Windows FAT32/exFAT/SMB failure.** **(1) Linux/macOS broken:** `StoreFileSave::takeStaleCopy()` (`src/adi/project_files.cpp:698-704`) deletes Attempt 1's first-save media via `(void)media::removePublishedFile(path, identity)`, which is a **POSIX no-op stub returning `operation_not_supported`** (`src/adi/media/publish_file.cpp:733-755`)! On Linux and macOS, `Samples/snare.wav` is never deleted, so Attempt 2 (`UntitledMedia::replacing = true`) publishes a duplicate `Samples/snare (2).wav`, failing their own `saveWhileTheWindowIsUsed` test (`test_ui_document.cpp:5755-5757`). **(2) Windows FAT32/exFAT/SMB broken:** Attempt 1 uses `Collision::Fail` (`publishFile`, succeeds on FAT/exFAT/SMB), while Attempt 2 switches to `ReplaceConfirmed` (`media::replaceFile` with `LeaseOnly`, requiring `FILE_RENAME_FLAG_POSIX_SEMANTICS` at `publish_file.cpp:378-415, 714-715`, which returns `operation_not_supported` on FAT/exFAT/SMB) — *after* `takeStaleCopy()` already deleted Attempt 1's media, leaving a broken `.adi` with missing samples! **(3) Premature media deletion:** `takeStaleCopy()` runs before `startCopy()` (`project_document.cpp:1025-1034`), so a failed `capturePluginState`/`prepareFileSave`, cancel, or external source deletion (`kSourceChangedBeforeSwitch` also fires on `!pathHasIdentity` at `project_files.cpp:1336`) leaves Attempt 1's `.adi` on disk without its media while cancel prints `"A copy was saved"`. | **Yes (deterministic).** `startSave` pins `storeWriteStamp` synchronously before `std::async`, then `sessionState().select(...)` increments `sqlite3_total_changes64`, so `switchToCopy` (`project_files.cpp:1304-1307`) deterministically fails without `e0fb0f7d`. Test gaps: never tests hitting `repeatsAllowed` (3rd edit) or cancelling during retry. | Run their own `adi_ui_document_tests` (`saveWhileTheWindowIsUsed`) on Linux or macOS — fails at `test_ui_document.cpp:5755` (`sampleFiles == 2`, `snare (2).wav`). Also unit-test `media::removePublishedFile` on POSIX and cancelling Attempt 2 of a first save (assert destination either disappears or retains its media). |
| **Saving F3** (clock set back bins newest backup; test `0cbf0d5a`, fix `ff10e56e`) | **Partly flawed (matches by timestamp, not path).** `src/adi/project_files.cpp:1090-1106` (`expiredBackups`) protects every backup with `item.createdUtc == *writtenUtc` instead of the exact written `job.path`. With a frozen clock or two backups in the same millisecond (`ui_main.cpp:1147` uses `currentTimeMillis() * 1000`), every collision backup matching `*writtenUtc` is exempted from `expired`; if >= 11 backups share `writtenUtc`, rotation stops completely (grows up to 1000 files), and if 2 share it, `kept` starts at 2 and bins an extra older backup. Also leaves the acknowledged 2nd-turn churn while clock stays behind. | **Yes.** Without `ff10e56e`, `backupsAfterTheClockGoesBack` (`tests/test_project_files.cpp:314-342`) deterministically fails both checks (`behind` is at index 10 and returned as the sole expired backup). | In `tests/test_project_files.cpp`: write 12 backups all with the same `utcMicros = stamp` (simulating a frozen clock); assert `expiredBackups(source, stamp)` returns 2 obsolete collision backups rather than 0 (fails on `ff10e56e`). |

---

### Part B — Three least-trusted "read and called sound" claims, attacked and broken

1. **Saving (`review-saving.md`, *"Read and not faulted this round: `project_files.cpp` whole ... `store.cpp` open and migration ... the backup schedule, the untitled life cycle in `ui_main.cpp`"*):**
   - **Claim 1a — First-save & Collect-All rollback is broken on Linux/macOS (`src/adi/project_files.cpp:163-173, 1386, 1456`, `src/adi/media/published_rollback.hpp:18, 24`, `src/adi/media/publish_file.cpp:733-755`):** Both `UntitledMedia::~UntitledMedia()` and `PublishedRollback` roll back published media via `media::removePublishedFile()`, which is unimplemented on POSIX (`publish_file.cpp:752-755` returns `operation_not_supported`). Any failed first save or failed `collectAllAndSave` leaves orphaned media files and non-empty folders on Linux/macOS.
     - *Smallest test:* On Linux/macOS, call `Store::collectAllAndSave()` with a second media entry missing (forcing rollback after entry 1 publishes) or fail a first save at `.adi` publication; assert `audio/` / `Samples/` does not retain the rolled-back file (fails today).
   - **Claim 1b — `Store::openWithLease` accepts corrupt `major == 0` read-write and skips migration (`src/adi/store.cpp:643-663`):** Only `major > kSchemaMajor` is checked (`:652`), never `major < kSchemaMajor`. A file with valid `application_id` and `user_version = 0` (`major = 0, minor = 0`) opens read-write with `StoreError::Ok` and skips migration (`:674` requires `major == kSchemaMajor`). Also `major > kSchemaMajor` does not refuse `exclusive == true` (`openForHeadlessApply`).
     - *Smallest test:* Create an `.adi`, set `PRAGMA user_version = 0`, call `Store::open(path, err, false)`; assert `nullptr` and `SchemaCorrupt` (fails today: opens read-write with `StoreError::Ok`).
   - **Claim 1c — Backup trash & untitled close corrupt non-ASCII UTF-8 paths and hold an exclusive Windows lease across `moveToTrash` (`src/juce/ui_main.cpp:1123-1125, 1729`, `src/adi/project_files.cpp:965-972`):** `pollProjectBackups` holds `obsolete.leaseForTrash()` (exclusive Win32 `LockFileEx` handle) in scope across `adi::backup::moveToTrash(...)` (causing Windows Shell `IFileOperation` sharing violations), and both `ui_main.cpp:1124` and `ui_main.cpp:1729` construct `juce::File(juce::String(media::pathUtf8(...)))` without `fromUTF8`, corrupting non-ASCII paths (and hitting `jassert` in Debug) so non-ASCII backups fail to trash and modified non-ASCII untitled projects are never added to Recent Projects.
     - *Smallest test:* Create a project in a non-ASCII directory (e.g. `שיר/` or `café/`), trigger `pollProjectBackups` rotation (11 backups) or close a modified untitled project; assert old backup moves to trash and `rememberProject` receives the valid path.

2. **Undo (`review-undo.md`, *"Read and found sound: ... marker ops with `marker_details`: all go through captured rows (`edit_rows.cpp`) ... The window (`ui_shell.cpp`, `ui_arrangement.cpp`, `ui_clipview.cpp`): every command I followed commits once ... Cut Track is one op"* & tempo/signature ops):**
   - **Claim 2a — Window single-commit & `Cut Track is one op` are both false (`src/juce/ui_arrangement.cpp:7861-7881`, `src/juce/ui_shell.cpp:3066, 3075, 4085`, `src/juce/ui_main.cpp:2405-2410`, `src/adi/ui/project_document.cpp:1275-1317`):** (i) Dropping a mix of audio and MIDI files onto the Arrangement calls `dropAudioPaths(...)` (`:7878`) and `dropMidiFiles(...)` (`:7880`) — **two separate commits / two Undo steps**, contradicting the comment at `:7862`; (ii) Cut/Copy/Duplicate/Delete Track call `beforeDeleteTrack` -> `document_->requirePluginState()` with empty `deviceId`, bypassing the native-mix-device skip (`project_document.cpp:1284-1292`) and running `parameterOps_.snapshotAll(...)` across the whole project, injecting extra `device.loadState` Undo step(s) before Cut Track (and even on Copy Track!).
     - *Smallest test:* (i) Call `ArrangementCanvas::filesDropped` with `{"a.wav", "b.mid"}` and assert `OpJournal::count()` advances by 1 txn (fails: advances by 2); (ii) tweak a built-in mix device on Track 2, then invoke Cut Track or Copy Track on Track 1, assert 1 Undo step for Cut / 0 for Copy (fails: extra `device.loadState` step).
   - **Claim 2b — `marker_ops.cpp` does NOT use `edit_rows.cpp`, and `project.removeSignatureEvent` breaks Undo IDs right next to tempo ops (`src/adi/marker_ops.cpp:104-132`, `src/adi/ops_catalog.cpp:858-896`):** (i) `marker::erase` (`marker_ops.cpp:117-124`) runs raw `DELETE FROM markers WHERE id=?` without `edit_rows.cpp`, so it has no stale-row guard and no cascade check; (ii) `sigRemoveInverse` (`ops_catalog.cpp:884-896`) does not capture `time_signature_map.id` and `sigInsertApply` (`:858-869`) does not restore `id` — so deleting a non-last time signature and pressing Undo reinserts it with a **new `id`**, breaking `digestProject` equality and causing Undo of any earlier `arranger.splice` (which captured the old `time_signature_map.id` via `edit_rows.cpp`) to **refuse**!
     - *Smallest test:* In `tests/test_clip_edit.cpp`: insert two time signatures (bar 2 and bar 4), run `prepareInsertSilence` before bar 2 (capturing bar 2's `time_signature_map.id`), delete bar 2's time signature (`project.removeSignatureEvent`), Undo the delete (`digestProject` already fails!), then Undo `Insert Silence` (fails: captured `time_signature_map` row missing!).

3. **Recording (`review-recording.md`, *"The recorder writes on its own thread and nothing in the window can stall it"*, *"as a punched take already did"*, *"With the owner keeping up nothing changes"* / recovered loop takes):**
   - **Claim 3a — `AudioRecordingPreview::latestPass` (`offset < 0`), `MidiInputCapture` `event.frame`, and multi-track/sub-tick `prepareLoopCommit` break recovered & live takes (`src/adi/engine/audio_recording.cpp:58, 62, 105-127`, `src/adi/engine/midi_input_capture.cpp:164-175, 189-192`, `src/adi/recording_commands.cpp:341, 1346-1348`):** Even recovered loop takes (`audio_recording.cpp:479-520`, called sound in `review-recording.md:18`) pass through `prepareLoopCommit`, hitting main-lane clip deletion on an empty-pass track (`recording_commands.cpp:1348`) and whole-take refusal on a sub-tick latency-trimmed final pass (`:341`). Punched `recordingPlacementRange` (`audio_recording.cpp:58, 62`) overflows signed `int64_t` in `keptStart - start` when `startSample == 0, offset == INT64_MAX, punch.in > 0`. And `Job::run()` (`audio_recording.cpp:332-335`) runs `recording_recovery::writeStart` synchronously inside `catch (...) { noteWriterError(); }` (aborting a writable take on a recovery-marker check error), while `DeviceBridge::audioDeviceAboutToStart` (`device_bridge.hpp:90`) calls `core_.changeBlockSize(...)` without stopping/failing an in-flight take if the driver increases block size mid-take.
     - *Smallest test:* (i) `recordingPlacementRange(0, 64, INT64_MAX, punchIn=10)` under UBSan (signed overflow at `audio_recording.cpp:58/62`); (ii) recover a 2-pass loop take (`fromInterrupted`) with `frames = loopFrames + latency + 1` and call `prepareLoopCommit` -> asserts pass 1 lands instead of throwing `"no representable musical extent"`; (iii) `MidiInputCapture` with 1100 undrained blocks + 1 NoteOn -> assert `event.frame == event.streamSample - lastSpan.streamSample`.

---

## 2026-11-28 — Review 1 (read-only): Attacking the seven stops for background rendering (`origin/main` `629a4834`)

**Context:** User Export stops playback and blocks editing; a second engine remains only for background proposal jobs (user hears the result, then applies or drops it). The seven planned stops are: (1) one pinned snapshot per job; (2) result never enters the project by itself; (3) stale result is marked or refused; (4) playback has priority; (5) a plug-in that will not load twice stops the job by name; (6) real-time-only tracks are refused by name; (7) one heavy job at a time, cancellable.

**Every situation in the current code where a background render can still harm the playing song, the project file, the plug-ins, or the user's work despite all seven stops:**

| # | Claim (harm not covered by the 7 stops) | File and line (`origin/main` `629a4834`) | Stop or limit needed | Smallest test that proves it |
|---|---|---|---|---|
| 1 | **In-process plug-in crash, hang, or modal dialog kills live playback or deadlocks the UI:** Stop #5 only fires when a plug-in *cleanly returns `nullptr`* on a second load. Because the background `Session` loads third-party binaries in-process on the message thread (`onHost`), a second instance that crashes/aborts (or a held-off crashing plug-in, since `startRender`/background `loader_.fn()` bypasses `holdingOff(...)` + `ScopedLoadingMarker`), hangs in `loadState`/`prepareToPlay`, or opens a modal license/error dialog destroys the playing song or deadlocks `HostDispatch::invoke` in `done.get()`. | `src/juce/ui_main.cpp:893` (vs `1382-1387, 1744-1747`), `src/juce/vst3_host.cpp:156, 216`, `src/juce/clap_host.cpp:2094-2096`, `src/adi/render/host_dispatch.hpp:18-36` | **Stop + Limit:** apply `holdingOff`/quarantine to background loaders (refuse quarantined plug-ins, or isolate third-party background loads out-of-process) + wall-clock load timeout. | Mark a plug-in in `LoadingGuard` / `PluginHoldOff`, trigger background `renderWav` through `loader_.fn()`, observe it still attempts to instantiate the held-off plug-in; or use a test `DeviceLoader` that blocks inside `onHost` and observe `HostDispatch::invoke` stalling `stopRender()`. |
| 2 | **Double RAM / OOM / OS swapping when heavy samplers *do* load twice:** Stop #5 does not fire when a sampler *succeeds* in loading a second instance. Built-in `Sampler` allows 32 × 40 MB CBOR slots (up to 1.28 GB per instance) and decodes fresh `PdSampleBuffer`s on every load; third-party VST3/CLAP samplers duplicate multi-GB sample banks. Doubling RAM triggers OS swapping/page faults on the live audio thread (crackles) or OOM-kills the DAW. | `src/juce/builtin_host.cpp:112-113, 227-239`, `src/juce/vst3_host.cpp:156`, `src/juce/clap_host.cpp:2095`, `src/adi/engine/session.cpp:611-623` | **Limit:** memory-headroom / RSS ceiling that refuses or aborts the background engine before swapping, plus shared immutable `PdSampleBuffer`s for built-ins. | Load a project with multiple 30–40 MB built-in `Sampler` slots (or a mock device allocating 512 MB in `loadState`) in a live `Session`, run `renderWav`, measure RSS doubling (~2×) with zero refusal or cap. |
| 3 | **Uninterruptible message-thread freezes during `Session::load`, `~Session`, and per-block `service()`:** Stop #4 lowers worker priority, not the UI message thread; Stop #7 cannot cancel `Session::load`. `queue.cpp:505-508` runs the entire `Session::load` (including CLAP double-activation realtime->offline and synchronous VST3/CLAP path-hint scanner probes) in one blocking `onHost` call with zero `stop_token` checks (`session.cpp:1910-1912`). Teardown (`delete value`) also blocks the message thread, and `service()` posts a synchronous `callAsync` round-trip every 512-frame block (~94/s of song at 48 kHz), starving `DeviceHostTimer`, live `MidiInputCapture` draining, and UI clicks. | `src/adi/render/queue.cpp:477-479, 505-508, 623-639`, `src/adi/engine/session.hpp:98`, `src/adi/engine/session.cpp:1908-1913, 2713-2728`, `src/juce/device_host.cpp:161-198`, `src/juce/clap_host.cpp:2110, 1078-1084`, `src/juce/juce_device_loader.cpp:526-544, 623-643` | **Stop + Limit:** load via staged `beginLoad`/`loadNextDevice` checking `stop_token` between devices, forbid path-hint probes on background loads, coalesce `service()` ticks, and cap per-turn message-thread time. | Pass a `DeviceLoader` with 10 devices sleeping 50 ms each into `renderWav` with `onHost` = `HostDispatch`, call `stop.request_stop()` after device 1; assert load stops before device 10 and max single `onHost` turn < 100 ms (fails today: all 10 load in one 500 ms uninterruptible turn). |
| 4 | **Shared plug-in DLL mutexes, shared disk/license state, and plug-in internal thread pools bypass Stop #4:** Live and background instances share `Vst3Host::formats_` and `ClapHost::libs_` (`dlopen`/`LoadLibrary`). Even if `render_` runs at low OS priority, third-party plug-ins spawn internal normal/high-priority worker pools (convolution, synth voices, disk streaming) and share internal DLL locks (voice/sample pools, license checks) with live `processBlock`, causing priority inversion and live audio crackles — or corrupting shared plug-in config/cache files on disk. | `src/juce/vst3_host.cpp:72, 156`, `src/juce/clap_host.cpp:2023-2031`, `src/juce/juce_device_loader.cpp:403-405` | **Stop + Limit:** out-of-process worker or opt-in allow-list for third-party plug-ins in background renders + inter-block pacing / CPU budget while playback is active. | Run a test device whose `process()` acquires a module-global mutex (simulating a non-reentrant VST3/CLAP DLL) or spawns normal-priority CPU workers while a live `Session` renders 64-frame callbacks; measure live callback deadline misses despite low `render_` thread priority. |
| 5 | **Snapping live plug-in state for Stop #1 either disturbs playback or silently renders stale state:** Live plug-in edits live only in plug-in RAM until `capturePluginState()` runs (`ui_main.cpp:838`). Calling it while playing forcibly ends active mixer drags (`:1294`), closes active automation writes (`:1300`), invokes `saveState()` on every live plug-in during playback (risking live audio dropouts), and calls `synchronise()` (`:1315`) — AND uses `bestEffort = true` (`:1273, 1309`), silently exporting stale state when capture fails. Skipping it guarantees stale plug-in state in the background render. | `src/juce/ui_main.cpp:838`, `src/adi/ui/project_document.cpp:1272-1339` | **Stop:** refuse/defer background render start during active mixer drags, automation writes, or recording/landing; require strict state capture (or refuse/mark the proposal stale if any live plug-in state could not be captured). | Start a mixer drag or open automation write on `ProjectDocument`, invoke the background-job snapshot path (`capturePluginState()`), observe the live gesture terminated (`endMixerDrag`/`closeAutomationWrites`); or have a mock device fail `saveState` and observe `capturePluginState()` returning `true` with stale state. |
| 6 | **Shared `WarpRenderCache`, `defaultProgressiveDecoder()`, and `defaultDecodeCache()` cause live cache eviction, FIFO starvation, and uncancellable zombie work:** `renderSpec.progressiveDecoder` is `nullptr` (global `defaultProgressiveDecoder()`) and warped clips call global `audio::requestWarp()` (`WarpRenderCache` backed by `defaultDecodeCache()`). (a) `WarpRenderCache::work` is a single FIFO thread with no priority and **ignores per-job `control.stop`** — cancelling a background job (Stop #7) leaves its Warp render burning CPU/disk ahead of live playback Warp tasks; (b) `admitSpace`/`evict` evicts unpinned live clips or hits `limits_.maxBytes` (`progressive_decode.cpp:349-350`), failing live opens with `DecodeProblem::NoSpace`. | `src/adi/engine/session.hpp:108`, `src/adi/engine/clip_playback.cpp:852`, `src/adi/audio/warp.cpp:440, 483, 524, 542-575`, `src/adi/audio/progressive_decode.cpp:114-188, 349-370`, `src/adi/audio/decode.cpp:566-627` | **Stop + Limit:** propagate per-job `stop_token` into `WarpTask` and separate/prioritize live vs background decode/warp queues + cap background render cache quota so it cannot evict or exhaust live `DecodeCache`. | Enqueue a slow warped clip via `renderWav`, immediately request `control.stop`, then enqueue a live `requestWarp` — observe the cancelled background warp still runs to completion first in `WarpRenderCache::work` and consumes `defaultDecodeCache()` quota. |
| 7 | **Project file lock, WAL growth/checkpoint starvation, and Windows `ProjectFileLease` conflicts:** `renderWavPrepared` keeps its read-only `Store` (and `ProjectFileLease::openShared`) open from `queue.cpp:471` until function exit (`:700`), long after `snapshot.commit()` (`:536`). (a) In synced/network folders (`DELETE` journal mode, `store.cpp:115, 425-428`), the pinned read transaction across `session.load` (`queue.cpp:491-536`) holds a `SHARED` lock that stalls live UI edits up to `busy_timeout = 5000 ms` (`:426`) or fails them with `SQLITE_BUSY`; (b) in WAL mode, a long pinned snapshot prevents `PRAGMA wal_checkpoint(TRUNCATE)` (`store.cpp:773`, `project_files.cpp:1454`), causing unbounded `-wal` growth; (c) holding `openShared` until `:700` blocks exclusive-lease ops on Windows (`openForHeadlessApply`, `discardUntouchedProject`, `finishUntitledSave`, `Save As` closing/folding old `Store`). | `src/adi/render/queue.cpp:471-536, 700`, `src/adi/store.cpp:115, 425-430, 596-611, 773`, `src/adi/project_files.cpp:503, 1375, 1454-1455` | **Stop + Limit:** release the read-only `Store` and `ProjectFileLease` immediately after `snapshot.commit()` (or render from a private backup copy), block/cancel across `Save As`/close, and cap pinned snapshot duration / WAL size. | Pause `renderWav` mid-render (after `queue.cpp:536`) and call `Store::openForHeadlessApply` or `discardUntouchedProject` on the project file (fails with `ExclusiveAccessRequired` / `false`); repeat in a `ADI_SYNC_PROJECTS=1` folder while holding `:491-536` and commit an edit on the live `Store` (`SQLITE_BUSY`). |
| 8 | **`TrackedRenderQueue` & `JobBook` silently bypass Stops #3, #5, #6, #7, and `stopAgentJobs`:** (a) `TrackedRenderQueue::enqueue` hardcodes `JobRevisionPolicy::CheckAtStartOnly` and settles via `workerFinished`, bypassing `JobBook::complete`'s `StableUntilCompletion` staleness guard (Stop #3); (b) `render_jobs.cpp:54-57` overwrites every render error with literal `"render failed"`, stripping plug-in names (Stop #5) and real-time-only track reasons (Stop #6); (c) `ownership` defaults to `JobOwnership::Ordinary`, escaping `JobBook::stopAgentJobs()`; (d) `enqueue`/`run` mutate `queue_` and `members_` unsynchronized; (e) `JobBook` allows 128 unstarted `Pending` entries to permanently DoS all other jobs (`kCapacity` only evicts terminal entries), and has no shared app-wide heavy-job gate with Freeze/Bounce (`ProjectDocument::startTrackRender`, `project_document.cpp:1562`) or `collectAndExport` (`ui_main.cpp:3027`). | `src/adi/control/render_jobs.hpp:28`, `src/adi/control/render_jobs.cpp:18-69`, `src/adi/control/jobs.hpp:53`, `src/adi/control/jobs.cpp:101-140, 205-218, 275-294`, `src/adi/ui/project_document.cpp:1562-1665` | **Stop + Limit:** require `StableUntilCompletion` + `JobBook::complete` for proposals, preserve structured refusal reasons (plug-in/track names), unify one app-wide heavy-job gate across Export/Freeze/Bounce/TrackedRenderQueue, tag agent/foundry ownership, and cap per-owner `Pending` entries + TTL. | (1) Enqueue a failing job in `TrackedRenderQueue` whose `Result::error` names a plug-in -> `JobBook::get` returns `"render failed"`; (2) enqueue 128 `Pending` jobs for owner A -> owner B's `enqueue` returns `nullopt`; (3) start `freezeTrack` while a `render_` / `TrackedRenderQueue` job runs -> both run simultaneously (3 engines). |
| 9 | **Staleness checks miss external plug-in samples and cross-track graph dependencies:** Stop #3 fails if the staleness key is too narrow. `MediaVerification` explicitly excludes external third-party plug-in samples on disk (`queue.hpp:110`), and narrow `JobReadSet` keys like `stemReads` (`stem_jobs.cpp:27-28`, only `project` + `media:<id>`) miss edits to tempo, sidechains, sends/returns, group parents, master FX, or automation lanes — allowing a stale proposal to apply as fresh. | `src/adi/render/queue.hpp:110`, `src/adi/render/queue.cpp:233-281`, `src/adi/control/stem_jobs.cpp:14-32, 49-55` | **Stop:** staleness key for any rendered proposal must cover the full project journal head (or full graph dependency closure: tempo, routing, sends/returns, sidechains, ancestors, devices) and flag plug-ins with unverified external samples. | Start a proposal render of Track 1 (fed by a sidechain or return on Track 2), edit Track 2's gain/tempo while it runs, then check whether a narrow `JobReadSet` (track/media only) passes `JobBook::complete` and applies stale audio. |
| 10 | **Unbounded staging disk usage, orphaned temp stages, and uncollected proposal files:** `queue.cpp:114` enforces no upper bound on `endSample - beginSample`; `NormalizationCapture` writes uncompressed `float64` (`capture.f64`, 8 B/sample/ch) beside `render.wav` onto the output volume with no free-space check — capable of filling the disk and breaking live `AudioInputRecorder::writers` on the same volume. Crashes or `StageCleanupFailure` leak `.adi-render-*` directories, and multiple auditionable proposals accumulate disk/RAM without cleanup on project close/switch. | `src/adi/render/queue.cpp:114, 152-169, 381-391, 572-580` | **Limit:** cap max render duration/bytes per background job, enforce minimum free-disk headroom before/during write, bound retained proposal count/bytes, and sweep orphaned `.adi-render-*` / proposal stages on close/startup. | Submit a background `render::Job` with `endSample = 48000LL * 3600 * 24` and `NormalizeMode::Peak` on a small temp filesystem / mocked disk-full; observe `validate()` accepts it (`queue.cpp:114`) and `NormalizationCapture` fills disk until I/O failure. |
| 11 | **Offline-quality mismatch on auditioning & unblocked overlap with live recording:** `renderWavPrepared` hardcodes `renderSpec.exporting = true` (`queue.cpp:503`) and default `SessionSpec` (`delayCompensation = true`, `precision = Float32`), switching Mix EQ/Limiter/Clip to offline quality banks (`mix_function_host.cpp:522, 527`, `mix/clip/Core.cpp:13-16`) that can differ in phase/character from the playing song the user is auditioning the proposal against. Also, unlike `startTrackRender` (`project_document.cpp:1569`), background renders are not stopped while live audio/MIDI recording (`recording()` / `landingTake()`) is active, risking disk I/O contention during a live take. | `src/adi/render/queue.cpp:501-504`, `src/adi/engine/session.hpp:100, 105`, `src/adi/mix/clip/Core.cpp:13-16`, `src/juce/mix_function_host.cpp:522, 527`, `src/juce/ui_main.cpp:745-855` (vs `src/adi/ui/project_document.cpp:1569`) | **Stop:** pause/refuse background renders while live recording or take landing is active, and copy live `delayCompensation`/`precision` (and explicit preview vs offline quality intent) into background jobs. | Turn `delayCompensation` off on `ProjectDocument` (or start `startRecording`), launch a background render job; observe `renderWav` runs with `delayCompensation = true` and runs concurrently with active `AudioInputRecorder` disk writes. |
| 12 | **`HostDispatch` teardown deadlock & `Save As` path invalidation on running background jobs:** `HostDispatch::invoke` (`host_dispatch.hpp:35`) blocks forever in `done.get()` if the owner stops servicing without calling `wait()` (including `~Session`'s `onHost([value]{ delete value; })` after cancellation at `queue.cpp:477-479`). And `Save As` (`ui_main.cpp:2837-2910`) is not guarded by `confirmExportInterruption`, so switching/unlinking an Untitled project while a background job runs leaves the job pointing at a closed/deleted path. | `src/adi/render/host_dispatch.hpp:18-55`, `src/adi/render/queue.cpp:477-480`, `src/juce/ui_main.cpp:2837-2910` | **Stop:** register every background render worker with the document/app lifecycle so project switch, untitled `Save As`, and shutdown always cancel + drain via `HostDispatch::wait` before joining. | Start a worker calling `HostDispatch::invoke` on `~Session`, cancel it, and let the owner thread join the worker *without* calling `HostDispatch::wait` -> immediate deadlock in `done.get()`. |

---

## 2026-11-28 — Review (no fix): `SC-479` (`docs/SANITY-CHECK.md:682`, exporting while the song plays) on `origin/main` (`6836cf1b`)

**Scope read (no code changed):** `src/adi/render/queue.cpp`, `src/adi/render/queue.hpp`, `src/adi/render/private_copy.hpp`, `src/adi/render/host_dispatch.hpp`, `src/juce/ui_main.cpp:741-972` (plus `1350-1391`, `1542-1605`, `1763-1795`, `2173`, `2837-2910`, `3027-3053`), `src/adi/ui/export_choices.hpp`, `src/juce/ui_export.cpp`, `src/adi/engine/session.cpp`, `src/adi/engine/session.hpp`, `src/adi/engine/plan.cpp`, `src/adi/engine/clip_playback.cpp`, `src/juce/juce_device_loader.cpp`, `src/juce/vst3_host.cpp`, `src/juce/clap_host.cpp`, `src/juce/builtin_host.cpp`, `src/juce/device_host.cpp`, `src/juce/device_bridge.hpp`, `src/adi/store.cpp`, `src/adi/ui/project_document.cpp`, `src/adi/render/freeze_capture.cpp`.

### How the render `Session` makes its plug-ins
- `startRender` (`src/juce/ui_main.cpp:856-936`) captures `made = loader_.fn()` (`:893`), which binds `this` to `AdiApp`'s single `JuceDeviceLoader` (`src/juce/juce_device_loader.cpp:403-405`), sharing `Vst3Host::formats_` (`vst3_host.cpp:156`), `ClapHost::libs_` (`clap_host.cpp:2023-2031`), and the validated catalogues (`known_`, `clapCatalogue_`) with the live `Session`.
- On worker thread `render_` (`ui_main.cpp:892`), `renderWavPrepared` (`src/adi/render/queue.cpp:473-508`) marshals `new engine::Session`, `session.load(*store, std::move(loader), renderSpec)`, per-block `session.tick(elapsed)` (`:626-630`), and `delete value` (`:477-479`) synchronously onto the JUCE message thread via `render::HostDispatch::invoke` (`src/adi/render/host_dispatch.hpp:18-36`) + `juce::MessageManager::callAsync` (`ui_main.cpp:872-876`).
- Inside `Session::load` (`src/adi/engine/session.cpp:1908-1913`), `resolveOne` (`:555-634`) instantiates a fresh `DeviceInstance` for every non-parked device row via `loader_(rq, err)` (`:611`), calls `inst->setOffline(true)` (`:621`), and calls `restoreState` (`:622`, `:514-553`). For built-in `Sampler`/`OneShot` (`src/juce/builtin_host.cpp:112-114, 227-239`), every sample slot CBOR blob is decoded into a brand-new `PdSampleBuffer`. For VST3/CLAP, `Vst3Host::makeDevice` (`vst3_host.cpp:211-225`) and `ClapHost::makeDevice` (`clap_host.cpp:2077-2112`) instantiate a second plug-in instance from the shared module/factory; if instantiation fails they return a `MissingDevice`, which `JuceDeviceLoader::makeVst3`/`makeClap` (`juce_device_loader.cpp:580-585, 661-664`) convert to `nullptr`, causing `Session::resolveOne` (`session.cpp:615-619`) to substitute a bypassed `MissingDevice` placeholder (`++stats_.placeholders`).

### Verdict on the five unproved points in `SC-479`

| # | Unproved point (`SC-479`) | Verdict | File and line evidence (`origin/main` `6836cf1b`) | Smallest test |
|---|---|---|---|---|
| 1 | **An edit made during the export does not reach the file** | **Makes it unsafe** | Every live edit commits immediately to the `.adi` SQLite file (`src/adi/store.cpp:379`, `src/adi/ui/project_document.cpp:1747`, `src/juce/ui_main.cpp:1588`). `startRender` (`ui_main.cpp:892-899`) spawns `render_` without pinning a DB snapshot or taking a `SQLite::Backup` (contrast `src/adi/render/freeze_capture.cpp:64-71, 158`; `src/adi/render/private_copy.hpp` is unused by `queue.cpp`). Two concrete leak windows: **(a) Startup race:** `renderWavPrepared` only opens SQLite at `queue.cpp:471` and pins its `DEFERRED` transaction on the first `SELECT` at `queue.cpp:491-497`; any edit between `ui_main.cpp:853` and `queue.cpp:497` enters the export (and a tempo edit desynchronizes `job.beginSample`/`endSample` precomputed from `*current->tempo` at `ui_main.cpp:853` / `export_choices.hpp:163-164` against the DB tempo loaded at `queue.cpp:506`). **(b) Multi-track batch export (`All Individual Tracks` / `Selected Tracks Only`):** `exportJobs` (`export_choices.hpp:180-197`) emits one `Job` per track; `Queue::run` (`queue.cpp:904-941`) runs `renderWav` sequentially and each job opens a fresh transaction (`queue.cpp:489-491`: *"sampled when this job starts, never when it is queued"*), so an edit made during Track 1 directly alters (or deletes, failing at `:520`) Tracks 2..N. *(Once `queue.cpp:497` runs for a single job, SQLite reads stay on that WAL revision until `snapshot.commit()` at `:536`; external audio-clip files are BLAKE3-verified at start/publication in `queue.cpp:233-281, 419, 552` rather than privately copied, while external third-party plug-in samples are explicitly outside verification per `queue.hpp:110`.)* | In `tests/test_render_queue.cpp`: 2-track project with distinct tones on Track 1 and Track 2; enqueue both jobs and run `Queue::run` with a `wavProgress` callback that commits a live op muting/changing Track 2 once Job 1 reports progress > 0; assert Job 2's WAV matches pre-export Track 2 and both jobs report identical `snapshot->journalHead` (fails today). Add a second check pausing a single-job worker before `queue.cpp:491` while committing an edit to expose the startup race. |
| 2 | **Playback does not crackle while a heavy song exports** | **Does not decide it** *(with concrete structural hazards)* | Separate `Session` (`queue.cpp:482`) and separate worker thread (`ui_main.cpp:892`), pure-C++ built-ins with `thread_local` sample bridge (`builtin_host.cpp:33-38`, `pd_builtins/sample_bridge.hpp:11`), `synchronousClipReads = true` (`queue.cpp:504`, skipping `ClipPlayback` workers at `clip_playback.cpp:978`), and no `setParallelRendering` on the render session avoid ADI-owned audio-thread lock sharing with `DeviceBridge::audioDeviceIOCallbackWithContext` (`src/juce/device_bridge.hpp:99-104`). However, nothing in the code bounds CPU, memory, or message-thread contention: **(a)** `render_` runs at default OS priority (`ui_main.cpp:892`) in a tight unthrottled loop (`queue.cpp:638-672`), competing with live audio/parallel `RenderWorkers` (`session.cpp:2738-2749`) plus any third-party plug-in internal thread pools; **(b)** `session.load` runs synchronously in one unyielding `onHost` call (`queue.cpp:505-508`, `session.cpp:1908-1913` — unlike staged `beginLoad`/`loadNextDevice` at `:1915, 2006`), freezing the UI message thread for the full load/sample-decode time of all plug-ins (and N times for N-track batches); **(c)** `service()` (`queue.cpp:623-636, 639`) makes a synchronous `callAsync` message-thread round-trip (`ui_main.cpp:872-876`) on **every** 512-frame block (`session.hpp:98`: ~94/s of song at 48 kHz) running `session.tick` (`session.cpp:2713-2728`) -> `DeviceHost::tick` (`device_host.cpp:161-198`); **(d)** `renderSpec.progressiveDecoder == nullptr` (`session.hpp:108`) and `audio::requestWarp` (`clip_playback.cpp:852`) share process-wide mutexed worker pools (`progressive_decode.cpp:114-168`, `warp.cpp:440, 561, 566`); **(e)** shared VST3/CLAP binaries (`vst3_host.cpp:156`, `clap_host.cpp:2023-2031`) and 2× sampler RAM can trigger third-party DLL locks or OS paging on the live audio thread. | Stress harness driving a live `Session` (built-in Samplers/FX or a heavy VST3/CLAP at ~50-60% callback budget) via `DeviceBridge`/driver while running `startRender` (single, batch, and rate-changed with warped clips); record max audio callback duration vs buffer period, `ClipPlayback::underrunSamples()`, driver xruns, and max message-thread stall during `session.load` / `service()`. Fail on any callback deadline miss, underrun, or UI stall over budget. |
| 3 | **A plug-in loaded a second time for the export (memory twice for a sampler, a plug-in that allows one instance) is handled or refused with its name** | **Makes it unsafe** | **(a) Single-instance / failed second load is silently bypassed instead of refused:** When a VST3 or CLAP refuses a second instance, `Vst3Host::makeDevice` (`vst3_host.cpp:217-223`) / `ClapHost::makeDevice` (`clap_host.cpp:2097-2104`) return `MissingDevice`, `JuceDeviceLoader::makeVst3`/`makeClap` (`juce_device_loader.cpp:580-585, 661-664`) return `nullptr` with `err`, and `Session::resolveOne` (`session.cpp:615-619, 629`) turns it into a bypassed placeholder and increments `stats_.placeholders`. Then `queue.cpp:509-514` checks `session.stats().skipped || !blockingProblems.empty()` where `session.exportBlockingProblems()` (`session.cpp:1558-1560`) calls `collectProblems(/*includeUnavailable=*/false)` — which **skips** placeholder devices (`if (includeUnavailable)` at `session.cpp:1573-1578`)! And `queue.cpp:510` never checks `session.stats().placeholders`. Result: the export **succeeds** (`JobState::Completed`) with the effect silently bypassed or the instrument silently missing, naming nothing. *(Only `loadState` refusal at `session.cpp:539-542` enters `sessionProblems_` and blocks export; `std::bad_alloc` during load bubbles out of `session.cpp:2018-2021` as bare `"std::bad_alloc"` without the plug-in's name.)* **(b) Double memory / no fallback:** No memory-fit check, no sample-buffer sharing (`builtin_host.cpp:112-113, 228-239` decodes full copies of every up-to-40 MB sample slot; VST3/CLAP reload all samples), and no fallback to stopping playback and exporting on the live `Session`. | In `tests/test_render_queue.cpp`: project with one device and a `DeviceLoader` that succeeds on call 1 (live) and returns `nullptr` + `err = "single instance only"` on call 2 (export); run `renderWav` and assert `result.state == JobState::Failed` and `result.error` contains the device name and reason (fails today: returns `Completed`). Separately, measure peak RSS (`ru_maxrss`/`VmPeak`) and `session.load` wall time when exporting a project loaded with large `Sampler` blobs while live holds copy 1. |
| 4 | **What can only be rendered in real time (hardware MIDI outputs, an external instrument) is refused with its reason, not exported silent** | **Makes it unsafe** | **Silently exported as silence.** **(a) Hardware MIDI outputs (`SC-404`):** `Session::prepareMidiHardware` (`session.cpp:1167-1200`, called in `rebuild()` at `:1523`) builds `MidiHardwareNode`s without adding any problem to `sessionProblems_`; `planGraph` (`src/adi/engine/plan.cpp:145-147`) skips `hw_in`/`hw_out` routes without error; during offline render `Session::RenderBlock::process` (`session.cpp:3234-3237`) sets `midiSink = nullptr` and `MidiHardwareNode::process` (`session.cpp:841-842`) returns early when `io.exporting`, dropping all MIDI events silently. **(b) External audio inputs / live monitoring / external instruments:** No dedicated External Instrument built-in exists (`src/adi/builtin_catalog.cpp:15-40`); external hardware setups rely on hardware MIDI out plus an audio track with `monitorMode == 1` ("In") or armed `2` ("Auto") / `hw_in` routing. `Session::prepareInputMonitors` (`session.cpp:981-982`) returns immediately when `exporting` without logging a problem, `plan.cpp:145-147` ignores `hw_in`/`hw_out`, and `queue.cpp:649-651` passes `AudioIo` with `in = nullptr, numIn = 0`. Neither `exportRefusals` (`export_choices.hpp:86-97`) nor `exportBlockingProblems()` (`session.cpp:1558-1592`) flags any of these; `renderWav` returns `JobState::Completed` with silence. | In `tests/test_render_queue.cpp`: (1) MIDI track with a clip and an enabled `hw_out` CBOR `midiOutput` routing row (`src/adi/midi_output_route.hpp:15-17`); (2) audio track with `monitor_mode = 1` and an external `input_ref` (or `hw_in` route). Run `renderWav` on Main and assert `JobState::Failed` with a reason naming the hardware MIDI output / external input track (both return `Completed` with silent audio today). |
| 5 | **A second export asked while one runs** | **Makes it safe** *(for the Export Audio/Video UI path; cross-render gap below)* | Through `ExportAudio` (`ui_main.cpp:745-754`): while `render_.joinable()` is true, `exportWindow_` remains alive (OS close hides rather than destroys a `DialogWindow::LaunchOptions::create()` window) and `openExport` brings it to front (`:748-751`). `startRender` calls `exportPage_->showProgress(0)` synchronously (`:859-860`), setting `rendering_ = true` and disabling `exportButton` (`src/juce/ui_export.cpp:103, 168-175`). `chooseExportFile` re-checks `if (chooser_ || render_.joinable() || !document_) return;` (`ui_main.cpp:796`), and `startRender` sets `render_` joinable before the async `chooser_.reset()` runs (`:810-813, 853, 892`). Underneath, `Queue::run` (`queue.cpp:881`) throws `std::logic_error` on re-entry and `HostDispatch::invoke` (`host_dispatch.hpp:27`) throws on concurrent callers. **Remaining gaps:** `startRender` itself (`ui_main.cpp:856, 892`) has no `if (render_.joinable())` guard (a future direct caller would hit `std::terminate()` on thread reassignment), `ExportPage` controls stay editable while `rendering_ == true` (`ui_export.cpp:170-175`), and **Freeze/Bounce (`ProjectDocument::startTrackRender`, `src/adi/ui/project_document.cpp:1562-1665`) is NOT mutually excluded with `render_`** — a user can run Export and Freeze/Bounce concurrently, loading a **third** engine/plug-in set and mutating `frozen_renders` mid-batch. | UI test starting `startRender` with a gated `DeviceLoader`: (1) call `openExport` -> verify same `exportWindow_` stays fronted and `exportButton.isEnabled() == false`; (2) call `chooseExportFile` -> verify `chooser_ == nullptr` and single render finishes cleanly; (3) call `document_->freezeTrack(...)` while `render_` runs to verify/catch concurrent offline-engine overlap. Unit test in `test_render_queue.cpp`: re-enter `Queue::run` from `wavProgress` and assert `std::logic_error`. |

### Additional issues in the render path that can harm live playback or the exported file

| File and line | Harm to live playback or exported file |
|---|---|
| `src/juce/ui_main.cpp:838`, `src/adi/ui/project_document.cpp:1272-1274, 1294-1339` | **`capturePluginState()` touches the live engine at export start AND silently exports stale plug-in state on capture failure:** `chooseExportFile` calls `capturePluginState()` (`bestEffort = true` -> `Policy::UseStoredOnCaptureFailure` at `project_document.cpp:1273, 1309`), unlike Freeze/Bounce which calls `requirePluginState()` (`project_document.cpp:1570`). If a live plug-in fails state capture, export still runs on **stale** stored state with only a warning. Simultaneously, `capturePluginState` ends active live mixer drags (`:1294`), closes active automation writes (`:1300`), calls `saveState()` on every live plug-in while it plays (risking an audio-thread dropout if a third-party plug-in locks in `getState`), writes journal ops, and calls `synchronise()` (`:1315`) on the playing `Session`. |
| `src/adi/ui/export_choices.hpp:180-197`, `src/adi/render/queue.cpp:471-508, 651, 904-941` | **N-track batch export multiplies every cost by N:** Exporting `All Individual Tracks` or `Selected Tracks Only` creates N `Job`s; `Queue::run` instantiates and destroys **all** plug-ins in the entire song synchronously on the UI message thread N times and renders the entire song graph N times, multiplying UI freezes, live-playback CPU contention, and cross-track edit skew. |
| `src/adi/ui/export_choices.hpp:151-179`, `src/adi/engine/session.hpp:100, 105`, `src/juce/ui_main.cpp:853, 2173, 3439` | **Export ignores live `Delay Compensation` (and `Processing Precision`) settings:** `exportJob` leaves `job.session.delayCompensation = true` and `job.session.precision = Precision::Float32` instead of copying the active settings (`commands_->delayCompensation()`), so exporting when Delay Compensation is turned off produces a different mix/timing than live playback. |
| `src/juce/ui_main.cpp:893` vs `1382-1387, 1744-1747` | **Held-off crashing plug-ins are loaded unguarded during export:** Opening a project wraps `loader_.fn()` with `holdingOff(..., holdOff, guard)` and `ScopedLoadingMarker`; `startRender` passes raw `loader_.fn()`. Exporting a recovered project attempts to instantiate a held-off crashing plug-in in-process on the message thread, crashing the live DAW. |
| `src/juce/ui_main.cpp:844-848`, `src/adi/ui/export_choices.hpp:177` | **Existing target file is trashed before rendering starts:** Instead of using `queue.cpp:328-350, 427-450`'s verified atomic `Collision::Replace`, `chooseExportFile` calls `file.moveToTrash()` before `startRender` and passes `Collision::Fail`. If the export fails or is cancelled, the user's previous exported file is already gone from the folder. |
| `src/juce/ui_main.cpp:2837-2910` (vs `1352, 1597, 2399`), `src/adi/store.cpp:363-364, 699-700` | **`Save As` / First Save is not guarded by `confirmExportInterruption`:** Switching `Store` to a new file closes the old `Store` (`wal_checkpoint(TRUNCATE)`, `journal_mode = DELETE`, and deletes an Untitled file via `finishUntitledSave()`). During a multi-track export (or before `queue.cpp:471`), later jobs still open the old `job.project` path (failing on a deleted Untitled file, or holding a shared `ProjectFileLease` on Windows that blocks cleanup). |
| `src/adi/store.cpp:115, 374-381`, `src/adi/render/queue.cpp:491-536` | **Synced/network project folders use `DELETE` journal mode:** While `renderWavPrepared` holds its `SQLite::Transaction` across the entire `session.load` (`queue.cpp:491-536`), SQLite holds a `SHARED` lock in `DELETE` mode; any concurrent writer (e.g., nested message loop or external process) stalls up to `busy_timeout = 5000 ms` (`store.cpp:375`) or fails with `SQLITE_BUSY`. |
| `src/juce/ui_main.cpp:745-855` (vs `src/adi/ui/project_document.cpp:1569`) | **No refusal while live audio/MIDI recording or landing is active:** Unlike `startTrackRender` (`project_document.cpp:1569`), `openExport`/`chooseExportFile` never checks `document_->recording()`, allowing an export (and `capturePluginState`, `project_document.cpp:1298`) to fire mid-take. |
| `src/juce/ui_main.cpp:808-854, 1542-1587, 1779-1790` | **Chooser/shutdown lifecycle gaps:** (a) `chooseExportFile`'s `launchAsync` callback does not check `installGeneration_` (unlike `:1246, 2884`) and `install()` does not reset `chooser_`, so switching projects while the save dialog is open exports the new project with the old project's track IDs/range; (b) `startRender` (`:892`) has no `try/catch` around `std::thread` construction (unlike `collectAndExport` at `:3042-3050`), leaving `ExportPage` stuck disabled on `std::system_error`; (c) `shutdown()` (`:1542-1587`) calls `stopRender()` but omits `closeExport()`/`exportWindow_.reset()`, leaving an open `exportWindow_` to be destroyed after JUCE shutdown. |
| `src/juce/clap_host.cpp:2110, 1078-1084`, `src/juce/vst3_host.cpp:156, 781`, `src/juce/juce_device_loader.cpp:526-544, 623-643` | **Double activation & synchronous hint probes on the message thread:** `ClapHost::makeDevice` calls `dev->prepare(...)` in realtime mode before `Session::resolveOne` calls `setOffline(true)` (`session.cpp:621`), forcing every exported CLAP plug-in through a second deactivate+activate cycle on the message thread (`vst3_host.cpp:156, 781` similarly instantiates before `setNonRealtime(true)`). Also, any plug-in missing from the in-memory catalogue with an installed `pathHint` triggers a synchronous scanner probe (`vst3_.scanFile` / `scanner->probe`) inside `onHost` on the message thread during live playback. |

---

## 2026-11-27 — Pre-landing review: `origin/basics/integrate-2` (`b75d2277f`) vs `origin/basics/integrate-1` (`33d91d39c`)

Scope: `33d91d39c..b75d2277f` (Browser + preview player, Safety backups/recovery, Routing; all 22 findings verified at exact `b75d2277f` lines).

| File and line | What is wrong | How sure | Fix |
|---|---|---|---|
| `adi_daw/src/juce/ui_main.cpp:2405-2407` (with `429-443`, `1150-1155`, `1324-1336`, `2315`) | Hardware MIDI outputs (`SC-404`) are silent on the first project opened at launch: `install()` -> `attachAudio()` runs before `startAfterFirstOpen()` constructs `midiPorts_`, so `LiveMidiProcessor` receives `midiPorts_ ? &midiOutputFeed_ : nullptr` == `nullptr` and never passes `rendered.midiHardware` until another project opens or history reloads. | High | Pass `smokeOutput_ == juce::File{} ? &midiOutputFeed_ : nullptr` at `ui_main.cpp:2407`. |
| `adi_daw/src/juce/ui_main.cpp:429-468` (with `2012`) | Hardware MIDI input ports (`SC-276`) are missing from Mixer `MIDI From` (and routed tracks show `"Unavailable"`) on the first project opened at launch: `install()` runs `refreshMidiInputPorts(*root)` while `midiPorts_` is null, and `startAfterFirstOpen()` constructs `MidiPortHost` (whose ctor calls `refresh()` before `onChange` is bound) without calling `refreshMidiInputPorts(*root_)`. | High | At `ui_main.cpp:468` (end of `if (smokeOutput_ == juce::File{})` in `startAfterFirstOpen()`), call `if (root_) { refreshMidiInputPorts(*root_); root_->mark(DirtySet::Content); }`. |
| `adi_daw/src/adi/engine/cue_monitor.cpp:328-336, 389-407` | Unavailable physical Main Out (`io.packedOutputPair(firstMainOutputChannel) == -1`) leaves `mainOut = 0` without zeroing packed `io.out[0..1]`/`io.out64[0..1]`, leaking the Main mix onto unrelated physical outputs (including Cue Out when Cue sits on packed `0..1`) and adding reference audio to packed `0..1`. | High | When `packedMain < 0`, zero packed channels `0` and `1` of `io.out` and `io.out64` and set `mainOut = -1`; guard lines `392` and `399` with `if (mainOut >= 0)` and line `404` with `mainOut >= 0 && ...`. |
| `adi_daw/src/adi/engine/sample_preview.cpp:406-414` (with `353-360`, `cue_monitor.cpp:340-345`) | Audio-thread discontinuity (click/pop) in the new preview player on `stop()`, retrigger, and non-zero seek: `stop()` drops `requested` to `0` so `mix()` stops immediately from a non-zero sample, and retrigger/seek resets `state.offset = 0.` with no fade-out/fade-in ramp. | High | Track audio-thread-only `lastLeft`/`lastRight` with a short (~3–5 ms) fade-out on `stop()`/revision switch (keeping `active()` true until fade completes) and a short fade-in on non-zero seek starts. |
| `adi_daw/src/adi/engine/session.cpp:1107-1114, 1134-1143, 1199-1202` | Hardware MIDI output (`SC-404`) silently drops all clip and live MIDI when an audio FX (`EventFlow::Stop`) precedes it on a MIDI track with no instrument: `graphTrackChain` inserts `MidiHardwareNode` only before `EventFlow::Consume` (so it lands after the audio FX), `firstMidiEffect` checks `!= Consume`, and `eventPathFor` breaks on `EventFlow::Stop`. | High | In `graphTrackChain` (`:1111`), insert before `node->eventFlow() != EventFlow::Through`; in `firstMidiEffect` (`:1201`), check `== EventFlow::Through`; in `eventPathFor` (`:1135`), emit `output` before breaking on `!= EventFlow::Through`. |
| `adi_daw/src/adi/engine/session.cpp:834-841`, `adi_daw/src/adi/engine/mixer.cpp:132-141` | Hardware MIDI mute automation is evaluated only at `io.blockOffset` (`strip_.midiAudible(io)`), missing mid-block mute/unmute transitions across blocks up to 4096 frames (~85 ms at 48 kHz), transmitting post-mute events and delaying `kMidiHardwareRelease`. | High | Evaluate `strip_.midiAudibleAt(io, event.frame)` per event in `MidiHardwareNode::process` (emitting `kMidiHardwareRelease` on audible->muted transitions and checking end-of-block state when `io.events` is empty), or split `MidiHardwareNode` on mute-lane boundaries. |
| `adi_daw/src/adi/engine/audio_recording.cpp:124-126` | Windows open-handle deletion failure: `AudioRecordingResult::discard()` calls `fs::remove_all(files_->directory, removalError)` while `files_->recordingOwner` still holds an open Win32 `HANDLE` on `owner.lock`, causing `RemoveDirectoryW` to fail with `ERROR_DIR_NOT_EMPTY` and skipping `recordingOwner.reset()`/`forgetLaunchTake()` (breaks `test_recording_commands.cpp:1540,1559`). | High | After removing `start.json` (and `take.json`), call `files_->recordingOwner.reset()` before `fs::remove_all(files_->directory, removalError)`. |
| `adi_daw/src/juce/ui_main.cpp:1040-1041` | Windows sharing violation + UTF-8 path bug in `pollProjectBackups()`: `ProjectFileLease::openExclusive` holds an exclusive Win32 `LockFileEx` handle across `juce::File(...).moveToTrash()` (`SHFileOperationW`), failing to recycle obsolete backups on Windows; also constructs `juce::String(media::pathUtf8(...))` without `fromUTF8`, corrupting/asserting on non-ASCII paths. | High | Close/release `lease` before `moveToTrash()` on `_WIN32` and construct the `juce::File` via `juce::String::fromUTF8(media::pathUtf8(obsolete.path).c_str())`. |
| `adi_daw/src/juce/ui_main.cpp:401` | Startup recovery discards valid takes on macOS (`/private/var` vs `/var`) and Windows 8.3 paths: compares `juce::File(juce::String(take.sourceProject)) != project` lexically without symlink/alias resolution (and without `juce::String::fromUTF8`). | High | Compare with `std::filesystem::equivalent(media::pathFromUtf8(take.sourceProject), pathFromUtf8(project.getFullPathName().toStdString()), ec)` (and use `fromUTF8` if falling back). |
| `adi_daw/src/adi/project_files.cpp:792-795` | `Store::restoreProjectBackup` checks `fs::canonical(backup.parent_path()) != folder / "Backup"`. On case-insensitive NTFS/APFS, an existing differently cased folder (e.g. `backup`) is written and listed by `writeProjectBackup`/`projectBackups`, but every restore is refused. | High | Check `fs::is_directory(fs::symlink_status(folder / "Backup"))` and compare `fs::canonical(backup.parent_path()) != fs::canonical(folder / "Backup")`. |
| `adi_daw/src/adi/engine/recording_recovery_plan.cpp:542, 557` | `findLaunchTakes()` calls `.filename().generic_string()` outside per-entry `try/catch`; on Windows with non-UTF-8 ACP, any unrelated entry with non-ACP characters throws `std::system_error` and aborts recovery discovery. | High | Use `media::pathUtf8(session.path().filename())` and `media::pathUtf8(registration.path().filename())` (and `media::pathUtf8(name)` at `:124`). |
| `adi_daw/tests/test_migrate.cpp:169` | `backupPath.parent_path() == p.parent_path()` fails on macOS (`/private/var/folders/...` from `sqlite3_db_filename` vs `/var/folders/...` from `TempDirectory`) and Windows 8.3 temp paths. | High | Replace `==` with `fs::equivalent(backupPath.parent_path(), p.parent_path())`. |
| `adi_daw/src/adi/ui/project_library.cpp:10-15`, `adi_daw/src/juce/ui_main.cpp:3175-3181` | Browser > Current Project (`SC-134`) stays stale after File > Collect All and Save: `Store::collectAllAndSave()` updates `media_files.rel_path` without advancing `OpJournal` sequence, so `ProjectLibrary::update()` returns the cached pre-collection snapshot. | High | Add `ProjectLibrary::invalidate()` (`snapshot_.reset()`) and call it + `root_->browser.setCurrentProjectSnapshot(projectLibrary_.update(document_->store()))` after `collectAllAndSave()` succeeds at `ui_main.cpp:3178`. |
| `adi_daw/src/juce/ui_browser.cpp:983-988` | `BrowserPanel::sortRows()` computes `scanNotice` without `!favoritesShown()`. In Favorites with a favorited plug-in (`pluginsShown() == true`), `refillFavorites()` does not prepend a scan-status row, so sorting during a scan pins real favorite row `0` at the top unsorted. | High | Guard `scanNotice` at `ui_browser.cpp:984` with `!favoritesShown() &&`. |
| `adi_daw/src/juce/ui_project_media.hpp:17-20` | Control changes header state and nothing changes on screen: `header.addColumn(...)` uses default sortable flags, so clicking any of the 4 Project Media column headers flips the sort arrow while `ProjectMediaPanel` does not override `sortOrderChanged(...)` and rows never reorder. | High | Pass `juce::TableHeaderComponent::notSortable` (or `visible \| resizable`) to all four `addColumn` calls, or implement `sortOrderChanged(...)` to sort `files_` and call `table_.updateContent(); table_.repaint();`. |
| `adi_daw/src/juce/ui_main.cpp:2444-2454` | File > Take Snapshot does not refresh an open Undo History window: `takeSnapshot` does not advance `view_.generation()`, so `AdiRootComponent::frame()` skips `undoHistory.refresh()` and the open Snapshots/Steps view shows nothing new on screen. | High | Inside `if (taken.ok)` at `ui_main.cpp:2445`, add `if (root_ && root_->undoHistory.isShowing()) root_->undoHistory.refresh();`. |
| `adi_daw/src/juce/ui_shell.cpp:1888-1891` (with `2102-2111`) | Toggling Settings > Display & Input > Show Info View On while Browser is collapsed does nothing on screen: `AppCommands::ToggleInfoView` (`:5752-5765`) expands a collapsed Browser, but `AdiRootComponent::frame()` (`:1888-1891`) only calls `resized()` without expanding Browser. | High | In `ui_shell.cpp:1888-1891`, when `infoShown_` becomes `true` and `state_.panels.find(Panel::Browser)->collapsed`, call `toggle(Panel::Browser)` before `resized()`. |
| `adi_daw/src/juce/ui_arrangement.cpp:1832-1834, 1706-1722` | Clicking `"Show Take Lanes"` (or Ctrl/Cmd+Alt+U) on a track with `takeLanes.empty()` changes nothing on screen yet inserts the track into `shownTakeLanes` and flips the menu to `"Hide Take Lanes"`. | High | Disable `"Show Take Lanes"` when `target->takeLanes.empty() && !geometry.shownTakeLanes.contains(track)` (`:1833`) and refuse with `root.say(...)` in `toggleTakeLanes` (`:1709`). |
| `adi_daw/src/adi/engine/cue_monitor.cpp:341, 353`, `adi_daw/src/adi/engine/live_midi_input.cpp:177-179` | Audio-thread `std::vector` checked iterators on `scene->voices` and `route.blockedRanges` (newly populated for `SC-404` hardware MIDI outputs) acquire MSVC's global `_Lockit(_LOCK_DEBUG)` mutex under `_ITERATOR_DEBUG_LEVEL == 2` (pre-existing lines on modified audio paths). | High | Iterate/binary-search via `.data()` / `.size()` or `std::span{vec.data(), vec.size()}`. |
| `adi_daw/src/adi/engine/sample_preview.cpp:291-295, 451-452` | Preview player issues: (a) `decodePlayback` spins at 500 Hz (`sleep_for(2ms)`) indefinitely holding file/AAC scratch handles open when Cue Out is unavailable or audio is stopped; (b) `mix()` uses unfiltered linear interpolation when downsampling (`chunk.rate > deviceRate`), aliasing above `deviceRate / 2`. | Medium | (a) Wait on `wake.wait_for(lock, request.stop, backoff, ...)` with capped backoff (2 ms -> 20–50 ms); (b) apply pre-allocated low-pass / windowed-sinc resampling when `chunk.rate > deviceRate`. |
| `adi_daw/src/juce/device_bridge.hpp:58-60, 81-85, 103` | Non-atomic `outputChannels_.enabled` is zeroed and populated bit-by-bit in `audioDeviceAboutToStart` concurrently with `physicalOutputChannels()` on the message thread during asynchronous CoreAudio/ASIO/JACK restarts. | Medium | Compute the mask locally and store/load via `std::atomic<std::uint64_t>` with `release`/`acquire`. |
| `adi_daw/src/adi/ui/library_query.cpp:112`, `adi_daw/src/juce/ui_browser.cpp:620, 719`, `adi_daw/src/adi/store.cpp:97-98`, `adi_daw/tests/test_migrate.cpp:172,363,373`, `adi_daw/tests/test_ui_shell.cpp:6036`, `adi_daw/src/juce/ui_browser.cpp:1247-1258`, `adi_daw/src/juce/ui_mixer.cpp:1068-1070`, plus missing direct headers | Portability & minor UI polish: (a) `std::unordered_map/set<std::filesystem::path>` relies on post-C++20 LWG 3657 `std::hash<path>` (fails on Apple Clang/libc++ < 16, GCC < 12, MSVC < 17.8); (b) `SMB2_SUPER_MAGIC`/`CIFS_SUPER_MAGIC` unguarded on older Linux kernel headers; (c) `.string()` passed to UTF-8 APIs in `test_migrate.cpp` and `test_ui_shell.cpp`; (d) double-clicking a listed `.mid` file in Browser silently does nothing (`ui_browser.cpp:1247-1258`); (e) `MixerStrip::onAudioInput` (`ui_mixer.cpp:1069`) blocks Resampling clicks when `externalAudioInputs` is unset; (f) missing direct standard headers in `test_library_query.cpp`, `ui_project_media.hpp`, `arrangement_geometry.hpp`, `starter_drums.hpp`, `library_query.hpp`, `ui_mixer.hpp`, `app_midi_ports.hpp`, `test_project_files.cpp`, `test_cue_monitor.cpp`. | Medium | Use an explicit `std::filesystem::hash_value` hasher; `#ifdef`-guard `SMB2_SUPER_MAGIC`/`CIFS_SUPER_MAGIC`; use `media::pathUtf8(...)`; report a status message or wire MIDI import on Browser `.mid` activation; gate only the channel sub-chooser on `externalAudioInputs`; add the missing `#include`s. |

---

## 2026-11-27 — Pre-landing review: `origin/basics/integrate-1` (`a7d02bcf`) vs `origin/main`

Scope: `11f50941f..a7d02bcfe` (all merge commits across the eight chains + integration commits; all 18 findings verified at exact `a7d02bcfe` lines and confirmed still present at current `origin/basics/integrate-1` `33d91d39c`).

| File and line | What is wrong | How sure | Fix |
|---|---|---|---|
| `adi_daw/src/juce/ui_shell.cmake:103`, `adi_daw/src/juce/smexoscope/widgets/WaveDisplay.cpp:31` | ODR / ABI mismatch in `-DNDEBUG` builds (`Release`/`RelWithDebInfo`, also on `main`): `adi_ui_shell_tests` defines `JUCE_LOG_ASSERTIONS=1` privately while `libadi_ui_shell.a` does not, making `sizeof(juce::Random)` 8 bytes in `WaveDisplay.cpp.o` and 16 bytes in `adi_ui_shell_tests`'s `juce_core.cpp.o`. Proven live ASan `stack-buffer-overflow` (1-byte write past `rng`) at `test_ui_shell.cpp:22167`. | High | Give `adi_ui_shell` and `adi_ui_shell_tests` identical `JUCE_LOG_ASSERTIONS` definitions (e.g., compile a separate test shell library with `JUCE_LOG_ASSERTIONS=1`, or remove `JUCE_LOG_ASSERTIONS=1` from non-Debug `adi_ui_shell_tests` and guard the `jassertfalse` probe accordingly). |
| `adi_daw/src/adi/audio/aiff_file.cpp:46,92` (and `adi_daw/src/adi/ui/export_preferences.hpp:82,96-99`) | `out.write(..., bytes)` passes `unsigned` to `std::streamsize` (32-bit signed on ILP32 `i386` -> `-Werror=sign-conversion`, breaks CI's `abi-ilp32` job). Also `aiff_file.cpp:92` uses `std::ofstream` without `#include <fstream>`, and `export_preferences.hpp` omits direct `<array>`, `<filesystem>`, `<optional>`, `<string>`. | High | Cast `static_cast<std::streamsize>(bytes)` at `aiff_file.cpp:46`, add `#include <fstream>` to `aiff_file.cpp`, and add the four direct standard headers to `export_preferences.hpp`. |
| `adi_daw/src/adi/project_files.cpp:120-124,577-582`, `adi_daw/tests/test_ui_document.cpp:4675-4686` | Windows 8.3 short-path / NTFS-case mismatch: compares raw `media::projectFolder(*this)` (`GetFullPathNameW`, keeps `RUNNER~1` on `windows-latest`) against `fs::canonical`/`fs::weakly_canonical` (`GetFinalPathNameByHandleW`, expands to `runneradmin`). Causes `UntitledMedia::relocate()` (`:124`) to silently skip all local media, `Store::writeFileCopy` (`:578`) to bypass the temporary-folder refusal, and `test_ui_document.cpp:4686` (`firstSaveMovesProject`) to resolve `existingAudio` back into `staging` and overwrite `originalAudio`. | High | Canonicalize `sourceFolder` (`const auto canonicalSource = fs::weakly_canonical(sourceFolder)`) for containment/equality at `project_files.cpp:578-581`; compare `resolved` against `(fs::weakly_canonical(oldFolder) / relative).lexically_normal()` at `project_files.cpp:123-124`; use `fs::weakly_canonical(originalAudio).lexically_relative(fs::canonical(staging))` at `test_ui_document.cpp:4675`. |
| `adi_daw/src/adi/engine/session.cpp:1892` | Merge collision (`d195e2d7a` MIDI × `ed0f2aa18` speed): checks raw `track.recordArmed` instead of `recordArmed(track)`. Moving a MIDI clip on or onto a selection-armed Auto-monitored MIDI track takes the fast path and skips `rebuild()`, leaving stale `midiInputRoutes[*].blockedRanges`. | High | Replace `track.recordArmed` with `recordArmed(track)` at `session.cpp:1892`. |
| `adi_daw/src/adi/ui/settings_availability.hpp:27-28,42-43` | Merge collision (`8948b7c05` project × `9893e49a3` recording / tracks): actively consumed keys `"devices.freezeTailSeconds"` (`ui_main.cpp:1348,2723`) and `"files.recordFolder"` (`ui_main.cpp:1663`) are missing from `readers[]`, so Settings dims/disables both controls and omits them from Reset. | High | Insert `"devices.freezeTailSeconds"` (after `"cache.minFreeSpaceMb"`) and `"files.recordFolder"` (between `"files.projectsFolder"` and `"files.renderFolder"`) in sorted order in `readers[]`. |
| `adi_daw/src/adi/ui/project_document.cpp:1129-1150` | Merge collision (`c7a592439` automation × `8948b7c05` project): `capturePluginStateImpl` closes only `mixerDrag_`, not active `parameterWrites_` or `nativeWrites_`, before `snapshotAll`/`snapshotDeviceState(..., FinishOpen)`. An active `nativeWrites_` pass triggers `param_ops.cpp:1800-1804` `Error::Busy` (failing Save/Export/Quit while severing the pass); an active `parameterWrites_` pass commits a stray static `device.setParam` Undo step beneath the pending automation write. | High | Before `snapshotAll` (`!deviceId`), close active `mixerWrites_`/`parameterWrites_`/`nativeWrites_` via `closeAutomationWrites()` and fail if any remain open. For targeted `*deviceId`, flush matching `parameterWrites_` and `nativeWrites_` entries before `snapshotDeviceState`. |
| `adi_daw/src/juce/ui_arrangement.cpp:1867-1877` | Merge collision (`c7a592439` automation × existing range menu): `contextMenuItems()` appends `AppCommands::DeleteTrack` (`"Delete Automation Range"`) in `else if (canvas.hasAutomationSelection())` and again at lines `1876-1877` (`sel.clip == 0 && sel.start != sel.end`), showing `"Delete Automation Range"` twice in the lane context menu. | High | Guard line `1876` with `!canvas.hasAutomationSelection() &&`. |
| `adi_daw/src/juce/ui_arrangement.cpp:2383-2388` | Merge collision (`379b5d8b2` edit `SC-174` × track clipboard): `TrackHeaderList::mouseDown()` early-return popup guard does not require `sel.start == sel.end`, skipping `sel.clearMaterial()` when a time/automation range covers the right-clicked track header; track-header Cut/Copy/Duplicate/Delete then act on clips instead of the track, and track Paste stays disabled. | High | Require `sel.start == sel.end` in the guard at `ui_arrangement.cpp:2384` (matching `ui_mixer.cpp:1365-1366`), or call `sel.clearMaterial(); view.changed();` inside the branch before `view.contextMenu(...)`. |
| `adi_daw/src/juce/ui_mixer.cpp:1360-1382,1422-1455` | Merge collision (`c7a592439` automation × `4c76ded40` tracks): `MixerStrip::trackTitleMenu()` and `MixerStrip::mouseDown()` call `selection.clearMaterial()` (which keeps `selection.marked`) without calling `arrangement.canvas.clearAutomationSelection()`. Clicking or right-clicking a Mixer strip with an active automation selection leaves `hasAutomationSelection()` true so Delete/Cut/Copy/Duplicate target automation instead of the track. | High | Call `panel_.root.arrangement.canvas.clearAutomationSelection();` in `MixerStrip::trackTitleMenu()` (before line `1365`) and in `MixerStrip::mouseDown()`'s title-bar branch (before line `1431`). |
| `adi_daw/src/juce/ui_shell.cpp:2702-2742` | Merge collision (`4c76ded40` tracks × `8948b7c05`/`fec54f170` project/`SC-430`): `AdiRootComponent::trackClipboard()` (`Copy`/`Cut`/`Duplicate`) calls `detail::captureTrackForCopy(store.db(), selected->id)` and `submitEdit("track.delete", ...)` without invoking `beforeDeleteTrack` (`document_->requirePluginState()`), copying stale plug-in state and losing live plug-in edits on Cut/Undo. | High | Invoke `beforeDeleteTrack` (or a shared `requirePluginState` callback) before `detail::captureTrackForCopy(...)` when `command != ClipCommand::Paste` and return `false` if it fails. |
| `adi_daw/src/adi/ui/project_document.cpp:1882-1924` | Merge collision (`8948b7c05` project × `ed0f2aa18` Hot-Swap): `hotSwapBuiltin`, `hotSwapPlugin`, and `hotSwapPreset` do not call `capturePluginState(target.id)` before removing or overwriting a live hosted plug-in, so Undo of Hot-Swap restores stale stored state. | High | Call `if (!capturePluginState(target.id)) return 0;` and re-validate `hotSwapTarget(target)` before preparing replacement or in-place preset overwrite (matching `editDeviceRange` at lines `1652-1666`). |
| `adi_daw/src/adi/engine/session.cpp:2940-2942` | Merge collision (`9893e49a3` recording × `c7a592439` automation): `capturing` checks only armed audio/MIDI capture, so Metronome "Enable Only While Recording" stays silent during automation-only recording (`recordingForDevices_ == true`, no armed audio/MIDI tracks). | Medium | Include `!captureRecording && transport.playing() && session_.recordingForDevices_.load(std::memory_order_acquire)` in `capturing` at `session.cpp:2940-2942`. |
| `adi_daw/src/adi/engine/midi_input_capture.cpp:46-48` | Audio-thread lock under MSVC Debug: `MidiInputCapture::overdubs()`, called from `LiveMidiInput::render`, uses `std::find(tracks_.begin(), tracks_.end(), track)` on `std::vector`, which acquires MSVC's `_Lockit(_LOCK_DEBUG)` mutex under `_ITERATOR_DEBUG_LEVEL == 2`. | Medium | Iterate via `tracks_.data()` and `tracks_.size()` instead of `std::vector` iterators. |
| `adi_daw/src/adi/engine/live_midi_input.cpp:133-159` | Audio-thread seqlock gap: `LiveMidiInput::render` calls `history->memory.advance(end)` unconditionally (and `setListening`/`discontinuity` for newly armed tracks when `renderedHistoryEpoch_ == epoch`) without incrementing `historyRevision_`, letting `Session::readMidiHistories` (`session.cpp:3018-3037`) return torn multi-track snapshots with mismatched `endSample`/epoch. | Medium | Bracket the full `histories` update with `historyRevision_.fetch_add(1)` whenever `!histories.empty()`, or include any `history->inputEpoch != epoch` in `changesHistory` and verify identical `endSample` across snapshots in `readMidiHistories`. |
| `adi_daw/src/juce/ui_shell.cpp:130-133`, `adi_daw/src/juce/ui_stack.cpp:66` | Setting control leaves layout unchanged on screen (pre-existing on `main`, kept enabled in `settings_availability.hpp:45`): changing `lookfeel.density` calls `look::apply(...)` and only `c->repaint()` on top-level windows — never `resized()` on `AdiRootComponent` — and `StackTab::State` reads `look::densityId()` only once at construction, leaving Arrangement bar/panel heights and StackTab geometry at the old density until manual resize/recreation. | Medium | Track `appliedDensity_` in `AdiRootComponent` and `StackTab::State` (matching `ui_mixview.cpp:107,368`), calling `resized()` and rebuilding `stack::mixChannelGeometry(look::densityId())` when `look::densityId()` changes. |
| `adi_daw/tests/test_ui_shell.cpp:16582-16595` | Test coverage dropped: when `ExportChoices::includeReturnAndMain` default flipped from `true` to `false`, the refusal assertion for enabling `Include Return and Main Effects` on a non-Main track was removed without replacement, leaving `export_choices.hpp:64-66` untested. | Medium | Re-add a toggle-on check in `exportPage` for track 4 (and All/Selected) asserting `!page.exportButton.isEnabled()` and the `"Include Return and Main Effects off"` refusal, then toggle back off. |
| `adi_daw/src/juce/ui_shell.cpp:5988-6004` | Windows open-handle unlink / WAL sidecars: `discardUntouchedProject` calls `std::filesystem::remove(path, error)` while `ProjectFileLease` holds an open Windows `HANDLE` (fails with `ERROR_SHARING_VIOLATION` on FAT32/exFAT/SMB) and ignores any `-wal`/`-shm` sidecars. | Medium | Delete through an identity-pinned lease helper (matching `ProjectFileLease::removeCreated` in `publish_file.cpp:542-561`) and verify/clean `-wal`/`-shm` sidecars. |
| `adi_daw/src/juce/ui_arrangement.cpp:3025,3043`, `adi_daw/src/juce/ui_clipview.cpp:4483` | Older Apple Clang / macOS deployment target trap: newly added floating-point `std::from_chars`/`std::to_chars(..., double)` fails on Apple Clang < 17 / Xcode < 16.3 or `CMAKE_OSX_DEPLOYMENT_TARGET` < 13.3 (`main` already uses `from_chars(double)` in two other files). | Medium | Gate floating-point `std::from_chars`/`std::to_chars` on `__cpp_lib_to_chars >= 201611L` (and macOS 13.3+ availability) with a C-locale fallback if targeting older macOS toolchains. |

---

## 2026-11-27 — `basics/integrate-1` Round 2 (`a7d02bcf` — GCC 12 + Clang 14 full JUCE/headless/acceptance/validators PASS; ASan+UBSan `RelWithDebInfo` `adi_ui_shell_tests` still hits `ui_shell.cmake:103` stack-buffer-overflow)

### Finding (TOP — still open on `a7d02bcf`)

- **`src/juce/ui_shell.cmake:103` + `src/juce/smexoscope/widgets/WaveDisplay.cpp:31:18` — AddressSanitizer `stack-buffer-overflow` (1-byte write past stack variable `juce::Random rng`) in `env -u DISPLAY adi_ui_shell_tests` (Clang 14.0.6 + libstdc++ 12, `RelWithDebInfo`, `-O1 -g1 -fsanitize=address,undefined`):**
  - Unchanged from Round 1 (`df420228`): `adi_ui_shell_tests` defines `JUCE_LOG_ASSERTIONS=1` privately while `libadi_ui_shell.a` does not, creating an 8-byte vs 16-byte `juce::Random` ODR layout mismatch in every `-DNDEBUG` build. Still aborts at `WaveDisplay.cpp:31:18` <- `ui_scope_classic.cpp:141` <- `ui_analysis.cpp:300` <- `ui_shell.cpp:2134` <- `tests/test_ui_shell.cpp:22167` (`SC-112` Info box analyser menu).
  - **Owner:** integrator (`basics/integrate-1`; build-definition mismatch in `src/juce/ui_shell.cmake:103` exposed by `look-chain` `SC-112`, also present on `main`).

### Round 2 Table (`basics/integrate-1` `a7d02bcf` — full GCC 12.4.0 + Clang 14.0.6 matrix)

| Branch | SHA | Compiler / Tool | Warnings (`-DADI_WERROR=ON`) | JUCE Targets (`adi_app`/`ADI`, `adi_play`, VST3/CLAP, `adi_ui_*`) | Window Suites (`env -u DISPLAY ctest -R '^adi_ui_'`) | JUCE VST3 / Play / Editor Suites (`env -u DISPLAY`) | Full Headless `ctest -LE performance` | Acceptance (`ctest -L acceptance`) | 5 Validators | Verdict |
|---|---|---|---|---|---|---|---|---|---|---|
| `basics/integrate-1` | `a7d02bcf` | GCC 12.4.0 (Debug `-g0`) | 0 | **PASS** (all built incl. `ADI`, `adi_play`, VST3/CLAP, `adi_ui_*`) | **PASS** (18/18, 83.67 s; `adi_ui_shell_tests` 83.66 s, `adi_ui_document_tests` 39.94 s) | **PASS** (5/5, 42.83 s: `adi_play_render_tests` 42.82 s, `adi_acceptance_wts01_vst3` 5.19 s, `adi_vst3_key_tests` 1.40 s, `adi_vst3_scanner_tests` 0.70 s, `adi_plugin_editor_tests` 0.01 s) | **PASS** (279/280 PASS, 1 SKIP `adi_loudness_ffmpeg_tests`, 0 FAIL; 329.20 s + 529.31 s) | **PASS** (3/3: `adi_acceptance_wts01` 39.40 s, `adi_builtin_realtime_tests` 200.06 s, `adi_acceptance_wts01_vst3` 5.19 s) | **PASS** (5/5) | **PASS** (Debug) |
| `basics/integrate-1` | `a7d02bcf` | Clang 14.0.6 + libstdc++ 12 (Debug `-g0`) | 0 | **PASS** (all built incl. `ADI`, `adi_play`, VST3/CLAP, `adi_ui_*`) | **PASS** (18/18, 88.06 s; `adi_ui_shell_tests` 74.17 s, `adi_ui_document_tests` 37.51 s) | **PASS** (5/5, 41.18 s: `adi_play_render_tests` 40.34 s, `adi_acceptance_wts01_vst3` 5.11 s, `adi_vst3_key_tests` 1.42 s, `adi_vst3_scanner_tests` 0.80 s, `adi_plugin_editor_tests` 0.03 s) | **PASS** (279/280 PASS, 1 SKIP `adi_loudness_ffmpeg_tests`, 0 FAIL; 328.00 s + 507.20 s) | **PASS** (3/3: `adi_acceptance_wts01` 34.25 s, `adi_builtin_realtime_tests` 192.81 s, `adi_acceptance_wts01_vst3` 5.11 s) | **PASS** (5/5) | **PASS** (Debug) |
| `basics/integrate-1` | `a7d02bcf` | Clang 14.0.6 + libstdc++ 12 ASan + UBSan (`RelWithDebInfo`) | 0 | `adi_ui_shell_tests` built clean | **FAIL** (`adi_ui_shell_tests` aborts: ASan `stack-buffer-overflow` at `WaveDisplay.cpp:31:18` via `src/juce/ui_shell.cmake:103` / `test_ui_shell.cpp:22167`) | — | — | — | — | **FAIL** (`RelWithDebInfo` ASan) |

Note on Item 3 (`origin/land/basics-1127i` `cb7273acd` & `origin/basics/sc-402-export-sample-rates` `8a3fdca0`): `basics/sc-402-export-sample-rates` (`8a3fdca0`) is already merged into `basics/integrate-1` (`a7d02bcf`), and `land/basics-1127i` (`cb7273acd`) has landed on `main` (`#817`, `9dc431732`) and is merged into `basics/integrate-1` (`33d91d39c`). Moving immediately to the new `origin/basics/integrate-1` head `33d91d39c` (which adds `SC-175`, `SC-430`, and `land/basics-1127i`).

---

## 2026-11-27 — `basics/integrate-1` Round 1 (`df420228` — FAIL under Clang 14 ASan+UBSan: real stack-buffer-overflow / ODR layout mismatch in `adi_ui_shell_tests`)

### Finding (TOP — real stack-buffer-overflow in Release / RelWithDebInfo `adi_ui_shell_tests`)

- **`src/juce/ui_shell.cmake:103` + `src/juce/smexoscope/widgets/WaveDisplay.cpp:31:18` — AddressSanitizer `stack-buffer-overflow` (1-byte write past stack variable `juce::Random rng`) in `env -u DISPLAY adi_ui_shell_tests` (Clang 14.0.6 + libstdc++ 12, `RelWithDebInfo`, `-O1 -g1 -fsanitize=address,undefined`):**
  - **Root cause (ODR / ABI layout mismatch between `libadi_ui_shell.a` and `adi_ui_shell_tests` in any `-DNDEBUG` build — Release and RelWithDebInfo on Linux, macOS, and Windows):**
    - `src/juce/ui_shell.cmake:103` sets `target_compile_definitions(adi_ui_shell_tests PRIVATE JUCE_LOG_ASSERTIONS=1)` ONLY on `adi_ui_shell_tests`, NOT on the static library `adi_ui_shell` that it links (`src/juce/ui_shell.cmake:99`).
    - Under `-DNDEBUG=1`, `adi_ui_shell` (`WaveDisplay.cpp.o`, etc.) compiles with `JUCE_ASSERTIONS_ENABLED_OR_LOGGED == 0`, so `sizeof(juce::Random) == 8` (`int64 seed;` only — `third_party/JUCE/modules/juce_core/maths/juce_Random.h:145–149`).
    - Meanwhile `adi_ui_shell_tests` compiles its own `juce_core.cpp.o` with `-DJUCE_LOG_ASSERTIONS=1` (`JUCE_ASSERTIONS_ENABLED_OR_LOGGED == 1`), so `juce::Random::Random()` expects `sizeof(juce::Random) == 16` and writes `bool isSystemRandom = false;` at offset `+8` (`juce_Random.h:148:10`).
    - When `test_ui_shell.cpp:21296` (`SC-112` Info box analyser menu -> `ClassicScope` -> `ClassicScopePanel` -> `WaveDisplay::WaveDisplay` at `src/juce/smexoscope/widgets/WaveDisplay.cpp:31:18`) constructs `juce::Random rng;` (8 bytes on the stack) and calls `juce::Random::Random()` resolved from `adi_ui_shell_tests`'s `juce_core.cpp.o`, it writes 1 byte past `rng` on the stack (`Address ... is located in stack of thread T0 at offset 40 in frame ... [32, 40) 'rng' (line 31)`).
    - Hidden in Debug builds because `-DDEBUG=1` makes `JUCE_ASSERTIONS_ENABLED_OR_LOGGED == 1` in both targets; live stack corruption in every Release / RelWithDebInfo build of `adi_ui_shell_tests` (and affects any other JUCE type whose layout depends on `JUCE_ASSERTIONS_ENABLED_OR_LOGGED`).
  - **Owner:** integrator (`basics/integrate-1` `df420228`; build-definition mismatch in `src/juce/ui_shell.cmake:103` exposed by `look-chain` `SC-112` `test_ui_shell.cpp:21296` / `WaveDisplay.cpp:31`; also present on `main` / `land/basics-1127i`).
  - **Fix direction:** do not mix `JUCE_LOG_ASSERTIONS=1` and `JUCE_LOG_ASSERTIONS=0` across `libadi_ui_shell.a` and `adi_ui_shell_tests` (e.g., compile a separate test library or compile the `adi_ui_shell` sources directly into `adi_ui_shell_tests` with consistent JUCE defines, or drop `JUCE_LOG_ASSERTIONS=1` from non-Debug `adi_ui_shell_tests` and guard the `jassertfalse` probe accordingly).
  - **Smallest repro:**
    ```sh
    cmake -S adi_daw -B build-asan-ui -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_C_COMPILER=clang-14 -DCMAKE_CXX_COMPILER=clang++-14 \
      -DCMAKE_CXX_FLAGS="-O1 -g1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined" \
      -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" \
      -DADI_WITH_JUCE=ON -DADI_WITH_PD=OFF -DADI_WERROR=ON
    cmake --build build-asan-ui --target adi_ui_shell_tests
    env -u DISPLAY ASAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
      ctest --test-dir build-asan-ui -R '^adi_ui_shell_tests$' --output-on-failure
    ```

### Round 1 Table (`basics/integrate-1` `df420228`)

| Branch | SHA | Compiler / Tool | Warnings | JUCE Targets (`adi_app`, `adi_play`, VST3/CLAP, `adi_ui_*`) | Window Suites (`env -u DISPLAY ctest -R '^adi_ui_'`) | JUCE VST3 / Play Suites | 5 Validators | Verdict |
|---|---|---|---|---|---|---|---|---|
| `basics/integrate-1` | `df420228` | GCC 12.4.0 (`-DADI_WERROR=ON`, Debug) | 0 | **PASS** (all built incl. `ADI` / `adi_app`, `adi_play`, `adi_vst3_probe`, `adi_vst3_key_tests`, `adi_play_render_tests`, `adi_acceptance_wts01_vst3`) | **PASS** (18/18, 143.63 s; `adi_ui_shell_tests` 77.54 s, `adi_ui_appearance_settings_tests` 0.38 s, `adi_ui_shared_spectrum_tests` 2.13 s, `adi_ui_mix_functions_tests` 7.36 s, `adi_ui_eq_pages_tests` 2.46 s, `adi_ui_quit_export_tests` 0.72 s) | **PASS** (4/4, 51.02 s: `adi_vst3_key_tests` 2.29 s, `adi_vst3_scanner_tests` 1.10 s, `adi_play_render_tests` 42.90 s, `adi_acceptance_wts01_vst3` 4.70 s) | **PASS** (5/5: `validate_ci`, `validate_ops` 214 ops, `validate_parity` 165 built, `validate_pd` 4 patches, `validate_schema` 69 tables / 260 ADRs) | — |
| `basics/integrate-1` | `df420228` | Clang 14.0.6 + libstdc++ 12 ASan + UBSan (`RelWithDebInfo`, `-DADI_WERROR=ON`) | 0 (all ADI JUCE sources incl. `ui_arrangement.cpp`, `ui_shell.cpp`, `test_ui_shell.cpp` clean — confirms `3ba18bdc` fixed both Clang 14 errors) | `adi_ui_shell_tests` built clean | **FAIL** (`adi_ui_shell_tests` aborted at 17.32 s: ASan `stack-buffer-overflow` at `WaveDisplay.cpp:31:18` via `src/juce/ui_shell.cmake:103` ODR mismatch) | — | — | **FAIL** |

(`origin/basics/integrate-1` advanced to `379b5d8b` during this run; moving immediately to `379b5d8b` for full GCC 12 + Clang 14 + JUCE + headless + acceptance + ASan verification.)

---

## 2026-11-26 — `land/*` Round 5 (`land/basics-1127f` `3ca5a798` — FAIL on GCC 12 `-Werror=range-loop-construct` + 2 Clang 14 JUCE errors)

Verified `origin/land/basics-1127f` at `3ca5a798` (merging `land/basics-1127e` `4535b93a` + `basics/plugins-chain` `5f0e646b` + `basics/recording-chain` `c2cc49bd` + `basics/look-chain` `c5f204b8`) under **GCC 12.4.0 `-DADI_WERROR=ON`**.

| Branch | SHA | Compiler / Tool | Headless `-DADI_WERROR=ON` | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Verdict |
|---|---|---|---|---|---|
| `land/basics-1127f` | `3ca5a798` | GCC 12.4.0 | **BUILD_FAIL** (15/16 targets 0 warnings; **`tests/test_audio_recording.cpp:836:20` `-Werror=range-loop-construct`**) | — | **FAIL (do not land)** |
| `land/basics-1127f` | `3ca5a798` | Clang 14.0.6 + libstdc++ 12 | — | **FAIL** (still carries both Clang 14 errors: `src/juce/ui_arrangement.cpp:2904:42` and `src/juce/ui_shell.cpp:1933:74`) | **FAIL (do not land)** |

### Findings on `land/basics-1127f` (`3ca5a798`)

1. **NEW GCC 12.4.0 `-Werror=range-loop-construct` build error at `tests/test_audio_recording.cpp:836:20` (also affects `basics/recording-chain` `6a1878a1`..`c2cc49bd`):**
   - `tests/test_audio_recording.cpp:836:20: error: loop variable 'invalidLoop' creates a copy from type 'const adi::engine::AudioRecordingLoop' [-Werror=range-loop-construct]`
   - `SC-27` (`6a1878a1 Record audio across Arrangement Loop passes (SC-27)`) grew `struct AudioRecordingLoop` past GCC 12's `-Wrange-loop-construct` threshold, so `for (const auto invalidLoop : ...)` now triggers `-Werror=range-loop-construct`.
   - **Fix direction (for owner):** `for (const auto &invalidLoop : ...)`.
   - **Owner:** `basics/recording` (`SC-27` `6a1878a1` / `basics/recording-chain` `c2cc49bd`).
   - **Smallest repro:** `cmake -S adi_daw -B build-gcc12 -G Ninja -DADI_WERROR=ON && cmake --build build-gcc12 --target adi_audio_recording_tests`.
2. **Still present on `land/basics-1127f` (`3ca5a798`) and `land/basics-1127e` (`4535b93a`):**
   - `src/juce/ui_arrangement.cpp:2904:42` (`1127e`: `:2892:42`, Clang 14 `automationStroke_.emplace()`, `SC-87`, owner `basics/tracks`).
   - `src/juce/ui_shell.cpp:1933:74` (`1127e`: `:1966:74`, Clang 14 `[safe, mode]` structured-binding lambda capture, `SC-112`, owner `basics/look`).
   - (Note: Round 4's `SETTINGS-CATALOGUE.md:183` `adi_settings_tests` failure was fixed by `561ed0c2` on both `1127e` `4535b93a` and `1127f` `3ca5a798`.)

---

## 2026-11-26 — `basics/*` Round 11 (`basics/speed-chain` `c17e5904` — PASS)

Verified updated `origin/basics/speed-chain` head `c17e5904` (entire speed queue through `SC-423`, including `c71d2e7f` fixing the Round 9 `adi_midi_clips_tests` failure; 80 files vs `origin/main`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 8 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 8 TUs) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/speed-chain` | `c17e5904` | **PASS** (0 warnings; 17/17 touched `adi_automation_edits_tests`, `adi_automation_range_undo_tests`, `adi_clip_playback_tests`, `adi_gesture_playback_tests`, `adi_history_list_tests`, `adi_midi_capture_input_tests`, `adi_midi_clips_tests`, `adi_param_edits_tests`, `adi_project_files_tests`, `adi_project_view_tests`, `adi_recording_commands_tests`, `adi_render_queue_tests`, `adi_retap_tests`, `adi_ui_document_tests`, `adi_ui_note_edits_tests`, `adi_ui_seams_tests`, `adi_warp_playback_tests` + `adi_acceptance_wts01`, 200.52 s) | **PASS** (0 warnings; 17/17 touched + `adi_acceptance_wts01`, 187.64 s) | **PASS** (8/8 both compilers, 0 warnings: `ui_main.cpp.o`, `device_host.cpp.o`, `play.cpp.o`, `ui_arrangement.cpp.o`, `ui_browser.cpp.o`, `ui_clipview.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (17/17 touched, 179.83 s; 0 errors, 0 leaks) | **PASS** |

No findings on `basics/speed-chain` (`c17e5904`; Round 9 `adi_midi_clips_tests` failure fixed by `c71d2e7f`).

---

## 2026-11-26 — `basics/*` Round 10 (clips chain `sc-32-clip-warp-switch` `a6f21e46` — PASS)

Verified `origin/basics/sc-32-clip-warp-switch` at `a6f21e46` (5-branch clips chain covering `sc-11-unwarped-tempo`, `sc-191-waveform-source-offset`, `sc-30-left-trim`, `sc-31-clip-gain`, `sc-32-clip-warp-switch`; 16 files vs `origin/main`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 4 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 4 TUs) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/sc-32-clip-warp-switch` (chains `sc-11`, `sc-191`, `sc-30`, `sc-31`) | `a6f21e46` | **PASS** (0 warnings; 5/5 touched `adi_clip_playback_tests`, `adi_recording_commands_tests`, `adi_ui_document_tests`, `adi_ui_seams_tests`, `adi_warp_actions_tests` + `adi_acceptance_wts01`, 140.04 s) | **PASS** (0 warnings; 5/5 touched + `adi_acceptance_wts01`, 129.51 s) | **PASS** (4/4 both compilers, 0 warnings: `ui_arrangement.cpp.o`, `ui_clipview.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (5/5 touched, 101.89 s; 0 errors, 0 leaks) | **PASS** |

No findings on `basics/sc-32-clip-warp-switch` (`a6f21e46`).

---

## 2026-11-26 — `land/*` Round 4 (`land/basics-1127e` `9a9c3f38` & `land/basics-1127d` `569c921e` — FAIL: 2 Clang 14 JUCE errors + 1 headless test failure)

Verified `origin/land/basics-1127e` at `9a9c3f38` (merging `land/basics-1127d` `569c921e` + `basics/look-chain` + `basics/recording-chain`) on all 21 touched headless suites (`GCC 12.4.0 -DADI_WERROR=ON`) and all 16 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12**.

| Branch | SHA | Compiler / Tool | Headless `-DADI_WERROR=ON` (20 touched + `adi_acceptance_wts01`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 16 TUs) | Verdict |
|---|---|---|---|---|---|
| `land/basics-1127e` | `9a9c3f38` | GCC 12.4.0 | **TEST_FAIL** (0 warnings; 20/21 PASS, 252.95 s; **`adi_settings_tests` FAILs**: `339 checks, 1 failure(s)`, `SETTINGS-CATALOGUE.md:183`) | **PASS** (16/16, 0 warnings, 443.54 s) | **FAIL (do not land)** |
| `land/basics-1127e` | `9a9c3f38` | Clang 14.0.6 + libstdc++ 12 | — | **FAIL** (14/16 0 warnings; **2 hard compile errors**: `src/juce/ui_shell.cpp:1966:74` and `src/juce/ui_arrangement.cpp:2892:42`) | **FAIL (do not land)** |
| `land/basics-1127d` | `569c921e` | Clang 14.0.6 + libstdc++ 12 | — | **FAIL** (`src/juce/ui_arrangement.cpp:2800:42` unchanged from `90f4091d`) | **FAIL (do not land)** |

### Findings on `land/basics-1127e` (`9a9c3f38`)

1. **`src/juce/ui_shell.cpp:1966:74` (Clang 14.0.6, `SC-112` `3ddd7c56`, owner `basics/look`):** `error: 'mode' in capture list does not name a variable` (`[safe, mode]` capturing structured binding `const auto &[mode, name]`; fix: `[safe, mode = mode]` or plain pair reference).
2. **`src/juce/ui_arrangement.cpp:2892:42` (Clang 14.0.6, `SC-87` `002f0b1b`, owner `basics/tracks`; also `:2800:42` on `land/basics-1127d` `569c921e`):** `error: no matching member function for call to 'emplace'` (`automationStroke_.emplace()`; fix: move `AutomationStroke` to namespace scope or assign `automationStroke_ = AutomationStroke{};`).
3. **`adi_settings_tests` FAIL on `adi_daw/docs/SETTINGS-CATALOGUE.md:183` (GCC 12.4.0, `SC-25` `769f3ea4`, owner `basics/recording`; also present on `basics/recording-chain` `2c16932d`):**
   - `FAIL REJECTED, NOTE, BACKLOG and WISH rows are absent with their kind; only decided rows are 'not a setting'; every absence has a reason: answered but SC-25 adds the depth setting to ADR-0132 d1, d5: 9. Record, Warp & Launch / Bit Depth` (`339 checks, 1 failure(s)`).
   - `docs/SETTINGS-CATALOGUE.md:183` sets the third column of the now-answered `Bit Depth` (`record.bitDepth`) row to `SC-25 adds the depth setting to ADR-0132 d1, d5` instead of clearing it / matching the catalogue schema.
   - **Smallest repro:** `ctest --test-dir build-gcc12 -R '^adi_settings_tests$' --output-on-failure`.

---

## 2026-11-26 — `basics/*` Round 9 (`basics/speed-chain` `607e34fe` — FAIL in `adi_midi_clips_tests`)

Verified `origin/basics/speed-chain` at `607e34fe` (77 files vs `origin/main`) under **GCC 12.4.0** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`).

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 / JUCE / ASan | Verdict |
|---|---|---|---|---|
| `basics/speed-chain` | `607e34fe` | **TEST_FAIL** (0 warnings; 17/18 suites PASS; **`adi_midi_clips_tests` FAILs deterministically 2/2 runs**: `FAIL the project changed while it was opening`, `561 checks, 1 failure(s)`) | (stopped after deterministic GCC 12 test failure) | **FAIL (do not land)** |

### Finding on `basics/speed-chain` (`607e34fe`)

- **Deterministic test failure in `adi_midi_clips_tests` under GCC 12.4.0 (2/2 runs, 16.47 s):**
  - Output:
    ```
    stored expression grid 4160/6960 updates delivered
    stored expression grid 6944/6960 updates delivered
    FAIL the project changed while it was opening
    FAIL -- 561 checks, 1 failure(s)
    ```
  - Error string comes from `src/adi/engine/session.cpp:1538` (`Session::beginLoad`) / `:1578` (`Session::checkLoadRevision`), introduced in commit `28636bab8` (stepped project-open revision guard comparing `gesture::detail::storeWriteStamp(store)` and `appliedSource_.sequence()`).
  - **Owner:** `basics/speed` (`basics/speed-chain` `607e34fe` / commit `28636bab8`).
  - **Smallest repro:** `cmake --build build-gcc12 --target adi_midi_clips_tests && ctest --test-dir build-gcc12 -R '^adi_midi_clips_tests$' --output-on-failure`.

---

## 2026-11-26 — `basics/*` Round 8 (`basics/look-chain` `26569ddf` — FAIL on Clang 14 JUCE)

Verified `origin/basics/look-chain` at `26569ddf` (`SC-70`, `SC-112`, `SC-111`, `SC-110` on top of `land/basics-1127d` `90f4091d`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 5 delta JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 5 delta TUs) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/look-chain` | `26569ddf` | **PASS** (0 warnings; 16/16 suites incl. `adi_ui_window_state_tests`, `adi_ui_seams_tests`, `adi_acceptance_wts01`, 167.90 s) | **PASS** (0 warnings; 3/3 delta `adi_ui_window_state_tests`, `adi_ui_seams_tests`, `adi_acceptance_wts01`, 44.63 s) | **GCC 12:** **PASS** (5/5, 0 warnings); **Clang 14:** **FAIL** (3/5 0 warnings: `ui_analysis.cpp.o`, `ui_browser.cpp.o`, `test_ui_shell.cpp.o`; **NEW error `src/juce/ui_shell.cpp:1912:74`** + inherited `src/juce/ui_arrangement.cpp:2806:42`) | **PASS** (2/2 delta `adi_ui_seams_tests`, `adi_ui_window_state_tests`, 10.83 s; 0 errors, 0 leaks) | **FAIL (do not land)** |

### Finding on `basics/look-chain` (`26569ddf`)

- **NEW hard compile error in `src/juce/ui_shell.cpp:1912:74` under Clang 14.0.6 (`-DADI_WITH_JUCE=ON`):**
  - Introduced in commit `3ddd7c56` (`adi_daw: SC-112 give the Info box its own analyser`).
  - Lines 1911–1912 capture the structured binding `mode` directly in a lambda: `for (const auto &[mode, name] : choices) menu.addItem(..., [safe, mode] { ... });`. Clang 14 does not implement C++20 P1091R3 lambda capture of structured bindings:
    - `src/juce/ui_shell.cpp:1912:74: error: 'mode' in capture list does not name a variable`
    - `src/juce/ui_shell.cpp:1913:59: error: reference to local binding 'mode' declared in enclosing function 'adi::ui::AdiRootComponent::mouseDown'` (same at `:1914:80`)
  - **Fix direction (for owner):** use an init-capture `[safe, mode = mode]` (or `const auto chosenMode = mode;` / `for (const auto &choice : choices)`).
  - **Owner:** `basics/look` (`basics/look-chain` `26569ddf` / `SC-112` `3ddd7c56`).
  - **Smallest repro:** `cmake -S adi_daw -B build-juce -G Ninja -DCMAKE_CXX_COMPILER=clang++-14 -DADI_WITH_JUCE=ON -DADI_WERROR=ON && cmake --build build-juce --target CMakeFiles/adi_ui_shell.dir/src/juce/ui_shell.cpp.o`.
- Also inherits the `SC-87` `automationStroke_.emplace()` Clang 14 error at `src/juce/ui_arrangement.cpp:2806:42` from `land/basics-1127d` (`90f4091d`, owner `basics/tracks`).

---

## 2026-11-26 — `basics/*` Round 7 (automation chain `sc-337-breakpoint-values` `3d810714` — PASS)

Verified `origin/basics/sc-337-breakpoint-values` at `3d810714` (4-branch automation chain covering `sc-334-automation-follows-clips`, `sc-335-write-arrangement-automation`, `sc-336-automation-range-edits`, `sc-337-breakpoint-values`; 29 files vs `origin/main`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 4 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 4 TUs) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/sc-337-breakpoint-values` (chains `sc-334`, `sc-335`, `sc-336`) | `3d810714` | **PASS** (0 warnings; 6/6 touched `adi_automation_splice_store_tests`, `adi_clip_edit_tests`, `adi_edit_plan_tests`, `adi_material_commands_tests`, `adi_ui_document_tests`, `adi_ui_seams_tests` + `adi_acceptance_wts01`, 91.88 s) | **PASS** (0 warnings; 6/6 touched + `adi_acceptance_wts01`, 84.45 s) | **PASS** (4/4 both compilers, 0 warnings: `ui_main.cpp.o`, `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (6/6 touched, 63.52 s; 0 errors, 0 leaks) | **PASS** |

No findings on `basics/sc-337-breakpoint-values` (`3d810714`).

---

## 2026-11-26 — `land/*` Round 3 (`land/basics-1127c` `e73d84ce` & `land/basics-1127d` `90f4091d` — FAIL on Clang 14 JUCE)

Verified `origin/land/basics-1127c` at `e73d84ce` (merging `land/basics-1127b` + `basics/tracks-chain` + `basics/recording-chain`) and `origin/land/basics-1127d` at `90f4091d` (without `recording-chain`, plus Apple Clang conversion fix `90f4091d`) under **GCC 12.4.0**, **Clang 14.0.6 + libstdc++ 12**, JUCE (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | Compiler / Tool | Headless `-DADI_WERROR=ON` (20 touched + `adi_acceptance_wts01`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Verdict |
|---|---|---|---|---|---|
| `land/basics-1127c` | `e73d84ce` | GCC 12.4.0 | **PASS** (0 warnings; 21/21, 246.17 s: 20 touched incl. `adi_device_presets_tests` + `adi_acceptance_wts01`) | **PASS** (14/14, 0 warnings, 350.15 s) | — |
| `land/basics-1127c` | `e73d84ce` | Clang 14.0.6 + libstdc++ 12 | **PASS** (0 warnings; 21/21, 230.02 s) | **FAIL** (13/14 0 warnings; **`src/juce/ui_arrangement.cpp:2867:42` hard compile error**) | **FAIL (do not land)** |
| `land/basics-1127c` | `e73d84ce` | Clang 14 ASan + LSan + UBSan | **PASS** (20/20 touched, 225.82 s; 0 sanitizer reports, 0 leaks) | — | — |
| `land/basics-1127d` | `90f4091d` | Clang 14.0.6 + libstdc++ 12 | — | **FAIL** (**`src/juce/ui_arrangement.cpp:2800:42` hard compile error**, same `SC-87` defect) | **FAIL (do not land)** |

### Finding on `land/basics-1127c` (`e73d84ce`) and `land/basics-1127d` (`90f4091d`)

- **Everything headless + ASan/LSan/UBSan + GCC 12 JUCE is green, but Clang 14.0.6 + libstdc++ 12 (`-DADI_WITH_JUCE=ON`) still hits the hard compile error from `basics/tracks-chain` (`SC-87` `002f0b1b`) at `src/juce/ui_arrangement.cpp:2867:42` (`1127c`) / `:2800:42` (`1127d`):**
  - `src/juce/ui_arrangement.cpp:2800:42: error: no matching member function for call to 'emplace'` (`auto &stroke = automationStroke_.emplace();`)
  - `note: candidate template ignored: requirement 'is_constructible_v<adi::ui::ArrangementCanvas::AutomationStroke>' was not satisfied [with _Args = <>]`
  - Caused by nested `struct ArrangementCanvas::AutomationStroke` with default member initializers (`src/juce/ui_arrangement.hpp:336–346`) under Clang 14 (CWG 1397). Fix: move `AutomationStroke` to namespace scope, or replace `automationStroke_.emplace()` with `automationStroke_ = AutomationStroke{};` (or explicit `AutomationStroke() = default;`).
  - **Owner:** `basics/tracks` (`SC-87` `002f0b1b`; blocks `land/basics-1127c` `e73d84ce`, `land/basics-1127d` `90f4091d`, and `basics/tracks-chain` `35b782d6` at line 2889).
  - **Smallest repro:** `cmake -S adi_daw -B build-juce -G Ninja -DCMAKE_CXX_COMPILER=clang++-14 -DADI_WITH_JUCE=ON -DADI_WERROR=ON && cmake --build build-juce --target CMakeFiles/adi_ui_shell.dir/src/juce/ui_arrangement.cpp.o`.

(Will run full 2/2 `ctest -L acceptance` + final re-verification on `land/basics-1127d` immediately once `ui_arrangement.cpp:2800` is fixed.)

---

## 2026-11-26 — `basics/*` Round 6 (`basics/recording-chain` `27e72637` — PASS)

Verified `origin/basics/recording-chain` at `27e72637` (recording queue consolidated chain on `land/basics-1127b`, covering `SC-02`, `SC-22`, `SC-245`, `SC-247`, `SC-20`, `SC-21`, `SC-246`, `SC-23`, `SC-24`; 35 files vs `origin/land/basics-1127b`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 7 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 7 TUs) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/recording-chain` | `27e72637` | **PASS** (0 warnings; 7/7 touched `adi_audio_recording_tests`, `adi_clip_playback_tests`, `adi_recording_commands_tests`, `adi_settings_tests`, `adi_ui_document_tests`, `adi_ui_seams_tests`, `adi_ui_window_state_tests` + `adi_acceptance_wts01`, 148.10 s) | **PASS** (0 warnings; 7/7 touched + `adi_acceptance_wts01`, 135.00 s) | **PASS** (7/7 both compilers, 0 warnings: `ui_main.cpp.o`, `ui_arrangement.cpp.o`, `ui_controlbar.cpp.o`, `ui_mixer.cpp.o`, `ui_shell.cpp.o`, `app_audio_page.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (7/7 touched, 108.89 s; 0 errors, 0 leaks) | **PASS** |

No findings on `basics/recording-chain` (`27e72637`).

---

## 2026-11-26 — `basics/*` Round 5 (`basics/tracks-chain` `8ff3358f` — FAIL on Clang 14 JUCE)

Verified `origin/basics/tracks-chain` at `8ff3358f` (tracks queue consolidated chain on `land/basics-1127b`, covering `SC-282`, `SC-283`, `SC-86`, `SC-87`, `SC-85`, `SC-262`, `SC-263`, `SC-264`, `SC-265`; 56 files vs `origin/land/basics-1127b`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`) and all 9 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`).

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 9 TUs) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/tracks-chain` | `8ff3358f` | **PASS** (0 warnings; 11/11 touched `adi_builtin_devices_tests`, `adi_device_copy_tests`, `adi_device_presets_tests`, `adi_freeze_commands_tests`, `adi_group_summing_tests`, `adi_master_summing_tests`, `adi_mixer_tests`, `adi_param_ops_tests`, `adi_track_bounce_tests`, `adi_ui_document_tests`, `adi_ui_seams_tests` + `adi_acceptance_wts01`, 141.07 s) | **PASS** (0 warnings; 11/11 touched + `adi_acceptance_wts01`, 140.70 s) | **GCC 12:** **PASS** (9/9, 0 warnings); **Clang 14:** **FAIL** (8/9 0 warnings; **`src/juce/ui_arrangement.cpp:2800:42` hard compile error**) | (deferred until Clang 14 fix) | **FAIL (do not land)** |

### Finding on `basics/tracks-chain` (`8ff3358f`, also present on `basics/sc-87-automation-controls` / `basics/sc-263-mixer-track-reorder`)

- **Hard compile error in `src/juce/ui_arrangement.cpp:2800:42` under Clang 14.0.6 + libstdc++ 12 (`-DADI_WITH_JUCE=ON`):**
  - Introduced in commit `002f0b1b` (`Draw and clear Arrangement automation and automate the Track Activator`, `SC-87`).
  - `src/juce/ui_arrangement.hpp:336–345` defines nested `struct ArrangementCanvas::AutomationStroke` with default member initializers (`= 0`, `= false`) and immediately declares `std::optional<AutomationStroke> automationStroke_;` inside `ArrangementCanvas`. Because `ArrangementCanvas` is still incomplete when `std::optional<AutomationStroke>` checks `is_constructible_v<AutomationStroke>` under Clang 14 (CWG 1397), Clang 14 rejects `automationStroke_.emplace()` at `src/juce/ui_arrangement.cpp:2800:42`:
    - `src/juce/ui_arrangement.cpp:2800:42: error: no matching member function for call to 'emplace'`
    - `note: candidate template ignored: requirement 'is_constructible_v<adi::ui::ArrangementCanvas::AutomationStroke>' was not satisfied [with _Args = <>]`
  - All other 8 touched JUCE TUs (`ui_main.cpp.o`, `ui_browser.cpp.o`, `ui_clipview.cpp.o`, `ui_controlbar.cpp.o`, `ui_devices.cpp.o`, `ui_mixer.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) compiled with 0 warnings on Clang 14.0.6.
  - **Fix direction (for owner):** move `struct AutomationStroke` out of `ArrangementCanvas` (namespace scope), or assign `automationStroke_ = AutomationStroke{};` instead of `automationStroke_.emplace()`.
  - **Owner:** `basics/tracks` (`basics/tracks-chain` `8ff3358f` / `SC-87` `002f0b1b`).
  - **Smallest repro:** `cmake -S adi_daw -B build-juce -G Ninja -DCMAKE_CXX_COMPILER=clang++-14 -DADI_WITH_JUCE=ON -DADI_WERROR=ON && cmake --build build-juce --target CMakeFiles/adi_ui_shell.dir/src/juce/ui_arrangement.cpp.o`.

---

## 2026-11-26 — `basics/*` Round 4 (plugins chain `sc-375-device-chosen-later` `f73df1dd` — PASS)

Verified `origin/basics/sc-375-device-chosen-later` at `f73df1dd` (5-branch plugins chain covering `sc-310-vst3-param-to-processor`, `sc-311-vst3-editor-and-automation-follow`, `sc-312-vst3-controllers`, `sc-313-plugin-window-owned`, `sc-375-device-chosen-later`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 9 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan**.

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/sc-375-device-chosen-later` (chains `sc-310`, `sc-311`, `sc-312`, `sc-313`) | `f73df1dd` | **PASS** (0 warnings; `adi_clap_probe` + 3/3 touched `adi_clap_tests`, `adi_mpe_output_tests`, `adi_ui_seams_tests` + `adi_acceptance_wts01`, 51.85 s) | **PASS** (0 warnings; `adi_clap_probe` + 3/3 touched + `adi_acceptance_wts01`, 46.34 s) | **PASS** (9/9 TUs both compilers, 0 warnings: `ui_main.cpp.o`, `clap_probe.cpp.o`, `vst3_expression_synth.cpp.o`, `ui_floating.cpp.o`, `app_audio_page.cpp.o`, `test_ui_shell.cpp.o`, `test_vst3_key.cpp.o`, `vst3_host.cpp.o`, `vst3_probe.cpp.o`) | **PASS** (3/3 touched, 12.11 s; 0 errors, 0 leaks) | **PASS** |

No findings on `basics/sc-375-device-chosen-later` (`f73df1dd`).

---

## 2026-11-26 — `land/*` Round 2 (`land/basics-1127b` `6ecdb2b6` — PASS)

Verified `origin/land/basics-1127b` at `6ecdb2b6` (win's stack merging `land/basics-1127a` `b6753499` + 15 `basics/*` branches: `sc-02-lane-transport`, `sc-01-protect-main`, `sc-05-selection-delete`, `sc-80-track-clipboard`, `sc-82-value-controls`, `sc-83-device-drag`, `sc-84-browser-device-drops`, `sc-259-track-fold`, `sc-220-midi-loop`, `sc-50-arrangement-midi`, `sc-310-vst3-param-to-processor`, `sc-311-vst3-editor-and-automation-follow`, `sc-407-resampled-playback`, `sc-408-shared-wav-readers`, `sc-148-project-folders`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 11 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan** (`-O1 -g1 -fsanitize=address,undefined -fno-sanitize-recover=undefined`).

| Branch | SHA | Compiler / Tool | Warnings | Touched Headless Suites (`ctest`, 16/16 + `adi_clap_probe`) | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`, 11/11) | Verdict |
|---|---|---|---|---|---|---|---|
| `land/basics-1127b` | `6ecdb2b6` | GCC 12.4.0 | 0 | **PASS** (16/16, 154.39 s: `adi_clip_playback_tests`, `adi_changeset_tests`, `adi_project_replace_tests`, `adi_track_delete_tests`, `adi_pd_amxd_tests`, `adi_clap_tests`, `adi_builtin_devices_tests`, `adi_return_send_tap_tests`, `adi_recording_commands_tests`, `adi_midi_clips_tests`, `adi_ui_seams_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `adi_ui_note_edits_tests`, `adi_replace_operator_new_tests`, `adi_midi_capture_input_tests`; + `adi_clap_probe`) | **PASS** (2/2, 295.95 s: `adi_builtin_realtime_tests` 254.52 s, `adi_acceptance_wts01` 41.42 s) | **PASS** (11/11, 0 warnings: `ui_arrangement.cpp.o`, `ui_browser.cpp.o`, `ui_devices.cpp.o`, `ui_mixer.cpp.o`, `ui_shell.cpp.o`, `ui_main.cpp.o`, `test_ui_shell.cpp.o`, `vst3_host.cpp.o`, `vst3_probe.cpp.o`, `vst3_expression_synth.cpp.o`, `test_vst3_key.cpp.o`) | **PASS** |
| `land/basics-1127b` | `6ecdb2b6` | Clang 14.0.6 + libstdc++ 12 | 0 | **PASS** (16/16, 148.42 s; + `adi_clap_probe`) | **PASS** (2/2, 277.02 s: `adi_builtin_realtime_tests` 238.96 s, `adi_acceptance_wts01` 38.05 s) | **PASS** (11/11, 0 warnings) | **PASS** |
| `land/basics-1127b` | `6ecdb2b6` | Clang 14 ASan + LSan + UBSan | 0 | **PASS** (16/16, 172.34 s; 0 sanitizer reports, 0 leaks) | — | — | **PASS** |
| `land/basics-1127b` | `2ab946f3` | GCC 12.4.0 + Clang 14.0.6 (`-DADI_WERROR=ON`) | 0 | **PASS** (headless C++ unchanged from `6ecdb2b6`; delta is `bdbc9e5f` 4 lines in `tests/test_ui_shell.cpp` + `origin/main` merge `#797`–`#802`) | **PASS** (unchanged from `6ecdb2b6`) | **PASS** (`test_ui_shell.cpp.o` 0 warnings on both GCC 12.4.0 and Clang 14.0.6) | **PASS** |

No findings on `land/basics-1127b` (`6ecdb2b6` / `2ab946f3`) or any of its 15 stacked `basics/*` branches.

---

## 2026-11-26 — `basics/*` Round 3 (`sc-02-lane-transport` `3a545410`, `sc-220-midi-loop` `062af8f9` — PASS)

Verified under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON`, headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan** (`-O1 -g1 -fsanitize=address,undefined -fno-sanitize-recover=undefined`). (Non-DSP UI branches below run `adi_acceptance_wts01` for acceptance; full 2/2 `ctest -L acceptance` including `adi_builtin_realtime_tests` runs on every `land/*` stack and DSP/engine branch.)

| Branch | SHA | GCC 12.4.0 (`-DADI_WERROR=ON`) | Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Clang 14 ASan + LSan + UBSan | Verdict |
|---|---|---|---|---|---|---|
| `basics/sc-02-lane-transport` | `3a545410` | **PASS** (0 warnings; 2/2 touched `adi_ui_seams_tests`, `adi_ui_window_state_tests` + `adi_acceptance_wts01`, 53.74 s) | **PASS** (0 warnings; 2/2 touched + `adi_acceptance_wts01`, 48.85 s) | **PASS** (3/3 both compilers, 0 warnings: `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (2/2 touched, 12.41 s; 0 errors, 0 leaks) | **PASS** |
| `basics/sc-220-midi-loop` | `062af8f9` | **PASS** (0 warnings; 2/2 touched `adi_ui_note_edits_tests`, `adi_ui_seams_tests` + `adi_acceptance_wts01`, 52.67 s) | **PASS** (0 warnings; 2/2 touched + `adi_acceptance_wts01`, 46.32 s) | **PASS** (2/2 both compilers, 0 warnings: `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (2/2 touched, 11.42 s; 0 errors, 0 leaks) | **PASS** |
| `basics/sc-01-protect-main` | `265fbe7f` | **PASS** (0 warnings; 3/3 touched `adi_changeset_tests`, `adi_track_delete_tests`, `adi_ui_seams_tests` + `adi_acceptance_wts01`, 64.55 s) | **PASS** (0 warnings; 3/3 touched + `adi_acceptance_wts01`, 57.41 s) | **PASS** (1/1 both compilers, 0 warnings: `test_ui_shell.cpp.o`) | **PASS** (3/3 touched, 22.19 s; 0 errors, 0 leaks) | **PASS** |
| `basics/sc-05-selection-delete` | `ce2da09e` | **PASS** (0 warnings; 1/1 touched `adi_ui_seams_tests` + `adi_acceptance_wts01`, 52.35 s) | **PASS** (0 warnings; 1/1 touched + `adi_acceptance_wts01`, 46.45 s) | **PASS** (4/4 both compilers, 0 warnings: `ui_arrangement.cpp.o`, `ui_mixer.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** (1/1 touched, 11.11 s; 0 errors, 0 leaks) | **PASS** |
| `basics/sc-311-vst3-editor-and-automation-follow` (chains `basics/sc-310-vst3-param-to-processor` `5697e374`) | `699a3d3c` | **PASS** (0 warnings; `adi_clap_probe` + `adi_clap_tests` + `adi_acceptance_wts01`, 44.13 s) | **PASS** (0 warnings; `adi_clap_probe` + `adi_clap_tests` + `adi_acceptance_wts01`, 38.88 s) | **PASS** (9/9 TUs both compilers, 0 warnings: `clap_probe.cpp.o`, `vst3_host.cpp.o`, `vst3_probe.cpp.o`, `vst3_expression_synth.cpp.o`, `test_vst3_key.cpp.o`) | **PASS** (`adi_clap_tests`, 0.64 s; 0 errors, 0 leaks) | **PASS** |

No findings on `basics/sc-02-lane-transport` (`3a545410`), `basics/sc-220-midi-loop` (`062af8f9`), `basics/sc-01-protect-main` (`265fbe7f`), `basics/sc-05-selection-delete` (`ce2da09e`), or `basics/sc-311-vst3-editor-and-automation-follow` (`699a3d3c` / `sc-310` `5697e374`).

---

## 2026-11-26 — `land/*` Round 1 (`land/basics-1127a` `b55b698d` — PASS)

Verified `origin/land/basics-1127a` at `b55b698d` (win's stack merging `gemini/df-e89-release-warnings` + `basics/sc-02-lane-transport`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON` (headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 3 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan** (`-O1 -g1 -fsanitize=address,undefined -fno-sanitize-recover=undefined`).

| Branch | SHA | Compiler / Tool | Warnings | Touched Headless Suites (`ctest`, 8/8) | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Verdict |
|---|---|---|---|---|---|---|---|
| `land/basics-1127a` | `b55b698d` | GCC 12.4.0 | 0 | **PASS** (8/8, 37.03 s: `adi_project_replace_tests`, `adi_pd_amxd_tests`, `adi_return_send_tap_tests`, `adi_ui_seams_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `adi_ui_note_edits_tests`, `adi_replace_operator_new_tests`) | **PASS** (2/2, 296.84 s: `adi_builtin_realtime_tests`, `adi_acceptance_wts01`) | **PASS** (3/3, 0 warnings: `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** |
| `land/basics-1127a` | `b55b698d` | Clang 14.0.6 + libstdc++ 12 | 0 | **PASS** (8/8, 33.14 s) | **PASS** (2/2, 277.71 s: `adi_builtin_realtime_tests` 238.33 s, `adi_acceptance_wts01` 39.37 s) | **PASS** (3/3, 0 warnings: `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** |
| `land/basics-1127a` | `b55b698d` | Clang 14 ASan + LSan + UBSan | 0 | **PASS** (8/8, 44.49 s; 0 sanitizer reports, 0 leaks) | — | — | **PASS** |
| `land/basics-1127a` | `8603b8f0` | GCC 12.4.0 + Clang 14.0.6 (`-DADI_WERROR=ON`) | 0 | **PASS** (headless C++ unchanged from `b55b698d`; delta is `0f71614d` +4 lines in `src/juce/ui_arrangement.cpp` + `origin/main` docs merge) | **PASS** (unchanged from `b55b698d`) | **PASS** (`ui_arrangement.cpp.o` 0 warnings on both GCC 12.4.0 and Clang 14.0.6) | **PASS** |
| `land/basics-1127a` | `b6753499` | GCC 12.4.0 + Clang 14.0.6 (`-DADI_WERROR=ON`) | 0 | **PASS** (headless C++ unchanged from `b55b698d`; delta is `b6753499` lanes context-menu seam in `ui_arrangement.*` + `test_ui_shell.cpp`) | **PASS** (unchanged from `b55b698d`) | **PASS** (3/3 both compilers, 0 warnings: `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** |

No findings on `land/basics-1127a` (`b55b698d` / `8603b8f0` / `b6753499`).

---

## 2026-11-26 — `basics/*` Round 2 (`basics/sc-02-lane-transport` `4eb6353c` — PASS)

Verified updated `origin/basics/sc-02-lane-transport` head `4eb6353c` (`tests/test_ui_shell.cpp` float coordinates fix over `ac621acb`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON` (headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), all 3 touched JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`), and **Clang 14 ASan + LSan + UBSan** (`-O1 -g1 -fsanitize=address,undefined -fno-sanitize-recover=undefined`).

| Branch | SHA | Compiler / Tool | Warnings | Touched Headless Suites (`ctest`, 3/3) | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Verdict |
|---|---|---|---|---|---|---|---|
| `basics/sc-02-lane-transport` | `4eb6353c` | GCC 12.4.0 | 0 | **PASS** (3/3, 26.67 s: `adi_ui_seams_tests` 9.88 s, `adi_ui_document_tests` 16.57 s, `adi_ui_window_state_tests` 0.21 s) | **PASS** (2/2, 293.52 s: `adi_builtin_realtime_tests` 252.17 s, `adi_acceptance_wts01` 41.34 s) | **PASS** (3/3, 0 warnings: `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** |
| `basics/sc-02-lane-transport` | `4eb6353c` | Clang 14.0.6 + libstdc++ 12 | 0 | **PASS** (3/3, 24.96 s, headless unchanged from `ac621acb`) | **PASS** (2/2, 270.91 s, headless unchanged from `ac621acb`) | **PASS** (3/3, 0 warnings: `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`) | **PASS** |
| `basics/sc-02-lane-transport` | `4eb6353c` | Clang 14 ASan + LSan + UBSan | 0 | **PASS** (3/3, 30.45 s: `adi_ui_seams_tests` 11.14 s, `adi_ui_document_tests` 19.05 s, `adi_ui_window_state_tests` 0.25 s; 0 sanitizer reports, 0 leaks) | — | — | **PASS** |

No findings on `basics/sc-02-lane-transport` (`4eb6353c`).

---

## 2026-11-26 — `basics/*` Round 1 (`basics/sc-02-lane-transport` `ac621acb`)

Verified `origin/basics/sc-02-lane-transport` at `ac621acb` (`basics/recording`, SC-02 / SC-03) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON` (headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), plus all 3 touched JUCE translation units with `-DADI_WITH_JUCE=ON -DADI_WERROR=ON`.

| Branch | SHA | Compiler | Headless `-DADI_WERROR=ON` | Touched Headless Suites (`ctest`, 3/3) | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) | Verdict |
|---|---|---|---|---|---|---|---|
| `basics/sc-02-lane-transport` | `ac621acb` | GCC 12.4.0 | 0 warnings | **PASS** (3/3, 28.15 s: `adi_ui_seams_tests` 10.47 s, `adi_ui_document_tests` 17.43 s, `adi_ui_window_state_tests` 0.23 s) | **PASS** (2/2, 297.63 s: `adi_builtin_realtime_tests` 255.80 s, `adi_acceptance_wts01` 41.82 s) | **FAIL** (`ui_arrangement.cpp.o` & `ui_shell.cpp.o` 0 warnings; **`tests/test_ui_shell.cpp:11447,11448` hard compile error**) | **FAIL (do not land)** |
| `basics/sc-02-lane-transport` | `ac621acb` | Clang 14.0.6 + libstdc++ 12 | 0 warnings | **PASS** (3/3, 24.96 s: `adi_ui_seams_tests` 9.62 s, `adi_ui_document_tests` 15.12 s, `adi_ui_window_state_tests` 0.20 s) | **PASS** (2/2, 270.91 s: `adi_builtin_realtime_tests` 232.98 s, `adi_acceptance_wts01` 37.91 s) | **FAIL** (`ui_arrangement.cpp.o` & `ui_shell.cpp.o` 0 warnings; **`tests/test_ui_shell.cpp:11447,11448` hard compile error**) | **FAIL (do not land)** |

### Finding on `basics/sc-02-lane-transport` (`ac621acb`)

- **Hard compile error in `tests/test_ui_shell.cpp:11447,11448` on both GCC 12.4.0 and Clang 14.0.6 (`-DADI_WITH_JUCE=ON`):**
  - Line 11446 declares `const juce::Point<int> at{x, laneTop(root, 4) + 12};`, then lines 11447–11448 pass `at` to `pressAt(juce::Component&, juce::Point<float>, juce::ModifierKeys)` (`tests/test_ui_shell.cpp:557`). `juce::Point<int>` does not implicitly convert to `juce::Point<float>` (`at.toFloat()` is required).
  - **GCC 12.4.0:** `tests/test_ui_shell.cpp:11447:42: error: could not convert 'at' from 'Point<int>' to 'Point<float>'` (same at `:11448:40`).
  - **Clang 14.0.6:** `tests/test_ui_shell.cpp:11447:26: error: no matching function for call to 'pressAt'` (same at `:11448:24`).
  - **Owner:** `basics/recording` (`basics/sc-02-lane-transport` `ac621acb`).
  - **Smallest repro:** `cmake -S adi_daw -B build-juce -G Ninja -DADI_WITH_JUCE=ON -DADI_WERROR=ON && cmake --build build-juce --target CMakeFiles/adi_ui_shell_tests.dir/tests/test_ui_shell.cpp.o`.

(Skipped ASan+UBSan on `ac621acb` while blocked on the `test_ui_shell.cpp` compile error; will run ASan+UBSan on the fixed head as soon as `basics/recording` pushes it.)

---

## 2026-11-26 — `DF-E89` on loan (`gemini/df-e89-release-warnings` `f944ae68`) + Item 4 (CI GCC Release leg)

### Item 3: `DF-E89` — GCC 12 Release (`-O3 -DNDEBUG -DADI_WERROR=ON`) warnings fixed across all 55 units

Branch **`gemini/df-e89-release-warnings`** at **`f944ae68`** (commit `8b50d1c3` + clean merge of `origin/main` `302b3239` `#795`). Strict warning-only fixes across 51 files (5 `src/` files, `tests/replace_operator_new.hpp`, and 45 `tests/test_*.cpp` files), behaviour unchanged:

1. **`-Werror=mismatched-new-delete` (46 test TUs: `tests/replace_operator_new.hpp` + 39 individual test files including `test_reverb.cpp` at `-O2` and `test_plugin_scanner.cpp`):** guarded replacement allocator helpers/operators with `#if defined(__GNUC__) && !defined(__clang__)` `__attribute__((noinline))` so GCC cannot inline `std::free`/`std::malloc` into `operator new`/`delete` callers, leaving `-Wmismatched-new-delete` active everywhere in `src/` and `tests/` and keeping Clang and MSVC `/W4 /WX` completely untouched.
2. **`-Werror=array-bounds` (7 TUs: `src/juce/pd_amxd.cpp:319`, `src/adi/ui/note_edits.hpp:95`, `tests/test_auto_warp.cpp:73`, `test_edit_placement.cpp:322`, `test_freeze_commands.cpp:464`, `test_gesture_playback.cpp:432`, `test_sampler.cpp:190`):** replaced single-element `std::vector` initializer-list assignment with `push_back`/`assign`.
3. **`-Werror=maybe-uninitialized` (2 `src/` TUs: `src/adi/clip_commands.cpp:506`, `src/adi/return_send_tap.cpp:52-68`):** avoided GCC 12 `-O3` false positives on conditional/reused `std::optional<std::int64_t>`.
4. **`-Werror=stringop-overflow=` (`src/adi/audio/mp4_aac.cpp:43-45`):** replaced `b.resize(b.size() + n, 0)` in `zeros()` with `reserve` + `push_back` loop.
5. **`-Werror=unused-result` (`tests/test_project_replace.cpp:289,292`):** checked POSIX pipe `read`/`write` return values under `_FORTIFY_SOURCE`.

| Compiler & Build Type | `-DADI_WERROR=ON` Full Tree | Full Headless `ctest -LE performance` (278 suites) | Acceptance (`adi_acceptance_wts01`) | JUCE TUs (`note_edits.hpp`) |
|---|---|---|---|---|
| **GCC 12.4.0 Release (`-O3 -DNDEBUG`)** | **PASS** (0 warnings, all 759+ targets; also `test_reverb.cpp` `-O2` PASS; also `test_stack_model.cpp` + `mp4_aac`/`clip_commands`/`return_send_tap` with `-D_GLIBCXX_ASSERTIONS` PASS) | **277 / 278 PASS**, 1 SKIP (`adi_loudness_ffmpeg_tests`), **0 FAIL** (225.28 s + 288.41 s) | **PASS** (10.68 s) | — |
| **GCC 12.4.0 Debug (`-g0`)** | **PASS** (0 warnings, all targets) | **277 / 278 PASS**, 1 SKIP (`adi_loudness_ffmpeg_tests`), **0 FAIL** (316.65 s + half 2 + 119.96 s) | **PASS** (44.89 s) | **PASS** (3/3, 0 warnings: `ui_shell.cpp.o`, `ui_arrangement.cpp.o`, `test_ui_shell.cpp.o`) |
| **Clang 14.0.6 + libstdc++ 12 Debug (`-g0`)** | **PASS** (0 warnings, all targets) | **277 / 278 PASS**, 1 SKIP (`adi_loudness_ffmpeg_tests`), **0 FAIL** (306.49 s + 356.39 s + 285.81 s) | **PASS** (37.87 s) | **PASS** (3/3, 0 warnings: `ui_shell.cpp.o`, `ui_arrangement.cpp.o`, `test_ui_shell.cpp.o`) |
| **Clang 14.0.6 + libstdc++ 12 Release (`-O3 -DNDEBUG`)** | **PASS** (0 warnings, all targets) | **276 / 278 PASS**, 1 SKIP (`adi_loudness_ffmpeg_tests`), **1 pre-existing `DF-M79`** (`adi_mix_compressor_tests`, `mixview`) (172.56 s + 248.96 s) | **PASS** (10.68 s) | — |

**PR requested** for `gemini/df-e89-release-warnings` at `f944ae68`.

### Item 4: Exact configure line for a GCC Release `-Werror` CI leg

In `.github/workflows/ci.yml` (`strict` job, lines 194–202 and 636–648), add a `build_type` field (default `"Debug"`) to the `strict` matrix with a new GCC Release entry:
```json
{"name": "zero warnings + Release + hardened libstdc++ (gcc)", "os": "ubuntu-latest",
 "cxx": "g++", "harden": "-D_GLIBCXX_ASSERTIONS", "build_type": "Release"}
```
with the configure / build / test lines:
```sh
cmake -S adi_daw -B build-strict \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_C_COMPILER=gcc \
      -DCMAKE_CXX_COMPILER=g++ \
      -DCMAKE_CXX_FLAGS="-D_GLIBCXX_ASSERTIONS" \
      -DADI_WERROR=ON \
      -DADI_ACCEPTANCE=ON
cmake --build build-strict --parallel "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
ctest --test-dir build-strict -LE performance --output-on-failure \
      --parallel "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)" --timeout 600
```
Note: `-LE performance` keeps `adi_acceptance_wts01` (~10.7 s in Release) in the run while excluding `adi_builtin_realtime_tests` (labelled `performance;acceptance`, which runs its 10× `kLength=1.0` Release workload and needs a >600 s per-test timeout on 2-vCPU runners).

---

## 2026-11-26 — `walk/*` Round 20 (`walk/b13-default-track-numbers` `ad05c4bf`)

Verified updated `origin/walk/b13-default-track-numbers` head `ad05c4bf` (merged `origin/main` `bdd8926c` + 4-line `tests/test_stack_model.cpp` Debug allocation-check fix; JUCE UI files unchanged from `deb41b55` where all 7 JUCE TUs passed with 0 warnings on both compilers) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON` (headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`).

| Branch | SHA | Compiler | Warnings | Touched Suites (`ctest`, 6/6) | Acceptance (`ctest -L acceptance`) |
|---|---|---|---|---|---|
| `walk/b13-default-track-numbers` | `ad05c4bf` | GCC 12.4.0 | 0 | **PASS** (6/6, 38.51 s: `adi_project_bootstrap_tests` 0.39 s, `adi_track_recording_tests` 0.56 s, `adi_ui_seams_tests` 10.30 s, `adi_ui_document_tests` 18.40 s, `adi_ui_stack_model_tests` 2.66 s, `adi_separated_stems_tests` 6.18 s) | **PASS** (2/2, 296.71 s: `adi_builtin_realtime_tests` 255.00 s, `adi_acceptance_wts01` 41.71 s) |
| `walk/b13-default-track-numbers` | `ad05c4bf` | Clang 14.0.6 + libstdc++ 12 | 0 | **PASS** (6/6, 36.10 s: `adi_project_bootstrap_tests` 0.40 s, `adi_track_recording_tests` 0.60 s, `adi_ui_seams_tests` 9.73 s, `adi_ui_document_tests` 16.88 s, `adi_ui_stack_model_tests` 2.55 s, `adi_separated_stems_tests` 5.91 s) | **PASS** (2/2, 269.41 s: `adi_builtin_realtime_tests` 231.73 s, `adi_acceptance_wts01` 37.67 s) |

No findings on `walk/b13-default-track-numbers` (`ad05c4bf`).

---

## 2026-11-26 — `walk/*` Round 19 (`walk/b13-default-track-numbers` `deb41b55`)

Verified `origin/walk/b13-default-track-numbers` at `deb41b55` under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON` (headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), plus all 7 touched JUCE UI translation units with `-DADI_WITH_JUCE=ON -DADI_WERROR=ON`.

| Branch | SHA | Compiler | Warnings | Touched Suites (`ctest`, 6/6) | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) |
|---|---|---|---|---|---|---|
| `walk/b13-default-track-numbers` | `deb41b55` | GCC 12.4.0 | 0 | **PASS** (6/6, 36.71 s: `adi_project_bootstrap_tests`, `adi_track_recording_tests`, `adi_ui_seams_tests` 10.14 s, `adi_ui_document_tests` 17.87 s, `adi_ui_stack_model_tests` 2.74 s, `adi_separated_stems_tests` 4.98 s) | **PASS** (2/2, 299.89 s: `adi_builtin_realtime_tests` 257.43 s, `adi_acceptance_wts01` 42.45 s) | **PASS** (7/7, 0 warnings: `ui_main.cpp.o`, `ui_mix_analysers.cpp.o`, `ui_mix_focus.cpp.o`, `ui_mixview.cpp.o`, `ui_shell.cpp.o`, `ui_stack.cpp.o`, `test_ui_shell.cpp.o`) |
| `walk/b13-default-track-numbers` | `deb41b55` | Clang 14.0.6 + libstdc++ 12 | 0 | **PASS** (6/6, 36.32 s: `adi_project_bootstrap_tests`, `adi_track_recording_tests`, `adi_ui_seams_tests` 9.65 s, `adi_ui_document_tests` 17.27 s, `adi_ui_stack_model_tests` 2.52 s, `adi_separated_stems_tests` 5.71 s) | **PASS** (2/2, 275.39 s: `adi_builtin_realtime_tests` 236.71 s, `adi_acceptance_wts01` 38.67 s) | **PASS** (7/7, 0 warnings: `ui_main.cpp.o`, `ui_mix_analysers.cpp.o`, `ui_mix_focus.cpp.o`, `ui_mixview.cpp.o`, `ui_shell.cpp.o`, `ui_stack.cpp.o`, `test_ui_shell.cpp.o`) |

No findings on `walk/b13-default-track-numbers` (`deb41b55`).

### Also completed before pausing for `walk/b13`: 7 waiting after-3-December `engine/*` stacks

Checked with `-DADI_WERROR=ON` (Pd on, JUCE off; pre-DF-M62 bases patched locally in `FloatRealTransform.h:61` only to see past it, reverted immediately; pre-DF-E69 bases checked via touched `.o` targets on Clang 14):

| Branch | SHA | Base | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Notes |
|---|---|---|---|---|---|
| `engine/df-e17a-move-overlap` | `98ee01f8` | `01c70983` | **PASS** (`adi_clip_edit_tests` PASS; `ui_shell.cpp.o` JUCE 0 warnings; `adi_ui_seams_tests` only hits pre-DF-E76 `-fsanitize-trap=signed-integer-overflow` on base) | **PASS** (2/2: `adi_clip_edit_tests` 16.56 s, `adi_ui_seams_tests` 9.21 s; `ui_shell.cpp.o` JUCE 0 warnings) | Clean; rebase picks up landed `DF-E76`. |
| `engine/tm-tt01-tempo-ramps-current` | `7c37df25` | `dbf98b0c` | **PASS** (11/11 touched suites, 50.92 s, 0 warnings across 41 files) | **27/31 touched `.o` PASS (0 warnings)**; 4 TUs (`freeze_commands`, `clip_playback`, `midi_clips`, `automation_clips`) only hit pre-DF-E69 base (`timeline_clips.hpp:13` / `midi_clips.cpp:840`, fixed on `main`) | 0 warnings introduced by branch. |
| `engine/srf08-mcu-vpot-wire` | `5f41d14d` | `73f13028` | **PASS** (`adi_mcu_fader_tests` 0.09 s, DF-M62 patched locally) | **PASS** (`adi_mcu_fader_tests` 0.06 s, DF-M62 patched locally) | Clean on both compilers. |
| `engine/tm-ic04-compound-file` | `3ff8ba64` | `73f13028` | **PASS** (`adi_compound_file_tests` 0.17 s, DF-M62 patched locally) | **PASS** (2/2 touched `.o`, 0 warnings; full link blocked only by pre-DF-E69 base) | Clean. |
| `engine/tm-ls03-midi-transport-edges` | `eb545c1e` | `87ea349c` | **PASS** (2/2: `adi_time_base_tests` 4.65 s, `adi_midi_sync_wire_tests` 0.01 s; DF-M62 patched locally) | **PASS** (6/6 touched `.o`, 0 warnings; full link blocked only by pre-DF-E69 base) | Clean. |
| `engine/tm-ic02-smf-codec` | `ec515123` | `73f13028` | **PASS** (`adi_smf_tests` 0.01 s, DF-M62 patched locally) | **PASS** (2/2 touched `.o`, 0 warnings; full link blocked only by pre-DF-E69 base) | Clean. |
| `engine/dev04-drum-pad-routing` | `b1b50df2` | `73f13028` | **PASS** (`adi_device_ops_tests` 2.04 s, DF-M62 patched locally) | **PASS** (2/2 touched `.o`, 0 warnings; full link blocked only by pre-DF-E69 base) | Clean. |

(Note: `2026-11-27-gemini-basics.md` read from `origin/win/sanity-1126`; moving to Item 3 `DF-E89` loan `gemini/df-e89-release-warnings` next, continuing to check `origin/walk/*`, `origin/basics/*`, and `origin/land/*` first before every step.)

---

## 2026-11-26 — Closing Rule / Queue Item 11 (Clang 14.0.6 + libstdc++ 12 ASan + LSan + UBSan on `origin/main` `2b1f777f`)

Completed the second compiler leg of Standing Queue Item 11: all **278** headless suites (`-LE performance`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`) under **Clang 14.0.6 + libstdc++ 12** with `-O1 -g1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined -DADI_WERROR=ON`, `ASAN_OPTIONS=detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1`, `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` on `origin/main` `2b1f777f` (identical source tree to `5ebc7453`). All 479 core/helper targets built with **0 warnings**.

| Outcome | Count | Details |
|---|---|---|
| **PASS (ASan + LSan + UBSan)** | **271 / 278** | 270 within 180 s + `adi_history_retention_fuzz_tests` PASS in 286.74 s (`detect_leaks=1`). Includes `adi_acceptance_wts01` (31.13 s) and **all 23 Pd suites with `detect_leaks=1`** — confirming landed `DF-E67 (b)` completely resolved the prior 23-suite `canvas_setargs` LSan leak. |
| **SKIP** | **1 / 278** | `adi_loudness_ffmpeg_tests` (no `ffmpeg` binary in VM). |
| **PASS (ASan + UBSan, `detect_leaks=0`); system LSan only** | **4 / 278** | `adi_progressive_decode_tests` (8.37 s), `adi_mp4_aac_tests` (0.79 s), `adi_ni_stems_tests` (5.99 s), `adi_aac_import_tests` (1.31 s): 0 ASan/UBSan errors; same Ubuntu 24.04 system `dlopen("libavcodec.so.60")` `call_init` LSan report via `src/adi/audio/aac_ffmpeg.inc:51` as in the GCC 12 ASan sweep. |
| **FAIL (known `DF-M79`, sharpened)** | **1 / 278** | `adi_mix_compressor_tests`: 0 ASan/LSan/UBSan reports; fails `neutral path preserves signed zero and subnormal programme` (196 checks, 1 failure) because Clang 14 folds `gr == 1.f ? right : right * gr` (`src/adi/mix/compressor/Core.cpp:467-468`) into unconditional `mulss` inside `FlushDenormals` **at `-O1` as well as `-O2`/`-O3`**. |
| **FAIL (NEW UBSan finding)** | **1 / 278** | `adi_pd_object_walk_tests` — `float-cast-overflow` UB in `canvas_connect` (`pd-loader-fixed/g_editor.c:4567:51`), caught by Clang 14 UBSan (GCC 12 `-fsanitize=undefined` omits `float-cast-overflow` by default). See Finding below. |

### New Finding on `origin/main` (`2b1f777f` / `5ebc7453`) under Clang 14 UBSan

- **Undefined behavior (`float-cast-overflow`) in Pure Data `canvas_connect` on untrusted `.pd` patch input (`src/juce/pd_loader_fix.cmake:291-317` / generated `pd-loader-fixed/g_editor.c:4567:51`):**
  - `canvas_connect(t_canvas *x, t_floatarg fwhoout, t_floatarg foutno, t_floatarg fwhoin, t_floatarg finno)` immediately executes `int whoout = fwhoout, outno = foutno, whoin = fwhoin, inno = finno;` **before** ADI's `DEV-09 PD2` bounds checks (`pd_loader_fix.cmake:299-314`).
  - When `testASeededFuzzOfPatchTextNeverCrashes()` (`tests/test_pd_object_walk.cpp:447`) opens a fuzzed `.pd` patch with `1e+21` in a `#X connect` line, Clang 14 UBSan aborts:
    ```
    pd-loader-fixed/g_editor.c:4567:51: runtime error: 1e+21 is outside the range of representable values of type 'int'
        #0 in canvas_connect pd-loader-fixed/g_editor.c:4567:51
        #1 in mess_dispatch third_party/libpd/pure-data/src/m_dispatch.h:120:21
        #7 in adi::device::LibPdEngine::open src/juce/pd_engine.cpp:355:14
        #8 in testASeededFuzzOfPatchTextNeverCrashes tests/test_pd_object_walk.cpp:447:18
    ```
  - On x86_64 out-of-range float-to-`int` yields `INT_MIN` (caught accidentally by `whoin < 0`), whereas on ARM64 `fcvtzs` saturates positive overflow to `INT_MAX`. Guarding `fwhoout`, `foutno`, `fwhoin`, `finno` for finite values in `[0, INT_MAX]` before casting to `int` inside `src/juce/pd_loader_fix.cmake` eliminates the UB portably.
  - **Owner:** `devices` (`src/juce/pd_loader_fix.cmake:291-317`).
  - **Smallest repro:** Configure with Clang 14.0.6 `-fsanitize=undefined -fno-sanitize-recover=undefined -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`, build `adi_pd_object_walk_tests`, run `./adi_pd_object_walk_tests`.

---

## 2026-11-26 — Closing Rule (`origin/main` `2b1f777f`: `#790` `win/df-w52-w57` + `#791`)

Verified `origin/main` at `2b1f777f` (merging `#790` `468402f9`, fixing `DF-W52` plug-in instrument loading/replacement and `DF-W57` empty track rename default, plus `#791`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON` (headless Pd on, JUCE off, `-DADI_ACCEPTANCE=ON`), plus all 5 touched/adjacent JUCE UI translation units with `-DADI_WITH_JUCE=ON -DADI_WERROR=ON`.

| Target | SHA | Compiler | Warnings | Touched Suites (`ctest`) | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WITH_JUCE=ON -DADI_WERROR=ON`) |
|---|---|---|---|---|---|---|
| `origin/main` (`#790` `win/df-w52-w57`) | `2b1f777f` | GCC 12.4.0 | 0 | **PASS** (2/2: `adi_ui_seams_tests` 9.90 s, `adi_ui_document_tests` 16.82 s) | **PASS** (2/2: `adi_builtin_realtime_tests` 254.59 s, `adi_acceptance_wts01` 42.87 s) | **PASS** (5/5, 0 warnings: `ui_stack.cpp.o`, `ui_shell.cpp.o`, `ui_arrangement.cpp.o`, `ui_main.cpp.o`, `test_ui_shell.cpp.o`) |
| `origin/main` (`#790` `win/df-w52-w57`) | `2b1f777f` | Clang 14.0.6 + libstdc++ 12 | 0 | **PASS** (2/2: `adi_ui_seams_tests` 9.32 s, `adi_ui_document_tests` 14.80 s) | **PASS** (2/2: `adi_builtin_realtime_tests` 233.10 s, `adi_acceptance_wts01` 37.78 s) | **PASS** (5/5, 0 warnings: `ui_stack.cpp.o`, `ui_shell.cpp.o`, `ui_arrangement.cpp.o`, `ui_main.cpp.o`, `test_ui_shell.cpp.o`) |

No new findings on `2b1f777f`.

---

## 2026-11-26 — Closing Rule (Full 278-suite Clang 14 Release `-O3 -DNDEBUG` `ctest` on `origin/main` `cf6d0ca4`)

Ran all **278** headless suites (`-LE performance`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`) under **Clang 14.0.6 + libstdc++ 12 Release (`-O3 -DNDEBUG -DADI_WERROR=ON`)** on `origin/main` (`cf6d0ca4`).

| Outcome | Count | Details |
|---|---|---|
| **PASS** | **276 / 278** | Includes `adi_acceptance_wts01` (11.30 s), all Pd/DSP/engine/scanner/history/Mix suites except `adi_mix_compressor_tests`. Total wall time 476.69 s (`-j 2`). |
| **SKIP** | **1 / 278** | `adi_loudness_ffmpeg_tests` (no `ffmpeg` binary in VM). |
| **FAIL** | **1 / 278** | `adi_mix_compressor_tests` — 196 checks, **1 failure** (see Finding below). |

### Finding on `origin/main` (`cf6d0ca4`) under Clang 14 Release (`-O2` / `-O3`)

- **`adi_mix_compressor_tests` fails in Clang 14.0.6 `-O2` and `-O3` (even with `-ffp-contract=off`): `src/adi/mix/compressor/Core.cpp:467-468` flushes subnormal `float` input `0x00000001` (`denorm_min()`) to `0x00000000` on the unity-gain neutral path (`tests/test_mix_compressor.cpp:407-408`):**
  - `Core.cpp:522` enables x86 MXCSR FTZ+DAZ via `filters::FlushDenormals flush;`, while `Core.cpp:467-468` relies on `float outR = gr == 1.f ? right : right * gr;` to bypass multiplication at unity gain.
  - At `-O2` and `-O3`, Clang 14 / LLVM optimizes `gr == 1.f ? right : right * gr` into unconditional `mulss` (`right * gr`), assuming default IEEE-754 semantics where `x * 1.0f` is bit-identical to `x`. With MXCSR DAZ+FTZ active, `mulss(denorm_min, 1.0f)` flushes `0x00000001` to `0x00000000` (`-0.0f` `0x80000000` is preserved; passes under GCC 12 `-O3` and Clang 14 Debug `-O0`).
  - **Owner:** `mixview` (`src/adi/mix/compressor/Core.cpp`).
  - **Smallest repro:**
    ```sh
    clang++-14 --gcc-toolchain=/home/antigravity/gcc12-toolchain -std=c++20 -O2 -DNDEBUG -ffp-contract=off \
      -Iadi_daw/src -Iadi_daw/third_party/json/include \
      adi_daw/tests/test_mix_compressor.cpp adi_daw/src/adi/mix/compressor/Core.cpp -o /tmp/test_mc && /tmp/test_mc
    # FAIL neutral path preserves signed zero and subnormal programme
    # Mix compressor: 196 checks, 1 failures; 643072 compared samples; audio allocations 0/0
    ```

---

## 2026-11-26 — Closing Rule (Full-tree Release `-O3 -DNDEBUG -DADI_WERROR=ON` sweep on `origin/main` `cf6d0ca4`)

Swept all **757** headless translation units (**473** core/library TUs + **284** test TUs, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** in `CMAKE_BUILD_TYPE=Release` (`-O3 -DNDEBUG`) with `-DADI_WERROR=ON`.

| Compiler | Core TUs (473) | Test TUs (284) | Acceptance (`adi_acceptance_wts01`) | Summary |
|---|---|---|---|---|
| **Clang 14.0.6 + libstdc++ 12 (`-O3 -DNDEBUG -DADI_WERROR=ON`)** | **473 / 473 PASS** (0 warnings) | **284 / 284 PASS** (0 warnings) | **PASS** (10.19 s; note: Release `adi_builtin_realtime_tests` runs full 10× `kLength=1.0` timed workload and exceeded the 600 s shell ceiling while actively running at 99.5% CPU; CTest timeout is 900 s) | **757 / 757 CLEAN — 0 warnings.** |
| **GCC 12.4.0 (`-O3 -DNDEBUG -DADI_WERROR=ON`)** | **469 / 473 PASS** (4 failed) | **234 / 284 PASS** (50 failed) | Blocked by 4 `adi_core` TUs | **703 / 757 clean; 54 TUs fail** across 5 warning classes (extends `DF-E89`, full breakdown below). |

### GCC 12.4.0 Release (`-O3 -DNDEBUG -DADI_WERROR=ON`) failures on `origin/main` (`cf6d0ca4`)

Smallest repro for any TU below:
```sh
cmake -S adi_daw -B build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc-12 -DCMAKE_CXX_COMPILER=g++-12 \
  -DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON
cmake --build build-rel --target <target>
```

1. **`-Werror=mismatched-new-delete` (44 test TUs, 0 `src/` TUs — same class as `DF-M77` / `DF-E89`):** inline `operator delete(...) { std::free(p); }` inlined into STL destructors while `operator new` is not inlined.
   - **Shared header (7 test TUs; owner: `engine` / `devices`):** `tests/replace_operator_new.hpp:43` (`test_builtin_devices.cpp`, `test_clip_envelopes.cpp`, `test_freeze_commands.cpp`, `test_midi_capture.cpp`, `test_scala_import.cpp`, `test_send_automation.cpp`, `test_warp_playback.cpp`).
   - **37 individual test files (owners: `engine`, `engine-win`, `mixview`, `devices`):** `test_analysis_cache_trim.cpp:43`, `test_analysis_comparison.cpp:34`, `test_audio_recording.cpp:29`, `test_bypass_delay.cpp:23`, `test_clip_candidate_ready.cpp:33`, `test_clip_playback.cpp:41`, `test_colorcab.cpp:19`, `test_cue_monitor.cpp:21`, `test_dsp.cpp:58`, `test_external_tempo.cpp:26,28`, `test_gesture_graph.cpp:41`, `test_host.cpp:44`, `test_loudness.cpp:48`, `test_midi_clips.cpp:42`, `test_midi_controllers.cpp:37`, `test_mix_compressor.cpp:43`, `test_mix_deesser.cpp:35`, `test_mix_eq_chain.cpp:43`, `test_mix_focus.cpp:1325`, `test_mix_gate.cpp:37`, `test_note_overlap_playback.cpp:44`, `test_offline_capture.cpp:19`, `test_param_automation.cpp:51`, `test_param_live_replay.cpp:52`, `test_pcm_stream.cpp:36`, `test_pd.cpp:49`, `test_redux_pd.cpp:42`, `test_retap.cpp:45`, `test_sample_settings.cpp:33`, `test_sample_slots.cpp:25`, `test_shared_analysis.cpp:3057`, `test_spectrum_average.cpp:151`, `test_stack_model.cpp:57`, `test_strip_lane_bindings.cpp:25`, `test_transport_settings.cpp:35`, `test_triggered_scope.cpp:225`, `test_warp.cpp:33`. (Also `test_reverb.cpp:25` at `-O2`, reported in Round 15.)
2. **`-Werror=array-bounds` (7 TUs — GCC 12 `-O3` single-element `std::vector` initializer-list / `__builtin_memcpy` false positive):**
   - `src/juce/pd_amxd.cpp:319` (`f.internal = {{0, 0, 1, 0}}`, owner: `devices`).
   - `src/adi/ui/note_edits.hpp:95` (via `tests/test_ui_note_edits.cpp`, owner: `window` / `window-fn`).
   - `tests/test_auto_warp.cpp:73`, `tests/test_edit_placement.cpp:322`, `tests/test_freeze_commands.cpp:464`, `tests/test_gesture_playback.cpp:432` (owner: `engine`).
   - `tests/test_sampler.cpp:190` (owner: `devices`).
3. **`-Werror=maybe-uninitialized` (2 `src/` TUs — GCC 12 `-O3` on `std::optional<std::int64_t>`):**
   - `src/adi/clip_commands.cpp:507` (`secondId`, owner: `engine`).
   - `src/adi/return_send_tap.cpp:64` (`previous`, owner: `engine`).
4. **`-Werror=stringop-overflow=` (1 `src/` TU):**
   - `src/adi/audio/mp4_aac.cpp:44` inlined at `:205` (`sampleDescription` calling `zeros(Bytes&, 8)` after `put` realloc, owner: `engine-win`).
5. **`-Werror=unused-result` (1 test TU — already registered in `DF-E89`):**
   - `tests/test_project_replace.cpp:289,292` (unchecked POSIX `read`/`write`, owner: `window-fn`).

---

## 2026-11-26 — Closing Rule (After-3-December `PR requested` sweep, `engine` seat): 5 stack heads (`au08`, `mi04`, `tm-wt02`, `tm-wt03`)

All five branches predate `DF-M62` (`FloatRealTransform.h:61`) and `DF-E69` (Clang 14 structured-binding / `std::ranges` fixes since landed on `main`); `FloatRealTransform.h:61` was patched transiently locally only to compile past it and reverted after each branch.

| Branch | Head | Touched files | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Findings |
|---|---|---|---|---|---|
| `engine/au08-simplify-envelope` (stacked on `au03-write-guards`) | `be846d1b` | `automation_shapes.{hpp,cpp}`, `automation_splice_store.{hpp,cpp}`, `automation_recording.{hpp,cpp}`, 3 test files (+872/-43) | **PASS (3/3)** — 0 warnings (`adi_automation_splice_store_tests` 6.07 s, `adi_automation_shapes_tests` 2.35 s, `adi_automation_recording_tests` 1.20 s) | **PASS (0 warnings on all touched TUs)** (pre-DF-E69 base only) | None (rebase onto `main` before landing). |
| `engine/au08-envelope-clipboard` (stacked on `au02`) | `9ad32e5e` | `automation_shapes.{hpp,cpp}`, `automation_splice.{hpp,cpp}`, `automation_splice_store.{hpp,cpp}`, 2 test files (+479/-61) | **PASS (3/3)** — 0 warnings (`adi_automation_splice_store_tests` 7.70 s, `adi_automation_splice_tests` 0.05 s, `adi_automation_shapes_tests` 2.61 s) | **PASS (0 warnings on all touched TUs)** (pre-DF-E69 base only) | None (rebase onto `main` before landing). |
| `engine/mi04-step-scale-degrees` (includes `mi04-invert-selected-pitches`, `mi06-fit-to-scale`) | `c3b86647` | `scale_context.{hpp,cpp}`, `note_transforms.{hpp,cpp}`, `test_note_diff.cpp`, `test_scale_context.cpp` (+367/-4) | **PASS (3/3)** — 0 warnings (`adi_scale_context_tests` 0.63 s, `adi_note_transforms_tests` 2.39 s, `adi_note_diff_tests` 13.35 s) | **PASS (0 warnings on all touched TUs)** (pre-DF-E69 base only) | None (rebase onto `main` before landing). |
| `engine/tm-wt02-interior-warp-markers` | `6fa013a5` | `warp_map.{hpp,cpp}`, `test_warp.cpp`, `test_warp_playback.cpp` (+155/-3) | **PASS (2/2)** — 0 warnings (`adi_warp_playback_tests` 25.25 s, `adi_warp_tests` 6.90 s) | **PASS (0 warnings on all 3 touched TUs)** (`warp_map.cpp.o`, `test_warp.cpp.o`, `test_warp_playback.cpp.o`) | None (rebase onto `main` before landing). |
| `engine/tm-wt03-beats-zero-crossing` (includes `tm-wt03-native-warp-interpolation`) | `c52e6ccd` | `warp.cpp`, `test_warp.cpp` (+197/-16) | **PASS (2/2)** — 0 warnings (`adi_warp_playback_tests` 24.54 s, `adi_warp_tests` 6.93 s) | **PASS (0 warnings on both touched TUs)** (`warp.cpp.o`, `test_warp.cpp.o`) | None (rebase onto `main` before landing). |

---

## 2026-11-26 — Closing Rule (After-3-December `PR requested` sweep, `window` seat): `window/key-conflicts` (`cc7174a1`), `window/text-goldens` (`b88bd09a`), `window/command-palette` (`051ec6c0`)

Built all touched JUCE TUs and headless tests under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WITH_JUCE=ON -DADI_WERROR=ON`.

| Branch | Head | Touched files | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Findings |
|---|---|---|---|---|---|
| `window/key-conflicts` (stacked on `window/shortcut-sets`, WIN-05) | `cc7174a1` | `src/juce/ui_shell.{hpp,cpp}`, `tests/test_ui_shell.cpp` (+950/-55) | **PASS** (0 warnings on `ui_shell.cpp.o` & `test_ui_shell.cpp.o`) | **PASS** (0 warnings on `ui_shell.cpp.o` & `test_ui_shell.cpp.o`) | None. |
| `window/text-goldens` (WTS-03 first half) | `b88bd09a` | `tests/ui_golden_text.hpp`, `tests/test_ui_shell.cpp` (+205) | **PASS** (0 warnings on `test_ui_shell.cpp.o`) | **PASS** (0 warnings on `test_ui_shell.cpp.o`) | None. |
| `window/command-palette` (WIN-06) | `051ec6c0` | `src/adi/ui/fuzzy_match.hpp`, `src/juce/ui_palette.{hpp,cpp}`, `src/juce/ui_shell.{hpp,cpp}`, `tests/test_ui_shell.cpp`, `tests/test_ui_window_state.cpp` (+584/-7) | **PASS** (0 warnings on `ui_palette.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`; `adi_ui_window_state_tests` 0.19 s PASS) | **PASS** (0 warnings on `ui_palette.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`; `adi_ui_window_state_tests` 0.21 s PASS) | None. |

---

## 2026-11-26 — Closing Rule (After-3-December `PR requested` sweep, `engine-win` stacks): `engine-win/export-profile-validation` (`2b3b7e5c`), `engine-win/source-hash-flac-proof` (`ab4fab82`)

Both branches predate `DF-M62` (`FloatRealTransform.h:61`) and `DF-E69` (Clang 14 structured-binding / `std::ranges` fixes since landed on `main`); `FloatRealTransform.h:61` was patched transiently locally only to compile past it and reverted immediately afterwards.

| Branch | Head | Touched scope | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Findings |
|---|---|---|---|---|---|
| `engine-win/export-profile-validation` (includes `export-slice-readback`, `export-conditional-normalization`, `export-cycle-and-matrix`, `export-windowed-delivery`, and all 6 export codecs) | `2b3b7e5c` | 37 files / +5,832 lines (`aiff/flac/mp3/opus/vorbis_writer`, `delivery_src`, `after_export`, `quantizer`, `normalization`, `queue`, tests) | **FAIL (`-Werror=unused-function` in `test_render_queue.cpp:827,873`)** — all 12 export `src/adi/...` TUs compile with 0 warnings; `adi_wav_file_tests` (2.54 s), `adi_material_commands_tests` (1.38 s), `adi_normalization_tests` (4.64 s), `adi_ni_stems_tests` (5.68 s) PASS; `adi_render_queue_tests` passes **633/0** at runtime when built with `-Wno-unused-function`. | **FAIL (`-Werror,-Wunused-function` in `test_render_queue.cpp:827,873`)** — all 12 export `src/adi/...` TUs compile with 0 warnings (pre-DF-E69 base `project_files.cpp`/`param_ops.cpp`/`timeline_clips.hpp` prevents linking until rebased on `main`). | **Real Linux `-Werror` + dead-test blocker** (see Finding below). |
| `engine-win/source-hash-flac-proof` | `ab4fab82` | 22 files (`source_hash_memo.{hpp,cpp}`, `flac_writer`, `quantizer`, `test_source_hash_memo.cpp`) | **PASS (6/6)** — 0 warnings (`adi_source_hash_memo_tests`, `adi_wav_file_tests`, `adi_normalization_tests`, `adi_render_queue_tests`, `adi_decode_tests`, `adi_pcm_stream_tests`). | **PASS (0 warnings on touched TUs)** (`source_hash_memo.cpp.o`, `test_source_hash_memo.cpp.o`; pre-DF-E69 base). | Clean (needs rebase onto `main` for `DF-M62`/`DF-E69` before landing). |

### Finding on `engine-win/export-profile-validation` (`2b3b7e5c`)

- **`adi_daw/tests/test_render_queue.cpp:827:6` (`explicitDirectTaps`) and `:873:6` (`directStemBatch`) fail `-DADI_WERROR=ON` on BOTH GCC 12.4.0 and Clang 14.0.6 (`-Werror=unused-function`) — and neither test is ever called from `main()`:**
  - MSVC `/W4 /WX` does not emit `C4505` for uncalled functions inside an anonymous namespace, hiding the issue on Windows; both Linux compilers reject it under `-DADI_WERROR=ON`, and both test functions (`explicitDirectTaps` and `directStemBatch`) are dead code never executed in `adi_render_queue_tests`.
  - **Owner:** `engine-win` (`tests/test_render_queue.cpp`).
  - **Smallest repro:**
    ```sh
    git checkout 2b3b7e5c
    cmake -S adi_daw -B build -G Ninja -DADI_WERROR=ON -DADI_WITH_JUCE=OFF
    cmake --build build --target adi_render_queue_tests
    ```

---

## 2026-11-26 — Closing Rule (`land/*` stack): `land/walk-1126e` (`4de90ea5`)

Verified win's combined landing stack (`walk/a28-vblank-window-open` + `walk/a31-plugin-tables-per-tick` + `walk/b12-play-start-dropout` + `walk/b14-clip-rename`) under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** (`-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`), plus all four touched JUCE TUs under `-DADI_WITH_JUCE=ON -DADI_WERROR=ON`.

| Branch | Head | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Acceptance (`ctest -L acceptance`) | JUCE TUs (`-DADI_WERROR=ON`) |
|---|---|---|---|---|---|
| `land/walk-1126e` | `4de90ea5` | **PASS** (0 warnings; `adi_mix_document_tests` 7.32 s, `adi_mix_parameter_feed_tests` 1.52 s, `adi_session_tests` 1.19 s, `adi_ui_document_tests` 16.14 s) | **PASS** (0 warnings; `adi_mix_document_tests` 6.69 s, `adi_mix_parameter_feed_tests` 3.89 s, `adi_session_tests` 1.26 s, `adi_ui_document_tests` 14.22 s) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 252.10 s / 231.37 s; `adi_acceptance_wts01` 42.29 s / 37.97 s) | **PASS** on both (`ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`, `test_mix_pipeline_document.cpp.o` — 0 warnings) |

---

## 2026-11-26 — Item 5 (Standing Queue Item 15): `REGISTER-AUDIT` — second check of engine's landed DF-E rows on `origin/main` (`18fcc6fd`)

Audited all 19 rows named in `2026-11-22-gemini-queue.md` item 15 (`DF-E1, E3, E4, E7, E9, E13, E14, E15, E18, E26 (a, b), E27 (a-d), E29 (a-d), E48, E49`) directly against the commits, production source, and tests currently on `origin/main` (`18fcc6fd`). Every headless suite named below also passed on `main` across our GCC 12 `-Werror`, ASan+LSan+UBSan (Item 11), TSan (Item 12), and `-D_GLIBCXX_DEBUG` (Item 13) sweeps.

| Row | Commit on `main` (PR) | Test on `origin/main` | Verdict & residual |
|---|---|---|---|
| **DF-E1** | `55fd8bbd` + `9cc16085` (via `#696` `054eeb00` / `e8b6ee36`) | `exactLinearEnd` (`test_clip_details.cpp:119`), `absoluteLinearEndSamples` (`test_clip_playback.cpp`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E3** | `83cca8a5` (`#696` `054eeb00`) | `poolBounds` (`test_progressive_decode.cpp:284`) + `ProgressiveFile::~ProgressiveFile` (`progressive_decode.cpp:71-78`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E4** | `47243494` (`#696` `054eeb00`) | `vanishedDirectoryKeepsSiblings`, `failedCommitReleasesStagedHashes` (`test_library.cpp:339,358`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E7** | `f6215fb1` (via `#696` `054eeb00` / `e8b6ee36`) | `clipEditBoundaries` (`test_edit_plan.cpp:308`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E9** | `ab5feee1` (via `#696` `054eeb00` / `e8b6ee36`) | `forwardCompatibleUndo` (`test_automation_range_undo.cpp:42`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E13** | `f3656b3a` (via `#685` `5acebf6b` / `548f8856`) | `exactBoundaries` (`test_automation_splice_store.cpp:242`) + `test_automation_splice.cpp` | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E14** | `9aa23bec` (via `#685` `5acebf6b` / `548f8856`) | `childlessRoots`, `legacyOrigin` (`test_history_move.cpp:518,557`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E15** | `f60f7f53` (`#685` `5acebf6b`) | `transitions` (`test_quiet_gesture.cpp:207-230`) + `transitionStatus` (`quiet_gesture.cpp:8-14`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E18 (a–f)** | `f28eacd0` (`#685` `5acebf6b`) | (a) `switchToBranch` `keepBranchTip` (`history.cpp:630-635`); (b) `tipOf` `COUNT(*)` bound (`history.cpp:171-175`); (c) `opsApplied = ops.size()` (`history.cpp:413,461`); (d) `true_peak.cpp` `std::isfinite` + `test_dsp.cpp:1654`; (e) `marker_ops.cpp:19-22` + `test_markers.cpp`; (f) single `src/adi/clip_image.cpp` | **Confirmed met (all 6 sub-parts).** None. (Already in `DEFERRED.md` Done.) |
| **DF-E26 (a, b)** | `a548544d` (`#685` `5acebf6b`) | (a) `undoneHead` (`test_history_compaction.cpp:260-276`); (b) `connectedRedo` (`test_history_compaction.cpp:307-325`) + unique ordinal suffix loop (`history_archive.cpp:180-191`) | **Confirmed met for (a) & (b).** Residual: only **(c)** (abandoned-branch budget rule, win/director policy item, already noted open in `DEFERRED.md`). |
| **DF-E27 (a)** | `2accc015` (via `#685` / `#696` `e8b6ee36`) | `shortenedFade` (`test_clip_playback.cpp:287`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E27 (b)** | `25ba8fce` (`#685` `5acebf6b`) | `endSourceClocks` (`test_clip_playback.cpp:847`) + `test_sample_defaults.cpp` | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E27 (c)** | `4f7815a3` (via `#685` `5acebf6b` / `548f8856`) | `queuedNoteAtSwap` (`test_midi_clock_continuity.cpp:250`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E27 (d)** | `2414ac7c` (`#685` `5acebf6b`) | `testEphemeralSkipped` (`test_history.cpp:467`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E29 (a–d)** | `dfab28af` (via `#685` `5acebf6b` / `548f8856`) | (a, b) `receivingLoopClock` (`test_transport_settings.cpp:140-175`); (c) drain-adopted + structural preview + cancel (`test_clap.cpp:3405-3441`); (d) rounded 117 BPM bar boundary at 48 kHz & 44.1 kHz (`test_clap.cpp:3444-3473`, `src/juce/vst3_probe.cpp:1124-1166`) | **Confirmed met for (a)–(d).** Note: VST3 half of (d) lives in `vst3_probe.cpp` (Windows/JUCE probe, not headless CTest). Residual: **(e)** was answered by `ADR-0255 d7 (b)` (MIDI keeps upstream physical latency when Delay Compensation is off) — ready to move whole `DF-E29` to Done once (e)'s ruling/test is recorded. |
| **DF-E48** | `c5f4ae0c` (`#696` `054eeb00`) | `scopesOnlyPlayingAssets` (`test_freeze_capture.cpp:126`), `mutedMidiDoesNotForward` (`test_freeze_commands.cpp:453`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |
| **DF-E49** | `b57638c8` (`#696` `054eeb00`) | `concurrentFaultRemainsLatched` (`test_gesture.cpp`) | **Confirmed met.** None. (Already in `DEFERRED.md` Done.) |

---

## 2026-11-26 — Item 5 (Standing Queue Item 14): `FUZZ` (`adi_fuzz_blob` & `adi_fuzz_textproj`) on `origin/main` (`18fcc6fd`)

Configured and built `adi_fuzzers` under **Clang 14.0.6 + libstdc++ 12** (`-DADI_BUILD_FUZZERS=ON -DADI_WERROR=ON -DADI_WITH_PD=OFF -DADI_WITH_JUCE=OFF`; real libFuzzer + ASan + UBSan via `libclang_rt.fuzzer-x86_64.a`). Ran both targets with 2 parallel workers (`-jobs=2 -workers=2 -max_total_time=300 -print_final_stats=1`).

| Target | Seed corpus | CPU-time (2 workers) | Executions | Avg exec/s | Coverage (`cov` / `ft`) | Final corpus | Peak RSS | Crashes / Reports |
|---|---|---|---|---|---|---|---|---|
| `adi_fuzz_blob` (`src/adi/blob.cpp`) | 18 generated seeds (`fuzz_seeds.py`) | **602 CPU-s** (`0.17 CPU-h`, 301 s wall × 2) | **7,553,439** (3,572,627 + 3,980,812) | 11,869 / 13,225 | `cov: 1868` / `ft: 4405` | 46 units / 9,636 B | 514 MB | **0 crashes, 0 ASan/UBSan/invariant failures** |
| `adi_fuzz_textproj` (`src/adi/textproj.cpp`) | Fresh corpus (all P1–P8 properties) | **602 CPU-s** (`0.17 CPU-h`, 301 s wall × 2) | **328,315** (164,760 + 163,555) | 547 / 543 | `cov: 3785` / `ft: 19896` | 1,016 units / 45 KB | 487 MB | **0 crashes, 0 ASan/UBSan/property failures** |
| **Total** | — | **1,204 CPU-s (`0.33 CPU-h`)** | **7,881,754** | — | — | — | — | **0 crashes** |

---

## 2026-11-26 — Item 1 (`walk/*` Round 18): `walk/a31-plugin-tables-per-tick` (`674d6863`)

Built under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`, plus targeted JUCE `-DADI_WERROR=ON` compile check on `tests/test_mix_pipeline_document.cpp.o`.

| Branch | Head | Touched files | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Acceptance (`ctest -L acceptance`) | Extra checks / Findings |
|---|---|---|---|---|---|---|
| `walk/a31-plugin-tables-per-tick` | `674d6863` | `src/adi/ui/parameter_feed.{hpp,cpp}`, `tests/test_mix_parameter_feed.cpp`, `tests/test_mix_pipeline_document.cpp`, `tests/test_ui_document.cpp` | **PASS** (0 warnings; `adi_mix_parameter_feed_tests` 1.60 s, `adi_mix_document_tests` 7.90 s, `adi_ui_document_tests` 15.83 s; JUCE TU `test_mix_pipeline_document.cpp.o` 0 warnings) | **PASS** (0 warnings; `adi_mix_parameter_feed_tests` 1.37 s, `adi_mix_document_tests` 6.87 s, `adi_mix_eq_pipeline_tests` 13.07 s, `adi_ui_document_tests` 14.24 s; JUCE TU `test_mix_pipeline_document.cpp.o` 0 warnings) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 256.59 s / 233.11 s; `adi_acceptance_wts01` 41.77 s / 37.45 s) | Clean across all legs. |

---

## 2026-11-26 — Item 1 (`walk/*` Round 17): `walk/a28-vblank-window-open` (`a45b1cb4`), `walk/b12-play-start-dropout` (`05f157ec`), `walk/b14-clip-rename` (`6a4a7dbb`)

All three heads built under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`, plus targeted JUCE `-DADI_WERROR=ON` compile checks on all touched JUCE TUs.

| Branch | Head | Touched files | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Acceptance (`ctest -L acceptance`) | Extra checks / Findings |
|---|---|---|---|---|---|---|
| `walk/a28-vblank-window-open` | `a45b1cb4` | `src/juce/ui_shell.{hpp,cpp}`, `tests/test_ui_shell.cpp` | **PASS** (0 warnings; headless + JUCE TUs `ui_shell.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **PASS** (0 warnings; headless + JUCE TUs `ui_shell.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 252.39 s / 255.38 s; `adi_acceptance_wts01` 41.34 s / 38.19 s) | Clean across all legs. |
| `walk/b12-play-start-dropout` | `05f157ec` | `src/adi/engine/session.{hpp,cpp}`, `tests/test_ui_document.cpp` | **PASS** (0 warnings; `adi_session_tests` 1.19 s, `adi_ui_document_tests` 15.87 s) | **PASS** (0 warnings; `adi_session_tests` 1.20 s, `adi_ui_document_tests` 14.54 s) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 250.73 s / 229.66 s; `adi_acceptance_wts01` 41.11 s / 37.37 s) | Clean across all legs. |
| `walk/b14-clip-rename` | `6a4a7dbb` | `src/juce/ui_arrangement.{hpp,cpp}`, `src/juce/ui_shell.cpp`, `tests/test_ui_shell.cpp` | **PASS** (0 warnings; headless + JUCE TUs `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o` 0 warnings) | **PASS** (0 warnings; headless + JUCE TUs `ui_arrangement.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o` 0 warnings) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 258.98 s / 234.55 s; `adi_acceptance_wts01` 42.83 s / 37.87 s) | Clean across all legs. |

---

## 2026-11-26 — Item 1 (`walk/*` Round 16): `walk/a27-window-teardown-crash` (`a27380b5`), `walk/a7-oneshot-in-browser` (`fab2a702`)

Both heads built under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`, plus targeted JUCE `-DADI_WERROR=ON` compile checks on all touched JUCE TUs.

| Branch | Head | Touched files | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Acceptance (`ctest -L acceptance`) | Extra checks / Findings |
|---|---|---|---|---|---|---|
| `walk/a27-window-teardown-crash` | `a27380b5` | `src/juce/ui_main.cpp`, `src/juce/window_release.hpp`, `tests/test_ui_shell.cpp` | **PASS** (0 warnings; headless + JUCE TUs `ui_main.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **PASS** (0 warnings; headless + JUCE TUs `ui_main.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 251.45 s / 229.73 s; `adi_acceptance_wts01` 41.16 s / 38.07 s) | Clean across all legs. |
| `walk/a7-oneshot-in-browser` | `fab2a702` | `src/adi/builtin_insert.cpp`, `tests/test_builtin_devices.cpp`, `src/juce/ui_browser.{hpp,cpp}`, `tests/test_ui_shell.cpp` | **PASS** (0 warnings; `adi_builtin_devices_tests` 3.97 s PASS; JUCE TUs `ui_browser.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **PASS** (0 warnings; `adi_builtin_devices_tests` 3.87 s PASS; JUCE TUs `ui_browser.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 250.84 s / 230.20 s; `adi_acceptance_wts01` 41.51 s / 37.14 s) | Clean across all legs. |

---

## 2026-11-26 — Item 5 (Standing Queue Item 13): Full `-D_GLIBCXX_DEBUG` headless sweep on `origin/main` (`946db965`)

Built and ran all **277** headless CTest suites (`-LE performance`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`) on `origin/main` (`946db965`) under **GCC 12.4.0** with `-O1 -g0 -D_GLIBCXX_DEBUG`.

| Outcome | Count | Details |
|---|---|---|
| **PASS (`-D_GLIBCXX_DEBUG`, 0 aborts)** | **275 / 277** | Every non-skipped suite except `adi_link_playback_tests` (includes `adi_history_retention_fuzz_tests` 130.26 s, `adi_clip_playback_tests` 62.17 s, `adi_migrate_tests` 57.29 s, all Pd/DSP/Mix/Engine/Scanner/UI-model suites). |
| **SKIP** | **1 / 277** | `adi_loudness_ffmpeg_tests` (no `ffmpeg` binary installed in VM). |
| **FAIL (audit-hook interaction only; 0 `_GLIBCXX_DEBUG` aborts)** | **1 / 277** | `adi_link_playback_tests` (139 checks, 16 failures — see note below). |
| **`_GLIBCXX_DEBUG` container / iterator / bounds / comparator aborts** | **0 / 276** | **ZERO libstdc++ debug-mode aborts across all 276 executed headless suites.** |

### Note on `adi_link_playback_tests` under `-D_GLIBCXX_DEBUG`

- `adi_daw/tests/test_link_playback.cpp:36-43` wraps `pthread_mutex_lock`/`pthread_mutex_trylock` (`-Wl,--wrap=pthread_mutex_lock`) and counts any lock taken while `adi::audio::onAudioThread` is true (`Audit::clean()` at `:80-87`).
- Under `-D_GLIBCXX_DEBUG`, libstdc++'s `__gnu_debug::_Safe_iterator` takes its internal `_Safe_sequence_base::_M_get_mutex()` lock whenever safe iterators are attached/detached during `std::__debug::*` container traversal inside the audio callback, causing 16 realtime-audit check failures without any `_GLIBCXX_DEBUG` error or abort. (Not a production lock bug; `adi_link_playback_tests` passes 139/139 in standard Debug, ASan+LSan+UBSan, and TSan builds.)
- Also noted during `-O1 -D_GLIBCXX_DEBUG` compilation (pre-existing GCC 12 `-Wmaybe-uninitialized` false positives on `std::optional<int64_t>` at `-O1` with `_GLIBCXX_DEBUG`, non-fatal here since `-DADI_WERROR=OFF`): `src/adi/return_send_tap.cpp:64`, `src/adi/history.cpp:252`, `src/adi/engine/automation_clips.cpp:209`.

---

## 2026-11-26 — Item 1 (`walk/*` Round 15): `walk/a24-mixview-test-clock` (`91ead564`), `walk/a25-scan-fixture-optimised` (`dff01c74`)

Both heads built under **GCC 12.4.0** and **Clang 14.0.6 + libstdc++ 12** with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`, plus targeted JUCE `-DADI_WERROR=ON` (A24) and optimised `-O2 -DNDEBUG -Werror` checks (A25).

| Branch | Head | Touched files | GCC 12.4.0 `-DADI_WERROR=ON` | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | Acceptance (`ctest -L acceptance`) | Extra checks / Findings |
|---|---|---|---|---|---|---|
| `walk/a24-mixview-test-clock` | `91ead564` | `src/juce/ui_stack.{hpp,cpp}`, `tests/test_ui_shell.cpp` | **PASS** (0 warnings; headless + JUCE TUs `ui_stack.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **PASS** (0 warnings; headless + JUCE TUs `ui_stack.cpp.o` & `test_ui_shell.cpp.o` 0 warnings) | **2/2 PASS** on both (`adi_builtin_realtime_tests` 252.39 s / 230.47 s; `adi_acceptance_wts01` 41.46 s / 38.79 s) | Clean across all legs. |
| `walk/a25-scan-fixture-optimised` | `dff01c74` | `tests/fixtures/scan_clap.cpp`, `tests/test_reverb.cpp` | **PASS (Debug)** — 3/3 touched (`adi_reverb_tests`, `adi_plugin_scanner_tests`, `adi_scan_self_test_tests`; both `adi_scan_clap_fixture` & `adi_scan_clap_static_fixture` built clean); **FAIL (`-O2 -Werror`, see below)** | **PASS (Debug & `-O2 -Werror`)** — 3/3 touched (`adi_reverb_tests`, `adi_plugin_scanner_tests`, `adi_scan_self_test_tests`); `scan_clap.cpp` (dynamic & static) and `test_reverb.cpp` 0 warnings at `-O2 -Werror` | **2/2 PASS** on both (`adi_builtin_realtime_tests` 250.62 s / 229.81 s; `adi_acceptance_wts01` 41.79 s / 37.79 s) | **Note (GCC 12 `-O2 -Werror`):** `tests/test_reverb.cpp:25:64` still fails GCC 12 optimised `-Werror` (see finding below). `tests/fixtures/scan_clap.cpp` passes GCC 12 `-O2 -Werror` cleanly in both dynamic and `ADI_CLAP_STATIC_FIXTURE=1` modes. |

### Finding on `walk/a25-scan-fixture-optimised` (`dff01c74`)

- **GCC 12.4.0 `-O2 -Werror` still fails on `adi_daw/tests/test_reverb.cpp:25:64` (`-Werror=mismatched-new-delete`):**
  - `void operator delete(void *p, std::size_t) noexcept { std::free(p); }` is inlined into `std::vector` destructors (`liveDefault()` at `:224,:228`, `rt60()` at `:52,:75`) while `operator new` is not inlined, triggering `-Werror=mismatched-new-delete` (same root cause as `DF-M77` in `test_shared_analysis.cpp`; pre-existing on `main`, not introduced by `dff01c74`, but relevant because A25 targets optimised `-Werror` builds of `test_reverb.cpp`).
  - **Owner:** `walk-A` / `devices` (`tests/test_reverb.cpp`).
  - **Smallest repro:**
    ```sh
    g++-12 -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -Wswitch-enum -Wshadow -Werror \
      -c adi_daw/tests/test_reverb.cpp -Iadi_daw/src -Iadi_daw/third_party/json/include -o /tmp/test_reverb.o
    ```

---

## 2026-11-26 — Item 5 (Standing Queue Item 12): TSan across all 38 threaded suites on `origin/main` (`559c528a`)

Tested all **38** threaded suites (graph workers, host, gesture, recording, decode, playback, scanner, Link, shared analysis, limiter owner, render queue, control/MCP, project replace/files) on `origin/main` (`559c528a`) with `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`.

| Compiler / Tool | Suites | Result |
|---|---|---|
| **Clang 14.0.6 + libstdc++ 12 (`-O1 -g1 -fsanitize=thread`)** | 21 / 38 linked (`adi_graph_tests`, `adi_device_host_tests`, `adi_session_tests`, `adi_realize_tests`, `adi_gesture_tests`, `adi_gesture_playback_tests`, `adi_quiet_gesture_tests`, `adi_mix_limiter_owner_tests`, `adi_render_queue_tests`, `adi_control_mcp_tests`, `adi_project_replace_tests`, `adi_project_files_tests`, `adi_recording_commands_tests`, `adi_track_recording_tests`, `adi_audio_memory_capture_tests`, `adi_decode_tests`, `adi_decode_cache_consistency_tests`, `adi_scan_self_test_tests`, `adi_scan_cache_tests`, `adi_scan_catalogue_tests`, `adi_scan_prune_tests`) | **21 / 21 PASS** (0 races, 0 deadlocks). Remaining 17 failed at link time (see Finding below). |
| **GCC 12.4.0 (`-O1 -g1 -fsanitize=thread`, dynamic `libtsan`)** | All 17 Clang-link-blocked suites (`adi_graph_workers_tests`, `adi_host_tests`, `adi_gesture_graph_tests`, `adi_link_session_tests`, `adi_link_playback_tests`, `adi_external_tempo_tests`, `adi_ui_shared_analysis_tests`, `adi_audio_recording_tests`, `adi_midi_capture_tests`, `adi_midi_capture_input_tests`, `adi_progressive_decode_tests`, `adi_pcm_stream_tests`, `adi_clip_playback_tests`, `adi_warp_playback_tests`, `adi_plugin_scanner_tests`, `adi_scan_process_tests`, `adi_scan_quarantine_tests`) | **17 / 17 PASS** (0 races, 0 deadlocks). |
| **Combined total** | **38 / 38 threaded suites** | **38 / 38 PASS — ZERO data races, ZERO deadlocks.** |

### Finding on Clang 14 TSan link (`origin/main` `559c528a`)

- **17 test binaries fail to link under Clang 14.0.6 `-fsanitize=thread` due to `multiple definition of operator new / operator delete` vs static `libclang_rt.tsan_cxx-x86_64.a(tsan_new_delete.cpp.o)`:**
  - **Locations:** `adi_daw/tests/replace_operator_new.hpp:102` (used by `adi_midi_capture_tests`, `adi_warp_playback_tests`), plus 15 individual test files with local global `operator new`/`delete` replacements (`test_graph_workers.cpp:30`, `test_host.cpp:42`, `test_gesture_graph.cpp:65`, `test_link_session.cpp:27`, `test_link_playback.cpp:62`, `test_external_tempo.cpp:34`, `test_shared_analysis.cpp:3058`, `test_audio_recording.cpp:28`, `test_midi_capture_input.cpp:17`, `test_progressive_decode.cpp:37`, `test_pcm_stream.cpp:37`, `test_clip_playback.cpp:47`, `test_plugin_scanner.cpp:32`, `test_scan_process.cpp:39`, `test_scan_quarantine.cpp:18`).
  - **Owner:** `engine` / `engine-win` / `mixview` (`replace_operator_new.hpp` + test allocation-counting harnesses).
  - **Smallest repro:**
    ```sh
    cmake -S adi_daw -B build-tsan -G Ninja -DCMAKE_CXX_COMPILER=clang++-14 \
      -DCMAKE_CXX_FLAGS_DEBUG="-O1 -g1 -fsanitize=thread" -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" \
      -DADI_WERROR=OFF -DADI_WITH_JUCE=OFF
    cmake --build build-tsan --target adi_graph_workers_tests
    ```

---

## 2026-11-26 — Item 5 (Standing Queue Item 11): Full ASan + LSan + UBSan sweep on `origin/main` (`dd80444a`)

Built and ran all **277** headless CTest suites (`-LE performance`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`) on `origin/main` (`dd80444a`) under GCC 12.4.0 (`-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer`) with `ASAN_OPTIONS=detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1` and `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`.

| Outcome | Count | Suites / Details |
|---|---|---|
| **PASS (ASan + LSan + UBSan, 0 reports, 0 leaks)** | **271 / 277** | Includes `adi_pd_engine_tests`, `adi_pd_native_devices_tests`, `adi_shaper_pd_tests`, every Pd device suite (`DF-E67 (b)` holds cleanly across the whole tree), `adi_plugin_scanner_tests`, `adi_scan_self_test_tests`, `adi_builtin_devices_tests`, and `adi_history_retention_fuzz_tests` (17,095/0, run without 180 s cap) |
| **SKIP** | **1 / 277** | `adi_loudness_ffmpeg_tests` (no `ffmpeg` binary installed in VM) |
| **FAIL (LSan only; PASS under ASan+UBSan with `detect_leaks=0`)** | **5 / 277** | 2 distinct root causes (Findings 1 & 2 below). **0 ASan errors and 0 UBSan errors across all 276 executed suites.** |

### Findings on `origin/main` (`dd80444a`)

1. **LSan leak in `adi_pd_object_walk_tests` (`169 byte(s) leaked in 5 allocation(s)`)**
   - **Location:** `adi_daw/tests/test_pd_object_walk.cpp:447` (`testASeededFuzzOfPatchTextNeverCrashes`) → `adi_daw/src/juce/pd_engine.cpp:355` (`LibPdEngine::open`) → `adi_daw/third_party/libpd/pure-data/src/g_text.c:529-536` (`canvas_msg`: `pd_new` 80 B + `clock_new` 40 B + `outlet_new` 32 B + `binbuf_new` 16 B + 1 B; self-referencing `t_message` / `t_clock` cycle left behind on a fuzzed malformed patch).
   - **Owner:** `devices` (Pd runtime / overlay; `window-fn` if Pd overlay fix).
   - **Compiler / tool:** GCC 12.4.0 ASan+LSan+UBSan (`ASAN_OPTIONS=detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1`).
   - **Smallest repro:** Build `adi_pd_object_walk_tests` with `-fsanitize=address,undefined` and run `ASAN_OPTIONS=detect_leaks=1 ./adi_pd_object_walk_tests` (passes cleanly with `detect_leaks=0`).

2. **LSan leak on repeated `dlopen`/`dlclose` of system `libavcodec`/`libavutil` (`~187,320 byte(s) leaked in 120 allocation(s)`) in 4 AAC suites**
   - **Affected suites:** `adi_progressive_decode_tests`, `adi_mp4_aac_tests`, `adi_ni_stems_tests`, `adi_aac_import_tests` (all 4 pass with `detect_leaks=0`).
   - **Location:** `adi_daw/src/adi/audio/aac_ffmpeg.inc:51-52, 90-97` (`Api()` calls `dlopen(ADI_AVCODEC_NAME, RTLD_NOW | RTLD_LOCAL)` and `~Api()` calls `dlclose(codec)` on every `ffmpeg60Available()` / `encode` / `decode` call, unloading transitive system shared libraries whose `call_init` static constructors allocate memory never freed on `dlclose`).
   - **Owner:** `engine-win` (audio / media).
   - **Compiler / tool:** GCC 12.4.0 ASan+LSan+UBSan (`ASAN_OPTIONS=detect_leaks=1`).
   - **Smallest repro:** Build `adi_mp4_aac_tests` with `-fsanitize=address,undefined` on Linux with `libavcodec60` installed and run `ASAN_OPTIONS=detect_leaks=1 ./adi_mp4_aac_tests`.

3. **Additional GCC 12 `-O1` / Release `-Werror` warnings spotted on `origin/main` (`dd80444a`) during the `-O1` ASan build**
   - `adi_daw/tests/test_cue_monitor.cpp:21:62` — `-Wmismatched-new-delete` on `void operator delete(void* p, std::size_t) noexcept { std::free(p); }` (class of `DF-M69` / `DF-M77`; owner: `engine`).
   - `adi_daw/tests/test_audio_recording.cpp:29:60` — `-Wmismatched-new-delete` on `void operator delete(void* p, std::size_t) noexcept { std::free(p); }` (class of `DF-M69` / `DF-M77`; owner: `engine-win`).
   - `adi_daw/tests/test_project_replace.cpp:289, 292` — `-Wunused-result` on `(void)::write(...)` / `(void)::read(...)` under glibc `_FORTIFY_SOURCE=2` at `-O1`/`-O2` (owner: `engine-win` / `window-fn`).

---

## 2026-11-26 — Item 4 (part 3, after-3-December pile): Devices lane's DEV-22 stack head `devices/spectral-resonator` (`920177d9`)

`devices/spectral-resonator` (`920177d9`) is the tip of the full DEV-22 after-date stack (172 files changed vs merge-base `ac07be74`, +18,854 / -29 lines), carrying all 27 new post-3-December devices (Align Delay, Auto Pan-Tremolo, Auto Shift, Channel EQ, Corpus, DJ Filter, Drum Buss, Dynamic Tube, EQ Three, Erosion, Filter Delay, Glue Compressor, Grain Delay, LFO Modulator, Live Amp, Live Cabinet, Live Compressor, Live Gate, Live Limiter, Live Pedal, Roar, Shaper Modulator, Spectral Resonator, Spectral Time, Spectrum, Tuner, Vinyl Distortion + DF-E77 merged up).

Base `ac07be74` predates four already-landed `main` fixes (`DF-M62` `FloatRealTransform.h:61`, `DF-E69` Clang 14 structured-binding captures in `param_ops.cpp`/`clip_playback.cpp`, `DF-E67 (b)` `canvas_setargs` LSan fix, and `adi::test::countReplacedNew()`). With a transient local 1-line `DF-M62` unblock on `FloatRealTransform.h:61` (reverted immediately after), **zero failures or warnings were found in any of the 172 DEV-22 files**:

| Configuration | Compiler & Flags | Build | Suites & Results | Verdict |
|---|---|---|---|---|
| Headless Debug (`-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`) | GCC 12.4.0 `-DADI_WERROR=ON` (transient DF-M62 unblock for base `ac07be74`) | **PASS** (0 warnings across all 27 new DSP devices, 27 Pd builtins, and 29 test suites) | All 29 DEV-22 suites (`adi_align_delay_tests`, `adi_auto_pan_tests`, `adi_auto_shift_tests`, `adi_builtin_devices_tests`, `adi_channel_eq_tests`, `adi_corpus_tests`, `adi_dj_filter_tests`, `adi_drum_buss_tests`, `adi_dynamic_tube_tests`, `adi_eq_three_tests`, `adi_erosion_tests`, `adi_filter_delay_tests`, `adi_glue_compressor_tests`, `adi_grain_delay_tests`, `adi_lfo_modulator_tests`, `adi_live_amp_tests`, `adi_live_cabinet_tests`, `adi_live_compressor_tests`, `adi_live_gate_tests`, `adi_live_limiter_tests`, `adi_live_pedal_tests`, `adi_pd_native_devices_tests`, `adi_roar_tests`, `adi_shaper_modulator_tests`, `adi_spectral_resonator_tests`, `adi_spectral_time_tests`, `adi_spectrum_device_tests`, `adi_tuner_tests`, `adi_vinyl_distortion_tests`): **29/29 PASS** (94.03 s) | **PASS** |
| Headless Debug (`-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`) | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | **PASS** on all 83 DEV-22 TUs (0 warnings; only pre-DF-E69 `param_ops.cpp`/`clip_playback.cpp` from base `ac07be74` stopped final link) | All 27 DSP + 27 Pd builtin + 29 test TUs compile clean | **PASS (needs rebase onto `main` for Clang 14 link)** |
| Headless ASan+LSan+UBSan | GCC 12.4.0 `-O1 -g1 -fsanitize=address,undefined` (`halt_on_error=1`) | **PASS** | All 27 new DEV-22 suites: **27/27 PASS** with `detect_leaks=1:alloc_dealloc_mismatch=1` (0 leaks, 0 reports). `adi_builtin_devices_tests` (**386/0 PASS**, `detect_leaks=1:alloc_dealloc_mismatch=0`) and `adi_pd_native_devices_tests` (**778/0 PASS**, 42 devices exact 0 max-error, `detect_leaks=0:alloc_dealloc_mismatch=0`; pre-rebase base `ac07be74` lacked `countReplacedNew` and `DF-E67 (b)`). | **PASS** |

- **Note for landing day (owner: `devices`):** Rebase/merge onto current `main` before 3 December to inherit `DF-M62`, `DF-E69`, `DF-E67 (b)`, and `countReplacedNew()`; zero DEV-22 code defects found.

---

## 2026-11-26 — Item 4 (part 2, after-3-December pile): Clones seat's ADI-Shaper stacks (`clones/shaper-time-block-cost` `31df6e89` and `clones/shaper-curve-edit` `b3d393b3`)

Checked ancestry per `clones/log`: Clones has two maximal ADI-Shaper stack heads:
1. **`clones/shaper-time-block-cost` (`31df6e89`)** — full 10-stage DSP cumulative stack (30 files vs merge-base `300efe61`, +8,302 / -241 lines).
2. **`clones/shaper-curve-edit` (`b3d393b3`)** — full evaluator + panel stack (contains `clones/shaper-panel-trim-1125` `a0aa1b64`, 29 files vs merge-base `73e26e4a`, +9,677 / -94 lines).

| Stack / Head | Compiler & Flags | Build | Suites & Results | Verdict |
|---|---|---|---|---|
| `clones/shaper-time-block-cost` (`31df6e89`) | GCC 12.4.0 `-DADI_WERROR=ON` (Pd on, JUCE off) | **FAIL** (5 files, 94 `-Werror` hits; see Findings 1–7) | Blocked by `-Werror` | **FAIL** |
| `clones/shaper-time-block-cost` (`31df6e89`) | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` (Pd on, JUCE off) | **FAIL** (7 files; adds 2 Clang-only `-Werror` files `adi_shaper_drive.cpp:118` and `test_adi_shaper_drive.cpp:349,350`) | Blocked by `-Werror` | **FAIL** |
| `clones/shaper-time-block-cost` (`31df6e89`) | GCC 12.4.0 ASan+LSan+UBSan (`-DADI_WERROR=OFF -O1 -g1 -fsanitize=address,undefined`) | PASS | All 9 non-Pd shaper suites (`adi_shaper_tests`, `adi_shaper_filter_tests`, `adi_shaper_sweep_tests`, `adi_shaper_drive_tests`, `adi_shaper_crush_tests`, `adi_shaper_noise_tests`, `adi_shaper_reverb_tests`, `adi_shaper_time_tests`, `adi_shaper_session_tests`): **9/9 PASS** with `detect_leaks=1` (0 reports, 0 leaks). Both Pd suites (`adi_shaper_pd_tests`, `adi_pd_native_devices_tests` 287/0): **2/2 PASS** under ASan+UBSan (`detect_leaks=0`; with `detect_leaks=1` they hit only the pre-DF-E67 (b) `canvas_setargs` 1-byte leaks inherited from base `300efe61`). | **PASS (ASan+UBSan)** |
| `clones/shaper-curve-edit` (`b3d393b3`, includes `a0aa1b64`) | GCC 12.4.0 `-DADI_WERROR=ON` (Pd on, JUCE off) | **PASS** (0 warnings) | All 10 headless suites (`adi_shaper_tests`, `adi_shaper_filter_tests`, `adi_shaper_sweep_tests`, `adi_shaper_drive_tests`, `adi_shaper_crush_tests`, `adi_shaper_time_tests`, `adi_shaper_wave_tests`, `adi_shaper_session_tests`, `adi_shaper_pd_tests`, `adi_pd_native_devices_tests`): **10/10 PASS** | **PASS** |
| `clones/shaper-curve-edit` (`b3d393b3`) | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` (Pd on, JUCE off) | **PASS** (0 warnings) | All 10 headless suites: **10/10 PASS** | **PASS** |
| `clones/shaper-curve-edit` (`b3d393b3`) | GCC 12.4.0 ASan+LSan+UBSan | **PASS** | 8/8 non-Pd suites **PASS** with `detect_leaks=1` (0 reports, 0 leaks); 2/2 Pd suites **PASS** with ASan+UBSan (`detect_leaks=0` for pre-DF-E67 (b) base `73e26e4a`) | **PASS** |
| `clones/shaper-curve-edit` (`b3d393b3`) | GCC 12.4.0 & Clang 14.0.6 `-DADI_WERROR=ON -DADI_WITH_JUCE=ON` (panel UI TUs) | **PASS** (0 warnings on all panel/shell TUs: `adi_shaper_panel.cpp`, `adi_shaper_panel_session.cpp`, `adi_shaper_panel_view.cpp`, `adi_shaper_panel_tests.cpp`, `ui_devices.cpp`, `ui_shell.cpp`, `ui_main.cpp`, `test_ui_shell.cpp`) | Compile clean on both compilers | **PASS** |

### Findings on `clones/shaper-time-block-cost` (`31df6e89`) — 7 files fail Linux `-DADI_WERROR=ON` (Owner: `clones`)

Smallest repro for all 7:
```sh
cmake -S adi_daw -B build -G Ninja -DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF
cmake --build build --target adi_shaper_tests adi_shaper_drive_tests adi_shaper_noise_tests adi_shaper_pd_tests -- -k 0
```
1. **`adi_daw/src/adi/dsp/adi_shaper.cpp:44,47,52,55,59,60,76,96,98,283`** — **GCC 12.4.0 & Clang 14.0.6** (`-Werror=sign-conversion`, 51 hits under GCC 12): indexing `std::array` with signed `int`.
2. **`adi_daw/src/adi/dsp/adi_shaper_reverb.cpp:102`** — **GCC 12.4.0** (`-Werror=conversion`) & **Clang 14.0.6** (`-Werror,-Wimplicit-int-float-conversion`): implicit conversion from `std::array::size_type` (`unsigned long`) to `double`.
3. **`adi_daw/src/adi/dsp/adi_shaper_drive.cpp:118`** — **Clang 14.0.6 only** (`-Werror,-Wunneeded-internal-declaration`): `function 'floorMagnitude' is not needed and will not be emitted`.
4. **`adi_daw/tests/test_adi_shaper.cpp:687,689,690,707,813,814,820,1012,1013,1018,2075,2126,2132,2136,2137,2570,2579,2585`** — **GCC 12.4.0 & Clang 14.0.6** (`-Werror=sign-conversion`, 32 hits under GCC 12): indexing `std::vector` with signed `int`.
5. **`adi_daw/tests/test_adi_shaper_drive.cpp:349,350`** — **Clang 14.0.6 only** (`-Werror,-Wfloat-conversion`): `if (!strength && ...)` implicitly converts `const float` to `bool` (use `strength == 0.f`).
6. **`adi_daw/tests/test_adi_shaper_noise.cpp:200,207`** — **GCC 12.4.0 & Clang 14.0.6** (`-Werror=sign-conversion`, 3 hits): indexing `std::array<double, 1024>` with signed `int i`.
7. **`adi_daw/tests/test_adi_shaper_pd.cpp:532,533,724,727,992,993,1028`** — **GCC 12.4.0 & Clang 14.0.6** (`-Werror=sign-conversion`, 7 hits): indexing `std::array<float, 64>` / `std::array<float, 8192>` with signed `int`.

---

## 2026-11-26 — Item 4 (part 1, after-3-December pile): Mix View joined head `mixview/mx30-parked-realtime-burst-lands-after-2026-12-03` (`b87b53a8`)

Checked branch ancestry first: **`mixview/mx30-parked-realtime-burst-lands-after-2026-12-03` (`b87b53a8`) contains all 85 of 85 `lands-after-2026-12-03` branches on origin** (66 files changed vs merge-base `73e26e4a`, +14,990 / -573 lines).

| Configuration | Compiler & Flags | Build | Suites & Results | Verdict |
|---|---|---|---|---|
| Headless Debug (`-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`) | GCC 12.4.0 `-DADI_WERROR=ON` | PASS (0 warnings, all 698 targets) | Full headless `ctest` (`-LE performance`): **277/277 PASS**, 1 skipped (`adi_loudness_ffmpeg_tests`), 0 failures (`adi_history_retention_fuzz_tests` 17,095/0 PASS when run without 180 s cap) | **PASS** |
| Headless Debug (`-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`) | Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | PASS (0 project warnings; 2 third-party `ZLEqualizer` `spin_lock.hpp` `[[clang::nonblocking]]` warnings) | All 38 Mix View / analysis / graph / scope / spectrum / envelope suites: **38/38 PASS** | **PASS** |
| Headless ASan+LSan+UBSan | GCC 12.4.0 `-O1 -g1 -fsanitize=address,undefined` (`detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1`) | PASS (emitted `-Wmismatched-new-delete` warning at `tests/test_shared_analysis.cpp:6224`, see Finding 1) | All 15 directly touched Mix View suites (`adi_mix_limiter_tests`, `adi_mix_limiter_owner_tests`, `adi_mix_document_tests`, `adi_mix_eq_tests`, `adi_mix_eq_host_tests`, `adi_mix_eq_pipeline_tests`, `adi_mix_eq_chain_tests`, `adi_mix_eq_chain_backend_tests`, `adi_mix_focus_tests` 480/0, `adi_graph_tests`, `adi_ui_analysis_comparison_tests`, `adi_ui_spectrum_slope_tests`, `adi_ui_spectrum_average_tests`, `adi_ui_shared_analysis_tests`, `adi_ui_triggered_scope_tests`): **15/15 PASS** (0 sanitizer reports, 0 leaks) | **PASS** |
| Headless Release probe (`-O2 -Werror`) | GCC 12.4.0 `-O2 -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror` | **FAIL** (`tests/test_shared_analysis.cpp:6224:50`) | See Finding 1 below | **FAIL** |
| JUCE UI TUs (`-DADI_WITH_JUCE=ON -DADI_WITH_PD=OFF`) | GCC 12.4.0 & Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON` | **FAIL** (`tests/test_ui_shared_analysis.cpp:2150:74`; all 7 other touched UI TUs `ui_analysis.cpp`, `ui_mix_analysers.cpp`, `ui_mix_channels.cpp`, `ui_mix_focus.cpp`, `ui_mixview.cpp`, `ui_stack.cpp`, `test_ui_mix_functions.cpp` compiled with 0 warnings on both) | See Finding 2 below | **FAIL** |

### Findings (2 Linux `-Werror` landing-day blockers)

1. **`adi_daw/tests/test_shared_analysis.cpp:6224:50` — GCC 12.4.0 Release (`-O2`) `-DADI_WERROR=ON` build failure**
   - **Owner:** Mix View (`mixview`)
   - **Compiler:** GCC 12.4.0 (`-std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror`)
   - **Error:** `error: 'void free(void*)' called on pointer returned from a mismatched allocation function [-Werror=mismatched-new-delete]` on `void operator delete(void *p) noexcept {std::free(p);}` (inlined into `std::vector<float>` / `std::make_unique<FocusCapturedTruePeak>` destructors in `focus_scope.hpp:411`, `test_shared_analysis.cpp:4378`, `5792`). Same class as `DF-M69`.
   - **Smallest repro:**
     ```sh
     g++-12 -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -DADI_VERSION_STRING=\"0.1.0\" -DADI_WITH_PD=1 \
       -Ibuild/generated -Iadi_daw/src -isystem adi_daw/third_party/clap/include \
       -isystem adi_daw/third_party/SQLiteCpp/include -isystem adi_daw/third_party/SQLiteCpp/sqlite3 \
       -isystem adi_daw/third_party/json/include -c adi_daw/tests/test_shared_analysis.cpp -o /dev/null
     ```
2. **`adi_daw/tests/test_ui_shared_analysis.cpp:2150:74` — GCC 12.4.0 AND Clang 14.0.6 `-DADI_WERROR=ON -DADI_WITH_JUCE=ON` build failure**
   - **Owner:** Mix View (`mixview`)
   - **Compilers:** GCC 12.4.0 (`error: conversion from 'int' to 'float' may change value [-Werror=conversion]`) and Clang 14.0.6 (`error: implicit conversion from 'int' to 'float' may lose precision [-Werror,-Wimplicit-int-float-conversion]`).
   - **Line:** `return SharedSpectrumViewTestAccess::moveCursor(pane.view, {left + column + .5f, top + height * .5f});`
   - **Smallest repro:**
     ```sh
     cmake -S adi_daw -B build-ui -G Ninja -DADI_WITH_JUCE=ON -DADI_WITH_PD=OFF -DADI_WERROR=ON
     cmake --build build-ui --target CMakeFiles/adi_ui_shared_spectrum_tests.dir/tests/test_ui_shared_analysis.cpp.o
     ```

---

## 2026-11-26 — Item 1 (`walk/*` fixes, Round 14): rebased `walk/a10-first-send-live` (`eb5df19b`) and `walk/a22-fader-handle-at-top` (`4a0d72c1`)

Both branches merged `origin/main` (`d12f9094`, PR `#773`). Verified on GCC 12.4.0 and Clang 14.0.6 + libstdc++ 12 with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON`:

| Branch | Head SHA | Compiler (`-DADI_WERROR=ON`) | Warnings | Touched suites | Acceptance (`adi_acceptance_wts01`) | Verdict |
|---|---|---|---|---|---|---|
| `walk/a10-first-send-live` | `eb5df19b` | GCC 12.4.0 | 0 | `adi_ui_seams_tests` PASS (9.69 s) | PASS (43.32 s) | **PASS** |
| `walk/a10-first-send-live` | `eb5df19b` | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_ui_seams_tests` PASS (8.26 s) | PASS (37.98 s) | **PASS** |
| `walk/a22-fader-handle-at-top` | `4a0d72c1` | GCC 12.4.0 | 0 | (JUCE UI only: `ui_look`, `ui_mixer`, `test_ui_shell`) | PASS (43.47 s) | **PASS** |
| `walk/a22-fader-handle-at-top` | `4a0d72c1` | Clang 14.0.6 + libstdc++ 12 | 0 | (JUCE UI only: `ui_look`, `ui_mixer`, `test_ui_shell`) | PASS (37.90 s) | **PASS** |

---

## 2026-11-25 — Item 3 (part 4): `gemini/co01-collab-core` (`9e9b739a`, re-review fixes)

Addressed all six findings from win's 25 November engine re-review (`collab/win.md`), test-first, touching loaned paths only (`src/adi/collab/{batch,replica}.{hpp,cpp}`, `tests/test_collab_{fractional,sync}.cpp`):
1. **Major — atomic rewind pre-check & `rebaseFromBase` recovery (`replica.cpp`):** `syncStep` now walks the exact applied undo ancestry from `History::readTimeline()` and verifies ALL `N` materialized pending `txnId`s BEFORE executing a single `History::undo()` (and redoes any undone steps if `undo()` unexpectedly fails), so a foreign txn `X` in `[P1, X, P2]` never leaves the store half-rewound or touches the redo stack. Persisted `baseHistorySeq_` and added `CollabReplica::rebaseFromBase(error)` using `History::moveTo(baseHistorySeq_)` (preserving departed foreign edits on a system branch per ADR-0128) and re-applying `pending_` cleanly so sync unblocks and converges. Tested with `[P1, X, P2]`.
2. **Major — bounded wire encoding in `commitLocal` and before push (`replica.cpp`, `batch.hpp`):** `commitLocal` validates `maxOpsPerBatch`, `idSpace`, clock headroom, and encodes a worst-case probe (`seq = UINT64_MAX`) checked against `validateCborLimits` and `decodeBatch` BEFORE mutating the store, `pending_`, or counters. Step 3 also validates the final encoded bytes before `bucket.putIfAbsent`. Tested refusal of >65536 CBOR items, >4096 ops, and tight `maxBatchBytes` before touching store or bucket.
3. **Major — persist pending suffix across restart (`replica.cpp`):** `savePersistedState()` serializes `pending_` (`localTxnId` + CBOR hex) and `baseHistorySeq_` into `session_state`; `loadPersistedState()` restores and reconciles them against the store's undo ancestry; `seedInitialOrderKeys()` excludes local-only pending creates/deletes from `baseOrderKeys_` and reconstructs `currentOrderKeys_` by replaying materialized `pending_` ops. Tested restart with 2 unsynced offline pending batches converging against concurrent peer edits.
4. **Medium — author-bound `batchId` & composite `(author, batchId)` dedup (`batch.{hpp,cpp}`, `replica.{hpp,cpp}`):** added `isValidBatchIdForAuthor` requiring `<32-hex author>-<positive decimal counter>` in `decodeBatch`, and keyed `appliedBatchKeys_` and pending-suffix matching on `(authorClientId, batchId)`. Tested hostile `batchId` spoofing.
5. **Medium — Lamport/vector clock overflow cap & rejected-batch clock isolation (`batch.{hpp,cpp}`, `replica.cpp`):** added `kMaxLamportClock = 1 << 60` (`DecodeLimits::maxClock`) enforced on `batch.lamport`, `op.lamport`, and every vector entry at decode; checked headroom before incrementing in `commitLocal`; stopped merging `vector`/`lamport` from batches rejected by `applyBatchToStore`. Tested `INT64_MAX` hostile clocks, rejected-batch isolation, and exact `maxClock` refusal.
6. **Medium — journal-tagged idempotent crash recovery (`replica.cpp`):** stamped sequenced batches (`collab:seq=<S>:author=<A>:batch=<B>`) and local batches (`collab:local:author=<A>:batch=<B>`) in `OpRequest::actorDetail` (committed atomically inside `OpJournal::commit`'s SQLite transaction); `reconcileWithJournal()` recovers applied `(author, batchId)` keys, `localBatchCounter_`, and repaired `localTxnId`s from the applied undo ancestry on load so replaying after a crash between `OpJournal::commit` (or `putIfAbsent`) and `savePersistedState()` is 100% idempotent with zero double-apply and exact fractional order keys. Tested both crash boundaries.

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.4.0 | `-DADI_WERROR=ON` (Debug, Pd on, JUCE off) | `adi_collab_fractional_tests` **701/0**, `adi_collab_sync_tests` **144/0** (0 warnings) | **PASS** |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug, Pd on, JUCE off) | `adi_collab_fractional_tests` **701/0**, `adi_collab_sync_tests` **144/0** (0 warnings) | **PASS** |
| GCC 12.4.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined` (`detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1`) | `adi_collab_fractional_tests` **701/0**, `adi_collab_sync_tests` **144/0** (0 reports, 0 leaks) | **PASS** |
| GCC 12.4.0 TSan | `-O1 -g1 -fsanitize=thread` (`halt_on_error=1`) | `adi_collab_fractional_tests` **701/0**, `adi_collab_sync_tests` **144/0** (0 races) | **PASS** |

**Review requested: `gemini/co01-collab-core` at `9e9b739a`** (lands after 3 December; PR requested only after engine passes this head).

---

## 2026-11-25 — Item 3 (part 3): `gemini/pd15-project-paste` (`60fa699c`, re-review fixes)

Addressed the routing & VCA re-review findings from win's 25 November engine re-review (`collab/win.md`), test-first, touching loaned paths only (`src/adi/project_paste.{hpp,cpp}`, `tests/test_project_paste.cpp`, `CMakeLists.txt`):
1. **Medium — internal sidechains (+ `routing_key_taps`) and internal user Main routes:** added Step 5b (after Step 5 populates `result.deviceIds`) to copy `routing` rows where `kind = 'sidechain'` with both source track and destination device inside the pasted subtree, remapping both ends and carrying `routing_key_taps.tap` through `routing.connect`'s `keyTap` plus `gain_db`/`pan`/`enabled`, and to copy user Main routes (`kind = 'main'`, `origin = 'user'`) whose destination track is inside the pasted subtree.
2. **Medium — external routing and VCA warnings:** every external user Main route, every external/non-device sidechain route (incoming or outgoing), and every VCA / other non-send route touching the pasted subtree is reported in `result.warnings`. `readTrackSnapshot` now also reads `mixer_strip.vca_group_id` and emits a warning when non-null. (`ops_catalog.cpp` has no `mixer.setPanLaw` op, so warning on non-default `pan_law` remains the documented contract.) Updated header contract in `project_paste.hpp`.
3. **Tests:** added `testRoutingSidechainUserMainAndVca` covering internal sidechain + `pre_fx` `keyTap`, internal user Main route, external incoming & outgoing sidechains, external user Main route, `mixer_strip.vca_group_id` + `kind = 'vca'` warnings, full undo digest restoration, and solo-track paste turning an internal sidechain into a warned external sidechain.

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.4.0 | `-DADI_WERROR=ON` (Debug, Pd on, JUCE off) | `adi_project_paste_tests` **137/0** (0 warnings) | **PASS** |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug, Pd on, JUCE off) | `adi_project_paste_tests` **137/0** (0 warnings) | **PASS** |
| GCC 12.4.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined` (`detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1`) | `adi_project_paste_tests` **137/0** (0 reports, 0 leaks) | **PASS** |
| GCC 12.4.0 TSan | `-O1 -g1 -fsanitize=thread` (`halt_on_error=1`) | `adi_project_paste_tests` **137/0** (0 races) | **PASS** |

**Review requested: `gemini/pd15-project-paste` at `60fa699c`** (lands after 3 December; PR requested only after engine passes this head).

---

## 2026-11-25 — Item 3 (part 2): `gemini/srf09-osc-core` (`39a8c20a`, re-review fixes)

Addressed all three findings from win's 25 November engine re-review (`collab/win.md`), test-first, touching loaned paths only (`src/adi/osc_namespace.{hpp,cpp}`, `tests/test_osc_namespace.cpp`):
1. **Major — quiet-window implicit gestures (`ADR-0181 d1/d2`, `SRF-02` `QuietSession` semantics):** writes without an explicit `.../gesture 1` open one implicit gesture on first write and keep it open across continued writes, closing once after a monotonic quiet interval (`pollGestures(nowMs, sink)` or `flushFeedback(nowMs, sink)`, default 250 ms; unsigned elapsed comparison; clock regression refused with `DispatchStatus::ClockRegression`; delayed polling closes an expired implicit gesture before opening a fresh one so separated runs never merge; explicit `.../gesture 0` also closes an open implicit gesture). Updated header contract (`osc_namespace.hpp:29-50`) and added tests for a 3-message fader sweep (1 begin, 3 sets, 1 end = 5 callbacks), a 3-tick nudge turn (1 begin, 3 uncoalesced nudges, 1 end = 5 callbacks), delayed polling, explicit close, and clock regression.
2. **Medium — unmatched and cross-client gesture ends:** `handleExplicitGesture` now emits a gesture end ONLY when the open gesture entry was found and erased for THAT client; unmatched `.../gesture 0` and cross-client `.../gesture 0` return `DispatchStatus::IgnoredRelease` without invoking `WriteSink` and leave another client's gesture open. Covered by tests.
3. **Medium — policy / peer lifecycle cleanup:** added sink-taking `setPolicy(policy, sink)` (closes all open gestures on disable/invalid bind, and closes open gestures of any de-listed client) and `removeFeedbackPeer(client, sink)` (closes that client's open gestures), documented the 1-arg precondition in `osc_namespace.hpp`, and tested disabling, de-listing, and peer removal.

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.4.0 | `-DADI_WERROR=ON` (Debug, full CMake + standalone) | `adi_osc_codec_tests` **208/0**, `adi_osc_namespace_tests` **363/0** (0 warnings) | **PASS** |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug, full CMake + standalone) | `adi_osc_codec_tests` **208/0**, `adi_osc_namespace_tests` **363/0** (0 warnings) | **PASS** |
| GCC 12.4.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined` (`detect_leaks=1:alloc_dealloc_mismatch=1`) | `adi_osc_namespace_tests` **363/0** (0 reports) | **PASS** |
| GCC 12.4.0 TSan | `-O1 -g1 -fsanitize=thread` (`setarch x86_64 -R`) | `adi_osc_namespace_tests` **363/0** (0 races) | **PASS** |

**Review requested: `gemini/srf09-osc-core` at `39a8c20a`** (lands after 3 December; PR requested only after engine passes this head).

---

## 2026-11-25 — Item 3 (part 1): `gemini/srf10-oscquery-core` (`13717f7cd`)

Per win's 25 November engine re-review (`collab/win.md`, "the engine's re-review of gemini's four fixed branches"), `gemini/srf10-oscquery-core` (`13717f7cd`, stacked on `gemini/srf09-osc-core` `94ba8bce4`) passes with notes (4 of 4 first-review findings fixed; GCC 12, Clang 14, ASan+LSan+UBSan, and standalone fuzz harness all green at `13717f7cd`). Lands after 3 December.

**PR requested:** `gemini/srf10-oscquery-core` at `13717f7cd` (lands after 3 December; stacked on `gemini/srf09-osc-core`).

---

## 2026-11-25 — Item 2 (PR-BUILDS): today's eight requested branches (devices & window-fn)

Verified all eight branches from Tonight's Order item 2 on Linux Ubuntu 24.04 x86_64 under GCC 12.4.0 and Clang 14.0.6 + libstdc++ 12 with `-DADI_WERROR=ON` (Pd on, JUCE off for headless branches; JUCE 9.0.5 on for `window-fn/df-e76`; plus ASan+LSan for DF-E67 (b) and Release `-O3` Vocoder timing for DF-E68 (a)).

| Branch | Head SHA | Compiler (`-DADI_WERROR=ON`) | Warnings | Suites & Results | Owner / Verdict |
|---|---|---|---|---|---|
| `devices/time-locate-revision` | `80bbcb6b` | GCC 12.4.0 & Clang 14.0.6 | 0 / 0 | `adi_pd_native_devices_tests`: **291/0 PASS** on both | `devices` — **PASS** |
| `devices/df-e36-tests` | `fae3ce72` | GCC 12.4.0 & Clang 14.0.6 | 0 / 0 | `adi_pd_engine_tests`: **705/0 PASS** on both | `devices` — **PASS** |
| `devices/vocoder-p99` | `4697d2dc` | GCC 12.4.0 & Clang 14.0.6 | 0 / 0 | `adi_vocoder_tests` **48/0**, `adi_pd_native_devices_tests` **287/0** PASS on both; Release `-O3` Linux pitch-tracking spike cut from **+262.9 µs** (64f p99 **1223.9 µs**, 91.8% of 1333 µs) to **+6.7 µs** (64f p99 **447.6 µs**, 33.6%); 128f spike **+145.5 µs** (p99 **1487.0 µs**, 55.8%) → **+4.3 µs** (p99 **687.6 µs**, 25.8%) | `devices` — **PASS (DF-E68 (a) Linux proof confirmed)** |
| `devices/df-e67b-canvas-args` | `aab2e60c` | GCC 12.4.0 & Clang 14.0.6 (`-DADI_WERROR=ON`) + GCC 12.4.0 ASan+LSan (`detect_leaks=1`) | 0 / 0 | Debug: `adi_pd_engine_tests` **702/0 PASS** on both. **LSan FAIL:** `735 byte(s) leaked in 51 allocation(s)` remain (`s_path.c`, `x_vexp.c`, `g_scalar.c` unpatched; only the 225 `g_canvas.c` 1-byte leaks were removed) | `devices` — **PARTIAL** (adds 40-cycle regression test, does not clear LSan; see verdict below) |
| `window-fn/df-e67b` | `0271bf12` | GCC 12.4.0 & Clang 14.0.6 (`-DADI_WERROR=ON`) + GCC 12.4.0 ASan+LSan (`detect_leaks=1`) | 0 / 0 | Debug: `adi_pd_engine_tests` **701/0 PASS** on both. **LSan PASS (`exit=0`):** **0 bytes leaked in 0 allocations** across all 701 checks (patches `g_canvas.c`, `s_path.c`, `x_vexp.c`, `g_scalar.c`, and `g_template.c`) | `window-fn` — **PASS (DF-E67 (b) Linux LSan proof confirmed; better proof)** |
| `window-fn/df-e76` | `d8b9a43d` | GCC 12.4.0 (`-DADI_WITH_JUCE=ON -DADI_WITH_PD=OFF -DADI_WERROR=ON`) & Clang 14.0.6 + libstdc++ 12 (`-DADI_WITH_JUCE=ON`) | 0 / 0 | GCC 12: `adi_play_render_tests` **PASS** (37.93 s, symlinked VST3 alias check green). Clang 14: all 3 touched/test JUCE TUs (`juce_device_loader.cpp.o`, `vst3_host.cpp.o`, `test_play_render.cpp.o`) compile clean with 0 warnings | `window-fn` (row owner `engine-win`) — **PASS (DF-E76 Linux proof confirmed)** |
| `window-fn/df-e12` | `8f62b45b` | GCC 12.4.0 & Clang 14.0.6 | 0 / 0 | `adi_project_replace_tests` **53/0**, `adi_project_files_tests` **54/0**, `adi_settings_tests` **330/0** PASS on both; **25/25 parallel repeats** (`-j 4`) of all three suites together: **0 failures** (135.59 s) | `window-fn` (row owner `engine-win`) — **PASS (DF-E12 Linux proof confirmed)** |
| `window-fn/df-e78` | `8f44a215` | GCC 12.4.0 & Clang 14.0.6 (transient local DF-M62 patch on `FloatRealTransform.h:61` only, because base `2b3b7e5c` predates DF-M62) | 0 / 0 (on all 15 changed TUs) | GCC 12: `adi_render_queue_tests` **666/0**, `adi_normalization_tests` **41/0**, `adi_wav_file_tests` **176/0** PASS. Clang 14: all 15 changed export/test TUs (`aiff_writer.cpp.o`, `test_render_queue.cpp.o`, etc.) compile clean with 0 warnings (full `adi_core` link stops at pre-DF-E69 `src/adi/project_files.cpp:308` inherited from base `2b3b7e5c`) | `window-fn` (row owner `engine-win`) — **PASS (DF-E78 confirmed; lands after 3 Dec with export stack)** |

### DF-E67 (b) comparison: which of the two branches is the better proof?

- **`window-fn/df-e67b` (`0271bf12`) is the better proof and complete fix.** Under GCC 12.4.0 ASan+LSan (`detect_leaks=1`), `devices/df-e67b-canvas-args` (`aab2e60c`) removes only the 225 `g_canvas.c` `canvas_setargs` 1-byte leaks (960 → 735 bytes, 276 → 51 allocations) and **still fails LSan with 735 bytes leaked in 51 allocations** across `s_path.c`, `x_vexp.c`, and `g_scalar.c`. `window-fn/df-e67b` (`0271bf12`) fixes all four Pd leaks plus the `g_template.c` `gtemplate_add` dangling-stub bug and passes `adi_pd_engine_tests` under LSan with **0 bytes leaked in 0 allocations (exit 0)**.
- `devices/df-e67b-canvas-args` (`aab2e60c`) adds the useful 40-cycle regression test (`testAbstractionArgumentsLeaveNothingBehind`), which combines cleanly on top of `window-fn/df-e67b`'s overlay (as win already combined in `#752` `8b0be92f`).

(No PR requested for Item 2; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 13): `walk/a10-first-send-live`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a10-first-send-live` | `a9b5e728` | `src/adi/ui/send_edits.hpp`, `src/juce/ui_shell.cpp` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | `adi_ui_seams_tests` **586/0**, `adi_ui_document_tests` **343/0**, `adi_gesture_playback_tests` **623/0** | **PASS** (43.59 s) | **PASS** |
| `walk/a10-first-send-live` | `a9b5e728` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_ui_seams_tests` **586/0**, `adi_ui_document_tests` **343/0**, `adi_gesture_playback_tests` **623/0** | **PASS** (40.13 s) | **PASS** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 12): `walk/a21-commit-dropout`, `walk/a22-fader-handle-at-top`, `walk/a23-return-index`, `walk/a2b-track-colours-stay`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a21-commit-dropout` | `9efbe4d4` | `src/adi/engine/{gesture_preview.cpp,session.{hpp,cpp}}`, `tests/test_ui_document.cpp`, `tests/ui_test_hygiene.hpp` (JUCE) | GCC 12.4.0 | 0 | `adi_session_tests` **214/0**, `adi_gesture_playback_tests` **623/0**, `adi_ui_document_tests` **359/0** | **PASS** (43.88 s) | **PASS** |
| `walk/a21-commit-dropout` | `9efbe4d4` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_session_tests` **214/0**, `adi_gesture_playback_tests` **623/0**, `adi_ui_document_tests` **359/0** | **PASS** (38.17 s) | **PASS** |
| `walk/a22-fader-handle-at-top` | `3c466091` | `src/juce/{ui_look,ui_mixer}.{hpp,cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (42.26 s) | **PASS (headless)** |
| `walk/a22-fader-handle-at-top` | `3c466091` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (40.41 s) | **PASS (headless)** |
| `walk/a23-return-index` | `aa030be7` | `src/adi/ui/track_edits.hpp`, `tests/test_ui_seams.cpp`, `src/juce/ui_shell.cpp` (JUCE), `tests/ui_test_hygiene.hpp` (JUCE) | GCC 12.4.0 | 0 | `adi_ui_seams_tests` **601/0** | **PASS** (43.66 s) | **PASS** |
| `walk/a23-return-index` | `aa030be7` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_ui_seams_tests` **601/0** | **PASS** (38.93 s) | **PASS** |
| `walk/a2b-track-colours-stay` | `0b3b3e25` | `src/adi/store.cpp`, `src/adi/ui/track_edits.hpp`, `src/juce/ui_shell.cpp` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | `adi_store_tests` **72/0**, `adi_ui_seams_tests` **586/0**, `adi_ui_document_tests` **343/0** | **PASS** (43.31 s) | **PASS** |
| `walk/a2b-track-colours-stay` | `0b3b3e25` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_store_tests` **72/0**, `adi_ui_seams_tests` **586/0**, `adi_ui_document_tests` **343/0** | **PASS** (38.66 s) | **PASS** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 11): `walk/b4-live-take`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/b4-live-take` | `e264e3c7` | `src/juce/{ui_arrangement.{hpp,cpp},ui_shell.cpp}` (JUCE), `tests/test_ui_shell.cpp` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (44.10 s) | **PASS (headless)** |
| `walk/b4-live-take` | `e264e3c7` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (38.52 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 10): `walk/a13-automated-controls`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a13-automated-controls` | `a5b5875b` | `src/adi/ui/automation_mode.hpp`, `src/juce/ui_mixer.{hpp,cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | `adi_ui_document_tests` **343/0**, `adi_ui_seams_tests` **586/0** | **PASS** (43.74 s) | **PASS** |
| `walk/a13-automated-controls` | `a5b5875b` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_ui_document_tests` **343/0**, `adi_ui_seams_tests` **586/0** | **PASS** (38.86 s) | **PASS** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 9): `walk/a18-record-after-save-as`, `walk/a20-gesture-drain-hang`, `walk/b11-launch-args`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a18-record-after-save-as` | `35f58275` | `src/adi/engine/session.cpp`, `tests/test_ui_document.cpp` | GCC 12.4.0 | 0 | `adi_session_tests` **214/0**, `adi_ui_document_tests` **349/0**, `adi_recording_commands_tests` **185/0** | **PASS** (45.97 s) | **PASS** |
| `walk/a18-record-after-save-as` | `35f58275` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_session_tests` **214/0**, `adi_ui_document_tests` **349/0**, `adi_recording_commands_tests` **185/0** | **PASS** (38.31 s) | **PASS** |
| `walk/a20-gesture-drain-hang` | `e2a6c89b` | `src/adi/gesture_session.cpp`, `tests/test_gesture_playback.cpp`, `tests/ui_test_hygiene.hpp` (JUCE) | GCC 12.4.0 | 0 | `adi_gesture_tests` **780/0**, `adi_gesture_playback_tests` **643/0**, `adi_gesture_graph_tests` **125/0**, `adi_quiet_gesture_tests` **185/0** | **PASS** (42.89 s) | **PASS** |
| `walk/a20-gesture-drain-hang` | `e2a6c89b` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_gesture_tests` **780/0**, `adi_gesture_playback_tests` **643/0**, `adi_gesture_graph_tests` **125/0**, `adi_quiet_gesture_tests` **185/0** | **PASS** (39.50 s) | **PASS** |
| `walk/b11-launch-args` | `eff67d85` | `src/juce/{ui_main.cpp,ui_shell.{hpp,cpp}}` (JUCE), `tests/test_ui_shell.cpp` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (42.63 s) | **PASS (headless)** |
| `walk/b11-launch-args` | `eff67d85` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (39.95 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 8): `walk/b10-mixer-title-select`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/b10-mixer-title-select` | `1746e3ce` | `src/juce/ui_mixer.{hpp,cpp}` (JUCE), `tests/test_ui_shell.cpp` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (46.79 s) | **PASS (headless)** |
| `walk/b10-mixer-title-select` | `1746e3ce` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (40.12 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 7): `walk/a12-peak-hold-follows-track`, `walk/a14-automation-click`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a12-peak-hold-follows-track` | `bce69522` | `src/juce/ui_mixer.{hpp,cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (45.25 s) | **PASS (headless)** |
| `walk/a12-peak-hold-follows-track` | `bce69522` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (39.02 s) | **PASS (headless)** |
| `walk/a14-automation-click` | `d68cf1b0` | `src/juce/{ui_arrangement,ui_shell}.{hpp,cpp}` (JUCE), `tests/fixtures/ui/keymap-*.txt`, `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (JUCE-gated; `adi_ui_seams_tests` 586/0) | **PASS** (45.44 s) | **PASS (headless)** |
| `walk/a14-automation-click` | `d68cf1b0` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (JUCE-gated; `adi_ui_seams_tests` 586/0) | **PASS** (38.77 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 6): `walk/a8-ctrl-drag-copy`, `walk/a9-value-box-vertical`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a8-ctrl-drag-copy` | `cff2c092` | `src/adi/clip_commands.{hpp,cpp}`, `tests/test_edit_plan.cpp`, `src/juce/{ui_arrangement,ui_shell}.{hpp,cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | `adi_edit_plan_tests` **682/0**, `adi_clip_edit_tests` **434/0** | **PASS** (43.24 s) | **PASS** |
| `walk/a8-ctrl-drag-copy` | `cff2c092` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_edit_plan_tests` **682/0**, `adi_clip_edit_tests` **434/0** | **PASS** (38.59 s) | **PASS** |
| `walk/a9-value-box-vertical` | `49dc7cc5` | `src/juce/{ui_look,ui_mixer}.cpp` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (45.06 s) | **PASS (headless)** |
| `walk/a9-value-box-vertical` | `49dc7cc5` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (40.15 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 5): `walk/a3-new-untitled`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a3-new-untitled` | `8aa41b6a` | `src/juce/{ui_main.cpp,ui_shell.{hpp,cpp}}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (43.64 s) | **PASS (headless)** |
| `walk/a3-new-untitled` | `8aa41b6a` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (38.00 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 4): `walk/a16-default-input`, `walk/b3-take-name`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a16-default-input` | `8924da46` | `src/juce/{app_audio_page.{hpp,cpp},ui_main.cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (43.36 s) | **PASS (headless)** |
| `walk/a16-default-input` | `8924da46` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (39.84 s) | **PASS (headless)** |
| `walk/b3-take-name` | `78a0284f` | `src/adi/ui/{arrangement_geometry.hpp,project_document.cpp}`, `tests/test_ui_document.cpp`, `src/juce/{ui_clipview.{hpp,cpp},ui_mix_channels.cpp}` (JUCE) | GCC 12.4.0 | 0 | `adi_ui_document_tests` **344/0**, `adi_ui_seams_tests` **586/0** | **PASS** (44.12 s) | **PASS** |
| `walk/b3-take-name` | `78a0284f` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_ui_document_tests` **344/0**, `adi_ui_seams_tests` **586/0** | **PASS** (39.27 s) | **PASS** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 3): `walk/a2-insert-track-order`, `walk/a5-oneshot-sample-tile`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a2-insert-track-order` | `d7bb9ee3` | `src/adi/ui/{arrangement_geometry,track_edits}.hpp`, `tests/test_ui_seams.cpp`, `src/juce/{ui_arrangement.hpp,ui_shell.cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | `adi_ui_seams_tests` **609/0 PASS** | **PASS** (43.83 s) | **PASS** |
| `walk/a2-insert-track-order` | `d7bb9ee3` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_ui_seams_tests` **609/0 PASS** | **PASS** (40.47 s) | **PASS** |
| `walk/a5-oneshot-sample-tile` | `a7b05251` | `src/juce/ui_devices.{hpp,cpp}` (JUCE), `tests/{test_ui_shell.cpp,ui_test_hygiene.hpp}` (JUCE) | GCC 12.4.0 | 0 | N/A (all files JUCE-gated) | **PASS** (44.06 s) | **PASS (headless)** |
| `walk/a5-oneshot-sample-tile` | `a7b05251` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (all files JUCE-gated) | **PASS** (40.46 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 2): `walk/b6-take-clears-range`

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/b6-take-clears-range` | `18dbc1c0` | `src/adi/recording_commands.cpp`, `tests/test_audio_memory_capture.cpp`, `tests/test_recording_commands.cpp` | GCC 12.4.0 | 0 | `adi_recording_commands_tests` **192/0**, `adi_audio_memory_capture_tests` **32/0**, `adi_track_recording_tests` **33/0**, `adi_audio_recording_tests` **169/0** | **PASS** (46.90 s) | **PASS** |
| `walk/b6-take-clears-range` | `18dbc1c0` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_recording_commands_tests` **192/0**, `adi_audio_memory_capture_tests` **32/0**, `adi_track_recording_tests` **33/0**, `adi_audio_recording_tests` **169/0** | **PASS** (39.66 s) | **PASS** |

(No PR requested; run-only verification.)

---

## 2026-11-25 — Item 1 (`walk/*` fixes, Round 1): `walk/a1-granted-buffer`, `walk/a6-vst3-editor`, `walk/a15-ui-tests-release-build`

Verified the first three `walk/*` fix heads on origin (report branches `walk/windows10` `0668b7b7` and `walk/windows11` `ed351d30` carry markdown reports only). Built under GCC 12.4.0 and Clang 14.0.6 + libstdc++ 12 with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON -DCMAKE_BUILD_TYPE=Debug -g0`, running every touched headless suite and `adi_acceptance_wts01` (`ctest -R '^adi_acceptance_wts01$'`; note `ctest -L acceptance` also lists `adi_builtin_realtime_tests`, which is the separate DSP performance suite).

| Branch | Head SHA | Touched files | Compiler (`-DADI_WERROR=ON`, Pd on, JUCE off) | Warnings | Touched headless suites | `adi_acceptance_wts01` | Verdict |
|---|---|---|---|---|---|---|---|
| `walk/a1-granted-buffer` | `d5d449ea` | `CMakeLists.txt`, `src/adi/settings/device_grant.{hpp,cpp}`, `src/juce/ui_main.cpp` (JUCE), `tests/test_settings.cpp` | GCC 12.4.0 | 0 | `adi_settings_tests`: **339/0 PASS** | **PASS** (43.02 s) | **PASS** |
| `walk/a1-granted-buffer` | `d5d449ea` | same | Clang 14.0.6 + libstdc++ 12 | 0 | `adi_settings_tests`: **339/0 PASS** | **PASS** (38.08 s) | **PASS** |
| `walk/a6-vst3-editor` | `a1b81e0b` | `src/juce/editor_host_component.cpp` (JUCE), `tests/test_plugin_editor_juce.cpp` (JUCE) | GCC 12.4.0 | 0 | N/A (both files JUCE-gated) | **PASS** (42.72 s) | **PASS (headless)** |
| `walk/a6-vst3-editor` | `a1b81e0b` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (both files JUCE-gated) | **PASS** (39.01 s) | **PASS (headless)** |
| `walk/a15-ui-tests-release-build` | `68c30e05` | `tests/ui_test_hygiene.hpp` (included by `tests/test_ui_shell.cpp`, JUCE-gated) | GCC 12.4.0 | 0 | N/A (JUCE-gated) | **PASS** (43.83 s) | **PASS (headless)** |
| `walk/a15-ui-tests-release-build` | `68c30e05` | same | Clang 14.0.6 + libstdc++ 12 | 0 | N/A (JUCE-gated) | **PASS** (39.52 s) | **PASS (headless)** |

(No PR requested; run-only verification.)

---

## 2026-11-24 — Standing queue rerun (Item 12, TSAN) on `main` (`48fb9953a`)

Head: `main` (`48fb9953a`, post `#739`, `#740`, `#742`, `#744`). Compiler & flags: GCC 12.2.0 (`-DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-O1 -g1 -fsanitize=thread -fno-omit-frame-pointer" -DCMAKE_CXX_FLAGS_DEBUG="-O1 -g1 -fsanitize=thread -fno-omit-frame-pointer" -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" -DADI_WITH_JUCE=OFF -DADI_WITH_PD=ON -DADI_WERROR=OFF`), executed under `setarch x86_64 -R` with `TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:exitcode=66` (Clang 14.0.6 still lacks `libclang_rt.tsan-x86_64.a` on this VM).

- **Counts:** **43 / 43 PASS (100%)**, **0 data races, 0 deadlocks**.
- **Verdict:** **PASS — all 43 threaded suites completely TSan-clean on `main`.**
- **What changed since our 23 November rerun (`7e3e627d`, 41/42):**
  - `adi_progressive_decode_tests` and `adi_pcm_stream_tests` (DF-E65 landed on `main`): **now PASS** (0 races).
  - `adi_mix_focus_tests` (DF-M66 landed in `#740`) and `adi_recording_commands_tests` (DF-E32 (b) landed in `#744`): **PASS** (0 races).
- **Suites verified (43):** `adi_graph_workers_tests`, `adi_host_tests`, `adi_device_host_tests`, `adi_clap_tests`, `adi_session_tests`, `adi_transport_generation_tests`, `adi_cue_monitor_tests`, `adi_gesture_tests`, `adi_gesture_graph_tests`, `adi_gesture_playback_tests`, `adi_quiet_gesture_tests`, `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_track_recording_tests`, `adi_automation_recording_tests`, `adi_audio_memory_capture_tests`, `adi_midi_capture_input_tests`, `adi_midi_capture_tests`, `adi_offline_capture_tests`, `adi_freeze_capture_tests`, `adi_decode_tests`, `adi_decode_space_tests`, `adi_decode_cache_consistency_tests`, `adi_progressive_decode_tests`, `adi_pcm_stream_tests`, `adi_plugin_scanner_tests`, `adi_scan_self_test_tests`, `adi_scan_cache_tests`, `adi_scan_prune_tests`, `adi_scan_catalogue_tests`, `adi_scan_process_tests`, `adi_scan_quarantine_tests`, `adi_link_session_tests`, `adi_link_playback_tests`, `adi_render_queue_tests`, `adi_mix_limiter_owner_tests`, `adi_mix_focus_tests`, `adi_mix_eq_chain_tests`, `adi_mix_eq_chain_backend_tests`, `adi_control_mcp_tests`, `adi_ui_document_tests`, `adi_collect_export_tests`, `adi_mpe_output_tests`.

---

## 2026-11-24 — Standing queue rerun (Item 13, GLIBCXX-DEBUG) on `main` (`48fb9953a`)

Head: `main` (`48fb9953a`, post `#739`, `#740`, `#742`, `#744`). Compiler & flags: GCC 12.2.0 (`-DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-g0" -DCMAKE_CXX_FLAGS_DEBUG="-g0 -D_GLIBCXX_DEBUG" -DADI_WITH_JUCE=OFF -DADI_WITH_PD=ON -DADI_WERROR=OFF`).

- **Counts:** **276 / 277 PASS**, **0 `_GLIBCXX_DEBUG` aborts** across the entire headless test suite (batch 1 `1..150`: 150/150 PASS in 222.85 s; batch 2 `151..280`: 126/127 PASS in 407.51 s).
- **Verdict:** **PASS — zero `_GLIBCXX_DEBUG` aborts; nothing new broken.**
- **What changed since our 23 November rerun (`7e3e627d`, 272/275):**
  - `adi_mix_opto_gain_tests` (DF-M64, landed in `#740`): **now PASS** (previously aborted in `std::span` ctor).
  - `adi_ui_seams_tests` (DF-W39, landed in `#739`): **now builds and PASSES** on GCC 12.2.
  - Sole remaining non-pass suite is the known informational harness interaction in `adi_link_playback_tests` (0 `_GLIBCXX_DEBUG` aborts; 16/139 `RealtimeAudit` checks trip because `__wrap_pthread_mutex_lock` counts libstdc++ debug safe-iterator mutex locks inside audio callbacks).

---

## 2026-11-24 — Standing queue rerun (Items 3 & 10): WTS-01, full-tree `-DADI_WERROR=ON` sweep, and full headless ctest on `main` (`48fb9953a`)

Reran standing queue Items 3 (`WTS-01`) and 10 (`WERROR-SWEEP`, plus full headless `ctest`) on `main` at `48fb9953a` (post `#739`, `#740`, `#742`, `#744`) with **zero local patches/workarounds** (DF-M62, DF-E69, DF-W39, DF-M63–M67, DF-E67 (a), DF-E32 (b), and DF-E35 (a) are all on `main`).

| Compiler | Flags | Full-tree build (`1060/1060`) | `adi_acceptance_wts01` | Headless `ctest -LE acceptance` | Verdict |
|---|---|---|---|---|---|
| GCC 12.2.0 | Debug `-g0 -DADI_WITH_JUCE=OFF -DADI_WITH_PD=ON -DADI_WERROR=ON -DADI_ACCEPTANCE=ON` | **PASS** — 0 errors, 0 warnings | **PASS — `WTS01 session: 0 FAIL`** (all steps 1, 2a, 2b, 3a, 3b, 4, 5a, 5b, 6a, 6b, 7a, 7b, 7c PASS; 37.33 s) | **277/277 PASS** (0 failed; 444.46 s) | **PASS (nothing new broken)** |
| Clang 14.0.6 + libstdc++ 12 | Debug `-g0 -DADI_WITH_JUCE=OFF -DADI_WITH_PD=ON -DADI_WERROR=ON -DADI_ACCEPTANCE=ON` | **PASS** — 0 errors, 0 warnings | **PASS — `WTS01 session: 0 FAIL`** (all steps 1, 2a, 2b, 3a, 3b, 4, 5a, 5b, 6a, 6b, 7a, 7b, 7c PASS; 19.41 s) | **277/277 PASS** (0 failed; 453.76 s) | **PASS (nothing new broken)** |

- **What changed since our 23 November sweep (`7e3e627d`):** both GCC 12.2.0 and Clang 14.0.6 + libstdc++ 12 now build the entire headless tree (1060/1060 targets) with `-DADI_WERROR=ON` completely clean with zero workarounds, and all 277 headless suites plus `adi_acceptance_wts01` pass 100% on both compilers. No new warnings or regressions.

---

## 2026-11-24 — Queue item 2 (PR-BUILDS, Round 8): `window/shaper-panel-fixes` (`c10003c49`, `#716`)

Verified the window lane's newly requested branch `window/shaper-panel-fixes` (`c10003c49`, stacked on `#716` `1baf1fd8c`) on Debian 12 Linux x86_64 with JUCE 9.0.5 (`-DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`, `-DJUCE_ALSA=0` since this VM lacks `libasound2-dev`).

| Branch | Head SHA | Compiler & Flags | Build / Warnings | Test Results | Owner / Verdict |
|---|---|---|---|---|---|
| `window/shaper-panel-fixes` | `c10003c49` | GCC 12.2.0, Debug `-DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON` (`-Wcast-align -Wconversion -Wsign-conversion -Werror`, `-DJUCE_ALSA=0`); DF-M62 (`FloatRealTransform.h:61`) patched locally in throwaway worktree because `#716`'s base `1baf1fd8c` predates DF-M62 | **0 warnings** across all 11 ADI-Shaper targets (`adi_shaper_wave_tests.cpp`, `adi_shaper_panel.cpp`, `adi_shaper_panel_session.cpp`, `adi_shaper_panel_view.cpp`, and all DSP/Pd/panel/session/view test TUs), `libadi_ui_shell.a`, `adi_ui_shell_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, and `ui_main.cpp.o`. (`adi_ui_seams_tests` skipped on GCC 12 because base `1baf1fd8c` predates DF-W39's `-fsanitize-trap` fix.) | **PASS (13/13 non-shell suites):** `adi_shaper_tests`, `adi_shaper_filter_tests`, `adi_shaper_sweep_tests`, `adi_shaper_drive_tests`, `adi_shaper_crush_tests`, `adi_shaper_time_tests`, `adi_shaper_pd_tests`, `adi_shaper_wave_tests`, `adi_shaper_panel_tests` (PASS; prints `juce_Component.cpp:3079` unshown-focus assertions already noted by window lane for clones), `adi_shaper_panel_session_tests`, `adi_shaper_panel_view_tests`, `adi_ui_document_tests` (**319/0**), `adi_ui_window_state_tests` (**129/0**). In `adi_ui_shell_tests`, `shaperWrench` **PASSED** (`[shell] begin shaperWrench` -> `end shaperWrench`); suite later fails/crashes in `browserDevices` due to base `#716`'s pre-fix fixture fault (already documented in `window.md`). | window + clones — **PASS (strict GCC `-Wconversion` casts and new panel/session/view/shaperWrench tests confirmed clean)** |
| `window/shaper-panel-fixes` | `c10003c49` | Clang 14.0.6 + libstdc++ 12, Debug `-g0 -DJUCE_ALSA=0 -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON` | **0 warnings, 0 errors** on all 9 touched `.cpp` TUs (`adi_shaper_wave_tests.cpp.o`, `adi_shaper_panel.cpp.o`, `adi_shaper_panel_tests.cpp.o`, `adi_shaper_panel_session.cpp.o`, `adi_shaper_panel_session_tests.cpp.o`, `adi_shaper_panel_view.cpp.o`, `adi_shaper_panel_view_tests.cpp.o`, `ui_shell.cpp.o`, `test_ui_shell.cpp.o`). Full `adi_core` link skipped on Clang 14 because base `1baf1fd8c` predates DF-E69 (`src/adi/project_files.cpp:308`). | Compile-only verification of all touched TUs clean on Clang 14 `-Werror` | window + clones — **PASS** |

---

## 2026-11-24 — Engine review fixes on all four after-3-December PLAN branches (`SRF-09`, `SRF-10`, `PD-15`, `CO-01`)

Addressed every finding from win's 24 November engine review in `collab/win.md` (`aef709ad6`) across all four after-3-December PLAN branches, rebased/merged on `main` (`a44834a98`), and re-verified on GCC 12.2, Clang 14.0.6, ASan+LSan+UBSan, and TSan. All four branches stay strictly within their loaned paths (`collab/prompts/2026-11-22-gemini-queue.md`) and land after 3 December (`ADR-0252 d4`).

### 1. `gemini/srf09-osc-core` (`94ba8bce4`, merged `main` `a44834a98`)

- **Files touched (loaned paths only):** `src/adi/osc_codec.hpp`/`.cpp`, `src/adi/osc_namespace.hpp`/`.cpp`, `tests/test_osc_codec.cpp`, `tests/test_osc_namespace.cpp`, `tests/fuzz_osc_codec.cpp`, `CMakeLists.txt`.
- **Review fixes:**
  1. **Address unification with SRF-10:** `/adi/track/{n}`, `/adi/track/{n}/send/{s}`, `/adi/track/{n}/device/{d}/param/{p}`, `/adi/master/device/{d}/param/{p}`, and `/adi/focused/device/param/{p}` all parse canonical positive 64-bit stable ids (`std::uint64_t`) matching SRF-10 OSCQuery `FULL_PATH`s (non-canonical forms such as leading zeros or `0` are refused).
  2. **Nudge echo suppression:** `canonicalFeedAddress()` strips `"/nudge"` so nudges suppress the actual feed-bearing parameter/dial address instead of a non-feed address; gesture addresses return empty so they never poison feed suppression.
  3. **Refused / clamped / nudged / unchanged confirmation:** added `confirmNextFlush_` tracking so refused (`InvalidArgument` or sink-refused), clamped, nudged, and unchanged writes suppress same-flush echo and confirm the true settled feed value back to the sender on the next flush.
  4. **Medium findings:** added explicit `/gesture` addresses plus automatic begin/end gesture bracketing on continuous strip/param/macro/dial writes (`ADR-0181 d2`) with `endClientGestures()` / `endAllGestures()`; added `BindPolicy` / `validateBindPolicy()` refusing wildcard binds (`0.0.0.0`, `::`, `*`), privileged ports (`< 1024`), and non-loopback addresses without `trustedNetworkAcknowledged` (`ADR-0185 d4`, `ADR-0188 d7`); added message-thread ownership contract (`ownerThread_`, `adoptCurrentThread()`, failing closed with `DispatchStatus::WrongThread`).
- **Verification (`94ba8bce4`):**

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.2.0 | `-DADI_WERROR=ON` (Debug, full CMake + standalone) | `adi_osc_codec_tests` **208/0**, `adi_osc_namespace_tests` **379/0** (0 warnings) | PASS |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug, full CMake + standalone) | `adi_osc_codec_tests` **208/0**, `adi_osc_namespace_tests` **379/0** (0 warnings) | PASS |
| GCC 12.2.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined` (`detect_leaks=1:alloc_dealloc_mismatch=1`) | `adi_osc_codec_tests` **208/0**, `adi_osc_namespace_tests` **379/0** (0 reports) | PASS |
| GCC 12.2.0 TSan | `-O1 -g1 -fsanitize=thread` (`setarch x86_64 -R`) | `adi_osc_namespace_tests` **379/0** (0 races) | PASS |

**Review requested: `gemini/srf09-osc-core` at `94ba8bce4`** (lands after 3 December; PR requested only after engine passes this head).

---

### 2. `gemini/srf10-oscquery-core` (`13717f7cd`, stacked on `gemini/srf09-osc-core` `94ba8bce4`)

- **Files touched (loaned paths only):** `src/adi/oscquery.hpp`/`.cpp`, `tests/test_oscquery.cpp`, `tests/test_oscquery_http.cpp`, `tests/fuzz_oscquery.cpp`, `CMakeLists.txt` (plus stacked SRF-09 files).
- **Review fixes:**
  1. **Blocker (MSVC C1060):** replaced the deeply nested `Json{...}` initializer list in `tests/test_oscquery.cpp` with a flat raw-string `Json::parse(R"json(...)json")` golden and split the HTTP / `?HOST_INFO` / `Host` checks into `tests/test_oscquery_http.cpp`.
  2. **Blocker (address split with SRF-09):** unified 1-to-1 with SRF-09 stable 64-bit ids and added `testSrf09AddressParity()` verifying every leaf `FULL_PATH` emitted by `build()` resolves through `adi::osc::resolveAddress()`.
  3. **Major (UTF-8 throw):** replaced every `.dump()` call in `src/adi/oscquery.cpp` with `j.dump(-1, ' ', false, Json::error_handler_t::replace)` so invalid UTF-8 bytes emit U+FFFD and never throw.
  4. **Major (DNS rebinding):** `parseHttpRequest()` now requires a single syntactically valid `Host` header (400 on missing, duplicate, or malformed `Host`), and `handleHttpRequest()` enforces `isHostAllowed()` against loopback, `oscIp`, and `allowedHosts` (plus `httpPort` when configured), returning `403 Forbidden` on disallowed hosts.
- **Verification (`13717f7cd`):**

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.2.0 | `-DADI_WERROR=ON` (Debug, full CMake + standalone) | `adi_oscquery_tests` **123/0** (0 warnings) | PASS |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug, full CMake + standalone) | `adi_oscquery_tests` **123/0** (0 warnings) | PASS |
| GCC 12.2.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined` (`detect_leaks=1:alloc_dealloc_mismatch=1`) | `adi_oscquery_tests` **123/0** (0 reports) | PASS |
| Clang 14.0.6 / GCC 12.2.0 fuzz harness | standalone `tests/fuzz_oscquery.cpp` + `src/adi/oscquery.cpp` alone (`-Werror` on Clang 14; ASan+LSan+UBSan seed replay on GCC 12) | 0 warnings, 0 ASan/LSan/UBSan reports | PASS |

**Review requested: `gemini/srf10-oscquery-core` at `13717f7cd`** (stacked on `gemini/srf09-osc-core` `94ba8bce4`; lands after 3 December; PR requested only after engine passes this head).

---

### 3. `gemini/pd15-project-paste` (`81e487a25`, merged `main` `a44834a98`)

- **Files touched (loaned paths only):** `src/adi/project_paste.hpp`/`.cpp`, `tests/test_project_paste.cpp`, `CMakeLists.txt`.
- **Review fixes:**
  1. **ADR-0068 d5 in-place media reference:** zero files are copied into `dest/audio/`; pasted `media_files` rows record the resolved `abs_path_hint` and `rel_path = NULL` (preserving `missing = 1` with the resolved `abs_path_hint` when absent on disk so `dest` relinks by hash).
  2. **Strict BLAKE3 hash validation:** refuses empty or malformed `hash_blake3` (requires 64 hex chars) explicitly — never deduplicates on `""`.
  3. **Take lanes:** copies `lanes WHERE kind = 'take'` via `createTakeLane()` (in reverse `ord` order to preserve exact ordering) + `lane.setMute`, and remaps `clips.lane_id` so take-lane clips stay on their take lanes.
  4. **Group tracks:** pasting a group track recursively pastes its full descendant subtree (`parent_id` and `index_in_parent` remapped) along with `group_summing` and `return_send_taps`.
  5. **Alias links:** preserves internal `alias_of` links across the pasted track/group (topological order: master before alias); clears external alias links and reports them in `result.warnings`.
  6. **Track tables & sends:** copies `mixer_pan_settings` (split pan), `track_recording_options`, and `routing` sends + `routing_send_taps` (mapping to pasted or unique name-matched destination returns); reports unmappable sends and non-default `mixer_strip.pan_law` (no `mixer.setPanLaw` op exists in `ops_catalog.cpp` yet) in `result.warnings` instead of dropping silently.
  7. **Tests:** expanded `tests/test_project_paste.cpp` to cover MIDI (`event_streams` + `note_expression`), take lanes, group subtree + summing, internal/external aliases, split pan, recording options, sends, empty-hash refusal, and all refusals (read-only dest, missing track, master track, nested rack, hash mismatch, audio thread).
- **Verification (`81e487a25`):**

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.2.0 | `-DADI_WERROR=ON` (Debug) | `adi_project_paste_tests` **112/0** (0 warnings) | PASS |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug) | `adi_project_paste_tests` **112/0** (0 warnings) | PASS |
| GCC 12.2.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined -DADI_WERROR=OFF` (`detect_leaks=1:alloc_dealloc_mismatch=1`) | `adi_project_paste_tests` **112/0** (0 reports) | PASS |
| GCC 12.2.0 TSan | `-O1 -g1 -fsanitize=thread -DADI_WERROR=OFF` (`setarch x86_64 -R`) | `adi_project_paste_tests` **112/0** (0 races) | PASS |

**Review requested: `gemini/pd15-project-paste` at `81e487a25`** (lands after 3 December; PR requested only after engine passes this head).

---

### 4. `gemini/co01-collab-core` (`4de5cc8ec`, merged `main` `a44834a98`)

- **Files touched (loaned paths only):** `src/adi/collab/batch.hpp`/`.cpp`, `src/adi/collab/fractional_key.hpp`/`.cpp`, `src/adi/collab/fake_object_store.hpp`/`.cpp`, `src/adi/collab/replica.hpp`/`.cpp`, `tests/test_collab_fractional.cpp`, `tests/test_collab_sync.cpp`, `CMakeLists.txt`.
- **Review fixes:**
  1. **Bounded hostile CBOR validation:** added iterative, zero-recursion `validateCborLimits()` before `decodeFromLog()` capping packet size, nesting depth (32 across arrays/maps/tags), and item count (65536); 10,000-deep hostile CBOR is rejected without stack overflow.
  2. **Strict non-narrowing integer decoding:** `readStrictUint64`, `readStrictInt64`, and `readStrictUint32` refuse floats, booleans, negatives in unsigned fields, and `> 32`-bit overflow in `idSpace`.
  3. **Non-throwing op apply:** `updateOrderKeysForOp()` and `applyBatchToStore()` / `syncStep()` are `noexcept` against malformed op payloads, rejecting bad payloads deterministically instead of throwing out of `syncStep()`.
  4. **Verified rewind:** `rewindPending()` verifies every pending `localTxnId` against `history.nextUndo()->txnId` before calling `history.undo()`, failing with `SyncStatus::Error` rather than undoing unrelated user edits.
  5. **Restart persistence:** persists `appliedSeq`, `localLamport`, `localBatchCounter`, `vector`, `baseOrderKeys`, `appliedBatchIds`, and `allocatorCounters` in Layer-3 `session_state` (excluded from `digestProject()`, no schema change) so restarted replicas preserve exact fractional order keys and monotonic batch/row ids.
  6. **No wedge on corrupt sequenced slot:** one corrupt, malformed, or invalid-id-space sequenced slot is skipped/rejected deterministically (`skippedBadBatchCount` / `rejectedRemoteBatchCount`, `appliedSeq_` advances) so sync never wedges.
  7. **Remote id-space validation:** `validateBatchIdSpace()` enforces `idSpaceOf(id) == batch.idSpace && idCounterOf(id) > 0` on all row-creating ops in batches.
  8. **Remote-commit seam:** added injectable `RemoteCommitHook` on `CollabReplica` so the core delegates remote commits cleanly once the engine lands `CommitOptions::remote` outside our loan.
- **Verification (`4de5cc8ec`):**

| Compiler / tool | Flags | Suites & counts | Verdict |
|---|---|---|---|
| GCC 12.2.0 | `-DADI_WERROR=ON` (Debug) | `adi_collab_fractional_tests` **692/0**, `adi_collab_sync_tests` **65/0** (0 warnings) | PASS |
| Clang 14.0.6 + libstdc++ 12 | `-DADI_WERROR=ON` (Debug) | `adi_collab_fractional_tests` **692/0**, `adi_collab_sync_tests` **65/0** (0 warnings) | PASS |
| GCC 12.2.0 ASan+LSan+UBSan | `-O1 -g1 -fsanitize=address,undefined -DADI_WERROR=OFF` (`detect_leaks=1:alloc_dealloc_mismatch=1`) | `adi_collab_fractional_tests` **692/0**, `adi_collab_sync_tests` **65/0** (0 reports) | PASS |
| GCC 12.2.0 TSan | `-O1 -g1 -fsanitize=thread -DADI_WERROR=OFF` (`setarch x86_64 -R`) | `adi_collab_sync_tests` **65/0** (0 races) | PASS |

**Review requested: `gemini/co01-collab-core` at `4de5cc8ec`** (lands after 3 December; PR requested only after engine passes this head).

### Needs from engine (outside our loaned paths)

- **For `PD-15`:** a `mixer.setPanLaw` op in `ops_catalog.cpp` so non-default `mixer_strip.pan_law` values can be pasted through the command layer (today `project_paste.cpp` preserves the default and reports non-default `pan_law` in `result.warnings`).
- **For `CO-01` (per queue `Not yours`):**
  1. `CommitOptions::remote` in the store/history layer (writing remote author `op_clocks` and retiring superseded unsequenced rows on rebase; `CollabReplica` already exposes `RemoteCommitHook` to plug it in).
  2. Id-space integration in `row_ids.*` (the upper-32-bit `idSpace` + lower-32-bit counter allocator currently lives in `src/adi/collab/batch.*`).
  3. Machine-local column exclusion in `digest.cpp` and schema minor reservation for `order_keys` / `sync_vectors` if promoted from Layer-3 `session_state` to Layer-1 tables.

---

## 2026-11-24 — 24 November Linux proofs: remaining six fix branches (Items 2b–2g)

All six remaining branches from win's 24 November prompt verified on Debian 12 (Linux x86_64, GCC 12.2.0 and Clang 14.0.6 with libstdc++ 12; JUCE 9.0.5 `d60b7a780` with `-DJUCE_ALSA=0` for the JUCE-ON check). Item 1 (`land/window-1124`) and Item 2a (`window/df-w40-clang14-lambda` `37e26e69`) were logged at `d3e39fa2`.

| Item | Branch | Head SHA | Compiler & Flags | Suites / Counts | Verdict |
|---|---|---|---|---|---|
| 2b | `mixview/df-m63-m64-test-ub` | `1245f211` | GCC 12.2, Debug `-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer`, `ASAN_OPTIONS=detect_leaks=1:alloc_dealloc_mismatch=1:halt_on_error=1`, `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` | `adi_mix_gate_tests`: **371/0** (2,670,592 samples, 0/0 callback allocs/deallocs); `adi_mix_opto_gain_tests`: **309/0** (0/0 callback allocs/deallocs); 0 ASan/LSan/UBSan reports | **PASS — DF-M63 & DF-M64 confirmed fixed** |
| 2b | `mixview/df-m63-m64-test-ub` | `1245f211` | GCC 12.2, Debug `-g0 -D_GLIBCXX_DEBUG -DADI_WERROR=ON` | `adi_mix_gate_tests`: **371/0**; `adi_mix_opto_gain_tests`: **309/0**; 0 aborts, 0 warnings | **PASS** |
| 2c | `devices/df-e67a-operator-new-forms` | `de0e353a` | GCC 12.2, Debug `-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer`, `ASAN_OPTIONS=detect_leaks=0:alloc_dealloc_mismatch=1:halt_on_error=1`, `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` | `adi_replace_operator_new_tests`: **39/0**; `adi_builtin_devices_tests`: **246/0**; `adi_oneshot_tests`: **359/0**; `adi_pd_native_devices_tests`: **287/0**; `adi_sampler_tests`: **119/0**; 0 `alloc-dealloc-mismatch` / ASan / UBSan reports | **PASS — DF-E67 (a) confirmed fixed** |
| 2d | `mixview/df-m66-focus-mailbox-checks` | `b8daf1d5` | GCC 12.2, Release `-O3 -DNDEBUG -DADI_WERROR=OFF` (see note below; GCC 12.2 Debug `-g0 -DADI_WERROR=ON` also compiled clean) | `adi_mix_focus_tests`: **200/200 runs PASS** (480 checks, 0 failures, 0/0 callback allocs/deallocs per run) | **PASS — DF-M66 confirmed fixed** |
| 2d | `mixview/df-m66-focus-mailbox-checks` | `b8daf1d5` | Clang 14.0.6 + libstdc++ 12, Release `-O3 -DNDEBUG -DADI_WERROR=ON` | `adi_mix_focus_tests`: **200/200 runs PASS** (480 checks, 0 failures, 0/0 callback allocs/deallocs per run, 0 warnings) | **PASS (400/400 total runs green)** |
| 2e | `mixview/df-m67-limiter-unchanged-prepare` | `2808100e` | GCC 12.2, Debug `-g0 -DADI_WERROR=ON` (0 ADI warnings) | `adi_core` + `adi_mix_limiter_tests` **284/0**, `adi_mix_functions_tests` **44/0**, `adi_mix_compressor_host_tests` **110/0** (0/0 callback allocs), `adi_mix_eq_host_tests` **941/0**, `adi_builtin_devices_tests` **250/0** | **PASS — DF-M67 & DF-M36 confirmed** |
| 2e | `mixview/df-m67-limiter-unchanged-prepare` | `2808100e` | Clang 14.0.6 + libstdc++ 12, Debug `-g0 -DADI_WERROR=ON` (0 warnings) | `adi_core` + `adi_mix_limiter_tests` **284/0**, `adi_mix_functions_tests` **44/0**, `adi_mix_compressor_host_tests` **110/0** (0/0 callback allocs), `adi_mix_eq_host_tests` **941/0**, `adi_builtin_devices_tests` **250/0** | **PASS** |
| 2f | `mixview/df-m65-function-host-fp-contract` | `39242769` | GCC 12.2 & Clang 14.0.6 + libstdc++ 12, Debug `-g0 -DADI_WERROR=ON` (0 warnings on both) | `adi_core` + `adi_mix_functions_tests` **44/0**, `adi_mix_limiter_tests` **280/0**, `adi_mix_compressor_host_tests` **110/0** on both compilers; `compile_commands.json` confirmed `-ffp-contract=off` on `src/juce/mix_function_host.cpp`, `src/juce/mix_compressor_host.cpp`, `tests/test_mix_limiter.cpp`, `tests/test_mix_compressor_host.cpp` on both compilers | **PASS (Linux build + flag verified; macOS arm64 leg is the runtime proof)** |
| 2g | `engine/df-e17a-move-overlap` | `98ee01f8` | GCC 12.2, Debug `-g0 -DADI_WERROR=ON` (headless, 0 warnings) | `adi_clip_edit_tests` **446/0**, `adi_take_lane_ops_tests` **82/0**, `adi_edit_plan_tests` **680/0**, `adi_ops_tests` **140/0**, `adi_history_tests` **148/0** (`adi_ui_seams_tests` hits pre-`#739` DF-W39 `-fsanitize-trap=signed-integer-overflow` on GCC 12 because `98ee01f8` predates `#739`; fixed on `main` `b0f3248f`) | **PASS** |
| 2g | `engine/df-e17a-move-overlap` | `98ee01f8` | Clang 14.0.6 + libstdc++ 12, Debug `-g0 -DADI_WERROR=ON` (headless, 0 warnings) | `adi_clip_edit_tests` **446/0**, `adi_ui_seams_tests` **581/0**, `adi_take_lane_ops_tests` **82/0**, `adi_edit_plan_tests` **680/0**, `adi_ops_tests` **140/0**, `adi_history_tests` **148/0** | **PASS** |
| 2g | `engine/df-e17a-move-overlap` | `98ee01f8` | Clang 14.0.6 + libstdc++ 12, Debug `-g0 -DJUCE_ALSA=0 -DADI_WITH_JUCE=ON -DADI_WERROR=ON` | `CMakeFiles/adi_ui_shell.dir/src/juce/ui_shell.cpp.o` compiled clean (**0 errors, 0 warnings**) | **PASS** |

### New finding noted during Item 2d (not fixed; reported for Mix View)
- **`tests/test_mix_focus.cpp:1325`** (owner: Mix View): GCC 12.2 Release (`-O3 -DADI_WERROR=ON`) emits `-Werror=mismatched-new-delete` (`'void free(void*)' called on pointer returned from a mismatched allocation function`) when inlining `std::vector<double>` deallocation into the inline `void operator delete(void* p) noexcept { ... std::free(p); }` defined directly in `test_mix_focus.cpp` (same family as DF-E66 / DF-E67 (a); `test_mix_focus.cpp` does not yet use `replace_operator_new.hpp`). Debug (`-O0`) on GCC 12.2 and Release (`-O3`) on Clang 14.0.6 both compile with `-DADI_WERROR=ON` without warning. Repro: `cmake -B b -DCMAKE_BUILD_TYPE=Release -DADI_WITH_JUCE=OFF -DADI_WERROR=ON -DCMAKE_CXX_COMPILER=g++ && cmake --build b --target adi_mix_focus_tests`.

### Next up
- Win's engine reviews of our four after-3-December PLAN branches (`gemini/srf09-osc-core`, `gemini/srf10-oscquery-core`, `gemini/pd15-project-paste`, `gemini/co01-collab-core`) are now on `main` in `collab/win.md` (`aef709ad6`). Addressing every review finding on those four branches next (highest priority per standing queue before requesting re-review; all land after 3 December).

---

## 2026-11-24 — Queue item 1 (`PR #739` `land/window-1124`) and item 2a (`window/df-w40-clang14-lambda`)

**For win.** Verified PR `#739` (`land/window-1124`, initial head `51614964` and updated head `357a64d0`) and DF-W40 (`window/df-w40-clang14-lambda` at `37e26e69`) on Linux with pinned JUCE 9.0.5 (`d60b7a780`, fetched via `adi_daw/tools/fetch_external.sh --with-juce`). Note: this Debian 12 VM has GCC 12.2.0 and Clang 14.0.6 with libstdc++ 12 (**no GCC 13** installed, so the GCC 13 leg for DF-E71 and `adi_play` could not be run here) and lacks `libasound2-dev`, so JUCE-ON builds pass `-DJUCE_ALSA=0` alongside `-g0 -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`.

### 1. PR `#739` — `land/window-1124` (`51614964` -> `357a64d0`)

- **Validator (`357a64d0`):** `python3 adi_daw/tools/validate_parity.py --self-test` -> **PASS** (`self-test: passes on the tree, fails on a planted bad tag`).
- **GCC 12.2.0 (`-DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-g0" -DCMAKE_CXX_FLAGS_DEBUG="-g0 -DJUCE_ALSA=0" -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`):**
  - Build: **PASS** (`558/558` on `51614964`, `557/557` incremental on `357a64d0`; 0 warnings across `adi_ui_shell_tests`, `adi_ui_seams_tests`, `adi_ui_document_tests`, `adi_ui_window_state_tests`, `adi_play_render_tests`, `adi_play_quantize_tests`, and `adi_app`).
  - Test runs (`env -u DISPLAY`):
    - `adi_ui_shell_tests` (`357a64d0`): **PASS — 3157 checks, 0 failures** (`juce_XWindowSystem_linux.cpp:2703` counted apart as expected; note earlier head `51614964` failed 1/3157 on that assertion before `357a64d0` updated `ui_test_hygiene.hpp`).
    - `adi_ui_seams_tests` (`51614964`; unchanged in `357a64d0`): **PASS — 580 checks, 0 failures** (DF-W39 confirmed: CMake selected `-fsanitize-undefined-trap-on-error`).
    - `adi_ui_document_tests` (`51614964`; unchanged in `357a64d0`): **PASS — 343 checks, 0 failures**.
    - `adi_ui_window_state_tests` (`51614964`; unchanged in `357a64d0`): **PASS — 177 checks, 0 failures**.
    - `adi_play_quantize_tests` (`51614964`; unchanged in `357a64d0`): **PASS — 40 checks, 0 failures**.
    - `adi_play_render_tests` (`51614964`; unchanged in `357a64d0`): **1 expected FAIL (DF-E76)** — `PASS -- known VST3 identities and paths require no discovery during instance load`, then `JUCE Assertion failure in juce_VST3PluginFormatImpl.h:1117` / `FAIL -- same canonical module projects saved alias spelling without rewriting its exact VST3 UID`.
- **Clang 14.0.6 + libstdc++ 12 (`-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-g0" -DCMAKE_CXX_FLAGS_DEBUG="-g0 -DJUCE_ALSA=0" -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`, `ninja -k 0` on `51614964`):**
  - Build: **`700/703` PASS (0 warnings)**; the **sole** compile error is the known **DF-W40** structured-binding lambda capture at `src/juce/ui_devices.cpp:1016:41` (`reference to local binding 'metadata'`), which blocks linking `adi_ui_shell`, `adi_ui_shell_tests`, and `adi_app` until `window/df-w40-clang14-lambda` lands.
  - Test runs (`env -u DISPLAY`) on all suites that linked:
    - `adi_ui_seams_tests`: **PASS — 580 checks, 0 failures**.
    - `adi_ui_document_tests`: **PASS — 343 checks, 0 failures**.
    - `adi_ui_window_state_tests`: **PASS — 177 checks, 0 failures**.
    - `adi_play_quantize_tests`: **PASS — 40 checks, 0 failures**.
    - `adi_play_render_tests`: **1 expected FAIL (DF-E76)** (`alias.vst3`, identical to GCC 12.2).
- **Verdict (`land/window-1124` at `357a64d0`):** **PASS** on GCC 12.2 (all 5 non-DF-E76 suites + `validate_parity.py --self-test` green; `adi_play_render_tests` hits only known DF-E76) and **PASS modulo DF-W40** on Clang 14.0.6 + libstdc++ 12. GCC 13 leg unavailable on this VM.

### 2a. `window/df-w40-clang14-lambda` (`37e26e69`) — DF-W40 proof

- **Build:** Clang 14.0.6 + libstdc++ 12 (`-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-g0" -DCMAKE_CXX_FLAGS_DEBUG="-g0 -DJUCE_ALSA=0" -DADI_WITH_JUCE=ON -DADI_WITH_PD=ON -DADI_WERROR=ON`).
- **Result:** `src/juce/ui_devices.cpp`, `libadi_ui_shell.a`, `ADI` (`adi_app`), and `adi_ui_shell_tests` all compiled and linked with **0 errors, 0 warnings** (`118/118` incremental steps).
- **Test run (`env -u DISPLAY`):** `adi_ui_shell_tests` **PASS — 3098 checks, 0 failures** (`RC=0`).
- **Verdict:** **DF-W40 confirmed fixed** on Clang 14.0.6 + libstdc++ 12 JUCE-ON `-DADI_WERROR=ON`.

(No PR requested; run-only verification.)

---

## 2026-11-23 — DF-E65 (ThreadSanitizer) and DF-E69 (Clang 14 + libstdc++ 12) closeout verification on `main` (`01c70983`, post-`a0dbb568`)

**For win (to close DF-E65 and DF-E69).** Both fixes landed in `#735` (`cb16116b`), verified on `origin/main` at `01c70983` (descendant of `a0dbb568`), with no local patches (DF-M62 is on `main` via `#733`).

### 1. DF-E65 — ThreadSanitizer on `adi_progressive_decode_tests` and `adi_pcm_stream_tests`

- **Build:** GCC 12.2.0 (`-DCMAKE_BUILD_TYPE=None -DCMAKE_C_FLAGS="-O1 -g1 -fsanitize=thread" -DCMAKE_CXX_FLAGS="-O1 -g1 -fsanitize=thread" -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`). Confirmed `src/adi/audio/decode_libs.c` (`stb_vorbis.c`) compiled with `-O1 -g1 -fsanitize=thread`.
- **Run (`TSAN_OPTIONS="halt_on_error=1:exitcode=66"`, `setarch x86_64 -R`):**

| Suite | Repeats | Checks per run | TSan reports | Result |
|---|---:|---:|---:|---|
| `adi_pcm_stream_tests` | 5 / 5 | 54 checks, 0 failures | 0 | **PASS** |
| `adi_progressive_decode_tests` | 5 / 5 | 100 checks, 0 failures | 0 | **PASS** |

- **Verdict:** **DF-E65 confirmed fixed** — the `stb_vorbis` `crc_table` data race is gone under ThreadSanitizer; ready for win to close.

### 2. DF-E69 — Clang 14.0.6 + libstdc++ 12 (`-DADI_WERROR=ON`) on all 11 named units

- **Build:** Clang 14.0.6 against Debian 12 libstdc++ 12 (`-DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG="-g0" -DCMAKE_CXX_FLAGS_DEBUG="-g0" -DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`, zero local patches). Built `adi_core` and all 7 test targets covering the 11 DF-E69 units (`462/462` ninja steps, **0 errors, 0 warnings**).
- **All 11 DF-E69 units verified compiled to object files:**
  - **(a) `timeline_clips.hpp` (8 units):** `src/adi/engine/automation_clips.cpp`, `src/adi/engine/clip_playback.cpp`, `src/adi/engine/gain_stage.cpp`, `src/adi/engine/midi_clips.cpp`, `src/adi/engine/midi_controllers.cpp`, `src/adi/render/freeze_capture.cpp`, `src/adi/freeze_commands.cpp`, `tests/test_take_lane_ops.cpp`.
  - **(b) structured-binding lambda captures (4 units; `midi_clips.cpp` shared with (a)):** `src/adi/engine/midi_clips.cpp`, `src/adi/engine/param_ops.cpp`, `src/adi/project_files.cpp`, `tests/test_gain_stage.cpp`.
- **CTest on the Clang 14.0.6 build (`7/7` PASS, `35.27 s`):** `adi_project_files_tests` (1.48 s), `adi_param_edits_tests` (0.38 s), `adi_take_lane_ops_tests` (0.55 s), `adi_midi_clips_tests` (8.76 s), `adi_gain_stage_tests` (4.21 s), `adi_freeze_commands_tests` (9.11 s), `adi_clip_playback_tests` (35.26 s).
- **Verdict:** **DF-E69 confirmed fixed** on Clang 14.0.6 + libstdc++ 12 `-DADI_WERROR=ON`; ready for win to close. (The separate window JUCE-tier structured-binding site remains tracked under DF-W40.)

(No PR requested; run-only closeout verification.)

---

## 2026-11-23 — Queue item 2 (PR-BUILDS, Round 7): all 17 remaining unmerged `engine` maximal tips on GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`

**For win and the engine seat.** Verified all 17 remaining live `engine/*` PR-requested maximal tips sitting outside `land/engine-1123` / `land/engine-1123b` on Linux GCC 12.2.0 `-DADI_WERROR=ON` (`-g0`, Pd on, JUCE off, transient local DF-M62 patch) and Clang 14.0.6 `-Werror` across every changed headless TU, plus affected CTest suites.

### Summary table

| Branch | SHA | GCC 12.2 `-DADI_WERROR=ON` | Clang 14.0.6 `-Werror` (changed headless TUs) | CTest (affected suites) | Owner / Notes |
|---|---|---|---|---|---|
| `engine/au08-simplify-envelope` | `be846d1b` | **PASS** (0 warnings) | **PASS** (6/6 TUs) | **PASS** (12/12) | `engine` — clean |
| `engine/au08-envelope-clipboard` | `9ad32e5e` | **PASS** (0 warnings) | **PASS** (5/5 TUs) | **PASS** (12/12) | `engine` — clean |
| `engine/au08-clear-clip-envelope` | `75ae50ef` | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (12/12) | `engine` — clean |
| `engine/tm-ls03-midi-transport-edges` | `eb545c1e` | **PASS** (0 warnings) | **PASS** (6/6 TUs) | **PASS** (10/10) | `engine` — clean |
| `engine/tm-ic04-otio-linear-writer` | `2f414469` | **PASS** (0 warnings) | **PASS** (5/5 TUs) | **PASS** (4/4) | `engine` — clean |
| `engine/ex02-via-main-routing` | `99c36e2e` | **PASS** (0 warnings) | **PASS** (6/6 TUs) | **PASS** (9/9) | `engine` — clean |
| `engine/pd14-project-templates` | `ca5cd357` | **PASS** (0 warnings) | **PASS on new code** (2/3 TUs; `project_files.cpp:386` is pre-existing DF-E69 from `main:308`) | **PASS** (9/9) | `engine` — clean |
| `engine/tm-fc01-bounce-mixer` | `8bc053ca` | **PASS** (0 warnings) | **PASS** (4/4 TUs) | **PASS** (4/4) | `engine` — clean |
| `engine/mx33-sync-spikes` | `53fad1c3` | **PASS** (0 warnings) | **PASS** (7/7 TUs) | **PASS** (3/3) | `engine` — clean |
| `engine/srf04-controller-nudge` | `45e69a22` | **PASS** (0 warnings) | **PASS** (3/3 TUs) | **PASS** (12/12) | `engine` — clean |
| `engine/pd04-analysis-publication` | `da074f14` | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (4/4) | `engine` — clean |
| `engine/tm-md04-wave-metadata` | `d59778d7` | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (4/4) | `engine` — clean |
| `engine/tm-tt01-tempo-ramps` | `8f0705db` | **PASS** (0 warnings) | **FAIL** (25/29 TUs; 4 fail on inherited `timeline_clips.hpp:13` + pre-existing DF-E69 `midi_clips.cpp:656`) | **FAIL** (50/51: **`adi_transport_info_tests` 6 failures**) | `engine` — finding 1 below |
| `engine/tm-sv01-launch-quantization` | `a676ca80` | **PASS** (0 warnings) | **PASS** (9/9 TUs) | **PASS** (11/11) | `engine` — clean |
| `engine/dev28-main-loudness-meter` | `f8308a55` | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (1/1) | `engine` — clean |
| `engine/dev13-node-segment-quantum` | `59453a16` | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (4/4) | `engine` — clean |
| `engine/dev17-note-identity` | `4af8d018` | **PASS** (0 warnings) | **FAIL** (8/10 TUs; 2 fail on inherited `timeline_clips.hpp:13` + pre-existing DF-E69 `midi_clips.cpp:662`; 3 JUCE-off skipped) | **FAIL** (19/20: **`adi_midi_capture_tests` 3 failures**) | `engine` — finding 2 below |

### New findings (do not fix here; for win / engine)

1. **CTest failure on `engine/tm-tt01-tempo-ramps` (`8f0705db`) — `adi_transport_info_tests` (owner: `engine`)**
   - 6 failed assertions in `adi_transport_info_tests` (`50/51` other affected suites passed):
     - `FAIL stored ramp uses step BPM including change boundary` (×3)
     - `FAIL known bar/beat at tempo change`
     - `FAIL known bar/beat at truncated-bar meter change`
     - `FAIL quarter remainder independent of signature denominator`
   - Smallest repro: checkout `8f0705db`, build and run `adi_transport_info_tests` (Linux GCC 12.2 Debug).

2. **CTest failure on `engine/dev17-note-identity` (`4af8d018`) — `adi_midi_capture_tests` (owner: `engine`)**
   - 3 failed assertions in `adi_midi_capture_tests` (`19/20` other affected suites passed):
     - `FAIL: stored ANOT retains original full uint64 identities and exact source/release velocity words` (×2)
     - `FAIL: native Capture validates binary records, addresses, IDs and closed packets and rolls back every late refusal`
   - Smallest repro: checkout `4af8d018`, build and run `adi_midi_capture_tests` (Linux GCC 12.2 Debug).

(No PR requested; run-only verification round.)

---

## 2026-11-23 — Queue item 2 (PR-BUILDS, Round 6): after-3-December combined tips and remaining standalone heads (`mixview`, `clones`, `devices`, `engine-win`, `window`, `window-fn`)

**For win and seat owners.** Verified 17 remaining PR-requested maximal tips sitting outside `land/*-1123b` on Linux GCC 12.2.0 `-DADI_WERROR=ON` (`-g0`, Pd on, JUCE off) and Clang 14.0.6 `-Werror` across every changed headless TU, plus affected CTest suites. Transient local DF-M62 patch (`FloatRealTransform.h:61`) was applied ONLY where DF-M62 was absent (`mixview/review-scope-lands-after-2026-12-03` built with **no** local DF-M62 patch).

### Summary table

| Branch | SHA | DF-M62 local patch | GCC 12.2 `-DADI_WERROR=ON` | Clang 14.0.6 `-Werror` (changed headless TUs) | CTest (affected suites) | Owner / Notes |
|---|---|---|---|---|---|---|
| `mixview/review-scope-lands-after-2026-12-03` | `58817912` | **None** (`d22b81c1` in stack) | **PASS** (0 warnings) | **FAIL** (10/11 TUs; **NEW** `shared_analysis.cpp:561:19`; 9 JUCE-off skipped) | **PASS** (14/14) | `mixview` — finding 1 below |
| `clones/shaper-filter-steep` | `5fff5d0a` | Yes | **PASS** (0 warnings) | **PASS** (5/5 TUs) | **PASS** (6/6) | `clones` — clean |
| `devices/amxd-audit` | `9fc81e1d` | Yes | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (1/1: `adi_pd_amxd_tests`) | `devices` — clean |
| `devices/pd-midi-out` | `52782524` | Yes | **PASS** (0 warnings) | **PASS** (3/3 TUs) | **PASS** (2/2: `adi_engine_tests`, `adi_pd_engine_tests`) | `devices` — clean |
| `devices/spectral-resonator` (full DEV-22 after-3-Dec stack) | `9a6ea54f` | Yes | **FAIL** (`tests/test_vinyl_distortion.cpp:178:68` `-Werror=sign-conversion`; `ninja -k 0` confirms 0 other GCC errors across all 86 TUs) | **PASS** (86/86 TUs) | SKIP (build failed) | `devices` — finding 2 below |
| `engine-win/export-profile-validation` (combined export stack) | `2b3b7e5c` | Yes | **FAIL** (`tests/test_render_queue.cpp:827,873` `-Werror=unused-function`) | **FAIL** (14/15 TUs; same `tests/test_render_queue.cpp:827,873`) | SKIP (build failed) | `engine-win` — finding 3 below |
| `engine-win/source-hash-flac-proof` | `ab4fab82` | Yes | **PASS** (0 warnings) | **PASS** (10/10 TUs) | **PASS** (7/7) | `engine-win` — clean |
| `engine-win/project-cloud-backup` | `25bf2855` | Yes | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (6/6) | `engine-win` — clean |
| `engine-win/project-sync-folder` | `2a2d0f96` | Yes | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (3/3) | `engine-win` — clean |
| `engine-win/scanner-paused-reader-proof` | `b944e252` | Yes | **PASS** (0 warnings) | **PASS** (1/1 TU) | **PASS** (7/7) | `engine-win` — clean |
| `engine-win/scanner-clean-mode` | `9a1928bb` | Yes | **PASS** (0 warnings) | **PASS** (3/3 TUs; 1 JUCE-off skipped) | **PASS** (8/8) | `engine-win` — clean |
| `engine-win/vst3-class-id-packets` | `7d4128dc` | Yes | **PASS** (0 warnings) | **PASS** (3/3 TUs) | **PASS** (9/9) | `engine-win` — clean |
| `engine-win/recording-launch-discovery` | `0b88a229` | Yes | **PASS** (0 warnings) | **PASS** (6/6 TUs) | **PASS** (6/6) | `engine-win` — clean |
| `engine-win/comp-take-splice` | `2d911206` | Yes | **PASS** (0 warnings) | **PASS** (2/2 TUs) | **PASS** (10/10) | `engine-win` — clean |
| `window/test-hygiene` | `9e946f45` | Yes | **PASS** (`adi_core`, 0 warnings) | N/A (9/9 JUCE-gated) | compile-only (headless) | `window` — headless unaffected |
| `window/held-peak` | `8b527bbb` | Yes | **PASS** (0 warnings) | **PASS** (1/1 headless TU; 3 JUCE-off skipped) | **PASS** (1/1: `adi_ui_window_state_tests`) | `window` — clean |
| `window-fn/shaped-dither` | `93f7541b` | Yes | **PASS** (0 warnings) | **PASS** (7/7 headless TUs; 1 JUCE-off skipped) | **PASS** (6/6) | `window-fn` — clean |

### New findings (do not fix here; for win / owners)

1. **Clang 14.0.6 compile error — `adi_daw/src/adi/ui/shared_analysis.cpp:561:19` (`mixview/review-scope-lands-after-2026-12-03` `58817912`, introduced by `9d7559ac` `mixview/mx21-spectrum-crest-lands-after-2026-12-03`, owner: `mixview`)**
   - Diagnostic: `src/adi/ui/shared_analysis.cpp:561:19: error: no matching member function for call to 'emplace'` on `completed.emplace();` inside `completeWindow()`.
   - Smallest repro: checkout `58817912` and compile `src/adi/ui/shared_analysis.cpp` with `clang++` 14.0.6 `-std=c++20` using the target's include flags.

2. **GCC 12.2 `-Werror=sign-conversion` — `adi_daw/tests/test_vinyl_distortion.cpp:178:68` (`devices/spectral-resonator` `9a6ea54f` / `devices/vinyl-distortion`, owner: `devices`)**
   - Diagnostic: `tests/test_vinyl_distortion.cpp:178:68: error: conversion to 'std::size_t' {aka 'long unsigned int'} from 'int' may change the sign of the result [-Werror=sign-conversion]` on `clicks += std::abs(l[i]) > std::abs(l[i - 1]) + 0.1f ? 1 : 0;`. (Only GCC 12.2 error across all 86 TUs of `9a6ea54f`; Clang 14.0.6 passes 86/86.)
   - Smallest repro: checkout `9a6ea54f`, build `adi_vinyl_distortion_tests` with GCC 12.2 `-DADI_WERROR=ON`.

3. **GCC 12.2 and Clang 14.0.6 `-Werror=unused-function` — `adi_daw/tests/test_render_queue.cpp:827,873` (`engine-win/export-profile-validation` `2b3b7e5c`, owner: `engine-win`)**
   - Diagnostics (both GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`):
     - `tests/test_render_queue.cpp:827:6: error: unused function 'explicitDirectTaps' [-Werror=unused-function]`
     - `tests/test_render_queue.cpp:873:6: error: unused function 'directStemBatch' [-Werror=unused-function]`
   - Smallest repro: checkout `2b3b7e5c`, build `adi_render_queue_tests` with GCC 12.2 or Clang 14.0.6 `-DADI_WERROR=ON`.

(No PR requested; run-only verification round.)

---

## 2026-11-23 — Queue item 2 (PR-BUILDS, Round 5): DF-W39 confirmation (`window-fn/seams-gcc12`) and open PR stack `#722`/`#729`–`#733` (`land/clones-1123b`)

**For win and window-fn.** Verified `window-fn/seams-gcc12` (`f0830617`, closing our DF-W39 finding) and the trimmed open PR landing stack `#722` (`land/engine-win-1123` `46eaba97`) -> `#729` (`land/engine-1123b` `882c770b`) -> `#730` (`land/window-1123b` `620aa8cd`) -> `#731` (`land/mixview-1123b` `d82bafd0`) -> `#732` (`land/devices-1123b` `a78f571b`) -> `#733` (`land/clones-1123b` `f26998ef`).

### Summary table

| Branch / PR | SHA | DF-M62 local patch | GCC 12.2 `-DADI_WERROR=ON` | Clang 14.0.6 `-Werror` | CTest | Owner / Notes |
|---|---|---|---|---|---|---|
| `window-fn/seams-gcc12` (DF-W39) | `f0830617` | Yes (pre-existing) | **PASS** (`adi_ui_seams_tests`, 0 warnings; CMake `ADI_HAS_SANITIZE_TRAP_GROUP=Failed`, `ADI_HAS_SANITIZE_TRAP_ON_ERROR=Success` -> `-fsanitize=signed-integer-overflow -fsanitize-undefined-trap-on-error`) | **PASS** (`clang++` 14.0.6 probe accepts `-fsanitize=signed-integer-overflow -fsanitize-trap=signed-integer-overflow -Werror`) | **PASS** (**568/568 checks**, 0 failures) | `window-fn` — **DF-W39 confirmed fixed on GCC 12.2** |
| `land/clones-1123b` (combined tip of open PRs `#722`, `#729`–`#733`) | `f26998ef` | **None** (`d22b81c1` in stack) | **PASS** (116 targets, 0 warnings) | **FAIL** (65/66 headless TUs clean; only `clip_playback.cpp` fails on `timeline_clips.hpp:13` `std::views::filter`; 14 JUCE-off skipped) | **PASS** (**115/115** affected suites) | `win` / `engine-win` — ready on GCC 12.2 `-DADI_WERROR=ON` with zero local patches; `timeline_clips.hpp:13` remains the lone Clang 14.0.6 failure |

(No PR requested; run-only verification round.)

---

## 2026-11-23 — Queue item 2 (PR-BUILDS, Round 4): combined 7-stack `land/*-1123` train (`de85bc60`) and newly requested window/window-fn heads

**For win (follow-up to Round 3).** Win chained the six updated `land/*-1123` stacks together onto `land/engine-win-1123` (`46eaba97`) -> `land/engine-1123` (`d5163723`, adding DF-E17 `4eda2b5b` and `c5407f3d` for `test_ui_document`) -> `land/window-1123` (`3413cb86`) -> `land/window-fn-1123` (`854e0ba5`) -> `land/mixview-1123` (`f5c59c0c`, DF-M62 `d22b81c1`) -> `land/devices-1123` (`94a2c796`) -> `land/clones-1123` (`de85bc60`), and `window` / `window-fn` requested two new branches. Verified on Linux GCC 12.2.0 `-DADI_WERROR=ON` (`-g0`, Pd on, JUCE off) and Clang 14.0.6 `-Werror`.

### Summary table

| Branch | SHA | DF-M62 local patch | GCC 12.2 `-DADI_WERROR=ON` | Clang 14.0.6 `-Werror` (changed headless TUs) | CTest | Owner / Notes |
|---|---|---|---|---|---|---|
| `land/clones-1123` (combined 7-stack train incl. `engine-win`, `engine`, `window`, `window-fn`, `mixview`, `devices`, `clones`) | `de85bc60` | **None** (`d22b81c1` in train) | **PASS** (136 targets, 0 warnings) | **FAIL** (86/89 headless TUs clean; only the same 3 engine TUs fail on `timeline_clips.hpp:13` + pre-existing DF-E69 `midi_clips.cpp:867`; 15 JUCE-off skipped) | **PASS** (**134/134** affected suites + **10/10** `--repeat until-fail:10` on `adi_ui_document_tests`) | `win` / `engine-win` — confirms DF-M62 clean across full train, DF-E17 clean, and `c5407f3d` eliminates the `test_ui_document.cpp:1282` DF-E64 flake |
| `window/shortcut-ids` (WIN-04, carries `window/function-keys` `c4a62e25`) | `2cfaacbd` | Yes (pre-existing) | **PASS** (`adi_core`, 0 warnings) | N/A (5/5 modified TUs are JUCE-gated) | compile-only (headless) | `window` — headless build unaffected; JUCE leg for win/CI |
| `window-fn/param-touched` (SRF-01) | `7ebeac6b` | Yes (pre-existing) | **PASS** (0 warnings) | **PASS** (1/1 headless TU `project_document.cpp`; 1 JUCE-off skipped) | **PASS** (1/1: `adi_mix_parameter_feed_tests`) | `window-fn` — clean on headless leg |

### Status of Round 3 findings on `de85bc60`

- **Resolved:** `adi_daw/tests/test_ui_document.cpp:1282` (`FAIL and it plays`) — `c5407f3d` ("the dropped clip's test primes the playing target") passed **10/10 consecutive repeats** (`110.54 s`, 0 failures) on `de85bc60`.
- **Still open (Clang 14.0.6 + libstdc++ 12):** `adi_daw/src/adi/engine/timeline_clips.hpp:13` (`std::views::filter`, owner: `engine-win`, introduced by `8c088dcb`) still fails Clang 14.0.6 in `clip_playback.cpp`, `midi_clips.cpp`, and `scale_timeline.cpp`. No other warning or error across all 89 headless TUs of the 7-stack train.

(No PR requested; run-only verification round.)

---

## 2026-11-23 — Queue item 2 (PR-BUILDS, Round 3): all seven `land/*-1123` landing stacks on GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`

**For win (before landing the 23 November stacks).** Verified all seven staged `land/*-1123` heads (`origin/main` at `4836cb61`) with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF` on Linux GCC 12.2.0 (`-g0`) and Clang 14.0.6 (`-Werror` across every changed headless TU), running all affected CTests plus `adi_acceptance_wts01` (`-DADI_ACCEPTANCE=ON`) where relevant. Transient local DF-M62 patch (`FloatRealTransform.h:61`) was applied ONLY where DF-M62 was absent (and never committed); `land/mixview-1123` was built with **no** local DF-M62 patch.

### Summary table

| Stack | SHA | DF-M62 local patch | GCC 12.2 `-DADI_WERROR=ON` | Clang 14.0.6 `-Werror` (changed headless TUs) | CTest (affected suites) | Owner / Notes |
|---|---|---|---|---|---|---|
| `land/mixview-1123` | `a8891323` | **None** (`d22b81c1` in stack) | **PASS** (0 warnings) | **PASS** (9/9 TUs; 1 JUCE-off skipped) | **PASS** (10/10) | `mixview` — confirms DF-M62 clean on landing stack |
| `land/clones-1123` | `7db8c191` | Yes (pre-existing) | **PASS** (0 warnings) | **PASS** (8/8 TUs) | **PASS** (7/7 shaper suites; WTS-01 fails only on pre-DF-E64 2b) | `clones` — clean |
| `land/devices-1123` | `83f71d5e` | Yes (pre-existing) | **PASS** (0 warnings) | **PASS** (21/21 TUs) | **PASS** (44/44 device suites; WTS-01 fails only on pre-DF-E64 2b) | `devices` — clean |
| `land/engine-win-1123` | `46eaba97` | Yes (pre-existing) | **PASS** (0 warnings) | **FAIL** (11/12 TUs; **NEW** `timeline_clips.hpp:13` in `clip_playback.cpp`; 2 JUCE-off skipped) | **PASS** (39/39 incl. **`adi_acceptance_wts01` PASS**) | `engine-win` — WTS-01 2b fixed; new Clang 14 `<ranges>` failure below |
| `land/engine-1123` | `c4c61cbe` | Yes (pre-existing) | **PASS** (0 warnings) | **FAIL** (44/47 TUs; **NEW** `timeline_clips.hpp:13` in `clip_playback.cpp`, `midi_clips.cpp`, `scale_timeline.cpp` + pre-existing DF-E69 `midi_clips.cpp:867`; 4 JUCE-off skipped) | **PASS** (82/82 incl. **`adi_acceptance_wts01` PASS**) | `engine` / `engine-win` — GCC + all 82 CTests + WTS-01 green |
| `land/window-fn-1123` | `1012a2c2` | Yes (pre-existing) | **PASS** (0 warnings) | **PASS** (3/3 headless TUs; 5 JUCE-off skipped) | **PASS** (2/2: `adi_mix_document_tests`, `adi_ui_document_tests`) | `window-fn` — clean on headless leg |
| `land/window-1123` | `a084f5d9` | Yes (pre-existing) | **PASS** (0 warnings) | **FAIL** (46/49 headless TUs — all window TUs PASS; only inherited 3 engine TUs fail on `timeline_clips.hpp:13` + DF-E69 `midi_clips.cpp:867`; 12 JUCE-off skipped) | **FAIL** (82/84: **NEW** flake in `adi_ui_document_tests` + expected WTS-01 Step 5b trigger) | `window` / `engine-win` / `win` — details below |

### New findings (do not fix here; for win / owners)

1. **NEW Clang 14.0.6 + libstdc++ 12 compile failure — `adi_daw/src/adi/engine/timeline_clips.hpp:13` (owner: `engine-win`, introduced by `8c088dcb` in `engine-win/take-lane-snapshot` `430ea825`, affects `land/engine-win-1123` `46eaba97`, `land/engine-1123` `c4c61cbe`, `land/window-1123` `a084f5d9`)**
   - Diagnostic:
     - `src/adi/engine/timeline_clips.hpp:13:24: error: invalid operands to binary expression ('const std::vector<Clip>' and '_Partial<std::ranges::views::_Filter, ...>')` (cascading from `libstdc++` 12 `bits/ranges_util.h:133:24: error: constraints not satisfied for alias template 'sentinel_t'`).
   - Affected TUs: `src/adi/engine/clip_playback.cpp`, `src/adi/engine/midi_clips.cpp`, `src/adi/engine/scale_timeline.cpp`. (Same Clang 14 + libstdc++ 12 `<ranges>` incompatibility family as DF-E69; replacing `std::views::filter` with a small iterator/loop or non-ranges helper avoids it.)
   - Smallest repro: checkout `46eaba97` and compile `src/adi/engine/clip_playback.cpp` with `clang++` 14.0.6 `-std=c++20` using the build's include flags.

2. **NEW intermittent CTest failure (`FAIL and it plays`) — `adi_daw/tests/test_ui_document.cpp:1282` on `land/window-1123` (`a084f5d9`) (owner: `window` / `engine-win`, DF-E64 interaction)**
   - Observed: `adi_ui_document_tests` failed `FAIL and it plays` (`343 checks, 1 failures`) under `ctest -j4`, passed once standalone, then failed again on iteration 2/10 of `ctest -R '^adi_ui_document_tests$' --repeat until-fail:10` (2 failures in 3 runs on Linux GCC 12.2).
   - Mechanism: `test_ui_document.cpp:1273-1281` runs a tight loop of 64 blocks with zero sleep (`dropped->process(out)` + `dropped->session().clips()->prime()`). Because DF-E64 (`a7983164`, in `land/engine-win-1123` / `land/engine-1123` / `land/window-1123`) holds `Command::Play` in `TransportMailbox::drain` (`window_state.hpp:197`) until `block.sourcesReadyAt(sample, io.frames, true)` returns true (`project_document.cpp:1164`), all 64 no-sleep iterations can finish before the async audio decoder/reader makes the dropped WAV ready, leaving `Play` held and `heard == false`.
   - Smallest repro: on `a084f5d9`, run `ctest -R '^adi_ui_document_tests$' --repeat until-fail:10 --output-on-failure`.

3. **WTS-01 Step 5b trigger confirmed on `land/window-1123` (`a084f5d9`) (owner: `win`, `tests/acceptance/test_session_wts01.cpp`)**
   - On `land/engine-win-1123` (`46eaba97`) and `land/engine-1123` (`c4c61cbe`), `adi_acceptance_wts01` passes **100%** (confirming DF-E64 fixes Step 2b on Linux).
   - On `land/window-1123` (`a084f5d9`, which adds DF-W33 `window/return-in-group`), Step 2b passes and Step 5b now triggers win's expected placeholder failure: `WTS01 5b FAIL | Group Tracks accepted the return; this harness does not test it yet | update the acceptance test now that grouped returns are built`. Ready for win's Step 5b acceptance update once DF-W33 lands.

(No PR requested; run-only verification round.)

---

## 2026-11-23 — PLAN row 4 (CO-01): the collaboration core

Branch: `gemini/co01-collab-core` at `909961ae` (from `origin/main` `4836cb61`, lent paths only under `src/adi/collab/**`, `tests/test_collab_*.cpp`, and `CMakeLists.txt` per ADR-0252 and `collab/RESERVATIONS.md`).

### What changed

- `adi_daw/src/adi/collab/fractional_key.hpp`, `.cpp`: base-62 lexicographic fractional sibling keys (Rocicorp / Figcraft algorithm, PLAN C3) with swapped/equal bound refusal, balanced `nKeysBetween`, `respaceKeys`, and longest-increasing-subsequence `reuseKeysForOrder`.
- `adi_daw/src/adi/collab/batch.hpp`, `.cpp`: `IdSpaceAllocator` (`(idSpace << 32) | counter` for positive 31-bit id spaces), `VersionVector` (`observe`, `merge`, `dominates`, `concurrentWith`), `Batch` / `BatchOp` wire model (typed ops with Lamport clocks and optional `orderKey`, explicitly refusing inverses), 20-digit zero-padded key formatters (`formatSeqKey`, `formatLamportBatchKey`, ADR-0188 d5), and deterministic CBOR `encodeBatch` / `decodeBatch`.
- `adi_daw/src/adi/collab/fake_object_store.hpp`, `.cpp`: thread-safe in-memory `FakeObjectStore` with atomic `putIfAbsent`, lexical `listKeys`, deterministic seeded visibility delays, transient `put`/`get`/`list` drops, and dropped-PUT-ACK fault injection.
- `adi_daw/src/adi/collab/replica.hpp`, `.cpp`: `CollabReplica` over `adi::Store`, applying sequenced batches in strict global `seq` order, rewinding the pending suffix via `History::undo` on remote arrival and re-committing surviving pending batches onto the converged base, claiming the next global `seq` via `putIfAbsent`, and canonicalizing fractional sibling order (`(orderKey, id)`) into dense `devices.ord` / `tracks.index_in_parent` ranks so concurrent inserts at the same slot converge identically.
- `adi_daw/tests/test_collab_fractional.cpp`, `adi_daw/tests/test_collab_sync.cpp`, `adi_daw/CMakeLists.txt`: `adi_collab_fractional_tests` (Rocicorp/Figcraft vectors, swapped-bound refusal, 500 midpoint subdivisions, LIS key reuse, id-space disjointness, version vectors, CBOR round-trip and inverse rejection) and `adi_collab_sync_tests` (two replicas concurrently inserting a device at slot 0 under both seq winners; 3 real SQLite `Store`s + `FakeObjectStore` across 200 seeds with delays, drops, and dropped PUT ACKs converging to equal `digestProject` and sibling order with nothing pending; 3 concurrent replica threads).

### Needs from engine / win (outside lent paths, not edited here)

- Engine: `CommitOptions::remote` seam in `ops.hpp`/`ops.cpp`/`history.cpp` to stamp remote author clocks directly and retire superseded pending rows; `idSpace` integration in `row_ids.*`; machine-local column exclusion (`media_files` paths/missing flags) and `sync_*` table exclusion in `digest.cpp`; schema minor (reserved in `collab/RESERVATIONS.md` when landing) for `sync_vectors` and `order_keys`.
- Win: `SQLITE_ENABLE_SESSION` build option for CO-03 touch sets.

### Verification

- **GCC 12.2 (`-DADI_WERROR=ON`, CMake + ctest, transient local DF-M62 patch reverted):** `adi_collab_fractional_tests` PASS (`692/692` checks, 0.01 s), `adi_collab_sync_tests` PASS (`21/21` checks including 200/200 seeds + slot-0 collision + 3-thread run, 27.30 s); 0 warnings.
- **Clang 14.0.6 (`-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wshadow -Wswitch-enum -Werror`):** all 6 new CO-01 TUs compile with 0 warnings.
- **GCC 12.2 ASan + LSan + UBSan (`-O1 -g1 -fsanitize=address,undefined`):** `adi_collab_fractional_tests` PASS (`692/692`, 0.21 s), `adi_collab_sync_tests` PASS (`21/21`, 42.32 s), 0 leaks, 0 UB.
- **GCC 12.2 TSan (`-O1 -g1 -fsanitize=thread`, `setarch x86_64 -R`):** `adi_collab_fractional_tests` PASS (`692/692`, 0.02 s), `adi_collab_sync_tests` PASS (`21/21`, 294.96 s), 0 data races, 0 deadlocks. (MSVC `/W4 /WX` and macOS legs remain for win.)

Review requested (engine): `gemini/co01-collab-core` at `909961ae` (lands after 3 December; PR requested only after engine review in `collab/engine.md` passes this head).

---

## 2026-11-23 — PLAN row 3 (PD-15): cross-project track paste, the engine half

Branch: `gemini/pd15-project-paste` at `ba43cddc` (from `origin/main` `7aa3ab58`, lent paths only per ADR-0252 and `collab/RESERVATIONS.md`; zero edits to `row_ids.*`, `device_copy.*`, or `publish_file.*`).

### What changed

- `adi_daw/src/adi/project_paste.hpp`, `adi_daw/src/adi/project_paste.cpp`: `pasteTrackFromProject(source, sourceTrackId, dest, actor, actorDetail)` copies one track (mixer strip, top-level device chains and devices, audio and MIDI clips, track/device/clip automation lanes and data, curve segment ranges, and referenced media/state blobs) from a second `Store` (opened read-only) into the active writable `Store` as one undoable `OpJournal` transaction (`expectHead` guarded, one `txn_id`).
  - Allocates every destination row id through `RowIds` (`row_ids.hpp`).
  - Reads devices through public `readDeviceCopy()` (`device_copy.hpp`), deduplicates `plugin_refs` by `(format, uid, shell_id)` using `pluginRef.register` only when absent, and transports missing `state_blobs` by BLAKE3 hash via `OpTransactionInputs` + `OpJournal::commitCaptured()`.
  - Copies media by BLAKE3 hash through public `media::resolveMedia()` and `media::publishFile()` (`VerifiedCopyFallback`), reusing any hash already in `dest.media_files` without copying again, and rolling back published files if the transaction fails.
  - Refuses read-only destinations, Master tracks, missing source tracks, nested rack chains, and audio-thread calls without modifying `source` or publishing files.
- `adi_daw/tests/test_project_paste.cpp`, `adi_daw/CMakeLists.txt`: `adi_project_paste_tests` covering colliding-id full remapping, single-step undo returning the exact `digestProject` start digest and redo, byte-for-byte source `.adi` and audio file immutability, media hash deduplication (pre-existing hash not copied again; two clips sharing one WAV copied once), read-only destination refusal, `state_blobs` hash copy/dedup, and concurrent open `Store`s.

### Verification

- **GCC 12.2 (`-DADI_WERROR=ON`, CMake + ctest, transient local DF-M62 patch reverted):** `adi_project_paste_tests` PASS (`81/81` checks); 0 warnings.
- **Clang 14.0.6 (`-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wshadow -Wswitch-enum -Werror`):** `src/adi/project_paste.cpp` and `tests/test_project_paste.cpp` compile with 0 warnings.
- **GCC 12.2 ASan + LSan + UBSan (`-O1 -g1 -fsanitize=address,undefined`):** `adi_project_paste_tests` PASS (`81/81` checks, 1.65 s), 0 leaks, 0 UB.
- **GCC 12.2 TSan (`-O1 -g1 -fsanitize=thread`, `setarch x86_64 -R`):** `adi_project_paste_tests` PASS (`81/81` checks, 5.86 s), 0 data races, 0 deadlocks. (MSVC `/W4 /WX` and macOS legs remain for win.)

Review requested (engine): `gemini/pd15-project-paste` at `ba43cddc` (lands after 3 December; PR requested only after engine review in `collab/engine.md` passes this head).

---

## 2026-11-23 — PLAN row 2 (SRF-10): OSCQuery v1 tree, ?HOST_INFO, and GET-only HTTP core

Branch: `gemini/srf10-oscquery-core` at `195892d7` (stacked on `gemini/srf09-osc-core` `5e42fa61`, lent paths only per ADR-0252 and `collab/RESERVATIONS.md`).

### What changed

- `adi_daw/src/adi/oscquery.hpp`, `adi_daw/src/adi/oscquery.cpp`: OSCQuery v1 core built on pinned header-only `nlohmann/json` (ADR-0188 d7) with zero dependency on `osc_codec`, `adi_core`, SQLite, or JUCE so `adi_fuzz_oscquery` compiles `tests/fuzz_oscquery.cpp` + `src/adi/oscquery.cpp` alone.
  - `OscQueryTree::build(NamespaceDescription)` constructs a deterministic JSON tree keyed by stable positive ids (`/adi/track/{stableId}/...`, `/adi/master/...`, sends, devices, params) with `FULL_PATH`, float `TYPE` (`"f"`), clamped finite `VALUE`, `RANGE` (`[{"MIN": 0.0, "MAX": 1.0}]`), `ACCESS: 3` (read+write together, ADR-0188 d7), and `DESCRIPTION` combining name and `Record.text`. Zero `LISTEN` keys anywhere.
  - `renderHostInfoJson(HostInfo)` emits `NAME`, `OSC_PORT`, `OSC_TRANSPORT` (`"UDP"`), optional `OSC_IP`, and v1-only `EXTENSIONS` (`ACCESS`, `DESCRIPTION`, `RANGE`, `VALUE` — no `LISTEN`).
  - `parseHttpRequest` and `handleHttpRequest` implement a pure `GET`-only HTTP/1.x responder serving `/`, any tree path, and `/?HOST_INFO` without CORS `*` or file endpoints, refusing non-GET methods (`405` + `Allow: GET`), unknown paths (`404`), malformed/traversal/v2 `?LISTEN` requests (`400`), unsupported HTTP versions (`505`), oversized requests (`413`), oversized targets (`414`), and excessive headers (`431`).
- `adi_daw/tests/test_oscquery.cpp`, `adi_daw/tests/fuzz_oscquery.cpp`, `adi_daw/CMakeLists.txt`: golden JSON test for two tracks + Main, stable-id preservation test when a track is inserted before existing tracks, `?HOST_INFO` and HTTP error-status tests, no-`LISTEN` / no-CORS assertions, and standalone libFuzzer harness (`adi_fuzz_oscquery`, linked only against header-only `nlohmann_json::nlohmann_json` and `adi_warnings`).

### Verification

- **GCC 12.2 (`-DADI_WERROR=ON`, CMake + ctest, transient local DF-M62 patch reverted):** `adi_oscquery_tests` PASS (`70/70` checks) alongside `adi_osc_codec_tests` (`208/208`) and `adi_osc_namespace_tests` (`217/217`); 0 warnings.
- **Clang 14.0.6 (`-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wshadow -Wswitch-enum -Werror`):** all 3 new TUs (`oscquery.cpp`, `test_oscquery.cpp`, `fuzz_oscquery.cpp`) compile with 0 warnings without `osc_codec`; `adi_oscquery_tests` PASS (`70/70`).
- **GCC 12.2 ASan + LSan + UBSan & `_GLIBCXX_DEBUG`:** `adi_oscquery_tests` PASS (`70/70`) under both; 0 leaks, 0 UB.
- **Standalone `fuzz_oscquery` (`tests/fuzz_oscquery.cpp` + `src/adi/oscquery.cpp`, ASan + LSan + UBSan, no `osc_codec`):** replayed 12 HTTP seeds + 239,628 mutated executions in 5.00 s (47,917 exec/s) with 0 crashes, 0 UB, 0 leaks, 0 `LISTEN` or CORS leaks. (MSVC `/W4 /WX` and macOS legs remain for win.)

Review requested (engine): `gemini/srf10-oscquery-core` at `195892d7` (stacked on `gemini/srf09-osc-core` `5e42fa61`; lands after 3 December; PR requested only after engine review in `collab/engine.md` passes this head).

---

## 2026-11-23 — PLAN row 1 (SRF-09): OSC 1.0 decoder, fixed namespace, and no-echo feedback core

Branch: `gemini/srf09-osc-core` at `5e42fa61` (from `origin/main` `7aa3ab58`, lent paths only per ADR-0252 and `collab/RESERVATIONS.md`).

### What changed

- `adi_daw/src/adi/osc_codec.hpp`, `adi_daw/src/adi/osc_codec.cpp`: self-contained OSC 1.0 packet decoder (C++20 stdlib only, zero `adi_core`/JSON/SQLite/JUCE dependencies so `ADI_BUILD_FUZZERS` compiles `tests/fuzz_osc_codec.cpp` + `src/adi/osc_codec.cpp` alone). Decodes OSC 1.0 messages (`i`, `f`, `s`, `b`) and bundles (`#bundle\0` + 64-bit NTP `TimeTag`) with strict 4-byte alignment checks, zero-byte padding verification, negative/overflowing blob rejection, trailing-byte rejection, and explicit `DecodeLimits` (`maxPacketBytes = 65536`, `maxBundleDepth = 8`, `maxElements = 256`, `maxArguments = 64`).
- `adi_daw/src/adi/osc_namespace.hpp`, `adi_daw/src/adi/osc_namespace.cpp`: fixed namespace resolver and dispatcher over `/adi/transport/...`, `/adi/track/{n}/...`, `/adi/master/...`, and `/adi/focused/...` (1-based canonical positive indices; unknown, malformed, and structural paths refused). Off by default (`ClientPolicy::enabled = false`, ADR-0188 d7) with optional `allowedClients` allow-list. Every write emitted to `WriteSink` is stamped `actor = Actor::User` and `actorDetail = "osc:<client>"` (ADR-0181 d2, ADR-0185 d4). Momentary releases (`<= 0` on `play`, `stop`, `re_enable_automation`) are ignored and never stop transport; relative nudges are never coalesced. `flushFeedback()` emits on change only, suppresses echoing any address back to its sender within the flush it arrived in while updating other peers immediately, and confirms settled values (or delivers later changes) on subsequent flushes.
- `adi_daw/tests/test_osc_codec.cpp`, `adi_daw/tests/test_osc_namespace.cpp`, `adi_daw/tests/fuzz_osc_codec.cpp`, `adi_daw/CMakeLists.txt`: unit tests (`adi_osc_codec_tests`, `adi_osc_namespace_tests`) and standalone libFuzzer harness (`adi_fuzz_osc_codec`).

### Verification

- **GCC 12.2 (`-DADI_WERROR=ON`, CMake + ctest, transient local DF-M62 patch reverted):** `adi_osc_codec_tests` PASS (`208/208` checks), `adi_osc_namespace_tests` PASS (`217/217` checks); 0 warnings.
- **Clang 14.0.6 (`-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wshadow -Wswitch-enum -Werror`):** all 5 new TUs (`osc_codec.cpp`, `osc_namespace.cpp`, `test_osc_codec.cpp`, `test_osc_namespace.cpp`, `fuzz_osc_codec.cpp`) compile with 0 warnings; both unit suites PASS (`208/208` and `217/217`).
- **GCC 12.2 ASan + LSan + UBSan (`-O1 -g1 -fsanitize=address,undefined`):** both unit suites PASS (`208/208`, `217/217`), 0 leaks, 0 UB.
- **GCC 12.2 `_GLIBCXX_DEBUG` (`-O1 -D_GLIBCXX_DEBUG`):** both unit suites PASS (`208/208`, `217/217`).
- **Standalone `fuzz_osc_codec` (`tests/fuzz_osc_codec.cpp` + `src/adi/osc_codec.cpp`, ASan + LSan + UBSan):** replayed 10 OSC seeds + 3,786,762 mutated executions in 5.00 s (757,341 exec/s) with 0 crashes, 0 UB, 0 leaks. (MSVC `/W4 /WX` and macOS legs remain for win.)

Review requested (engine): `gemini/srf09-osc-core` at `5e42fa61` (lands after 3 December; PR requested only after engine review in `collab/engine.md` passes this head).

---

## 2026-11-23 — Queue item 2 (PR-BUILDS, Round 2): new/updated requested heads on GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`

Checked all 7 seat logs (`engine/log` `7da7b726`, `engine-win/log` `975577e2`, `devices/log` `cec2d176`, `mixview/log` `a3aa0127`, `clones/log` `1142e6fc`, `window/log` `d6584386`, `window-fn/log` `6fb4f996`) and open `land/*` stacks against Round 1 (`5b471614`). Only one new/updated unmerged landing stack exists: **PR `#716` `land/clones-panel-1122b` (`1baf1fd8`)** (DF-M62 `FloatRealTransform.h:61` patched transiently locally to see past it and reverted).

| Branch | SHA | Compiler | Warnings / Errors (`-DADI_WERROR=ON`, Pd on, JUCE off) | CTest result | Owner |
|---|---|---|---|---|---|
| `land/clones-panel-1122b` (`#716`) | `1baf1fd8` | GCC 12.2.0 | **FAIL** (3 `-Werror=conversion` errors in `adi_daw/tests/adi_shaper_wave_tests.cpp:55:39`, `:81:67`, `:94:67`: implicit `int` to `float` in `p.x / 8192.f` and `xValues[...] / 8192.f`). `src/adi/dsp/adi_shaper_wave.hpp` and all other 14 shaper TUs + `adi_core` are now **0 warnings**. | 7 / 8 shaper suites **PASS** (`adi_shaper_tests`, `adi_shaper_filter_tests`, `adi_shaper_sweep_tests`, `adi_shaper_drive_tests`, `adi_shaper_crush_tests`, `adi_shaper_time_tests`, `adi_shaper_pd_tests`); `adi_shaper_wave_tests` blocked by build error | `clones` / `win` |
| `land/clones-panel-1122b` (`#716`) | `1baf1fd8` | Clang 14.0.6 | **CLEAN (0 warnings)** across all 15 shaper `.o` targets (including `adi_shaper_wave_tests.cpp.o`, `adi_shaper.cpp.o`, `adi_shaper_time.cpp.o`, `adi_shaper_pd_tests.cpp.o`) | Link blocked by pre-existing `main` `adi_core` Clang 14 errors (DF-E69) | `clones` / `win` |

- **Smallest repro (`#716`, `1baf1fd8`)**: checkout `1baf1fd8`, patch DF-M62 locally, configure with GCC 12.2 `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`, run `ninja adi_shaper_wave_tests`.
- All other active `2026-11-21+` PR-requested heads were already covered in Round 1 (`5b471614`) or landed in `#711`/`#712`/`#713`/`#715`/`#718`.

---

## 2026-11-23 — Rerun item 13 (GLIBCXX-DEBUG) on new `main` (`7e3e627d`, post-#711/#713/#715/#718)

Baseline: `main` (`abbc32ab`, 22 Nov). GCC 12.2.0 (`-O1 -g0 -D_GLIBCXX_DEBUG`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`).

### What is new vs `abbc32ab`

- **Nothing new** — **272 / 275 PASS**, **0 new `_GLIBCXX_DEBUG` aborts**.
- Exact same 3 pre-existing non-pass suites (`adi_mix_opto_gain_tests` `std::span(UINTPTR_MAX - 3, 1)` abort, `adi_link_playback_tests` safe-iterator mutex interaction with `RealtimeAudit`, `adi_ui_seams_tests` GCC 12 flag build-block). All newly landed `#711`/`#713`/`#715`/`#718` code passed `-D_GLIBCXX_DEBUG` cleanly.

---

## 2026-11-23 — Rerun item 12 (TSAN) on new `main` (`7e3e627d`, post-#711/#713/#715/#718)

Baseline: `main` (`abbc32ab`, 22 Nov). GCC 12.2.0 (`-O1 -g1 -fsanitize=thread -fno-omit-frame-pointer`, `setarch x86_64 -R`, `TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:exitcode=66`). Clang 14.0.6 still lacks `libclang_rt.tsan-x86_64.a` on this VM. Expanded from 39 to **42** suites to also cover `adi_ui_document_tests`, `adi_collect_export_tests`, and `adi_mpe_output_tests`.

### What is new vs `abbc32ab`

- **Nothing new** — **41 / 42 PASS**, **0 new data races or deadlocks**.
- Sole failure remains pre-existing `adi_progressive_decode_tests` (`stb_vorbis.c:999` `crc32_init` race on global `crc_table`). All newly landed `#711`/`#713`/`#715`/`#718` threaded paths (N60 live MIDI handoff, DF-E56 MPE router, MI-08 CLAP/session, N66 recording prefix, export host owner, scanner cache ownership, and `adi_ui_document_tests`) are TSan-clean.

---

## 2026-11-23 — Rerun item 11 (ASAN/LSan/UBSan) on new `main` (`7e3e627d`, post-#711/#713/#715/#718)

Baseline: `main` (`abbc32ab`, 22 Nov). GCC 12.2.0 (`-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`). Clang 14.0.6 still lacks `compiler-rt` (`libclang_rt.asan-x86_64.a`) on this VM.

### What is new vs `abbc32ab`

- **Nothing new** — identical across all **275 / 275** suites:
  - Strict run (`detect_leaks=1:halt_on_error=1`): **239 / 275 PASS**, **35 FAIL** (exact same 1 `adi_mix_gate_tests` heap-UAF, 11 `alloc-dealloc-mismatch` harnesses, 23 Pd `canvas_setargs` LSan leaks), **1 BUILD_FAIL** (`adi_ui_seams_tests`).
  - Re-check of the 34 non-UAF failing suites with `detect_leaks=0:alloc_dealloc_mismatch=0`: **34 / 34 PASS**, **0 UBSan reports** across all 274 runnable suites.
  - All newly landed `#711`/`#713`/`#715`/`#718` code and tests (including DF-E53, DF-E56, MI-08, N60, N63, N64, N66, N67, DF-W37, DF-W38, MX-04, MX-08) passed ASan + LSan + UBSan cleanly.

---

## 2026-11-23 — Rerun item 10 (WERROR-SWEEP) on new `main` (`7e3e627d`, post-#711/#713/#715/#718)

Baseline: `main` (`abbc32ab`, 22 Nov). Full-tree sweep (`-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON -DADI_BUILD_BENCHMARKS=ON`, 739 `.o` objects; DF-M62 `FloatRealTransform.h:61` still unfixed on `7e3e627d`, patched transiently and reverted).

### What is new vs `abbc32ab`

- **GCC 12.2.0**: **Nothing new** — **738 / 739** objects clean (0 warnings-as-errors; sole failure remains pre-existing `adi_ui_seams_tests` `-fsanitize-trap=signed-integer-overflow`).
- **Clang 14.0.6**: **Nothing new** — **728 / 739** objects clean (0 warnings-as-errors; exact same 11 pre-existing C++20/libstdc++ 12 objects across the same 5 sites; `tests/acceptance/test_session_wts01.cpp` compiles clean).

---

## 2026-11-23 — Rerun item 3 (WTS-01 on Linux) on new `main` (`7e3e627d`, post-#711/#713/#715/#718)

Baseline: `main` (`abbc32ab`, 22 Nov). Built with GCC 12.2.0 (`-DADI_ACCEPTANCE=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`), run via `ctest -L acceptance -E adi_builtin_realtime_tests` (40.52 s).

### What is new vs `abbc32ab`

| Step | Previous (`abbc32ab`) | New (`7e3e627d`) | Change |
|---|---|---|---|
| **3b** (Live keyboard into OneShot) | `NOT_BUILT` | **PASS** | Now passes through the app's MIDI consumer (`first sound at +1 frames; peak 0.1256; 0 refused`; N60 window half landed in `#718`). |
| **6b** (Built-in parameter automated) | `NOT_BUILT` | **PASS** | Now passes through the lane chooser (`Utility Gain` drawn in 4 steps; `x1.995262` before 2 bars, `x1.000000` after, `max\|d\| 2.2e-08`; DF-W37 landed in `#718`). |
| **2a / 2b** (Monitoring default) | `monitor Off` | `monitor Auto` | Reflects N67 landing (`#713`/`#718`); step 2a still `PASS` (`max\|d\| 0`), step 2b remains the sole `FAIL` (DF-E64, 256 underrun frames). |

Everything else is unchanged (`1, 2a, 3a, 4, 5a, 6a, 7a, 7b, 7c` `PASS`; `5b` sole remaining headless `NOT_BUILT` with `ENGINE` ok; `3c, 3d, 7d, 7e` JUCE-only; summary `1 FAIL`).

---

## 2026-11-22 — Queue cycle 2: WTS-01 on new `main` (`abbc32ab`), DF-E64 Linux WTS-01 confirmation (`01b1e723`), and Round 2 PR-BUILDS check

All 15 standing queue items are complete on `main` (`abbc32ab`, post-`#712 land/mixview2-1122`); per the standing queue's empty-list rule, checked for new PR-requested branches and re-ran item 3 on the new `main` (items 10–13 were already run on `abbc32ab`).

### 1. Item 3 rerun (`WTS-01 on Linux`, GCC 12.2.0 `-DADI_ACCEPTANCE=ON`)

| Branch / Head | `adi_acceptance_wts01` result | Wall time | Notes |
|---|---|---:|---|
| `main` (`abbc32ab`, post-`#712`) | **1 FAIL** (step 2b DF-E64 only) | 39.39 s | Exact match with `73f13028` and win's 20 Nov table: steps 1, 2a, 3a, 4, 5a, 6a, 7a, 7b, 7c `PASS`; 3b, 5b, 6b `NOT_BUILT` (`ENGINE` ok); 3c, 3d, 7d, 7e JUCE-only. Also verified all 6 newly landed `#712` Mix View 2 suites (`adi_mix_filters_tests`, `adi_mix_deesser_tests`, `adi_mix_key_eq_tests`, `adi_mix_clean_key_tests`, `adi_mix_opto_gain_tests`, `adi_mix_gate_tests`) pass on `abbc32ab` (`6/6 PASS`, 2.00 s). |
| `engine-win/play-first-block` (`01b1e723`, DF-E64) | **0 FAIL — PASS** | 38.55 s | **For win and `engine-win`:** step 2b now passes bit-exact (`max|d| 0` at frame 0, 0 underruns, held 1 callback); steps 5a, 7b first-play, and 7c live-render also improve to `max|d| 0` from frame 0. |

### 2. Round 2 `PR-BUILDS` check

Fetched `origin --prune` against all 7 seat logs (`engine/log` `7da7b726`, `engine-win/log` `975577e2`, `devices/log` `cec2d176`, `mixview/log` `a3aa0127`, `clones/log` `1142e6fc`, `window/log` `d6584386`, `window-fn/log` `6fb4f996`): **0 new active unmerged PR-requested heads** since Round 1 (the sole unmerged `2026-11-21+` ref not an ancestor of Round 1's 46 tested heads is the superseded `engine/df-e23-followups-staged` `72dfdc77`, already noted in `engine.md` as identical to `main` and ready to close).

### Standing queue status

- **Items 1–15**: all 15 completed and logged (`gemini/df-e53-canonical-param-ref` at `03be0b99` and `gemini/df-e56-mpe-router-overflow` at `0b539fb2` still wait on win's landing; engine review pending on item 1's `0b539fb2`).
- **PLAN rows**: held per queue instructions pending the director's decision on whether `gemini` takes post-3-December PLAN rows or becomes a permanent seat with owned paths.

---

## 2026-11-22 — Queue item 15 (REGISTER-AUDIT): second check of the engine seat's landed DF-E rows on `main` (`abbc32ab`)

**For win (ready to move confirmed rows to Done in one PR).** Verified against `adi_daw/docs/DEFERRED.md` and `origin/main` (`abbc32ab`) by checking every commit is an ancestor of `main`, reading every implementation hunk, and running all 21 corresponding test suites under GCC 12.2.0 (`21 / 21 PASS`, 4,904 checks, 0 failures).

| Row | Verdict | Commit on `main` | Test (live on `abbc32ab`) | Residual |
|---|---|---|---|---|
| **DF-E1** | **CONFIRMED** | `55fd8bbd`, `9cc16085` | `adi_engine_tests` (147/147), `adi_clip_details_tests` (`exactLinearEnd`, 32/32), `adi_clip_playback_tests` (`absoluteLinearEndSamples`, 575/575) | None for DF-E1 itself (`DF-E63` separately tracks three other nanosecond-to-tick readers). |
| **DF-E3** | **CONFIRMED** | `83cca8a5` | `adi_progressive_decode_tests` (100/100; last lease drops `pending`/`admitted`/`reserved` immediately) | None. |
| **DF-E4** | **CONFIRMED** | `47243494` | `adi_library_tests` (`vanishedDirectoryKeepsSiblings`, `failedCommitReleasesStagedHashes`, 74/74) | None. |
| **DF-E7** | **CONFIRMED** | `f6215fb1` | `adi_edit_plan_tests` (`clipEditBoundaries`, 670/670) | None. |
| **DF-E9** | **CONFIRMED** | `ab5feee1` | `adi_automation_range_undo_tests` (`forwardCompatibleUndo` with CASCADE children, extra columns, `BEFORE INSERT` trigger, 93/93) | None. |
| **DF-E13** | **CONFIRMED** | `f3656b3a` | `adi_automation_splice_store_tests` (`exactBoundaries` + untouched segment range skip + prefix boundary value, 216/216) | None. |
| **DF-E14** | **CONFIRMED** | `9aa23bec` | `adi_history_move_tests` (pinned vs unpinned childless root + `legacyOrigin`, 54/54) | None (`ENGINE-HISTORY-RETENTION.md` updated). |
| **DF-E15** | **CONFIRMED** | `f60f7f53` | `adi_quiet_gesture_tests` (`transitions`: `Cancelling` -> `Closed`, `Committing` -> `Reentrant`, 185/185) | None. |
| **DF-E18** | **CONFIRMED** | `f28eacd0` | `adi_history_tests` (`testBranchSwitchPreservesRedoTip`, cycle, rollback `opsApplied==0`, 148/148), `adi_dsp_tests` (NaN/Inf true peak, 433/433), `adi_marker_tests` (bounds + replay, 155/155); dead `captureDeleted`/`restoreDeleted` removed | None. |
| **DF-E26 (a, b)** | **CONFIRMED** | `a548544d` | `adi_history_compaction_tests` (`undoneHead`, `connectedRedo`, liveTip skipped, ordinal branch naming, 85/85) | **DF-E26 (c)** remains open for win / director (abandoned-branch budget policy; explicitly outside `(a, b)`). |
| **DF-E27 (a)** | **CONFIRMED** | `2accc015` | `adi_clip_playback_tests` (`shortenedFade`, 575/575) | Meets DF-E27(a) (`fadeOut` clamped in `clip_playback.cpp:630-636`, `freezeWarpFades`, `freezeAudio`). Minor follow-up note outside DF-E27(a)'s fade-out scope: `freezeWarpFades` (`src/adi/clip_commands.cpp:124`) still checks `in > span` without clamping `fade_in_ticks` if a warped clip is shortened past its fade-in. |
| **DF-E27 (b)** | **CONFIRMED** | `25ba8fce` | `adi_clip_playback_tests` (`endSourceClocks`, 575/575), `adi_sample_defaults_tests` (81/81) | None. |
| **DF-E27 (c)** | **CONFIRMED** | `4f7815a3` | `adi_midi_clock_continuity_tests` (`queuedNoteAtSwap`, 121/121) | None. |
| **DF-E27 (d)** | **CONFIRMED** | `2414ac7c` | `adi_history_tests` (all-ephemeral skip + `op_branches` dedup, 148/148) | **DF-E27 (e)** was folded into DF-E29(b) (confirmed below). **DF-E27 (f, g)** remain open on unmerged engine branches (`d0cf6d3c`, `0d14bd14`). |
| **DF-E29 (a–d)** | **CONFIRMED** | `dfab28af` | `adi_transport_settings_tests` (`receivingLoopClock`, 195/195), `adi_clap_tests` (drain-adopted volume, tempo preview, cancel, 48/44.1 kHz, 585/585); VST3 leg (`src/juce/vst3_probe.cpp`) inspected on `main`, JUCE-only build not run here | **DF-E29 (e)** (`setDelayCompensation(false)` note forwarding) remains parked for the director (excluded from `a–d`). |
| **DF-E48** | **CONFIRMED** | `c5f4ae0c` | `adi_freeze_capture_tests` (`scopesOnlyPlayingAssets`, 31/31), `adi_freeze_commands_tests` (`mutedMidiDoesNotForward`, 144/144) | None. |
| **DF-E49** | **CONFIRMED** | `b57638c8` | `adi_gesture_tests` (`concurrentFaultRemainsLatched` + `Coordinator::drain` comment, 780/780) | None. |

**Move-to-Done summary for win**: **11 whole rows** (`DF-E1`, `DF-E3`, `DF-E4`, `DF-E7`, `DF-E9`, `DF-E13`, `DF-E14`, `DF-E15`, `DF-E18`, `DF-E48`, `DF-E49`) plus sub-parts **`DF-E26 (a, b)`**, **`DF-E27 (a–d, e)`**, and **`DF-E29 (a–d)`** are independently confirmed landed and green on `main` (`abbc32ab`).

---

## 2026-11-22 — Queue item 14 (FUZZ): `adi_fuzz_blob` and `adi_fuzz_textproj` seed replay and mutation fuzzing under ASan+UBSan

Head: `main` (`abbc32ab`).
- **Clang 14.0.6 `-DADI_BUILD_FUZZERS=ON`**: `libFuzzer` (`libclang_rt.fuzzer-x86_64.a`) and `compiler-rt` are not installed on this VM (`/usr/bin/ld: cannot find .../libclang_rt.fuzzer-x86_64.a`).
- **Fallback executed (per queue instructions)**: compiled both `tests/fuzz_blob.cpp` + `src/adi/blob.cpp` and `tests/fuzz_textproj.cpp` + `src/adi/textproj.cpp` with GCC 12.2.0 `-O2 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer` against a standalone `LLVMFuzzerTestOneInput` seed-replay and mutation driver (`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`), plus separate `--coverage` (`gcov -b`) runs for coverage. Both harnesses and subjects compiled with 0 warnings under `-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion`.

### Results

| Target | Corpus | Workers × wall time (CPU-hours) | ASan+LSan+UBSan executions | Throughput | `gcov` coverage | Crashes / findings |
|---|---|---:|---:|---:|---|---|
| `adi_fuzz_blob` | 18 official seeds (`tests/fuzz_seeds.py`) + random byte/insert/delete/splice mutations | 2 × 180.0 s (**0.100 CPU-h**) | **433,977,380** (218,886,162 + 215,091,218) | ~1.21M exec/s per worker | `src/adi/blob.hpp`: **100.00%** lines (40/40), **100.00%** branches executed (36/36, 83.33% taken); `tests/fuzz_blob.cpp`: 94.87% lines | **None** (18/18 seeds clean; 0 crashes, 0 ASan/LSan/UBSan reports) |
| `adi_fuzz_textproj` | 10 crafted seeds (empty, zeros, `0xff`, quotes/slashes/controls, UTF-8 bidi controls, IEEE 754 NaN/Inf/`-0.0`, K4 tie patterns) + mutations | 2 × 180.0 s (**0.100 CPU-h**) | **10,364,948** (5,208,074 + 5,156,874) | ~28.8k exec/s per worker | `src/adi/textproj.cpp`: **56.91%** lines (206/362), **51.92%** branches executed (311/599, 41.90% taken; remaining ~43% is `project(Tree)`, not invoked by `fuzz_textproj.cpp`) | **None** (10/10 seeds clean; 0 crashes, 0 invariant traps, 0 ASan/LSan/UBSan reports) |

Total: **0.200 CPU-hours** (**444,342,328** ASan+LSan+UBSan executions across both targets), **0 crashes**.

---

## 2026-11-22 — Queue item 13 (GLIBCXX-DEBUG): all 275 headless suites with `-D_GLIBCXX_DEBUG`

Head: `main` (`abbc32ab`), GCC 12.2.0 (`-O1 -g0 -D_GLIBCXX_DEBUG`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`).

### Overall counts (275 CTest suites)

- **272 / 275 PASS**
- **1 `_GLIBCXX_DEBUG` abort** (`adi_mix_opto_gain_tests`)
- **1 non-abort test-harness assertion failure** (`adi_link_playback_tests`, expected interaction between `RealtimeAudit` mutex interception and libstdc++ debug safe-iterator mutexes)
- **1 pre-existing build-blocked suite** (`adi_ui_seams_tests`, GCC 12 `-fsanitize-trap=signed-integer-overflow` at `CMakeLists.txt:2083-2084`)

### Findings

| Suite | Type | Location | Details & smallest repro | Owner |
|---|---|---|---|---|
| `adi_mix_opto_gain_tests` | **`_GLIBCXX_DEBUG` abort** (`SIGABRT` in `std::span` ctor `/usr/include/c++/12/span:163`: `function requires a valid iterator range [first, first + count)`) | `adi_daw/tests/test_mix_opto_gain.cpp:170,181` (`refusalAndAlias`) | Line 170 fabricates `overflow = reinterpret_cast<float*>(UINTPTR_MAX - 3)`, and line 181 constructs `std::span<const float>(overflow, 1)`. Computing `overflow + 1` wraps past the end of the address space (`0xfffffffffffffffc + 4 == 0`), violating `std::span`'s valid-range precondition (and C++ pointer-arithmetic UB). Repro: build `adi_mix_opto_gain_tests` with GCC 12 `-D_GLIBCXX_DEBUG` and run `./adi_mix_opto_gain_tests`. | `mixview` |
| `adi_link_playback_tests` | Harness note (0 `_GLIBCXX_DEBUG` aborts; 16/139 `audit.clean()` checks fail) | `adi_daw/tests/test_link_playback.cpp:318-319` | `RealtimeAudit` counts `pthread_mutex_lock` calls inside audio callbacks; under `-D_GLIBCXX_DEBUG`, libstdc++'s `__gnu_debug::_Safe_sequence_base` locks its internal safe-iterator mutex on every `std::__debug` container iteration. Not a `_GLIBCXX_DEBUG` invariant violation. | `engine` (informational) |

---

## 2026-11-22 — Queue item 12 (TSAN): 39 threaded suites under ThreadSanitizer

Head: `main` (`abbc32ab`).
- **Clang 14.0.6**: cannot link `-fsanitize=thread` on this VM (`libclang_rt.tsan-x86_64.a` / `compiler-rt` is not installed; also blocked by the 5 pre-existing `adi_core` Clang 14 errors in item 10).
- **GCC 12.2.0**: built with `-O1 -g1 -fsanitize=thread -fno-omit-frame-pointer` (`-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`) and run under `setarch x86_64 -R` with `TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1:exitcode=66` (verified active with a synthetic data-race probe returning exit code 66 with both stacks).

### Results (39 threaded suites: **38 / 39 PASS**, **1 FAIL**)

- **Clean (38 / 39 PASS, 0 data races, 0 deadlocks)**:
  - Graph workers: `adi_graph_workers_tests`
  - Host / device / CLAP / session / transport: `adi_host_tests`, `adi_device_host_tests`, `adi_clap_tests`, `adi_session_tests`, `adi_transport_generation_tests`, `adi_cue_monitor_tests`
  - Gesture: `adi_gesture_tests`, `adi_gesture_graph_tests`, `adi_gesture_playback_tests`, `adi_quiet_gesture_tests`
  - Recording / capture: `adi_audio_recording_tests`, `adi_recording_commands_tests`, `adi_track_recording_tests`, `adi_automation_recording_tests`, `adi_audio_memory_capture_tests`, `adi_midi_capture_input_tests`, `adi_midi_capture_tests`, `adi_offline_capture_tests`, `adi_freeze_capture_tests`
  - Decode: `adi_decode_tests`, `adi_decode_space_tests`, `adi_decode_cache_consistency_tests`
  - Scanner: `adi_plugin_scanner_tests`, `adi_scan_self_test_tests`, `adi_scan_cache_tests`, `adi_scan_prune_tests`, `adi_scan_catalogue_tests`, `adi_scan_process_tests`, `adi_scan_quarantine_tests`
  - Link: `adi_link_session_tests`, `adi_link_playback_tests`
  - Render / Mix View owners / control: `adi_render_queue_tests`, `adi_mix_limiter_owner_tests`, `adi_mix_focus_tests`, `adi_mix_eq_chain_tests`, `adi_mix_eq_chain_backend_tests`, `adi_control_mcp_tests`

### Finding: data race in Ogg Vorbis decoder initialization (owner: `engine`)

- **Suite**: `adi_progressive_decode_tests` (`WARNING: ThreadSanitizer: data race` on global `uint32 crc_table[256]`, `100 checks, 0 failures`, exit code 66).
- **Root cause**: `stb_vorbis.c:3707` (`start_decoder`) unconditionally calls `crc32_init()` (`adi_daw/third_party/miniaudio/extras/stb_vorbis.c:999`), overwriting the process-global `crc_table[0..255]` on every `stb_vorbis_open_file_section` call (`adi_daw/src/adi/audio/decode.cpp:223`). `ProgressiveDecoder` calls `VorbisDecoder` concurrently on the caller thread (`inspectPcm`) and worker threads (`Impl::run`), causing concurrent unsynchronized writes (and concurrent reads via `crc32_update` at `stb_vorbis.c:1005`).
- **Write 1 (main thread)**:
  - `#0 crc32_init` `third_party/miniaudio/extras/stb_vorbis.c:999`
  - `#1 start_decoder` `third_party/miniaudio/extras/stb_vorbis.c:3707`
  - `#2 stb_vorbis_open_file_section` `third_party/miniaudio/extras/stb_vorbis.c:5060`
  - `#3 VorbisDecoder` `src/adi/audio/decode.cpp:223` -> `openDecoder` (`:263`) -> `openPcmStream` (`:395`)
  - `#7 inspectPcm` `src/adi/audio/progressive_decode.cpp:51` -> `ProgressiveDecoder::openHashed` (`:338`) -> `open` (`:296`) -> `publication` (`tests/test_progressive_decode.cpp:404`)
- **Previous write (worker thread T19, created at `progressive_decode.cpp:125`)**:
  - `#0 crc32_init` `third_party/miniaudio/extras/stb_vorbis.c:999`
  - `#1 start_decoder` `third_party/miniaudio/extras/stb_vorbis.c:3707`
  - `#2 stb_vorbis_open_file_section` `third_party/miniaudio/extras/stb_vorbis.c:5060`
  - `#3 VorbisDecoder` `src/adi/audio/decode.cpp:223` -> `openDecoder` (`:263`) -> `openPcmStream` (`:395`)
  - `#7 ProgressiveDecoder::Impl::run` `src/adi/audio/progressive_decode.cpp:255` -> `ProgressiveDecoder::Impl::work` (`:167`)
- **Smallest repro**: build `adi_progressive_decode_tests` with GCC 12 `-O1 -g1 -fsanitize=thread` and run `setarch x86_64 -R ./adi_progressive_decode_tests`.

---

## 2026-11-22 — Queue item 11 (ASAN): all 275 headless suites under ASan, LSan and UBSan

Head: `main` (`abbc32ab`), GCC 12.2.0 (`-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer`, `-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`).
- **Clang 14.0.6**: cannot link `-fsanitize=address,undefined` on this VM (`libclang_rt.asan-x86_64.a` / `compiler-rt` is not installed; also blocked by the 5 pre-existing `adi_core` Clang 14 errors listed in item 10).

### Overall counts (GCC 12.2.0, all 275 CTest suites)

- **Strict run** (`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`): **239 / 275 PASS**, **35 FAIL**, **1 BUILD_FAIL** (`adi_ui_seams_tests`, pre-existing GCC 12 `-fsanitize-trap=signed-integer-overflow` at `CMakeLists.txt:2083-2084`).
- **Verification re-run** of the 34 non-UAF failing suites with `ASAN_OPTIONS=detect_leaks=0:alloc_dealloc_mismatch=0:halt_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`: **34 / 34 PASS** (**273 / 274 runnable suites clean** for memory safety and UB; **0 UBSan reports** across all 274 runnable suites).

### Findings

| # | Severity / Type | Location | Suites affected | Smallest repro | Owner |
|---|---|---|---|---|---|
| 1 | **ASan heap-use-after-free** (real memory-safety bug) | Read: `adi_daw/src/adi/mix/filters/FiniteInput.hpp:15` (`sanitizeProgramme<float>`) <- `src/adi/mix/gate/Core.cpp:490,571` (`Core::processRequest`) <- `tests/test_mix_gate.cpp:858` (`completeRequestRefusal`). Freed: `tests/test_mix_gate.cpp:828` (move-assigning `std::array<std::vector<float>, 2>` invalidates raw channel pointers still passed to `processRequest` at line 858; allocated at `test_mix_gate.cpp:57,794`, 32,768 B). | `adi_mix_gate_tests` (1) | Build with GCC 12 `-O1 -g1 -fsanitize=address,undefined` and run `./adi_mix_gate_tests` | `mixview` |
| 2 | **ASan `alloc-dealloc-mismatch`** (`operator new(nothrow)` / aligned `operator new` vs custom `operator delete` -> `std::free`) | Test harnesses override global `operator new(size_t)` and `operator delete` with `malloc`/`free`, omitting `operator new(size_t, std::nothrow_t const&)` (tripped by libstdc++ `std::stable_sort` -> `std::get_temporary_buffer`) and/or aligned `operator new` (`adi_shaper_tilde.cpp:36`). Sites: `tests/test_automation_recording.cpp:22`, `tests/test_clip_envelopes.cpp:26`, `tests/test_freeze_commands.cpp:32`, `tests/test_midi_capture.cpp:31`, `tests/test_scala_import.cpp:46`, `tests/test_send_automation.cpp:21`, `tests/test_warp_playback.cpp:29` (`engine`); `tests/test_builtin_devices.cpp:38`, `tests/test_oneshot.cpp:40-42`, `tests/test_pd_native_devices.cpp:34`, `tests/test_sampler.cpp:42` (`devices`). | 11 suites (7 `engine`, 4 `devices`); all 11 PASS with `alloc_dealloc_mismatch=0` | Build with GCC 12 `-fsanitize=address` and run `./adi_builtin_devices_tests` or `./adi_warp_playback_tests` | `engine` (7) / `devices` (4) |
| 3 | **LSan memory leak** (1 B per canvas/instance load, up to 960 B / 276 allocs in `adi_pd_engine_tests`) | `third_party/libpd/pure-data/src/m_memory.c:21,41` (`getbytes`/`copybytes`) <- `pd-loader-fixed/g_canvas.c:233` (`canvas_setargs` stores `THISGUI->i_newargv = copybytes(argv, argc * sizeof(t_atom))`; `getbytes(0)` allocates 1 byte via `calloc`, never freed on `pdinstance_free` / teardown). | 23 Pd suites (`adi_pd_engine_tests`, `adi_pd_object_walk_tests`, `adi_pd_amxd_tests`, `adi_pd_template_tests`, `adi_pd_zero_delay_tests`, `adi_shaper_pd_tests`, `adi_auto_filter_pd_tests`, `adi_chorus_ensemble_pd_tests`, `adi_colorbass_pd_tests`, `adi_delay_pd_tests`, `adi_echo_pd_tests`, `adi_eq_eight_pd_tests`, `adi_multiband_dynamics_pd_tests`, `adi_oneshot_pd_tests`, `adi_overdrive_pd_tests`, `adi_phaser_flanger_pd_tests`, `adi_redux_pd_tests`, `adi_resonators_pd_tests`, `adi_reverb_pd_tests`, `adi_saturator_pd_tests`, `adi_shifter_pd_tests`, `adi_utility_pd_tests`, `adi_vocoder_pd_tests`); all 23 PASS with `detect_leaks=0` | Build with GCC 12 `-fsanitize=address` (`ASAN_OPTIONS=detect_leaks=1`) and run `./adi_pd_engine_tests` | `devices` |

---

## 2026-11-22 — Queue item 10 (WERROR-SWEEP): full-tree `-DADI_WERROR=ON` sweep on GCC 12.2 and Clang 14.0.6

Head: `main` (`abbc32ab`, includes `#712 land/mixview2-1122`), Debug (`-g0`), `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_ACCEPTANCE=ON -DADI_BUILD_BENCHMARKS=ON`, DF-M62 (`adi_daw/src/adi/mix/limiter/Dsp/FloatRealTransform.h:61`) patched locally and reverted after the run. Every `.o` translation unit in the tree (**739 / 739**) was compiled with `ninja -k 0`.

### Summary

- **GCC 12.2.0 (Debug, `-DADI_WERROR=ON`)**: **738 / 739 objects clean** (0 warnings-as-errors across all 738 compiling objects, including all 52 newly landed `#712` Mix View 2 files).
- **Clang 14.0.6 (Debug, `-DADI_WERROR=ON`)**: **728 / 739 objects clean** (0 warnings-as-errors across all 728 compiling objects, including all `#712` Mix View 2 files and `adi_ui_seams_tests`; 11 objects fail on C++20 front-end / libstdc++ 12 compatibility errors across 5 source sites).

### Findings beyond DF-M62 (`FloatRealTransform.h:61`, fixed on `d22b81c1`)

| File:line | Compiler / Config | Diagnostic | Repro | Owner |
|---|---|---|---|---|
| `adi_daw/CMakeLists.txt:2083-2084` (`tests/test_ui_seams.cpp`) | GCC 12.2.0 | Unrecognized option `-fsanitize-trap=signed-integer-overflow` (added in GCC 13) | `cmake -DCMAKE_CXX_COMPILER=g++ -DADI_WERROR=ON` then `cmake --build . --target adi_ui_seams_tests` | `window-fn` / `win` |
| `adi_daw/src/adi/engine/timeline_clips.hpp:13` | Clang 14.0.6 (libstdc++ 12) | `std::views::filter` fails libstdc++ 12 `sentinel_t` constraint (blocks 8 TUs: `automation_clips.cpp`, `clip_playback.cpp`, `gain_stage.cpp`, `midi_clips.cpp`, `midi_controllers.cpp`, `freeze_capture.cpp`, `freeze_commands.cpp`, `test_take_lane_ops.cpp`) | `cmake -DCMAKE_CXX_COMPILER=clang++ -DADI_WERROR=ON` then compile `automation_clips.cpp.o` | `engine` / `engine-win` |
| `adi_daw/src/adi/engine/midi_clips.cpp:659` | Clang 14.0.6 | Hard error: lambda captures structured binding `source` (Clang < 16 rejects P1091R3) | `cmake -DCMAKE_CXX_COMPILER=clang++` then compile `midi_clips.cpp.o` | `engine` |
| `adi_daw/src/adi/engine/param_ops.cpp:339,347,1995,2008` | Clang 14.0.6 | Hard error: lambda captures structured bindings `role`, `id` | `cmake -DCMAKE_CXX_COMPILER=clang++` then compile `param_ops.cpp.o` | `engine` |
| `adi_daw/src/adi/project_files.cpp:308` | Clang 14.0.6 | Hard error: lambda captures structured binding `hash` | `cmake -DCMAKE_CXX_COMPILER=clang++` then compile `project_files.cpp.o` | `engine` |
| `adi_daw/tests/test_gain_stage.cpp:138` | Clang 14.0.6 | Hard error: lambda captures structured binding `track` | `cmake -DCMAKE_CXX_COMPILER=clang++` then compile `test_gain_stage.cpp.o` | `engine` |

**Cross-references from other non-default configurations swept in items 4 and 5:**
- `-DADI_PD_FLOATSIZE_64=ON` (item 4): `adi_daw/src/adi/pd_builtins/colorcab_tilde.cpp:25` and `adi_daw/src/adi/pd_builtins/oneshot_tilde.cpp:33,78,86,88` fail `-Werror=float-conversion` (GCC 12) / `-Werror,-Wimplicit-float-conversion` (Clang 14), owner `devices`.
- GCC 12.2 Release `-O3 -DADI_WERROR=ON` (item 5): libstdc++ 12 `-Werror=restrict` (`src/adi/digest.cpp:38`, `src/juce/pd_engine.cpp:1203`), `-Werror=maybe-uninitialized` on `std::optional` (`src/adi/return_send_tap.cpp:64`, `src/adi/clip_commands.cpp:471`, `nlohmann/json.hpp:1228`), `-Werror=stringop-overflow` (`src/adi/audio/mp4_aac.cpp`), and `-Werror=mismatched-new-delete` (`tests/test_loudness.cpp:48`).

---

## 2026-11-22 — Queue item 9 (DF-E12): root cause found and reproduced for flaky `Store::create` of `Cached.adi`

**For the engine seat (owner: `engine`).** Head: `main` (`abbc32ab`), GCC 12.2.0 Debug, ext4 temp filesystem.

### Reproduction & exact `StoreError`

1. **Control (shared-lease neighbours only)**: 350 repeats of `adi_project_files_tests` (150 via `ctest -R '^adi_project_files_tests$' --repeat until-fail:150 -j 8` in 319.44 s + 200 across 2 concurrent direct workers) beside 2 busy CPU spinners and looping `adi_store_tests`, `adi_history_tests`, `adi_decode_cache_consistency_tests` (`-j 3`): **350 / 350 PASS** (none of those suites take `LOCK_EX` on unlinked files).
2. **Smallest reproducer (exclusive-lease neighbours from parallel `ctest`)**: run `adi_project_files_tests` alongside looping `adi_project_replace_tests` and `adi_settings_tests` (both invoke `replaceFile` -> `ProjectFileLease::openExclusive` -> `LOCK_EX`):
   - Run A (2 workers each of `adi_project_replace_tests` + `adi_settings_tests`, `ctest --repeat until-fail:80 -j 8`): **failed on iteration 47** (`114.22 s`) with `***Exception: SegFault` (hits the unchecked `s->db()` at `adi_daw/tests/test_project_files.cpp:200` when `Store::create(future, error)` returns null).
   - Run B (3 workers each of `adi_project_replace_tests` + `adi_settings_tests`, `adi_project_files_tests` under `strace -f -e trace=flock,openat,unlink,rename,renameat,renameat2`): **failed on iteration 5** with the exact DF-E12 message and `StoreError`:
     - stdout: `FAIL: cached replay fixture (Cached.adi): could not create the database` (`StoreError::CannotCreate`, `adi_daw/tests/test_project_files.cpp:184-185`).
     - `strace`:
       - `openat(AT_FDCWD, ".../checkpoint-copy/Cached.adi", O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC, 0666) = 17`
       - `openat(AT_FDCWD, "/tmp/adi-project-leases-1000", O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_DIRECTORY) = 18`
       - `openat(18, "64528-8781908.lock", O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC, 0600) = 19`
       - `flock(19, LOCK_SH|LOCK_NB) = -1 EAGAIN (Resource temporarily unavailable)`

### Root cause (`adi_daw/src/adi/media/publish_file.cpp`, owner: `engine`)

- `openLeaseInode` / `lockNative` (`adi_daw/src/adi/media/publish_file.cpp:237-264`) key POSIX leases solely on `(st_dev, st_ino)` via `/tmp/adi-project-leases-<uid>/<dev>-<ino>.lock` with non-blocking `flock(..., LOCK_NB)`.
- `ProjectFileLease::open` (`publish_file.cpp:438`) queries the target's `(st_dev, st_ino)` via `stat()` (`identityAt`, line 227) and holds **no open file descriptor on the target inode itself** (only on the sidecar `.lock` file).
- In `replaceFile` (`publish_file.cpp:514-601`), `lease = ProjectFileLease::openExclusive(target, error)` acquires `LOCK_EX` on `<dev>-<old_ino>.lock`. At line 540, `renameReplacing(source, target)` unlinks `target`. Because no process holds an open fd on `target`, the kernel frees `old_ino` immediately — while `lease` remains alive on the stack through `publishedResult(target, *sourceId, hooks.syncDirectory)` (`syncFolder` / `fsync`, line 600) until `replaceFile` returns.
- On ext4 (where freed inodes are rapidly recycled across parallel tests in the same temp filesystem — only 164 `.lock` inodes were used across hundreds of runs), a concurrent `Store::create` (`publish_file.cpp:435`, `O_CREAT|O_EXCL`) receives that recycled inode `old_ino`, opens the matching `<dev>-<old_ino>.lock`, and gets `EAGAIN` from `flock(LOCK_SH|LOCK_NB)`. `Store::createEmpty` (`adi_daw/src/adi/store.cpp:362-363`) maps `EAGAIN` to `StoreError::CannotCreate`.

### Secondary findings noticed in the same path (owner: `engine`)

- `adi_daw/src/adi/media/publish_file.cpp:455`: when `lockNative` fails during `create == true`, `ProjectFileLease::open` returns `{}` without unlinking the freshly created 0-byte `value->path` (unlike the `openLeaseInode` failure path at lines 448-451), leaving an empty orphan file at the caller's path.
- `adi_daw/tests/test_project_files.cpp:200`: `auto s = Store::create(future, error); s->db().exec(...)` dereferences `s` without checking for null (causing the SIGSEGV on iteration 47 when the same race hits `future-source`).

---

## 2026-11-22 — Queue item 8 (DF-M62 confirmation build): `mixview/df-m62-float-transform-20261122` (`d22b81c1`)

**For the Mix View seat (and win).** Unblocked by `mixview/df-m62-float-transform-20261122` (`d22b81c1`, `adi_daw/src/adi/mix/limiter/Dsp/FloatRealTransform.h:61`). Built completely **unpatched** (no local DF-M62 workaround) with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`.

| Check on `d22b81c1` (unpatched) | Toolchain | Result | Notes |
|---|---|---|---|
| `adi_mix_limiter` (`DspEngine.cpp`, `BackgroundOwner.cpp`, `MultirateDispatch.cpp`) | GCC 12.2.0 `-DADI_WERROR=ON` | **CLEAN (0 warnings)** | `FloatRealTransform.h:61` `-Werror=sign-compare` gone |
| `adi_mix_limiter` (`DspEngine.cpp`, `BackgroundOwner.cpp`, `MultirateDispatch.cpp`) | Clang 14.0.6 `-DADI_WERROR=ON` | **CLEAN (0 warnings)** | `adi_mix_limiter` builds clean; full tree still hits pre-existing `main` `adi_core` Clang 14 errors (`project_files.cpp:308`, etc.) |
| Full tree (`adi_core`, `adi_settings`, `adi_tool`, `adi_clap_probe`, `adi_plugin_scanner`, `adi_tests_textproj`, all 264 test targets) | GCC 12.2.0 `-DADI_WERROR=ON` | **267 / 268 CLEAN** | Sole failure is unrelated pre-existing `adi_ui_seams_tests` (`CMakeLists.txt` `-fsanitize-trap=signed-integer-overflow` rejected by GCC 12.2, owner `window-fn`/`win`) |
| Limiter, PFFFT, spectrum, Mix View, and DSP suites (21 suites) | GCC 12.2.0 `ctest` | **21 / 21 PASS** (27.10 s) | `adi_mix_limiter_tests`, `adi_mix_limiter_owner_tests`, `adi_spectrum_tests`, `adi_ui_spectrum_slope_tests`, `adi_ui_spectrum_average_tests`, `adi_dsp_tests`, `adi_mix_functions_tests`, `adi_mix_document_tests`, `adi_mix_render_intent_tests`, `adi_mix_pdc_pin_tests`, `adi_mix_eq_tests`, `adi_mix_eq_host_tests`, `adi_mix_eq_pipeline_tests`, `adi_mix_parameter_feed_tests`, `adi_mix_compressor_host_tests`, `adi_mix_carve_tests`, `adi_mix_key_tests`, `adi_mix_focus_tests`, `adi_mix_eq_chain_tests`, `adi_mix_eq_chain_backend_tests`, `adi_mix_compressor_tests` |

DF-M62 is confirmed fixed on GCC 12.2 and Clang 14.0.6 (`d22b81c1`).

---

## 2026-11-22 — Queue item 7 (DF-E10): 500 parallel repeats of `adi_link_session_tests` under CPU load

**For the engine seat.** Head: `main` (`abbc32ab`, `RESOURCE_LOCK` present), GCC 12.2.0 Debug (`-DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`).

- **Load applied concurrently**: 4 busy CPU spinner processes on a 2-vCPU VM + continuous background `ctest -j 4` loop over `adi_graph_workers_tests`, `adi_dsp_tests`, `adi_engine_tests`, and `adi_session_tests`.
- **Command 1**: `ctest -R adi_link_session_tests --repeat until-fail:500 -j 8 --output-on-failure`
  - **Result**: **500 / 500 PASS** (0 failures, 43 checks per run), wall time **132.05 s** (~0.26 s/run under load vs 0.145 s idle).
- **Command 2 (RESOURCE_LOCK check under the same load)**: `ctest -R '^(adi_link_session_tests|adi_link_playback_tests)$' --repeat until-fail:100 -j 8 --output-on-failure`
  - **Result**: `adi_link_session_tests` **100 / 100 PASS** (total **600 / 600 PASS**, 0 failures); `adi_link_playback_tests` **7 / 7 PASS** (~31.5 s each, serialized by `RESOURCE_LOCK`, stopped early once `adi_link_session_tests` finished all 100 repeats).

No DF-E10 failure reproduced across 600 loaded repeats on Linux GCC 12.2.

---

## 2026-11-22 — Queue item 6 (RT-TIMING): `adi_builtin_realtime_tests` Debug and Release timings on `devices/perf-pass` (main) and `devices/perf-debug-timeout`

**For the devices lane.** Built with GCC 12.2.0 (`-DADI_ACCEPTANCE=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DADI_WERROR=OFF`), Debug (`-g0`) and Release (`-O3 -DNDEBUG`), measured against the 900 s CTest `TIMEOUT` (`adi_daw/cmake/devices/realtime.cmake:10`). `devices/perf-pass` (`920fac00`) is already merged on `main` (`abbc32ab`).

### Summary table

| Branch / Head | Build | Wall time vs 900 s | Checks | Allocations | Result |
|---|---|---:|---|---:|---|
| `main` (`abbc32ab`, includes `devices/perf-pass` `920fac00`) | Debug | > 240.00 s (capped; 29/40 single-device passes finished, 0% of Part 2 — projects past 900 s) | partial (29/40 devices, 0 failures seen) | 0 | **TIMEOUT RISK** (exceeds practical Debug budget) |
| `main` (`abbc32ab`, includes `devices/perf-pass` `920fac00`) | Release | **188.92 s** | 156 checks, 6 timing failures | 0 | **FAIL** (timing only; well under 900 s) |
| `devices/perf-debug-timeout` (`a4146193`, includes `devices/perf-sampler`) | Debug | **152.80 s** (2 m 32.8 s) | **64 / 64 PASS** (all 21 built-ins incl. 32-slot Sampler + WTS-01 project) | 0 | **PASS** (~5.9× margin under 900 s) |
| `devices/perf-debug-timeout` (`a4146193`, includes `devices/perf-sampler`) | Release | **188.29 s** | 168 checks, 6 timing failures | 0 | **FAIL** (same 6 timing bounds; Sampler & OneShot pass) |

### Key numbers for `devices`

- **`devices/perf-debug-timeout` (`a4146193`) Debug fix confirmed**: finishes in **152.80 s** on Linux GCC 12.2 Debug (all 64 checks pass, 0 allocations across all 21 built-ins including the 32-slot Sampler and WTS-01 contended project).
- **`devices/perf-sampler` improvements confirmed on Linux GCC 12.2 Release (`a4146193`)**:
  - `OneShot` 64 f: p50 **1.76 µs**, p99 **2.98 µs** (0.22% dl) vs `main` p50 7.38 µs / p99 11.48 µs (0.86% dl); 128 f: p50 **3.31 µs**, p99 **4.09 µs** (0.15% dl) vs `main` p50 14.57 µs / p99 22.07 µs (0.83% dl).
  - `Sampler` (32 slots): 64 f p50 **63.73 µs**, p99 **93.81 µs** (7.04% dl, 0 allocs); 128 f p50 **111.63 µs**, p99 **184.22 µs** (6.91% dl, 0 allocs) — well inside the 15% bound.
  - WTS-01 project (Release, `a4146193`): 64 f p50 300.27 µs / p99 337.88 µs (25.34% dl); 128 f p50 553.59 µs / p99 622.78 µs (23.35% dl); contended 64 f / 128 f both PASS within deadline with 0 allocations.
- **Finding (Release timing failures on both `main` `abbc32ab` and `a4146193`, owner: `devices`)**:
  - `Hybrid Reverb`: 64 f p50 333.86 µs / p99 372.50 µs (**27.94%** vs 25% bound); 128 f p50 664.86 µs / p99 713.55 µs (**26.76%** vs 25% bound); 0 allocations; no recurring stall over 50% dl. (Note: `devices/log` standing queue item 10 already addresses Hybrid Reverb under the common bound on later post-3-Dec branches.)
  - `Vocoder` (notable recurring 6× jump between p50 and p99 on Linux GCC 12.2 Release):
    - 64 f: p50 **114.82 µs**, p99 **724.49 µs** (**54.34%** vs 15% bound), max 798.65 µs, recurring **731.54 µs** (> 50% dl = 666.7 µs), 0 allocations.
    - 128 f: p50 **228.71 µs**, p99 **1441.77 µs** (**54.07%** vs 15% bound), max 1589.30 µs, recurring **1457.00 µs** (> 50% dl = 1333.3 µs), 0 allocations.
    - Repro: Release GCC 12.2 `-DADI_ACCEPTANCE=ON`, run `./adi_builtin_realtime_tests` (`adi_daw/tests/test_builtin_realtime.cpp`, `Vocoder` case, parameter 0 swept across blocks).

---

## 2026-11-22 — Queue item 5 (BENCH): Release empty-project callback cost on main and engine/empty-project-cost

**For the engine seat.** Release build (`-DCMAKE_BUILD_TYPE=Release`, GCC 12.2.0 `-O3 -DNDEBUG`, `-DADI_BUILD_BENCHMARKS=ON -DADI_ACCEPTANCE=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF`, 48 kHz stereo; `-DADI_WERROR=OFF` because GCC 12 `-O3` emits libstdc++ `-Wrestrict`/`-Wmaybe-uninitialized`/`-Wstringop-overflow` alongside DF-M62 `FloatRealTransform.h:61`). Deadlines: 1333.33 µs at 64 frames, 2666.67 µs at 128 frames.

### 1. `main` (`abbc32ab`)

- `adi_block_benchmark --self-test`: **PASS** (`quantiles, strict deadline and empty-input rejection and timing partition`).
- `adi_block_benchmark` on `main` does not yet carry `--empty-project`; empty factory New on `main` was measured via `adi_builtin_realtime_tests` (`[breakdown] an empty New project`) and the graph/loudness fixtures via `adi_block_benchmark`:

| Fixture (`main` `abbc32ab`) | Frames | Callbacks | p50 (µs) | p50 (% dl) | p99 (µs) | p99 (% dl) | Max / recurring (µs) | Notes |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| Empty New project (`adi_builtin_realtime_tests`) | 64 | RT suite | 88.48 | 6.64% | 105.40 | 7.91% | 115.63 (recurring) | 0 allocations |
| Empty New project (`adi_builtin_realtime_tests`) | 128 | RT suite | 175.30 | 6.57% | 214.05 | 8.03% | 205.88 (recurring) | 0 allocations |
| `--loudness` 2 ch | 64 | 4000 | 5.485 | 0.41% | 8.948 | 0.67% | 14.901 (max) | 0 dropouts |
| `--loudness` 2 ch | 128 | 4000 | 10.711 | 0.40% | 16.008 | 0.60% | 25.594 (max) | 0 dropouts |
| `--breakdown` `silence-heavy` (6 proc / 315 skip) | 64 | 1000 | 13.085 | 0.98% | 19.833 | 1.49% | 25.413 (max) | body p50 0.462 µs, resid p50 12.617 µs |
| `--breakdown` `silence-heavy` (6 proc / 315 skip) | 128 | 1000 | 13.230 | 0.50% | 21.130 | 0.79% | 36.843 (max) | body p50 0.525 µs, resid p50 12.699 µs |
| `--breakdown` `active-64` (321 proc / 0 skip) | 64 | 1000 | 50.164 | 3.76% | 74.220 | 5.57% | 722.874 (max) | body p50 17.037 µs, resid p50 33.131 µs |
| `--breakdown` `active-64` (321 proc / 0 skip) | 128 | 1000 | 59.372 | 2.23% | 75.567 | 2.83% | 91.358 (max) | body p50 22.291 µs, resid p50 37.093 µs |

### 2. `engine/empty-project-cost` (`899a3a26`) vs paired stock `main_loudness.cpp` (`ac07be74`)

- `adi_loudness_tests` on `899a3a26`: **PASS — 87 checks, 0 failures**.
- `adi_block_benchmark --self-test` on `899a3a26`: **PASS**.
- `adi_block_benchmark --empty-project --iterations 4000` (32-bit stereo, Pd enabled, 31 nodes: 2.0 processed / 29.0 suspended per block). Medians across 3 runs (max shown as range across the 3 runs):

| Case (`--empty-project`, 4000 cb × 3) | Build | p50 (µs) | p50 (% dl) | p99 (µs) | p99 (% dl) | Max across 3 runs (µs) | Dropouts |
|---|---|---:|---:|---:|---:|---:|---:|
| 64 frames, stopped | Stock loudness (`ac07be74`) | 88.527 | 6.64% | 107.216 | 8.04% | 115.181 – 1778.170 | 1, 0, 0 |
| 64 frames, stopped | `engine/empty-project-cost` (`899a3a26`) | 81.357 | 6.10% | 122.992 | 9.22% | 1147.751 – 2099.248 | 0, 2, 0 |
| 64 frames, playing | Stock loudness (`ac07be74`) | 88.569 | 6.64% | 115.360 | 8.65% | 186.202 – 1245.057 | 0, 0, 0 |
| 64 frames, playing | `engine/empty-project-cost` (`899a3a26`) | 81.332 | 6.10% | 97.421 | 7.31% | 115.765 – 174.605 | 0, 0, 0 |
| 128 frames, stopped | Stock loudness (`ac07be74`) | 176.182 | 6.61% | 220.947 | 8.29% | 261.623 – 1759.139 | 0, 0, 0 |
| 128 frames, stopped | `engine/empty-project-cost` (`899a3a26`) | 160.304 | 6.01% | 182.613 | 6.85% | 249.179 – 258.697 | 0, 0, 0 |
| 128 frames, playing | Stock loudness (`ac07be74`) | 176.306 | 6.61% | 202.158 | 7.58% | 288.919 – 332.438 | 0, 0, 0 |
| 128 frames, playing | `engine/empty-project-cost` (`899a3a26`) | 160.024 | 6.00% | 181.107 | 6.79% | 228.559 – 260.031 | 0, 0, 0 |

Delta on GCC 12.2 `-O3`: `899a3a26` cuts median empty-project callback cost by **~7.2 µs (-8.1%)** at 64 frames and **~16.0 µs (-9.1%)** at 128 frames, matching the standalone 2-channel `--loudness` cost (~5.5 µs at 64 frames, ~10.7 µs at 128 frames) plus Main wrapper overhead. Occasional >1 ms single-block spikes on the first stopped case reflect shared-VM preemption (also present on stock).

---

## 2026-11-22 — Queue item 4 (PD64): full headless ctest at `PD_FLOATSIZE=64` vs `PD_FLOATSIZE=32` on GCC 12.2 and Clang 14.0.6

**Scope:**
- `origin/land/devices-1122` (`a8af403a`) is already merged into `main` (`73f13028`), so `main` (`73f13028`) includes the full `land/devices-1122` stack. Tested `main` (`73f13028`) at both `PD_FLOATSIZE=64` and `PD_FLOATSIZE=32`, plus the latest unmerged devices stack top `devices/tuner` (`eb460dc3`) at `PD_FLOATSIZE=64`.
- Configure check confirmed on both compilers: `-- Pd tier: PD_FLOATSIZE=64 (double-precision t_float and t_sample)`.

**New finding for `devices` (`-DADI_WERROR=ON -DADI_PD_FLOATSIZE_64=ON` on GCC 12.2 and Clang 14.0.6):**
- **`src/adi/pd_builtins/colorcab_tilde.cpp:25`** and **`src/adi/pd_builtins/oneshot_tilde.cpp:33,78,86,88`** (owner: `devices`): implicit narrowing from `t_float` / `t_floatarg` (`double` under `PD_FLOATSIZE=64`) to `float` fails `-Werror=float-conversion` on GCC 12.2 and `-Werror,-Wimplicit-float-conversion` on Clang 14.0.6 (9 diagnostics total):
  - `src/adi/pd_builtins/colorcab_tilde.cpp:25`: `const float id = argc ? atom_getfloat(argv) : 1;`
  - `src/adi/pd_builtins/oneshot_tilde.cpp:33`: `const float slot = argc ? atom_getfloat(argv) : 1;`
  - `src/adi/pd_builtins/oneshot_tilde.cpp:78`: `const float id = atom_getfloat(atoms), value = atom_getfloat(atoms + 1);` (2 diagnostics)
  - `src/adi/pd_builtins/oneshot_tilde.cpp:86`: `x->state->midi.note(key, velocity, channel);` (3 diagnostics)
  - `src/adi/pd_builtins/oneshot_tilde.cpp:88`: `x->state->midi.bend(value, channel);` (2 diagnostics)
- Repro: `cmake -S adi_daw -B build-pd64 -DADI_WERROR=ON -DADI_PD_FLOATSIZE_64=ON -DADI_WITH_JUCE=OFF -DADI_WITH_PD=ON && cmake --build build-pd64 --target adi_pd_builtins`.
- Every other Pd library TU (`libpd_static`, all other `src/adi/pd_builtins/*_tilde.cpp`, all `src/juce/pd_*.cpp`, `src/adi/pd_builtins/native_devices.cpp`, and all `*pd*` test TUs — 150 of 153 Pd objects on Clang 14 and all remaining on GCC 12) compiled with zero warnings under `-DADI_WERROR=ON -DADI_PD_FLOATSIZE_64=ON`.

**Result table (`PD_FLOATSIZE=32` vs `PD_FLOATSIZE=64`):**

| Target / Branch | SHA | Compiler | `PD_FLOATSIZE` | `-DADI_WERROR=ON` | Headless CTest (269 suites, excl. acceptance) | Failures & Owners |
|---|---|---|---|---|---|---|
| `main` (includes `land/devices-1122`) | `73f13028` | GCC 12.2.0 | `32` | PASS (DF-M62 locally patched; excl. `adi_ui_seams_tests`) | **268/268 runnable PASS** (1 build-blocked) | `adi_ui_seams_tests`: `CMakeLists.txt:2084` (`-fsanitize-trap=signed-integer-overflow` unrecognized on GCC 12, owner `window-fn`/`win`) |
| `main` (includes `land/devices-1122`) | `73f13028` | GCC 12.2.0 | `64` | FAIL (`colorcab_tilde.cpp:25`, `oneshot_tilde.cpp:33,78,86,88`) | **268/268 runnable PASS** (`-DADI_WERROR=OFF`; 1 build-blocked) | Compile `-Werror=float-conversion`: `devices`; `adi_ui_seams_tests` flag error: `window-fn`/`win`. **0 runtime failures at 64.** |
| `main` (includes `land/devices-1122`) | `73f13028` | Clang 14.0.6 | `32` | 710/721 objs clean (DF-M62 locally patched) | link blocked by `main` `adi_core` Clang 14 errors | `timeline_clips.hpp:13`, structured-binding captures in `project_files.cpp:308`, `param_ops.cpp`, `midi_clips.cpp:659`, `test_gain_stage.cpp:138` (owner `engine`/`engine-win`) |
| `main` (includes `land/devices-1122`) | `73f13028` | Clang 14.0.6 | `64` | 150/153 Pd objs clean (`colorcab_tilde.cpp:25`, `oneshot_tilde.cpp:33,78,86,88`, DF-M62) | link blocked by `main` `adi_core` Clang 14 errors | Same 9 `-Wimplicit-float-conversion` diagnostics in `colorcab_tilde.cpp` & `oneshot_tilde.cpp` (owner `devices`) + `main` `adi_core` blockers (`engine`/`engine-win`) |
| `devices/tuner` (unmerged devices top) | `eb460dc3` | GCC 12.2.0 | `64` | Same 2 `main` files only (0 new warnings in 10 new devices) | **43/43 Pd + new-device suites PASS** (`-DADI_WERROR=OFF`) | Same 2 `main` files (`colorcab_tilde.cpp`, `oneshot_tilde.cpp`, owner `devices`); **0 runtime failures at 64.** |

---

## 2026-11-22 — Queue item 3 (WTS-01 on Linux): `main`, DF-E53 (`03be0b99`), and DF-E56 (`0b539fb2`)

**What ran:**
- Configured with `-DADI_ACCEPTANCE=ON -DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DCMAKE_BUILD_TYPE=Debug` (DF-M62 `FloatRealTransform.h:61` transiently patched locally and reverted after each run).
- **GCC 12.2.0:** built `adi_acceptance_wts01` cleanly with zero warnings on all three heads and ran `ctest -L acceptance -R wts01 -V` (note: unfiltered `ctest -L acceptance` also matches `adi_builtin_realtime_tests`, which exceeds 10 min in Debug without `devices/perf-debug-timeout`; timed separately in item 6).
- **Clang 14.0.6:** `tests/acceptance/test_session_wts01.cpp` compiles cleanly with zero warnings on all three heads (`main` `73f13028`, `03be0b99`, `0b539fb2`), but linking `adi_acceptance_wts01` under Clang 14.0.6 + libstdc++ 12 is blocked on `main` by the pre-existing `adi_core` Clang 14 errors logged in item 2 (`src/adi/engine/timeline_clips.hpp:13:24` `<ranges>` filter, and structured-binding lambda captures in `src/adi/project_files.cpp:308:47`, `src/adi/engine/param_ops.cpp:339/347/1995/2008`, `src/adi/engine/midi_clips.cpp:659`).

**Result table (GCC 12.2.0 — matches win's 20 November table identically; 2b is the sole FAIL on all three heads):**

| Step | `main` (`73f13028`) | `gemini/df-e53-canonical-param-ref` (`03be0b99`) | `gemini/df-e56-mpe-router-overflow` (`0b539fb2`) | Notes |
|---|---|---|---|---|
| 1 New project | PASS | PASS | PASS | 7 tracks, 120 BPM 4/4, 48 kHz, silence |
| 2a Record 4 bars | PASS (`max\|d\| 0`) | PASS (`max\|d\| 0`) | PASS (`max\|d\| 0`) | 384,000 frames, sample-exact |
| 2b Play the take back | **FAIL** (DF-E64) | **FAIL** (DF-E64) | **FAIL** (DF-E64) | 256/384,000 frames differ (0..255), 256 first-block underruns; `ENGINE` primed control `max\|d\| 0` |
| 3a OneShot on MIDI track | PASS | PASS | PASS | `Insert OneShot`, loaded, slot 1 filled, armed |
| 3b Live keyboard into OneShot | NOT_BUILT (`ENGINE` ok) | NOT_BUILT (`ENGINE` ok) | NOT_BUILT (`ENGINE` ok) | `ENGINE`: onset `+1`, peak `0.1256` (window-fn N60) |
| 3c, 3d VST3 instrument | JUCE-only | JUCE-only | JUCE-only | `adi_acceptance_wts01_vst3` not built with `ADI_WITH_JUCE=OFF` |
| 4 Fader drag + Undo | PASS | PASS | PASS | `-6/-12/-24 dB` live, `+1` op on release, Undo back to `0 dB` (`x1.0000`) |
| 5a Returns with two sends | PASS | PASS | PASS | `max\|d\| 0` from block 8 (`x2.000000`), `-12 dB` return `max\|d\| 5.96e-08` (`x1.251189`) |
| 5b Return inside a group | NOT_BUILT (`ENGINE` ok) | NOT_BUILT (`ENGINE` ok) | NOT_BUILT (`ENGINE` ok) | Post-`#677` `ENGINE`: `x0.3143` (window grouping rule `window/return-in-group`) |
| 6a Volume automation | PASS (`max\|d\| 0.0309 dB`) | PASS (`max\|d\| 0.0309 dB`) | PASS (`max\|d\| 0.0309 dB`) | Within 0.1 dB across 3 points |
| 6b Built-in param automation | NOT_BUILT (`ENGINE` ok) | NOT_BUILT (`ENGINE` ok) | NOT_BUILT (`ENGINE` ok) | `ENGINE`: Utility `x1.995262` -> `x1.000000`, `max\|d\| 2.2e-08` (window-fn DF-W37) |
| 7a Save & reopen rows | PASS | PASS | PASS | Reopened rows equal (`tracks 7, strips 7, devices 3, routing 8, lanes 1, clips 2`) |
| 7b Reopen playback match | PASS (`max\|d\| 0`) | PASS (`max\|d\| 0`) | PASS (`max\|d\| 0`) | Over 409,600 frames |
| 7c Export WAV | PASS (`max\|d\| 0`) | PASS (`max\|d\| 0`) | PASS (`max\|d\| 0`) | 768,000 frames, A==B bit-exact, matches offline render & live from block 8 |
| 7d, 7e Export with VST3 | JUCE-only | JUCE-only | JUCE-only | `adi_acceptance_wts01_vst3` not built with `ADI_WITH_JUCE=OFF` |
| **Summary** | **1 FAIL (2b only)** | **1 FAIL (2b only)** | **1 FAIL (2b only)** | Zero regressions on DF-E53 or DF-E56 |

---

## 2026-11-22 — Queue item 2 (PR-BUILDS, Round 1): all unmerged PR-requested heads on GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`

**Scope and environment:**
- Collected every unmerged `2026-11-21`+ `PR requested` branch across all 7 seat logs (`engine/log`, `engine-win/log`, `devices/log`, `window/log`, `window-fn/log`, `mixview/log`, `clones/log`) plus the sole unmerged `land/*` stack (`land/engine-win-1122b`): **46 stack tops / standalone branches** covering all **83** unmerged `2026-11-21`+ PR-requested heads (`engine/df-e23-followups-staged` is noted superseded by `#677` on `main`, per `engine.md`; `mixview/review-scope-lands-after-2026-12-03` shares exact SHA `ffeebdcb` with `mixview/df-m55-info-spectrum-scale-lands-after-2026-12-03`).
- Built with `-DADI_WERROR=ON -DADI_WITH_PD=ON -DADI_WITH_JUCE=OFF -DCMAKE_BUILD_TYPE=Debug` on GCC 12.2.0 and Clang 14.0.6 (libstdc++ 12).
- **Local DF-M62 patch:** transiently patched `src/adi/mix/limiter/Dsp/FloatRealTransform.h:61` ONLY on branches that do not carry `mixview/df-m62-float-transform-20261122` (`d22b81c1`); **all 3 `mixview/*` branches were built completely unpatched** and compiled `FloatRealTransform.h` cleanly.
- **Pre-existing `main` (`73f13028`) older-toolchain blockers (reported here for `win` / owners; separated from new branch errors below):**
  1. **GCC 12.2 (`CMakeLists.txt:2083-2084`, owner `window-fn` / `win`)**: `adi_ui_seams_tests` passes `-fsanitize-trap=signed-integer-overflow` under `if(NOT MSVC)`, which GCC 12.2 rejects (`unrecognized command-line option`; GCC added `-fsanitize-trap=` in GCC 13; GCC 12 uses `-fsanitize-undefined-trap-on-error`). Repro: `cmake -S adi_daw -B build -DCMAKE_CXX_COMPILER=g++ && cmake --build build --target adi_ui_seams_tests`.
  2. **Clang 14.0.6 + libstdc++ 12 (`src/adi/engine/timeline_clips.hpp:13:24`, owner `engine` / `engine-win`)**: `model.clips | std::views::filter(...)` fails Clang 14 concept check against libstdc++ 12 (`bits/ranges_util.h:133,139`), blocking 8 TUs (`freeze_capture.cpp`, `freeze_commands.cpp`, `gain_stage.cpp`, `clip_playback.cpp`, `midi_clips.cpp`, `midi_controllers.cpp`, `automation_clips.cpp`, `tests/test_take_lane_ops.cpp`).
  3. **Clang 14.0.6 C++20 DR2313/P1091 structured-binding lambda capture (owner `engine`)**: unsupported before Clang 16 in `src/adi/project_files.cpp:308:47` (`hash`), `src/adi/engine/param_ops.cpp:339:133` (`role`), `:347:142` (`id`), `:1995:146` (`id`), `:2008:146` (`id`), `src/adi/engine/midi_clips.cpp:659:111,137` (`source`), and `tests/test_gain_stage.cpp:138:38` (`track`). Because (2) and (3) block linking `libadi_core.a` under Clang 14 unmodified, the Clang 14 column compiles every headless `.cpp` object touched/added by each branch with `-DADI_WERROR=ON`.

**New pre-landing findings caught in Round 1 (before win's landing windows):**
- **`clones/shaper-trim` (`69422cef`, owner `clones`) — FAILS GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`**: 19 `-Werror=sign-conversion` errors in `src/adi/dsp/adi_shaper_wave.hpp` (lines 48, 121, 136, 138, 145, 148, 149, 150, 151, ...: `int` index into `std::array<..., N>`). Repro: checkout `69422cef`, configure with `-DADI_WERROR=ON`, build `adi_core`.
- **`mixview/review-cumulative-20261122` (`cafd7fde`) and `mixview/df-m55-info-spectrum-scale-lands-after-2026-12-03` (`ffeebdcb`, owner `mixview`) — FAIL GCC 12.2 and Clang 14.0.6 `-DADI_WERROR=ON`** (note: DF-M62 `FloatRealTransform.h:61` IS fixed and clean here):
  - `tests/test_shared_analysis.cpp:1249:79` (`cafd7fde`) / `:1773:79` (`ffeebdcb`): GCC 12 hard error `local variable 'revision' may not appear in this context`.
  - `tests/test_shared_analysis.cpp:1326:21` (`cafd7fde`) / `:1850:21` (`ffeebdcb`): GCC 12 + Clang 14 `-Werror=range-loop-construct` (`loop variable 'pair' creates a copy from type 'const std::pair<double, int>'`).
  - `src/adi/ui/shared_analysis.cpp:904:81` (`cafd7fde`) / `:1260:81` (`ffeebdcb`): Clang 14 `-Werror=float-conversion` (`implicit conversion turns floating-point number into integer: 'double' to 'bool'`).
  - `src/adi/ui/window_state.cpp:25:29`: Clang 14 hard error `no matching member function for call to 'emplace'` (C++20 parenthesized aggregate init).
- **`engine/n67-auto-monitor-default` (`f2802a00`, owner `engine`) — FAILS `adi_textproj_store_tests` (2 of 245 checks failed)**: `FAIL the whole projection of a real project, byte for byte` and `FAIL the agent's remark projected, byte for byte` (golden projections in `tests/test_textproj_store.cpp` still expect default monitor `off` instead of `auto`). Repro: checkout `f2802a00`, build & run `adi_textproj_store_tests`.

**Result table (Round 1):**

| Branch | SHA | GCC 12.2 `-Werror` | Clang 14.0.6 `-Werror` (changed objs) | Warnings / Errors (`file:line`) | CTest (GCC 12.2) | Owner |
|---|---|---|---|---|---|---|
| `land/engine-win-1122b` | `a031b8e7` | PASS-BUILD (DF-M62 patched) | PASS (17 obj) | none | 8/8 unit PASS (WTS-01 2b known DF-E64) | win/engine-win |
| `engine/dev06-rack-macros` | `0a2e3eb9` | PASS-BUILD (DF-M62 patched) | PASS (39 obj) | none | 18/18 PASS | engine |
| `engine/dev18-event-transforms` | `4e749553` | PASS-BUILD (DF-M62 patched) | PREEXISTING-ONLY (17 obj) | preexisting Clang 14 `main` blockers only | 9/9 PASS | engine |
| `engine/dev25-plugin-readiness` | `d8995f97` | PASS-BUILD (DF-M62 patched) | PASS (4 obj) | none | 2/2 PASS | engine |
| `engine/df-e10-link-stop-diagnostic` | `b29455f4` | PASS-BUILD (DF-M62 patched) | PASS (1 obj) | none | 1/1 PASS | engine |
| `engine/df-e17-edit-invariants-current` | `ab14b5dd` | PASS-BUILD (DF-M62 patched) | PASS (6 obj) | none | 4/4 PASS | engine |
| `engine/df-e24-vst3-aux-sinks` | `2705f6d2` | NO-HEADLESS-TGT | NO-HEADLESS-OBJ | none | 0 headless tests matched | engine |
| `engine/df-e27-finite-open-payloads` | `d0cf6d3c` | PASS-BUILD (DF-M62 patched) | PASS (2 obj) | none | 1/1 PASS | engine |
| `engine/df-e27-host-telemetry` | `0d14bd14` | PASS-BUILD (DF-M62 patched) | PASS (2 obj) | none | 4/4 PASS | engine |
| `engine/df-e55-vca-device-insert` | `b157aa00` | PASS-BUILD (DF-M62 patched) | PASS (5 obj) | none | 2/2 PASS | engine |
| `engine/empty-project-cost` | `899a3a26` | PASS-BUILD (DF-M62 patched) | PASS (2 obj: main_loudness + test_main_loudness) | none | 1/1 PASS (adi_main_loudness_tests 57/57; adi_builtin_realtime_tests timed out in Debug without perf-debug-timeout) | engine |
| `engine/mi08-expression-playback-current` | `e105cf3e` | PASS-BUILD (DF-M62 patched) | PREEXISTING-ONLY (15 obj) | preexisting Clang 14 `main` blockers only | 10/10 PASS | engine |
| `engine/n63-ordered-note-batch` | `c97f2a96` | PASS-BUILD (DF-M62 patched) | PASS (4 obj) | none | 2/2 PASS | engine |
| `engine/n64-recording-snapshot` | `8a32d9e3` | PASS-BUILD (DF-M62 patched) | PASS (8 obj) | none | 6/6 PASS | engine |
| `engine/n67-auto-monitor-default` | `f2802a00` | PASS-BUILD (DF-M62 patched) | PASS (5 obj) | none | **5/6 unit FAIL** (`adi_textproj_store_tests` 2/245 fail; + WTS-01 2b DF-E64) | engine |
| `engine/param-replacement-receipt` | `4a1b47e7` | PASS-BUILD (DF-M62 patched) | PREEXISTING-ONLY (2 obj) | preexisting Clang 14 `main` blockers only | 2/2 PASS | engine |
| `engine/pd03-snapshot-all` | `67515e1c` | PASS-BUILD (DF-M62 patched) | PREEXISTING-ONLY (param_ops.cpp structured bindings) | preexisting Clang 14 `main` blockers only | 1/1 PASS | engine |
| `engine-win/export-host-owner` | `6b78d94c` | PASS-BUILD (DF-M62 patched) | PASS (5 obj) | none | 1/1 unit PASS (WTS-01 2b known DF-E64) | engine-win |
| `engine-win/play-first-block` | `01b1e723` | PASS-BUILD (DF-M62 patched) | PREEXISTING-ONLY (clip_playback/timeline_clips) | preexisting Clang 14 `main` blockers only | 6/6 PASS | engine-win |
| `engine-win/project-plugin-saved-path` | `43787b7b` | NO-HEADLESS-TGT | NO-HEADLESS-OBJ | none | 0 headless tests matched | engine-win |
| `engine-win/recording-failed-prefix` | `0900deeb` | PASS-BUILD (DF-M62 patched) | PASS (5 obj) | none | 3/3 PASS | engine-win |
| `engine-win/recording-placement-offset` | `01abcaa3` | PASS-BUILD (DF-M62 patched) | PASS (2 obj) | none | 1/1 PASS | engine-win |
| `engine-win/scanner-cache-paths` | `1d6dd030` | PASS-BUILD (DF-M62 patched) | PASS (7 obj) | none | 4/4 PASS | engine-win |
| `devices/beat-repeat-contract` | `e243ab13` | DOCS-ONLY | DOCS-ONLY | none | - | devices |
| `devices/hybrid-reverb-nupc` | `fb1c7e9a` | PASS-BUILD (DF-M62 patched) | PASS (29 obj) | none | 30/30 PASS | devices |
| `devices/perf-debug-timeout` | `a4146193` | PASS-BUILD (DF-M62 patched) | PASS (6 obj) | none | 4/4 PASS | devices |
| `devices/tuner` | `eb460dc3` | PASS-BUILD (DF-M62 patched) | PASS (38 obj) | none | 15/15 PASS | devices |
| `window/browser-devices-test` | `88649293` | NO-HEADLESS-TGT | NO-HEADLESS-OBJ | none | 0 headless tests matched | window |
| `window/grid-ticks` | `199b6c3a` | PASS-BUILD (seams flag err) (DF-M62 patched) | PASS (3 obj) | `CMakeLists.txt:2084` (preexisting GCC 12 `-fsanitize-trap=signed-integer-overflow` on `adi_ui_seams_tests`) | 1/1 PASS | window |
| `window/held-peak` | `80e9557c` | PASS-BUILD (DF-M62 patched) | PASS (1 obj) | none | 1/1 PASS | window |
| `window/input-clock` | `aaaea9db` | NO-HEADLESS-TGT | NO-HEADLESS-OBJ | none | 0 headless tests matched | window |
| `window/menu-parameters` | `ab91e9f7` | NO-HEADLESS-TGT | NO-HEADLESS-OBJ | none | 0 headless tests matched | window |
| `window/return-in-group` | `b882c743` | PASS-BUILD (seams flag err) (DF-M62 patched) | PASS (1 obj) | `CMakeLists.txt:2084` (preexisting GCC 12 `-fsanitize-trap=signed-integer-overflow` on `adi_ui_seams_tests`) | 0 headless tests matched | window |
| `window/undo-settles` | `01ef073b` | PASS-BUILD (DF-M62 patched) | PASS (2 obj) | none | 1/1 PASS | window |
| `window-fn/cueing` | `c6a557e6` | PASS-BUILD (DF-M62 patched) | NO-HEADLESS-OBJ | none | 0 headless tests matched | window-fn |
| `window-fn/delay-compensation` | `ea67a671` | PASS-BUILD (DF-M62 patched) | PASS (1 obj) | none | 0 headless tests matched | window-fn |
| `window-fn/lane-chooser` | `305e9b3a` | PASS-BUILD (DF-M62 patched) | PASS (1 obj) | none | WTS-01 only: 2b known DF-E64 | window-fn |
| `window-fn/lane-ref-canonical` | `996d5b1f` | PASS-BUILD (seams flag err) (DF-M62 patched) | PASS (1 obj) | `CMakeLists.txt:2084` (preexisting GCC 12 `-fsanitize-trap=signed-integer-overflow` on `adi_ui_seams_tests`) | 0 headless tests matched | window-fn |
| `window-fn/midi-live` | `fe24a5b0` | PASS-BUILD (DF-M62 patched) | PASS (1 obj) | none | WTS-01 only: 2b known DF-E64 | window-fn |
| `window-fn/monitor-auto` | `5ac33b36` | PASS-BUILD (seams flag err) (DF-M62 patched) | PASS (3 obj) | `CMakeLists.txt:2084` (preexisting GCC 12 `-fsanitize-trap=signed-integer-overflow` on `adi_ui_seams_tests`) | WTS-01 only: 2b known DF-E64 | window-fn |
| `window-fn/split-pan` | `1d8030a5` | NO-HEADLESS-TGT | NO-HEADLESS-OBJ | none | 0 headless tests matched | window-fn |
| `mixview/df-m55-info-spectrum-scale-lands-after-2026-12-03` | `ffeebdcb` | FAIL-BUILD (unpatched) | FAIL (3 new err) | `tests/test_shared_analysis.cpp:1773,1850`; `src/adi/ui/shared_analysis.cpp:1260`; `src/adi/ui/window_state.cpp:25` | - | mixview |
| `mixview/df-m62-float-transform-20261122` | `d22b81c1` | PASS-BUILD (unpatched) | NO-HEADLESS-OBJ | none | 0 headless tests matched | mixview |
| `mixview/review-cumulative-20261122` | `cafd7fde` | FAIL-BUILD (unpatched) | FAIL (3 new err) | `tests/test_shared_analysis.cpp:1249,1326`; `src/adi/ui/shared_analysis.cpp:904`; `src/adi/ui/window_state.cpp:25` | - | mixview |
| `clones/shaper-trim` | `69422cef` | FAIL-BUILD (DF-M62 patched) | FAIL (19 new err) | `src/adi/dsp/adi_shaper_wave.hpp:48,121,136,138,145,148-151,...` (`-Werror=sign-conversion`, 19 errs) | - | clones |
| `clones/two-head-reader` | `9b7cd7ca` | PASS-BUILD (DF-M62 patched) | PASS (1 obj) | none | 7/7 PASS | clones |
| `engine/df-e23-followups-staged` | `72dfdc77` | skipped (superseded by `#677` on `main`, per `engine.md`) | — | — | — | engine |

---

## 2026-11-22 — Queue item 1 (DF-E56-ATTACK): refused MpeMidi attack leaves sounding voice untouched

**Changed:**
- `adi_daw/src/adi/engine/mpe_output.hpp`: added `MpeOutList::capacity()`, `MpeOutList::remaining()`, and `MpeOutList::drop(std::int32_t)` (non-throwing, bounds-safe for null storage or negative capacity).
- `adi_daw/src/adi/engine/mpe_output.cpp`: in `MpeRouter::noteOn` (`ExpressionRoute::MpeMidi`), check `if (out.remaining() < 4) { out.drop(4); return; }` before calling `allocate()` or emitting any reset control, so a refused attack never emits orphan pitch-bend/timbre/pressure resets onto a shared member channel while preserving total dropped-message accounting.
- `adi_daw/tests/test_mpe_output.cpp`: reproduced the engine follow-up review's exact refused-attack probe (single member channel, first note bent +12 semitones to word `10240`, second note into 1, 2, or 3 free slots emits zero resets with `dropped == 4` and leaves `liveNotes`, `channelOf`, and `sharedChannels` unchanged; retrying with 4 free slots succeeds), and updated the dense bounded-list block test (`Out(16)`) to verify zero orphan resets.

**What ran and results:**
- Pre-fix verification against `da6d1629`: failed 5 of 130 checks in `adi_mpe_output_tests` (all 3 refused-attack slot counts and the 2 no-orphan-reset bounded-list assertions).
- GCC 12.2.0 full CMake + Ninja Debug (`-DADI_WERROR=ON -D_GLIBCXX_ASSERTIONS`, with DF-M62 `FloatRealTransform.h:61` transiently patched locally and reverted before commit): `adi_core` + `adi_mpe_output_tests` built with zero warnings; `adi_mpe_output_tests` PASS — 130 checks, 0 failures. Related suites (`adi_mpe_output_tests`, `adi_mpe_tests`, `adi_pd_engine_tests`, `adi_delay_compensation_tests`, `adi_midi_controllers_tests`, `adi_midi_capture_input_tests`): 6/6 PASS.
- Clang 14.0.6 (`-std=c++20 -D_GLIBCXX_ASSERTIONS -Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wno-unused-parameter -Werror`):
  - Standalone compile, link, and run of `mpe_output.cpp` + `mpe_input.cpp` + `test_mpe_output.cpp`: zero warnings, PASS — 130 checks, 0 failures.
  - Note on full CMake `adi_core` under Clang 14.0.6 (older-toolchain finding for `engine`): `adi_daw/src/adi/project_files.cpp:308:47` fails to compile under Clang 14 (`error: reference to local binding 'hash' declared in enclosing function 'adi::Store::collectAllAndSave'`, C++20 lambda capture of structured binding `for (const auto& [hash, rows] : candidates)` at line 298, unsupported in Clang < 16). Owner: `engine` (`src/adi/project_files.cpp`).
- Checked new C++ against all five patterns in `collab/win.md` (20 November) and MSVC `/W4 /WX` rules; `git diff --check` clean.

PR requested: gemini/df-e56-mpe-router-overflow at 0b539fb2b5c98bdec2b3cf6f149dd6945c577470

---

## 2026-11-22 — DF-E56 review fixes: immediate switchTo and pending NoteOff queue

**Changed:**
- `adi_daw/src/adi/engine/mpe_output.hpp`, `adi_daw/src/adi/engine/mpe_output.cpp` (lent from `engine`; `clap_host.cpp` and `vst3_host.cpp` untouched):
  - Added a fixed-size, allocation-free `pendingOffs_` queue (`kMaxNotes` slots, `pendingNoteOffs()` accessor) with `enqueuePendingOff`, `drainPendingOffs`, and `resetLiveState` (public `reset()` clears both live state and pending NoteOffs).
  - `MpeRouter::switchTo`: drains any pending NoteOffs first, pushes a NoteOff for each live note (queuing any that fail `out.push` into `pendingOffs_`), and switches `route_` / calls `resetLiveState()` immediately so single-shot callers (`vst3_host`, `clap_host`) never stay stranded on the old route.
  - `MpeRouter::noteOff`: if `out.push` fails, queues the NoteOff (channel, key, id, clamped velocity) into `pendingOffs_` and releases the slot in `notes_` so 128 dropped NoteOffs never fill the note table.
  - `MpeRouter::route`: calls `drainPendingOffs(segmentStart, out)` first, before MCM (`if (pendingCount_ == 0 && mcmPending_)`) and before any new block events, compacting remaining entries on partial drain.
- `adi_daw/tests/test_mpe_output.cpp`:
  - Added tests for: dropped `NoteOff` delivered on the next block with empty input on its original channel without duplication; 128 dropped `NoteOff`s releasing all slots and draining before 128 fresh notes (`tableFull() == 0`); the reviewer's 120-note / 104-slot partial `switchTo` probe switching immediately and finishing all 16 remaining NoteOffs + MCM + new MPE note within two blocks; partial `MpeMidi -> Plain` switch preserving original member channels across blocks; `reset()` clearing pending NoteOffs; and dense bounded-list block draining.

**What ran and results:**
- Pre-fix verification against previous branch tip `c798e2a4`: 13 of 126 checks failed across the new pending-NoteOff and immediate-switch cases.
- CMake + Ninja Debug build (`-D_GLIBCXX_ASSERTIONS`, GCC 12.2.0):
  - `adi_mpe_output_tests`: PASS — 126 checks, 0 failures.
  - Related suites (`ctest --parallel 2`): 6/6 PASS (`adi_mpe_output_tests`, `adi_mpe_tests`, `adi_pd_engine_tests`, `adi_delay_compensation_tests`, `adi_midi_controllers_tests`, `adi_midi_capture_input_tests`).
- Strict `-Werror` check: `src/adi/engine/mpe_output.cpp`, `tests/test_mpe_output.cpp`, and host callers `src/juce/clap_host.cpp`, `src/juce/builtin_host.cpp`, `src/juce/pd_engine.cpp` all compiled cleanly under `-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wno-unused-parameter -Werror -D_GLIBCXX_ASSERTIONS` on both `g++` 12.2.0 and `clang++` 14.0.6.
- Checked new C++ against all five patterns in `collab/win.md` (20 November) and MSVC `/W4 /WX` rules; `git diff --check` clean.
- Could not run here: MSVC `/W4 /WX`, macOS/Apple Clang, and full-tree `-DADI_WERROR=ON` under libstdc++ 12 (DF-M62).

PR requested: gemini/df-e56-mpe-router-overflow at da6d1629c820fb077260dcd6d619cf0106ac7080

---

## 2026-11-22 — DF-E53 review fixes: replay exemption, Warning severity, SPEC §6.3.3, shared parser

**Changed:**
- `adi_daw/src/adi/device_param_ref.hpp` (new shared header-only parser in `namespace adi`):
  - Added `parseDeviceParamRef(std::string_view, std::uint32_t&, bool* canonical = nullptr)` and `isCanonicalDeviceParamRef(std::string_view)` with per-digit `UINT32_MAX` overflow guard, replacing the three separate copies in `automation_lanes.cpp`, `check.cpp`, and `param_automation.cpp` (also ready for `DF-W38`).
- `adi_daw/src/adi/automation_lanes.cpp`:
  - Skipped the canonical device `param_ref` refusal when `c.replay` is true (matching `marker_ops.cpp` / `ops.hpp`) so Redo and branch switches never strand legacy logged `createLane` ops.
- `adi_daw/src/adi/check.cpp`:
  - Changed `checkAutomationLanes` findings from `Severity::Error` to `Severity::Warning` so Collect and Export is never blocked on playable legacy files; reports `"played as parameter N"` for numeric non-canonical refs and `"not played"` otherwise.
- `adi_daw/src/adi/engine/param_automation.cpp`:
  - Switched `bindDeviceAutomation` to the shared `parseDeviceParamRef`.
- `adi_daw/docs/format/SPEC.md` (§6.3.3):
  - Documented the canonical unsigned decimal rule for device lane `param_ref` (digits only, no sign, no leading zero, `"0"` allowed, at most `4294967295`; writers MUST write canonical form; readers play numeric non-canonical refs as their numeric value and report them).
- Tests:
  - `adi_daw/tests/test_automation_lanes.cpp`: added redo replay test rewriting a logged `automation.createLane` payload to `"001"`, undoing, and verifying `history.redo().ok` restores `"001"`.
  - `adi_daw/tests/test_check.cpp`: updated `testDeviceAutomationParamRef` to assert `Severity::Warning`, `rep.clean() && rep.warnings > 0`, `"played as parameter N"` for numeric non-canonical refs (`"001"`, `"00"`, `"07"`, `"00000000001"`), and `"not played"` for non-numeric/out-of-range refs.
  - `adi_daw/tests/test_param_automation.cpp`: added binding check for `"00000000001"` under canonical `"1"`.

**What ran and results:**
- Pre-fix verification against previous branch tip `8cde0b32`: failed 1/56 in `adi_automation_lanes_tests` (redo of legacy `"001"`), 10/74 in `adi_check_tests` (Warning + detail), and 2/152 in `adi_param_automation_tests` (11-digit leading-zero numeric ref).
- CMake + Ninja Debug build (`-D_GLIBCXX_ASSERTIONS`, GCC 12.2.0):
  - `adi_automation_lanes_tests`: PASS — 56 checks, 0 failures.
  - `adi_check_tests`: PASS — 74 checks, 0 failures.
  - `adi_param_automation_tests`: PASS — 152 checks, 0 failures.
  - `adi_collect_export_tests`: PASS.
  - All 4 Python validators (`validate_ci.py`, `validate_ops.py`, `validate_pd.py`, `validate_schema.py`) and `.github/scripts/check_spec_layout.py`: PASS.
- Strict `-Werror` check: all 6 modified `.cpp` files (including `device_param_ref.hpp`) compiled cleanly under `-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wno-unused-parameter -Werror -D_GLIBCXX_ASSERTIONS` on both `g++` 12.2.0 and `clang++` 14.0.6.
- Checked new C++ against all five patterns in `collab/win.md` (20 November) and MSVC `/W4 /WX` rules; `git diff --check` clean.
- Could not run here: MSVC `/W4 /WX`, macOS/Apple Clang, and full-tree `-DADI_WERROR=ON` under libstdc++ 12 (DF-M62).

PR requested: gemini/df-e53-canonical-param-ref at 03be0b99a848966e1211fe81ea72c08bf0e4ba00

---

## 2026-11-22 — DF-E56: keep MpeRouter state consistent when its output list is full

**Changed:**
- `adi_daw/src/adi/engine/mpe_output.cpp` (lent from `engine`; `mpe_output.hpp` untouched):
  - `MpeRouter::switchTo`: release each sounding note (`active_`, `lastOff_`, `clock_`, `used`) only if its `NoteOff` push succeeds, and switch `route_` / `reset()` only once every sounding note has been ended. If `out` fills partway through, already-ended notes are not duplicated and the remaining notes stay tracked on the old route so a later call completes the switch.
  - `MpeRouter::route`: clear `mcmPending_` only when `sendMcm` drops nothing (`out.dropped()` unchanged across the 3 RPN pushes), so a partial or zero-capacity list retries the complete 3-message MCM on the next block.
  - `MpeRouter::allocate` / `MpeRouter::noteOn`: move `shared_` and `collisions_` increments after `out.push(o)` succeeds, and return before mutating `active_`, `lastOn_`, `clock_`, or `slot` when `NoteOn` is refused.
  - `MpeRouter::noteOff`: return before decrementing `active_`, updating `lastOff_`/`clock_`, or clearing `nt->used` when `NoteOff` is refused.
- `adi_daw/tests/test_mpe_output.cpp`:
  - Added `testFullOutputListPreservesState` covering zero/partial MCM overflow + retry, combined MCM + note-on overflow (`Out(2)` preserving existing `size == 2 && dropped == 5`), `MpeMidi` note-on overflow after resets fit (`sharedChannels` unchanged), `Plain` same-key note-on overflow (`keyCollisions` unchanged), `NoteExpression` note-on overflow, `NoteOff` overflow + retry on original channel, zero/partial `switchTo` overflow + completion without duplicate `NoteOff`s, and a dense bounded-list block invariant check.

**What ran and results:**
- Pre-fix verification: running the new `adi_mpe_output_tests` against unmodified `main` (`0ea10b8e`) failed 16 of 118 checks across all overflow cases.
- CMake + Ninja Debug build (`-D_GLIBCXX_ASSERTIONS`, GCC 12.2.0):
  - `adi_mpe_output_tests`: PASS — 118 checks, 0 failures.
  - Related suites (`ctest --parallel 2`): 6/6 PASS (`adi_mpe_output_tests`, `adi_mpe_tests`, `adi_pd_engine_tests`, `adi_delay_compensation_tests`, `adi_midi_controllers_tests`, `adi_midi_capture_input_tests`).
- Strict `-Werror` check: both modified translation units (`src/adi/engine/mpe_output.cpp`, `tests/test_mpe_output.cpp`) compiled cleanly with `-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wno-unused-parameter -Werror -D_GLIBCXX_ASSERTIONS` under both `g++` 12.2.0 and `clang++` 14.0.6.
- Checked new C++ against all five patterns in `collab/win.md` (20 November) and MSVC `/W4 /WX` rules; `git diff --check` clean.
- Could not run here: MSVC `/W4 /WX` (Windows), macOS/Apple Clang, and full-tree `-DADI_WERROR=ON` under Debian 12's `libstdc++` 12 (which returns `size_t` from `std::bit_width`, failing `-Werror=sign-compare` in unrelated `src/adi/mix/limiter/Dsp/FloatRealTransform.h:61`).

PR requested: gemini/df-e56-mpe-router-overflow at c798e2a47f8e070b111a088ecb2818289da7f462

---

## 2026-11-22 — DF-E53: enforce canonical device param_ref and key laneFor on parsed id

**Changed:**
- `adi_daw/src/adi/automation_lanes.cpp` (engine-owned, per trial brief to refuse in the op):
  - Added `isCanonicalDeviceParamRef` (accepts `"0"` or `[1-9][0-9]*` with value `<= UINT32_MAX`; refuses leading zeros such as `"00"`/`"001"`, signs, spaces, overflow, and non-decimal strings).
  - Enforced canonical device `param_ref` (and string type check on `owner_kind`) in `validateRow` for `automation.createLane` when `owner_kind == "device"`. Left `restore` untouched so undo of deleted legacy rows still preserves stored scalars.
- `adi_daw/src/adi/check.cpp` (engine-owned, per trial brief to refuse in the project check):
  - Added `checkAutomationLanes` to `checkProject`: reports `Severity::Error` with code `"automation.paramRef"` at `automation_lanes#<id>.param_ref` for any `owner_kind = 'device'` row whose `param_ref` is not a canonical unsigned 32-bit decimal id.
- `adi_daw/src/adi/engine/param_automation.cpp` (lent from `engine`):
  - In `bindDeviceAutomation`, keyed `out->laneFor` on `std::make_pair(lane.ownerId, std::to_string(paramId))` and used the canonical decimal id in the duplicate-lane diagnostic. Kept `laneFor`'s declared type as `std::map<std::pair<std::int64_t, std::string>, std::int64_t>` so `param_automation.hpp`, `session.cpp`, and `mixview`'s `src/adi/ui/parameter_feed.cpp` needed no edits while overrides looked up by canonical id now match legacy `"001"` lanes and `"001"` + `"1"` collide as duplicates.
- Tests:
  - `adi_daw/tests/test_automation_lanes.cpp`: device `createLane` accepts `"0"`, `"1"`, `"4294967295"`, refuses `"00"`, `"01"`, `"001"`, `"+1"`, `"-1"`, `" 1"`, `"1 "`, `"4294967296"`, `"cutoff"` (each with distinct lane id), and delete/undo preserves a legacy `"001"` device lane.
  - `adi_daw/tests/test_check.cpp`: `testDeviceAutomationParamRef` verifies canonical device refs and non-device lanes check clean, and raw-SQL non-canonical/invalid device refs produce `automation.paramRef` errors.
  - `adi_daw/tests/test_param_automation.cpp`: unit binding checks for `"001"` keyed under `"1"` and `"001"`/`"1"` duplicate suppression in both orders, plus end-to-end `Session` test (`testNonCanonicalLegacyOverrideAndDuplicate`) verifying stored-param refresh override, `overrideDeviceAutomation(1, "1")`, and duplicate suppression.

**What ran and results:**
- Pre-fix verification: running the new tests against unmodified `main` (`0ea10b8e`) failed 9/52 in `adi_automation_lanes_tests`, 9/73 in `adi_check_tests`, and 13/150 in `adi_param_automation_tests` (31 failures total).
- CMake + Ninja Debug build (`-D_GLIBCXX_ASSERTIONS`, GCC 12.2.0):
  - `adi_automation_lanes_tests`: PASS — 52 checks, 0 failures.
  - `adi_check_tests`: PASS — 73 checks, 0 failures.
  - `adi_param_automation_tests`: PASS — 150 checks, 0 failures.
  - Related suites (`ctest --parallel 2`): 22/22 PASS (`adi_automation_lanes_tests`, `adi_automation_snapshot_tests`, `adi_collect_export_tests`, `adi_edit_plan_tests`, `adi_ui_document_tests`, `adi_history_compaction_tests`, `adi_history_stored_tests`, `adi_automation_edits_tests`, `adi_automation_range_undo_tests`, `adi_automation_shapes_tests`, `adi_automation_recording_tests`, `adi_automation_write_policy_tests`, `adi_send_automation_tests`, `adi_project_bootstrap_tests`, `adi_track_delete_tests`, `adi_check_tests`, `adi_changeset_tests`, `adi_ops_schema_tests`, `adi_control_projection_tests`, `adi_migrate_tests`, `adi_builtin_devices_tests`, `adi_param_automation_tests`).
  - Python validators (`validate_ci.py`, `validate_ops.py`, `validate_pd.py`, `validate_schema.py`) and `.github/scripts/check_spec_layout.py`: all PASS.
- Strict `-Werror` check: all 6 modified translation units (`src/adi/automation_lanes.cpp`, `src/adi/check.cpp`, `src/adi/engine/param_automation.cpp`, `tests/test_automation_lanes.cpp`, `tests/test_check.cpp`, `tests/test_param_automation.cpp`) compiled cleanly with `-Wall -Wextra -Wpedantic -Wcast-align -Wconversion -Wsign-conversion -Wno-unused-parameter -Werror -D_GLIBCXX_ASSERTIONS` under both `g++` 12.2.0 and `clang++` 14.0.6.
- Checked new C++ against all five patterns in `collab/win.md` (20 November) and MSVC `/W4 /WX` rules; `git diff --check` clean.
- Could not run here: MSVC `/W4 /WX` (Windows), macOS/Apple Clang, and full-tree `-DADI_WERROR=ON` under Debian 12's `libstdc++` 12 (`src/adi/mix/limiter/Dsp/FloatRealTransform.h:61` `std::bit_width` sign-compare).

PR requested: gemini/df-e53-canonical-param-ref at 8cde0b320ca1d9b7fb36b32ceb3b21127f7fa646
