# The 21 streams of 28 November: what they bought

Read from the local copies of each chain and log (`origin/...`) on the evening of 28 November. GitHub was not reached, so anything pushed after that is not here. "Full check" means the build PC's MSVC Debug build with warnings as errors, then all core tests, the window tests and the app. Linux and macOS have run none of this work.

One fact applies to every row. The build PC was shared by about twenty sessions. Slots waited up to three hours for a build place, and slot 1 hung from 15:31. Five tests failed again and again in streams that never touch them: `adi_agent_log_tests`, `adi_link_playback_tests`, `adi_library_tests` (timeout), `adi_ui_document_tests` ("opening yields to the owner between slow plug-in loads") and `adi_scan_cache_tests`. Every stream judged these to be load on the PC. Nobody has yet run them on main on a quiet PC to show that.

## The table

| Stream | What it now holds, in one sentence a musician understands | Proved by a full build and tests? | Unfinished or broken, in one sentence | Needs the director's decision? |
|---|---|---|---|---|
| browser | The Browser gets a "no matches" line, a draggable divider, Back and Forward, folding effect and plug-in folders, Date, Size and Kind columns, and a dimmed missing folder you can locate again. | no (none of the six new items has been built: slot 1 hung) | Not one of the six items has run on the build PC. | yes |
| midi | Recording in a loop now records MIDI tracks, Chase MIDI Notes is in Options, Legato and Fold are fixed, and Cut, Copy, Delete and Duplicate work on a time selection in the note editor. | partly (round 1 check passed except one shell check; round 2 items "check running") | A loop take with Overdub off does not cut a clip already on the main lane, and take lanes cannot be seen in the window yet. | yes |
| automation | In Draw Mode the grid key now draws steps, as everywhere else in the Arrangement. | partly (full check twice; shell tests passed; two unrelated suites failed) | The queue is empty; it waits for the director's SC-347 answer. | yes |
| clips | Nothing new: every clips item was already on main. | not applicable (the full check of main showed three timing failures) | Seven rows are blocked on format reservations or rulings. | yes |
| export | An export now renders one frozen copy of the song, so edits made while it runs never reach the files, and a plug-in that cannot load twice stops the export with its name. | partly (filtered checks only; the last test was waiting for a build place) | The last check (Freeze during export) was not read, and no full check ran. | yes |
| project | New songs default to Documents/ADI/Projects, and Restore Defaults in Settings asks before resetting a page. | no (the log says "proving on slot 6" and gives no result) | The proof run's result is not in the log. | yes |
| shaper | ADI-Shaper grows from 7 stages to 10 (Time, Noise, Room added) with many new controls, so the parity score moves from 21 to 43 features matched out of 178. | partly (the shaper tests pass; the full check was waiting) | The curve-editor panel is not merged, and the Pitch stage built on 19 November was dropped and never brought back. | no (it lands only on his word) |
| sampler | The Sampler keeps per-sample zones in the project and gains loop modes, a release loop, Reverse, Round Robin, Interpolation, Snap, Detune, Spread, Zone Shift, and pitch and filter envelopes. | partly (the five Sampler test suites pass; the full check result is not in the log) | No LFOs, Glide, filter circuits, MIDI routing or MPE yet, and the window tests have not yet seen the 51-control card. | no (only readings from Live are owed) |
| oneshot | OneShot gains Simpler's filter and pitch envelopes, filter circuits and Drive, LFO controls, Glide, Pan, Spread, slice Sensitivity and slices placed by hand, plus Reverse and Crop as commands. | partly (filtered 11 of 11; the full check result is not in the log) | Reverse, Crop and the slice markers are not on the tile's menu, and two later commits (slice fades, Morph filter) are not in the log. | no (only readings from Live are owed) |
| review-recording | It found and fixed four recording faults: takes from the song start and every loop pass played late, input could vanish from a take without warning, and a MIDI take could stop when the window froze. | partly (the tests fail without the fixes; the check with the fixes was not read) | The run with the fixes had no result in the log, and one fix collides with a different fix on the director's-test chain. | yes |
| review-undo | It found and fixed one fault (Undo blocked for good after you touch the Loop switch) and proved Undo and Redo exact for nine newer commands. | partly (full core check with the fix: only unrelated failures; the last full run was not read) | Three suspicions remain, none reproduced. | yes |
| review-saving | It found and fixed three saving faults: write-protected projects would not open, a save failed if you clicked during it, and a clock set back binned the newest backup. | partly (faults 1 and 2: tests fail without the fixes and the core passes 291 of 291; fault 3 not proved) | The full check of the head was started at 20:11 and not read; six suspicions remain. | yes |
| held-mixview | The Mix View seat's held work: a Line Spectrum page, spectrogram tools, per-band Phase, PLR, small spectrum and scope views on mixer strips, and a much richer Focus Scope. | partly (it builds; core 286 of 291; the two suites most touched by the merge never ran) | Two deliberate red tests from the engine seat stay red, and a fix for an allocation fault is pushed but not re-checked. | yes |
| held-devices | 25 more Live audio effects (Compressor, Glue, Gate, Limiter, Drum Buss, Channel EQ, EQ Three, DJ Filter, Amp, Cabinet, Dynamic Tube, Pedal, Roar, Erosion, Vinyl Distortion, Filter Delay, Grain Delay, Spectral Time, Corpus, Spectral Resonator, Auto Pan-Tremolo, Auto Shift, Align Delay, Tuner, Spectrum). | yes (core 318 of 318 on the whole chain; the window build is fine, with one timing check failing) | Each effect is "built, not verified" against Live, and Spectrum shows no graph yet. | yes |
| held-engine | The engine's held work: racks with chains and macros, Drum Rack pads, MIDI effects, the scale seen by devices, the CPU meter, Latch automation, templates, warp markers, Mackie/HUI, MIDI clock in. | partly (round 1 built, 294 of 300; the round 2 work has never been compiled) | Racks and macros, Latch and templates (round 2) were merged by reading and never built. | yes |
| held-engine-win | The engine-win seat's held work: a big export upgrade (several files at once, FLAC, MP3, Ogg, Opus, AIFF, tails, loudness normalizing), a working Cache Folder, safer settings and project files, and a project salvage tool. | no (configuration failed twice; a fix was pushed and its check was not read) | Nothing on this chain has compiled yet. | yes |
| held-window | The window seats' held work: Tap Tempo as one Undo step, Send Pan, Split Stereo Pan, snapping to clip edges, remarks on tracks and clips, and import and export of key sets. | partly (core build passes, 290 of 291; the window tests ran only on an early commit) | The window suites have not run on the head, and one later portability fix is not in the log. | yes |
| session-window | The Session View's model, keys and commands (launch, scenes, rename, duplicate, copy and paste, drag, colour, Follow Action chain), tested but not drawn and not wired in. | partly (round 1: full check passed; round 2: filtered 9 of 9; the last full check is pending) | There is no view to see until its picture is agreed. | yes |
| server | Plug-ins on another computer (AudioGridder): consent leases, no network calls on the audio thread, and a pairing store wired into the app. | partly (round 1 full check passed; the round 2 check is pending) | Nothing in the program can yet make a pairing or a grant, so in practice it always falls back to local plug-ins. | yes |
| agent | AI mode: proposal cards that say whether the song moved on, Undo steps named after the request, an agent that can now read automation and place devices, and an AI label and cards in the Browser. | partly (core items pass; the window half's check is pending) | The Browser cards are not proved yet, and the agent still cannot add a device. | yes |
| suite-s2 | Duck on Reverb and Delay, plus the engine halves of Hear Difference, Auto Gain Match, preview through a track and the Throw. | partly (core 288 of 292; the Throw's re-check is owed) | Only the Duck controls can be reached by a user, and Auto Gain Match cannot be saved yet. | yes |

## One section per stream

### browser
- Done: SC-146 (no-matches line), SC-145 (draggable divider, width kept), SC-147 (Audio Effects and Plug-Ins fold like Live's folders), SC-139 (Browser Back and Forward on Ctrl+[ and Ctrl+]), SC-138 (Date Modified, Size, Kind, Show File Extensions, sort by column), SC-142 first half (a missing Place is dimmed and offers Locate Folder...). Everything earlier (SC-120 to SC-137, SC-424, SC-429, SC-431, SC-432) is already on main.
- Verified: headless tests were written for all six, but none has run. Slot 1 has shown one check as RUNNING since 15:31.
- In progress: waiting for a full check of the chain head.
- For the director: SC-138 "settle the widths, Live's exact column list and the horizontal scroll with the Browser sheet". SC-142 "keep it in the menu". The build PC: "win stops slot 1's check". SC-147 "keep Live's way". SC-139: draw the arrows with the Browser sheet. SC-145: the 60 px and 80 px minimums are guesses. SC-123: Preview starts off at -12 dB, which needs a Live comparison. SC-133: keep the provisional colour order.
- Reserve: a clip file format (a schema minor or a format ADR) before SC-143. SC-144: "Reserve: none known".

### midi
- Done: SC-27 MIDI part (loop recording on MIDI tracks: with Overdub on, passes add notes; with it off, one take lane per pass; sustain pedal proved), its expression half (MPE kept in loop take lanes), SC-236 (Legato), SC-237 (Fold stays on), SC-232 (Chase MIDI Notes in Options), SC-233 (time-selection edits).
- Fault found: Record with the Loop on refused as soon as a MIDI track was armed. Fixed.
- Verified: the slot check at `7b3bec60` (filtered core, the window build, three window suites) passed. The shell failed 1 of 5,591 checks (SC-236 Legato). Round 2 items: "check running".
- In progress: with Overdub off, a loop take's main-lane clip does not cut a clip already under the brace. Notes played before the brace are dropped with Overdub off.
- For the director: SC-232 "please read where Live 12's Options menu puts it". Loop recording: "I recommend testing the loop with Overdub on", and confirm whether Live undoes a loop take pass by pass. Readings: SC-54 R20, SC-52 R16/R17, SC-57 R65.
- Reserve: none.

### automation
- Done: one commit (SC-347). A Draw Mode stroke now uses the Arrangement's grid key: Alt on Windows and Linux, Cmd on the Mac.
- Verified: two full checks (slot 3). The builds were fine and `adi_ui_shell_tests` passed. Core failed `adi_agent_log_tests` and `adi_ui_document_tests`. A rerun of five unrelated suites failed all five. The stream reads this as load but has "not proved against main".
- In progress: nothing. The queue has no workable row.
- For the director: SC-347 "(a) keep it so until a Live reading ... (b) make Option-drag on a segment bend it in Draw Mode too". It recommends (a). Five measurements owed from Live: bend sensitivity, Shift gain, compress fill, ADSR scaling, simplify tolerance. Plus a note-release handoff before Activator lanes on instruments.
- For win: run the five failing suites on main in a quiet slot.
- Reserve: none.

### clips
- Done: nothing new. Every buildable clips row is on main (through #822 and #830). The chain equals main.
- Verified: a full check at `16064c0a6` (same code as main). Both builds passed. Core passed 287 of 291, with three timing failures that belong to main, not to this queue.
- Found: the register (SANITY-CHECK.md) lags. About twenty landed rows are not marked "on main".
- Blocked: SC-196 (crossfade dip), SC-210 rest (Set 1.1.1 Here), SC-211 (per-mode Warp controls), SC-213 rest (external edits and Undo), SC-216 rest (a device that uses clip scale), SC-217 (clip envelopes), SC-219 (RAM mode).
- For the director: SC-196 (where Live puts a one-sided crossfade), SC-198, SC-210/211, SC-213 (what Undo restores after another app overwrote the file), SC-216 (first consuming device: DEV-22 Auto Shift recommended), SC-219, SC-217, SC-33, SC-200.
- Reserve: a schema minor for SC-196's linked overlap bounds. A schema minor for SC-210 and SC-211 together (Warp origin plus per-mode settings). A schema minor for SC-217's relative modulation streams. The location of SC-219's RAM flag ("ask the session seat to carry it in 1.26").

### export
- Done: SC-479. Export renders a pinned copy of the song taken at the press. A plug-in that refuses a second instance stops the export and names itself. Copies left behind by a crash are cleaned up. A test shows Freeze during an export harms neither.
- Faults found: in a batch export (all or selected tracks), an edit made during the first file reached the later files. A plug-in that could not load a second time was silently bypassed, and the export finished without its sound.
- Verified: filtered core checks passed at `29f699ea` and `5820b534`. The Freeze test failed on its fixture, was fixed, and its check was "waiting for a build place". No full check ran.
- Not measured: crackle on a real driver while exporting (needs the real window).
- For the director: A, when the second set of plug-ins does not fit: recommend offering "Stop playback and export". Reply "A yes" or "A no". B, hardware MIDI and external-input tracks: recommend "B warn". C, FLAC and MP3: already answered (ADR-0266 d1).
- Reserve: none.

### project
- Done: SC-100. With no folder set, projects go to `Documents/ADI/Projects`. Test launches keep their own folder. SC-162: Restore Defaults asks first.
- Verified: headless tests were written. The state says "proving on slot 6". The log does not give the result.
- In progress: nothing else can be worked without the director.
- For the director: "SC-100 a" (keep the name `ADI/Projects`) or another name. SC-164 "(a) as Live: the drop imports the tracks ... (b) the drop opens the project", recommending (a). SC-163 "waits" for the Tip Zone. From earlier: should a reopened Untitled still ask for a name on Ctrl+S; check cross-drive Save As on Windows; call `capturePluginState()` before Freeze and Bounce render.
- Reserve: none.

### shaper
- Done: gathered the clones seat's held ADI-Shaper work. That is the DSP stack (51 commits, 24 branches), the Time locate test, Sweep stereo offset, the Crush hold follower, and four Crush ports (bias, treble, jitter, prefilter), joined by hand onto the newer Crush kernel. All 78 clones branches were surveyed.
- What a user gets: 10 stages instead of 7 (Time, Noise, Room). Stage order is saved. There is a Width follower and Volume retrigger. Filter gets a stereo offset, Peak and 24 dB. Pan gets four gain laws and a delay range. Drive gets round clip, power saturation and folds. Crush gets bias, treble, jitter and a prefilter. Score against the model: main 21 matched, 24 partial, 130 missing; chain 43, 48, 84.
- Verified: the first full core check failed two shaper suites (test oracles out of date). They were fixed and all shaper suites now pass (filtered). The full check of `e96e6fdaf` was "waiting for a build place". The new Crush rows are "built to the branch, not yet measured against the model".
- Not done: the curve-editor panel stack (`shaper-curve-edit`) collides in 12 files. Pitch exists only on the 19 November first generation.
- For the director: "Nothing needs your answer for the work to go on". Three notes: most of "missing" is built but held; the curve editor panel is a new surface held for his sheet; Pitch to be ported as an eleventh stage.
- Reserve: none.

### sampler
- Done: SC-483. The zone table is saved as its own state stream (`zones`), with no project schema change: root key, tuning, level, pan, start, end, loop, and key, velocity and select ranges with fades. Also: sustain and release loops (forward or forward-and-back), loop fade law, Reverse, Round Robin with four modes, loop detune, Interpolation None/Normal/Good, Snap to zero crossings, Detune, Spread, Zone Shift, and pitch and filter envelopes. The card now lists 51 controls.
- Verified: the five Sampler suites passed on the head `536b20062` (MSVC core, filtered). A test plays a state saved on 28 November and matches 26 probes within 1e-6, so old projects sound the same. The full check was started; its result is not in the log.
- Not built: Round Robin reset, the auxiliary envelope, LFOs, Glide, filter circuits, MIDI and MPE.
- For the director: 1. Reverse, Loop fade, Round Robin are new on the card: keep. 2. Reverse with a release loop in Live is unknown. 3. Round Robin reset next round. 4. 23 more controls on the generic card: keep, or have the devices seat fold the envelope rows. 5. Live readings owed: Interpolation words and default, Spread width, Zone Shift range, when loop Detune starts.
- Reserve: "Nothing reserved". It offers an optional ADR for extra state streams.

### oneshot
- Done (in the log): SC-482 items 1 to 9. Filter and pitch envelopes, Simpler's filter circuits with Drive and velocity/key on cutoff, LFO Attack/Retrigger/Offset/key, Glide and Portamento, Pan and random Pan, Spread, Reverse and Crop as tested commands, slice Sensitivity, Mono/Poly tests, and slices placed by hand.
- On the chain but not in the log: "slice fades in Trigger and Gate" and "Morph filter, a switch beside Filter type". The log does not say whether these were tested.
- Verified: filtered core 11 of 11 at `3a19f22f`. A 41-control state saved before today renders bit for bit the same. A full core check was started at 19:21; the log does not give the result.
- For the director: 1. 24 new controls in the generic panel: leave them until sheet 7. 2. A list of Live readings. 3. The devices seat adds "Reverse" and "Crop" to the tile's menu. 4. Spread's law is a reading. 5. Name the new `slices` field in SPEC.md. 6. Markers on the tile: as 3. 7. Sensitivity's default is a reading.
- Reserve: none.

### review-recording
- Faults proved by a failing test, each fixed:
  1. A take recorded from the song's start played late by the device's round trip.
  2. A block the device refused was cut out of a running take with no message.
  3. A loop recording was never corrected for the round trip: every pass played late.
  4. A MIDI take stopped when the window stalled for a few seconds (about 5.5 s at 64-sample buffers).
- Guard only: a 20-second test of a take while the window works was unable to reproduce SC-447's cut take.
- Suspected only: SC-447's real cause is probably the system dropping audio cycles, which ADI cannot see today. A recovery marker that cannot be written fails the whole take.
- Verified: the test commit alone fails exactly as expected. The full check of the fixes (`e13ce0aa8`, started 18:20) is not in the log. A later commit `5580a3665` (loop range guard) is not in the log.
- For the director: 1. Takes from the song's start now start at 1.1.1 with the first few milliseconds hidden: "keep the fix". 2. Recommend a message "The audio device dropped input N times during this take", which waits for his yes.
- For win: the refused-block fault was fixed twice, here and on `basics/test-chain-2`. Keep `9c9947fbf` and drop `379ed46fc`.

### review-undo
- Fault proved and fixed: F1. After a time edit (Insert Silence, Delete Time), clicking the Loop switch or moving the brace made Undo refuse for good ("loop changed after edit preparation"), and every older step was out of reach.
- Proof only, no fault: Undo and Redo restore every stored row for the tempo change on unwarped clips (SC-11), Fragmentary Bar (SC-186), Copy Take to Main Lane (SC-252), audio-drop batches (SC-158), Reverse, Consolidate (SC-178), the Warp stretch drag, drop-replaces (SC-35), and Capture MIDI with pitch wheels.
- Suspected only: copying a tweaked plug-in leaves an extra Undo step (now judged deliberate). One recorded pass with two knobs moved probably leaves three or four Undo steps. Deleting a clip may leave an orphan envelope lane (a leak, not an Undo fault).
- Verified: F1 fails without the fix. With it, full core passed 288 of 291 (three unrelated). The head passed a filtered 6 of 6. The last full run at the head was not read.
- For the director: "F1 keep" (the brace goes back with the music, the switch stays as set) or "F1 loop is an Undo step". Arm and Solo are Undo steps in ADI and end the Redo line (SC-280's reading decides).
- Reserve: a SANITY-CHECK row id for F1.

### review-saving
- Faults proved and fixed:
  1. A write-protected project file would not open ("sql error"). Now it opens read-only with a notice.
  2. Save As or the first save failed if anything wrote to the project while it copied (a click, Play). Now the copy is made again, up to twice.
  3. A clock set back sent the newest backup to the Recycle Bin. Now the backup just written is never binned. The test exists, but it is not proved on the build PC.
- Suspected only: a writable file in a read-only folder still fails as "sql error". The first Ctrl+S cannot keep the name "Untitled". A failed retry leaves a stale copy with missing samples. A song kept in a folder named "Backup" never gets a timed backup. Timed backups follow any write, so after 100 minutes of only listening the ten kept backups are copies of the same state. On macOS, accented names may stop matching their backups.
- Verified: for 1 and 2, the tests fail without the fixes (mode all). The head with both fixes passed core 291 of 291. The full check of `ff10e56e1` was started at 20:11 and not read.
- For the director: 1. Keep the read-only sentence. 2. "(a) as built; (b) as Live ...; (c) as before", recommending (a). 3. Reply "3c" (order backups by edit count; needs a ruling on ADR-0213 d4) or "3b" (keep what is built).
- Reserve: none taken.

### held-mixview
- Survey: 94 Mix View branches. 92 came in through one long stack top plus one test branch. 2 were already on main by another route. None were skipped.
- What a user gets: a Line Spectrum page with six traces, Stack pins and a statistics strip. Spectrum layouts and a cursor. Spectrogram scales, ruler, contrast, cursor, PNG export and a Pre/Post comparison. Per-band Phase. PLR on Main. Small spectrum and scope views on visible mixer strips. Focus Scope capture by beat or bar, zoom, cursor, Freeze, Difference spectrum, true peak and Align. Accent-blind channel search. EQ and Limiter clocks that keep time through silence.
- Merge: ten files collided with the 27 November analysers work. The director's Filled Spectrum page was kept, and the seat's line traces went to a new "Line Spectrum" page (choice A1).
- Builds: yes. The full check at `9e4eb807` built core and window. Core passed 286 of 291: 2 failures were the seat's own (an allocation in MSVC Debug, fixed in `358e56859`, re-check not read), 2 were deliberate red tests, and the rest were load. The two suites the merge touched most were never run.
- For the director: A "A1", "A2" or "A3", recommending A1. B "B1" or "B2", recommending B2 (hand the red tests to the engine seat). The Line Spectrum page's picture is owed (ADR-0243).

### held-devices
- Survey: 41 branches. All 40 work branches came in through seven stack tops. The seat's log is not merged. `land/devices-1123` was already on main. One branch was half on main.
- What a user gets (up to the cut point `578c95198`): the 25 effects named in the table, so the Browser goes from 21 effects to 46. Hybrid Reverb is cheaper at small buffers, the brickwall holds a lowered Ceiling at once, and the LFO and Shaper modulator kernels exist (nothing uses them yet).
- After the cut point: Pd note output and the `.amxd` translator steps 3 to 10.
- Builds: yes. Core passed 318 of 318 on the whole chain `086864eee`. Mode all: the app and window suites built, and 3 of 4 window suites passed (one wall-clock check failed). After the main merge, only three suites were rerun.
- Every effect is "built, not verified" until its Live reading. None of the 87 commits has run in CI on Linux or macOS.
- For the director: A "A1", "A2" or "A3", recommending A1 after 3 December, after one Linux/macOS CI run. B "B1" or "B2", recommending B1 (the translator waits for DEV-10). C "C1" or "C2", recommending C1.

### held-engine
- Survey: 67 engine branches and 28 stack tops. 25 tops merged. 3 tops turned out to be on main by another route (TM-IC-02, AU-08 Copy/Paste, TM-FC-01). 5 branches are left to the session and stretcher seats. About 10 were superseded or already landed. DF-E17a is left for win to finish.
- What a user would notice (mostly the engine half, which still needs window controls): racks with parallel chains and 16 macros, Drum Rack pads with choke groups and chain zones, MIDI effects that change notes, devices that see the song's scale, a real CPU meter per track, plug-in readiness reports, Main's loudness from the shared meter, Fit to Scale and Invert, Humanize timing, interior warp markers, Clear Envelope, Export Via Main, WAVE tempo and loop metadata on import, relative encoders and Pick-Up, Mackie and HUI, MIDI clock in, SMPTE and OpenTimelineIO, Latch automation, and project templates.
- Builds: round 1 head `b9716587` built and passed 294 of 300. Six failures from merges were fixed by reading. `adi_link_playback_tests` (10 checks) is not explained. Round 2 (racks and macros, Latch, templates; head `a4e20cf7`) has never compiled.
- For the director: when it lands (recommendation: after 3 December, one clean check, one pull request). DEV-28 replaces Main's loudness meter and may undo the empty-project speed-up; re-measure after landing.

### held-engine-win
- Survey: 103 work branches. 18 stack tops were to take (they hold 85 branches): 17 merged, and 1 (project-snapshot-backup) found on main as SC-157. 15 were already on main. 3 were withdrawn by the seat.
- What a user would notice (mostly engine halves): preferences saved safely and never overwritten when damaged. Removable-drive projects synced on each edit. `adi_tool salvage` for damaged projects. Broadcast Wave metadata. A "Create Analysis Files" switch. A working Cache Folder. FFmpeg-only audio streamed. `{format}`, `{rate}` and `{index}` in export names. Cancellable Collect and Export. Comp Take as one Undo. A Clean plug-in scan. Export to several files at once in WAV, FLAC, AIFF, MP3, Ogg Vorbis and Opus, from a chosen tap, at the project rate, with tails, Render as Loop, gapless cycle markers, noise-shaped dither, loudness normalizing with a limiter, Analyze Only, a file converter and import after export.
- Builds: no. Configuration failed twice: Git Bash mangled a path in `fetch_external.sh`, so a pinned SQLite file was missing. The fix `064570a4` was pushed, its check started, and the result was not read. One later commit (`2aad4f4fa`, a test fix) is on the chain but not in the log.
- Found: two of the seat's own tests had never been called; the chain calls them again.
- For the director: the Create Analysis Files row (accept as Live's). Two backup paths: rule whether the dated ZIP backup is offered beside Live's Backup folder. Two AIFF writers: fold onto main's. Saved export jobs need a format version 3 later (a register id then). New libraries: SoXR, libFLAC, Ogg/Vorbis/Opus, LAME. Two sync-folder detectors. Wire Clean scan to Alt+Rescan.

### held-window
- Survey: 16 heads to take (18 branches). 9 were merged (10 branches). 6 were found on main by another route. 1 (N64) collides with main's selection arming and was left for its seat. 3 were left out for the director (command palette, held peak, shaper panel fixes). 2 ride with the export stack. The rest were abandoned or already on main.
- What a user gets: Tap Tempo as one Undo step per run of taps, Send Pan presets on a send's menu, Split Stereo Pan, snapping to clip edges and locators, remarks on tracks and clips, key sets exported and imported, and Ctrl+Z working under Hebrew or Russian layouts.
- Builds: core yes. At `b85ca765` it passed 290 of 291 (`adi_agent_log_tests` failed even alone, but passes on main; judged load). The window suites ran only on the second commit (3 of 4). The full check of the head was started at 20:20. A later fix `406a00885` is not in the log.
- For the director: 1. Command palette (WIN-06): agree its place from a picture first. 2. Held peak: take it with the Mixer sheet. 3. Shaper panel fixes: land with #716. 4. Remarks bring one plain text dialog: keep, or revert one merge.

### session-window
- Done: the Session View's model (slots, scenes, groups, track status, selection, Ctrl+click picks) and Live's keys and commands. That covers launch and stop, Insert Scene, Capture and Insert Scene, Stop buttons, rename, delete, deactivate, move scenes, Insert MIDI Clip, Toggle Follow Actions, Create Follow Action Chain, Duplicate, Copy/Cut/Paste, drag and drop, rubber band and colour. Each edit is one Undo step. Nothing is drawn and the shell is not wired.
- The chain also carries the session seat's own chain (`seats/session-chain`). That is why its diff is about 24,000 lines.
- Verified: round 1 full check passed 312 of 314 plus the four window suites (the two failures passed alone). Round 2 merge passed 310 of 314. Round 2 commands passed filtered 9 of 9. The full check of the head is "CHECK_PENDING_ALL".
- Engine gaps for the session seat: the status frame has no queued scene. Capture needs a snapshot helper on `Session`.
- For the director: A, F3 beside Tab: reply "A yes" or "A Tab only". Also a 39-point list the Session View picture must settle.
- Reserve: `scene.setColor`. `info.setText` (named by RE-03 but not in RESERVATIONS.md).

### server
- Done: the hosting lease from the consent ledger (time-limited, revocable during a stream). Sockets refused and counted on the audio thread. The app-wide hosting owner and pairing store wired into project open, new project, export and `adi_play`.
- Gate: 1 (plays as a device) proved at the engine over loopback. 2 (opens without the server, loads locally) proved. 3 (no socket on the audio thread) guarded. 4 (offline render fails by name) proved. Nothing in the program yet makes a pairing or a grant, so in practice it falls back to local plug-ins.
- Verified: round 1 full check (core 300 of 302, window 4 of 4), then core 302 of 303. The round 2 check is "pending". A VST3 fallback limit was found: no full VST3 class id is kept, so a server-authored VST3 device without a server becomes a placeholder.
- For the director: A "A b" (allow the stock AudioGridder server per server, off by default) or "A a". B "B yes" or "B no" (`adi_play` flag for a one-time grant).
- Reserve: none.

### agent
- Done: proposal cards with freshness (current, behind N, ahead N, elsewhere) and Ask again. An agent's Undo step named from its request. Stop Agent checked against his ruling (nothing to build). Agent work through the tools on tracks, clips, notes, automation and devices. The AI label and cards in the Browser and the app's feed (items 8 and 9).
- Faults found: an agent could write automation points it could never read back and could not name a new stream. Optional `clip` in automation ops failed when left out. Device rows had no place number. All fixed.
- Verified: core items 1 to 7 pass. The items 8 and 9 window build failed and was fixed (`840e831e3`); that check was "waiting for a build place".
- Not done: the column widening, the Open list window, a working Ask again, and adding a device by an agent.
- For the director: A, a moved card shows no Apply, only Ask again: reply "A a".
- Reserve: the control method `device.insertOps` and MCP tool `device_insert_ops`.

### suite-s2
- Done: DEV-33 (Duck On, Threshold and Release on Reverb and Delay, sharing Echo's ducker). MX-38 Hear Difference (engine). MX-39 Auto Gain Match and Match Output Gain (engine, not saved). MX-40 preview through the selected track (engine). AU-10 Throw (engine).
- Verified: core at `cf29969b` passed 288 of 292. The Throw's tick-clock check missed a tolerance that sample rounding cannot meet, so the test was relaxed to 1e-4 and the re-check is owed. The other failures are load.
- For the director: 1. "Duck: a" or "b" (a: at the right edge after Dry/Wet). 2. "Difference: a" or "b". 3. "Match: a" or "b". 4. "Preview MIDI: Cue Out" or "after the instrument". 5. "Throw: as recommended" (no rise, 20 ms on a send, 250 ms on a mix).
- Reserve: a schema minor for MX-39's flag and fixed gain (next free 1.29). The op names `device.setGainMatch` and `device.matchOutputGain`.

## What to decide first

1. Order win to clear the build PC: stop slot 1's hung check, and run the five recurring failing suites on main in a quiet slot. Nearly every stream's proof is waiting on this.
2. Say when the held chains land, starting with held-devices: "A1, B1, C1". That alone brings in 25 Live effects.
3. Let win grant the reservations asked for in one pass: the clips minors (SC-196, SC-210/211, SC-217, SC-219's RAM flag), MX-39's minor 1.29 and its two ops, `scene.setColor`, `device.insertOps`, and the F1 row id.
4. Answer the Mix View questions: "A1, B2", and look at the Line Spectrum page picture.
5. Book one Live 12 sitting for the readings list: SC-347 Option in Draw Mode, Chase MIDI Notes, the loop take Undo, and the Sampler, OneShot and Session View constants.
